#!/usr/bin/env python3
"""Diagnostic USB serial screen mirror, single-frame lossless PNG snap, and 127.0.0.1 preview."""

from __future__ import annotations

import argparse
import base64
from collections import deque
from dataclasses import dataclass
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import re
import struct
import sys
import threading
import time
from typing import Any, Callable
from urllib.parse import urlparse
import zlib

try:
    import serial
except ImportError:  # Offline tests and --help do not require pyserial.
    serial = None


MAGIC = b"RSM1"
VERSION = 1
HEADER_BYTES = 20
CRC_BYTES = 4
FRAMING_BYTES = HEADER_BYTES + CRC_BYTES
MAX_DIMENSION = 1024
MAX_PAYLOAD_BYTES = MAX_DIMENSION * MAX_DIMENSION * 2
RAW_CHUNK_BYTES = 240
MAX_B64_CHUNK_CHARS = 384
MAX_CHUNK_ENVELOPE_BYTES = 464
LOOPBACK_HOST = "127.0.0.1"

CODEC_RAW_RGB565_LE = 0
CODEC_RLE_RGB565 = 1

FLAG_SINGLE_SNAP = 1 << 0
FLAG_PRIVACY_MASKED = 1 << 1

HEADER_STRUCT = struct.Struct("<4sBBHIHHI")
CRC_STRUCT = struct.Struct("<I")

CHUNK_PREFIX = b"<<RSM1:"
CHUNK_SUFFIX = b">>"
CONTROL_PREFIX = "RODAK_SCREEN_MIRROR_CTL "

_ANSI_ESCAPE_RE = re.compile(r"\x1b(?:\[[0-9;?]*[A-Za-z]|\][^\x07\x1b]*(?:\x07|\x1b\\))")
_JSON_SECRET_RE = re.compile(
    r'("(?:password|passphrase|secret|device_secret|access_token|refresh_token|token|'
    r'binding_nonce|binding_proof|private_key|pin)"\s*:\s*)"(?:\\.|[^"\\])*"',
    re.IGNORECASE,
)
_KV_SECRET_RE = re.compile(
    r"\b((?:password|passphrase|secret|device_secret|access_token|refresh_token|token|"
    r"binding_nonce|binding_proof)\s*=\s*)([^\s,;]+)",
    re.IGNORECASE,
)
_BEARER_RE = re.compile(r"\b(Bearer\s+)[A-Za-z0-9._~+/=-]+", re.IGNORECASE)
_WIFI_SWITCH_RE = re.compile(
    r"(RODAK_RELEASE_TEST_V1\s+wifi_switch\s+\S+\s+)\S+",
    re.IGNORECASE,
)

_RGB565_LUT: list[bytes] | None = None
_RGB565_LUT_LOCK = threading.Lock()


def compute_crc32(data: bytes | bytearray | memoryview) -> int:
    """Compute standard IEEE 802.3 CRC-32 matching firmware ComputeScreenMirrorCrc32."""
    return zlib.crc32(data) & 0xFFFFFFFF


def sanitize_console_line(raw_line: str, *, max_chars: int = 1024) -> str:
    """Strip terminal escapes/control bytes and redact credentials/tokens from console logs."""
    cleaned = _ANSI_ESCAPE_RE.sub("", raw_line)
    cleaned = "".join(
        ch for ch in cleaned if ch == "\t" or (0x20 <= ord(ch) and ord(ch) != 0x7F)
    )
    cleaned = _JSON_SECRET_RE.sub(r'\1"[REDACTED]"', cleaned)
    cleaned = _KV_SECRET_RE.sub(r"\1[REDACTED]", cleaned)
    cleaned = _BEARER_RE.sub(r"\1[REDACTED]", cleaned)
    cleaned = _WIFI_SWITCH_RE.sub(r"\1[REDACTED]", cleaned)
    if len(cleaned) > max_chars:
        cleaned = cleaned[:max_chars] + "...[truncated]"
    return cleaned


def _get_rgb565_lut() -> list[bytes]:
    global _RGB565_LUT
    if _RGB565_LUT is not None:
        return _RGB565_LUT
    with _RGB565_LUT_LOCK:
        if _RGB565_LUT is None:
            table: list[bytes] = [b""] * 65536
            for px in range(65536):
                r5 = (px >> 11) & 0x1F
                g6 = (px >> 5) & 0x3F
                b5 = px & 0x1F
                r8 = (r5 << 3) | (r5 >> 2)
                g8 = (g6 << 2) | (g6 >> 4)
                b8 = (b5 << 3) | (b5 >> 2)
                table[px] = bytes((r8, g8, b8))
            _RGB565_LUT = table
    return _RGB565_LUT


def _png_chunk(tag: bytes, payload: bytes) -> bytes:
    crc = zlib.crc32(tag)
    crc = zlib.crc32(payload, crc) & 0xFFFFFFFF
    return struct.pack(">I", len(payload)) + tag + payload + struct.pack(">I", crc)


def rgb565_le_to_png_bytes(width: int, height: int, rgb565_le: bytes) -> bytes:
    """Convert little-endian RGB565 pixels losslessly to a standard 24-bit RGB PNG with sBIT(5,6,5)."""
    if width <= 0 or height <= 0 or width > MAX_DIMENSION or height > MAX_DIMENSION:
        raise ValueError(f"Invalid frame dimensions {width}x{height}")
    expected = width * height * 2
    if len(rgb565_le) != expected:
        raise ValueError(f"RGB565 buffer length {len(rgb565_le)} != expected {expected}")

    lut = _get_rgb565_lut()
    scanlines = bytearray()
    stride = width * 2
    for y in range(height):
        scanlines.append(0)  # PNG filter type 0 (None).
        row_off = y * stride
        for x in range(0, stride, 2):
            px = rgb565_le[row_off + x] | (rgb565_le[row_off + x + 1] << 8)
            scanlines.extend(lut[px])

    ihdr = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    sbit = bytes((5, 6, 5))
    idat = zlib.compress(bytes(scanlines), level=6)
    return (
        b"\x89PNG\r\n\x1a\n"
        + _png_chunk(b"IHDR", ihdr)
        + _png_chunk(b"sBIT", sbit)
        + _png_chunk(b"IDAT", idat)
        + _png_chunk(b"IEND", b"")
    )


