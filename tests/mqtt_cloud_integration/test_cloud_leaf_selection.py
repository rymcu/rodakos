"""Evaluate the real rodakos_cloud CMakeLists.txt for each Stage A recipe.

The ESP-IDF build functions are replaced by small CMake stubs, so the test needs only `cmake -P`
and checks the exact SRCS, REQUIRES and definitions the component would register. Consumers are
found by scanning the real sources, so a new caller of a leaf outside its gate fails here before it
fails at link time.

The Stage B channel wiring is checked on the code the compiler would actually see: the host
preprocessor runs the real translation units against a generated sdkconfig.h in which a disabled
bool is absent (#undef), never 0. Other includes become inert marker lines so no SDK is needed, and
the assertions are scoped to the functions that own each piece of wiring.
"""
from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CMAKE = shutil.which("cmake") or "cmake"

INBOX_WOL = (
    "phone_os/inbox_model.cc",
    "phone_os/inbox_service.cc",
    "phone_os/wake_on_lan_packet.cc",
    "phone_os/wake_on_lan_service.cc",
)
VOICE = ("phone_os/realtime_voice_only.cc", "phone_os/voice_assistant_transport.cc")
# Native stream peer control; the protocol half in mqtt_stream_handler.cc is always built.
STREAM_PEERS = ("phone_os/mqtt_stream_peer_commands.cc",)
LEAVES = INBOX_WOL + VOICE + STREAM_PEERS
# Stage B channels. Serial keeps serial_provisioning_service.cc: setup QR writes its transaction
# marker and both runtimes recover it at boot, so only the console transport is exclusive.
LAN_ONBOARDING = (
    "phone_os/lan_onboarding_service.cc",
    "phone_os/trust_setup_protocol.cc",
    "phone_os/trust_setup_transport.cc",
)
SERIAL_CHANNEL = ("phone_os/serial_console_transport.cc",)
CHANNELS = ("CONFIG_RODAKOS_CLOUD_LAN_ONBOARDING", "CONFIG_RODAKOS_CLOUD_SERIAL_PROVISIONING")
# Non-voice cloud code includes the transport header for its types, so the contract stays built.
ALWAYS = (
    "phone_os/realtime_voice_contract.cc",
    "phone_os/unified_mqtt_service.cc",
    "phone_os/mqtt_dispatch_handler.cc",
    "phone_os/mqtt_shadow_effects_handler.cc",
    "phone_os/mqtt_light_effect.cc",
    "phone_os/mqtt_stream_handler.cc",
    "phone_os/mqtt_volume_effect.cc",
    "phone_os/device_cloud_config.cc",
    "phone_os/device_cloud_json.cc",
    "phone_os/device_cloud_nvs.cc",
    "phone_os/cloud_binding_coordinator.cc",
    "phone_os/ota_update_service.cc",
    "phone_os/server_trust.cc",
    "phone_os/user_app_runtime.cc",
    "phone_os/serial_provisioning_service.cc",
    "phone_os/serial_provisioning_protocol.cc",
    "phone_os/serial_provisioning_binding.cc",
    "phone_os/server_trust_discovery.cc",
    "phone_os/device_pairing_protocol.cc",
)
BIGSMART = "components/rodakos_hal_boards/boards/rymcu/rymcu_bigsmart/board.json"
HEADLESS_BOARDS = (
    ("esp32", "components/rodakos_hal_boards/boards/rymcu/rymcu_esp32_devkitc/board.json"),
    ("esp32c3", "components/rodakos_hal_boards/boards/rymcu/rymcu_esp32c3_devkitm_1/board.json"),
    ("esp32s3", "components/rodakos_hal_boards/boards/rymcu/rymcu_esp32s3_devkitc_1/board.json"),
)
# REQUIRES is fixed per board before Kconfig exists, so no Stage A or Stage B choice may change it.
BASE_REQUIRES = ("rodakos_core", "rodak_ota_state", "esp_http_client", "mqtt", "mdns", "cjson",
                 "protocomm", "mbedtls", "app_update", "bootloader_support", "esp_app_format",
                 "esp_driver_uart")
FIXED_REQUIRES = {
    BIGSMART: BASE_REQUIRES + ("esp_driver_usb_serial_jtag",),
    HEADLESS_BOARDS[0][1]: BASE_REQUIRES,
    HEADLESS_BOARDS[1][1]: BASE_REQUIRES + ("esp_driver_usb_serial_jtag",),
    HEADLESS_BOARDS[2][1]: BASE_REQUIRES + ("esp_driver_usb_serial_jtag",),
}
BOARD_TARGETS = ((BIGSMART, "esp32s3"),) + tuple((board, target) for target, board in HEADLESS_BOARDS)
CHANNEL_COMBOS = ((True, True), (True, False), (False, True), (False, False))

HARNESS = r"""
cmake_minimum_required(VERSION 3.20)
set(IDF_TARGET "${RODAK_TEST_TARGET}")
if(DEFINED RODAK_TEST_EARLY)
    set(CMAKE_BUILD_EARLY_EXPANSION 1)
endif()
# A sdkconfig.cmake-style value: "y" on, "" off; RODAK_TEST_UNSET names a symbol left missing.
foreach(_symbol IN ITEMS CONFIG_RODAKOS_CLOUD_LAN_ONBOARDING CONFIG_RODAKOS_CLOUD_SERIAL_PROVISIONING
        CONFIG_RODAKOS_APP_MESSAGES CONFIG_RODAKOS_APP_WOL)
    if(NOT _symbol IN_LIST RODAK_TEST_UNSET)
        if(DEFINED RODAK_TEST_${_symbol})
            set(${_symbol} "${RODAK_TEST_${_symbol}}")
        elseif(_symbol MATCHES "^CONFIG_RODAKOS_CLOUD_")
            set(${_symbol} "y")
        endif()
    endif()
endforeach()
function(idf_build_get_property var prop)
    if(DEFINED RODAK_TEST_PROP_${prop})
        set(${var} "${RODAK_TEST_PROP_${prop}}" PARENT_SCOPE)
    else()
        set(${var} "" PARENT_SCOPE)
    endif()
endfunction()
function(idf_component_register)
    cmake_parse_arguments(ARG "" "" "SRCS;INCLUDE_DIRS;REQUIRES;PRIV_REQUIRES" ${ARGN})
    string(REPLACE ";" "\n" _srcs "${ARG_SRCS}")
    string(REPLACE ";" "\n" _reqs "${ARG_REQUIRES}")
    file(WRITE "${RODAK_TEST_OUT}" "${_srcs}\n--\n${_reqs}\n--\n")
    set(COMPONENT_LIB "__idf_rodakos_cloud" PARENT_SCOPE)
endfunction()
function(target_compile_definitions target)
    if(NOT target STREQUAL "__idf_rodakos_cloud")
        message(FATAL_ERROR "unexpected target ${target}")
    endif()
    cmake_parse_arguments(ARG "" "" "PUBLIC;PRIVATE;INTERFACE" ${ARGN})
    foreach(_scope IN ITEMS PUBLIC PRIVATE INTERFACE)
        foreach(_definition IN LISTS ARG_${_scope})
            file(APPEND "${RODAK_TEST_OUT}" "${_scope}:${_definition}\n")
        endforeach()
    endforeach()
endfunction()
include("${RODAK_TEST_COMPONENT}")
"""


# Every file that names a leaf symbol must be a leaf itself or sit in a component whose Stage A
# feature (or the full main.cc recipe) also selects that leaf.
LEAF_SYMBOLS = {
    "inbox_wol": re.compile(r"\b(InboxService|InboxModel|ParseInbox\w+|BuildInboxActionBody|"
                            r"IsInboxSnoozeChoice|WakeOnLanService|ParseWakeOnLanMac|"
                            r"FormatWakeOnLanMac|NormalizeWakeOnLanIpv4|BuildWakeOnLanPacket)\b"),
    "voice": re.compile(r"\b(VoiceTransportFailureArbiter|ClassifyVoiceWebsocket\w+Failure|"
                        r"NoopVoiceAssistantTransport)\b"),
    "voice_builders": re.compile(r"\bBuildRealtimeVoice(?:SessionOpen|Input|Wake|PlaybackAbort|"
                                 r"Vad|Mcp)Message\b"),
    # Peer injection links only against the peer unit.
    "stream_peers": re.compile(r"\b(SetWebRtcCameraService|SetWebRtcDisplayService|"
                               r"SetWebRtcDisplayControlCallback|SetCameraPeer|"
                               r"SetDisplayPeer|SetDisplayControlCallback|"
                               r"ExecutePeerCommand)\b"),
}
LEAF_ALLOWED = {
    "inbox_wol": ("rodakos_modules/rodakos_apps/", "main/main.cc",
                  "components/rodakos_cloud/phone_os/inbox_",
                  "components/rodakos_cloud/phone_os/wake_on_lan_"),
    "voice": ("rodakos_modules/rodakos_voice/", "main/main.cc",
              "components/rodakos_cloud/phone_os/voice_assistant_transport."),
    "voice_builders": ("rodakos_modules/rodakos_voice/",
                       "components/rodakos_cloud/phone_os/realtime_voice_only.cc"),
    "stream_peers": ("main/main.cc",
                     "components/rodakos_cloud/phone_os/mqtt_stream_peer_commands.cc",
                     "components/rodakos_cloud/phone_os/mqtt_stream_handler.",
                     "components/rodakos_cloud/phone_os/unified_mqtt_service.h"),
}
# Forward declarations and pointer accessors link nothing.
DECLARATION_ONLY = {"rodakos_modules/rodakos_ui/phone_os/phone_services.h"}
# Every recipe includes the shared contract header, so it may only declare the builders, once each.
SHARED_CONTRACT_HEADER = "components/rodakos_cloud/phone_os/realtime_voice_contract.h"
VOICE_BUILDERS = tuple(f"BuildRealtimeVoice{name}Message"
                       for name in ("SessionOpen", "Input", "Wake", "PlaybackAbort", "Vad", "Mcp"))
# `{}` is the only brace pair a parameter list may hold (the Input builder's `mode = {}`).
BUILDER_DECLARATION = re.compile(
    r"^std::string (BuildRealtimeVoice(?:SessionOpen|Input|Wake|PlaybackAbort|Vad|Mcp)Message)"
    r"\(((?:[^(){};]|\{\})*)\);", re.MULTILINE)


def without_builder_declarations(text: str) -> str:
    matches = list(BUILDER_DECLARATION.finditer(text))
    if (sorted(m.group(1) for m in matches) != sorted(VOICE_BUILDERS)
            or any(LEAF_SYMBOLS["voice_builders"].search(m.group(2)) for m in matches)):
        return text
    for match in reversed(matches):
        text = text[:match.start()] + text[match.end():]
    return text


def repo_sources(root: Path) -> list[tuple[str, str]]:
    sources = []
    for top in ("components", "rodakos_modules", "main", "products"):
        for path in sorted((root / top).rglob("*")):
            if path.suffix not in {".c", ".cc", ".h"} or not path.is_file():
                continue
            relative = path.relative_to(root).as_posix()
            if relative.startswith(("components/gen_bmgr_codes/", "components/esp_board_manager/")):
                continue
            sources.append((relative, path.read_text(encoding="utf-8", errors="replace")))
    return sources


