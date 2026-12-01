"""Mutate the complete production work queue TU; each mutant must abort with its marker."""
import argparse
import hashlib
import json
import signal
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CASES = [
    ('internal_lane_in_psram', 'start_config',
     'MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT, "sys_work")',
     'MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, "sys_work")',
     'SWQ_TEST_ASSERT: internal lane stack is internal SRAM'),
    ('semaphore_never_freed', 'start_config',
     '    if (usable && lane.id == WorkLane::kInternal) netconn_thread_cleanup();',
     '    (void)usable;',
     'SWQ_TEST_ASSERT: internal lane frees its semaphore once'),
    ('semaphore_oom_ignored', 'semaphore_failure',
     '    if (lane.id == WorkLane::kInternal) usable = LWIP_NETCONN_THREAD_SEM_GET() != nullptr;',
     '    if (lane.id == WorkLane::kInternal) (void)LWIP_NETCONN_THREAD_SEM_GET();',
     'SWQ_TEST_ASSERT: LwIP semaphore OOM fails Start'),
    ('failed_start_leaks_lane', 'start_failure',
     '        StopLanes();\n        {\n            QueueLock lock;\n            state_ = State::kIdle;',
     '        {\n            QueueLock lock;\n            state_ = State::kIdle;',
     'SWQ_TEST_ASSERT: failed start leaves no task, stack or TCB'),
    ('lifo_order', 'lanes',
     '        if (best < 0 || IsBefore(slot.sequence, slots_[best].sequence)) {',
     '        if (best < 0 || IsBefore(slots_[best].sequence, slot.sequence)) {',
     'SWQ_TEST_ASSERT: same-lane FIFO'),
    ('no_capacity_check', 'capacity',
     '        if (free_slot == nullptr) {\n            ++rejected_full_;\n            return PostResult::kFull;\n        }',
     '        if (free_slot == nullptr) free_slot = &slots_[0];',
     'SWQ_TEST_ASSERT: full queue rejects'),
    ('drain_discards_due_work', 'stop_drain',
     '                    slot.doomed = mode == WorkStopMode::kCancel ||',
     '                    slot.doomed = (mode == WorkStopMode::kCancel || true) ||',
     'SWQ_TEST_ASSERT: drain runs pending due work'),
    ('cancel_mode_runs_work', 'stop_cancel',
     '                    slot.doomed = mode == WorkStopMode::kCancel ||',
     '                    slot.doomed = (mode == WorkStopMode::kCancel && false) ||',
     'SWQ_TEST_ASSERT: cancel discards pending work'),
    ('cancel_does_not_wait', 'cancel_tag',
     '        if (!busy) return cancelled;',
     '        if (true) return cancelled;',
     'SWQ_TEST_ASSERT: Cancel waits for a running item with its tag'),
    ('worker_stop_allowed', 'worker_calls',
     '            if (IsLaneTaskLocked(current)) return false;',
     '            if (IsLaneTaskLocked(current) && false) return false;',
     'SWQ_TEST_ASSERT: Stop from a lane worker is refused'),
    ('delay_ignored', 'delayed',
     '        if (slot.delayed && IsBefore(now, slot.due)) {',
     '        if (false) {',
     'SWQ_TEST_ASSERT: immediate first, then by due tick'),
    ('lane_exits_before_poster', 'poster_race',
     '                if (!HasLiveLocked(lane.id) && posters_in_flight_ == 0) {',
     '                if (!HasLiveLocked(lane.id)) {',
     'SWQ_TEST_ASSERT: lane outlives a poster that still holds its handle'),
]


def checked(command, log):
    result = subprocess.run(command, text=True, capture_output=True, timeout=600)
    log.write_text(result.stdout + result.stderr)
    if result.returncode:
        raise AssertionError(f'Build/setup is not a negative pass: {command}\n{result.stdout}{result.stderr}')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--idf-path', required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--c-flags', default='')
    parser.add_argument('--cxx-flags', default='')
    args = parser.parse_args()
    source_path = ROOT / 'main/phone_os/system_work_queue.cc'
    source = source_path.read_text()
    args.output.mkdir(parents=True, exist_ok=True)
    reports = []
    for name, scenario, original, replacement, marker in CASES:
        if source.count(original) != 1:
            raise AssertionError(f'{name}: source changed; exact mutation must be reviewed')
        folder = args.output / name
        folder.mkdir(exist_ok=True)
        mutant = folder / 'system_work_queue.cc'
        mutant.write_text(source.replace(original, replacement), newline='\n')
        build = folder / 'build'
        checked(['cmake', '-S', str(Path(__file__).parent), '-B', str(build), '-G', 'Ninja',
                 '-DCMAKE_BUILD_TYPE=Debug', '-DRODAKOS_IDF_PATH=' + args.idf_path,
                 '-DCMAKE_C_FLAGS=' + args.c_flags, '-DCMAKE_CXX_FLAGS=' + args.cxx_flags,
                 '-DSYSTEM_WORK_QUEUE_SOURCE=' + str(mutant), '-DRODAK_SWQ_NEGATIVE_CHILD=ON'],
                folder / 'build-configure.log')
        checked(['cmake', '--build', str(build), '-j', '4', '--target',
                 'rodakos_system_work_queue_tests'], folder / 'build-compile.log')
        try:
            result = subprocess.run([str(build / 'rodakos_system_work_queue_tests'), scenario],
                                    capture_output=True, text=True, timeout=30)
        except subprocess.TimeoutExpired as error:
            raise AssertionError(f'{name}: timeout is never a negative pass') from error
        combined = result.stdout + result.stderr
        (folder / 'result.log').write_text(combined)
        if result.returncode != -signal.SIGABRT or marker not in combined:
            raise AssertionError(f'{name}: expected SIGABRT with "{marker}", got '
                                 f'{result.returncode}:\n{combined}')
        reports.append({'name': name, 'scenario': scenario, 'expected': marker,
                        'mutantSha256': hashlib.sha256(mutant.read_bytes()).hexdigest()})
    manifest = {'source': str(source_path),
                'sourceRawSha256': hashlib.sha256(source_path.read_bytes()).hexdigest(),
                'negativeControls': reports}
    (args.output / 'negative-results.json').write_text(json.dumps(manifest, indent=2) + '\n')
    print(f'{len(reports)} complete-TU negative controls rejected by exact expected assertions')


if __name__ == '__main__':
    sys.exit(main())