def png_bytes_to_rgb565_le(png_bytes: bytes) -> tuple[int, int, bytes]:
    """Decode a filter-0 24-bit RGB PNG back to exact little-endian RGB565 bytes."""
    if not png_bytes.startswith(b"\x89PNG\r\n\x1a\n"):
        raise ValueError("Invalid PNG signature")
    cursor = 8
    width = 0
    height = 0
    idat_parts: list[bytes] = []
    while cursor + 8 <= len(png_bytes):
        (length,) = struct.unpack_from(">I", png_bytes, cursor)
        tag = png_bytes[cursor + 4 : cursor + 8]
        body_start = cursor + 8
        body_end = body_start + length
        if body_end + 4 > len(png_bytes):
            raise ValueError("Truncated PNG chunk")
        body = png_bytes[body_start:body_end]
        (expected_crc,) = struct.unpack_from(">I", png_bytes, body_end)
        actual_crc = zlib.crc32(body, zlib.crc32(tag)) & 0xFFFFFFFF
        if actual_crc != expected_crc:
            raise ValueError(f"PNG chunk {tag!r} CRC mismatch")
        if tag == b"IHDR":
            width, height, depth, color_type, comp, filt, interlace = struct.unpack(
                ">IIBBBBB", body
            )
            if (depth, color_type, comp, filt, interlace) != (8, 2, 0, 0, 0):
                raise ValueError("Unsupported PNG IHDR format")
        elif tag == b"IDAT":
            idat_parts.append(body)
        elif tag == b"IEND":
            break
        cursor = body_end + 4

    if width <= 0 or height <= 0 or not idat_parts:
        raise ValueError("Incomplete PNG image")
    raw_scanlines = zlib.decompress(b"".join(idat_parts))
    row_span = 1 + width * 3
    if len(raw_scanlines) != height * row_span:
        raise ValueError("Unexpected decompressed PNG scanline length")
    out = bytearray(width * height * 2)
    dst = 0
    for y in range(height):
        base = y * row_span
        if raw_scanlines[base] != 0:
            raise ValueError(f"Unsupported PNG filter {raw_scanlines[base]}")
        for x in range(width):
            p = base + 1 + x * 3
            r5 = raw_scanlines[p] >> 3
            g6 = raw_scanlines[p + 1] >> 2
            b5 = raw_scanlines[p + 2] >> 3
            px = (r5 << 11) | (g6 << 5) | b5
            out[dst] = px & 0xFF
            out[dst + 1] = (px >> 8) & 0xFF
            dst += 2
    return width, height, bytes(out)


def encode_rle565(rgb565_le: bytes) -> bytes:
    """Lossless 16-bit RGB565 run-length encoder matching firmware Rle565StreamEncoder."""
    if len(rgb565_le) == 0 or (len(rgb565_le) % 2) != 0:
        raise ValueError("RGB565 input must have a positive even byte length")
    out = bytearray()
    literals: list[int] = []
    run_pixel = 0
    run_count = 0

    def flush_literals() -> None:
        if not literals:
            return
        out.append(len(literals) - 1)
        for item in literals:
            out.append(item & 0xFF)
            out.append((item >> 8) & 0xFF)
        literals.clear()

    def append_literal(px: int) -> None:
        literals.append(px)
        if len(literals) == 128:
            flush_literals()

    def emit_repeat(count: int, px: int) -> None:
        out.append(0x80 | (count - 2))
        out.append(px & 0xFF)
        out.append((px >> 8) & 0xFF)

    for offset in range(0, len(rgb565_le), 2):
        px = rgb565_le[offset] | (rgb565_le[offset + 1] << 8)
        if run_count == 0:
            run_pixel = px
            run_count = 1
            continue
        if px == run_pixel:
            run_count += 1
            if run_count == 3 and literals:
                flush_literals()
            if run_count == 129:
                flush_literals()
                emit_repeat(129, run_pixel)
                run_count = 0
            continue

        if run_count >= 3 or (run_count == 2 and not literals):
            flush_literals()
            emit_repeat(run_count, run_pixel)
        else:
            for _ in range(run_count):
                append_literal(run_pixel)
        run_pixel = px
        run_count = 1

    if run_count >= 3 or (run_count == 2 and not literals):
        flush_literals()
        emit_repeat(run_count, run_pixel)
    else:
        for _ in range(run_count):
            append_literal(run_pixel)
        flush_literals()

    return bytes(out)


def decode_rle565(payload: bytes | memoryview, expected_pixels: int) -> bytes:
    """Decode lossless 16-bit RLE565 payload with strict bounds verification."""
    if not payload or expected_pixels <= 0 or expected_pixels > MAX_PAYLOAD_BYTES // 2:
        raise ValueError("Invalid RLE565 payload or pixel count")
    out = bytearray(expected_pixels * 2)
    cursor = 0
    pixels_written = 0
    total_len = len(payload)

    while cursor < total_len:
        ctrl = payload[cursor]
        cursor += 1
        if ctrl & 0x80:
            repeat_count = (ctrl & 0x7F) + 2
            if cursor + 2 > total_len or pixels_written + repeat_count > expected_pixels:
                raise ValueError("Corrupt RLE565 repeat token")
            pair = bytes((payload[cursor], payload[cursor + 1]))
            cursor += 2
            dst = pixels_written * 2
            out[dst : dst + repeat_count * 2] = pair * repeat_count
            pixels_written += repeat_count
        else:
            lit_count = ctrl + 1
            byte_count = lit_count * 2
            if cursor + byte_count > total_len or pixels_written + lit_count > expected_pixels:
                raise ValueError("Corrupt RLE565 literal token")
            dst = pixels_written * 2
            out[dst : dst + byte_count] = payload[cursor : cursor + byte_count]
            cursor += byte_count
            pixels_written += lit_count

    if pixels_written != expected_pixels:
        raise ValueError(f"RLE565 pixel count {pixels_written} != expected {expected_pixels}")
    return bytes(out)


@dataclass(frozen=True)
class DecodedFrame:
    seq: int
    width: int
    height: int
    codec: int
    flags: int
    payload_len: int
    crc32: int
    rgb565: bytes


