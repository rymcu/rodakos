"""Mutate the complete production work queue TU; each mutant must abort with its marker."""
import argparse
import hashlib
import json
import signal
import subprocess
import sys
from pathlib import Path

import sys as _rodak_sys
_RODAK_TOOLS = str(Path(__file__).resolve().parents[2] / 'tools')
if _RODAK_TOOLS not in _rodak_sys.path:
    _rodak_sys.path.insert(0, _RODAK_TOOLS)
from rodak_paths import resolve_source  # noqa: E402

ROOT = Path(__file__).resolve().parents[2]
# (name, scenario, [(original, replacement), ...], marker). Each original must occur
# exactly once in the production TU, so a source change forces a review of the mutant.
CASES = [
    ('internal_lane_in_psram', 'start_config',
     [('MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT, "sys_work")',
       'MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, "sys_work")')],
     'SWQ_TEST_ASSERT: internal lane stack is internal SRAM'),
    ('semaphore_never_freed', 'start_config',
     [('    LWIP_NETCONN_THREAD_SEM_FREE();\n', '')],
     'SWQ_TEST_ASSERT: registered semaphore freed by its own lane'),
    # d1f3a9b took the semaphore at lane start to report readiness from Start.
    ('start_prefetches_semaphore', 'start_config',
     [('void SystemWorkQueue::RunLane(Lane& lane) {\n',
       'void SystemWorkQueue::RunLane(Lane& lane) {\n    (void)LWIP_NETCONN_THREAD_SEM_GET();\n')],
     'SWQ_TEST_ASSERT: Start and an unused lane allocate no LwIP semaphore'),
    # d1f3a9b-style exit through netconn_thread_cleanup(), whose getter allocates.
    ('exit_cleanup_allocates', 'lwip_tls',
     [('    LWIP_NETCONN_THREAD_SEM_FREE();\n', '    netconn_thread_cleanup();\n')],
     'SWQ_TEST_ASSERT: lane exit never allocates a semaphore'),
    ('failed_start_leaks_lane', 'start_failure',
     [('        StopLanes();\n        {\n            QueueLock lock;\n            state_ = State::kIdle;',
       '        {\n            QueueLock lock;\n            state_ = State::kIdle;')],
     'SWQ_TEST_ASSERT: failed start leaves no task, stack or TCB'),
    ('lifo_order', 'lanes',
     [('        if (best < 0 || slot.order < slots_[best].order) {',
       '        if (best < 0 || slot.order > slots_[best].order) {')],
     'SWQ_TEST_ASSERT: same-lane FIFO'),
    ('no_capacity_check', 'capacity',
     [(('        if (free_slot == nullptr || pending_ >= kCapacity) {\n            ++rejected_full_;\n'
        '            return PostResult::kFull;\n        }'),
       '        if (free_slot == nullptr) free_slot = &slots_[0];')],
     'SWQ_TEST_ASSERT: full queue rejects'),
    ('drain_discards_due_work', 'stop_drain',
     [('                    slot.doomed = mode == WorkStopMode::kCancel ||',
       '                    slot.doomed = (mode == WorkStopMode::kCancel || true) ||')],
     'SWQ_TEST_ASSERT: drain runs pending due work'),
    ('cancel_mode_runs_work', 'stop_cancel',
     [('                    slot.doomed = mode == WorkStopMode::kCancel ||',
       '                    slot.doomed = (mode == WorkStopMode::kCancel && false) ||')],
     'SWQ_TEST_ASSERT: cancel discards pending work'),
    ('cancel_does_not_wait', 'cancel_tag',
     [('            if (!busy || IsLaneTaskLocked(current) || IsDiscarderLocked(current)) {',
       '            if (true) {')],
     'SWQ_TEST_ASSERT: Cancel waits for a running item with its tag'),
    ('worker_stop_allowed', 'worker_calls',
     [('            if (IsLaneTaskLocked(current) || IsDiscarderLocked(current)) return false;',
       '            if (IsDiscarderLocked(current)) return false;')],
     'SWQ_TEST_ASSERT: Stop from a lane worker is refused'),
    ('delay_ignored', 'delayed',
     [('        if (slot.delayed && IsBefore(now, slot.due)) {', '        if (false) {')],
     'SWQ_TEST_ASSERT: immediate first, then by due tick'),
    ('lane_exits_before_poster', 'poster_race',
     [('                if (!HasLiveLocked(lane.id) && posters_in_flight_ == 0) {',
       '                if (!HasLiveLocked(lane.id)) {')],
     'SWQ_TEST_ASSERT: lane outlives a poster that still holds its handle'),
    # d1f3a9b freed the slot before calling discard, so waiters lost the context.
    ('slot_freed_before_discard', 'discard_inflight',
     [(('    if (item.discard != nullptr) item.discard(item.context);\n    QueueLock lock;\n'
        '    RetireLocked(slots_[index]);\n    ++discarded_;\n'),
       ('    {\n        QueueLock lock;\n        RetireLocked(slots_[index]);\n        ++discarded_;\n'
        '    }\n    if (item.discard != nullptr) item.discard(item.context);\n'))],
     'SWQ_TEST_ASSERT: Cancel waits for an in-flight discard with its tag'),
    ('cancel_ignores_foreign_discard', 'discard_inflight',
     [(('            const bool live = slot.phase == Phase::kPending || slot.phase == Phase::kRunning ||\n'
        '                              slot.phase == Phase::kDiscarding;'),
       '            const bool live = slot.phase == Phase::kPending || slot.phase == Phase::kRunning;')],
     'SWQ_TEST_ASSERT: Cancel waits for an in-flight discard with its tag'),
    ('stop_ignores_cancel_discard', 'discard_inflight',
     [('            if (!HasDiscardLocked()) break;', '            break;')],
     'SWQ_TEST_ASSERT: Stop waits for a Cancel discard still using its context'),
    ('discarder_stop_allowed', 'stop_reentry',
     [('            if (IsLaneTaskLocked(current) || IsDiscarderLocked(current)) return false;',
       '            if (IsLaneTaskLocked(current)) return false;')],
     'SWQ_TEST_ASSERT: Stop in a Cancel discard returns at once'),
    ('discarder_cancel_waits', 'stop_reentry',
     [('            if (!busy || IsLaneTaskLocked(current) || IsDiscarderLocked(current)) {',
       '            if (!busy || IsLaneTaskLocked(current)) {')],
     'SWQ_TEST_ASSERT: Stop in its own discard returns at once'),
    # d1f3a9b let a second Stop wait for the first one to finish.
    ('nested_stop_waits', 'stop_reentry',
     [('            if (state_ == State::kStopping) return false;\n', '')],
     'SWQ_TEST_ASSERT: Stop on a task a discard waits for returns'),
    # d1f3a9b sampled the Drain tick before the critical section that closes admission.
    ('drain_tick_before_close', 'drain_tick',
     [('    for (;;) {\n        {\n            QueueLock lock;\n            // Each refusal',
       ('    for (;;) {\n        const TickType_t early = xTaskGetTickCount();\n        {\n'
        '            QueueLock lock;\n            // Each refusal')),
      ('                const TickType_t now = xTaskGetTickCount();\n                state_ = State::kStopping;',
       '                const TickType_t now = early;\n                state_ = State::kStopping;')],
     'SWQ_TEST_ASSERT: work due when admission closes is drained'),
    # 729313f waited for any running item or discard with the tag, so a same-tag
    # item admitted after Cancel started could extend the wait without bound.
    ('cancel_waits_later_run', 'cancel_later_run',
     [('                const bool awaited = cohort[index];',
       '                const bool awaited = cohort[index] || slot.tag == tag;')],
     'SWQ_TEST_ASSERT: Cancel never waits for a later same-tag run'),
    ('cancel_waits_later_discard', 'cancel_later_discard',
     [('                const bool awaited = cohort[index];',
       '                const bool awaited = cohort[index] || slot.tag == tag;')],
     'SWQ_TEST_ASSERT: Cancel never waits for a later same-tag discard'),
    # 729313f claimed any pending same-tag item whose wrapping sequence looked older.
    ('cancel_claims_later_post', 'cancel_later_run',
     [('            if (!cohort[index] || slot.phase != Phase::kPending) continue;',
       '            if ((!cohort[index] && slot.tag != tag) || slot.phase != Phase::kPending) continue;')],
     'SWQ_TEST_ASSERT: Cancel never claims a later same-tag admission'),
    # Freeing a finished cohort slot while Cancel still names it is ABA reuse.
    ('cohort_slot_reused', 'cancel_slot_reuse',
     [('    if (watchers == 0) return;\n', '    if (true) return;\n')],
     'SWQ_TEST_ASSERT: Cancel never mistakes a reused slot for its cohort'),
    ('ranks_not_compacted', 'long_lived',
     [('            --other.order;\n', '')],
     'SWQ_TEST_ASSERT: long-lived item keeps its FIFO place'),
]


def checked(command, log):
    result = subprocess.run(command, text=True, capture_output=True, timeout=600, check=False)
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
    source_path = resolve_source('phone_os/system_work_queue.cc', ROOT)
    source = source_path.read_text().replace('\r\n', '\n')
    args.output.mkdir(parents=True, exist_ok=True)
    reports = []
    for name, scenario, edits, marker in CASES:
        text = source
        for original, replacement in edits:
            if source.count(original) != 1:
                raise AssertionError(f'{name}: source changed; exact mutation must be reviewed')
            text = text.replace(original, replacement)
        folder = args.output / name
        folder.mkdir(exist_ok=True)
        mutant = folder / 'system_work_queue.cc'
        mutant.write_text(text, newline='\n')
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
                                    capture_output=True, text=True, timeout=30, check=False)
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
