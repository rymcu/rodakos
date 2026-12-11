"""Extract complete pinned C worker, constructor and destructor; hardware/RTOS remain host fakes."""
import argparse
import hashlib
import importlib.util
import json
from pathlib import Path
import sys as _rodak_sys
_RODAK_TOOLS = str(Path(__file__).resolve().parents[2] / 'tools')
if _RODAK_TOOLS not in _rodak_sys.path:
    _rodak_sys.path.insert(0, _RODAK_TOOLS)
from rodak_paths import resolve_manifest_for_dependency, resolve_source  # noqa: E402

import re

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location('camera_overlay', ROOT / 'tools/prepare_camera_teardown_patch.py')
overlay = importlib.util.module_from_spec(spec)
spec.loader.exec_module(overlay)


def function(source, name):
    match = re.search(
        r'(?m)^(?:static )?(?:inline )?(?:IRAM_ATTR )?'
        r'(?:__attribute__\(\((?:noinline|always_inline)\)\) )?[\w*]+\s+'
        + re.escape(name) + r'\([^;]*?\)\n\{',
        source,
    )
    if not match:
        raise ValueError('Missing complete production function: ' + name)
    opening = source.index('{', match.start())
    depth = 0
    for end in range(opening, len(source)):
        if source[end] == '{':
            depth += 1
        elif source[end] == '}':
            depth -= 1
            if depth == 0:
                return source[match.start():end + 1]
    raise ValueError('Unclosed function: ' + name)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--idf-path', type=Path, required=True)
    parser.add_argument('--output-dir', type=Path, required=True)
    parser.add_argument('--source', default='')
    args = parser.parse_args()
    overlay.prepare(ROOT / 'managed_components/espressif__esp_video',
                    ROOT / 'managed_components/espressif__esp_cam_sensor', ROOT / 'dependencies.lock',
                    resolve_manifest_for_dependency('espressif/esp_video', ROOT), args.idf_path,
                    resolve_source('phone_os/camera-teardown-diagnostics.h', ROOT), args.output_dir)
    path = Path(args.source) if args.source else args.output_dir / 'esp_cam_ctlr_dvp_cam.c'
    source = path.read_text().replace('\r\n', '\n')
    types = source[source.index('typedef enum dvp_cam_event_type'):source.index('static const char *TAG')]
    overlay.write_if_changed(args.output_dir / 'production_types.h', types)
    names = ['dvp_get_dma_buffer_hsize', 'dvp_allocate_dma_ring', 'dvp_dma_deinit']
    if 'dvp_stopping_locked(' in source:
        names.append('dvp_stopping_locked')
    if 'dvp_isr_try_enqueue(' in source:
        names.append('dvp_isr_try_enqueue')
    names += ['dvp_vsync_isr', 'dvp_receive_isr', 'dvp_stop_capturing']
    if 'static bool dvp_worker_shutdown_requested' in source:
        names.append('dvp_worker_shutdown_requested')
        if 'dvp_is_stopping(' in source:
            names.append('dvp_is_stopping')
            if 'dvp_is_gen_stopping(' in source:
                names.append('dvp_is_gen_stopping')
            names.append('dvp_try_set_fsm_if_active')
            if 'dvp_invoke_callback_if_active(' in source:
                names.append('dvp_invoke_callback_if_active')
            names += ['dvp_start_capturing_if_active', 'dvp_enable_vsync_if_active']
        else:
            names.append('dvp_stream_stop_requested')
            if 'static dvp_cam_fsm_t dvp_get_fsm_locked' in source:
                names += ['dvp_get_fsm_locked', 'dvp_try_set_fsm_if_active',
                          'dvp_start_capturing_if_active']
        names.append('dvp_worker_quiesce')
    names += ['dvp_cam_ctlr_del', 'dvp_cam_ctlr_register_event_callbacks', 'dvp_cam_ctlr_start',
              'dvp_cam_ctlr_stop', 'dvp_cam_ctlr_enable', 'dvp_cam_ctlr_disable']
    if 'dvp_handle_sync_end(' in source:
        names.append('dvp_handle_sync_end')
    names += ['dvp_task', 'esp_cam_new_dvp_ctlr_ext']
    functions = '\n\n'.join(function(source, name) for name in names)
    wrappers = '''
esp_err_t worker_create(esp_cam_ctlr_handle_t *out) {
    esp_cam_ctlr_dvp_config_t config = {.ctlr_id=0, .pin_dont_init=true, .external_xtal=true};
    return esp_cam_new_dvp_ctlr_ext(&config, out);
}
esp_err_t worker_delete(esp_cam_ctlr_handle_t handle) { return dvp_cam_ctlr_del(handle); }
esp_err_t worker_start(esp_cam_ctlr_handle_t handle) { return dvp_cam_ctlr_start(handle); }
esp_err_t worker_stop(esp_cam_ctlr_handle_t handle) { return dvp_cam_ctlr_stop(handle); }
esp_err_t worker_register_callbacks(esp_cam_ctlr_handle_t handle, const esp_cam_ctlr_evt_cbs_t *cbs, void *user_data) {
    return dvp_cam_ctlr_register_event_callbacks(handle, cbs, user_data);
}
void worker_trigger_vsync_isr(esp_cam_ctlr_handle_t handle) { dvp_vsync_isr(handle); }
bool worker_trigger_receive_isr(esp_cam_ctlr_handle_t handle) {
    gdma_event_data_t event_data = {0};
    return dvp_receive_isr(NULL, &event_data, handle);
}
'''
    marker = '#define RODAK_WORKER_COOPERATIVE 1\n' if 'bool shutdown_requested;' in source else ''
    overlay.write_if_changed(args.output_dir / 'production_mode.h', marker)
    compiled = '#include "worker_fakes.h"\nstatic const char *TAG = "dvp_ext";\nstatic int s_vsync_io = 7;\n' + functions + wrappers
    overlay.write_if_changed(args.output_dir / 'production_worker.c', compiled)
    report = {'source': str(path), 'sourceSha256Lf': hashlib.sha256(source.encode()).hexdigest(),
              'compiledFunctions': names, 'compiledSha256Lf': hashlib.sha256(compiled.encode()).hexdigest(),
              'mode': 'complete-production-C-functions-with-real-controller-type-and-host-dependencies'}
    overlay.write_if_changed(args.output_dir.parent / 'production-sources.json', json.dumps(report, indent=2) + '\n')


if __name__ == '__main__':
    main()