class DecodePacketError(ValueError):
    def __init__(self, kind: str, message: str) -> None:
        super().__init__(message)
        self.kind = kind


def encode_binary_packet(
    seq: int,
    width: int,
    height: int,
    rgb565_le: bytes,
    *,
    flags: int = 0,
) -> bytes:
    """Encode a complete RSM1 binary packet [20B header + RLE/Raw payload + 4B CRC32]."""
    if width <= 0 or height <= 0 or width > MAX_DIMENSION or height > MAX_DIMENSION:
        raise ValueError(f"Invalid dimensions {width}x{height}")
    raw_bytes = width * height * 2
    if len(rgb565_le) != raw_bytes:
        raise ValueError(f"RGB565 size {len(rgb565_le)} != {raw_bytes}")
    rle = encode_rle565(rgb565_le)
    if len(rle) < raw_bytes:
        codec = CODEC_RLE_RGB565
        payload = rle
    else:
        codec = CODEC_RAW_RGB565_LE
        payload = rgb565_le
    header = HEADER_STRUCT.pack(
        MAGIC, VERSION, codec, flags & 0xFFFF, seq & 0xFFFFFFFF, width, height, len(payload)
    )
    body = header + payload
    crc = compute_crc32(body)
    return body + CRC_STRUCT.pack(crc)


def decode_binary_packet(data: bytes | memoryview) -> tuple[DecodedFrame | None, int]:
    """Decode one RSM1 binary packet at the start of `data`.

    Returns `(None, 0)` when more bytes are needed, `(DecodedFrame, total_bytes)` on success,
    or raises `DecodePacketError(kind, ...)` with kind in `invalid_header`, `crc_mismatch`,
    `corrupt_payload`.
    """
    if len(data) < HEADER_BYTES:
        return None, 0
    magic, version, codec, flags, seq, width, height, payload_len = HEADER_STRUCT.unpack_from(
        data, 0
    )
    if magic != MAGIC:
        raise DecodePacketError("invalid_header", "Missing RSM1 magic")
    if version != VERSION or codec not in (CODEC_RAW_RGB565_LE, CODEC_RLE_RGB565):
        raise DecodePacketError("invalid_header", "Unsupported RSM1 version or codec")
    if width == 0 or height == 0 or width > MAX_DIMENSION or height > MAX_DIMENSION:
        raise DecodePacketError("invalid_header", "Invalid RSM1 dimensions")
    max_raw = width * height * 2
    if payload_len == 0 or payload_len > max_raw or payload_len > MAX_PAYLOAD_BYTES:
        raise DecodePacketError("invalid_header", "Invalid RSM1 payload length")
    if codec == CODEC_RAW_RGB565_LE and payload_len != max_raw:
        raise DecodePacketError("invalid_header", "Raw RGB565 payload length mismatch")

    total_bytes = FRAMING_BYTES + payload_len
    if len(data) < total_bytes:
        return None, 0

    (expected_crc,) = CRC_STRUCT.unpack_from(data, HEADER_BYTES + payload_len)
    actual_crc = compute_crc32(memoryview(data)[: HEADER_BYTES + payload_len])
    if actual_crc != expected_crc:
        raise DecodePacketError("crc_mismatch", "RSM1 CRC-32 mismatch")

    payload = memoryview(data)[HEADER_BYTES : HEADER_BYTES + payload_len]
    if codec == CODEC_RAW_RGB565_LE:
        rgb565 = bytes(payload)
    else:
        try:
            rgb565 = decode_rle565(payload, width * height)
        except ValueError as exc:
            raise DecodePacketError("corrupt_payload", str(exc)) from exc

    return (
        DecodedFrame(
            seq=seq,
            width=width,
            height=height,
            codec=codec,
            flags=flags,
            payload_len=payload_len,
            crc32=expected_crc,
            rgb565=rgb565,
        ),
        total_bytes,
    )


def format_base64_chunks(seq: int, packet: bytes) -> str:
    """Format a binary RSM1 packet into `<<RSM1:seq:idx:total:b64>>\\n` chunks."""
    if not packet:
        raise ValueError("Packet cannot be empty")
    total = (len(packet) + RAW_CHUNK_BYTES - 1) // RAW_CHUNK_BYTES
    lines: list[str] = []
    for idx in range(total):
        chunk = packet[idx * RAW_CHUNK_BYTES : (idx + 1) * RAW_CHUNK_BYTES]
        b64 = base64.b64encode(chunk).decode("ascii")
        lines.append(f"<<RSM1:{seq}:{idx}:{total}:{b64}>>\n")
    return "".join(lines)


def _decode_strict_base64(b64_text: str) -> bytes | None:
    if not b64_text or (len(b64_text) % 4) != 0 or len(b64_text) > MAX_B64_CHUNK_CHARS:
        return None
    if not re.fullmatch(r"[A-Za-z0-9+/]+={0,2}", b64_text):
        return None
    try:
        decoded = base64.b64decode(b64_text, validate=True)
    except Exception:  # noqa: BLE001
        return None
    if base64.b64encode(decoded).decode("ascii") != b64_text:
        return None
    return decoded


def _parse_u32(token: str) -> int | None:
    if not token or len(token) > 10 or not token.isascii() or not token.isdigit():
        return None
    if len(token) > 1 and token[0] == "0":
        return None
    val = int(token)
    return val if 0 <= val <= 0xFFFFFFFF else None


