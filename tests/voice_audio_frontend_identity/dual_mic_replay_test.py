"""Exercise the file reader and the production sidechannel without storing recordings."""

import json
import math
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import wave


def capture(directory):
    slots = [bytearray() for _ in range(4)]
    count = 16000 * 2
    for i in range(count):
        t = math.tau * i / 16000
        level = .65 + .3 * math.sin(3 * t)
        ref = 5000 * level * (math.sin(375 * t) + .4 * math.sin(875 * t))
        echo = 800 * level**2 * (math.cos(750 * t) + math.sin(1250 * t) + .6 * math.cos(1750 * t))
        outside = 1100 * (math.sin(500 * t) + math.sin(1000 * t) + math.cos(1500 * t)
                          + math.sin(2000 * t)) if i >= 19200 else 0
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
        assert replay("--volume", "84")["first_candidate_ms"] is None
        assert not replay("--volume", "90", "--gain-settling-ms", "2000")["candidates"]
        assert not replay("--volume", "90", "--start-sample", "19200")["candidates"]
        meta = directory / "metadata.json"
        for count, gaps in ((32000, 1), (32001, 0)):
            meta.write_text(json.dumps({"raw_samples": count, "raw_discontinuities": gaps}),
                            encoding="utf-8")
            result = subprocess.run([*command, "--volume", "90"], capture_output=True)
            assert result.returncode and not result.stdout


if __name__ == "__main__":
    main()
