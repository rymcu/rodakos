"""Require the complete Camera lifecycle regressions to reject isolated production-source mutations."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import sys as _rodak_sys
_RODAK_TOOLS = str(Path(__file__).resolve().parents[2] / 'tools')
if _RODAK_TOOLS not in _rodak_sys.path:
    _rodak_sys.path.insert(0, _RODAK_TOOLS)
from rodak_paths import resolve_source  # noqa: E402

import re
import subprocess


ROOT = Path(__file__).resolve().parents[2]
SOURCE = resolve_source("phone_os/webrtc_camera_service.cc", ROOT)
TEST_DIRECTORY = ROOT / "tests/display_control_ack_service"
TEST_SOURCE = "tests/display_control_ack_service/camera_lifecycle_test.cc"
EXECUTABLE = "rodakos_display_control_ack_service_tests"
FAILURE_COUNT = "1 tests, 1 failures"
TEST_NAME = re.compile(r'RODAK_TEST\("([^"\\]*)"\)')
CHECK_STATEMENT = re.compile(r"\s*RODAK_CHECK(_FALSE|_EQ|_NE)?\((.*)\);")
FAIL_LOCATION = re.compile(r"(?P<file>\S+):(?P<line>[1-9][0-9]*): (?P<check>check failed: .+)")
SANITIZER_MARKER = re.compile(r"Sanitizer|runtime error:|^SUMMARY: |^==", re.MULTILINE)
TSAN_EXIT_CODE = 66
TSAN_WARNING = re.compile(r"^WARNING: ThreadSanitizer: (?P<kind>[^(]+?) \(", re.MULTILINE)
TSAN_SERVICE_FRAME = re.compile(r"rodakos::WebRtcCameraService::(\w+)\(.*/webrtc_camera_service\.cc:[1-9][0-9]*")
TSAN_LOCK = re.compile(r"(?:std::(?:lock_guard|unique_lock)<std::recursive_mutex> \w+\()?(?:service->)?(mutex_|peer_api_mutex_)")
# These variants restore a peer close, or a service lock acquisition, inside Start's outer service
# lock while another path takes the peer API lock first. Under TSan the inversion is an expected
# second symptom; its report must name both Camera locks and only Camera frames in this variant's
# mutated source. Every other variant must stay free of sanitizer output in every build mode.
TSAN_LOCK_INVERSION = frozenset({
    "first-reentrant-stop-ignores-start-placeholder",
    "cancelled-start-closes-under-lock",
})

VARIANTS = [
    ("terminal-callback-under-lock",
     "    if (callback) {\n        callback(terminal_state);\n    }\n",
     "    {\n        std::lock_guard<std::recursive_mutex> lock(mutex_);\n"
     "        if (callback) callback(terminal_state);\n    }\n",
     "camera terminal callback runs outside", "check failed: answered"),
    ("finish-stop-destroys-signaling-under-lock",
     "            signaling = std::move(signaling_callback_);\n            signaling_callback_ = {};\n",
     "            signaling_callback_ = {};\n",
     "camera terminal callback targets are released",
     "check failed: signal_probe->service_free.load() == 1"),
    ("first-reentrant-stop-ignores-start-placeholder",
     "        if (start_owner_ != nullptr) {\n            // peer_retirement_",
     "        if (false) {\n            // peer_retirement_",
     "camera first Start cancelled inside SDK NEW_CONNECTION",
     "check failed: !(probe.closed_at_reentrant_stop.load())"),
    ("second-reentrant-stop-joins-reclaimed-ticket",
     "        if (start_owner_ != nullptr) {\n            // peer_retirement_",
     "        if (false) {\n            // peer_retirement_",
     "camera second Start cancelled inside SDK NEW_CONNECTION",
     "check failed: !(result.stop_returned_early)"),
    ("no-deferred-cancel-after-sdk", "    if (stop_requested_) {\n        // A callback inside",
     "    if (false) {\n        // A callback inside",
     "camera first Start cancelled inside SDK NEW_CONNECTION", "check failed: !(result.started)"),
    ("cancelled-start-closes-under-lock",
     "        lock.unlock();\n        FinishStop();\n        return false;",
     "        FinishStop();\n        return false;",
     "camera first Start cancelled inside SDK NEW_CONNECTION", "check failed: result.answered"),
    ("failed-sdk-drops-cancel", "    if (stop_requested_) {\n        // A callback inside",
     "    if (stop_requested_ && connection_ret == ESP_PEER_ERR_NONE) {\n        // A callback inside",
     "camera Start cancelled inside a failing SDK NEW_CONNECTION",
     "check failed: probe.terminal.load() == 1u"),
    ("external-stop-skips-start-generation",
     "while (start_owner_ != nullptr && start_generation_ == generation) {",
     "while (false && generation != 0) {",
     "camera first Start cancelled inside SDK NEW_CONNECTION",
     "check failed: !(result.stop_returned_early)"),
    ("replacement-ignores-start-placeholder",
     "if (closing_ || running_ || peer_task_ != nullptr || start_owner_ != nullptr) {",
     "if (closing_ || running_ || peer_task_ != nullptr) {",
     "camera first Start cancelled inside SDK NEW_CONNECTION",
     "check failed: probe.self_restart.load() == 0"),
    ("open-ignores-revoked-lease", "            } else if (!lease->TryApply(open)) {",
     "            } else if ((open(), false)) {",
     "camera revoked lease refuses a later camera-jpeg open",
     "check failed: !(fixture.service.channel_open_)"),
    ("failed-start-destroys-state-under-lock",
     "        StateCallback state = std::move(state_callback_);\n        state_callback_ = {};\n",
     "        StateCallback state;\n        state_callback_ = {};\n",
     "camera startup failures release callbacks",
     "check failed: state_probe->service_free.load() == 1"),
    ("open-no-mem-keeps-lease",
     '        peer_resources_.Log(TAG, "start-failed-cleanup", open_ret);\n        release_start();\n',
     '        peer_resources_.Log(TAG, "start-failed-cleanup", open_ret);\n        release_start();\n'
     "        stream_lease_ = config.stream_lease;\n",
     "camera startup failures release callbacks", "check failed: fixture.lease.use_count() == 2"),
    ("task-oom-keeps-start-placeholder",
     '        peer_resources_.Log(TAG, "start-failed-cleanup", ESP_PEER_ERR_NO_MEM);\n        release_start();\n',
     '        peer_resources_.Log(TAG, "start-failed-cleanup", ESP_PEER_ERR_NO_MEM);\n        release_start();\n'
     "        start_owner_ = xTaskGetCurrentTaskHandle();\n",
     "camera startup failures release callbacks", "check failed: retried"),
    # A cancelled generation settles before its callback targets and lease are destroyed.
    ("cancel-settles-before-target-destruction",
     "            callback = {};\n            signaling = {};\n            lease.reset();\n", "",
     "camera cancelled Start keeps its generation until its callback targets",
     "check failed: !(probe.stopped_while_destroying)"),
    # A published task's generation settles before its callback targets and lease are destroyed.
    ("published-task-settles-before-target-destruction",
     "            callback = {};\n            signaling = {};\n            lease.reset();\n", "",
     "camera published task JPEG failure keeps its generation",
     "check failed: probe.replaced == 0"),
    # Settlement is skipped while a throwing terminal callback unwinds FinishStop.
    ("settle-skipped-when-terminal-callback-throws",
     "        ~SettleGuard() {\n",
     "        ~SettleGuard() {\n            if (std::uncaught_exceptions() != 0) return;\n",
     "camera terminal callback exception still unbinds",
     "check failed: service.start_owner_ == nullptr"),
    # A failed Start clears its placeholder before its callback targets and lease are destroyed.
    ("failed-start-clears-placeholder-before-release",
     "        stream_lease_.reset();\n        lock.unlock();\n",
     "        stream_lease_.reset();\n        start_owner_ = nullptr;\n        lock.unlock();\n",
     "camera failed preview keeps its generation until its callback targets",
     "check failed: probe.replaced == 0"),
    # A JPEG startup failure stops whichever session is current instead of its own generation.
    ("jpeg-failure-stops-current-session",
     "        own_generation.Join();\n        return false;\n",
     "        Stop();\n        return false;\n",
     "camera JPEG startup failure settles only its own generation",
     "check failed: !(replacement_was_closed)"),
]


class EvidenceError(Exception):
    pass


def split_operands(expression):
    depth = 0
    for index, character in enumerate(expression):
        if character in "([{":
            depth += 1
        elif character in ")]}":
            depth -= 1
        elif character == "," and depth == 0:
            return expression[:index].strip(), expression[index + 1:].strip()
    return None


def rendered_check(statement):
    """Return the message test_framework.h reports for a one-line check statement."""
    match = CHECK_STATEMENT.fullmatch(statement)
    if not match:
        return None
    kind, expression = match[1], match[2].strip()
    if kind is None:
        return f"check failed: {expression}"
    if kind == "_FALSE":
        return f"check failed: !({expression})"
    operands = split_operands(expression)
    if not operands:
        return None
    return f"check failed: {operands[0]} {'==' if kind == '_EQ' else '!='} {operands[1]}"


def full_test_name(test_filter):
    # The runner's --filter is a substring match; resolve it to the one registered test it selects.
    names = [name for path in sorted(TEST_DIRECTORY.glob("*.cc"))
             for name in TEST_NAME.findall(path.read_text(encoding="utf-8"))]
    selected = [name for name in names if test_filter in name]
    if len(selected) != 1:
        raise RuntimeError(f"Reviewed test filter does not select exactly one test: {test_filter}")
    return selected[0]


def require_functional_failure(lines, test_name, failure, test_lines):
    # The one [FAIL] line must name the selected test and point at a check statement in the current
    # Camera test source that renders exactly the expected message.
    failures = [line for line in lines if line.startswith("[FAIL]")]
    if len(failures) != 1:
        raise EvidenceError(f"expected one [FAIL] line, found {len(failures)}")
    prefix = f"[FAIL] {test_name}: "
    match = FAIL_LOCATION.fullmatch(failures[0][len(prefix):]) if failures[0].startswith(prefix) else None
    if not match or match["check"] != failure or not match["file"].endswith("/" + TEST_SOURCE):
        raise EvidenceError(f"[FAIL] line is not the exact expected assertion: {failures[0]}")
    site = int(match["line"])
    if site > len(test_lines) or rendered_check(test_lines[site - 1]) != failure:
        raise EvidenceError(f"[FAIL] location is not a check statement for this assertion: {failures[0]}")
    counts = [line for line in lines if re.fullmatch(r"[0-9]+ tests, [0-9]+ failures", line)]
    if counts != [FAILURE_COUNT] or any(line.startswith("[PASS]") for line in lines):
        raise EvidenceError(f"expected exactly one '{FAILURE_COUNT}' line and no pass, found {counts}")
    return site


def require_lock_inversion(output, name, mutated_lines):
    """Every report must be a lock-order inversion between the two Camera locks, in Camera frames."""
    kinds = [match["kind"] for match in TSAN_WARNING.finditer(output)]
    if not kinds:
        raise EvidenceError("expected a TSan lock-order-inversion report")
    if set(kinds) != {"lock-order-inversion"}:
        raise EvidenceError(f"unexpected TSan report kinds: {sorted(set(kinds))}")
    frames = [match for match in TSAN_SERVICE_FRAME.finditer(output)]
    if not frames:
        raise EvidenceError("TSan report has no WebRtcCameraService frame")
    sites = []
    for line in output.splitlines():
        found = re.search(r"rodakos::WebRtcCameraService::(\w+)\(.* (\S+/webrtc_camera_service\.cc):([1-9][0-9]*)", line)
        if not found:
            continue
        if not found[2].endswith(f"/{name}/webrtc_camera_service.cc"):
            raise EvidenceError(f"frame is not in this variant's mutated source: {line.strip()}")
        sites.append((found[1], int(found[3])))
    locks = set()
    for _, line in sites:
        statement = mutated_lines[line - 1] if line <= len(mutated_lines) else ""
        lock = TSAN_LOCK.search(statement)
        if lock and "lock" in statement:
            locks.add(lock[1])
    if locks != {"mutex_", "peer_api_mutex_"}:
        raise EvidenceError(f"inversion does not resolve to both Camera locks: {sorted(locks)}")
    return {"reports": len(kinds), "camera_frames": sorted({method for method, _ in sites}),
            "locks": sorted(locks)}


def tsan_continue_environment():
    environment = dict(os.environ)
    options = environment.get("TSAN_OPTIONS", "")
    environment["TSAN_OPTIONS"] = (options + ":" if options else "") + "halt_on_error=0"
    return environment


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--c-flags", default="")
    parser.add_argument("--cxx-flags", default="")
    parser.add_argument("--link-flags", default="")
    parser.add_argument("--only", action="append", default=[], help="run only the named variant")
    args = parser.parse_args()
    before = SOURCE.read_bytes()
    source = before.decode().replace("\r\n", "\n")
    test_before = (ROOT / TEST_SOURCE).read_bytes()
    test_lines = test_before.decode().replace("\r\n", "\n").split("\n")
    tsan_build = "-fsanitize=thread" in args.cxx_flags
    selected = [variant for variant in VARIANTS if not args.only or variant[0] in args.only]
    if args.only and len(selected) != len(set(args.only)):
        raise RuntimeError("Unknown variant requested")
    args.output.mkdir(parents=True, exist_ok=True)
    report = {"production_sha256": hashlib.sha256(before).hexdigest(), "negative_controls": []}
    for name, original, replacement, test_filter, failure in selected:
        if source.count(original) != 1:
            raise RuntimeError(f"Reviewed mutation boundary drifted: {name}")
        directory = args.output / name
        directory.mkdir(parents=True, exist_ok=True)
        mutated = directory / "webrtc_camera_service.cc"
        mutated_source = source.replace(original, replacement, 1)
        mutated.write_text(mutated_source, encoding="utf-8", newline="\n")
        build = directory / "build"
        commands = [
            ["cmake", "-S", str(TEST_DIRECTORY), "-B", str(build), "-G", "Ninja",
             "-DCMAKE_BUILD_TYPE=Debug", "-DRODAK_CAMERA_NEGATIVE_SOURCE=" + str(mutated.resolve()),
             "-DCMAKE_C_FLAGS=" + args.c_flags, "-DCMAKE_CXX_FLAGS=" + args.cxx_flags,
             "-DCMAKE_EXE_LINKER_FLAGS=" + args.link_flags],
            ["cmake", "--build", str(build), "-j", "2"]]
        for index, command in enumerate(commands):
            result = subprocess.run(command, capture_output=True, text=True, timeout=180)
            (directory / f"build-{index}.log").write_text(result.stdout + result.stderr, encoding="utf-8")
            if result.returncode != 0:
                raise RuntimeError(f"Negative build failed, not a detected regression: {name}")
        observe_inversion = tsan_build and name in TSAN_LOCK_INVERSION
        rejected = f"Negative control did not fail through its intended assertion: {name}"
        try:
            result = subprocess.run([str(build / EXECUTABLE), "--filter", test_filter],
                                    capture_output=True, text=True, timeout=30,
                                    env=tsan_continue_environment() if observe_inversion else None)
        except subprocess.TimeoutExpired as error:
            partial = "".join(part.decode(errors="replace") if isinstance(part, bytes) else part or ""
                              for part in (error.stdout, error.stderr))
            (directory / "result.log").write_text(partial, encoding="utf-8")
            raise RuntimeError(f"{rejected}\ntimed out after {error.timeout}s\n{partial}") from error
        output = result.stdout + result.stderr
        (directory / "result.log").write_text(output, encoding="utf-8")
        test_name = full_test_name(test_filter)
        inversion = None
        try:
            failure_line = require_functional_failure(output.splitlines(), test_name, failure, test_lines)
            if observe_inversion:
                if result.returncode != TSAN_EXIT_CODE:
                    raise EvidenceError(f"expected TSan exit {TSAN_EXIT_CODE}, got {result.returncode}")
                inversion = require_lock_inversion(output, name, mutated_source.split("\n"))
            else:
                if result.returncode != 1:
                    raise EvidenceError(f"expected exit 1, got {result.returncode}")
                if SANITIZER_MARKER.search(output):
                    raise EvidenceError("unexpected sanitizer diagnostic")
        except EvidenceError as error:
            raise RuntimeError(f"{rejected}\n{error}\n{output}") from None
        report["negative_controls"].append({
            "variant": name, "detected": True,
            "source_sha256": hashlib.sha256(mutated.read_bytes()).hexdigest(),
            "test_filter": test_filter, "test_name": test_name, "expected_failure": failure,
            "failure_line": failure_line, "returncode": result.returncode,
            "tsan_lock_order_inversion": inversion})
        print(f"Detected {name}", flush=True)
    if SOURCE.read_bytes() != before:
        raise RuntimeError("Production source changed during negative controls")
    if (ROOT / TEST_SOURCE).read_bytes() != test_before:
        raise RuntimeError("Test source changed during negative controls")
    (args.output / "negative-results.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(f"{len(selected)} camera lifecycle negative controls detected; production source unchanged")


if __name__ == "__main__":
    main()
