import json
from pathlib import Path
import sys
import unittest
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
import run_serial_voice_replay as replay  # noqa: E402


def snapshot(generation, internal=82000, psram=4500000):
    return dict(generation=generation, transport_generation=0, credential_path="unknown",
                accepted_ms=0, first_audio_rx_ms=930, first_codec_write_ms=968,
                internal_free_bytes=internal, psram_free_bytes=psram,
                **dict.fromkeys(replay.SKIPPED, replay.MISSING))


def stats(mode):
    return dict(mode=mode, status="complete", written=300, submitted=300, rx_drops=0,
                playback_drops=0, underruns=1, reprimes=1, **dict.fromkeys(replay.PEAKS, 100))


def reply(tag, **fields):
    return f"RODAK_VOICE_{tag} {json.dumps(fields)}"


class SerialReplayTests(unittest.TestCase):
    def test_startup_before_ack_and_fragmented_lines(self):
        port = Mock(in_waiting=100)
        port.read.side_effect = [
            b'boot noise\nRODAK_VOICE_STA',
            (reply("STARTUP", **snapshot(1))[len("RODAK_VOICE_STA"):] + "\r\n"
             + reply("TEST_RESULT", command="voice_diag", ok=True) + "\n").encode(),
        ]
        self.assertEqual(replay.exchange(replay.Session(port), "startup"), snapshot(1))
        port.write.assert_called_once_with(b"RODAK_VOICE_TEST_V1 voice_diag startup\n")

    def test_ack_is_not_a_completed_run(self):
        session = Mock()
        session.line.side_effect = [
            reply("TEST_RESULT", command="stop", ok=True),
            reply("TEST_RESULT", command="voice_diag", ok=True),
            reply("DIAG_RESULT", **stats("jitter")), None,
        ]
        with self.assertRaises(TimeoutError):
            replay.exchange(session, "burst")

    def test_refusal_never_stops_an_active_session(self):
        session = Mock()
        session.line.side_effect = [
            reply("DIAG_RESULT", mode="burst", status="busy"),
            reply("TEST_RESULT", command="voice_diag", ok=False),
        ]
        with self.assertRaisesRegex(RuntimeError, "busy"):
            replay.exchange(session, "burst")
        session.send.assert_called_once_with("voice_diag burst")

    def test_reset_or_unsupported_firmware_aborts(self):
        for line in ("ESP-ROM:esp32s3", "Guru Meditation Error",
                     reply("TEST_RESULT", command="invalid", ok=False)):
            session = Mock()
            session.line.return_value = line
            with self.assertRaises(RuntimeError):
                replay.exchange(session, "jitter")

    def run_fixture(self, snapshots, results, warmup=False):
        with patch.object(replay.time, "sleep"), patch.object(
                replay, "exchange", side_effect=results), patch.object(
                replay, "idle_snapshot", side_effect=snapshots):
            return replay.run(Mock(), 1, warmup)

    def test_first_use_is_separate_only_on_request(self):
        initial = snapshot(0, internal=87792, psram=4500452)
        runs = [stats("jitter"), stats("burst")]
        direct = self.run_fixture([initial, snapshot(1), snapshot(3)], runs)
        self.assertFalse(direct["passed"])
        self.assertFalse(direct["runs"][0]["checks"]["memory_restored"])
        warmed = self.run_fixture([initial, snapshot(1), snapshot(3), snapshot(5)],
                                  [stats("jitter"), *runs], warmup=True)
        self.assertTrue(warmed["passed"])
        self.assertEqual(warmed["warmup"]["free_bytes_delta"],
                         {"internal_free_bytes": -5792, "psram_free_bytes": -452})
        self.assertEqual(len(warmed["runs"]), 2)

    def test_warmup_does_not_hide_frame_loss_or_later_allocations(self):
        bad = dict(stats("jitter"), rx_drops=1, written=299)
        report = self.run_fixture([snapshot(0), snapshot(1)], [bad], warmup=True)
        self.assertFalse(report["passed"])
        self.assertFalse(report["runs"])
        report = self.run_fixture([snapshot(0), snapshot(1), snapshot(3), snapshot(5, psram=4499999)],
                                  [stats("jitter"), stats("jitter"), stats("burst")], warmup=True)
        self.assertFalse(report["passed"])
        self.assertFalse(report["runs"][1]["checks"]["memory_restored"])

    def test_invalid_metrics_never_pass(self):
        for key, changes, metrics in (
                ("new_generation", {"generation": 1}, {}),
                ("startup", {"first_codec_write_ms": replay.MISSING}, {}),
                ("startup", {"first_codec_write_ms": 1}, {}),
                ("offline", {"transport_generation": 1}, {}),
                ("offline", {"capture_ready_ms": 0}, {}),
                ("offline", {"credential_path": "cached"}, {}),
                ("refills", {}, {"reprimes": 0}),
                ("timings", {}, {"decode_max_us": 0}),
                ("no_drops", {}, {"playback_drops": 1}),
                ("complete", {}, {"status": "cancelled"})):
            with self.subTest(key=key, changes=changes, metrics=metrics):
                report = self.run_fixture(
                    [snapshot(1), dict(snapshot(3), **changes), snapshot(5)],
                    [dict(stats("jitter"), **metrics), stats("burst")])
                self.assertFalse(report["passed"])
                self.assertFalse(report["runs"][0]["checks"][key])

    def test_idle_samples_must_be_stable_in_one_generation(self):
        with patch.object(replay.time, "sleep"), patch.object(replay, "exchange") as exchange:
            exchange.side_effect = [snapshot(1, internal=100 + n) for n in range(9)]
            with self.assertRaisesRegex(RuntimeError, "stable"):
                replay.idle_snapshot(Mock())
            exchange.side_effect = [snapshot(1), snapshot(3)]
            with self.assertRaisesRegex(RuntimeError, "Session changed"):
                replay.idle_snapshot(Mock())


if __name__ == "__main__":
    unittest.main()