class SerialMirrorStreamParser:
    """Stateful stream demultiplexer for `<<RSM1:...>>`, binary `RSM1`, and `ESP_LOG*` lines."""

    def __init__(
        self,
        *,
        on_frame: Callable[[DecodedFrame], None] | None = None,
        on_text_line: Callable[[str], None] | None = None,
        on_control_event: Callable[[dict[str, Any]], None] | None = None,
    ) -> None:
        self._on_frame = on_frame
        self._on_text_line = on_text_line
        self._on_control_event = on_control_event
        self.reset()

    def reset(self) -> None:
        self._buf = bytearray()
        self._pending_text = bytearray()
        self.frames_ok = 0
        self.crc_errors = 0
        self.corrupt_chunks = 0
        self.dropped_frames = 0
        self.text_lines = 0
        self._assembling = False
        self._asm_seq = 0
        self._asm_total = 0
        self._asm_next_idx = 0
        self._asm_bytes = bytearray()

    def _reset_assembly(self, *, count_drop: bool) -> None:
        if self._assembling and count_drop:
            self.dropped_frames += 1
        self._assembling = False
        self._asm_seq = 0
        self._asm_total = 0
        self._asm_next_idx = 0
        self._asm_bytes.clear()

    def _emit_pending_text(self) -> None:
        if not self._pending_text:
            return
        raw_line = self._pending_text.decode("utf-8", errors="replace")
        self._pending_text.clear()
        if raw_line.startswith(CONTROL_PREFIX):
            try:
                ctl = json.loads(raw_line[len(CONTROL_PREFIX) :])
                if isinstance(ctl, dict) and self._on_control_event is not None:
                    self._on_control_event(ctl)
            except json.JSONDecodeError:
                pass
        sanitized = sanitize_console_line(raw_line)
        if sanitized:
            self.text_lines += 1
            if self._on_text_line is not None:
                self._on_text_line(sanitized)

    def flush_pending_text(self) -> None:
        self._emit_pending_text()

    def _append_text_byte(self, byte: int) -> None:
        if byte == 0x0D:  # '\r'
            return
        if byte == 0x0A:  # '\n'
            self._emit_pending_text()
            return
        if len(self._pending_text) < 2048:
            self._pending_text.append(byte)

    def _handle_b64_chunk(self, seq: int, idx: int, total: int, b64_slice: str) -> None:
        max_chunks = (FRAMING_BYTES + MAX_PAYLOAD_BYTES + RAW_CHUNK_BYTES - 1) // RAW_CHUNK_BYTES
        if total == 0 or total > max_chunks or idx >= total:
            self.corrupt_chunks += 1
            self._reset_assembly(count_drop=True)
            return

        if idx == 0:
            if self._assembling:
                self.dropped_frames += 1
            self._assembling = True
            self._asm_seq = seq
            self._asm_total = total
            self._asm_next_idx = 0
            self._asm_bytes.clear()
        elif (
            not self._assembling
            or seq != self._asm_seq
            or total != self._asm_total
            or idx != self._asm_next_idx
        ):
            self.corrupt_chunks += 1
            self._reset_assembly(count_drop=self._assembling)
            return

        decoded_slice = _decode_strict_base64(b64_slice)
        if (
            decoded_slice is None
            or len(self._asm_bytes) + len(decoded_slice) > FRAMING_BYTES + MAX_PAYLOAD_BYTES
        ):
            self.corrupt_chunks += 1
            self._reset_assembly(count_drop=True)
            return

        self._asm_bytes.extend(decoded_slice)
        self._asm_next_idx += 1
        if self._asm_next_idx < self._asm_total:
            return

        packet = bytes(self._asm_bytes)
        self._reset_assembly(count_drop=False)
        try:
            frame, consumed = decode_binary_packet(packet)
        except DecodePacketError as exc:
            if exc.kind == "crc_mismatch":
                self.crc_errors += 1
            else:
                self.corrupt_chunks += 1
            self.dropped_frames += 1
            return

        if frame is None or consumed != len(packet):
            self.corrupt_chunks += 1
            self.dropped_frames += 1
            return

        self.frames_ok += 1
        if self._on_frame is not None:
            self._on_frame(frame)

    def _try_consume_b64_chunk(self, start: int) -> int | None:
        avail = len(self._buf) - start
        if avail < len(CHUNK_PREFIX):
            return None
        scan_limit = min(len(self._buf), start + MAX_CHUNK_ENVELOPE_BYTES)
        close_pos = -1
        nested_pos = -1
        i = start + len(CHUNK_PREFIX)
        while i < scan_limit:
            ch = self._buf[i]
            if ch in (0x0D, 0x0A):
                self.corrupt_chunks += 1
                self._reset_assembly(count_drop=self._assembling)
                return i
            if i + 1 < scan_limit and self._buf[i : i + 2] == CHUNK_SUFFIX:
                close_pos = i
                break
            if (
                i + len(CHUNK_PREFIX) <= scan_limit
                and self._buf[i : i + len(CHUNK_PREFIX)] == CHUNK_PREFIX
            ):
                nested_pos = i
                break
            i += 1

        if nested_pos >= 0:
            self.corrupt_chunks += 1
            self._reset_assembly(count_drop=self._assembling)
            return nested_pos

        if close_pos < 0:
            if avail >= MAX_CHUNK_ENVELOPE_BYTES:
                self.corrupt_chunks += 1
                self._reset_assembly(count_drop=self._assembling)
                return start + len(CHUNK_PREFIX)
            return None

        raw_body = bytes(self._buf[start + len(CHUNK_PREFIX) : close_pos]).decode(
            "ascii", errors="replace"
        )
        end_pos = close_pos + len(CHUNK_SUFFIX)
        parts = raw_body.split(":", 3)
        if len(parts) != 4:
            self.corrupt_chunks += 1
            self._reset_assembly(count_drop=self._assembling)
            return end_pos
        seq = _parse_u32(parts[0])
        idx = _parse_u32(parts[1])
        total = _parse_u32(parts[2])
        if seq is None or idx is None or total is None:
            self.corrupt_chunks += 1
            self._reset_assembly(count_drop=self._assembling)
            return end_pos
        self._handle_b64_chunk(seq, idx, total, parts[3])
        return end_pos

    def push_bytes(self, data: bytes | bytearray | memoryview) -> None:
        if not data:
            return
        self._buf.extend(data)
        cursor = 0
        buf_len = len(self._buf)

        while cursor < buf_len:
            rem = buf_len - cursor
            first = self._buf[cursor]

            if first == 0x3C:  # '<'
                cmp_len = min(rem, len(CHUNK_PREFIX))
                if self._buf[cursor : cursor + cmp_len] == CHUNK_PREFIX[:cmp_len]:
                    if rem < len(CHUNK_PREFIX):
                        break
                    self._emit_pending_text()
                    next_pos = self._try_consume_b64_chunk(cursor)
                    if next_pos is None:
                        break
                    if next_pos < buf_len and self._buf[next_pos] == 0x0D:
                        if next_pos + 1 == buf_len:
                            cursor = next_pos
                            break
                        next_pos += 1
                    if next_pos < buf_len and self._buf[next_pos] == 0x0A:
                        next_pos += 1
                    cursor = next_pos
                    continue

            if first == MAGIC[0]:  # 'R'
                cmp_len = min(rem, len(MAGIC))
                if self._buf[cursor : cursor + cmp_len] == MAGIC[:cmp_len]:
                    if rem < 5:
                        break
                    if self._buf[cursor + 4] == VERSION:
                        if rem < HEADER_BYTES:
                            break
                        try:
                            frame, consumed = decode_binary_packet(memoryview(self._buf)[cursor:])
                        except DecodePacketError as exc:
                            if exc.kind == "crc_mismatch":
                                self.crc_errors += 1
                                self.dropped_frames += 1
                            elif exc.kind == "corrupt_payload":
                                self.corrupt_chunks += 1
                                self.dropped_frames += 1
                            cursor += 1
                            continue
                        if frame is None:
                            # If the outer binary packet was truncated and a smaller complete
                            # CRC-verified RSM1 packet (or <<RSM1: chunk) has already arrived
                            # inside the buffered tail, resync immediately without waiting for
                            # the lost outer payload length.
                            resync_at = self._find_complete_inner_frame(cursor + 4)
                            if resync_at is not None:
                                self.corrupt_chunks += 1
                                self.dropped_frames += 1
                                cursor = resync_at
                                continue
                            break
                        self._emit_pending_text()
                        self.frames_ok += 1
                        if self._on_frame is not None:
                            self._on_frame(frame)
                        cursor += consumed
                        continue

            self._append_text_byte(first)
            cursor += 1

        if cursor > 0:
            del self._buf[:cursor]

    def _find_complete_inner_frame(self, search_from: int) -> int | None:
        buf_len = len(self._buf)
        b64_pos = self._buf.find(CHUNK_PREFIX, search_from)
        if b64_pos >= 0 and self._buf.find(CHUNK_SUFFIX, b64_pos + len(CHUNK_PREFIX)) >= 0:
            return b64_pos
        pos = search_from
        while True:
            cand = self._buf.find(MAGIC, pos)
            if cand < 0 or cand + HEADER_BYTES > buf_len:
                return None
            if self._buf[cand + 4] == VERSION:
                try:
                    inner_frame, _ = decode_binary_packet(memoryview(self._buf)[cand:])
                except DecodePacketError:
                    inner_frame = None
                if inner_frame is not None:
                    return cand
            pos = cand + 1


