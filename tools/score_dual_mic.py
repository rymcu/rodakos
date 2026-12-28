#!/usr/bin/env python3
"""Measure first-phrase recall and playback false triggers at each innovation threshold."""

import argparse
import json
import math
from pathlib import Path
import subprocess
import wave

from replay_dual_mic import interleave, replay


def evaluate(manifest, runner, thresholds):
    trials = json.loads(manifest.read_text(encoding="utf-8"))
    if not isinstance(trials, list) or not trials:
        raise ValueError("Supply a nonempty list of captures")
    if not all(math.isfinite(t) and t > 0 for t in thresholds):
        raise ValueError("Thresholds must be finite and positive")
    results = [dict(threshold=t, false_triggers=0, first_phrase_hits=0, early=0,
                    inactive_negatives=0) for t in thresholds]
    seen = set()
    positives = 0
    for trial in trials:
        directory = (manifest.parent / trial["directory"]).resolve()
        if directory in seen:
            raise ValueError("Count each recording only once")
        seen.add(directory)
        start = trial.get("start_sample", 0)
        if type(start) is not int:
            raise ValueError("start_sample must be an integer")
        pcm = interleave(directory, start)
        # Require an explicit null for negatives. An unlabelled recording is ambiguous.
        speech = trial["speech_ms"]
        if speech is not None:
            if not isinstance(speech, list) or len(speech) != 2 or not all(
                    type(t) in (int, float) for t in speech):
                raise ValueError("speech_ms must contain the onset and end of the first phrase")
            if not start / 16 <= speech[0] < speech[1] <= (start + len(pcm) // 8) / 16:
                raise ValueError("The first phrase must lie inside the replay interval")
            positives += 1
        for row in results:
            times, windows = replay(runner, pcm, trial["volume"], trial.get("gain_settling_ms", 0),
                                    start, row["threshold"])
            # A silent or unsettled reference cannot prove rejection. Count missed
            # speech regardless of reference activity to avoid inflating recall.
            if speech is None:
                if not windows:
                    row["inactive_negatives"] += 1
                elif times:
                    row["false_triggers"] += 1
            elif not times:
                continue
            elif times[0] < speech[0]:
                row["early"] += 1
            elif times[0] <= speech[1]:
                row["first_phrase_hits"] += 1
    for row in results:
        negatives = len(trials) - positives - row["inactive_negatives"]
        row["positives"] = positives
        row["negatives"] = negatives
        row["recall"] = row["first_phrase_hits"] / positives if positives else None
        row["false_trigger_rate"] = row["false_triggers"] / negatives if negatives else None
    return results


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("manifest", type=Path)
    parser.add_argument("--runner", type=Path, required=True)
    parser.add_argument("--thresholds", type=float, nargs="+", default=[1.8, 2.4, 3.0, 3.6, 4.2])
    args = parser.parse_args()
    try:
        print(json.dumps(evaluate(args.manifest, args.runner, args.thresholds), indent=2))
    except (TypeError, KeyError, OSError, ValueError, EOFError, wave.Error, subprocess.CalledProcessError) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
