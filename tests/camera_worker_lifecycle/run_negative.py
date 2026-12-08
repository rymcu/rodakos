"""Reject targeted real-worker source regressions through specific test assertions."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--source', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--idf-path', type=Path, required=True)
    parser.add_argument('--c-flags', default='')
    parser.add_argument('--cxx-flags', default='')
    parser.add_argument('--link-flags', default='')
    args = parser.parse_args()
    original = args.source.read_bytes()
    source = original.decode().replace('\r\n', '\n')
    variants = [
        ('old-delete-held-log', '    dvp_worker_quiesce(ctlr);', '',
         'worker deletion waits for active log', '!(host::DeletedWhileLogHeld())'),
        ('missing-post-receive-check',
         '        const bool shutdown = ctlr->shutdown_requested;\n'
         '        const bool stopping = dvp_stopping_locked(ctlr);',
         '        const bool shutdown = false;\n'
         '        const bool stopping = ctlr->stream_stop_requested;',
         'worker shutdown wakes an empty queue before receive', 'host::UnknownEventLogs() == 0u'),
        ('wrong-owner-delete-api', '    vTaskDeleteWithCaps(worker);', '    vTaskDelete(worker);',
         'worker constructor uses PSRAM only', 'host::WithCapsDeleteCalls() == 1u'),
        ('internal-stack-regression', '&ctlr->task_handle, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);',
         '&ctlr->task_handle, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);',
         'worker constructor uses PSRAM only',
         'host::CreatedStackCaps() == MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT'),
        ('early-quiesced-publication', '    ctlr->shutdown_requested = true;',
         '    ctlr->shutdown_requested = true;\n    ctlr->worker_quiesced = true;',
         'worker deletion waits for active log', '!(host::DeletedWhileLogHeld())'),
        ('unlocked-quiesced-read',
         '        portENTER_CRITICAL(&ctlr->spinlock);\n        bool quiesced = ctlr->worker_quiesced;\n'
         '        portEXIT_CRITICAL(&ctlr->spinlock);',
         '        bool quiesced = ctlr->worker_quiesced;',
         'worker final access confirmation', 'retained'),
        ('missing-stream-stop-check',
         '    return ctlr->teardown_started || ctlr->stream_stop_requested ||',
         '    return ctlr->teardown_started ||',
         'stream stop suppresses a partial frame already inside capture shutdown',
         'host::PartialFrameLogs() == 0u'),
        ('early-vsync-negedge-before-isr-add',
         '    ESP_GOTO_ON_ERROR(gpio_set_intr_type(ctlr->vsync_pin, GPIO_INTR_DISABLE), fail2, TAG, '
         '"Failed to disable V-SYNC GPIO interrupt type");',
         '    ESP_GOTO_ON_ERROR(gpio_set_intr_type(ctlr->vsync_pin, GPIO_INTR_NEGEDGE), fail2, TAG, '
         '"Failed to set V-SYNC GPIO interrupt type");',
         'worker constructor disables VSYNC interrupt type before registering ISR',
         'host::GpioCalls() == expected_gpio_calls'),
        ('missing-vsync-isr-inactive-guard',
         '    if (!active) {\n        return -1;\n    }',
         '    if (queue == NULL || (!active && require_rxing)) {\n        return -1;\n    }',
         'dvp ISRs ignore spurious interrupts while controller is inactive or stopping',
         'host::QueuedEvents(fixture.controller) == 0u'),
        ('missing-start-queue-reset',
         '    (void)xQueueReset(ctlr->event_queue);\n',
         '',
         'controller start resets stale events and active ISRs report genuine overflow',
         'host::QueueResetCalls() == 1u'),
        ('missing-receive-isr-rxing-guard',
         'require_rxing ? (dvp->dvp_fsm == DVP_CAM_FSM_RXING)',
         'require_rxing ? (dvp->dvp_fsm != DVP_CAM_FSM_INIT)',
         'dvp receive ISR ignores interrupts in DVP_CAM_FSM_STARTED',
         '!(worker_trigger_receive_isr(fixture.controller))'),
        ('missing-capture-start-post-stop-recheck',
         '    if (dvp_is_gen_stopping(ctlr, gen)) {\n        const esp_err_t stop_ret = dvp_stop_capturing(ctlr);',
         '    if (false) {\n        const esp_err_t stop_ret = dvp_stop_capturing(ctlr);',
         'stream stop racing capture start stops capture and keeps FSM INIT',
         '!(host::CaptureActive())'),
        ('missing-start-shutdown-rewake',
         '        if (need_shutdown_wake) {\n'
         '            dvp_cam_event_t shutdown_event = {.type = DVP_CAM_EVENT_SHUTDOWN};\n'
         '            (void)xQueueSendToFront(ctlr->event_queue, &shutdown_event, 0);\n'
         '        }',
         '        (void)need_shutdown_wake;',
         'controller start racing concurrent worker shutdown preserves shutdown wakeup',
         'queued_after_start == 1u'),
        ('missing-start-post-enable-guard',
         '        if (stopping) {\n            const esp_err_t disable_ret = gpio_intr_disable(ctlr->vsync_pin);',
         '        if (false) {\n            const esp_err_t disable_ret = gpio_intr_disable(ctlr->vsync_pin);',
         'controller start racing concurrent stream stop re-disables VSYNC IRQ',
         'start_future.get() == ESP_ERR_INVALID_STATE'),
        ('missing-teardown-started-in-stopping',
         '    return ctlr->teardown_started || ctlr->stream_stop_requested ||',
         '    return ctlr->stream_stop_requested ||',
         'teardown_started racing capture start stops capture and keeps FSM INIT',
         '!(host::CaptureActive())'),
        ('unlocked-sync-end-callback',
         '    const bool active = !dvp_stopping_locked(ctlr) && (ctlr->stream_generation == gen);\n    if (active) {\n        if (get_new_trans) {',
         '    const bool active = true;\n    (void)gen;\n    if (active) {\n        if (get_new_trans) {',
         'stream stop between worker snapshot and sync-end callback skips on_get_new_trans',
         'host::CallbackCalls() == 0u'),
        ('missing-generation-in-capture-start',
         '    bool stopping = dvp_stopping_locked(ctlr) || (ctlr->stream_generation != gen);',
         '    (void)gen;\n    bool stopping = dvp_stopping_locked(ctlr);',
         'stop then restart racing stale capture start stops stale capture and preserves new stream',
         '!(host::CaptureActive())'),
        ('missing-start-rollback-restart-restore',
         '            if (restarted) {\n                dvp_enable_vsync_if_active(ctlr);\n            }',
         '            (void)restarted;',
         'controller start racing back-to-back stop then restart preserves new VSYNC IRQ',
         'host::GpioIntrEnabled()')]
    args.output.mkdir(parents=True, exist_ok=True)
    results = []
    for name, before, after, test_filter, expected in variants:
        assert source.count(before) == 1, name + ': mutation boundary drift'
        directory = args.output / name
        directory.mkdir(parents=True, exist_ok=True)
        mutated = directory / 'esp_cam_ctlr_dvp_cam.c'
        mutated_source = source.replace(before, after, 1)
        if name == 'old-delete-held-log':
            mutated_source = mutated_source.replace('    vTaskDeleteWithCaps(worker);', '    vTaskDelete(worker);', 1)
        mutated.write_text(mutated_source, newline='\n')
        build = directory / 'build'
        commands = [
            ['cmake', '-S', str(ROOT / 'tests/camera_worker_lifecycle'), '-B', str(build),
             '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Debug', '-DPython3_EXECUTABLE=' + sys.executable,
             '-DRODAKOS_IDF_PATH=' + str(args.idf_path), '-DRODAK_WORKER_SOURCE=' + str(mutated),
             '-DCMAKE_C_FLAGS=' + args.c_flags, '-DCMAKE_CXX_FLAGS=' + args.cxx_flags,
             '-DCMAKE_EXE_LINKER_FLAGS=' + args.link_flags],
            ['cmake', '--build', str(build), '-j', '2']]
        for index, command in enumerate(commands):
            result = subprocess.run(command, capture_output=True, text=True, timeout=90)
            (directory / f'build-{index}.log').write_text(result.stdout + result.stderr)
            assert result.returncode == 0, f'{name}: build failure is not a detected regression'
        result = subprocess.run([str(build / 'rodakos_camera_worker_lifecycle_tests'), '--filter', test_filter],
                                capture_output=True, text=True, timeout=15)
        output = result.stdout + result.stderr
        (directory / 'result.log').write_text(output)
        assert result.returncode == 1 and '1 tests, 1 failures' in output and expected in output, output
        assert not re.search(r'AddressSanitizer|LeakSanitizer|runtime error:', output), output
        results.append({'variant': name, 'detected': True, 'exitCode': result.returncode,
                        'testFilter': test_filter, 'expectedAssertion': expected,
                        'sourceSha256': hashlib.sha256(mutated.read_bytes()).hexdigest()})
        print('Detected ' + name, flush=True)
    assert args.source.read_bytes() == original
    (args.output / 'negative-results.json').write_text(json.dumps(results, indent=2) + '\n')


if __name__ == '__main__':
    main()
