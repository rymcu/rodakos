import contextlib
import io
import json
import struct
import sys
import tempfile
import unittest
import wave
from pathlib import Path
from unittest import mock


TOOLS = Path(__file__).resolve().parents[2] / "tools"
sys.path.insert(0, str(TOOLS))

import run_wake_eval as tool  # noqa: E402


def write_wav(path, samples, rate=16000, channels=1):
    with wave.open(str(path), "wb") as target:
        target.setnchannels(channels)
        target.setsampwidth(2)
        target.setframerate(rate)
        target.writeframes(struct.pack(f"<{len(samples)}h", *samples))


class FakePort:
    """Serial double that answers each command with the scripted device lines."""

    def __init__(self, replies):
        self.replies = replies
        self.pending = bytearray()
        self.written = []

    @property
    def in_waiting(self):
        return len(self.pending)

    def read(self, size):
        data = bytes(self.pending[:size])
        del self.pending[:size]
        return data

    def write(self, data):
        command = data.decode("ascii").strip()
        self.written.append(command)
        verb = command.removeprefix(tool.PREFIX).split(maxsplit=1)[0]
        for line in self.replies.get(verb, [f'{tool.RESULT_PREFIX}{{"ok":true,"command":"{verb}"}}']):
            self.pending.extend((line + "\n").encode("utf-8"))

    def flush(self):
        pass