def leaf_gate_violations(sources: list[tuple[str, str]]) -> list[tuple[str, str]]:
    violations = []
    for relative, text in sources:
        for group, pattern in LEAF_SYMBOLS.items():
            scanned = text
            if group == "voice_builders":
                if relative == SHARED_CONTRACT_HEADER:
                    scanned = without_builder_declarations(text)
            elif relative in DECLARATION_ONLY:
                continue
            if pattern.search(scanned) and not relative.startswith(LEAF_ALLOWED[group]):
                violations.append((relative, group))
    return violations


def board_features(relative: str) -> list[str]:
    return json.loads((ROOT / relative).read_text(encoding="utf-8"))["features"]


def product_features(name: str) -> list[str]:
    return json.loads((ROOT / "products" / name / "product.json").read_text(encoding="utf-8"))["features"]


# ---- Effective Stage B channel wiring ---------------------------------------------------------
# Each check preprocesses a real translation unit, so it sees exactly the code a given sdkconfig.h
# compiles. Includes other than sdkconfig.h become `rodak_include "<path>"` lines: no SDK is needed
# and the include itself stays visible to the checks.
CXX = os.environ.get("CXX") or next(
    (found for name in ("c++", "g++", "clang++") if (found := shutil.which(name))), None)
INCLUDE_LINE = re.compile(r'^[ \t]*#[ \t]*include[ \t]*[<"]([^>"]+)[>"].*$', re.MULTILINE)
PUNCTUATION = re.compile(r" ?([(){}\[\];,.<>*&:=!?|+-]) ?")
BIGSMART_MAIN = "main/main.cc"
STANDARD_RUNTIME = "main/standard_product_runtime.cc"
RELEASE_WIRING = "rodakos_modules/rodakos_release_diag/phone_os/release_test_wiring.cc"
SERIAL_SERVICE = "components/rodakos_cloud/phone_os/serial_provisioning_service.cc"
SETTINGS_CLOUD_PAGE = "rodakos_modules/rodakos_apps/apps/settings/settings_device_cloud_page.cc"
SETTINGS_LAN_PAGE = "rodakos_modules/rodakos_apps/apps/settings/settings_lan_onboarding_page.cc"
# Translation units whose channel wiring the effective checks below cover.
EFFECTIVE_UNITS = (BIGSMART_MAIN, STANDARD_RUNTIME, RELEASE_WIRING, SERIAL_SERVICE,
                   SETTINGS_CLOUD_PAGE, SETTINGS_LAN_PAGE)
SERIAL_TRUST_TITLE = "服务器信任记录损坏"
SERIAL_TRUST_GUIDE = "无法读取已固定的服务器证书。请用 USB 重新下发服务器信任。"
SERIAL_TRUST_DETAIL = "记录损坏，需 USB 修复"
# PrepareTrustSetupIdentity also fails with this when the trust record is only partly saved or one
# read of it failed, so a build without the serial channel must not show it as is.
LAN_TRUST_ERROR = "This device already trusts a Rodak server; use USB to change it"
LAN_LOCKOUT_SUFFIX = "\n多次失败，请 1 分钟后再试。"
# Advice that is unsafe or impossible on a build without the serial channel: USB, unbinding,
# destructive reset, or a definitive damage claim after what may be one failed read.
UNSAFE_WITHOUT_SERIAL = ("USB", "解除", "解绑", "unbind", "恢复出厂", "损坏")
# The device cloud trust texts must not send a Serial=n user to LAN for a repair: LAN onboarding
# refuses while a trust record exists. The LAN page itself may name LAN.
LAN_REPAIR_WORD = "局域网"
# Texts the LAN page may receive besides the harvested service messages: a server BusinessError
# relayed verbatim (HTTP 429 naming a USB-* device), near matches of the trust error, and unrelated
# text. Only the exact trust error may be mapped, and only without the serial channel.
LAN_PROBE_MESSAGES = (
    "Too many requests for USB-01",
    LAN_TRUST_ERROR + ".",
    LAN_TRUST_ERROR + " ",
    " " + LAN_TRUST_ERROR,
    LAN_TRUST_ERROR[:-1],
    LAN_TRUST_ERROR.lower(),
    LAN_TRUST_ERROR.replace("USB", "usb"),
    "Error: " + LAN_TRUST_ERROR,
    LAN_TRUST_ERROR + LAN_TRUST_ERROR,
    "This device already trusts a Rodak server",
    "use USB to change it",
    "USB",
    "Rodak busy",
    "连接超时",
)


def norm(code: str) -> str:
    return PUNCTUATION.sub(r"\1", " ".join(code.split()))


def preprocess(relative: str, text: str, workdir: Path, *, lan: bool | None, serial: bool | None,
               defines: tuple[str, ...] = ()) -> str:
    """Preprocess `text` as `relative`. lan/serial None means no sdkconfig.h (standalone host)."""
    unit = Path(tempfile.mkdtemp(dir=workdir))
    (unit / "src").mkdir()
    (unit / "inc").mkdir()
    source = unit / "src" / Path(relative).name
    source.write_text(INCLUDE_LINE.sub(
        lambda m: m.group(0) if m.group(1) == "sdkconfig.h" else f'rodak_include "{m.group(1)}"',
        text), encoding="utf-8")
    if lan is not None:
        # Kconfig writes an enabled bool as 1 and leaves a disabled one out entirely.
        lines = [f"#define {symbol} 1" for symbol, on in zip(CHANNELS, (lan, serial)) if on]
        (unit / "inc" / "sdkconfig.h").write_text("\n".join(lines) + "\n", encoding="utf-8")
    command = [CXX, "-E", "-P", "-x", "c++", "-std=gnu++20", "-nostdinc", "-I", str(unit / "inc"),
               *(f"-D{define}" for define in defines), str(source)]
    result = subprocess.run(command, capture_output=True, text=True, encoding="utf-8", timeout=60)
    if result.returncode != 0:
        raise AssertionError(f"preprocessing {relative} failed: {result.stderr}")
    return result.stdout


def matching_brace(code: str, opening: int) -> int:
    depth, at = 0, opening
    while at < len(code):
        char = code[at]
        if char in "\"'":
            at += 1
            while code[at] != char:
                at += 2 if code[at] == "\\" else 1
        elif char == "{":
            depth += 1
        elif char == "}":
            depth -= 1
            if depth == 0:
                return at
        at += 1
    raise AssertionError("unbalanced braces")


class Unit:
    """A normalized preprocessed unit; block() returns the brace body after a unique prefix."""

    def __init__(self, raw: str):
        self.raw = raw
        self.code = norm(raw)
        self.problems: list[str] = []

    def need(self, condition: bool, message: str):
        if not condition:
            self.problems.append(message)

    def has(self, snippet: str) -> bool:
        return norm(snippet) in self.code

    def count(self, snippet: str, within: str | None = None) -> int:
        return (self.code if within is None else within).count(norm(snippet))

    def block(self, prefix: str, within: str | None = None, first: bool = False) -> str:
        code = self.code if within is None else within
        key = norm(prefix)
        if code.count(key) != 1 and not (first and key in code):
            self.problems.append(f"expected one '{prefix}', found {code.count(key)}")
            return ""
        opening = code.index("{", code.index(key) + len(key) - (1 if key.endswith("{") else 0))
        return code[opening + 1:matching_brace(code, opening)]

    def absent(self, pattern: str, message: str):
        # The transaction API header stays included in every recipe; only code counts.
        found = re.search(pattern, re.sub(r'rodak_include "[^"]*"', "", self.code))
        self.need(found is None, f"{message}: {found.group(0) if found else ''}")

    def iff(self, condition: bool, present: bool, message: str):
        self.need(present == condition, f"{message} should be {'present' if condition else 'absent'}")


def top_level_args(body: str) -> list[str]:
    args, depth, current = [], 0, ""
    for char in body:
        depth += char in "({[" and 1 or 0
        depth -= char in ")}]" and 1 or 0
        if char == "," and depth == 0:
            args.append(current)
            current = ""
        else:
            current += char
    return [arg for arg in (*args, current) if arg]


def bigsmart_problems(raw: str, lan: bool, serial: bool, release: bool) -> list[str]:
    u = Unit(raw)
    u.iff(lan, u.has('rodak_include "phone_os/lan_onboarding_service.h"'), "LAN header")
    u.iff(release, u.has('rodak_include "phone_os/release_test_wiring.h"'), "release header")
    if not lan:
        u.absent(r"\bLanOnboardingService\b|\blan_onboarding_service\b", "disabled LAN referenced")
    if not serial:
        u.absent(r"\b(serial_provisioning_service|CompleteSerialLaunch|start_serial_provisioning|"
                 r"serial_provisioning_ctx|SetAppLaunchCallback)\b", "disabled serial referenced")
    if not release:
        u.absent(r"\b(InstallReleaseTestDiagnostics|PumpReleaseTestDiagnostics|"
                 r"ReleaseTestDiagnosticWaitMs)\b",
                 "production build wires release diagnostics")
    state = u.block("struct BigSmartBootState {")
    u.iff(lan, u.count("rodakos::LanOnboardingService* lan_onboarding_service = nullptr;", state) == 1,
          "LAN state slot")
    u.iff(serial, u.count("rodakos::SerialProvisioningService* serial_provisioning_service = nullptr;",
                          state) == 1, "serial state slot")
    loop = u.block("void RunBigSmartMainLoop(void* raw_state)")
    pump = u.block("const auto PumpInternalWork = [&]()", loop)
    u.need(re.findall(r"(\w+)\.PumpInternalStackWork\(\);", pump) ==
           ["ota_update_service", *(["lan_onboarding_service"] if lan else []), "setup_qr_scan_service"],
           f"internal work pump order: {pump}")
    u.iff(lan, u.count("auto& lan_onboarding_service = *state.lan_onboarding_service;", loop) == 1,
          "LAN pump binding")
    main_loop = u.block("while (true) {", loop, first=True)
    u.iff(release, main_loop.startswith(norm("rodakos::PumpReleaseTestDiagnostics();")),
          "release diagnostic pump at the top of the main loop")
    compose = u.block("bool ComposeBigSmart(rodak::ProductContext& ctx)")
    for snippet in ("RODAK_EXT_BSS static rodakos::LanOnboardingService lan_onboarding_service("
                    "device_cloud_config_service);",
                    "lan_onboarding_service.SetInternalWorkTask(xTaskGetCurrentTaskHandle());",
                    "services.SetLanOnboarding(&lan_onboarding_service);",
                    "state.lan_onboarding_service = &lan_onboarding_service;"):
        u.iff(lan, u.count(snippet, compose) == 1, snippet)
    if lan:
        completed = u.block("lan_onboarding_service.SetCompletedCallback([]()", compose)
        u.need(completed == norm("unified_mqtt_service.RequestCredentialRefresh();"),
               "LAN completion must refresh MQTT credentials")
    for snippet in ("static rodakos::SerialProvisioningService serial_provisioning_service(wifi, "
                    "device_cloud_config_service, []() { unified_mqtt_service.RequestCredentialRefresh(); },",
                    "state.serial_provisioning_service = &serial_provisioning_service;",
                    "ctx.serial_provisioning_ctx = &serial_provisioning_service;"):
        u.iff(serial, u.count(snippet, compose) == 1, snippet)
    if serial:
        start = u.block("ctx.start_serial_provisioning = [](void* svc)", compose)
        u.need(start == norm("return static_cast<rodakos::SerialProvisioningService*>(svc)->Start();"),
               "serial start function")
    for snippet in ("rodakos::SerialProvisioningService::RecoverPendingTransaction("
                    "device_cloud_config_service)",
                    "ota_update_service.SetInternalWorkTask(xTaskGetCurrentTaskHandle());",
                    "setup_qr_scan_service.SetInternalWorkTask(xTaskGetCurrentTaskHandle());"):
        u.need(u.count(snippet, compose) == 1, f"always wired: {snippet}")
    if release:
        args = top_level_args(u.block("rodakos::InstallReleaseTestDiagnostics(", compose))
        expected_lan = ".lan_onboarding=" + ("&lan_onboarding_service" if lan else "nullptr")
        expected_serial = ".serial_provisioning=" + (
            "&serial_provisioning_service" if serial else "nullptr"
        )
        u.need(len(args) == 17 and expected_lan in args and expected_serial in args,
               f"release services: {args}")
    start_stage = u.block("bool StartBigSmart(rodak::ProductContext& ctx)")
    u.iff(serial, u.count("state.serial_provisioning_service->SetAppLaunchCallback([system = state.system]"
                          "(const std::string& requested_id) { return system->navigation().RequestLaunch("
                          "requested_id, CompleteSerialLaunch); });", start_stage) == 1,
          "serial launch callback")
    return u.problems


