#!/usr/bin/env python3
"""Replay the four TDM files from capture_aec_diagnostics.py through the host detector."""

import argparse
from array import array
import json
from pathlib import Path
import struct
import subprocess
import wave


def interleave(directory, start):
    metadata = json.loads((directory / "metadata.json").read_text(encoding="utf-8"))
    if metadata["raw_discontinuities"]:
        raise ValueError("The raw capture contains a gap")
    frames = metadata["raw_samples"]
    if not 0 <= start < frames:
        raise ValueError("Playback must start within the capture")
    slots = array("h", [0]) * (4 * (frames - start))
    for i in range(4):
        with wave.open(str(directory / f"tdm-slot-{i}.wav"), "rb") as source:
            if source.getparams()[:3] != (1, 2, 16000) or source.getnframes() != frames:
                raise ValueError("Each raw slot must match the recorded length at 16 kHz, mono PCM16")
            source.setpos(start)
            channel = array("h", source.readframes(frames - start))
            if len(channel) != frames - start:
                raise ValueError("Truncated raw slot")
            slots[i::4] = channel
    return slots.tobytes()


def replay(runner, pcm, volume, settling_ms, start, threshold=None):
    if type(volume) is not int or not 0 <= volume <= 100:
        raise ValueError("Invalid volume")
    if type(settling_ms) is not int or not 0 <= settling_ms <= 0xffffffff // 16:
        raise ValueError("Invalid gain transition duration")
    command = [runner.resolve()]
    if threshold is not None:
        command.append(str(threshold))
    header = struct.pack("<II", volume, settling_ms * 16)
    events = subprocess.check_output(command, input=header + pcm).splitlines()
    if not events or not events[-1].startswith(b"reference_windows="):
        raise ValueError("Missing active reference count. Rebuild the replay runner.")
    windows = int(events.pop().split(b"=")[1])
    # The capture task can publish a request only after the corresponding read.
    return [(start + int(end)) / 16 for end in events], windows


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--runner", type=Path, required=True, help="Host rodakos_dual_mic_replay executable")
    parser.add_argument("--volume", type=int, required=True)
    parser.add_argument("--start-sample", type=int, default=0, help="First playback sample in the raw files")
    parser.add_argument("--gain-settling-ms", type=int, default=0, help="Initial transition interval from playback start")
    args = parser.parse_args()
    try:
        pcm = interleave(args.directory, args.start_sample)
        times, windows = replay(args.runner, pcm, args.volume, args.gain_settling_ms, args.start_sample)
    except (KeyError, OSError, ValueError, EOFError, wave.Error, subprocess.CalledProcessError) as error:
        parser.error(str(error))
    print(json.dumps({"candidates": len(times), "first_candidate_ms": times[0] if times else None,
                      "candidate_times_ms": times, "reference_windows": windows,
                      "time_origin": "raw capture start"}))


if __name__ == "__main__":
    main()
