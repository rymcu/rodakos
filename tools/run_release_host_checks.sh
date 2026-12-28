#!/usr/bin/env bash
set -euo pipefail

rodak_root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
rodak_checks="${1:-${XDG_CACHE_HOME:-$HOME/.cache}/rodakos-release}"
# all runs every check. A default-seccomp container denies the ADDR_NO_RANDOMIZE personality that
# strict TSan needs, so CI runs the container scope (everything except cJSON TSan) there and the
# cjson-tsan scope on a native Linux host; the workflow fails unless both scopes pass.
rodak_scope="${RODAKOS_HOST_CHECK_SCOPE:-all}"
if [[ "$rodak_scope" != all && "$rodak_scope" != container && "$rodak_scope" != cjson-tsan ]]; then
    echo "Unknown RODAKOS_HOST_CHECK_SCOPE '$rodak_scope'; expected all, container or cjson-tsan." >&2
    exit 2
fi
if [[ "$rodak_scope" != container ]] && ! setarch "$(uname -m)" -R true; then
    echo 'Strict TSan needs setarch -R, which this environment denies; use RODAKOS_HOST_CHECK_SCOPE=container here and cjson-tsan on a native Linux host.' >&2
    exit 1
fi
mkdir -p "$rodak_checks"
# Only TSan observes the cJSON global_error race; this build also runs the unmodified-upstream
# negative control, which must report that race.
rodak_run_cjson_tsan() {
    local rodak_target="$rodak_checks/tsan-cjson_patch"
    cmake -S "$rodak_root/tests/cjson_patch" -B "$rodak_target" -G Ninja -DCMAKE_BUILD_TYPE=Debug \
        '-DCMAKE_C_FLAGS=-fsanitize=thread -fno-omit-frame-pointer -g' \
        '-DCMAKE_CXX_FLAGS=-fsanitize=thread -fno-omit-frame-pointer -g' \
        '-DCMAKE_EXE_LINKER_FLAGS=-fsanitize=thread' >"$rodak_checks/tsan-cjson_patch.log" 2>&1
    cmake --build "$rodak_target" -j 6 >>"$rodak_checks/tsan-cjson_patch.log" 2>&1
    # Either test can vanish from registration (the negative control only registers for a TSan
    # build) and a one-test run still exits 0, so both exact names must be registered once and
    # must report a passing run.
    local rodak_enumeration="$rodak_checks/tsan-cjson_patch-enumeration.log"
    if ! ctest --test-dir "$rodak_target" --show-only=json-v1 >"$rodak_enumeration" \
        2>"$rodak_checks/tsan-cjson_patch-enumeration-stderr.log"; then
        echo "cJSON TSan CTest enumeration failed; see $rodak_checks/tsan-cjson_patch-enumeration-stderr.log." >&2
        exit 3
    fi
    python3 -I - "$rodak_enumeration" <<'PY'
import json
import sys

expected = ['rodakos_cjson_patch', 'rodakos_cjson_upstream_race_negative']
try:
    with open(sys.argv[1], encoding='utf-8') as enumeration:
        names = [test['name'] for test in json.load(enumeration)['tests']]
except (OSError, ValueError, KeyError, TypeError) as error:
    print(f'cJSON TSan CTest enumeration is unreadable: {error!r}', file=sys.stderr)
    sys.exit(3)
if sorted(names) != expected:
    print(f'cJSON TSan build must register exactly {expected} once each; registered {names}', file=sys.stderr)
    sys.exit(4)
PY
    # A relative --output-junit path resolves against the test directory, not the caller's cwd.
    rm -f "$rodak_target/cjson-tsan-junit.xml"
    TSAN_OPTIONS=halt_on_error=1:second_deadlock_stack=1 setarch "$(uname -m)" -R \
        ctest --test-dir "$rodak_target" --output-on-failure --no-tests=error --output-junit cjson-tsan-junit.xml
    python3 -I - "$rodak_target/cjson-tsan-junit.xml" <<'PY'
import sys
import xml.etree.ElementTree as ElementTree

expected = ['rodakos_cjson_patch', 'rodakos_cjson_upstream_race_negative']
try:
    cases = list(ElementTree.parse(sys.argv[1]).getroot().iter('testcase'))
except (OSError, ElementTree.ParseError) as error:
    print(f'cJSON TSan CTest results are unreadable: {error!r}', file=sys.stderr)
    sys.exit(3)
passed = [case.get('name') for case in cases if case.get('status') == 'run' and len(case.findall('failure')) == 0]
if len(cases) != len(expected) or sorted(passed) != expected:
    print(f'cJSON TSan run must pass {expected} once each; passed {sorted(passed)} of {len(cases)}', file=sys.stderr)
    sys.exit(4)
print(f'cJSON TSan registered, ran and passed {", ".join(expected)}')
PY
}
if [[ "$rodak_scope" == cjson-tsan ]]; then
    rodak_run_cjson_tsan
    exit 0
