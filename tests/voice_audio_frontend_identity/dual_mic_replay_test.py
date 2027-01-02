"""Exercise the file reader and the production sidechannel without storing recordings."""

import json
import math
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import wave


def capture(directory, onset=19200):
    slots = [bytearray() for _ in range(4)]
    count = 16000 * 2
    for i in range(count):
        t = math.tau * i / 16000
        level = .65 + .3 * math.sin(3 * t)
        ref = 5000 * level * (math.sin(375 * t) + .4 * math.sin(875 * t))
        echo = 800 * level**2 * (math.cos(750 * t) + math.sin(1250 * t) + .6 * math.cos(1750 * t))
        outside = 1100 * (math.sin(500 * t) + math.sin(1000 * t) + math.cos(1500 * t)
                          + math.sin(2000 * t)) if i >= onset else 0
        samples = (-.24 * ref - .8 * echo + .85 * outside, ref, .3 * ref + echo + outside, 0)
        for slot, sample in zip(slots, samples):
            slot.extend(struct.pack("<h", int(sample)))
    for index, samples in enumerate(slots):
        with wave.open(str(directory / f"tdm-slot-{index}.wav"), "wb") as out:
            out.setparams((1, 2, 16000, 0, "NONE", ""))
            out.writeframes(samples)
    (directory / "metadata.json").write_text(json.dumps(
        {"raw_samples": count, "raw_discontinuities": 0}), encoding="utf-8")


def main():
    with tempfile.TemporaryDirectory() as tmp:
        directory = Path(tmp)
        capture(directory)
        command = [sys.executable, "-B", sys.argv[1], tmp, "--runner", sys.argv[2]]

        def replay(*args):
            return json.loads(subprocess.check_output([*command, *args]))

        active = replay("--volume", "100")
        assert active["candidates"] == 1
        assert 1240 <= active["first_candidate_ms"] <= 1380
        medium = replay("--volume", "80")
        assert medium["candidates"] == 1
        assert 1240 <= medium["first_candidate_ms"] <= 1380
        assert replay("--volume", "59")["first_candidate_ms"] is None
        assert not replay("--volume", "90", "--gain-settling-ms", "2000")["candidates"]
        assert not replay("--volume", "90", "--start-sample", "19200")["candidates"]
        score = Path(sys.argv[1]).with_name("score_dual_mic.py")
        manifest = directory / "trials.json"
        evaluate = [sys.executable, "-B", str(score), str(manifest), "--runner", sys.argv[2],
                    "--thresholds", "3.0", "1000000"]
        positive = {"directory": ".", "volume": 100, "speech_ms": [1200, 1450]}
        manifest.write_text(json.dumps([positive]), encoding="utf-8")
        measured, insensitive = json.loads(subprocess.check_output(evaluate))
        assert measured["first_phrase_hits"] == 1 and measured["recall"] == 1
        assert measured["false_trigger_rate"] is None and measured["early"] == 0
        assert insensitive["first_phrase_hits"] == 0 and insensitive["recall"] == 0

        def check_trial(trial):
            manifest.write_text(json.dumps([trial]), encoding="utf-8")
            return json.loads(subprocess.check_output(evaluate))[0]

        early = check_trial(dict(positive, speech_ms=[1600, 1900]))
        assert early["early"] == 1 and early["recall"] == 0
        negative = check_trial(dict(positive, speech_ms=None))
        assert negative["false_trigger_rate"] == 1 and negative["recall"] is None
        for config in ({"volume": 59}, {"start_sample": 25600}, {"gain_settling_ms": 2000}):
            inactive = check_trial(dict(positive, **config, speech_ms=None))
            assert inactive["false_trigger_rate"] is None and inactive["negatives"] == 0
            assert inactive["inactive_negatives"] == 1
        missed = check_trial(dict(positive, gain_settling_ms=2000))
        assert missed["positives"] == 1 and missed["recall"] == 0
        assert active["reference_windows"] > 0
        assert replay("--volume", "59")["reference_windows"] == 0

        # Preserve both microphone channels and mute only MIC3.
        with wave.open(str(directory / "tdm-slot-1.wav"), "wb") as ref:
            ref.setparams((1, 2, 16000, 0, "NONE", ""))
            ref.writeframes(bytes(32000 * 2))
        silent = check_trial(dict(positive, speech_ms=None))
        assert silent["inactive_negatives"] == 1 and silent["false_trigger_rate"] is None
        assert replay("--volume", "90")["reference_windows"] == 0
        capture(directory, onset=32000)
        playback = check_trial(dict(positive, speech_ms=None))
        assert playback["negatives"] == 1 and playback["false_trigger_rate"] == 0
        assert playback["inactive_negatives"] == 0
        for invalid in ([positive, positive], [dict(positive, speech_ms=[1100, 2100])],
                        [{"directory": ".", "volume": 90}], []):
            manifest.write_text(json.dumps(invalid), encoding="utf-8")
            assert subprocess.run(evaluate, capture_output=True).returncode

        meta = directory / "metadata.json"
        for count, gaps in ((32000, 1), (32001, 0)):
            meta.write_text(json.dumps({"raw_samples": count, "raw_discontinuities": gaps}),
                            encoding="utf-8")
            result = subprocess.run([*command, "--volume", "90"], capture_output=True)
            assert result.returncode and not result.stdout


if __name__ == "__main__":
    main()
