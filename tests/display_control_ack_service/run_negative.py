"""Require real full-TU regressions to reject isolated production-source mutations."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess


ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / "main/phone_os/webrtc_display_service.cc"
# These variants restore the 984947e close inside Start's outer service lock. Under TSan that
# inverts the peer API lock order, so its report is a second, expected symptom of the variant.
TSAN_LOCK_INVERSION = frozenset({"reentrant-stop-ignores-start-placeholder", "cancelled-start-closes-under-lock"})
TSAN_EXIT_CODE = 66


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
        result = subprocess.run([str(executable), "--filter", test_filter],
                                capture_output=True, text=True, timeout=15,
                                env=tsan_continue_environment() if observe_inversion else None)
        output = result.stdout + result.stderr
        (directory / "result.log").write_text(output, encoding="utf-8")
        tsan_summaries = re.findall(r"SUMMARY: ThreadSanitizer: ([a-z-]+)", output)
        tsan_expected = (observe_inversion and result.returncode == TSAN_EXIT_CODE and
                         "lock-order-inversion" in tsan_summaries and
                         set(tsan_summaries) == {"lock-order-inversion"})
        if (tsan_summaries and not tsan_expected) or (
                (result.returncode != 1 and not tsan_expected) or "1 tests, 1 failures" not in output
                or failure not in output
                or re.search(r"AddressSanitizer|LeakSanitizer|runtime error:", output)):
            raise RuntimeError(f"Negative control did not fail through its intended assertion: {name}\n{output}")
        report["negative_controls"].append({"variant": name, "detected": True,
            "source_sha256": hashlib.sha256(mutated.read_bytes()).hexdigest(),
            "test_filter": test_filter, "expected_failure": failure, "returncode": result.returncode,
            "tsan_lock_order_inversion": tsan_expected, "tsan_halt_on_error_relaxed": observe_inversion})
        print(f"Detected {name}", flush=True)
    if SOURCE.read_bytes() != before:
        raise RuntimeError("Production source changed during negative controls")
    (args.output / "negative-results.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(f"{len(variants)} negative controls detected; production source unchanged")


if __name__ == "__main__":
    main()
