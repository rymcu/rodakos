#!/usr/bin/env python3
"""Unit tests for tools/serial_screen_mirror.py."""

from __future__ import annotations

from collections import deque
import http.client
import json
from pathlib import Path
import random
import sys
import tempfile
import threading
import time
import unittest

TOOLS_DIR = Path(__file__).resolve().parent
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import serial_screen_mirror as mirror  # noqa: E402


def _make_dashboard_rgb565(width: int, height: int, accent: int = 0x3DDF) -> bytes:
    buf = bytearray(width * height * 2)
    for y in range(height):
        for x in range(width):
            if y < 24:
                px = 0x2124
            elif (x // 32 + y // 32) % 3 == 0:
                px = accent ^ ((x // 8) * 0x0821 & 0xFFFF)
            else:
                px = 0x1082
            off = (y * width + x) * 2
            buf[off] = px & 0xFF
            buf[off + 1] = (px >> 8) & 0xFF
    return bytes(buf)


def _make_noise_rgb565(width: int, height: int, seed: int = 42) -> bytes:
    rng = random.Random(seed)
    return rng.randbytes(width * height * 2)


class FakeSerialPort:
    def __init__(self, rx_bytes: bytes = b"") -> None:
        self._rx = deque(rx_bytes)
        self.tx = bytearray()
        self.closed = False
        self.dtr = True
        self.rts = True
        self.port: str | None = None
        self.opened = False
        self.dtr_at_open: bool | None = None
        self.rts_at_open: bool | None = None
        self._lock = threading.Lock()

    @property
    def in_waiting(self) -> int:
        with self._lock:
            return min(len(self._rx), 64)

    def open(self) -> None:
        self.dtr_at_open = self.dtr
        self.rts_at_open = self.rts
        self.opened = True

    def feed_rx(self, data: bytes) -> None:
        with self._lock:
            self._rx.extend(data)

    def read(self, count: int = 1) -> bytes:
        with self._lock:
            if not self._rx:
                return b""
            n = min(max(1, count), len(self._rx))
            return bytes(self._rx.popleft() for _ in range(n))

    def write(self, data: bytes) -> int:
        with self._lock:
            self.tx.extend(data)
        return len(data)

    def flush(self) -> None:
        return

    def close(self) -> None:
        self.closed = True


class FakeSerialModule:
    def __init__(self) -> None:
        self.instances: list[FakeSerialPort] = []
        self.init_kwargs: list[dict[str, object]] = []

    def Serial(self, **kwargs: object) -> FakeSerialPort:  # noqa: N802
        self.init_kwargs.append(dict(kwargs))
        if kwargs.get("port") is not None:
            raise AssertionError("Serial(port=...) must be None so open() is not called before dtr/rts=False")
        inst = FakeSerialPort()
        self.instances.append(inst)
        return inst


class SerialScreenMirrorTests(unittest.TestCase):
    def test_open_serial_no_reset_never_pulses_dtr_or_rts(self) -> None:
        fake_mod = FakeSerialModule()
        port = mirror.open_serial_no_reset("COM6", baudrate=115200, serial_module=fake_mod)
        self.assertEqual(len(fake_mod.instances), 1)
        self.assertIsNone(fake_mod.init_kwargs[0]["port"])
        self.assertIs(fake_mod.init_kwargs[0]["dsrdtr"], False)
        self.assertIs(fake_mod.init_kwargs[0]["rtscts"], False)
        self.assertTrue(port.opened)
        self.assertEqual(port.port, "COM6")
        self.assertIs(port.dtr_at_open, False)
        self.assertIs(port.rts_at_open, False)
        self.assertIs(port.dtr, False)
        self.assertIs(port.rts, False)

    def test_png_lossless_bijection_across_rgb565_space(self) -> None:
        # Exercise every single 16-bit RGB565 value (0..65535) in a 256x256 image!
        all_rgb565 = b"".join(px.to_bytes(2, "little") for px in range(65536))
        png = mirror.rgb565_le_to_png_bytes(256, 256, all_rgb565)
        self.assertIn(b"sBIT", png)
        w, h, recovered = mirror.png_bytes_to_rgb565_le(png)
        self.assertEqual((w, h), (256, 256))
        self.assertEqual(recovered, all_rgb565)

    def test_rle_and_raw_packet_roundtrip(self) -> None:
        ui = _make_dashboard_rgb565(320, 240, 0x07E0)
        pkt = mirror.encode_binary_packet(
            12, 320, 240, ui, flags=mirror.FLAG_SINGLE_SNAP | mirror.FLAG_PRIVACY_MASKED
        )
        self.assertLess(len(pkt), len(ui) // 4)
        frame, consumed = mirror.decode_binary_packet(pkt)
        assert frame is not None
        self.assertEqual(consumed, len(pkt))
        self.assertEqual(frame.seq, 12)
        self.assertEqual(frame.codec, mirror.CODEC_RLE_RGB565)
        self.assertEqual(frame.rgb565, ui)

        noise = _make_noise_rgb565(120, 90, seed=99)
        noise_pkt = mirror.encode_binary_packet(13, 120, 90, noise)
        noise_frame, noise_consumed = mirror.decode_binary_packet(noise_pkt)
        assert noise_frame is not None
        self.assertEqual(noise_consumed, len(noise_pkt))
        self.assertEqual(noise_frame.codec, mirror.CODEC_RAW_RGB565_LE)
        self.assertEqual(noise_frame.rgb565, noise)

    def test_stream_parser_interleaved_logs_sticky_split_and_corrupt_crc_recovery(self) -> None:
        f1 = _make_dashboard_rgb565(64, 48, 0xF800)
        f2 = _make_dashboard_rgb565(64, 48, 0x07E0)
        f3 = _make_noise_rgb565(32, 24, seed=7)

        p1 = mirror.encode_binary_packet(1, 64, 48, f1)
        p2_bad = bytearray(mirror.encode_binary_packet(2, 64, 48, f2))
        p2_bad[mirror.HEADER_BYTES] ^= 0xFF  # Corrupt payload -> CRC32 mismatch!
        p3 = mirror.encode_binary_packet(3, 32, 24, f3)

        w1 = mirror.format_base64_chunks(1, p1)
        first_nl = w1.index("\n")
        mixed = (
            "I (10) RodakOS: Starting RodakOS with Board Manager HAL\r\n"
            "I (11) Test: RSM1: fake log marker must never count as CRC error\r\n"
            "W (12) WiFi: sticky log without newline"
            + w1[: first_nl + 1]
            + 'I (13) Provision: {"ssid":"Corp","password":"SuperSecretWifiPassword!"}\r\n'
            + w1[first_nl + 1 :]
            + mirror.format_base64_chunks(2, bytes(p2_bad)).rstrip("\n")
            + mirror.format_base64_chunks(3, p3)
            + "<<RSM1:77:0:2:AAAARODAK_LVGL_ALLOC_FAIL index=1 size=32\n"
        ).encode("utf-8")
        # Also append sticky binary packets (corrupt-CRC + truncated + valid) right after Base64 stream:
        mixed += bytes(p2_bad) + p3[:28] + p1 + b"I (14) Main: health ok\n"

        frames: list[mirror.DecodedFrame] = []
        logs: list[str] = []
        parser = mirror.SerialMirrorStreamParser(on_frame=frames.append, on_text_line=logs.append)
        # Feed in 1-byte and 5-byte alternating split chunks.
        idx = 0
        step = 1
        while idx < len(mixed):
            parser.push_bytes(mixed[idx : idx + step])
            idx += step
            step = 5 if step == 1 else 1
        parser.flush_pending_text()

        self.assertEqual([f.seq for f in frames], [1, 3, 1])
        self.assertEqual(frames[0].rgb565, f1)
        self.assertEqual(frames[1].rgb565, f3)
        self.assertEqual(frames[2].rgb565, f1)
        self.assertGreaterEqual(parser.crc_errors, 2)
        self.assertGreaterEqual(parser.corrupt_chunks, 1)
        joined_logs = "\n".join(logs)
        self.assertNotIn("SuperSecretWifiPassword!", joined_logs)
        self.assertIn("[REDACTED]", joined_logs)

    def test_console_log_sanitization_strips_ansi_and_secrets(self) -> None:
        raw = (
            '\x1b[32mI (50) Prov: {"ssid":"Lab","password":"my-pw",'
            '"binding_nonce":"abc123","access_token":"tok_xyz"}\x1b[0m '
            "Authorization: Bearer eyJhbGciOiJIUzI1NiJ9.secret "
            "RODAK_RELEASE_TEST_V1 wifi_switch HomeNet MyPlainPass"
        )
        clean = mirror.sanitize_console_line(raw)
        self.assertNotIn("\x1b", clean)
        self.assertNotIn("my-pw", clean)
        self.assertNotIn("abc123", clean)
        self.assertNotIn("tok_xyz", clean)
        self.assertNotIn("eyJhbGciOiJIUzI1NiJ9.secret", clean)
        self.assertNotIn("MyPlainPass", clean)
        self.assertIn("RODAK_RELEASE_TEST_V1 wifi_switch HomeNet [REDACTED]", clean)

    def test_snap_ignores_preview_frames_before_and_after_the_reply(self) -> None:
        def wire(seq: int, flags: int) -> bytes:
            pixels = bytes([seq, 0]) * 256
            packet = mirror.encode_binary_packet(seq, 16, 16, pixels, flags=flags)
            return mirror.format_base64_chunks(seq, packet).encode("ascii")

        class CoalescedPort(FakeSerialPort):
            @property
            def in_waiting(self) -> int:
                return len(self._rx)

        preview = mirror.FLAG_PRIVACY_MASKED
        reply = preview | mirror.FLAG_SINGLE_SNAP
        stream = wire(41, preview) + wire(42, reply) + wire(43, preview)
        for port_type in (FakeSerialPort, CoalescedPort):
            with self.subTest(port=port_type.__name__), tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp) / "snap.png"
                result = mirror.capture_single_snap(port_type(stream), path, timeout_s=1)
                self.assertEqual(result["seq"], 42)
                self.assertEqual(mirror.png_bytes_to_rgb565_le(path.read_bytes())[2], bytes([42, 0]) * 256)

    def test_capture_single_snap_recovers_after_corrupt_packet_and_writes_png(self) -> None:
        img = _make_dashboard_rgb565(96, 64, 0xFFE0)
        bad_pkt = bytearray(mirror.encode_binary_packet(1, 96, 64, img, flags=mirror.FLAG_SINGLE_SNAP))
        bad_pkt[-1] ^= 0x01  # Flip CRC byte.
        good_pkt = mirror.encode_binary_packet(2, 96, 64, img, flags=mirror.FLAG_SINGLE_SNAP)
        rx = (
            "I (99) Main: busy logging\r\n"
            + mirror.format_base64_chunks(1, bytes(bad_pkt))
            + mirror.format_base64_chunks(2, good_pkt)
        ).encode("utf-8")

        fake_port = FakeSerialPort(rx_bytes=rx)
        with tempfile.TemporaryDirectory() as tmp:
            out_png = Path(tmp) / "snap" / "out.png"
            summary = mirror.capture_single_snap(fake_port, out_png, timeout_s=3.0)
            self.assertEqual(fake_port.tx, b"RODAK_RELEASE_TEST_V1 screen_mirror snap\n")
            self.assertTrue(out_png.is_file())
            self.assertEqual(summary["seq"], 2)
            self.assertEqual(summary["crc_errors"], 1)
            w, h, pixels = mirror.png_bytes_to_rgb565_le(out_png.read_bytes())
            self.assertEqual((w, h), (96, 64))
            self.assertEqual(pixels, img)

    def test_loopback_server_enforces_127_0_0_1_host_origin_and_recording(self) -> None:
        for forbidden_bind in ("0.0.0.0", "::", "::1", "localhost", "192.168.1.10", ""):
            with self.assertRaises(ValueError):
                mirror.validate_loopback_bind_host(forbidden_bind)

        with tempfile.TemporaryDirectory() as tmp:
            rec_dir = Path(tmp) / "rec"
            state = mirror.MirrorPreviewState(record_dir=rec_dir, auto_record=False)
            fake_port = FakeSerialPort()
            runner = mirror.SerialMirrorSessionRunner(
                fake_port, state, fps=5, heartbeat_interval_s=0.5
            )
            httpd = mirror.MirrorHTTPServer("127.0.0.1", 0, state)
            port_num = httpd.server_port
            server_thread = threading.Thread(target=httpd.serve_forever, kwargs={"poll_interval": 0.05}, daemon=True)
            server_thread.start()
            runner.start()
            try:
                # 1. Spoofed Host header (DNS rebinding) -> 403 Forbidden.
                conn = http.client.HTTPConnection("127.0.0.1", port_num, timeout=3)
                conn.request("GET", "/api/status", headers={"Host": f"evil.example:{port_num}"})
                resp = conn.getresponse()
                resp.read()
                conn.close()
                self.assertEqual(resp.status, 403)

                # 2. Spoofed Host `localhost:<port>` -> 403 Forbidden (strict 127.0.0.1:<port>).
                conn = http.client.HTTPConnection("127.0.0.1", port_num, timeout=3)
                conn.request("GET", "/api/status", headers={"Host": f"localhost:{port_num}"})
                resp = conn.getresponse()
                resp.read()
                conn.close()
                self.assertEqual(resp.status, 403)

                # 3. Cross-origin GET or POST -> 403 Forbidden.
                conn = http.client.HTTPConnection("127.0.0.1", port_num, timeout=3)
                conn.request(
                    "POST",
                    "/api/record",
                    body=b'{"active": true}',
                    headers={
                        "Host": f"127.0.0.1:{port_num}",
                        "Origin": "http://attacker.example",
                        "Content-Type": "application/json",
                    },
                )
                resp = conn.getresponse()
                resp.read()
                conn.close()
                self.assertEqual(resp.status, 403)

                # 4. POST without Origin AND without X-Rodak-Mirror header -> 403 Forbidden.
                conn = http.client.HTTPConnection("127.0.0.1", port_num, timeout=3)
                conn.request(
                    "POST",
                    "/api/record",
                    body=b'{"active": true}',
                    headers={"Host": f"127.0.0.1:{port_num}", "Content-Type": "application/json"},
                )
                resp = conn.getresponse()
                resp.read()
                conn.close()
                self.assertEqual(resp.status, 403)

                # 5. Valid loopback Origin POST enables recording -> 200 OK.
                valid_headers = {
                    "Host": f"127.0.0.1:{port_num}",
                    "Origin": f"http://127.0.0.1:{port_num}",
                    "Content-Type": "application/json",
                }
                conn = http.client.HTTPConnection("127.0.0.1", port_num, timeout=3)
                conn.request("POST", "/api/record", body=b'{"active": true}', headers=valid_headers)
                resp = conn.getresponse()
                rec_on = json.loads(resp.read().decode("utf-8"))
                conn.close()
                self.assertEqual(resp.status, 200)
                self.assertTrue(rec_on["recording"])

                # Feed 2 valid frames + 1 secret-bearing console log into fake serial RX:
                img1 = _make_dashboard_rgb565(64, 48, 0x001F)
                img2 = _make_dashboard_rgb565(64, 48, 0xF81F)
                rx_payload = (
                    'I (55) Auth: token=top_secret_123\n'
                    + mirror.format_base64_chunks(10, mirror.encode_binary_packet(10, 64, 48, img1))
                    + mirror.format_base64_chunks(11, mirror.encode_binary_packet(11, 64, 48, img2))
                ).encode("utf-8")
                fake_port.feed_rx(rx_payload)

                # Wait for runner to decode both frames and send at least 1 periodic heartbeat:
                deadline = time.monotonic() + 3.0
                status_data: dict[str, object] = {}
                while time.monotonic() < deadline:
                    conn = http.client.HTTPConnection("127.0.0.1", port_num, timeout=3)
                    conn.request("GET", "/api/status", headers={"Host": f"127.0.0.1:{port_num}"})
                    resp = conn.getresponse()
                    status_data = json.loads(resp.read().decode("utf-8"))
                    conn.close()
                    if status_data.get("frames_ok") == 2 and int(status_data.get("lease_renewals", 0)) >= 2:
                        break
                    time.sleep(0.05)

                self.assertEqual(status_data.get("frames_ok"), 2)
                self.assertEqual(status_data.get("recorded_frames"), 2)
                self.assertGreaterEqual(int(status_data.get("lease_renewals", 0)), 2)
                self.assertNotIn("top_secret_123", "\n".join(status_data.get("logs", [])))

                # Fetch /api/frame.png and verify lossless pixels of frame 11:
                conn = http.client.HTTPConnection("127.0.0.1", port_num, timeout=3)
                conn.request("GET", "/api/frame.png", headers={"Host": f"127.0.0.1:{port_num}"})
                resp = conn.getresponse()
                png_body = resp.read()
                conn.close()
                self.assertEqual(resp.status, 200)
                self.assertEqual(mirror.png_bytes_to_rgb565_le(png_body), (64, 48, img2))

                # Stop recording -> writes recording_manifest.json:
                conn = http.client.HTTPConnection("127.0.0.1", port_num, timeout=3)
                conn.request("POST", "/api/record", body=b'{"active": false}', headers=valid_headers)
                resp = conn.getresponse()
                resp.read()
                conn.close()
                self.assertEqual(resp.status, 200)
            finally:
                httpd.shutdown()
                httpd.server_close()
                runner.stop()

            manifest = json.loads((rec_dir / "recording_manifest.json").read_text(encoding="utf-8"))
            self.assertEqual(manifest["recorded_frames"], 2)
            self.assertEqual(len(manifest["frames"]), 2)
            self.assertTrue((rec_dir / manifest["frames"][0]["file"]).is_file())
            tx_text = fake_port.tx.decode("ascii")
            self.assertIn("RODAK_RELEASE_TEST_V1 screen_mirror start 5\n", tx_text)
            self.assertIn("RODAK_RELEASE_TEST_V1 screen_mirror heartbeat\n", tx_text)
            self.assertIn("RODAK_RELEASE_TEST_V1 screen_mirror stop\n", tx_text)


if __name__ == "__main__":
    unittest.main()
