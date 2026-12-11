"""Require real full-TU regressions to reject isolated production-source mutations."""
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
SOURCE = resolve_source("phone_os/webrtc_display_service.cc", ROOT)
TEST_DIRECTORY = ROOT / "tests/display_control_ack_service"
TEST_SOURCE = "tests/display_control_ack_service/display_control_ack_service_test.cc"
# These variants restore the 984947e close inside Start's outer service lock. Under TSan that
# inverts the peer API lock order, so its report is a second, expected symptom of the variant.
# Each cycle is pinned as two (held, acquired) edges. A lock is named by the statement at the
# reported line of the mutated source; the chain lists service frames innermost first. Every
# frame line must also fall inside the named method's definition in that mutated source, so a
# same-named lock taken by another method, or a frame from a stale or mismatched build, is not
# counted as the variant's target edge.
TSAN_LOCK_INVERSION = {
    "reentrant-stop-ignores-start-placeholder": frozenset({
        (("mutex_", ("Start",)),
         ("peer_api_mutex_", ("FinishStop", "Stop", "EmitState", "OnPeerState", "Start"))),
        (("peer_api_mutex_", ("FinishStop", "Start")), ("mutex_", ("FinishStop", "Start"))),
    }),
    "cancelled-start-closes-under-lock": frozenset({
        (("mutex_", ("Start",)), ("peer_api_mutex_", ("FinishStop", "Start"))),
        (("peer_api_mutex_", ("HandleRemoteMessage",)), ("mutex_", ("HandleRemoteMessage",))),
    }),
}
TSAN_EXIT_CODE = 66
FAILURE_COUNT = "1 tests, 1 failures"
FAIL_LOCATION = re.compile(r"(?P<file>\S+):(?P<line>[1-9][0-9]*): (?P<check>check failed: .+)")
TEST_NAME = re.compile(r'RODAK_TEST\("([^"\\]*)"\)')
CHECK_STATEMENT = re.compile(r"\s*RODAK_CHECK(_FALSE|_EQ|_NE)?\((.*)\);")
METHOD_DEFINITION = re.compile(r"(?:\S.*\s)?WebRtcDisplayService::((?:~?\w+::)*~?\w+)\(")
SANITIZER_MARKER = re.compile(r"Sanitizer|runtime error:|^SUMMARY: |^==", re.MULTILINE)
TSAN_SEPARATOR = "=================="
TSAN_TOTAL = "ThreadSanitizer: reported 1 warnings"
TSAN_WARNING = re.compile(r"WARNING: ThreadSanitizer: lock-order-inversion \(potential deadlock\) \(pid=[0-9]+\)")
TSAN_SUMMARY = re.compile(r"SUMMARY: ThreadSanitizer: lock-order-inversion \(potential deadlock\) \S+:[0-9]+ in \S+")
TSAN_CYCLE = re.compile(r"  Cycle in lock order graph: (M[0-9]+) \(0x[0-9a-f]+\) => (M[0-9]+) \(0x[0-9a-f]+\) => \1")
TSAN_ACQUIRED = re.compile(r"  Mutex (M[0-9]+) acquired here while holding mutex (M[0-9]+) in (?:thread T[0-9]+|main thread):")
TSAN_PREVIOUS = re.compile(r"  Mutex (M[0-9]+) previously acquired by the same thread here:")
TSAN_CONTEXT = re.compile(r"  (?:Thread T[0-9]+ \(tid=[0-9]+, (?:running|finished)\) created by "
                          r"(?:main thread|thread T[0-9]+) at|Mutex M[0-9]+ \(0x[0-9a-f]+\) created at):")
TSAN_FRAME = re.compile(r"    #[0-9]+ .+")
SERVICE_FRAME = re.compile(r"    #[0-9]+ rodakos::WebRtcDisplayService::(\w+)\(.* "
                           r"(\S+/webrtc_display_service\.cc):([1-9][0-9]*)(?: \(.*)?")
LOCK_STATEMENT = re.compile(r"\s*std::(?:lock_guard|unique_lock)<std::recursive_mutex> \w+\("
                            r"(?:service->)?(mutex_|peer_api_mutex_)\);")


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


