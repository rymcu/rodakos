import ast
import contextlib
import io
import json
import re
import sys
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch


TOOLS = Path(__file__).resolve().parents[2] / "tools"
sys.path.insert(0, str(TOOLS))

import run_serial_voice_test as tool  # noqa: E402
from run_serial_voice_test import Session, validate_cycle_sessions, validate_same_session_turns  # noqa: E402


SESSION_ID = "session-1"


def result(command, ok=True):
    return f'RODAK_VOICE_TEST_RESULT {json.dumps({"ok": ok, "command": command})}'


def valid_log(turns=2):
    lines = [
        result("wake"),
        f"I (100) RodakRealtimeVoice: Realtime voice session ready: session={SESSION_ID}",
        f"I (101) RodakRealtimeVoice: Sent speech input start: session={SESSION_ID} mode=realtime",
        "I (102) VoiceAssistantService: Interaction started: trigger=wake-word focus_token=1",
    ]
    for turn in range(turns):
        epoch = turn + 1
        lines.extend(
            [
                f"I ({110 + turn * 10}) VoiceAssistantService: Playback started: playback_epoch={epoch}",
                f"I ({111 + turn * 10}) VoiceAssistantService: Playback audio stats: packets=3 decoded_frames=3 pcm_bytes=12 write_failures=0",
            ]
        )
        if turn + 1 < turns:
            lines.extend(
                [
                    f"I ({112 + turn * 10}) RodakRealtimeVoice: Sent speech input start: session={SESSION_ID} mode=realtime",
                    f"I ({113 + turn * 10}) VoiceAssistantService: Follow-up listening started: completed_turns={turn + 1} timeout_ms=30000",
                    result("audio_replay"),
                ]
            )
    lines.extend(
        [
            result("stop"),
            "I (140) RodakRealtimeVoice: Voice websocket cleanup started",
            "I (141) RodakRealtimeVoice: Voice websocket destroy completed: result=ESP_OK",
            "I (142) VoiceAssistantService: Interaction stopped: focus_token=1",
            "I (143) VoiceAudioFrontend: Always-on wake monitoring armed for 你好达克 on TDM slot 2 (MIC2)",
            result("audio_clear"),
        ]
    )
    return "\n".join(lines) + "\n"


def cycle_log(playbacks=1, cycle=1, final=False):
    text = result("audio_begin") + "\n" + valid_log(playbacks).replace(SESSION_ID, f"cycle-session-{cycle}")
    text = text.replace("focus_token=1", f"focus_token={cycle}")
    if not final:
        text = text.replace(result("audio_clear") + "\n", "")
    return text


def with_interruptions(text, counts):
    lines = text.splitlines()
    position = next(index for index, line in enumerate(lines) if "Playback started:" in line) + 1
    markers = ("TTS interrupted:", "AFE VAD confirmed:", "VAD end sent:")
    lines[position:position] = [f"I (111) VoiceAssistantService: {marker}"
                                for marker, count in zip(markers, counts) for _ in range(count)]
    return "\n".join(lines) + "\n"


class FakePort:
    def __init__(self, data):
        self.data = bytearray(data)
        self.writes = []
        self.in_waiting = len(self.data)

    def write(self, value):
        self.writes.append(value)

    def flush(self):
        return None

    def read(self, size):
        chunk = bytes(self.data[:size])
        del self.data[:size]
        self.in_waiting = len(self.data)
        return chunk