def open_serial_no_reset(
    port_name: str,
    *,
    baudrate: int = 115200,
    timeout: float = 0.05,
    serial_module: Any = None,
) -> Any:
    """Open a serial port while keeping DTR=False and RTS=False before open() so ESP32 never resets."""
    mod = serial if serial_module is None else serial_module
    if mod is None:
        raise RuntimeError("pyserial is required for live serial access")
    port = mod.Serial(
        port=None,
        baudrate=baudrate,
        timeout=timeout,
        dsrdtr=False,
        rtscts=False,
    )
    port.port = port_name
    port.dtr = False
    port.rts = False
    port.open()
    return port


def capture_single_snap(
    port: Any,
    output_png: Path,
    *,
    timeout_s: float = 8.0,
    log_sink: Callable[[str], None] | None = None,
) -> dict[str, Any]:
    """Request one lossless diagnostic snap over an open serial handle and write `output_png`."""
    if timeout_s <= 0:
        raise ValueError("timeout_s must be positive")
    captured_frames: list[DecodedFrame] = []
    rejections: list[dict[str, Any]] = []

    def on_ctl(evt: dict[str, Any]) -> None:
        if evt.get("event") in ("rejected", "snap_failed"):
            rejections.append(evt)

    def on_frame(frame: DecodedFrame) -> None:
        # A previous preview can still be draining when the snap command is sent.
        if frame.flags & FLAG_SINGLE_SNAP and not captured_frames:
            captured_frames.append(frame)

    parser = SerialMirrorStreamParser(
        on_frame=on_frame,
        on_text_line=log_sink,
        on_control_event=on_ctl,
    )
    port.write(b"RODAK_RELEASE_TEST_V1 screen_mirror snap\n")
    port.flush()

    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline and not captured_frames and not rejections:
        waiting = getattr(port, "in_waiting", 0) or 1
        chunk = port.read(waiting)
        if chunk:
            parser.push_bytes(chunk)
        else:
            time.sleep(0.005)
    parser.flush_pending_text()

    if rejections and not captured_frames:
        reason = rejections[0].get("reason", "rejected")
        raise RuntimeError(f"Device rejected screen_mirror snap: {reason}")
    if not captured_frames:
        raise TimeoutError(
            f"Timed out after {timeout_s:.1f}s waiting for RSM1 snap "
            f"(crc_errors={parser.crc_errors}, corrupt_chunks={parser.corrupt_chunks})"
        )

    frame = captured_frames[-1]
    png_bytes = rgb565_le_to_png_bytes(frame.width, frame.height, frame.rgb565)
    output_png = Path(output_png)
    output_png.parent.mkdir(parents=True, exist_ok=True)
    tmp_path = output_png.with_name(f".{output_png.name}.{os.getpid()}.tmp")
    tmp_path.write_bytes(png_bytes)
    os.replace(tmp_path, output_png)

    return {
        "output": str(output_png),
        "seq": frame.seq,
        "width": frame.width,
        "height": frame.height,
        "codec": "rle565" if frame.codec == CODEC_RLE_RGB565 else "raw565",
        "payload_bytes": frame.payload_len,
        "png_bytes": len(png_bytes),
        "crc_errors": parser.crc_errors,
        "corrupt_chunks": parser.corrupt_chunks,
    }


def validate_loopback_bind_host(host: str) -> str:
    """Enforce strict IPv4 loopback binding (`127.0.0.1` only)."""
    if host != LOOPBACK_HOST:
        raise ValueError(
            f"Refusing non-loopback bind address {host!r}; preview server binds strictly to {LOOPBACK_HOST}"
        )
    return LOOPBACK_HOST