def require_functional_failure(lines, test_name, failure, test_lines):
    # The failure must name the one selected test and point at a real check statement in the
    # current test source that renders exactly the expected message. A binary built from another
    # test revision, or a different check with a similar message, then cannot stand in for the
    # reviewed assertion and hide a production regression.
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


def method_ranges(source_lines):
    """Map each WebRtcDisplayService method to the line spans of its definitions."""
    starts = [(index + 1, match[1]) for index, line in enumerate(source_lines)
              if (match := METHOD_DEFINITION.match(line))]
    closes = [index + 1 for index, line in enumerate(source_lines) if line.startswith("}")]
    ranges = {}
    for position, (start, method) in enumerate(starts):
        end = starts[position + 1][0] - 1 if position + 1 < len(starts) else len(source_lines)
        end = min([end] + [close for close in closes if close > start])
        ranges.setdefault(method, []).append((start, end))
    return ranges


def parse_tsan_sections(body, name, source_lines):
    sections = []
    for line in body:
        if not line:
            continue
        header = TSAN_ACQUIRED.fullmatch(line) or TSAN_PREVIOUS.fullmatch(line) or TSAN_CONTEXT.fullmatch(line)
        if header:
            sections.append((header, []))
        elif sections and TSAN_FRAME.fullmatch(line):
            sections[-1][1].append(line)
        else:
            raise EvidenceError(f"unexpected line in TSan report: {line}")
    resolved = []
    methods = method_ranges(source_lines)
    for header, frames in sections:
        if header.re is TSAN_CONTEXT:
            continue
        service = [SERVICE_FRAME.fullmatch(frame) for frame in frames]
        service = [frame for frame in service if frame]
        if not service:
            raise EvidenceError(f"no WebRtcDisplayService frame under: {header.group(0)}")
        for frame in service:
            if not frame[2].endswith(f"/{name}/webrtc_display_service.cc"):
                raise EvidenceError(f"frame is not in this variant's mutated source: {frame.group(0)}")
            line = int(frame[3])
            if not any(start <= line <= end for start, end in methods.get(frame[1], ())):
                raise EvidenceError(f"frame line is outside {frame[1]} in the mutated source: {frame.group(0)}")
        site = int(service[0][3])
        statement = LOCK_STATEMENT.fullmatch(source_lines[site - 1]) if site <= len(source_lines) else None
        if not statement:
            raise EvidenceError(f"innermost service frame is not a service lock statement: {service[0].group(0)}")
        resolved.append((header, (statement[1], tuple(frame[1] for frame in service)), site))
    return resolved


def require_lock_inversion(lines, name, source_lines):
    separators = [index for index, line in enumerate(lines) if line == TSAN_SEPARATOR]
    if len(separators) != 2:
        raise EvidenceError(f"expected one TSan report block, found {len(separators)} separators")
    first, last = separators
    report = lines[first + 1:last]
    outside = lines[:first] + lines[last + 1:]
    markers = [line for line in outside if SANITIZER_MARKER.search(line)]
    if markers != [TSAN_TOTAL]:
        raise EvidenceError(f"sanitizer lines outside the target report: {markers}")
    if len(report) < 3 or not TSAN_WARNING.fullmatch(report[0]) or not TSAN_SUMMARY.fullmatch(report[-1]):
        raise EvidenceError("report is not one complete lock-order-inversion warning and summary")
    cycle = TSAN_CYCLE.fullmatch(report[1])
    if not cycle or cycle[1] == cycle[2]:
        raise EvidenceError("report is not a two-mutex lock order cycle")
    sections = parse_tsan_sections(report[2:-1], name, source_lines)
    if len(sections) != 4:
        raise EvidenceError("cycle needs both acquire stacks and both held stacks (second_deadlock_stack=1)")
    kinds = {}
    edges = set()
    sites = []
    for (acquire_header, acquire_site, acquire_line), (held_header, held_site, held_line) in zip(
            sections[0::2], sections[1::2]):
        if (acquire_header.re is not TSAN_ACQUIRED or held_header.re is not TSAN_PREVIOUS
                or held_header[1] != acquire_header[2]):
            raise EvidenceError("acquire stack is not followed by the stack holding its other mutex")
        for label, (kind, _) in ((acquire_header[1], acquire_site), (held_header[1], held_site)):
            if kinds.setdefault(label, kind) != kind:
                raise EvidenceError(f"{label} resolves to both {kinds[label]} and {kind}")
        edges.add((held_site, acquire_site))
        sites.append({"held_line": held_line, "acquired_line": acquire_line})
    if set(kinds) != {cycle[1], cycle[2]} or len(set(kinds.values())) != 2:
        raise EvidenceError(f"cycle mutexes do not resolve to two distinct service locks: {kinds}")
    if edges != TSAN_LOCK_INVERSION[name]:
        raise EvidenceError(f"lock cycle is not this variant's target edges: {sorted(edges)}")
    return sorted([list(held), list(acquired)] for held, acquired in edges), sites