def standard_problems(raw: str, lan: bool, serial: bool) -> list[str]:
    u = Unit(raw)
    u.iff(lan, u.has('rodak_include "phone_os/lan_onboarding_service.h"'), "LAN header")
    if not lan:
        u.absent(r"\b(LanOnboardingService|lan_onboarding|IsLanOnboardingPairingActive|"
                 r"LanOnboardingPhase)\b", "disabled LAN referenced")
    if not serial:
        u.absent(r"\b(serial_provisioning|start_serial_provisioning|serial_provisioning_ctx)\b|"
                 r"SerialProvisioningService [a-z_]+\(", "disabled serial referenced")
    state = u.block("struct StandardRuntimeState {")
    u.iff(lan, u.count("rodakos::LanOnboardingService* lan_onboarding = nullptr;", state) == 1, "LAN slot")
    u.iff(serial, u.count("rodakos::SerialProvisioningService* serial_provisioning = nullptr;", state) == 1,
          "serial slot")
    pump = u.block("bool PumpStandardInternalWork(void* ctx)")
    u.need(u.count("if (state.ota_update != nullptr && state.ota_update->PumpInternalStackWork())", pump)
           == 1, "OTA pump")
    u.iff(lan, u.count("if (state.lan_onboarding != nullptr && "
                       "state.lan_onboarding->PumpInternalStackWork())", pump) == 1, "null-safe LAN pump")
    led = u.block("void OnStandardLedTick(void* ctx, int64_t now_us)")
    u.iff(lan, u.count("if (state.lan_onboarding != nullptr) { state.cached_lan_pairing_active = "
                       "IsLanOnboardingPairingActive(state.lan_onboarding->Snapshot().phase); }", led) == 1,
          "null-safe LAN pairing indicator")
    guard = norm("if (state.cloud_config == nullptr || state.unified_mqtt == nullptr) { return false; }")
    lan_step = u.block("bool StepInitLanOnboarding(StandardCtx& ctx)")
    u.need(guard in lan_step and lan_step.endswith(norm("return true;")), "LAN step succeeds")
    for snippet in ("RODAK_EXT_BSS static rodakos::LanOnboardingService lan_onboarding(*state.cloud_config);",
                    "lan_onboarding.SetInternalWorkTask(state.main_task);",
                    "lan_onboarding.SetCompletedCallback([]() { if (s_mqtt != nullptr) { "
                    "s_mqtt->RequestCredentialRefresh(); } });",
                    "state.lan_onboarding = &lan_onboarding;"):
        u.iff(lan, u.count(snippet, lan_step) == 1, snippet)
    serial_step = u.block("bool StepInitSerialProvisioning(StandardCtx& ctx)")
    u.need(guard in serial_step and serial_step.endswith(norm("return true;")), "serial step succeeds")
    u.need(u.count("rodakos::SerialProvisioningService::RecoverPendingTransaction(*state.cloud_config)",
                   serial_step) == 1, "transaction recovery runs in every recipe")
    for snippet in ("static rodakos::SerialProvisioningService serial_provisioning(state.wifi, "
                    "*state.cloud_config, []() { if (s_mqtt != nullptr) { "
                    "s_mqtt->RequestCredentialRefresh(); } });",
                    "state.serial_provisioning = &serial_provisioning;"):
        u.iff(serial, u.count(snippet, serial_step) == 1, snippet)
    compose = u.block("bool ComposeStandardStage(ProductContext& boot_ctx)")
    u.iff(serial, u.count("boot_ctx.serial_provisioning_ctx = state.serial_provisioning;", compose) == 1,
          "serial start context")
    if serial:
        start = u.block("boot_ctx.start_serial_provisioning = [](void* svc)", compose)
        u.need(start == norm("return static_cast<rodakos::SerialProvisioningService*>(svc)->Start();"),
               "serial start function")
    for snippet in (".init_lan_onboarding = StepInitLanOnboarding,",
                    ".init_serial_provisioning = StepInitSerialProvisioning,"):
        u.need(u.count(snippet) == 1, f"generated step kept: {snippet}")
    return u.problems


def release_wiring_problems(raw: str, lan: bool, serial: bool) -> list[str]:
    u = Unit(raw)
    u.iff(lan, u.has('rodak_include "phone_os/lan_onboarding_service.h"'), "LAN header")
    u.iff(serial, u.has('rodak_include "phone_os/serial_provisioning_service.h"'), "serial header")
    if not lan:
        u.absent(r"\b(LanOnboardingService|lan_onboarding)\b", "disabled LAN referenced")
    if not serial:
        u.absent(r"\b(SerialProvisioningService|serial_provisioning|RegisterReleaseDiagnostic|"
                 r"SetMqttDropCallback|SetLanOnboardingTestCallback)\b", "disabled serial referenced")
    state = u.block("struct WiringState {")
    u.iff(lan, u.count("LanOnboardingService* lan_onboarding = nullptr;", state) == 1, "LAN slot")
    lan_command = u.has("bool HandleLanOnboardingTestCommand(const std::string& command)")
    u.iff(lan and serial, lan_command, "LAN test command")
    if lan_command:
        body = u.block("bool HandleLanOnboardingTestCommand(const std::string& command)")
        u.need(body.startswith(norm("if (g_state.lan_onboarding == nullptr) return false;")),
               "LAN test command must check the nullable service first")
    install = u.block("void InstallReleaseTestDiagnostics(const ReleaseTestServices& services)")
    voice = install.find(norm("g_voice_lifecycle_diagnostic = &voice_lifecycle_diagnostic;"))
    first_return = install.find("return;")
    u.need(voice >= 0 and (first_return < 0 or voice < first_return),
           "voice lifecycle diagnostic must install before any early return")
    u.iff(lan, u.count("g_state.lan_onboarding = services.lan_onboarding;", install) == 1, "LAN pointer")
    null_guard = norm("if (services.serial_provisioning == nullptr) {")
    u.iff(serial, install.count(null_guard) == 1, "serial null guard")
    if serial:
        guard_at = install.find(null_guard)
        guard_body = u.block("if (services.serial_provisioning == nullptr)", install)
        uses = [m.start() for m in re.finditer(r"\*services\.serial_provisioning|"
                                               r"\bserial_provisioning\.", install)]
        u.need(guard_body.endswith("return;") and uses and min(uses) > guard_at,
               "serial registration must follow the null guard")
        u.need(u.count("serial_provisioning.RegisterReleaseDiagnostic(", install) == 2 and
               u.count("AttachScreenMirrorDiagnostic(serial_provisioning);", install) == 1 and
               u.count("serial_provisioning.SetMqttDropCallback(", install) == 1,
               "serial diagnostics registered")
    u.iff(lan and serial, u.count("if (g_state.lan_onboarding != nullptr) { serial_provisioning."
                                  "SetLanOnboardingTestCallback(HandleLanOnboardingTestCommand); }",
                                  install) == 1, "null-safe LAN command registration")
    u.need(u.count("SetLanOnboardingTestCallback") == (1 if lan and serial else 0),
           "LAN command registered only with both channels")
    expected_pump = "if (g_voice_lifecycle_diagnostic != nullptr) { g_voice_lifecycle_diagnostic->Pump(); }"
    if serial:
        expected_pump += " if (g_screen_mirror_diagnostic != nullptr) { g_screen_mirror_diagnostic->Pump(); }"
    u.need(u.block("void PumpReleaseTestDiagnostics()") == norm(expected_pump),
           "voice lifecycle pump")
    return u.problems


def serial_service_problems(raw: str, serial: bool) -> list[str]:
    u = Unit(raw)
    u.need(u.block("bool SerialProvisioningService::SetTransactionPending(bool pending)") ==
           norm("return SetPendingTransaction(pending);"), "setup QR transaction marker")
    recover = u.block("bool SerialProvisioningService::RecoverPendingTransaction("
                      "DeviceCloudConfigService& cloud_config)")
    u.need(recover.startswith(norm("if (!HasPendingTransaction()) { return true; }")) and
           u.count("SetPendingTransaction(false)", recover) == 1, "transaction recovery")
    for snippet in ("bool SetPendingTransaction(bool pending) {", "bool HasPendingTransaction() {"):
        u.need(u.count(snippet) == 1, f"transaction helper: {snippet}")
    for snippet in ("SerialProvisioningService::SerialProvisioningService(",
                    "bool SerialProvisioningService::Start() {",
                    "void SerialProvisioningService::Run() {"):
        u.iff(serial, u.count(snippet) == 1, snippet)
    return u.problems


def trust_literal(raw: str, name: str) -> str | None:
    # Adjacent literals are joined by the compiler, not the preprocessor.
    found = re.findall(rf'constexpr const char\* {name} =\s*((?:"[^"]*"\s*)+);', raw)
    return "".join(re.findall(r'"([^"]*)"', found[0])) if len(found) == 1 else None


