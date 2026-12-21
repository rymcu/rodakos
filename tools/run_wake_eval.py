"""Score wake-word clips on a device through the real MultiNet runtime.

By default the device injects each clip directly. With --room-playback, Windows plays
the WAV and the device uses only the live microphone. Both modes evaluate the idle
recognizer without opening a voice session. Clip names start with `pos_` (should wake)
or `neg_` (should not). Lead-in offsets or continuous periodic streams vary the phrase
onset phase inside MultiNet's 3-second detection window.
"""

import argparse
import json
import math
import re
import sys
import time
import wave
from pathlib import Path

try:
    import serial
except ImportError:  # pragma: no cover - reported at runtime
    serial = None

SAMPLE_RATE = 16000
PREFIX = "RODAK_VOICE_TEST_V1 "
RESULT_PREFIX = "RODAK_VOICE_TEST_RESULT "
FINISHED = re.compile(
    r"Wake evaluation finished: reason=(\w+) threshold_permille=(\d+) fed_ms=(\d+) "
    r"detections=(\d+) timeouts=(\d+)(?: realignments=\d+)?(?: aec_frames=\d+)?(?: aec_bypassed=\d+)?"
    r"(?: aec_in_out_db=-?[0-9.]+)?(?: frontend_cpu_pct=[0-9.]+)? restored=(\d)")
DETECTED = re.compile(r"Wake evaluation detected: at_ms=(\d+) matched=(\d) prob=([0-9.]+)")
TIMEOUT = re.compile(r"Wake evaluation timeout: at_ms=(\d+)")
ONSET = re.compile(
    r"Wake evaluation onset: index=(\d+) at_ms=(\d+) window_phase_ms=(\d+) realignments=(\d+)")
INPUT_CLIPS = re.compile(
    r"Wake input: samples=(\d+) mic1_clips=(\d+) mic2_clips=(\d+) ref_clips=(\d+)")
REFERENCE = re.compile(
    r"Wake reference: quiet_samples=(\d+) energy=(\d+)(?: recovered_frames=(\d+))?")
CANDIDATES = re.compile(
    r"Wake candidates: target=([0-9.]+) alternative=([0-9.]+) ge=([0-9.]+) strong=([01])"
    r"(?: other=([0-9.]+) restored=([01]))?"
    r"(?: prefix=([0-9.]+) top_id=(\d+) rank=(\d+))?")
DUCK = re.compile(r"Wake duck (attack|release): sample=(\d+)")


