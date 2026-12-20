#!/usr/bin/env python3
"""Local zero-dependency HTTP + SSE server for RodakOS Visual Trim & Build Studio."""

from __future__ import annotations

import argparse
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import mimetypes
from pathlib import Path
import sys
from typing import Any
from urllib.parse import parse_qs, urlparse
import webbrowser

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
    from tools.configurator import builder, model, product_io
else:
    from . import builder, model, product_io

REPO_ROOT = Path(__file__).resolve().parents[2]
STATIC_DIR = Path(__file__).resolve().parent / "static"
MAX_BODY_BYTES = 512 * 1024


class StudioAppState:
    """Shared thread-safe application state for HTTP request handlers."""

    def __init__(self, repo_root: Path = REPO_ROOT) -> None:
        self.repo_root = repo_root
        self.build_manager = builder.BuildManager(repo_root=repo_root)


class StudioHTTPServer(ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = False

    def __init__(
        self,
        server_address: tuple[str, int],
        handler_class: type[BaseHTTPRequestHandler],
        app_state: StudioAppState,
    ) -> None:
        super().__init__(server_address, handler_class)
        self.app_state = app_state


class StudioRequestHandler(BaseHTTPRequestHandler):
    server: StudioHTTPServer

    def log_message(self, fmt: str, *args: Any) -> None:
        # Suppress noisy per-poll HTTP logs while keeping startup/error visibility clean.
        return

    def _send_json(self, status: int, payload: dict[str, Any]) -> None:
        body = json.dumps(payload, ensure_ascii=False).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.end_headers()
        try:
            self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError, OSError):
            return

    def _check_same_origin(self) -> bool:
        """Reject cross-origin POST requests from arbitrary external sites."""
        origin = self.headers.get("Origin")
        if not origin:
            return True
        parsed = urlparse(origin)
        return parsed.hostname in ("127.0.0.1", "localhost")

    def _read_json_body(self) -> dict[str, Any]:
        length_raw = self.headers.get("Content-Length", "0")
        try:
            length = int(length_raw)
        except ValueError as exc:
            raise ValueError("Invalid Content-Length header") from exc
        if length < 0 or length > MAX_BODY_BYTES:
            raise ValueError(f"Request body size {length} exceeds limit {MAX_BODY_BYTES}")
        raw = self.rfile.read(length) if length > 0 else b"{}"
        data = json.loads(raw.decode("utf-8"))
        if not isinstance(data, dict):
            raise ValueError("JSON request root must be an object")
        return data

    def _serve_file_from_root(
        self,
        base_dir: Path,
        rel_path: str,
        *,
        cache_control: str = "no-store",
    ) -> None:
        resolved_base = base_dir.resolve()
        target = (resolved_base / rel_path.lstrip("/")).resolve()
        if not target.is_relative_to(resolved_base) or not target.is_file():
            self._send_json(HTTPStatus.NOT_FOUND, {"error": f"Not found: {rel_path}"})
            return
        content = target.read_bytes()
        mime_type, _ = mimetypes.guess_type(target.name)
        if target.suffix in (".js", ".mjs"):
            mime_type = "application/javascript; charset=utf-8"
        elif target.suffix == ".css":
            mime_type = "text/css; charset=utf-8"
        elif target.suffix == ".html":
            mime_type = "text/html; charset=utf-8"
        elif target.suffix == ".json":
            mime_type = "application/json; charset=utf-8"
        elif target.suffix == ".glb":
            mime_type = "model/gltf-binary"
        elif target.suffix == ".webp":
            mime_type = "image/webp"
        self.send_response(HTTPStatus.OK)
        self.send_header("Content-Type", mime_type or "application/octet-stream")
        self.send_header("Content-Length", str(len(content)))
        self.send_header("Cache-Control", cache_control)
        self.send_header("X-Content-Type-Options", "nosniff")
        self.end_headers()
        try:
            self.wfile.write(content)
        except (BrokenPipeError, ConnectionResetError, OSError):
            return

    def _serve_static(self, rel_path: str) -> None:
        clean_rel = "index.html" if rel_path in ("", "/") else rel_path.lstrip("/")
        if clean_rel.startswith("vendor/"):
            cache_hdr = "public, max-age=3600"
        elif clean_rel.endswith(".glb"):
            cache_hdr = "public, max-age=300"
        else:
            cache_hdr = "no-store"
        self._serve_file_from_root(STATIC_DIR, clean_rel, cache_control=cache_hdr)

    def _handle_sse_stream(self, since_seq: int) -> None:
        self.send_response(HTTPStatus.OK)
        self.send_header("Content-Type", "text/event-stream; charset=utf-8")
        self.send_header("Cache-Control", "no-cache")
        self.send_header("Connection", "keep-alive")
        self.end_headers()

        cursor = since_seq
        mgr = self.server.app_state.build_manager
        try:
            while True:
                snapshot = mgr.wait_for_updates(since_seq=cursor, timeout=12.0)
                if snapshot["logs"]:
                    cursor = snapshot["logs"][-1]["seq"]
                event_data = json.dumps(snapshot, ensure_ascii=False)
                chunk = f"event: status\ndata: {event_data}\n\n".encode("utf-8")
                self.wfile.write(chunk)
                self.wfile.flush()
                if snapshot["state"] != "running":
                    break
        except (BrokenPipeError, ConnectionResetError, OSError):
            return

    def do_GET(self) -> None:
        parsed = urlparse(self.path)
        path = parsed.path
        query = parse_qs(parsed.query)
        state = self.server.app_state

        if path == "/api/bootstrap":
            payload = model.build_bootstrap_payload(state.repo_root)
            payload["idf_environment"] = builder.detect_idf_environment(state.repo_root)
            payload["serial_ports"] = builder.list_serial_ports(state.repo_root)
            payload["build_status"] = state.build_manager.get_status(since_seq=0)
            self._send_json(HTTPStatus.OK, payload)
            return

        if path == "/api/ports":
            self._send_json(HTTPStatus.OK, builder.list_serial_ports(state.repo_root))
            return

        if path == "/api/build/status":
            try:
                since = int(query.get("since", ["0"])[0])
            except ValueError:
                since = 0
            self._send_json(HTTPStatus.OK, state.build_manager.get_status(since_seq=since))
            return

        if path == "/api/build/stream":
            try:
                since = int(query.get("since", ["0"])[0])
            except ValueError:
                since = 0
            self._handle_sse_stream(since_seq=since)
            return

        if path.startswith("/api/"):
            self._send_json(HTTPStatus.NOT_FOUND, {"error": f"Unknown API endpoint: {path}"})
            return

        self._serve_static(path)

    def do_POST(self) -> None:
        if not self._check_same_origin():
            self._send_json(HTTPStatus.FORBIDDEN, {"error": "Cross-origin request denied"})
            return

        parsed = urlparse(self.path)
        path = parsed.path
        state = self.server.app_state

        try:
            body = self._read_json_body()
        except ValueError as exc:
            self._send_json(HTTPStatus.BAD_REQUEST, {"error": str(exc)})
            return

        if path == "/api/evaluate":
            result = model.evaluate_recipe(body, repo_root=state.repo_root)
            if result.get("valid"):
                cand_dir = builder.resolve_evaluation_build_dir(
                    result, repo_root=state.repo_root, prefer_existing_bin=True
                )
                if (cand_dir / "rodakos.bin").is_file():
                    result["existing_artifact"] = builder.inspect_build_artifacts(
                        cand_dir, result, repo_root=state.repo_root
                    )
            self._send_json(HTTPStatus.OK, result)
            return

        if path == "/api/products/preview":
            try:
                changes = product_io.preview_product_changes(body, repo_root=state.repo_root)
                self._send_json(HTTPStatus.OK, changes)
            except (OSError, ValueError) as exc:
                self._send_json(HTTPStatus.BAD_REQUEST, {"error": str(exc)})
            return

        if path == "/api/products/save":
            try:
                saved = product_io.save_declarative_product(body, repo_root=state.repo_root)
                saved["products"] = model.discover_products(state.repo_root)
                self._send_json(HTTPStatus.OK, saved)
            except (OSError, ValueError) as exc:
                self._send_json(HTTPStatus.BAD_REQUEST, {"error": str(exc)})
            return

        if path == "/api/build/start":
            action = str(body.get("action", "build"))
            draft = body.get("draft")
            flash_options = body.get("flash_options")
            if not isinstance(draft, dict):
                self._send_json(HTTPStatus.BAD_REQUEST, {"error": "Missing 'draft' object"})
                return
            try:
                status = state.build_manager.start_job(
                    action=action,
                    draft=draft,
                    flash_options=flash_options if isinstance(flash_options, dict) else None,
                )
                self._send_json(HTTPStatus.OK, status)
            except ValueError as exc:
                self._send_json(HTTPStatus.BAD_REQUEST, {"error": str(exc)})
            except RuntimeError as exc:
                self._send_json(HTTPStatus.CONFLICT, {"error": str(exc)})
            return

        if path == "/api/build/cancel":
            status = state.build_manager.cancel_job()
            self._send_json(HTTPStatus.OK, status)
            return

        self._send_json(HTTPStatus.NOT_FOUND, {"error": f"Unknown POST endpoint: {path}"})