def settings_cloud_problems(raw: str, lan: bool, serial: bool) -> list[str]:
    u = Unit(raw)
    u.iff(lan, u.has('rodak_include "phone_os/lan_onboarding_service.h"'), "LAN header")
    if not lan:
        u.absent(r"\b(LanOnboardingService|lan_onboarding)\b", "disabled LAN referenced")
    page = u.block("void SettingsApp::UpdateDeviceCloudPage()")
    u.iff(lan, u.count("auto* onboarding = context_->services().lan_onboarding(); in.lan_available = "
                       "onboarding != nullptr && onboarding->Available();", page) == 1, "LAN availability")
    u.iff(not lan, u.count("in.lan_available = false;", page) == 1, "LAN never offered")
    hint = u.block("const char* CloudAttentionHintZh(rodakos::CloudDiagnosticCode diagnostic)")
    u.need(u.count("guide = CloudAttentionHintZh(diagnostic);", page) == 1 and
           u.count("CloudDiagnosticHintZh(") == 1 and
           hint.endswith(norm("return CloudDiagnosticHintZh(diagnostic);")),
           "attention hints must go through CloudAttentionHintZh")
    if serial:
        u.need(hint == norm("return CloudDiagnosticHintZh(diagnostic);"), "serial build keeps shared hints")
    else:
        only_trust = re.fullmatch(
            norm('if (diagnostic == rodakos::CloudDiagnosticCode::kTrustUnavailable) { return "')
            .replace("(", r"\(").replace(")", r"\)").replace("{", r"\{") +
            r'([^"]*)' + re.escape(norm('"; } return CloudDiagnosticHintZh(diagnostic);')), hint)
        u.need(only_trust is not None and "USB" not in only_trust.group(1) and
               "局域网" not in only_trust.group(1), f"trust hint without serial: {hint}")
    title, guide, detail = (trust_literal(raw, name) for name in
                            ("kTrustBrokenTitle", "kTrustBrokenGuide", "kTrustBrokenDetail"))
    u.need(u.count("case DeviceCloudPageState::kTrustBroken: title = kTrustBrokenTitle; "
                   "dot = rodakos_theme_error(); guide = kTrustBrokenGuide; break; }", page) == 1 and
           u.count("kTrustBrokenTitle", page) == 1 and u.count("kTrustBrokenGuide", page) == 1 and
           u.count("config.server_trust_error ? kTrustBrokenDetail", page) == 1, "trust-broken texts used")
    if serial:
        u.need((title, guide, detail) == (SERIAL_TRUST_TITLE, SERIAL_TRUST_GUIDE, SERIAL_TRUST_DETAIL),
               "serial trust texts changed")
    else:
        u.need(not trust_problems(title, guide, detail), f"trust texts: {trust_problems(title, guide, detail)}")
        usb = [lit for lit in re.findall(r'"((?:[^"\\]|\\.)*)"', raw) if "USB" in lit]
        u.need(usb == [], f"USB guidance without the serial channel: {usb}")
        u.need(SERIAL_TRUST_TITLE not in raw, "definitive corruption title without the serial channel")
        lan_repair = [text for text in (guide, detail) if text is not None and LAN_REPAIR_WORD in text]
        u.need(lan_repair == [], f"LAN repair guidance without the serial channel: {lan_repair}")
    return u.problems


def trust_problems(title: str | None, guide: str | None, detail: str | None) -> list[str]:
    """A trust read error may be transient: check again first; a reset only if it persists, with
    an explicit warning that Wi-Fi and other settings are erased."""
    if None in (title, guide, detail):
        return ["trust texts missing"]
    problems = [f"{word} in {text}" for text in (title, detail) for word in UNSAFE_WITHOUT_SERIAL
                if word in text]
    problems += [f"{word} in guide" for word in UNSAFE_WITHOUT_SERIAL
                 if word in guide and word != "恢复出厂"]
    retry = min((guide.find(word) for word in ("再检查", "重试", "再试") if word in guide), default=-1)
    if retry < 0 or not any(word in detail for word in ("再检查", "重试", "再试")):
        problems.append("guide and detail must advise checking again first")
    reset = guide.find("恢复出厂")
    if reset >= 0:
        if not 0 <= retry < reset:
            problems.append("reset offered before checking again")
        if not re.search(r"(多次|反复|持续)[^。]*$", guide[:reset]):
            problems.append("reset not limited to a persistent failure")
        if not re.search(r"清除[^。]*Wi-Fi[^。]*设置", guide[reset:]):
            problems.append("reset without the Wi-Fi and settings erase warning")
    return problems


LAN_RENDER_HARNESS = r"""
#include <cstdint>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>
struct lv_obj_t {};
struct lv_event_t { void* user; };
enum lv_align_t { LV_ALIGN_BOTTOM_LEFT };
enum { LV_EVENT_CLICKED };
static std::string g_label;
static std::vector<std::string> g_buttons;
static void (*g_click)(lv_event_t*) = nullptr;
static int g_discoveries = 0;
static lv_obj_t g_obj;
void lv_label_set_text(lv_obj_t*, const char* text) { g_label = text; }
lv_obj_t* CreateActionButton(lv_obj_t*, const char* text, bool, lv_align_t) {
    g_buttons.push_back(text);
    return &g_obj;
}
void lv_obj_add_event_cb(lv_obj_t*, void (*cb)(lv_event_t*), int, void*) { g_click = cb; }
void* lv_event_get_user_data(lv_event_t* e) { return e->user; }
struct Service { void StartDiscovery() { ++g_discoveries; } };
struct Services { Service* service; Service* lan_onboarding() { return service; } };
struct Context { Services services_; Services& services() { return services_; } };
struct Snapshot { std::string message; int64_t locked_until_ms; };
@DISPLAY@
struct SettingsApp {
    Context* context_ = nullptr;
    lv_obj_t* lan_onboarding_body_ = &g_obj;
    std::vector<int> lan_onboarding_servers_;
    const char* Failed(const Snapshot& snapshot, int64_t now_ms) {
        lv_obj_t* message = &g_obj;
        lv_obj_t* primary = nullptr;
        const char* close_text = "取消";
        do {
@FAILED@
        } while (false);
        (void)primary;
        return close_text;
    }
    const char* Empty(const Snapshot& snapshot) {
        lv_obj_t* message = &g_obj;
        const char* close_text = "取消";
        if (lan_onboarding_servers_.empty()) {
@EMPTY@
        }
        return close_text;
    }
};
int main(int, char** argv) {
    std::ifstream cases(argv[1]);
    std::string line;
    while (std::getline(cases, line)) {
        std::vector<std::string> field;
        for (size_t start = 0;;) {
            const size_t tab = line.find('\t', start);
            field.push_back(line.substr(start, tab - start));
            if (tab == std::string::npos) break;
            start = tab + 1;
        }
        g_label.clear();
        g_buttons.clear();
        g_click = nullptr;
        g_discoveries = 0;
        Service service;
        Context context{Services{field[2] == "1" ? &service : nullptr}};
        SettingsApp app;
        app.context_ = &context;
        const int64_t now_ms = 1000000;
        const Snapshot snapshot{field[3], field[1] == "1" ? now_ms + 60000 : now_ms - 1};
        const char* close = field[0] == "failed" ? app.Failed(snapshot, now_ms) : app.Empty(snapshot);
        if (g_click != nullptr) {
            lv_event_t event{&app};
            g_click(&event);
        }
        std::string buttons;
        for (const auto& text : g_buttons) buttons += (buttons.empty() ? "" : "|") + text;
        std::cout << g_label << '\x1f' << close << '\x1f' << buttons << '\x1f' << g_discoveries << '\x1e';
    }
    return 0;
}
"""


def raw_block(raw: str, pattern: str, whole: bool = False) -> str | None:
    """The brace body after the unique regex `pattern` in unnormalized code, or the whole match."""
    found = list(re.finditer(pattern, raw))
    if len(found) != 1:
        return None
    opening = found[0].end() - 1
    closing = matching_brace(raw, opening)
    return raw[found[0].start():closing + 1] if whole else raw[opening + 1:closing]


def lan_service_messages() -> list[str]:
    """Every message the LAN service can publish, from its own source and the two cloud calls it
    relays (PrepareTrustSetupIdentity, SaveTrustSetup)."""
    lan = (ROOT / "components/rodakos_cloud/phone_os/lan_onboarding_service.cc").read_text("utf-8")
    cloud = (ROOT / "components/rodakos_cloud/phone_os/device_cloud_config.cc").read_text("utf-8")
    start = cloud.index("bool DeviceCloudConfigService::PrepareTrustSetupIdentity(")
    save = cloud.index("ProvisioningUrlSaveResult DeviceCloudConfigService::SaveTrustSetup(")
    relayed = cloud[start:cloud.index("\n}\n", save)]
    messages = re.findall(r'(?:RecordFailure|Publish\(LanOnboardingPhase::kFailed,|message =)\s*\(?\s*"([^"]+)"',
                          lan)
    messages += re.findall(r'kInternalWorkUnavailable = "([^"]+)"', lan)
    messages += re.findall(r'(?:\?|:)\s*"([^"]+)"', lan[lan.index("void LanOnboardingService::RunDiscover"):])
    messages += re.findall(r'SetError\("([^"]+)"\)', relayed)
    return sorted(set(messages))


def lan_render_problems(raw: str, serial: bool, workdir: Path) -> list[str]:
    """Compile the page's own message selection, the kFailed case and the empty server list, and
    render every service message locked, eligible, and eligible with no service."""
    display = raw_block(raw, r"std::string\s+LanDisplayMessage\s*\(\s*const\s+std::string\s*&\s*message\s*\)"
                             r"\s*\{", whole=True)
    failed = raw_block(raw, r"case\s+Phase\s*::\s*kFailed\s*:\s*\{")
    empty = raw_block(raw, r"if\s*\(\s*lan_onboarding_servers_\s*\.\s*empty\s*\(\s*\)\s*\)\s*\{")
    if None in (display, failed, empty):
        return ["LAN message selection, failure case or empty list not found exactly once"]
    unit = Path(tempfile.mkdtemp(dir=workdir))
    source = unit / "lan_render.cc"
    source.write_text(LAN_RENDER_HARNESS.replace("@DISPLAY@", display).replace("@FAILED@", failed)
                      .replace("@EMPTY@", empty), encoding="utf-8")
    built = subprocess.run([CXX, "-std=gnu++20", "-O0", "-o", str(unit / "lan_render"), str(source)],
                           capture_output=True, text=True, encoding="utf-8", timeout=120)
    if built.returncode != 0:
        return [f"LAN render harness does not build: {built.stderr[-400:]}"]
    messages = lan_service_messages()
    if LAN_TRUST_ERROR not in messages or len(messages) < 15:
        return [f"LAN service messages not found: {messages}"]
    messages += [probe for probe in LAN_PROBE_MESSAGES if probe not in messages]
    cases = [(mode, locked, service, message) for message in messages
             for mode, locked, service in (("failed", "1", "1"), ("failed", "0", "1"), ("failed", "0", "0"),
                                           ("empty", "0", "1"))]
    (unit / "cases.txt").write_text("".join("\t".join(case) + "\n" for case in cases), encoding="utf-8")
    ran = subprocess.run([str(unit / "lan_render"), str(unit / "cases.txt")], capture_output=True,
                         timeout=60)
    if ran.returncode != 0:
        return [f"LAN render harness failed with {ran.returncode}"]
    records = ran.stdout.decode("utf-8").split("\x1e")[:-1]
    if len(records) != len(cases):
        return [f"LAN render harness rendered {len(records)} of {len(cases)} cases"]
    problems = []
    shown_for_trust = set()
    for (mode, locked, service, message), record in zip(cases, records):
        label, close, buttons, discoveries = record.split("\x1f")
        base = label[:-len(LAN_LOCKOUT_SUFFIX)] if locked == "1" else label
        case = f"{mode} locked={locked} service={service} {message!r}: {label!r} {close} [{buttons}]"
        if locked == "1" and not label.endswith(LAN_LOCKOUT_SUFFIX):
            problems.append(f"lockout text lost: {case}")
        # Only the whole trust error is replaced, and only without the serial channel.
        if serial or message != LAN_TRUST_ERROR:
            if base != message:
                problems.append(f"message not passed through: {case}")
        else:
            unsafe = [word for word in UNSAFE_WITHOUT_SERIAL if word in base]
            if base == message or unsafe or "再试" not in base:
                problems.append(f"unsafe trust guidance without serial {unsafe}: {case}")
            shown_for_trust.add(base)
        want_retry = mode == "failed" and locked == "0"
        expected = (("返回", "重新开始" if want_retry else "", "1" if want_retry and service == "1" else "0"))
        if (close, buttons, discoveries) != expected:
            problems.append(f"close/retry/discovery {(close, buttons, discoveries)} != {expected}: {case}")
    if len(shown_for_trust) > 1:
        problems.append(f"trust error shown differently across states: {sorted(shown_for_trust)}")
    return problems


