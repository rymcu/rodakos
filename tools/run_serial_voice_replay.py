#!/usr/bin/env python3
"""Measure offline speaker replay on a running board. No wake, microphone or network commands."""

import argparse
import json
import time

from run_serial_voice_test import Session, serial


MISSING = 0xFFFFFFFF
MEMORY = ("internal_free_bytes", "psram_free_bytes")
SKIPPED = ("capture_ready_ms", "credential_ready_ms", "transport_connected_ms", "session_ready_ms")
PEAKS = ("rx_queue_age_max_us", "decode_max_us", "speaker_write_max_us")


def exchange(session, mode):
    # A startup snapshot and immediate refusals precede the acknowledgement.
    # A successful replay delivers its counters asynchronously.
    tag = "RODAK_VOICE_STARTUP" if mode == "startup" else "RODAK_VOICE_DIAG_RESULT"
    session.send("voice_diag " + mode)
    deadline = time.monotonic() + (5 if mode == "startup" else 45)
    payload = None
    accepted = False
    while not accepted or payload is None:
        line = session.line(deadline)
        if line is None:
            raise TimeoutError(f"Missing reply for voice_diag {mode}")
        if any(s in line for s in ("ESP-ROM:", "rst:0x", "Guru Meditation", "abort() was called",
                                   "RodakOS: Starting RodakOS", "CORRUPT HEAP")):
            raise RuntimeError("Board reset or panic during replay")
        prefix, _, text = line.partition(" ")
        if prefix not in (tag, "RODAK_VOICE_TEST_RESULT"):
            continue
        reply = json.loads(text)
        if not isinstance(reply, dict):
            raise ValueError("Invalid diagnostic response")
        if prefix == tag:
            if mode == "startup" or reply.get("mode") == mode:
                payload = reply
        elif reply.get("command") == "voice_diag":
            if reply.get("ok") is not True:
                reason = (payload or {}).get("status", "rejected")
                raise RuntimeError(f"voice_diag {mode} rejected ({reason})")
            accepted = True
        elif reply.get("command") == "invalid":
            raise RuntimeError("Check firmware support for CONFIG_RODAKOS_VOICE_DIAGNOSTICS")
    return payload


def idle_snapshot(session):
    previous = exchange(session, "startup")
    for _ in range(8):
        time.sleep(0.25)
        current = exchange(session, "startup")
        if current["generation"] != previous["generation"]:
            raise RuntimeError("Session changed during idle sampling")
        if all(current[k] == previous[k] for k in MEMORY):
            return current
        previous = current
    raise RuntimeError("No stable idle memory sample")


def measure(session, before, mode):
    stats = exchange(session, mode)
    # The I/O task prints the counters before its stack can be reclaimed.
    time.sleep(1.5)
    after = idle_snapshot(session)
    delta = {key: after[key] - before[key] for key in MEMORY}
    checks = {
        "complete": stats["status"] == "complete",
        "frames": stats["submitted"] == stats["written"] == 300,
        "no_drops": stats["rx_drops"] == stats["playback_drops"] == 0,
        "refills": 0 <= stats["underruns"] == stats["reprimes"] <= 300,
        "timings": all(stats[key] > 0 for key in PEAKS),
        "new_generation": after["generation"] not in (0, before["generation"]),
        "offline": after["transport_generation"] == 0 and after["credential_path"] == "unknown"
                   and all(after[key] == MISSING for key in SKIPPED),
        "startup": after["accepted_ms"] == 0
                   and 0 <= after["first_audio_rx_ms"] <= after["first_codec_write_ms"] < MISSING,
        "memory_restored": all(value == 0 for value in delta.values()),
    }
    return {"result": stats, "startup": after, "free_bytes_delta": delta, "checks": checks}


def run(session, rounds, warmup):
    report = {"passed": False, "runs": []}
    try:
        before = report["initial"] = idle_snapshot(session)
        if warmup:
            first = report["warmup"] = measure(session, before, "jitter")
            if not all(ok for name, ok in first["checks"].items() if name != "memory_restored"):
                return report
            before = first["startup"]
        for _ in range(rounds):
            for mode in ("jitter", "burst"):
                entry = measure(session, before, mode)
                report["runs"].append(entry)
                if not entry["checks"]["complete"]:
                    return report
                before = entry["startup"]
        report["passed"] = all(all(r["checks"].values()) for r in report["runs"])
    except (OSError, RuntimeError, KeyError, TypeError, ValueError) as exc:
        report["error"] = str(exc)
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True, help="USB serial port, for example COM8")
    parser.add_argument("--rounds", type=int, default=1, help="Pairs of six-second jitter and burst tones")
    parser.add_argument("--warmup", action="store_true",
                        help="Play one extra jitter tone and report first-use memory separately")
    args = parser.parse_args()
    if args.rounds < 1:
        parser.error("--rounds must be positive")
    if serial is None:
        parser.error("Install pyserial or activate ESP-IDF")
    port = serial.Serial(port=None, baudrate=115200, timeout=0.1, write_timeout=2)
    port.dtr = port.rts = False
    port.port = args.port
    with port:
        port.reset_input_buffer()
        report = run(Session(port), args.rounds, args.warmup)
    print(json.dumps(report, indent=2))
    return 0 if report["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