class SerialVoiceToolTests(unittest.TestCase):
    def test_valid_turn_trace_requires_one_session_and_cleanup(self):
        trace = validate_same_session_turns(valid_log(), 2)
        self.assertTrue(trace["passed"], trace)
        self.assertEqual(trace["session_id"], SESSION_ID)
        self.assertEqual(trace["follow_up_events"], [1])

    def test_ready_id_must_match_every_input_start(self):
        text = valid_log().replace(
            f"Sent speech input start: session={SESSION_ID}",
            "Sent speech input start: session=other-session",
            1,
        )
        trace = validate_same_session_turns(text, 2)
        self.assertFalse(trace["passed"])
        self.assertIn("session id", " ".join(trace["errors"]))

    def test_stats_failure_and_cleanup_order_cannot_be_hidden(self):
        text = valid_log().replace("write_failures=0", "write_failures=1", 1)
        text = text.replace(
            "I (142) VoiceAssistantService: Interaction stopped: focus_token=1\n"
            "I (143) VoiceAudioFrontend: Always-on wake monitoring armed",
            "I (143) VoiceAudioFrontend: Always-on wake monitoring armed\n"
            "I (142) VoiceAssistantService: Interaction stopped: focus_token=1",
        )
        trace = validate_same_session_turns(text, 2)
        self.assertFalse(trace["passed"])
        self.assertTrue(any("stats report failure" in error for error in trace["errors"]))
        self.assertTrue(any("rearmed" in error for error in trace["errors"]))

    def test_extra_stats_inside_session_cannot_be_dropped_by_turn_slice(self):
        text = valid_log().replace(
            result("stop"),
            "I (139) VoiceAssistantService: Playback audio stats: packets=1 decoded_frames=1 pcm_bytes=4 write_failures=0\n"
            + result("stop"),
            1,
        )
        trace = validate_same_session_turns(text, 2)
        self.assertFalse(trace["passed"])
        self.assertTrue(any("playback stats events" in error for error in trace["errors"]))

    def test_command_ignores_stale_result_for_another_command(self):
        port = FakePort(
            (result("audio_replay") + "\n" + result("stop") + "\n").encode("utf-8")
        )
        log = io.BytesIO()
        session = Session(port, log)
        reply = session.command("stop")
        self.assertEqual(reply["command"], "stop")
        self.assertEqual(port.writes, [b"RODAK_VOICE_TEST_V1 stop\n"])

    def test_turns_rejects_playback_interruption_modes(self):
        with self.assertRaises(SystemExit) as context:
            with patch.object(
                sys,
                "argv",
                [
                    "run_serial_voice_test.py",
                    "--turns",
                    "2",
                    "--barge-in",
                    "--wav",
                    "missing.wav",
                    "--log",
                    "missing.log",
                ],
            ):
                with contextlib.redirect_stderr(io.StringIO()):
                    tool.main()
        self.assertEqual(context.exception.code, 2)