def settings_lan_problems(raw: str, lan: bool, serial: bool, workdir: Path) -> list[str]:
    u = Unit(raw)
    stubs = norm("void SettingsApp::ShowLanOnboarding() {} void SettingsApp::CloseLanOnboarding() {} "
                 "void SettingsApp::UpdateLanOnboarding() {}")
    u.iff(not lan, stubs in u.code, "no-op LAN page")
    if lan:
        u.need(u.count("context_->services().lan_onboarding()") > 0, "LAN page uses the service")
        # Every displayed service message goes through the page's selection, which renders below.
        u.need(u.count("snapshot.message") == 3 and u.count("LanDisplayMessage(snapshot.message)") == 3,
               "service messages displayed outside LanDisplayMessage")
        if serial:
            u.need(u.has("std::string LanDisplayMessage(const std::string& message) { return message; }"),
                   "serial build must show service messages unchanged")
        else:
            # The trust error is the selection key, compared once; no displayed text may name USB.
            usb = [lit for lit in re.findall(r'"((?:[^"\\]|\\.)*)"', raw) if "USB" in lit]
            u.need(usb == [LAN_TRUST_ERROR], f"USB guidance without the serial channel: {usb}")
        u.problems += lan_render_problems(raw, serial, workdir)
    else:
        u.absent(r"\b(LanOnboardingService|lan_onboarding)\b", "disabled LAN referenced")
    return u.problems


SOURCE_MUTATIONS = (
    # (unit, original, mutated, lan, serial, release)
    (BIGSMART_MAIN, "        lan_onboarding_service.PumpInternalStackWork();\n", "", True, True, False),
    (BIGSMART_MAIN, "#if RODAKOS_BIGSMART_HAS_LAN_ONBOARDING\n        lan_onboarding_service."
     "PumpInternalStackWork();\n#endif\n", "        lan_onboarding_service.PumpInternalStackWork();\n",
     False, True, False),
    (BIGSMART_MAIN, "    services.SetLanOnboarding(&lan_onboarding_service);\n", "", True, False, False),
    (BIGSMART_MAIN, "        unified_mqtt_service.RequestCredentialRefresh();\n    });\n    services.",
     "    });\n    services.", True, True, False),
    (BIGSMART_MAIN, "    ctx.start_serial_provisioning = [](void* svc) {\n        return static_cast<"
     "rodakos::SerialProvisioningService*>(svc)->Start();\n    };\n", "", False, True, False),
    (BIGSMART_MAIN, "\n        rodakos::PumpReleaseTestDiagnostics();\n", "\n", True, True, True),
    (BIGSMART_MAIN, "        .serial_provisioning = &serial_provisioning_service,\n",
     "        .serial_provisioning = nullptr,\n", True, True, True),
    (BIGSMART_MAIN, "#ifdef RODAKOS_RELEASE_TESTS\n    rodakos::InstallReleaseTestDiagnostics(",
     "#if 1\n    rodakos::InstallReleaseTestDiagnostics(", True, True, False),
    (BIGSMART_MAIN, "    if (!rodakos::SerialProvisioningService::RecoverPendingTransaction(\n"
     "            device_cloud_config_service)) {\n",
     "#if RODAKOS_BIGSMART_HAS_SERIAL_PROVISIONING\n    if (!rodakos::SerialProvisioningService::"
     "RecoverPendingTransaction(\n            device_cloud_config_service)) {\n#else\n    {\n#endif\n",
     True, False, False),
    (STANDARD_RUNTIME, "state.lan_onboarding != nullptr && state.lan_onboarding->PumpInternalStackWork()",
     "state.lan_onboarding->PumpInternalStackWork()", True, True, None),
    (STANDARD_RUNTIME, "    lan_onboarding.SetInternalWorkTask(state.main_task);\n", "", True, False, None),
    (STANDARD_RUNTIME, "            s_mqtt->RequestCredentialRefresh();\n        }\n    });\n    state.lan",
     "        }\n    });\n    state.lan", True, True, None),
    (STANDARD_RUNTIME, "#if RODAKOS_STANDARD_HAS_SERIAL_PROVISIONING\n    boot_ctx.serial_provisioning_ctx",
     "#if 1\n    boot_ctx.serial_provisioning_ctx", True, False, None),
    (STANDARD_RUNTIME, "    if (!rodakos::SerialProvisioningService::RecoverPendingTransaction("
     "*state.cloud_config)) {\n", "#if RODAKOS_STANDARD_HAS_SERIAL_PROVISIONING\n    if (!rodakos::"
     "SerialProvisioningService::RecoverPendingTransaction(*state.cloud_config)) {\n#else\n    if (false) {"
     "\n#endif\n", False, False, None),
    (STANDARD_RUNTIME, "    state.serial_provisioning = &serial_provisioning;\n", "", False, True, None),
    (RELEASE_WIRING, "    if (services.serial_provisioning == nullptr) {\n        ESP_LOGW(TAG, \"RODAKOS_"
     "RELEASE_TESTS active without serial provisioning: no serial commands\");\n        return;\n    }\n",
     "", True, True, None),
    (RELEASE_WIRING, "    if (g_state.lan_onboarding == nullptr) return false;\n", "", True, True, None),
    (RELEASE_WIRING, "    if (g_state.lan_onboarding != nullptr) {\n        serial_provisioning."
     "SetLanOnboardingTestCallback(HandleLanOnboardingTestCommand);\n    }\n",
     "    serial_provisioning.SetLanOnboardingTestCallback(HandleLanOnboardingTestCommand);\n",
     True, True, None),
    (RELEASE_WIRING, "        g_voice_lifecycle_diagnostic = &voice_lifecycle_diagnostic;\n", "", False, False, None),
    (RELEASE_WIRING, "        g_voice_lifecycle_diagnostic->Pump();\n", "", False, True, None),
    (RELEASE_WIRING, "#if RODAKOS_RELEASE_DIAG_HAS_SCREEN_MIRROR\n    if (config.serial_provisioning == nullptr) {",
     "#if 1\n    if (config.serial_provisioning == nullptr) {", False, False, None),
    (STANDARD_RUNTIME, "    if (state.lan_onboarding != nullptr && state.lan_onboarding->PumpInternalStackWork()) {"
     "\n        ran = true;\n    }\n", "", True, False, None),
    (RELEASE_WIRING, "#if RODAKOS_RELEASE_DIAG_HAS_LAN_ONBOARDING && RODAKOS_RELEASE_DIAG_HAS_SERIAL_"
     "PROVISIONING\n", "#if RODAKOS_RELEASE_DIAG_HAS_LAN_ONBOARDING\n", True, False, None),
    (RELEASE_WIRING, "#if RODAKOS_RELEASE_DIAG_HAS_LAN_ONBOARDING\n    g_state.lan_onboarding = services.",
     "#if 1\n    g_state.lan_onboarding = services.", False, True, None),
    (SERIAL_SERVICE, "bool SerialProvisioningService::SetTransactionPending(bool pending) {\n",
     "#if RODAKOS_CLOUD_ENABLE_SERIAL_PROVISIONING\nbool SerialProvisioningService::SetTransactionPending("
     "bool pending) {\n#else\nbool SetTransactionPendingRemoved(bool pending) {\n#endif\n", False, False, None),
    (SETTINGS_CLOUD_PAGE, "guide = CloudAttentionHintZh(diagnostic);",
     "guide = CloudDiagnosticHintZh(diagnostic);", True, False, None),
    (SETTINGS_CLOUD_PAGE, "#if !RODAKOS_SETTINGS_SERIAL_PROVISIONING\n", "#if 0\n", False, False, None),
    # Serial=n trust texts: back to a definitive damage claim or a mandatory reset, a reset not
    # limited to a persistent failure, a reset without its warning, or no check-again advice.
    (SETTINGS_CLOUD_PAGE, "\"暂时无法读取，请稍后再检查\"", "\"记录损坏，需恢复出厂设置\"", True, False, None),
    (SETTINGS_CLOUD_PAGE, "kTrustBrokenTitle = \"无法读取服务器信任记录\"",
     "kTrustBrokenTitle = \"服务器信任记录损坏\"", False, False, None),
    (SETTINGS_CLOUD_PAGE, "title = kTrustBrokenTitle;", "title = \"服务器信任记录损坏\";", True, False, None),
    (SETTINGS_CLOUD_PAGE, "\"可能只是暂时读取失败。请返回后重新打开本页或重启设备再检查。若多次仍如此，可恢复出厂设置，\"",
     "\"无法读取已固定的服务器证书。请恢复出厂设置清除该记录，\"", True, False, None),
    (SETTINGS_CLOUD_PAGE, "若多次仍如此，可恢复出厂设置", "可恢复出厂设置", False, False, None),
    (SETTINGS_CLOUD_PAGE, "\"但会清除 Wi-Fi 等全部设置。\"", "\"\"", False, False, None),
    (SETTINGS_CLOUD_PAGE, "请返回后重新打开本页或重启设备再检查。", "", True, False, None),
    # LAN cannot repair a trust record, in either LAN state: an appended adjacent literal or a
    # suffix on the detail must still be seen.
    (SETTINGS_CLOUD_PAGE, "\"但会清除 Wi-Fi 等全部设置。\";", "\"但会清除 Wi-Fi 等全部设置。\" \"请通过局域网修复。\";",
     True, False, None),
    (SETTINGS_CLOUD_PAGE, "\"但会清除 Wi-Fi 等全部设置。\";", "\"但会清除 Wi-Fi 等全部设置。\" \"请通过局域网修复。\";",
     False, False, None),
    (SETTINGS_CLOUD_PAGE, "\"暂时无法读取，请稍后再检查\";", "\"暂时无法读取，请稍后再检查请通过局域网修复。\";",
     True, False, None),
    (SETTINGS_CLOUD_PAGE, "\"暂时无法读取，请稍后再检查\";", "\"暂时无法读取，请稍后再检查\" \"请通过局域网修复。\";",
     False, False, None),
    (SETTINGS_CLOUD_PAGE, "请用 USB 重新下发服务器信任。\"", "请重新下发服务器信任。\"", True, True, None),
    (SETTINGS_CLOUD_PAGE, "kTrustBrokenTitle = \"服务器信任记录损坏\"", "kTrustBrokenTitle = \"信任记录损坏\"",
     False, True, None),
    (SETTINGS_CLOUD_PAGE, "#if RODAKOS_SETTINGS_LAN_ONBOARDING\n    auto* onboarding",
     "#if 1\n    auto* onboarding", False, True, None),
    # LAN page: every displayed service message, the Serial=n mapping, Serial=y pass-through, and
    # the lockout text, retry eligibility, retry handler and its null guard.
    (SETTINGS_LAN_PAGE, "lv_label_set_text(message, LanDisplayMessage(snapshot.message).c_str());",
     "lv_label_set_text(message, snapshot.message.c_str());", True, False, None),
    (SETTINGS_LAN_PAGE, "                : LanDisplayMessage(snapshot.message);",
     "                : snapshot.message;", True, False, None),
    (SETTINGS_LAN_PAGE, "                ? LanDisplayMessage(snapshot.message) + \"\\n多次",
     "                ? snapshot.message + \"\\n多次", True, False, None),
    # Serial=n mapping: dropped or never matching (missing mapping), widened to any USB mention or
    # to a part of the trust error (a relayed 429 or near match would be replaced), or USB advice.
    (SETTINGS_LAN_PAGE, "    if (message != \"This device already trusts a Rodak server; use USB to change it\") "
     "return message;\n    return \"", "    return message;\n    return \"", True, False, None),
    (SETTINGS_LAN_PAGE, "    if (message != \"This device already trusts a Rodak server; use USB to change it\") "
     "return message;\n", "", True, False, None),
    (SETTINGS_LAN_PAGE, "if (message != \"This device already trusts a Rodak server; use USB to change it\")",
     "if (message != \"This device already trusts a Rodak server\")", True, False, None),
    (SETTINGS_LAN_PAGE, "if (message != \"This device already trusts a Rodak server; use USB to change it\")",
     "if (message.find(\"USB\") == std::string::npos)", True, False, None),
    (SETTINGS_LAN_PAGE, "if (message != \"This device already trusts a Rodak server; use USB to change it\")",
     "if (message.find(\"This device already trusts a Rodak server\") == std::string::npos)",
     True, False, None),
    (SETTINGS_LAN_PAGE, "if (message != \"This device already trusts a Rodak server; use USB to change it\")",
     "if (message.find(\"use USB to change it\") == std::string::npos)", True, False, None),
    (SETTINGS_LAN_PAGE, "if (message != \"This device already trusts a Rodak server; use USB to change it\")",
     "if (message.rfind(\"This device already trusts a Rodak server; use USB to change it\", 0) != 0)",
     True, False, None),
    (SETTINGS_LAN_PAGE, "局域网连接不会更改它。", "请用 USB 更改它。", True, False, None),
    (SETTINGS_LAN_PAGE, "#if RODAKOS_SETTINGS_SERIAL_PROVISIONING\nstd::string LanDisplayMessage",
     "#if 0\nstd::string LanDisplayMessage", True, True, None),
    (SETTINGS_LAN_PAGE, "            if (snapshot.locked_until_ms <= now_ms) {\n",
     "            if (true) {\n", True, False, None),
    (SETTINGS_LAN_PAGE, "            if (snapshot.locked_until_ms <= now_ms) {\n",
     "            if (snapshot.locked_until_ms < now_ms - 1) {\n", True, True, None),
    (SETTINGS_LAN_PAGE, " + \"\\n多次失败，请 1 分钟后再试。\"", "", True, False, None),
    (SETTINGS_LAN_PAGE, "                    if (service != nullptr) service->StartDiscovery();\n"
     "                }, LV_EVENT_CLICKED, this);\n            }\n",
     "                }, LV_EVENT_CLICKED, this);\n            }\n", True, False, None),
    (SETTINGS_LAN_PAGE, "                    if (service != nullptr) service->StartDiscovery();\n"
     "                }, LV_EVENT_CLICKED, this);\n            }\n",
     "                    service->StartDiscovery();\n                }, LV_EVENT_CLICKED, this);\n"
     "            }\n", True, False, None),
)