fi
# Ruff 0.15.12 resolves extend-exclude entries that contain '/' against the caller's cwd rather than
# the config file's directory, so lint from the repository root to keep the exclude boundary exact.
if ! command -v ruff >/dev/null 2>&1; then
    echo 'ruff is not on PATH; install ruff==0.15.12 to run the repository Python lint gate.' >&2
    exit 1
fi
(cd "$rodak_root" && ruff check --config "$rodak_root/ruff.toml" .)
rodak_idf_source="${RODAKOS_IDF_PATH:-${IDF_PATH:-}}"
if [[ ! -f "$rodak_idf_source/components/esp_event/esp_event.c" ]]; then
    echo 'Set RODAKOS_IDF_PATH (or IDF_PATH) to the reviewed ESP-IDF 6.0.2 source tree.' >&2
    exit 1
fi
export RODAKOS_IDF_PATH="$rodak_idf_source"
# ui_shared_lvgl builds the 15 UI suites that share tests/home_ui/lv_conf.h (home_ui, smart_ui, calendar_ui,
# gyro_ui, messages_ui, music_ui, navigation_ui, system_info_ui, themes_ui, wol_ui, camera_ui, file_manager_ui, recorder_ui,
# assistant_ui and remote_input) against one LVGL archive; every suite stays standalone-buildable. photos_ui and
# lodepng_decode keep their own lv_conf.h and separate builds.
for rodak_suite in app_model ui_shared_lvgl ota_security codec_volume cjson_patch mqtt_event_patch mqtt_volume_service mqtt_cloud_integration mqtt_dispatch websocket_redirect_patch \
    serial_provisioning setup_qr_decoder camera_calibration server_trust server_trust_nvs_storage lan_trust_setup wifi_adapter \
    voice_wake_service voice_volume_service voice_audio_frontend_identity voice_identity_integration \
    voice_lifecycle_diagnostic voice_tick_observer \
    voice_prepare_priority_observer voice_prepare_priority_transport voice_prepare_priority_diagnostic \
    file_path_lease web_file_upload file_directory audio_playback_service file_writer \
    recording_service camera_capture camera_teardown_diagnostics camera_teardown_patch camera_worker_lifecycle board_periph_lifecycle camera_device_lifecycle dvp_deinit dvp_rcc aes_dma_cleanup \
    photos_ui lunar_calendar \
    display_service display_control_ack_service webrtc_peer light_service iot_sensor_kit appearance screen_jpeg_allocator lodepng_decode \
    task_retirement system_work_queue resource_arbiter user_app_actor env_display_node miniapp_sandbox serial_screen_mirror; do
    rodak_target="$rodak_checks/asan-$rodak_suite"
    rodak_suite_options=()
    if [[ "$rodak_suite" == mqtt_event_patch || "$rodak_suite" == websocket_redirect_patch || "$rodak_suite" == server_trust_nvs_storage || "$rodak_suite" == lan_trust_setup || "$rodak_suite" == camera_teardown_patch || "$rodak_suite" == camera_worker_lifecycle || "$rodak_suite" == dvp_deinit || "$rodak_suite" == dvp_rcc || "$rodak_suite" == aes_dma_cleanup || "$rodak_suite" == task_retirement || "$rodak_suite" == system_work_queue || "$rodak_suite" == ui_shared_lvgl ]]; then
        rodak_suite_options+=("-DRODAKOS_IDF_PATH=$rodak_idf_source")
    fi
    cmake -S "$rodak_root/tests/$rodak_suite" -B "$rodak_target" -G Ninja \
        -DCMAKE_BUILD_TYPE=Debug \
        '-DCMAKE_C_FLAGS=-fsanitize=address,undefined -fno-omit-frame-pointer' \
        '-DCMAKE_CXX_FLAGS=-fsanitize=address,undefined -fno-omit-frame-pointer' \
        "${rodak_suite_options[@]}" \
        >"$rodak_checks/$rodak_suite.log" 2>&1
    cmake --build "$rodak_target" -j 6 >>"$rodak_checks/$rodak_suite.log" 2>&1
    ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 ctest --test-dir "$rodak_target" --output-on-failure