def load_clip(path, gain_db):
    with wave.open(str(path), "rb") as source:
        channels, width, rate = source.getnchannels(), source.getsampwidth(), source.getframerate()
        raw = source.readframes(source.getnframes())
    # Resampling here would need an anti-alias filter; require clips made at 16 kHz instead.
    if width != 2 or rate != SAMPLE_RATE:
        raise ValueError(f"{path.name}: expected 16 kHz PCM16")
    samples = memoryview(raw).cast("h").tolist()
    if channels > 1:
        samples = [sum(samples[i:i + channels]) // channels for i in range(0, len(samples), channels)]
    scale = 10 ** (gain_db / 20)
    samples = [max(-32768, min(32767, int(round(value * scale)))) for value in samples]
    if not 0 < len(samples) <= 160000:
        raise ValueError(f"{path.name}: clip must contain between one sample and ten seconds")
    return samples


def peak_dbfs(samples):
    peak = max(1, max(abs(value) for value in samples))
    return 20 * math.log10(peak / 32768)


class Device:
    def __init__(self, port, log):
        self.port, self.log, self.pending = port, log, bytearray()
        self.last_trial = {}

    def line(self, deadline):
        while time.monotonic() < deadline:
            split = self.pending.find(b"\n")
            if split >= 0:
                raw = bytes(self.pending[:split + 1])
                del self.pending[:split + 1]
                return raw.decode("utf-8", errors="replace").strip()
            data = self.port.read(self.port.in_waiting or 1)
            if data:
                self.log.write(data)
                self.log.flush()
                self.pending.extend(data)
        return None

    def command(self, command, timeout=15, early=None):
        """Send a command and wait for its reply; lines that arrive first go to `early`."""
        expected = command.split(maxsplit=1)[0]
        self.port.write((PREFIX + command + "\n").encode("ascii"))
        self.port.flush()
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            line = self.line(deadline)
            if line is None:
                break
            if not line.startswith(RESULT_PREFIX):
                if early is not None:
                    early.append(line)
                continue
            reply = json.loads(line[len(RESULT_PREFIX):])
            if reply.get("command") != expected:
                continue
            if not reply.get("ok"):
                raise RuntimeError(f"device rejected {expected}")
            return
        raise TimeoutError(f"no reply for {expected}")

    def upload(self, samples):
        pcm = b"".join(int(value).to_bytes(2, "little", signed=True) for value in samples)
        self.command(f"audio_begin {len(samples)}")
        for offset in range(0, len(pcm), 512):
            self.command(f"audio_chunk {offset // 2} {pcm[offset:offset + 512].hex()}")

    def evaluate(self, threshold, lead_spec, wake_command, timeout, frontend=False, echo_gain_db=None,
                 on_start=None):
        self.last_trial = {}
        prefix = ("+" if frontend else "") + (f"~{echo_gain_db}~" if echo_gain_db is not None else "")
        arguments = prefix + f"{threshold} {lead_spec}" + (f" {wake_command}" if wake_command else "")
        # The evaluation runs on a higher-priority task and may log before the reply prints.
        early = []
        self.command("wake_eval " + arguments, early=early)
        detections, timeouts = [], []
        output_lost = False
        deadline = time.monotonic() + timeout

        def lines():
            yield from early
            while time.monotonic() < deadline:
                line = self.line(deadline)
                if line is None:
                    return
                yield line

        for line in lines():
            # The codec can fail during the release even after a valid detection.
            # Drain through the firmware restore marker before aborting the run.
            if "Echo playback finished:" in line and "reason=output_lost" in line:
                output_lost = True
            if on_start is not None and "Wake evaluation started:" in line:
                if "frontend=1 echo_db=0 " not in line:
                    raise RuntimeError("room trial requires the wake frontend and the live mic at unity")
                on_start()
                on_start = None
            match = INPUT_CLIPS.search(line)
            if match:
                self.last_trial["input_clips"] = {
                    "samples": int(match.group(1)),
                    "mic1_clips": int(match.group(2)),
                    "mic2_clips": int(match.group(3)),
                    "reference_clips": int(match.group(4)),
                }
                continue
            match = REFERENCE.search(line)
            if match:
                self.last_trial["quiet_reference_samples"] = int(match.group(1))
                self.last_trial["reference_energy"] = int(match.group(2))
                if match.group(3) is not None:
                    self.last_trial["recovered_frames"] = int(match.group(3))
                continue
            match = CANDIDATES.search(line)
            if match:
                scores = {"target": float(match.group(1)), "alternative": float(match.group(2)),
                          "ge": float(match.group(3)), "strong": match.group(4) == "1"}
                if match.group(5) is not None:
                    scores.update(other=float(match.group(5)), restored=match.group(6) == "1")
                if match.group(7) is not None:
                    scores.update(prefix_rival=float(match.group(7)),
                                  top_id=int(match.group(8)),
                                  target_rank=int(match.group(9)))
                self.last_trial.setdefault("wake_candidates", []).append(scores)
                continue
            match = ONSET.search(line)
            if match:
                self.last_trial.setdefault("onset_phases", []).append({
                    "index": int(match.group(1)),
                    "at_ms": int(match.group(2)),
                    "window_phase_ms": int(match.group(3)),
                    "realignments": int(match.group(4)),
                })
                continue
            match = DUCK.search(line)
            if match:
                self.last_trial.setdefault("duck_events", []).append(
                    {"event": match.group(1), "echo_sample": int(match.group(2))})
                continue
            match = DETECTED.search(line)
            if match:
                detections.append({"at_ms": int(match.group(1)), "matched": match.group(2) == "1",
                                   "prob": float(match.group(3))})
                continue
            match = TIMEOUT.search(line)
            if match:
                timeouts.append(int(match.group(1)))
                continue
            if "Wake evaluation rejected" in line:
                raise RuntimeError(line)
            match = FINISHED.search(line)
            if match:
                if on_start is not None:
                    raise RuntimeError("missing wake evaluation start, no room audio played")
                if match.group(1) != "complete" or match.group(6) != "1":
                    raise RuntimeError(line)
                if output_lost:
                    raise RuntimeError("echo output lost during evaluation, repeat the clip")
                return detections, timeouts
        raise TimeoutError("wake evaluation did not finish")


def room_trial(device, path, threshold, lead_ms, command, window_ms, play):
    # The board mixes the live mic at unity with an uploaded silent clip.
    # The host clock starts at the device's start marker, including early replies.
    def start():
        time.sleep(lead_ms / 1000)
        play(path)

    return device.evaluate(threshold, 0, command, (window_ms + 1500) / 1000 * 3 + 10,
                           frontend=True, echo_gain_db=0, on_start=start)


def play_wav(path):
    import winsound
    winsound.PlaySound(str(path), winsound.SND_FILENAME | winsound.SND_ASYNC | winsound.SND_NODEFAULT)


def wilson(successes, total):
    if total == 0:
        return (0.0, 0.0)
    z = 1.96
    p = successes / total
    centre = (p + z * z / (2 * total)) / (1 + z * z / total)
    margin = z * math.sqrt(p * (1 - p) / total + z * z / (4 * total * total)) / (1 + z * z / total)
    return (max(0.0, centre - margin), min(1.0, centre + margin))


def count_row_wakes(row):
    repeats = row.get("repeats", 1)
    matched = [d for d in row.get("detections", []) if d.get("matched")]
    if repeats <= 1:
        return 1 if matched else 0
    stride_ms = row.get("repeat_stride_ms", 0)
    if stride_ms > 0 and all("at_ms" in d for d in matched):
        lead_ms = row.get("lead_ms", 0)
        # Attribute late tail detections up to 250 ms after the next onset to the
        # finishing utterance while counting at most one wake per repeat window.
        windows = {
            min(repeats - 1, max(0, (int(d["at_ms"]) - lead_ms - 250) // stride_ms))
            for d in matched
        }
        return len(windows)
    return min(repeats, len(matched))


def summarize(rows, thresholds):
    report = {}
    for label in sorted({row["label"] for row in rows}):
        group = [row for row in rows if row["label"] == label]
        report[label] = {}
        for threshold in thresholds:
            hits = [row for row in group if row["threshold"] == threshold]
            total_trials = sum(row.get("repeats", 1) for row in hits)
            woke = sum(count_row_wakes(row) for row in hits)
            low, high = wilson(woke, total_trials)
            report[label][str(threshold)] = {
                "trials": total_trials,
                "woke": woke,
                "rate": round(woke / total_trials, 3) if total_trials else None,
                "ci95": [round(low, 3), round(high, 3)],
            }
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", default="COM3")
    parser.add_argument("--clips", type=Path, required=True, help="directory of pos_/neg_ WAV clips")
    parser.add_argument("--log", type=Path, required=True)
    parser.add_argument("--command", default="", help="pinyin command override, e.g. 'hai da ke'")
    parser.add_argument("--thresholds", default="140", help="comma-separated permille values")
    parser.add_argument("--leads", default="0,750,1500,2250", help="comma-separated lead-in ms")
    parser.add_argument("--continuous-repeats", type=int, default=1,
                        help="repeat clip N times in one 36-60 s un-cleaned stream (2..32)")
    parser.add_argument("--continuous-stride-ms", type=int, default=3250,
                        help="period in ms between continuous repeats (default 3250 sweeps 3 s phases)")
    parser.add_argument("--gain-db", type=float, default=0.0, help="level change before upload")
    parser.add_argument("--match", default="", help="only clips whose name matches this regex")
    parser.add_argument("--frontend", action="store_true",
                        help="feed clips through the wake AEC/AGC frontend before MultiNet")
    parser.add_argument("--room-playback", action="store_true",
                        help="play WAVs on the Windows host and evaluate the physical microphone with AEC/AGC")
    parser.add_argument("--echo-db", type=int, default=None,
                        help="play speech-band interference this many dB below full scale "
                             "through the speaker for the whole run")
    parser.add_argument("--duck-on-speech", action="store_true",
                        help="test temporary attenuation of the diagnostic echo on a near speech onset")
    parser.add_argument("--echo-gain-db", type=int, default=0,
                        help="add the live microphone, which picks up the speaker echo, to the "
                             "injected clip at this gain")
    args = parser.parse_args()
    thresholds = [int(value) for value in args.thresholds.split(",") if value]
    leads = [int(value) for value in args.leads.split(",") if value]
    if not thresholds or not leads:
        parser.error("provide at least one threshold and lead")
    if args.continuous_repeats != 1:
        if args.room_playback:
            parser.error("--continuous-repeats cannot be combined with --room-playback")
        if not (2 <= args.continuous_repeats <= 32 and 1000 <= args.continuous_stride_ms <= 10000):
            parser.error("continuous-repeats must be 2..32 and continuous-stride-ms 1000..10000")
        if max(leads) + (args.continuous_repeats - 1) * args.continuous_stride_ms > 60000:
            parser.error("continuous stream span exceeds 60000 ms")
    if args.duck_on_speech and (not args.room_playback or args.echo_db is None):
        parser.error("--duck-on-speech requires --room-playback and --echo-db")
    if args.room_playback:
        if sys.platform != "win32":
            parser.error("--room-playback requires Windows audio output")
        if args.gain_db or args.echo_gain_db:
            parser.error("--room-playback uses the unmodified WAV and live microphone at unity gain")
        args.frontend = True
    if any(not 1 <= value <= 999 for value in thresholds) or any(not 0 <= value <= 3000 for value in leads):
        parser.error("thresholds must be 1-999 permille and leads 0-3000 ms")
    if args.command and not re.fullmatch(r"[a-z]+( [a-z]+){0,15}", args.command):
        parser.error("command must be lowercase space-separated pinyin")
    if args.echo_db is not None and not (0 <= args.echo_db <= 60 and -30 <= args.echo_gain_db <= 24):
        parser.error("echo-db must be 0-60 and echo-gain-db -30..24")
    clips = sorted(path for path in args.clips.glob("*.wav")
                   if path.name.startswith(("pos_", "neg_")) and re.search(args.match, path.name))
    if not clips:
        parser.error("no pos_/neg_ clips found")
    if serial is None:
        raise RuntimeError("pyserial is required")
    args.log.parent.mkdir(parents=True, exist_ok=True)
    rows = []
    with args.log.open("wb") as log:
        port = serial.Serial(port=None, baudrate=115200, timeout=0.1)
        port.port, port.dtr, port.rts = args.port, False, False
        port.open()
        device = Device(port, log)
        try:
            deadline = time.monotonic() + 2
            while device.line(deadline) is not None:
                pass
            for index, clip in enumerate(clips):
                samples = load_clip(clip, args.gain_db)
                clip_ms = len(samples) * 1000 // SAMPLE_RATE
                if args.continuous_repeats > 1 and clip_ms > args.continuous_stride_ms:
                    raise ValueError(f"{clip.name}: clip_ms ({clip_ms}) exceeds continuous-stride-ms")
                if args.room_playback:
                    # Leave at least 500 ms of the firmware's 1500 ms tail after the last syllable.
                    window_ms = max(2350, clip_ms + max(leads) - 1000)
                    if window_ms > 10000:
                        raise ValueError("room clip and lead exceed the evaluation window")
                    device.upload([0] * (window_ms * SAMPLE_RATE // 1000))
                else:
                    device.upload(samples)
                if args.echo_db is not None:
                    # Restart per clip: the device caps one echo at 600 s, and a refused
                    # start (speaker busy) must fail the run instead of measuring no echo.
                    device.command("wake_echo 0 0")
                    time.sleep(0.6)
                    seconds = 600
                    if args.room_playback:
                        seconds = math.ceil((window_ms / 1000 + 2) * len(thresholds) * len(leads) + 3)
                        if seconds > 600:
                            raise ValueError("split the room sweep into shorter runs")
                    option = " duck" if args.duck_on_speech else ""
                    device.command(f"wake_echo {seconds} {args.echo_db}{option}")
                    if args.room_playback:
                        time.sleep(0.35)
                label = clip.name.split("__", 1)[0]
                for threshold in thresholds:
                    for lead in leads:
                        if args.room_playback:
                            detections, timeouts = room_trial(
                                device, clip, threshold, lead, args.command, window_ms, play_wav)
                        else:
                            span_ms = lead + clip_ms
                            lead_spec = str(lead)
                            if args.continuous_repeats > 1:
                                span_ms += (args.continuous_repeats - 1) * args.continuous_stride_ms
                                lead_spec = f"{lead}x{args.continuous_repeats}@{args.continuous_stride_ms}"
                            timeout = (span_ms + 1500) / 1000 * 3 + 10
                            detections, timeouts = device.evaluate(
                                threshold, lead_spec, args.command, timeout, args.frontend,
                                args.echo_gain_db if args.echo_db is not None else None)
                        rows.append({"clip": clip.name, "label": label, "threshold": threshold,
                                     "lead_ms": lead, "repeats": args.continuous_repeats,
                                     "repeat_stride_ms": args.continuous_stride_ms
                                     if args.continuous_repeats > 1 else 0,
                                     "clip_ms": clip_ms,
                                     "peak_dbfs": round(peak_dbfs(samples), 1),
                                     "detections": detections, "timeouts": timeouts, **device.last_trial})
                if args.room_playback and args.echo_db is not None:
                    device.command("wake_echo 0 0")
                    time.sleep(1.4)
                clip_rows = rows[-len(thresholds) * len(leads):]
                total_trials = sum(row.get("repeats", 1) for row in clip_rows)
                woke = sum(count_row_wakes(row) for row in clip_rows)
                print(f"[{index + 1}/{len(clips)}] {clip.name}: woke {woke}/{total_trials}",
                      flush=True)
            device.command("audio_clear")
        except BaseException:
            # Stop an evaluation still feeding diagnostic audio so the microphone takes over.
            try:
                device.command("audio_live")
                device.command("audio_clear")
            except Exception:
                pass
            raise
        finally:
            if args.echo_db is not None:
                try:
                    device.command("wake_echo 0 0")
                except Exception:
                    pass
            port.close()
    report = {"command": args.command or "(active identity)", "gain_db": args.gain_db,
              "frontend": args.frontend, "echo_db": args.echo_db,
              "echo_gain_db": args.echo_gain_db if args.echo_db is not None or args.room_playback else None,
              "thresholds": thresholds, "leads_ms": leads,
              "continuous_repeats": args.continuous_repeats,
              "continuous_stride_ms": args.continuous_stride_ms if args.continuous_repeats > 1 else 0,
              "acoustic_path": args.room_playback,
              "duck_on_speech": args.duck_on_speech,
              "summary": summarize(rows, thresholds), "rows": rows}
    summary_path = args.log.with_suffix(".summary.json")
    summary_path.write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8")
    print(json.dumps(report["summary"], ensure_ascii=False, indent=2))
    print(f"summary: {summary_path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