class CloudLeafSelectionTests(unittest.TestCase):
    temporary: tempfile.TemporaryDirectory

    @classmethod
    def setUpClass(cls):
        cls.temporary = tempfile.TemporaryDirectory(prefix="rodak-cloud-leaf-")
        cls.harness = Path(cls.temporary.name) / "harness.cmake"
        cls.harness.write_text(HARNESS, encoding="utf-8")
        cls.component = ROOT / "components/rodakos_cloud/CMakeLists.txt"

    @classmethod
    def tearDownClass(cls):
        cls.temporary.cleanup()

    def select(self, *, board: str, features: list[str], headless: bool,
               product: str | None = None, target: str = "esp32s3",
               features_csv: str | None = None, config: dict[str, str] | None = None,
               unset: tuple[str, ...] = (), early: bool = False, component: Path | None = None,
               check_requires: bool = True
               ) -> tuple[list[str], subprocess.CompletedProcess, list[str]]:
        out = Path(self.temporary.name) / "selection.txt"
        out.unlink(missing_ok=True)
        csv = ",".join(features) if features_csv is None else features_csv
        defines = {
            "RODAK_TEST_TARGET": target,
            "RODAK_TEST_OUT": out.as_posix(),
            "RODAK_TEST_COMPONENT": (component or self.component).as_posix(),
            "RODAK_TEST_PROP_RODAKOS_BOARD_JSON": (ROOT / board).as_posix(),
            "RODAK_TEST_PROP_RODAKOS_FEATURES_CSV": csv,
            "RODAK_TEST_PROP_RODAKOS_HEADLESS": "ON" if headless else "OFF",
            "RODAK_TEST_UNSET": ";".join(unset),
        }
        for symbol, value in (config or {}).items():
            defines[f"RODAK_TEST_{symbol}"] = value
        if early:
            defines["RODAK_TEST_EARLY"] = "1"
        if product is not None:
            defines["RODAK_TEST_PROP_RODAKOS_PRODUCT_JSON"] = (
                ROOT / "products" / product / "product.json").as_posix()
        command = [CMAKE, *(f"-D{key}={value}" for key, value in defines.items()),
                   "-P", self.harness.as_posix()]
        result = subprocess.run(command, capture_output=True, text=True, timeout=60)
        if result.returncode != 0 or not out.exists():
            return [], result, []
        srcs, requires, definitions = out.read_text(encoding="utf-8").split("\n--\n", 2)
        self.last_requires = requires.split()
        if check_requires:
            self.assertEqual(tuple(self.last_requires), FIXED_REQUIRES[board],
                             f"REQUIRES changed for {board} (early={early}, config={config})")
        return srcs.split(), result, definitions.split()

    def assert_selection(self, srcs: list[str], definitions: list[str], *, inbox_wol: bool,
                         voice: bool, stream_peers: bool = False, appearance: bool | None = None,
                         lan: bool = True, serial: bool = True,
                         inbox: bool | None = None, wol: bool | None = None):
        self.assertTrue(srcs, "rodakos_cloud registered no sources")
        expected_defs = []
        if stream_peers:
            expected_defs.append("PRIVATE:RODAKOS_CLOUD_STREAM_PEERS=1")
        if voice:
            expected_defs.append("PRIVATE:RODAKOS_CLOUD_HAS_VOICE=1")
        if (stream_peers and voice and inbox_wol) if appearance is None else appearance:
            expected_defs.append("PRIVATE:RODAKOS_CLOUD_HAS_APPEARANCE=1")
        self.assertEqual(definitions, expected_defs)
        self.assertEqual(len(srcs), len(set(srcs)), srcs)
        for source in ALWAYS:
            self.assertIn(source, srcs)
        want_inbox = inbox_wol if inbox is None else inbox
        want_wol = inbox_wol if wol is None else wol
        for source in ("phone_os/inbox_model.cc", "phone_os/inbox_service.cc"):
            (self.assertIn if want_inbox else self.assertNotIn)(source, srcs)
        for source in ("phone_os/wake_on_lan_packet.cc", "phone_os/wake_on_lan_service.cc"):
            (self.assertIn if want_wol else self.assertNotIn)(source, srcs)
        for source in VOICE:
            (self.assertIn if voice else self.assertNotIn)(source, srcs)
        for source in STREAM_PEERS:
            (self.assertIn if stream_peers else self.assertNotIn)(source, srcs)
        for source in LAN_ONBOARDING:
            (self.assertIn if lan else self.assertNotIn)(source, srcs)
        for source in SERIAL_CHANNEL:
            (self.assertIn if serial else self.assertNotIn)(source, srcs)
        for source in srcs:
            self.assertTrue((ROOT / "components/rodakos_cloud" / source).is_file(), source)

    def test_every_cloud_source_is_registered_in_the_full_recipe(self):
        srcs, result, definitions = self.select(board=BIGSMART, features=board_features(BIGSMART),
                                                headless=False)
        self.assertEqual(result.returncode, 0, result.stderr)
        on_disk = sorted(p.relative_to(ROOT / "components/rodakos_cloud").as_posix()
                         for p in (ROOT / "components/rodakos_cloud/phone_os").glob("*.cc"))
        self.assertEqual(sorted(srcs), on_disk)
        self.assert_selection(srcs, definitions, inbox_wol=True, voice=True, stream_peers=True)

    def test_full_bigsmart_wiring_keeps_leaves_without_apps_or_voice(self):
        # Non-product, non-headless builds compile main.cc, which wires Inbox, WOL and voice.
        srcs, result, definitions = self.select(board=BIGSMART, features=["ui"], headless=False)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assert_selection(srcs, definitions, inbox_wol=True, voice=True, stream_peers=True)

    def test_headless_boards_drop_all_leaves(self):
        for target, board in HEADLESS_BOARDS:
            with self.subTest(board=board):
                srcs, result, definitions = self.select(
                    board=board, features=board_features(board), headless=True, target=target)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assert_selection(srcs, definitions, inbox_wol=False, voice=False)

    def test_products_follow_their_feature_lists(self):
        for product, board_json in (
            ("env_display_node", HEADLESS_BOARDS[2][1]),
            ("esp32_oled_button_node", HEADLESS_BOARDS[0][1]),
            ("esp32s3_devkitc_psram_node", HEADLESS_BOARDS[2][1]),
        ):
            with self.subTest(product=product):
                srcs, result, definitions = self.select(
                    board=board_json, product=product,
                    features=product_features(product), headless=False)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assert_selection(srcs, definitions, inbox_wol=False, voice=False)

    def test_trimmed_recipes_select_only_their_consumers(self):
        cases = (
            (["ui", "apps"], True, False, False),
            (["iot_kit", "ui", "apps"], True, False, False),
            (["ui", "audio", "voice"], False, True, False),
            (["ui", "audio", "voice", "apps"], True, True, False),
            (["iot_kit"], False, False, False),
            (["ui"], False, False, False),
            (["ui", "jpeg_alloc", "rtc"], False, False, True),
            (["jpeg_alloc", "camera", "rtc"], False, False, True),
        )
        for features, inbox_wol, voice, stream_peers in cases:
            for headless, product in ((True, None), (False, "env_display_node")):
                with self.subTest(features=features, headless=headless, product=product):
                    srcs, result, definitions = self.select(
                        board=HEADLESS_BOARDS[2][1], features=features, headless=headless,
                        product=product)
                    self.assertEqual(result.returncode, 0, result.stderr)
                    self.assert_selection(srcs, definitions, inbox_wol=inbox_wol, voice=voice,
                                          stream_peers=stream_peers)

    def test_channel_leaves_follow_their_independent_symbols(self):
        recipes = (
            dict(board=BIGSMART, features=board_features(BIGSMART), headless=False),
            dict(board=HEADLESS_BOARDS[0][1], features=board_features(HEADLESS_BOARDS[0][1]),
                 headless=True, target="esp32"),
            dict(board=HEADLESS_BOARDS[2][1], product="env_display_node",
                 features=product_features("env_display_node"), headless=False),
        )
        full = {"inbox_wol": True, "voice": True, "stream_peers": True}
        trimmed = {"inbox_wol": False, "voice": False, "stream_peers": False}
        for recipe in recipes:
            for lan, serial in ((True, True), (True, False), (False, True), (False, False)):
                config = dict(zip(CHANNELS, ("y" if lan else "", "y" if serial else "")))
                with self.subTest(board=recipe["board"], product=recipe.get("product"), lan=lan,
                                  serial=serial):
                    srcs, result, definitions = self.select(**recipe, config=config)
                    self.assertEqual(result.returncode, 0, result.stderr)
                    leaves = full if recipe["board"] == BIGSMART else trimmed
                    self.assert_selection(srcs, definitions, **leaves, lan=lan, serial=serial)

    def test_app_leaves_trim_inbox_and_wol_in_cloud(self):
        for messages_on, wol_on in ((True, False), (False, True), (False, False)):
            config = {
                "CONFIG_RODAKOS_APP_MESSAGES": "y" if messages_on else "",
                "CONFIG_RODAKOS_APP_WOL": "y" if wol_on else "",
            }
            with self.subTest(messages=messages_on, wol=wol_on):
                srcs, result, definitions = self.select(
                    board=HEADLESS_BOARDS[2][1], product="env_display_node",
                    features=["ui", "apps"], headless=False, config=config)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assert_selection(srcs, definitions, inbox_wol=False, voice=False,
                                      appearance=False, inbox=messages_on, wol=wol_on)

    def test_early_expansion_registers_every_channel_unit(self):
        # Kconfig has produced nothing yet, so neither a missing nor an off symbol may trim.
        for unset, config in ((CHANNELS, {}), ((), dict.fromkeys(CHANNELS, ""))):
            with self.subTest(unset=unset, config=config):
                srcs, result, definitions = self.select(
                    board=HEADLESS_BOARDS[2][1], features=["iot_kit"], headless=True, early=True,
                    unset=unset, config=config)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assert_selection(srcs, definitions, inbox_wol=False, voice=False)

    def test_missing_channel_symbol_is_fatal_not_disabled(self):
        for symbol in CHANNELS:
            with self.subTest(symbol=symbol):
                _, result, _ = self.select(board=HEADLESS_BOARDS[2][1], features=["iot_kit"],
                                           headless=True, unset=(symbol,))
                self.assertNotEqual(result.returncode, 0)
                # CMake wraps long messages, so compare with whitespace collapsed.
                self.assertIn(f"{symbol} is missing from the resolved sdkconfig",
                              " ".join(result.stderr.split()))

    def test_channel_units_have_no_consumer_outside_their_gates(self):
        # Every unit the channel bools drop must be named only by itself, its channel's service or a
        # caller that tests the same symbol; shared helpers stay in ALWAYS.
        exclusive = {
            "lan": (re.compile(r"\b(LanOnboardingService|TrustSetupSession|TrustSetupHttpRequest|"
                               r"GenerateTrustSetupCode|DeriveTrustSetupKeys|ComputeTrustSetupBinding|"
                               r"SealTrustSetupPayload|OpenTrustSetupPayload)\b|"
                               r"phone_os/(?:lan_onboarding_service|trust_setup_\w+)\.h|"
                               r"\blan_onboarding\(\)"),
                    "CONFIG_RODAKOS_CLOUD_LAN_ONBOARDING",
                    ("components/rodakos_cloud/phone_os/lan_onboarding_service.",
                     "components/rodakos_cloud/phone_os/trust_setup_")),
            # An instance (not the static transaction API) needs the channel's object and units.
            "serial": (re.compile(r"\bSerialConsoleTransport\b|phone_os/serial_console_transport\.h|"
                                  r"\bSerialProvisioningService(?:\s*[*&]|\s+[a-z_]+\s*\()"),
                       "CONFIG_RODAKOS_CLOUD_SERIAL_PROVISIONING",
                       ("components/rodakos_cloud/phone_os/serial_console_transport.",
                        "components/rodakos_cloud/phone_os/serial_provisioning_service.")),
        }
        # Forward declarations, pointer slots and the transaction-only static API link nothing.
        declaration_only = {"rodakos_modules/rodakos_ui/phone_os/phone_services.h",
                            "rodakos_modules/rodakos_release_diag/phone_os/release_test_wiring.h",
                            "rodakos_modules/rodakos_apps/apps/settings/settings_app.h"}
        # A consumer must be one of the units whose preprocessed output the effective wiring tests
        # check for every channel combination; the guard spelling alone proves nothing.
        for relative, text in repo_sources(ROOT):
            if relative in declaration_only:
                continue
            for group, (pattern, symbol, owners) in exclusive.items():
                if pattern.search(text) and not relative.startswith(owners):
                    with self.subTest(relative=relative, group=group):
                        self.assertIn(relative, EFFECTIVE_UNITS)
                        self.assertIn(f"defined({symbol}) && {symbol}", text)

    def test_serial_service_keeps_transaction_recovery_outside_the_channel_guard(self):
        text = (ROOT / "components/rodakos_cloud/phone_os/serial_provisioning_service.cc").read_text(
            encoding="utf-8")
        guard = "#if RODAKOS_CLOUD_ENABLE_SERIAL_PROVISIONING"
        depth, unguarded = 0, []
        for line in text.splitlines():
            stripped = line.strip()
            if stripped == guard:
                depth += 1
            elif stripped.startswith("#if"):
                depth += 1 if depth else 0
            elif stripped == "#endif" and depth:
                depth -= 1
            elif depth == 0:
                unguarded.append(line)
        body = "\n".join(unguarded)
        for definition in ("bool SetPendingTransaction(bool pending)", "bool HasPendingTransaction()",
                           "bool SerialProvisioningService::SetTransactionPending(bool pending)",
                           "bool SerialProvisioningService::RecoverPendingTransaction("):
            self.assertIn(definition, body)
        for definition in ("bool SerialProvisioningService::Start()", "void SerialProvisioningService::Run()",
                           "SerialProvisioningService::SerialProvisioningService("):
            self.assertNotIn(definition, body)
        for runtime in ("main/main.cc", "main/standard_product_runtime.cc"):
            with self.subTest(runtime=runtime):
                runtime_text = (ROOT / runtime).read_text(encoding="utf-8")
                at = runtime_text.index("SerialProvisioningService::RecoverPendingTransaction(")
                opened = [line.strip() for line in runtime_text[:at].splitlines()
                          if line.strip().startswith(("#if", "#endif"))]
                open_guards = []
                for directive in opened:
                    if directive.startswith("#if"):
                        open_guards.append(directive)
                    elif open_guards:
                        open_guards.pop()
                self.assertFalse([g for g in open_guards if "SERIAL_PROVISIONING" in g], open_guards)

    def preprocessed(self, relative: str, *, lan: bool | None, serial: bool | None,
                     defines: tuple[str, ...] = (), text: str | None = None) -> str:
        if CXX is None:
            self.skipTest("no host C++ preprocessor")
        source = (ROOT / relative).read_text(encoding="utf-8") if text is None else text
        return preprocess(relative, source, Path(self.temporary.name), lan=lan, serial=serial,
                          defines=defines)

    def unit_problems(self, relative: str, lan: bool | None, serial: bool | None,
                      release: bool | None, text: str | None = None) -> list[str]:
        if relative == RELEASE_WIRING:
            defines = (
                "RODAKOS_RELEASE_TESTS=1",
                "RODAKOS_RELEASE_DIAG_HAS_UI=1",
                "RODAKOS_RELEASE_DIAG_HAS_DISPLAY_SERVICE=1",
                "RODAKOS_RELEASE_DIAG_HAS_AUDIO=1",
                "RODAKOS_RELEASE_DIAG_HAS_VOICE=1",
                "RODAKOS_RELEASE_DIAG_HAS_CAMERA=1",
                "RODAKOS_RELEASE_DIAG_HAS_RTC=1",
                "CONFIG_RODAKOS_VOICE_LOCAL_WAKE=1",
                "CONFIG_RODAKOS_AUDIO_RECORDER=1",
            )
        else:
            defines = ("RODAKOS_RELEASE_TESTS=1",) if release else ()
        raw = self.preprocessed(relative, lan=lan, serial=serial, defines=defines, text=text)
        if relative == BIGSMART_MAIN:
            return bigsmart_problems(raw, lan, serial, bool(release))
        if relative == STANDARD_RUNTIME:
            return standard_problems(raw, lan, serial)
        if relative == RELEASE_WIRING:
            return release_wiring_problems(raw, lan, serial)
        if relative == SERIAL_SERVICE:
            # Without sdkconfig.h the standalone host build keeps the channel.
            return serial_service_problems(raw, True if serial is None else serial)
        if relative == SETTINGS_CLOUD_PAGE:
            return settings_cloud_problems(raw, lan, serial)
        if relative == SETTINGS_LAN_PAGE:
            return settings_lan_problems(raw, True if lan is None else lan,
                                         True if serial is None else serial, Path(self.temporary.name))
        raise AssertionError(relative)

    def test_bigsmart_wiring_follows_each_channel_combination(self):
        for lan, serial in CHANNEL_COMBOS:
            for release in (False, True):
                with self.subTest(lan=lan, serial=serial, release_tests=release):
                    self.assertEqual(self.unit_problems(BIGSMART_MAIN, lan, serial, release), [])

    def test_bigsmart_wiring_omits_voice_diagnostic_symbols_when_voice_diagnostics_disabled(self):
        feature_defines = (
            "ESP_PLATFORM=1",
            "RODAKOS_FEATURE_IOT_KIT=0",
            "RODAKOS_FEATURE_STORAGE=1",
            "RODAKOS_FEATURE_USB_MSC=1",
            "RODAKOS_FEATURE_JPEG_ALLOC=1",
            "RODAKOS_FEATURE_UI=1",
            "RODAKOS_FEATURE_APPEARANCE=1",
            "RODAKOS_FEATURE_MOTION=1",
            "RODAKOS_FEATURE_AUDIO=1",
            "RODAKOS_FEATURE_VOICE=1",
            "RODAKOS_FEATURE_CAMERA=1",
            "RODAKOS_FEATURE_RTC=1",
            "RODAKOS_FEATURE_APPS=1",
            "CONFIG_RODAKOS_VOICE_LOCAL_WAKE=1",
        )
        trimmed = self.preprocessed(BIGSMART_MAIN, lan=True, serial=True, defines=feature_defines)
        for forbidden in ("voice_serial_diagnostics.h", "voice_wake_echo_diagnostic.h",
                          "HandleVoiceSerialDiagnosticCommand", "StopWakeEchoDiagnostic"):
            self.assertNotIn(forbidden, trimmed)
        self.assertIn("SetBeforeTransportCallback", trimmed)
        self.assertIn("SerialProvisioningService", trimmed)

        enabled = self.preprocessed(BIGSMART_MAIN, lan=True, serial=True,
                                    defines=(*feature_defines, "CONFIG_RODAKOS_VOICE_DIAGNOSTICS=1"))
        for expected in ("voice_serial_diagnostics.h", "voice_wake_echo_diagnostic.h",
                         "HandleVoiceSerialDiagnosticCommand", "StopWakeEchoDiagnostic"):
            self.assertIn(expected, enabled)

    def test_standard_runtime_wiring_follows_each_channel_combination(self):
        for lan, serial in CHANNEL_COMBOS:
            with self.subTest(lan=lan, serial=serial):
                self.assertEqual(self.unit_problems(STANDARD_RUNTIME, lan, serial, None), [])

    def test_release_diagnostics_follow_each_channel_combination(self):
        for lan, serial in CHANNEL_COMBOS:
            with self.subTest(lan=lan, serial=serial):
                self.assertEqual(self.unit_problems(RELEASE_WIRING, lan, serial, True), [])

    def test_transaction_marker_and_recovery_survive_without_the_serial_channel(self):
        for lan, serial in CHANNEL_COMBOS:
            with self.subTest(lan=lan, serial=serial):
                self.assertEqual(self.unit_problems(SERIAL_SERVICE, lan, serial, None), [])
        # A standalone host build (no sdkconfig.h) keeps the whole service.
        self.assertEqual(self.unit_problems(SERIAL_SERVICE, None, None, None), [])

    def test_settings_pages_follow_each_channel_combination(self):
        for lan, serial in CHANNEL_COMBOS:
            for page in (SETTINGS_CLOUD_PAGE, SETTINGS_LAN_PAGE):
                with self.subTest(page=page, lan=lan, serial=serial):
                    self.assertEqual(self.unit_problems(page, lan, serial, None), [])

    def test_settings_default_host_build_keeps_both_channels(self):
        # Without sdkconfig.h the pages compile as both-on: LAN offered, USB trust guidance kept.
        self.assertEqual(settings_cloud_problems(
            self.preprocessed(SETTINGS_CLOUD_PAGE, lan=None, serial=None), True, True), [])
        self.assertEqual(settings_lan_problems(
            self.preprocessed(SETTINGS_LAN_PAGE, lan=None, serial=None), True, True,
            Path(self.temporary.name)), [])

    def test_wiring_checks_reject_source_mutations(self):
        for index, (relative, original, mutated, lan, serial, release) in enumerate(SOURCE_MUTATIONS):
            text = (ROOT / relative).read_text(encoding="utf-8")
            with self.subTest(mutation=index, unit=relative, lan=lan, serial=serial):
                self.assertEqual(text.count(original), 1, original)
                self.assertEqual(self.unit_problems(relative, lan, serial, release), [])
                self.assertNotEqual(
                    self.unit_problems(relative, lan, serial, release,
                                       text=text.replace(original, mutated)), [])

    def test_configured_requires_mutation_is_rejected(self):
        component = Path(self.temporary.name) / "rodakos_cloud_mutated.cmake"
        text = self.component.read_text(encoding="utf-8")
        trimmed = "if(NOT CONFIG_RODAKOS_CLOUD_SERIAL_PROVISIONING)\n"
        self.assertEqual(text.count(trimmed), 1)
        component.write_text(text.replace(
            trimmed, trimmed + "    list(REMOVE_ITEM _rodak_cloud_requires esp_driver_uart)\n"),
            encoding="utf-8")
        config = dict(zip(CHANNELS, ("y", "")))
        srcs, result, _ = self.select(board=BIGSMART, features=board_features(BIGSMART), headless=False,
                                      config=config, component=component, check_requires=False)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertTrue(srcs)
        self.assertNotEqual(tuple(self.last_requires), FIXED_REQUIRES[BIGSMART])
        _, result, _ = self.select(board=BIGSMART, features=board_features(BIGSMART), headless=False,
                                   config=config, check_requires=False)
        self.assertEqual(tuple(self.last_requires), FIXED_REQUIRES[BIGSMART])

    def test_requires_are_fixed_across_early_and_configured_channel_passes(self):
        for board, target in BOARD_TARGETS:
            features = board_features(board)
            for early in (True, False):
                for lan, serial in CHANNEL_COMBOS:
                    config = dict(zip(CHANNELS, ("y" if lan else "", "y" if serial else "")))
                    with self.subTest(board=board, early=early, lan=lan, serial=serial):
                        _, result, _ = self.select(board=board, features=features,
                                                   headless=board != BIGSMART, target=target,
                                                   config=config, early=early)
                        self.assertEqual(result.returncode, 0, result.stderr)

    def test_feature_names_match_whole_entries(self):
        for csv in ("apps_extra,voiceless", "ui,app", "ui,voice_wake", "ui,rtc_extra,webrtc"):
            with self.subTest(csv=csv):
                srcs, result, definitions = self.select(
                    board=HEADLESS_BOARDS[2][1], features=[], features_csv=csv, headless=True)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assert_selection(srcs, definitions, inbox_wol=False, voice=False)

    def test_missing_feature_property_is_fatal(self):
        _, result, _ = self.select(board=HEADLESS_BOARDS[2][1], features=[], features_csv="",
                                   headless=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("RODAKOS_FEATURES_CSV", result.stderr)

    def test_leaf_consumers_stay_inside_their_gates(self):
        self.assertEqual(leaf_gate_violations(repo_sources(ROOT)), [])

    def test_shared_contract_header_may_only_declare_the_builders(self):
        header = (ROOT / SHARED_CONTRACT_HEADER).read_text(encoding="utf-8")
        self.assertEqual(sorted(m.group(1) for m in BUILDER_DECLARATION.finditer(header)),
                         sorted(VOICE_BUILDERS))
        self.assertEqual(leaf_gate_violations([(SHARED_CONTRACT_HEADER, header)]), [])

        def with_inline(body: str) -> list[tuple[str, str]]:
            mutated = header.replace("}  // namespace rodakos", body + "}  // namespace rodakos")
            self.assertNotEqual(mutated, header)
            return leaf_gate_violations([(SHARED_CONTRACT_HEADER, mutated)])

        legacy = ("inline VoiceTransportFailure Leak(int code) {\n"
                  "    return ClassifyVoiceWebsocketCloseFailure(code, 0);\n}\n")
        self.assertEqual(with_inline(legacy), [(SHARED_CONTRACT_HEADER, "voice")])
        for body in (
            'inline std::string Leak() { return BuildRealtimeVoiceWakeMessage("s", "w"); }\n',
            "inline auto* const kLeak = &BuildRealtimeVoiceMcpMessage;\n",
            "std::string BuildRealtimeVoiceMcpMessage(const std::string& session_id,\n"
            "                                         const std::string& payload);\n",
            "std::string Leak(const std::string& m = BuildRealtimeVoiceInputMessage(\"a\", {}));\n",
        ):
            with self.subTest(body=body):
                self.assertEqual(with_inline(body), [(SHARED_CONTRACT_HEADER, "voice_builders")])
        defined = header.replace("const std::string& payload);",
                                 "const std::string& payload) { return payload; }")
        self.assertNotEqual(defined, header)
        self.assertEqual(leaf_gate_violations([(SHARED_CONTRACT_HEADER, defined)]),
                         [(SHARED_CONTRACT_HEADER, "voice_builders")])

    def test_ordinary_consumers_of_voice_leaves_are_rejected(self):
        consumer = "components/rodakos_cloud/phone_os/mqtt_light_effect.cc"
        for body, group in (
            ("auto f = ClassifyVoiceWebsocketErrorFailure(0, 0);", "voice"),
            ("NoopVoiceAssistantTransport transport;", "voice"),
            ('auto m = BuildRealtimeVoiceWakeMessage("s", "w");', "voice_builders"),
            ("std::string BuildRealtimeVoiceMcpMessage(const std::string& session_id,\n"
             "                                         const std::string& payload);",
             "voice_builders"),
        ):
            with self.subTest(body=body):
                self.assertEqual(leaf_gate_violations([(consumer, body)]), [(consumer, group)])
        for relative in ("components/rodakos_cloud/phone_os/voice_assistant_transport.cc",
                         "rodakos_modules/rodakos_ui/phone_os/phone_services.h"):
            with self.subTest(relative=relative):
                self.assertEqual(
                    leaf_gate_violations([(relative, "auto m = BuildRealtimeVoiceWakeMessage();")]),
                    [(relative, "voice_builders")])
        self.assertEqual(leaf_gate_violations([
            ("components/rodakos_cloud/phone_os/realtime_voice_only.cc",
             "std::string BuildRealtimeVoiceWakeMessage();"),
            ("rodakos_modules/rodakos_voice/phone_os/realtime_voice_transport.cc",
             "BuildRealtimeVoiceWakeMessage(); ClassifyVoiceWebsocketCloseFailure(0, 0);"),
        ]), [])

    def test_outbound_voice_builders_live_only_in_the_voice_leaf(self):
        # The shared contract unit links into every recipe, so its merged strings reach non-voice
        # images even when the linker drops the builder code.
        builders = re.compile(r"^std::string (BuildRealtimeVoice\w+Message)\(", re.MULTILINE)
        phone_os = ROOT / "components/rodakos_cloud/phone_os"
        shared = (phone_os / "realtime_voice_contract.cc").read_text(encoding="utf-8")
        leaf = (phone_os / "realtime_voice_only.cc").read_text(encoding="utf-8")
        self.assertEqual(builders.findall(shared), [])
        for literal in ('"device_vad_epoch"', '"turn_accepted"', '"turn_progress"', '"local-stop"'):
            self.assertNotIn(literal, shared)
            self.assertIn(literal, leaf)
        self.assertEqual(sorted(builders.findall(leaf)), sorted(
            f"BuildRealtimeVoice{name}Message"
            for name in ("SessionOpen", "SessionEnd", "Input", "Wake", "PlaybackAbort", "Vad", "Mcp")))
        self.assertNotIn("bool IsKnownVadStrategy", leaf)

    def test_apps_and_voice_components_require_rodakos_cloud(self):
        for component in ("rodakos_apps", "rodakos_voice"):
            with self.subTest(component=component):
                text = (ROOT / "rodakos_modules" / component / "CMakeLists.txt").read_text(encoding="utf-8")
                self.assertRegex(text, r"\brodakos_cloud\b")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cmake", default=CMAKE)
    parser.add_argument("--root", type=Path, default=ROOT)
    args, test_args = parser.parse_known_args()
    CMAKE = args.cmake
    ROOT = args.root.resolve()
    unittest.main(argv=[__file__, *test_args])
