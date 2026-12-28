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


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--runner", type=Path, required=True, help="Host rodakos_dual_mic_replay executable")
    parser.add_argument("--volume", type=int, required=True)
    parser.add_argument("--start-sample", type=int, default=0, help="First playback sample in the raw files")
    parser.add_argument("--gain-settling-ms", type=int, default=0, help="Initial transition interval from playback start")
    args = parser.parse_args()
    if not 0 <= args.volume <= 100 or not 0 <= args.gain_settling_ms <= 0xffffffff // 16:
        parser.error("Invalid volume or gain transition duration")
    try:
        pcm = interleave(args.directory, args.start_sample)
        header = struct.pack("<II", args.volume, args.gain_settling_ms * 16)
        events = subprocess.check_output([args.runner.resolve()], input=header + pcm)
    except (KeyError, OSError, ValueError, EOFError, wave.Error, subprocess.CalledProcessError) as error:
        parser.error(str(error))
    # The capture task can publish a request only after the corresponding read.
    times = [(args.start_sample + int(end)) / 16 for end in events.splitlines()]
    print(json.dumps({"candidates": len(times), "first_candidate_ms": times[0] if times else None,
                      "candidate_times_ms": times, "time_origin": "raw capture start"}))


if __name__ == "__main__":
    main()