class CycleSessionTests(unittest.TestCase):
    @staticmethod
    def live_cycle(cycle=1, final=True):
        stats = "I (111) VoiceAssistantService: Playback audio stats:"
        text = cycle_log(1, cycle, final).replace(stats, "\n".join([
            result("audio_live"),
            "I (110) VoiceAssistantService: Realtime voice output.stop: epoch=1 reason=completed",
            stats + " volume=90",
        ]))
        return text.replace(result("stop"), "\n".join([
            result("stop"),
            "I (130) VoiceAssistantService: Conversation output: frames=3 attenuated_frames=0",
            "I (132) VoiceAudioFrontend: Dual-mic stats: hops=96 evidence=6 longest=4 candidates=0 "
            "blocks=48 mean_wall_us=241 max_wall_us=520 reference_windows=24 wall_ge_350us=3",
            "I (133) VoiceAssistantService: Resources: internal_min=16080 dma_min=16076 "
            "internal_largest=16384 dma_largest=8192",
        ]))

    def test_live_playback_verifies_the_detector_and_actual_written_frames(self):
        text = self.live_cycle()
        trace = validate_cycle_sessions(text, 1, verify_no_duck=90)
        self.assertTrue(trace["passed"], trace)
        report = trace["sessions"][0]["dual_mic"]
        self.assertEqual((report["frames"], report["attenuated_frames"], report["candidates"]), (3, 0, 0))
        self.assertEqual((report["hops"], report["blocks"], report["dma_largest"]), (96, 48, 8192))
        self.assertEqual((report["reference_windows"], report["wall_ge_350us"]), (24, 3))
        self.assertEqual((report["mean_wall_us"], report["max_wall_us"]), (241, 520))
        self.assertEqual((report["internal_min"], report["dma_min"]), (16080, 16076))
        self.assertFalse(validate_cycle_sessions(text, 1, verify_no_duck=100)["passed"])

    def test_live_playback_distinguishes_rejected_windows_from_candidate_evidence(self):
        text = self.live_cycle().replace("candidates=0", "candidates=0 fading_windows=2")
        self.assertTrue(validate_cycle_sessions(text, 1, verify_no_duck=90)["passed"])
        inconsistent = text.replace(
            "I (132) VoiceAudioFrontend: Dual-mic stats:",
            "I (131) VoiceAudioFrontend: First dual-mic candidate: hop=80 score=63.2\n"
            "I (132) VoiceAudioFrontend: Dual-mic stats:")
        self.assertFalse(validate_cycle_sessions(inconsistent, 1, verify_no_duck=90)["passed"])

    def test_live_playback_accepts_exact_five_hop_reference_window_bounds_and_validates_pmu(self):
        # First eligible hop is hop 44 (1-based), so hop 48 yields 1 window and hop 96 yields 49.
        short = (self.live_cycle()
                 .replace("hops=96", "hops=48")
                 .replace("blocks=48", "blocks=24")
                 .replace("reference_windows=24", "reference_windows=1")
                 .replace("mean_wall_us=241", "mean_wall_us=220")
                 .replace("wall_ge_350us=3", "wall_ge_350us=1"))
        self.assertTrue(validate_cycle_sessions(short, 1, verify_no_duck=90)["passed"])
        full = self.live_cycle().replace("reference_windows=24", "reference_windows=49")
        self.assertTrue(validate_cycle_sessions(full, 1, verify_no_duck=90)["passed"])
        over = self.live_cycle().replace("reference_windows=24", "reference_windows=50")
        self.assertFalse(validate_cycle_sessions(over, 1, verify_no_duck=90)["passed"])

        with_pmu = self.live_cycle().replace(
            "wall_ge_350us=3",
            "wall_ge_350us=3 cpu_blocks=40 mean_cpu_us=150 max_cpu_us=260 cpu_ge_350us=0",
        )
        self.assertTrue(validate_cycle_sessions(with_pmu, 1, verify_no_duck=90)["passed"])
        for bad_pmu in (
            "wall_ge_350us=3 cpu_blocks=99 mean_cpu_us=150 max_cpu_us=260 cpu_ge_350us=0",
            "wall_ge_350us=3 cpu_blocks=40 mean_cpu_us=150 max_cpu_us=360 cpu_ge_350us=0",
            "wall_ge_350us=3 cpu_blocks=40 mean_cpu_us=150 max_cpu_us=260 cpu_ge_350us=1",
            "wall_ge_350us=3 cpu_blocks=40 mean_cpu_us=150 max_cpu_us=260",
        ):
            with self.subTest(bad_pmu=bad_pmu):
                mutated = self.live_cycle().replace("wall_ge_350us=3", bad_pmu)
                self.assertFalse(validate_cycle_sessions(mutated, 1, verify_no_duck=90)["passed"])

    def test_live_playback_keeps_the_wall_clock_separate_from_the_acoustic_result(self):
        for peak, slow in ((349, 0), (350, 1), (10123, 4)):
            with self.subTest(peak=peak):
                text = self.live_cycle().replace("max_wall_us=520", f"max_wall_us={peak}")
                text = text.replace("wall_ge_350us=3", f"wall_ge_350us={slow}")
                trace = validate_cycle_sessions(text, 1, verify_no_duck=90)
                self.assertTrue(trace["passed"], trace)

    def test_live_playback_completion_must_belong_to_the_live_mic_interval(self):
        text = self.live_cycle()
        stop = next(line for line in text.splitlines() if "Realtime voice output.stop:" in line) + "\n"
        for marker in (result("wake"), "Conversation output:"):
            moved = text.replace(stop, "").replace(marker, stop + marker)
            self.assertFalse(validate_cycle_sessions(moved, 1, verify_no_duck=90)["passed"])
        extra = text.replace(stop, stop + stop.replace("completed", "malformed"))
        self.assertFalse(validate_cycle_sessions(extra, 1, verify_no_duck=90)["passed"])

    def test_cpu_budget_requires_nonempty_consistent_interrupt_free_measurements(self):
        def check(fields):
            text = self.live_cycle().replace("wall_ge_350us=3", "wall_ge_350us=3 " + fields)
            return validate_cycle_sessions(text, 1, verify_no_duck=90, verify_cpu_budget=True)["passed"]

        self.assertTrue(check("cpu_blocks=40 mean_cpu_us=150 max_cpu_us=349 cpu_ge_350us=0"))
        for fields in (
            "",
            "cpu_blocks=0 mean_cpu_us=0 max_cpu_us=0 cpu_ge_350us=0",
            "cpu_blocks=40 mean_cpu_us=0 max_cpu_us=0 cpu_ge_350us=0",
            "cpu_blocks=40 mean_cpu_us=150 max_cpu_us=350 cpu_ge_350us=1",
            "cpu_blocks=40 mean_cpu_us=150 max_cpu_us=360 cpu_ge_350us=2",
        ):
            with self.subTest(fields=fields):
                self.assertFalse(check(fields))

    def test_live_playback_needs_independent_nonempty_evidence_in_every_cycle(self):
        for old, new in (
            ("candidates=0", "candidates=1"), ("candidates=0", ""),
            ("attenuated_frames=0", "attenuated_frames=1"), ("attenuated_frames=0", ""),
            ("frames=3 attenuated", "frames=0 attenuated"), ("hops=96", "hops=0"),
            ("blocks=48", "blocks=0"), (result("audio_live"), ""),
            ("reference_windows=24", ""), ("reference_windows=24", "reference_windows=0"),
            ("reference_windows=24", "reference_windows=50"),
            ("frames=3 attenuated", "frames=1 attenuated"),
            ("epoch=1 reason=completed", "epoch=2 reason=completed"),
            ("wall_ge_350us=3", ""), ("wall_ge_350us=3", "wall_ge_350us=49"),
            ("wall_ge_350us=3", "wall_ge_350us=0"), ("blocks=48", "blocks=1"),
            ("mean_wall_us=241", ""), ("mean_wall_us=241", "mean_wall_us=521"),
            ("max_wall_us=520", "max_wall_us=349"), ("max_wall_us=520", ""),
            ("max_wall_us=520", "max_wall_us=12000"),
            ("mean_wall_us=241", "mean_wall_us=519"),
            ("max_wall_us=520", "max_wall_us=520 max_wall_us=520"),
            ("internal_min=16080", "internal_min=0"), ("dma_min=16076", "dma_min=0"),
            ("I (110)", "AFE VAD confirmed: power=4096\nI (110)"),
            ("I (110)", "Codec write failed: 1\nI (110)"),
            ("I (110)", "Playback queue full; dropped a TTS frame\nI (110)"),
            ("hops=96", "hops=44"), ("dma_min=16076", ""), ("internal_min=16080", ""),
            ("dma_largest=8192", "dma_largest=8191"), ("internal_largest=16384", ""),
            ("reason=completed", "reason=unknown"), ("volume=90", "volume=9"),
            ("Conversation output:", "Missing:"), ("Dual-mic stats:", "Missing:"),
        ):
            with self.subTest(old=old, new=new):
                text = self.live_cycle(final=False) + self.live_cycle(2).replace(old, new)
                trace = validate_cycle_sessions(text, 2, verify_no_duck=90)
                self.assertTrue(trace["sessions"][0]["passed"], trace)
                self.assertFalse(trace["sessions"][1]["passed"], trace)
                self.assertFalse(trace["passed"])

    def test_codec_control_errors_fail_only_the_affected_cycle_despite_clean_pcm_stats(self):
        for message in ("I2C_If: Fail to write to dev 30", "I2C_If: Fail to read from dev 30",
                        "AudioCodecOutput: Failed to set volume to 100",
                        "AudioCodecOutput: Failed to open codec: 1", "AudioCodecOutput: Codec write failed: 1",
                        "AudioCodecOutput: Transient codec open error (-1); retrying once",
                        "AudioCodecOutput: Transient open volume write error (-1); retrying once"):
            with self.subTest(message=message):
                second = cycle_log(2, 2, True).replace("I (110)", f"E (109) {message}\nI (110)", 1)
                trace = validate_cycle_sessions(cycle_log(2) + second, 2)
                self.assertTrue(trace["sessions"][0]["passed"], trace)
                self.assertFalse(trace["sessions"][1]["passed"], trace)
                self.assertFalse(trace["passed"])

    def test_live_playback_checks_codec_errors_without_matching_other_i2c_clients(self):
        text = self.live_cycle().replace("I (110)", "I (109) Touch: I2C poll complete\nI (110)")
        self.assertTrue(validate_cycle_sessions(text, 1, verify_no_duck=90)["passed"])
        text = text.replace("I (109) Touch: I2C poll complete", "E (109) I2C_If: Fail to write to dev 30")
        self.assertFalse(validate_cycle_sessions(text, 1, verify_no_duck=90)["passed"])

    def test_live_playback_rejects_borrowed_or_reordered_counters(self):
        text = self.live_cycle()
        for marker in ("Dual-mic stats:", "Conversation output:", result("audio_live")):
            line = next(line for line in text.splitlines() if marker in line) + "\n"
            self.assertFalse(validate_cycle_sessions(text.replace(line, line * 2), 1, verify_no_duck=90)["passed"])
            early = text.replace(line, "").replace(result("wake"), line + result("wake"))
            self.assertFalse(validate_cycle_sessions(early, 1, verify_no_duck=90)["passed"])

    def test_live_gate_requires_a_physical_microphone_run(self):
        argv = ["run_serial_voice_test.py", "--wav", "missing.wav", "--log", "missing.log",
                "--verify-no-duck", "90"]
        with patch.object(sys, "argv", argv), contextlib.redirect_stderr(io.StringIO()) as errors:
            with self.assertRaises(SystemExit):
                tool.main()
        self.assertIn("requires --live-mic-playback", errors.getvalue())

    def test_server_interruptions_are_distinct_from_local_vad_and_scoped_to_one_cycle(self):
        marker = "I (111) VoiceAssistantService: Realtime voice output.stop: epoch=1 reason="
        stats = "I (111) VoiceAssistantService: Playback audio stats:"
        first = cycle_log().replace(stats, marker + "interrupted\n" + stats)
        second = cycle_log(1, 2, True).replace(stats, marker + "completed\n" + stats)
        text = first + with_interruptions(second, (1, 1, 1))
        self.assertEqual(tool.output_stop_counts(text), {
            "server_interruptions": 1, "completed_outputs": 1, "unknown_output_stops": 0,
        })
        trace = validate_cycle_sessions(text, 2)
        self.assertFalse(trace["passed"])
        a, b = trace["sessions"]
        self.assertFalse(a["passed"])
        self.assertTrue(b["passed"])
        self.assertEqual((a["server_interruptions"], a["vad_interruptions"]), (1, 0))
        self.assertEqual((b["server_interruptions"], b["vad_interruptions"]), (0, 1))
        self.assertFalse(validate_same_session_turns(valid_log().replace(
            stats, marker + "interrupted\n" + stats), 2)["passed"])

    def test_legacy_and_unfamiliar_stop_reasons_do_not_imply_a_server_interruption(self):
        self.assertEqual(tool.output_stop_counts(valid_log())["server_interruptions"], 0)
        text = cycle_log(final=True).replace(
            "I (111)", "I (110) VoiceAssistantService: Realtime voice output.stop: "
            "epoch=1 reason=unknown\nI (111)")
        trace = validate_cycle_sessions(text, 1)
        self.assertTrue(trace["passed"], trace)
        self.assertEqual(trace["sessions"][0]["unknown_output_stops"], 1)
        self.assertEqual(trace["sessions"][0]["completed_outputs"], 0)

    def test_each_cycle_allows_multiple_completed_playbacks(self):
        trace = validate_cycle_sessions(cycle_log(2) + cycle_log(3, 2, True), 2)
        self.assertTrue(trace["passed"], trace)
        self.assertEqual([cycle["playback_stats_events"] for cycle in trace["sessions"]], [2, 3])

    def test_actual_legacy_gate_accepts_stats_from_the_wrong_cycle(self):
        second = "\n".join(line for line in cycle_log(1, 2, True).splitlines()
                           if "Playback started:" not in line and "Playback audio stats:" not in line)
        text = cycle_log(2) + second
        summary = tool.parse_log(text)
        summary.update(vad_interruptions=0, afe_vad_confirmations=0, vad_ends=0)
        stats = [{key: int(value) for key, value in re.findall(
            r"(packets|decoded_frames|pcm_bytes|write_failures)=(\d+)", line)}
            for line in text.splitlines() if "Playback audio stats:" in line]
        trace = validate_cycle_sessions(text, 2)
        context = dict(turns=None, error=None, summary=summary, cycles=2, completed=2,
                       cycle_trace=trace, stats=stats,
                       args=SimpleNamespace(live_mic_playback=False, barge_in=False, interruptions=1))
        legacy = Path(__file__).with_name("legacy-cycle-gate.expr").read_text(encoding="utf-8")
        self.assertTrue(eval(compile(ast.parse(legacy, mode="eval"), "legacy-cycle-gate", "eval"), context))
        source = ast.parse((TOOLS / "run_serial_voice_test.py").read_text(encoding="utf-8"))
        assignment = next(node for node in ast.walk(source) if isinstance(node, ast.Assign)
                          and any(isinstance(target, ast.Name) and target.id == "cycle_gate"
                                  for target in node.targets))
        current = compile(ast.Expression(assignment.value), "current-cycle-gate", "eval")
        self.assertFalse(eval(current, context))
        self.assertTrue(trace["sessions"][0]["passed"])
        self.assertFalse(trace["sessions"][1]["passed"])

    def test_barge_in_counts_cannot_be_borrowed_from_another_cycle(self):
        source = ast.parse((TOOLS / "run_serial_voice_test.py").read_text(encoding="utf-8"))
        expressions = {
            name: compile(ast.Expression(next(node.value for node in ast.walk(source)
                          if isinstance(node, ast.Assign) and any(
                              isinstance(target, ast.Name) and target.id == name for target in node.targets))),
                          name, "eval")
            for name in ("cycle_trace", "cycle_gate")
        }
        legacy = Path(__file__).with_name("legacy-cycle-gate.expr").read_text(encoding="utf-8")
        legacy_gate = compile(ast.parse(legacy, mode="eval"), "legacy-cycle-gate", "eval")
        for shifted_counter in (0, 1, 2, None):
            with self.subTest(shifted_counter=shifted_counter):
                first = [2 if shifted_counter in (index, None) else 1 for index in range(3)]
                second = [0 if shifted_counter in (index, None) else 1 for index in range(3)]
                text = with_interruptions(cycle_log(1), first) + with_interruptions(cycle_log(1, 2, True), second)
                summary = tool.parse_log(text)
                summary.update(vad_interruptions=text.count("TTS interrupted:"),
                               afe_vad_confirmations=text.count("AFE VAD confirmed:"),
                               vad_ends=text.count("VAD end sent:"))
                context = dict(turns=None, text=text, error=None, summary=summary, cycles=2, completed=2,
                               stats=[dict(packets=3, decoded_frames=3, pcm_bytes=12, write_failures=0)] * 2,
                               validate_cycle_sessions=validate_cycle_sessions,
                               args=SimpleNamespace(live_mic_playback=False, barge_in=True, interruptions=1,
                                                    verify_cpu_budget=False))
                self.assertTrue(eval(legacy_gate, context))
                context["cycle_trace"] = eval(expressions["cycle_trace"], context)
                self.assertFalse(eval(expressions["cycle_gate"], context))
                self.assertTrue(all(not cycle["passed"] for cycle in context["cycle_trace"]["sessions"]))
                context["args"].barge_in = False
                context["cycle_trace"] = eval(expressions["cycle_trace"], context)
                self.assertTrue(eval(expressions["cycle_gate"], context))

    def test_barge_in_requires_the_requested_count_in_each_cycle(self):
        text = with_interruptions(cycle_log(1), (1, 1, 1)) + with_interruptions(cycle_log(1, 2, True), (1, 1, 1))
        trace = validate_cycle_sessions(text, 2, expected_interruptions=1)
        self.assertTrue(trace["passed"], trace)
        self.assertEqual([(cycle["vad_interruptions"], cycle["afe_vad_confirmations"], cycle["vad_ends"])
                          for cycle in trace["sessions"]], [(1, 1, 1), (1, 1, 1)])
        self.assertFalse(validate_cycle_sessions(text, 2, expected_interruptions=2)["passed"])

    def test_missing_lifecycle_evidence_cannot_be_borrowed_from_another_cycle(self):
        for cycle in range(2):
            for marker in ("Realtime voice session ready:", "Sent speech input start:",
                           "Interaction started:", "Interaction stopped:", "Playback started:",
                           "Playback audio stats:", "Voice websocket cleanup started",
                           "Voice websocket destroy completed:", "Always-on wake monitoring armed"):
                with self.subTest(cycle=cycle + 1, marker=marker):
                    pieces = [cycle_log(2), cycle_log(2, 2, True)]
                    pieces[cycle] = "\n".join(line for line in pieces[cycle].splitlines()
                                                if marker not in line) + "\n"
                    trace = validate_cycle_sessions("".join(pieces), 2)
                    self.assertFalse(trace["passed"], trace)
                    self.assertFalse(trace["sessions"][cycle]["passed"])

    def test_each_stats_record_requires_positive_audio_and_successful_writes(self):
        for cycle in range(2):
            for before, after in (("packets=3", "packets=0"), ("decoded_frames=3", "decoded_frames=0"),
                                  ("pcm_bytes=12", ""), ("write_failures=0", "write_failures=1")):
                with self.subTest(cycle=cycle + 1, failure=after):
                    pieces = [cycle_log(2), cycle_log(2, 2, True)]
                    pieces[cycle] = pieces[cycle].replace(before, after, 1)
                    self.assertFalse(validate_cycle_sessions("".join(pieces), 2)["passed"])

    def test_interrupted_playback_need_not_publish_completion_stats(self):
        text = cycle_log(2, final=True)
        text = "\n".join(line for line in text.splitlines() if "I (111)" not in line)
        trace = validate_cycle_sessions(text, 1)
        self.assertTrue(trace["passed"], trace)
        self.assertEqual(trace["sessions"][0]["playback_start_events"], 2)
        self.assertEqual(trace["sessions"][0]["playback_stats_events"], 1)

    def test_natural_timeout_may_stop_and_rearm_before_explicit_stop_reply(self):
        text = cycle_log(2, final=True).replace(result("stop") + "\n", "")
        text = text.replace(result("audio_clear"), result("stop") + "\n" + result("audio_clear"))
        trace = validate_cycle_sessions(text, 1)
        self.assertTrue(trace["passed"], trace)

    def test_async_startup_and_playback_logs_need_not_follow_wake_ack_or_start_log(self):
        lines = cycle_log(1, final=True).splitlines()
        wake = lines.pop(lines.index(result("wake")))
        start = next(line for line in lines if "Interaction started:" in line)
        lines.remove(start)
        position = next(index for index, line in enumerate(lines) if "Playback started:" in line) + 1
        lines[position:position] = [wake, start]
        trace = validate_cycle_sessions("\n".join(lines), 1)
        self.assertTrue(trace["passed"], trace)

    def test_inflight_io_stats_may_arrive_during_transport_cleanup(self):
        lines = cycle_log(1, final=True).splitlines()
        stats = next(line for line in lines if "Playback audio stats:" in line)
        lines.remove(stats)
        position = next(index for index, line in enumerate(lines) if "Voice websocket destroy completed:" in line)
        lines.insert(position, stats)
        self.assertTrue(validate_cycle_sessions("\n".join(lines), 1)["passed"])

    def test_wrong_session_focus_or_destroy_result_is_not_success(self):
        for old, new in (("input start: session=cycle-session-2", "input start: session=old-session"),
                         ("Interaction stopped: focus_token=2", "Interaction stopped: focus_token=1"),
                         ("destroy completed: result=ESP_OK", "destroy completed: result=ESP_FAIL")):
            with self.subTest(replacement=new):
                text = cycle_log(2) + cycle_log(1, 2, True).replace(old, new)
                self.assertFalse(validate_cycle_sessions(text, 2)["passed"])

    def test_replayed_session_cannot_be_counted_as_another_cycle(self):
        text = cycle_log(1) + cycle_log(1, 2, True).replace("cycle-session-2", "cycle-session-1")
        self.assertFalse(validate_cycle_sessions(text, 2)["passed"])

    def test_playback_and_cleanup_evidence_must_be_in_lifecycle_order(self):
        for marker, insert_before in (("Playback audio stats:", "Playback started:"),
                                      ("Voice websocket destroy completed:", "Voice websocket cleanup started"),
                                      ("Always-on wake monitoring armed", "Interaction stopped:")):
            with self.subTest(marker=marker):
                lines = cycle_log(1, final=True).splitlines()
                moved = next(line for line in lines if marker in line)
                lines.remove(moved)
                position = next(index for index, line in enumerate(lines) if insert_before in line)
                lines.insert(position, moved)
                self.assertFalse(validate_cycle_sessions("\n".join(lines), 1)["passed"])

    def test_each_cycle_needs_its_stop_reply_and_final_input_cleanup(self):
        for cycle in range(2):
            pieces = [cycle_log(1), cycle_log(1, 2, True)]
            pieces[cycle] = pieces[cycle].replace(result("stop") + "\n", "")
            self.assertFalse(validate_cycle_sessions("".join(pieces), 2)["passed"])
        for final_clear in ("", result("audio_clear", False)):
            text = cycle_log(1, final=True).replace(result("audio_clear"), final_clear)
            self.assertFalse(validate_cycle_sessions(text, 1)["passed"])

    def test_missing_extra_or_unowned_interactions_do_not_pass(self):
        self.assertFalse(validate_cycle_sessions("", 1)["passed"])
        self.assertFalse(validate_cycle_sessions(cycle_log(1, final=True), 2)["passed"])
        self.assertFalse(validate_cycle_sessions(cycle_log(1) + cycle_log(1, 2, True), 1)["passed"])
        text = "I (10) VoiceAssistantService: Interaction stopped: focus_token=9\n" + cycle_log(1, final=True)
        self.assertFalse(validate_cycle_sessions(text, 1)["passed"])


if __name__ == "__main__":
    unittest.main()
