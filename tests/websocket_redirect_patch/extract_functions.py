"""Compile original task/abort/stop bodies from the verified production overlay and upstream."""

import argparse
import importlib
from pathlib import Path
import sys as _rodak_sys
_RODAK_TOOLS = str(Path(__file__).resolve().parents[2] / 'tools')
if _RODAK_TOOLS not in _rodak_sys.path:
    _rodak_sys.path.insert(0, _RODAK_TOOLS)
from rodak_paths import resolve_manifest_for_dependency  # noqa: E402

import sys

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
patch_tool = importlib.import_module("prepare_websocket_redirect_patch")
prepare, read_lf, require, write_if_changed = (
    patch_tool.prepare, patch_tool.read_lf, patch_tool.require, patch_tool.write_if_changed)


def between(source: str, first: str, following: str) -> str:
    require(source.count(first) == 1 and source.count(following) == 1,
            "Reviewed WebSocket test extraction boundaries differ")
    return source[source.index(first):source.index(following, source.index(first))]


def functions(source: str) -> str:
    return "\n".join([
        between(source, "static esp_err_t esp_websocket_client_abort_connection(",
                "static char *http_auth_basic("),
        between(source, "static esp_err_t stop_wait_task(",
                "#if WS_TRANSPORT_HEADER_CALLBACK_SUPPORT\nstatic void websocket_header_hook("),
        between(source, "static void esp_websocket_client_task(void *pv)\n",
                "esp_err_t esp_websocket_client_start("),
        between(source, "esp_err_t esp_websocket_client_stop(",
                "static int esp_websocket_client_send_close(esp_websocket_client_handle_t client, int code, const char *additional_data, int total_len, TickType_t timeout)\n{"),
    ])


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--idf-path", required=True, type=Path)
    parser.add_argument("--output-dir", required=True, type=Path)
    args = parser.parse_args()
    component = ROOT / "managed_components/espressif__esp_websocket_client"
    prepare(component, ROOT / "dependencies.lock", resolve_manifest_for_dependency("espressif/esp_websocket_client", ROOT),
            args.idf_path, args.output_dir)
    original = read_lf(component / "esp_websocket_client.c").decode()
    patched = read_lf(args.output_dir / "esp_websocket_client.c").decode()
    header = read_lf(component / "include/esp_websocket_client.h").decode()
    types = between(original, "typedef struct {\n    BaseType_t", "static uint64_t _tick_get_ms(")
    errors = between(header, "typedef enum {\n    WEBSOCKET_ERROR_TYPE_NONE", "/**\n * @brief Websocket event data")
    write_if_changed(args.output_dir / "ws_types.inc", errors + "\n" + types)
    write_if_changed(args.output_dir / "ws_functions.inc", functions(patched))
    write_if_changed(args.output_dir / "ws_upstream_functions.inc", functions(original))


if __name__ == "__main__":
    main()