def validate_loopback_http_headers(
    headers: Any,
    server_port: int,
    method: str,
) -> tuple[bool, str]:
    """Reject DNS-rebinding (`Host`) and cross-origin (`Origin` / `Sec-Fetch-Site`) requests."""
    raw_host = headers.get("Host")
    if not raw_host:
        return False, "Missing Host header"
    allowed_hosts = {f"{LOOPBACK_HOST}:{server_port}"}
    if server_port == 80:
        allowed_hosts.add(LOOPBACK_HOST)
    if raw_host.strip() not in allowed_hosts:
        return False, "Forbidden Host header"

    sec_fetch_site = (headers.get("Sec-Fetch-Site") or "").strip().lower()
    if sec_fetch_site == "cross-site":
        return False, "Cross-site request denied"

    expected_origin = f"http://{LOOPBACK_HOST}:{server_port}"
    origin = headers.get("Origin")
    if origin is not None:
        parsed = urlparse(origin.strip())
        if (
            origin.strip() != expected_origin
            or parsed.scheme != "http"
            or parsed.hostname != LOOPBACK_HOST
            or parsed.port != server_port
        ):
            return False, "Forbidden Origin header"
    elif method.upper() not in ("GET", "HEAD"):
        # State-changing requests without Origin must present explicit same-app header to block
        # cross-site form submissions that omit Origin.
        if headers.get("X-Rodak-Mirror") != "1":
            return False, "Missing Origin or X-Rodak-Mirror header"

    return True, "ok"


PREVIEW_HTML = """<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<title>RodakOS Diagnostic Screen Mirror</title>
<style>
  body { font-family: system-ui, sans-serif; background: #0f172a; color: #e2e8f0; margin: 20px; }
  .layout { display: flex; gap: 20px; flex-wrap: wrap; align-items: flex-start; }
  .card { background: #1e293b; border: 1px solid #334155; border-radius: 10px; padding: 16px; }
  #screen { image-rendering: pixelated; background: #020617; border: 1px solid #475569; min-width: 240px; min-height: 240px; }
  .stats { display: grid; grid-template-columns: repeat(2, minmax(130px, 1fr)); gap: 8px; margin-top: 12px; font-size: 13px; }
  .controls { display: flex; gap: 8px; margin-top: 12px; }
  button { background: #2563eb; color: #fff; border: 0; border-radius: 6px; padding: 8px 12px; cursor: pointer; }
  button.rec-on { background: #dc2626; }
  pre { background: #020617; padding: 10px; border-radius: 6px; width: 460px; height: 300px; overflow: auto; font-size: 12px; margin: 8px 0 0; }
</style>
</head>
<body>
  <h2>RodakOS Diagnostic USB Screen Mirror (127.0.0.1)</h2>
  <div class="layout">
    <div class="card">
      <img id="screen" alt="Waiting for frame..." />
      <div class="controls">
        <button id="btn-snap" type="button">Request Snap</button>
        <button id="btn-rec" type="button">Start Recording</button>
      </div>
      <div class="stats" id="stats"></div>
    </div>
    <div class="card">
      <strong>Sanitized Console Logs</strong>
      <pre id="logs"></pre>
    </div>
  </div>
<script>
let lastSeq = 0;
let recording = false;
async function poll() {
  try {
    const res = await fetch('/api/status', {cache: 'no-store'});
    if (!res.ok) return;
    const st = await res.json();
    recording = !!st.recording;
    const recBtn = document.getElementById('btn-rec');
    recBtn.textContent = recording ? 'Stop Recording (' + st.recorded_frames + ')' : 'Start Recording';
    recBtn.className = recording ? 'rec-on' : '';
    document.getElementById('stats').innerHTML = [
      ['Resolution', st.width ? (st.width + 'x' + st.height) : '--'],
      ['FPS', st.fps.toFixed(2)],
      ['Frames OK', st.frames_ok],
      ['CRC Errors', st.crc_errors],
      ['Dropped', st.dropped_frames],
      ['Lease Renewals', st.lease_renewals],
      ['Last Seq', st.last_seq],
      ['Codec', st.last_codec || '--'],
    ].map(([k, v]) => '<div><b>' + k + ':</b> ' + v + '</div>').join('');
    document.getElementById('logs').textContent = (st.logs || []).join('\\n');
    if (st.last_seq && st.last_seq !== lastSeq) {
      lastSeq = st.last_seq;
      document.getElementById('screen').src = '/api/frame.png?seq=' + lastSeq;
    }
  } catch (_) {}
}
document.getElementById('btn-snap').onclick = () => fetch('/api/snap', {
  method: 'POST', headers: {'Content-Type': 'application/json', 'X-Rodak-Mirror': '1'}, body: '{}'
});
document.getElementById('btn-rec').onclick = () => fetch('/api/record', {
  method: 'POST', headers: {'Content-Type': 'application/json', 'X-Rodak-Mirror': '1'},
  body: JSON.stringify({active: !recording})
});
setInterval(poll, 200);
poll();
</script>
</body>
</html>
"""