done
if [[ "$rodak_scope" == all ]]; then
    rodak_run_cjson_tsan
else
    echo 'Container scope omits cJSON strict TSan; RODAKOS_HOST_CHECK_SCOPE=cjson-tsan must pass on a native Linux host.'
fi
# Each run gets fresh output directories because both control scripts refuse to reuse one.
# RODAKOS_VOICE_BASELINE_ROOT adds the frozen self-delete baseline on top of the default 11 variants.
mkdir -p "$rodak_checks/voice-negative-controls"
rodak_voice_run="$(mktemp -d "$rodak_checks/voice-negative-controls/run.XXXXXX")"
rodak_retirement_options=()
if [[ -n "${RODAKOS_VOICE_BASELINE_ROOT:-}" ]]; then
    rodak_retirement_options+=(--baseline-root "$RODAKOS_VOICE_BASELINE_ROOT")
fi
python3 "$rodak_root/tests/voice_volume_service/run_retirement_controls.py" \
    --idf-path "$rodak_idf_source" --output "$rodak_voice_run/retirement" \
    "${rodak_retirement_options[@]}" 2>&1 | tee "$rodak_voice_run/retirement.log"
python3 "$rodak_root/tests/voice_volume_service/run_capture_controls.py" \
    --idf-path "$rodak_idf_source" --output "$rodak_voice_run/capture" \
    2>&1 | tee "$rodak_voice_run/capture.log"
python3 - "$rodak_voice_run" <<'PY'
import json
import sys
from pathlib import Path

run = Path(sys.argv[1])
retirement = {item['name'] for item in json.loads((run / 'retirement/negative-results.json').read_text())['records']
              if item['detected'] and item['kind'] == 'complete-TU-mutation'}
capture = {item['name'] for item in json.loads((run / 'capture/results.json').read_text()) if item['detected']}
expected_retirement = {'missing-exact-join', 'lost-previous-ticket', 'cleanup-follows-replacement',
                       'deinit-follows-replacement', 'destructor-admission-open', 'stopping-joins-latest'}
expected_capture = {'full-snapshot-getter', 'missing-terminal-failure', 'missing-transport-guard',
                    'wake-full-snapshot', 'wake-missing-generation-recheck'}
if retirement != expected_retirement or capture != expected_capture:
    sys.exit(f'Voice negative controls incomplete: retirement={sorted(retirement)} capture={sorted(capture)}')
print(f'Voice negative controls detected {len(retirement)} retirement + {len(capture)} capture variants')
PY
python3 "$rodak_root/tools/check_dependency_pins.py"
python3 "$rodak_root/tools/check_ui_glyphs.py"
python3 -m unittest discover -s "$rodak_root/tests/ota_security" -p 'test_*.py'
python3 -m unittest discover -s "$rodak_root/tests/codec_volume" -p 'test_*.py'
python3 -m unittest discover -s "$rodak_root/tests/cjson_patch" -p 'test_*.py'
python3 -m unittest discover -s "$rodak_root/tests/mqtt_event_patch" -p 'test_*.py'
python3 -m unittest discover -s "$rodak_root/tests/websocket_redirect_patch" -p 'test_*.py'
python3 -m unittest discover -s "$rodak_root/tests/camera_deinit_lifecycle" -p 'test_*.py'
python3 -m unittest discover -s "$rodak_root/tests/voice_serial_tool" -p 'test_*.py'
python3 -m unittest discover -s "$rodak_root/tests/camera_serial_tool" -p 'test_*.py'
python3 -m unittest discover -s "$rodak_root/tests/product_compose" -p 'test_*.py'
python3 -m unittest discover -s "$rodak_root/tests/cmake" -p 'test_*.py'
python3 -m unittest discover -s "$rodak_root/tests/configurator" -p 'test_*.py'
python3 -m unittest discover -s "$rodak_root/tools" -p 'test_run_qemu_smoke.py'
python3 -m unittest discover -s "$rodak_root/tools" -p 'test_serial_screen_mirror.py'