def create_server(
    host: str = "127.0.0.1",
    port: int = 8765,
    repo_root: Path = REPO_ROOT,
) -> StudioHTTPServer:
    app_state = StudioAppState(repo_root=repo_root)
    return StudioHTTPServer((host, port), StudioRequestHandler, app_state)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", default="127.0.0.1", help="Bind address (default: 127.0.0.1)")
    parser.add_argument("--port", type=int, default=8765, help="Port (0 for automatic free port)")
    parser.add_argument("--no-browser", action="store_true", help="Do not launch browser on startup")
    parser.add_argument("--repo-root", type=Path, default=REPO_ROOT, help="RodakOS repository root")
    parser.add_argument(
        "--check-env",
        action="store_true",
        help="Print detected boards, products, and ESP-IDF 6.0.2 status as JSON and exit",
    )
    args = parser.parse_args(argv)
    repo_root = args.repo_root.resolve()

    if args.check_env:
        info = {
            "idf_environment": builder.detect_idf_environment(repo_root),
            "boards": [b["board"] for b in model.discover_boards(repo_root)],
            "products": [p["product"] for p in model.discover_products(repo_root)],
        }
        print(json.dumps(info, ensure_ascii=False, indent=2))
        return 0

    try:
        httpd = create_server(host=args.host, port=args.port, repo_root=repo_root)
    except OSError:
        if args.port != 0:
            httpd = create_server(host=args.host, port=0, repo_root=repo_root)
        else:
            raise

    bound_host, bound_port = httpd.server_address[:2]
    url = f"http://{bound_host}:{bound_port}/"
    idf_env = builder.detect_idf_environment(repo_root)
    idf_badge = (
        f"Ready ({idf_env['baseline_path']})"
        if idf_env["ready"]
        else f"Missing ESP-IDF v{idf_env['required_version']}"
    )

    print("============================================================")
    print("  RodakOS Visual Configuration, Trimming & Build Studio")
    print("============================================================")
    print(f"  Studio URL      : {url}")
    print(f"  Repository Root : {repo_root}")
    print(f"  ESP-IDF 6.0.2   : {idf_badge}")
    print("  Press Ctrl+C to stop the server.")
    print("============================================================", flush=True)

    if not args.no_browser:
        webbrowser.open(url)

    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        print("\nStopping RodakOS Visual Studio...")
    finally:
        httpd.server_close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