class MirrorPreviewState:
    """Thread-safe live frame, FPS/CRC telemetry, sanitized log buffer, and PNG recorder."""

    def __init__(
        self,
        *,
        record_dir: Path | None = None,
        auto_record: bool = False,
        max_logs: int = 120,
    ) -> None:
        self._lock = threading.Lock()
        self._record_dir = Path(record_dir) if record_dir is not None else None
        self._recording = False
        self._recorded_frames = 0
        self._recorded_entries: list[dict[str, Any]] = []
        self._latest_png: bytes | None = None
        self._last_seq = 0
        self._width = 0
        self._height = 0
        self._last_codec = ""
        self._last_payload_bytes = 0
        self._frame_times: deque[float] = deque(maxlen=32)
        self._logs: deque[str] = deque(maxlen=max_logs)
        self.lease_renewals = 0
        self.snap_requests = 0
        self._serial_writer: Callable[[bytes], None] | None = None

        self.parser = SerialMirrorStreamParser(
            on_frame=self._on_frame,
            on_text_line=self._on_log,
        )
        if auto_record and self._record_dir is not None:
            self.set_recording(True)

    def bind_serial_writer(self, writer: Callable[[bytes], None]) -> None:
        with self._lock:
            self._serial_writer = writer

    def _on_log(self, sanitized_line: str) -> None:
        with self._lock:
            self._logs.append(sanitized_line)

    def _on_frame(self, frame: DecodedFrame) -> None:
        now = time.monotonic()
        png_bytes = rgb565_le_to_png_bytes(frame.width, frame.height, frame.rgb565)
        codec_name = "rle565" if frame.codec == CODEC_RLE_RGB565 else "raw565"
        rec_target: Path | None = None
        rec_index = 0

        with self._lock:
            self._latest_png = png_bytes
            self._last_seq = frame.seq
            self._width = frame.width
            self._height = frame.height
            self._last_codec = codec_name
            self._last_payload_bytes = frame.payload_len
            self._frame_times.append(now)
            if self._recording and self._record_dir is not None:
                self._recorded_frames += 1
                rec_index = self._recorded_frames
                rec_target = self._record_dir / f"frame_{rec_index:06d}_seq{frame.seq:06d}.png"
                self._recorded_entries.append(
                    {
                        "index": rec_index,
                        "file": rec_target.name,
                        "seq": frame.seq,
                        "width": frame.width,
                        "height": frame.height,
                        "codec": codec_name,
                        "payload_bytes": frame.payload_len,
                        "png_bytes": len(png_bytes),
                        "timestamp_monotonic": round(now, 4),
                    }
                )

        if rec_target is not None:
            rec_target.parent.mkdir(parents=True, exist_ok=True)
            rec_target.write_bytes(png_bytes)

    def set_recording(self, active: bool, directory: Path | None = None) -> dict[str, Any]:
        manifest_to_write: tuple[Path, dict[str, Any]] | None = None
        with self._lock:
            if directory is not None:
                self._record_dir = Path(directory)
            if active:
                if self._record_dir is None:
                    self._record_dir = Path.cwd() / f"mirror-recording-{int(time.time())}"
                self._record_dir.mkdir(parents=True, exist_ok=True)
                self._recording = True
            else:
                was_recording = self._recording
                self._recording = False
                if was_recording and self._record_dir is not None:
                    manifest_to_write = (
                        self._record_dir / "recording_manifest.json",
                        {
                            "recorded_frames": self._recorded_frames,
                            "frames_ok": self.parser.frames_ok,
                            "crc_errors": self.parser.crc_errors,
                            "dropped_frames": self.parser.dropped_frames,
                            "frames": list(self._recorded_entries),
                        },
                    )
            result = {
                "recording": self._recording,
                "record_dir": str(self._record_dir) if self._record_dir else None,
                "recorded_frames": self._recorded_frames,
            }

        if manifest_to_write is not None:
            path, payload = manifest_to_write
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(json.dumps(payload, indent=2) + "\n", encoding="utf-8")
        return result

    def request_snap(self) -> bool:
        with self._lock:
            writer = self._serial_writer
            self.snap_requests += 1
        if writer is None:
            return False
        writer(b"RODAK_RELEASE_TEST_V1 screen_mirror snap\n")
        return True

    def latest_png(self) -> bytes | None:
        with self._lock:
            return self._latest_png

    def status_snapshot(self) -> dict[str, Any]:
        with self._lock:
            fps = 0.0
            if len(self._frame_times) >= 2:
                span = self._frame_times[-1] - self._frame_times[0]
                if span > 0:
                    fps = (len(self._frame_times) - 1) / span
            return {
                "fps": round(fps, 3),
                "frames_ok": self.parser.frames_ok,
                "crc_errors": self.parser.crc_errors,
                "corrupt_chunks": self.parser.corrupt_chunks,
                "dropped_frames": self.parser.dropped_frames,
                "width": self._width,
                "height": self._height,
                "last_seq": self._last_seq,
                "last_codec": self._last_codec,
                "last_payload_bytes": self._last_payload_bytes,
                "lease_renewals": self.lease_renewals,
                "snap_requests": self.snap_requests,
                "recording": self._recording,
                "record_dir": str(self._record_dir) if self._record_dir else None,
                "recorded_frames": self._recorded_frames,
                "logs": list(self._logs),
            }


