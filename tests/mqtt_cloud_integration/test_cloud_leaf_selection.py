"""Evaluate the real rodakos_cloud CMakeLists.txt for each Stage A recipe.

The ESP-IDF build functions are replaced by small CMake stubs, so the test needs only `cmake -P`
and checks the exact SRCS list the component would register. Consumers are found by scanning the
real sources, so a new caller of a leaf outside its gate fails here before it fails at link time.
"""
from __future__ import annotations

import argparse
import json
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

HARNESS = r"""
cmake_minimum_required(VERSION 3.20)
set(IDF_TARGET "${RODAK_TEST_TARGET}")
if(DEFINED RODAK_TEST_EARLY)
    set(CMAKE_BUILD_EARLY_EXPANSION 1)
endif()
# A sdkconfig.cmake-style value: "y" on, "" off; RODAK_TEST_UNSET names a symbol left missing.
foreach(_symbol IN ITEMS CONFIG_RODAKOS_CLOUD_LAN_ONBOARDING CONFIG_RODAKOS_CLOUD_SERIAL_PROVISIONING)
    if(NOT _symbol IN_LIST RODAK_TEST_UNSET)
        if(DEFINED RODAK_TEST_${_symbol})
            set(${_symbol} "${RODAK_TEST_${_symbol}}")
        else()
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
               unset: tuple[str, ...] = (), early: bool = False
               ) -> tuple[list[str], subprocess.CompletedProcess, list[str]]:
        out = Path(self.temporary.name) / "selection.txt"
        out.unlink(missing_ok=True)
        csv = ",".join(features) if features_csv is None else features_csv
        defines = {
            "RODAK_TEST_TARGET": target,
            "RODAK_TEST_OUT": out.as_posix(),
            "RODAK_TEST_COMPONENT": self.component.as_posix(),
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
        srcs, _, definitions = out.read_text(encoding="utf-8").split("\n--\n", 2)
        return srcs.split(), result, definitions.split()

    def assert_selection(self, srcs: list[str], definitions: list[str], *, inbox_wol: bool,
                         voice: bool, stream_peers: bool = False, lan: bool = True,
                         serial: bool = True):
        self.assertTrue(srcs, "rodakos_cloud registered no sources")
        # The handler calls into the peer unit only under the same predicate that links it.
        self.assertEqual(definitions,
                         ["PRIVATE:RODAKOS_CLOUD_STREAM_PEERS=1"] if stream_peers else [])
        self.assertEqual(len(srcs), len(set(srcs)), srcs)
        for source in ALWAYS:
            self.assertIn(source, srcs)
        for source in INBOX_WOL:
            (self.assertIn if inbox_wol else self.assertNotIn)(source, srcs)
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
        for relative, text in repo_sources(ROOT):
            if relative in declaration_only:
                continue
            for group, (pattern, symbol, owners) in exclusive.items():
                if pattern.search(text) and not relative.startswith(owners):
                    with self.subTest(relative=relative, group=group):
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
        for literal in ('"device_vad_epoch"', '"turn_accepted"', '"turn_progress"'):
            self.assertNotIn(literal, shared)
            self.assertIn(literal, leaf)
        self.assertEqual(sorted(builders.findall(leaf)), sorted(
            f"BuildRealtimeVoice{name}Message"
            for name in ("SessionOpen", "Input", "Wake", "PlaybackAbort", "Vad", "Mcp")))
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