def require_detection(result, name, test_name, failure, observe_inversion, source_lines, test_lines):
    output = result.stdout + result.stderr
    lines = output.splitlines()
    failure_line = require_functional_failure(lines, test_name, failure, test_lines)
    if not observe_inversion:
        if result.returncode != 1:
            raise EvidenceError(f"expected exit 1, got {result.returncode}")
        if SANITIZER_MARKER.search(output):
            raise EvidenceError("unexpected sanitizer diagnostic")
        return failure_line, [], []
    if result.returncode != TSAN_EXIT_CODE:
        raise EvidenceError(f"expected TSan exit {TSAN_EXIT_CODE}, got {result.returncode}")
    return (failure_line, *require_lock_inversion(lines, name, source_lines))


def full_test_name(test_filter):
    # The runner's --filter is a substring match; resolve it to the one registered test it selects.
    names = [test_name for path in sorted(TEST_DIRECTORY.glob("*.cc"))
             for test_name in TEST_NAME.findall(path.read_text(encoding="utf-8"))]
    selected = [test_name for test_name in names if test_filter in test_name]
    if len(selected) != 1:
        raise RuntimeError(f"Reviewed test filter does not select exactly one test: {test_filter}")
    return selected[0]


def tsan_continue_environment():
    # Only the listed lock-inversion variants continue past their first report, because detection
    # requires the inversion and the variant's own functional assertion. TSan still exits 66 for it.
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
    args = parser.parse_args()
    before = SOURCE.read_bytes()
    source = before.decode().replace("\r\n", "\n")
    test_before = (ROOT / TEST_SOURCE).read_bytes()
    test_lines = test_before.decode().replace("\r\n", "\n").split("\n")
    variants = [
        ("old-preopen-drop", "if (running_ && !stop_requested_) {",
         "if (running_ && channel_open_ && !stop_requested_) {",
         "preopen first JPEG waits", "check failed: video_returned"),
        ("old-clear-retains-capacity", "pending_jpeg_to_release.swap(pending_jpeg_);",
         "pending_jpeg_.clear();", "preopen cancelled handshake returns actual JPEG allocation",
         "check failed: allocation_watches[0].releases.load() == 1u"),
        ("missing-video-final-lease", "!lease || !lease->TryApply([&] { ret = esp_peer_send_data(peer, &frame); })",
         "!([&] { ret = esp_peer_send_data(peer, &frame); return true; })()",
         "JPEG next fragment rejects revoked lease", "check failed: stopped"),
        ("missing-ack-final-lease", "current && lease && lease->TryApply([&] {\n        result = esp_peer_send_data(peer, &response);\n    })",
         "current && lease && ([&] { result = esp_peer_send_data(peer, &response); return true; })()",
         "production peer ACK rejects lease revoked", "check failed: stopped"),
        ("early-ack-lease", "current && lease && lease->TryApply([&] {\n        result = esp_peer_send_data(peer, &response);\n    })",
         "current && rodak_early_lease_admission && ([&] { result = esp_peer_send_data(peer, &response); return true; })()",
         "display ACK revocation during successful JSON encoding", "check failed: host::SentFrames().empty()"),
        ("missing-connect-deadline",
         "if (connect_deadline_us_ != 0 && esp_timer_get_time() >= connect_deadline_us_) {",
         "if (connect_deadline_us_ != 0 && esp_timer_get_time() < 0) {",
         "display deadline without any channel", "check failed: reclaimed"),
        ("deadline-edge-exclusive", "esp_timer_get_time() >= connect_deadline_us_",
         "esp_timer_get_time() > connect_deadline_us_",
         "display deadline without any channel", "check failed: reclaimed"),
        ("control-open-clears-deadline", "service->control_channel_open_ = true;",
         "service->control_channel_open_ = true;\n                service->connect_deadline_us_ = 0;",
         "display deadline with only screen-control",
         "check failed: ConnectDeadline(fixture.service) == deadline_us"),
        ("video-open-keeps-deadline",
         "service->channel_open_ = true;\n                    service->connect_deadline_us_ = 0;",
         "service->channel_open_ = true;",
         "display deadline screen-jpeg open at the last microsecond", "check failed: survived"),
        ("open-ignores-revoked-lease", "const bool admitted = lease && lease->TryApply([&] {",
         "const bool admitted = lease && [&](auto&& open) { open(); return true; }([&] {",
         "display revoked lease refuses a later screen-jpeg open",
         "check failed: !(fixture.service.channel_open_)"),
        ("terminal-callback-under-lock",
         "    if (callback) {\n        callback(terminal_state);\n    }\n    {\n"
         "        std::lock_guard<std::recursive_mutex> lock(mutex_);\n",
         "    {\n        std::lock_guard<std::recursive_mutex> lock(mutex_);\n"
         "        if (callback) callback(terminal_state);\n",
         "display terminal callback runs outside", "check failed: answered"),
        ("reentrant-stop-ignores-start-placeholder",
         "        if (start_owner_ != nullptr) {\n            // peer_retirement_",
         "        if (false) {\n            // peer_retirement_",
         "display first Start cancelled inside SDK NEW_CONNECTION",
         "check failed: !(probe.closed_at_reentrant_stop.load())"),
        ("stop-joins-reclaimed-ticket",
         "        if (start_owner_ != nullptr) {\n            // peer_retirement_",
         "        if (false) {\n            // peer_retirement_",
         "display second Start cancelled inside SDK NEW_CONNECTION",
         "check failed: !(result.stop_returned_early)"),
        ("no-deferred-cancel-after-sdk", "    if (stop_requested_) {\n        // A callback inside",
         "    if (false) {\n        // A callback inside",
         "display first Start cancelled inside SDK NEW_CONNECTION",
         "check failed: !(result.started)"),
        ("cancelled-start-closes-under-lock",
         "        lock.unlock();\n        FinishStop();\n        return false;",
         "        FinishStop();\n        return false;",
         "display first Start cancelled inside SDK NEW_CONNECTION", "check failed: result.answered"),
        ("failed-sdk-drops-cancel", "    if (stop_requested_) {\n        // A callback inside",
         "    if (stop_requested_ && connection_ret == ESP_PEER_ERR_NONE) {\n        // A callback inside",
         "display Start cancelled inside a failing SDK NEW_CONNECTION",
         "check failed: probe.terminal.load() == 1u"),
        ("external-stop-skips-start-generation",
         "while (start_owner_ != nullptr && start_generation_ == generation) {",
         "while (false && generation != 0) {",
         "display first Start cancelled inside SDK NEW_CONNECTION",
         "check failed: !(result.stop_returned_early)"),
        ("replacement-ignores-start-placeholder",
         "if (closing_ || running_ || peer_task_ != nullptr || start_owner_ != nullptr) {",
         "if (closing_ || running_ || peer_task_ != nullptr) {",
         "display first Start cancelled inside SDK NEW_CONNECTION",
         "check failed: probe.self_restart.load() == 0"),
    ]
    args.output.mkdir(parents=True, exist_ok=True)
    report = {"production_sha256": hashlib.sha256(before).hexdigest(), "negative_controls": []}
    for name, original, replacement, test_filter, failure in variants:
        if source.count(original) != 1:
            raise RuntimeError(f"Reviewed mutation boundary drifted: {name}")
        directory = args.output / name
        directory.mkdir(parents=True, exist_ok=True)
        mutated = directory / "webrtc_display_service.cc"
        mutated_source = source.replace(original, replacement, 1)
        if name == "early-ack-lease":
            boundary = "    cJSON* response_json = cJSON_CreateObject();"
            if mutated_source.count(boundary) != 1:
                raise RuntimeError("Reviewed early ACK admission boundary drifted")
            mutated_source = mutated_source.replace(boundary,
                "    const bool rodak_early_lease_admission = lease && lease->IsActive();\n" + boundary, 1)
        mutated.write_text(mutated_source, encoding="utf-8", newline="\n")
        build = directory / "build"
        commands = [
            ["cmake", "-S", str(ROOT / "tests/display_control_ack_service"), "-B", str(build),
             "-DCMAKE_BUILD_TYPE=Debug", "-DRODAK_DISPLAY_NEGATIVE_SOURCE=" + str(mutated.resolve()),
             "-DCMAKE_C_FLAGS=" + args.c_flags, "-DCMAKE_CXX_FLAGS=" + args.cxx_flags,
             "-DCMAKE_EXE_LINKER_FLAGS=" + args.link_flags],
            ["cmake", "--build", str(build), "-j", "2"]]
        for index, command in enumerate(commands):
            result = subprocess.run(command, capture_output=True, text=True, timeout=90)
            (directory / f"build-{index}.log").write_text(result.stdout + result.stderr, encoding="utf-8")
            if result.returncode != 0:
                raise RuntimeError(f"Negative build failed, not a detected regression: {name}")
        executable = build / "rodakos_display_control_ack_service_tests"
        tsan_build = "-fsanitize=thread" in args.cxx_flags
        observe_inversion = tsan_build and name in TSAN_LOCK_INVERSION
        rejected = f"Negative control did not fail through its intended assertion: {name}"
        try:
            result = subprocess.run([str(executable), "--filter", test_filter],
                                    capture_output=True, text=True, timeout=15,
                                    env=tsan_continue_environment() if observe_inversion else None)
        except subprocess.TimeoutExpired as error:
            partial = "".join(part.decode(errors="replace") if isinstance(part, bytes) else part or ""
                              for part in (error.stdout, error.stderr))
            (directory / "result.log").write_text(partial, encoding="utf-8")
            raise RuntimeError(f"{rejected}\ntimed out after {error.timeout}s\n{partial}") from error
        output = result.stdout + result.stderr
        (directory / "result.log").write_text(output, encoding="utf-8")
        test_name = full_test_name(test_filter)
        try:
            failure_line, lock_edges, lock_sites = require_detection(
                result, name, test_name, failure, observe_inversion, mutated_source.split("\n"), test_lines)
        except EvidenceError as error:
            raise RuntimeError(f"{rejected}\n{error}\n{output}") from None
        report["negative_controls"].append({"variant": name, "detected": True,
            "source_sha256": hashlib.sha256(mutated.read_bytes()).hexdigest(),
            "test_filter": test_filter, "test_name": test_name, "expected_failure": failure,
            "failure_line": failure_line, "returncode": result.returncode,
            "tsan_lock_order_inversion": observe_inversion, "tsan_halt_on_error_relaxed": observe_inversion,
            "tsan_lock_edges": lock_edges, "tsan_lock_sites": lock_sites})
        print(f"Detected {name}", flush=True)
    if SOURCE.read_bytes() != before:
        raise RuntimeError("Production source changed during negative controls")
    if (ROOT / TEST_SOURCE).read_bytes() != test_before:
        raise RuntimeError("Test source changed during negative controls")
    (args.output / "negative-results.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(f"{len(variants)} negative controls detected; production source unchanged")


if __name__ == "__main__":
    main()