class MirrorHTTPServer(ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = False

    def __init__(
        self,
        host: str,
        port: int,
        state: MirrorPreviewState,
    ) -> None:
        validated_host = validate_loopback_bind_host(host)
        super().__init__((validated_host, port), MirrorHTTPRequestHandler)
        self.mirror_state = state


class MirrorHTTPRequestHandler(BaseHTTPRequestHandler):
    server: MirrorHTTPServer

    def log_message(self, fmt: str, *args: Any) -> None:
        return

    def _send_bytes(self, status: int, content_type: str, body: bytes) -> None:
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("X-Frame-Options", "DENY")
        self.end_headers()
        if body:
            try:
                self.wfile.write(body)
            except (BrokenPipeError, ConnectionResetError, OSError):
                return

    def _send_json(self, status: int, payload: dict[str, Any]) -> None:
        raw = json.dumps(payload, ensure_ascii=False).encode("utf-8")
        self._send_bytes(status, "application/json; charset=utf-8", raw)

    def _guard_request(self, method: str) -> bool:
        ok, reason = validate_loopback_http_headers(
            self.headers, self.server.server_port, method
        )
        if not ok:
            self._send_json(HTTPStatus.FORBIDDEN, {"error": reason})
            return False
        return True

    def do_GET(self) -> None:
        if not self._guard_request("GET"):
            return
        path = urlparse(self.path).path
        if path in ("/", "/index.html"):
            self._send_bytes(
                HTTPStatus.OK,
                "text/html; charset=utf-8",
                PREVIEW_HTML.encode("utf-8"),
            )
            return
        if path == "/api/status":
            self._send_json(HTTPStatus.OK, self.server.mirror_state.status_snapshot())
            return
        if path == "/api/frame.png":
            png = self.server.mirror_state.latest_png()
            if png is None:
                self._send_bytes(HTTPStatus.NO_CONTENT, "image/png", b"")
                return
            self._send_bytes(HTTPStatus.OK, "image/png", png)
            return
        self._send_json(HTTPStatus.NOT_FOUND, {"error": "Not found"})

    def do_POST(self) -> None:
        if not self._guard_request("POST"):
            return
        path = urlparse(self.path).path
        try:
            length = int(self.headers.get("Content-Length", "0"))
        except ValueError:
            self._send_json(HTTPStatus.BAD_REQUEST, {"error": "Invalid Content-Length"})
            return
        if length < 0 or length > 16384:
            self._send_json(HTTPStatus.BAD_REQUEST, {"error": "Body size out of range"})
            return
        raw_body = self.rfile.read(length) if length > 0 else b"{}"
        try:
            payload = json.loads(raw_body.decode("utf-8"))
        except ValueError:
            self._send_json(HTTPStatus.BAD_REQUEST, {"error": "Invalid JSON"})
            return
        if not isinstance(payload, dict):
            self._send_json(HTTPStatus.BAD_REQUEST, {"error": "JSON body must be an object"})
            return

        if path == "/api/record":
            active = bool(payload.get("active", False))
            res = self.server.mirror_state.set_recording(active)
            self._send_json(HTTPStatus.OK, res)
            return
        if path == "/api/snap":
            sent = self.server.mirror_state.request_snap()
            self._send_json(HTTPStatus.OK, {"queued": sent})
            return
        self._send_json(HTTPStatus.NOT_FOUND, {"error": "Not found"})


class SerialMirrorSessionRunner:
    """Manages serial RX demuxing and periodic 1-2 s viewer lease heartbeats without board reset."""

    def __init__(
        self,
        port: Any,
        state: MirrorPreviewState,
        *,
        fps: int = 5,
        heartbeat_interval_s: float = 1.5,
    ) -> None:
        if not 1 <= fps <= 10:
            raise ValueError("fps must be in 1..10")
        if not 0.5 <= heartbeat_interval_s <= 2.5:
            raise ValueError("heartbeat_interval_s must be in 0.5..2.5s (< 5s device lease)")
        self._port = port
        self._state = state
        self._fps = fps
        self._heartbeat_interval_s = heartbeat_interval_s
        self._write_lock = threading.Lock()
        self._stop = threading.Event()
        self._thread: threading.Thread | None = None
        self._state.bind_serial_writer(self.send_raw)

    def send_raw(self, data: bytes) -> None:
        with self._write_lock:
            self._port.write(data)
            self._port.flush()

    def start(self) -> None:
        if self._thread is not None:
            return
        self.send_raw(f"RODAK_RELEASE_TEST_V1 screen_mirror start {self._fps}\n".encode("ascii"))
        self._state.lease_renewals += 1
        self._thread = threading.Thread(
            target=self._run_loop, name="serial-mirror-io", daemon=True
        )
        self._thread.start()

    def _run_loop(self) -> None:
        next_hb = time.monotonic() + self._heartbeat_interval_s
        while not self._stop.is_set():
            now = time.monotonic()
            if now >= next_hb:
                try:
                    self.send_raw(b"RODAK_RELEASE_TEST_V1 screen_mirror heartbeat\n")
                    self._state.lease_renewals += 1
                except OSError:
                    break
                next_hb = now + self._heartbeat_interval_s

            try:
                waiting = getattr(self._port, "in_waiting", 0) or 1
                chunk = self._port.read(waiting)
            except OSError:
                break
            if chunk:
                self._state.parser.push_bytes(chunk)
            else:
                time.sleep(0.005)
        self._state.parser.flush_pending_text()

    def stop(self) -> None:
        self._stop.set()
        if self._thread is not None:
            self._thread.join(timeout=2.0)
            self._thread = None
        try:
            self.send_raw(b"RODAK_RELEASE_TEST_V1 screen_mirror stop\n")
        except OSError:
            pass
        self._state.set_recording(False)


def build_arg_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True, help="Serial port (e.g. COM6 or /dev/ttyACM0)")
    parser.add_argument("--baud", type=int, default=115200, help="Serial baud rate")
    parser.add_argument("--snap", type=Path, help="Capture a single lossless PNG and exit")
    parser.add_argument("--timeout", type=float, default=8.0, help="Single-frame --snap timeout (s)")
    parser.add_argument("--fps", type=int, default=5, help="Target mirror FPS (1..10)")
    parser.add_argument(
        "--heartbeat-seconds",
        type=float,
        default=1.5,
        help="Viewer lease renewal period in seconds (0.5..2.5)",
    )
    parser.add_argument(
        "--bind",
        default=LOOPBACK_HOST,
        help="Local HTTP preview bind address (strictly 127.0.0.1 only)",
    )
    parser.add_argument("--web-port", type=int, default=8765, help="Local HTTP preview port")
    parser.add_argument("--record-dir", type=Path, help="Optional directory to record PNG frames")
    return parser


def main(argv: list[str] | None = None) -> int:
    args = build_arg_parser().parse_args(argv)
    if args.snap is None:
        validate_loopback_bind_host(args.bind)

    port = open_serial_no_reset(args.port, baudrate=args.baud)
    try:
        if args.snap is not None:
            summary = capture_single_snap(
                port,
                args.snap,
                timeout_s=args.timeout,
                log_sink=lambda line: print(f"[device] {line}", file=sys.stderr),
            )
            print(json.dumps(summary, ensure_ascii=False))
            return 0

        state = MirrorPreviewState(
            record_dir=args.record_dir,
            auto_record=args.record_dir is not None,
        )
        httpd = MirrorHTTPServer(args.bind, args.web_port, state)
        runner = SerialMirrorSessionRunner(
            port,
            state,
            fps=args.fps,
            heartbeat_interval_s=args.heartbeat_seconds,
        )
        runner.start()
        print(
            f"RodakOS Screen Mirror preview listening on http://{LOOPBACK_HOST}:{httpd.server_port}/",
            flush=True,
        )
        try:
            httpd.serve_forever(poll_interval=0.2)
        except KeyboardInterrupt:
            pass
        finally:
            httpd.server_close()
            runner.stop()
        return 0
    finally:
        try:
            port.close()
        except OSError:
            pass


if __name__ == "__main__":
    raise SystemExit(main())