class LoadClipTest(unittest.TestCase):
    def test_downmixes_and_applies_gain(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "pos_x.wav"
            write_wav(path, [1000, 3000] * 1600, channels=2)
            samples = tool.load_clip(path, -6.0)
        self.assertEqual(len(samples), 1600)
        self.assertTrue(all(abs(value - 1002) <= 1 for value in samples))

    def test_rejects_other_rates_and_overlong_clips(self):
        with tempfile.TemporaryDirectory() as directory:
            other_rate = Path(directory) / "rate.wav"
            write_wav(other_rate, [0] * 4800, rate=48000)
            long = Path(directory) / "long.wav"
            write_wav(long, [0] * 160001)
            for path in (other_rate, long):
                with self.assertRaises(ValueError):
                    tool.load_clip(path, 0.0)


class EvaluateTest(unittest.TestCase):
    def test_duck_option_requires_physical_speech_and_board_echo(self):
        argv = ["wake", "--clips", "clips", "--log", "log", "--duck-on-speech"]
        for extra in ([], ["--room-playback"], ["--echo-db", "12"], ["--frontend", "--echo-db", "12"]):
            error = io.StringIO()
            with self.subTest(args=extra), mock.patch.object(sys, "argv", argv + extra), \
                 contextlib.redirect_stderr(error), self.assertRaises(SystemExit) as stop:
                tool.main()
            self.assertEqual(stop.exception.code, 2)
            self.assertIn("--duck-on-speech requires --room-playback and --echo-db", error.getvalue())

    def test_continuous_stream_validates_bounds(self):
        base = ["wake", "--clips", "clips", "--log", "log"]
        for extra in (
            ["--continuous-repeats", "12", "--room-playback"],
            ["--continuous-repeats", "20", "--continuous-stride-ms", "3400"],
            ["--continuous-repeats", "0"],
        ):
            error = io.StringIO()
            with self.subTest(args=extra), mock.patch.object(sys, "argv", base + extra), \
                 contextlib.redirect_stderr(error), self.assertRaises(SystemExit) as stop:
                tool.main()
            self.assertEqual(stop.exception.code, 2)

    def test_collects_detections_and_timeouts_until_finished(self):
        port = FakePort({"wake_eval": [
            f'{tool.RESULT_PREFIX}{{"ok":true,"command":"wake_eval"}}',
            "I (1) VoiceAudioFrontend: Wake evaluation timeout: at_ms=3040",
            "I (2) VoiceAudioFrontend: Wake evaluation detected: at_ms=1312 matched=1 prob=0.996 text=nihaodake",
            "I (3) VoiceAudioFrontend: Wake evaluation finished: reason=complete threshold_permille=140 "
            "fed_ms=3296 detections=1 timeouts=1 realignments=2 restored=1",
        ]})
        with tempfile.TemporaryFile() as log:
            detections, timeouts = tool.Device(port, log).evaluate(140, 0, "hai da ke", 5)
        self.assertEqual(port.written[-1], tool.PREFIX + "wake_eval 140 0 hai da ke")
        self.assertEqual(detections, [{"at_ms": 1312, "matched": True, "prob": 0.996}])
        self.assertEqual(timeouts, [3040])

    def test_continuous_stream_records_onset_phases_and_clipping_summary(self):
        reply = f'{tool.RESULT_PREFIX}{{"ok":true,"command":"wake_eval"}}'
        done = ("Wake evaluation finished: reason=complete threshold_permille=140 "
                "fed_ms=39000 detections=2 timeouts=0 realignments=11 restored=1")
        port = FakePort({"wake_eval": [
            reply,
            "I (1) VoiceAudioFrontend: Wake evaluation onset: index=0 at_ms=0 window_phase_ms=0 realignments=0",
            "I (2) VoiceAudioFrontend: Wake evaluation detected: at_ms=980 matched=1 prob=0.812 text=nihaodake",
            "I (3) VoiceAudioFrontend: Wake evaluation onset: index=1 at_ms=3250 window_phase_ms=250 realignments=1",
            "I (4) VoiceAudioFrontend: Wake evaluation detected: at_ms=4210 matched=1 prob=0.774 text=nihaodake",
            "I (5) VoiceAudioFrontend: Wake input: samples=624000 mic1_clips=0 mic2_clips=1 ref_clips=0",
            done,
        ]})
        with tempfile.TemporaryFile() as log:
            device = tool.Device(port, log)
            detections, _ = device.evaluate(140, "0x12@3250", "", 150, frontend=True)
        self.assertEqual(port.written[-1], tool.PREFIX + "wake_eval +140 0x12@3250")
        self.assertEqual(len(detections), 2)
        self.assertEqual(device.last_trial["onset_phases"], [
            {"index": 0, "at_ms": 0, "window_phase_ms": 0, "realignments": 0},
            {"index": 1, "at_ms": 3250, "window_phase_ms": 250, "realignments": 1},
        ])
        self.assertEqual(device.last_trial["input_clips"], {
            "samples": 624000,
            "mic1_clips": 0,
            "mic2_clips": 1,
            "reference_clips": 0,
        })

    def test_unrestored_or_cancelled_evaluation_is_an_error(self):
        for finished in ("reason=complete threshold_permille=140 fed_ms=1 detections=0 timeouts=0 restored=0",
                         "reason=cancelled threshold_permille=140 fed_ms=1 detections=0 timeouts=0 restored=1"):
            port = FakePort({"wake_eval": [
                f'{tool.RESULT_PREFIX}{{"ok":true,"command":"wake_eval"}}',
                f"I (1) VoiceAudioFrontend: Wake evaluation finished: {finished}",
            ]})
            with tempfile.TemporaryFile() as log, self.assertRaises(RuntimeError):
                tool.Device(port, log).evaluate(140, 0, "", 5)

    def test_frontend_and_echo_prefixes_and_extended_finish_line(self):
        port = FakePort({"wake_eval": [
            f'{tool.RESULT_PREFIX}{{"ok":true,"command":"wake_eval"}}',
            "I (1) VoiceAudioFrontend: Wake evaluation finished: reason=complete threshold_permille=140 "
            "fed_ms=3008 detections=0 timeouts=0 realignments=0 aec_frames=94 aec_bypassed=0 "
            "aec_in_out_db=-1.6 frontend_cpu_pct=20.1 restored=1",
        ]})
        with tempfile.TemporaryFile() as log:
            result = tool.Device(port, log).evaluate(140, 0, "", 5, frontend=True, echo_gain_db=-6)
        self.assertEqual(port.written[-1], tool.PREFIX + "wake_eval +~-6~140 0")
        self.assertEqual(result, ([], []))

    def test_reference_and_duck_events_are_scoped_to_one_evaluation(self):
        reply = f'{tool.RESULT_PREFIX}{{"ok":true,"command":"wake_eval"}}'
        done = ("Wake evaluation finished: reason=complete threshold_permille=140 "
                "fed_ms=3904 detections=0 timeouts=0 restored=1")
        port = FakePort({"wake_eval": [
            "Wake duck attack: sample=16000", reply,
            "Wake duck release: sample=40640",
            "Wake reference: quiet_samples=512 energy=2210123456789", done,
        ]})
        with tempfile.TemporaryFile() as log:
            device = tool.Device(port, log)
            device.evaluate(140, 0, "", 5)
            self.assertEqual(device.last_trial, {
                "quiet_reference_samples": 512,
                "reference_energy": 2210123456789,
                "duck_events": [{"event": "attack", "echo_sample": 16000},
                                {"event": "release", "echo_sample": 40640}],
            })
            port.replies["wake_eval"] = [reply, done]
            device.evaluate(140, 0, "", 5)
            self.assertEqual(device.last_trial, {})

    def test_wake_scores_include_rejected_candidates_and_support_old_firmware(self):
        reply = f'{tool.RESULT_PREFIX}{{"ok":true,"command":"wake_eval"}}'
        done = ("Wake evaluation finished: reason=complete threshold_permille=140 "
                "fed_ms=3904 detections=0 timeouts=0 restored=1")
        old = "Wake candidates: target=0.483 alternative=0.602 ge=0.602 strong=1"
        port = FakePort({"wake_eval": [
            old + " other=0.156 restored=1", reply,
            "Wake evaluation detected: at_ms=1664 matched=0 prob=0.483",
            "Wake reference: quiet_samples=0 energy=700001234567 recovered_frames=45", done,
        ]})
        with tempfile.TemporaryFile() as log:
            device = tool.Device(port, log)
            detections, _ = device.evaluate(140, 0, "", 5)
            self.assertFalse(detections[0]["matched"])
            self.assertEqual(device.last_trial["recovered_frames"], 45)
            scores = {"target": 0.483, "alternative": 0.602, "ge": 0.602, "strong": True}
            self.assertEqual(device.last_trial["wake_candidates"],
                             [dict(scores, other=0.156, restored=True)])
            port.replies["wake_eval"] = [reply, old, done]
            device.evaluate(140, 0, "", 5)
            self.assertEqual(device.last_trial, {"wake_candidates": [scores]})
            extended = old + " other=0.156 restored=0 prefix=0.512 top_id=5 rank=2"
            port.replies["wake_eval"] = [reply, extended, done]
            device.evaluate(140, 0, "", 5)
            self.assertEqual(device.last_trial["wake_candidates"], [dict(
                scores, other=0.156, restored=False, prefix_rival=0.512, top_id=5, target_rank=2)])

    def test_output_loss_after_a_match_invalidates_the_window_and_drains_the_reply(self):
        reply = f'{tool.RESULT_PREFIX}{{"ok":true,"command":"wake_eval"}}'
        done = ("Wake evaluation finished: reason=complete threshold_permille=140 "
                "fed_ms=3904 detections=1 timeouts=0 restored=1")
        port = FakePort({"wake_eval": [
            reply, "Wake evaluation detected: at_ms=2464 matched=1 prob=0.742",
            "Echo playback finished: written_ms=7020 reason=output_lost",
            "Wake reference: quiet_samples=21504 energy=1085266421639 recovered_frames=46", done,
        ]})
        with tempfile.TemporaryFile() as log:
            device = tool.Device(port, log)
            with self.assertRaisesRegex(RuntimeError, "echo output lost"):
                device.evaluate(140, 0, "", 5, frontend=True, echo_gain_db=0)
            self.assertEqual(device.last_trial["recovered_frames"], 46)
            log.seek(0)
            self.assertIn(done.encode(), log.read())

    def test_device_rejection_is_reported(self):
        port = FakePort({"wake_eval": [
            f'{tool.RESULT_PREFIX}{{"ok":true,"command":"wake_eval"}}',
            "W (1) VoiceAudioFrontend: Wake evaluation rejected: not listening or incomplete audio",
        ]})
        with tempfile.TemporaryFile() as log, self.assertRaises(RuntimeError):
            tool.Device(port, log).evaluate(140, 0, "", 5)

    def test_room_trial_waits_for_start_and_mixes_only_the_live_microphone(self):
        started = ("I (1) VoiceAudioFrontend: Wake evaluation started: threshold_permille=140 "
                   "frontend=1 echo_db=0 command=ni hao da ke")
        result = f'{tool.RESULT_PREFIX}{{"ok":true,"command":"wake_eval"}}'
        done = ("I (2) VoiceAudioFrontend: Wake evaluation finished: reason=complete "
                "threshold_permille=140 fed_ms=3904 detections=0 timeouts=0 restored=1")
        for lines in ([started, result, done], [result, started, done]):
            port = FakePort({"wake_eval": lines})
            played = []
            with tempfile.TemporaryFile() as log:
                tool.room_trial(tool.Device(port, log), "clip.wav", 140, 0, "", 2350, played.append)
            self.assertEqual(played, ["clip.wav"])
            self.assertEqual(port.written[-1], tool.PREFIX + "wake_eval +~0~140 0")
        port = FakePort({"wake_eval": [result, done]})
        with tempfile.TemporaryFile() as log, self.assertRaises(RuntimeError):
            tool.room_trial(tool.Device(port, log), "clip.wav", 140, 0, "", 2350, self.fail)
        port = FakePort({"wake_eval": [result, started.replace("echo_db=0", "echo_db=off/0"), done]})
        with tempfile.TemporaryFile() as log, self.assertRaises(RuntimeError):
            tool.room_trial(tool.Device(port, log), "clip.wav", 140, 0, "", 2350, self.fail)

    def test_outcome_logged_before_the_reply_is_not_lost(self):
        for outcome, error in (
            ("W (1) VoiceAudioFrontend: Wake evaluation rejected: not listening or incomplete audio",
             RuntimeError),
            ("I (1) VoiceAudioFrontend: Wake evaluation finished: reason=complete threshold_permille=140 "
             "fed_ms=1 detections=0 timeouts=0 restored=1", None),
        ):
            port = FakePort({"wake_eval": [
                outcome, f'{tool.RESULT_PREFIX}{{"ok":true,"command":"wake_eval"}}']})
            with tempfile.TemporaryFile() as log:
                device = tool.Device(port, log)
                if error:
                    with self.assertRaises(error):
                        device.evaluate(140, 0, "", 1)
                else:
                    self.assertEqual(device.evaluate(140, 0, "", 1), ([], []))

    def test_stale_reply_for_another_command_is_ignored(self):
        port = FakePort({"audio_clear": [
            f'{tool.RESULT_PREFIX}{{"ok":true,"command":"audio_begin"}}',
            f'{tool.RESULT_PREFIX}{{"ok":false,"command":"audio_clear"}}',
        ]})
        with tempfile.TemporaryFile() as log, self.assertRaises(RuntimeError):
            tool.Device(port, log).command("audio_clear")


class SummaryTest(unittest.TestCase):
    def test_counts_a_trial_once_and_bounds_the_interval(self):
        rows = [
            {"label": "pos_a", "threshold": 140,
             "detections": [{"matched": True}, {"matched": True}]},
            {"label": "pos_a", "threshold": 140, "detections": [{"matched": False}]},
        ]
        report = tool.summarize(rows, [140])
        cell = report["pos_a"]["140"]
        self.assertEqual((cell["trials"], cell["woke"], cell["rate"]), (2, 1, 0.5))
        self.assertTrue(0 <= cell["ci95"][0] < 0.5 < cell["ci95"][1] <= 1)
        json.dumps(report)

    def test_continuous_stream_summary_counts_per_repeat(self):
        rows = [{
            "label": "pos_stream",
            "threshold": 140,
            "repeats": 12,
            "detections": [{"matched": True}] * 10 + [{"matched": False}],
        }]
        report = tool.summarize(rows, [140])
        cell = report["pos_stream"]["140"]
        self.assertEqual((cell["trials"], cell["woke"], cell["rate"]), (12, 10, 0.833))

    def test_continuous_stream_deduplicates_multiple_hits_within_same_repeat_window(self):
        rows = [{
            "label": "pos_stream",
            "threshold": 140,
            "lead_ms": 0,
            "repeats": 4,
            "repeat_stride_ms": 3250,
            # Repeat 0 triggers twice (780 ms and 1120 ms), repeat 1 misses, repeat 2 triggers
            # slightly into repeat 3's early tail (6500 + 3350 = 9850 < 9750 + 250), repeat 3 misses.
            "detections": [
                {"at_ms": 780, "matched": True, "prob": 0.82},
                {"at_ms": 1120, "matched": True, "prob": 0.41},
                {"at_ms": 9850, "matched": True, "prob": 0.76},
            ],
        }]
        report = tool.summarize(rows, [140])
        cell = report["pos_stream"]["140"]
        self.assertEqual((cell["trials"], cell["woke"], cell["rate"]), (4, 2, 0.5))


if __name__ == "__main__":
    unittest.main()
