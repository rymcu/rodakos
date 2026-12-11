"""Compile complete mutated production TUs and require two exact diagnostic assertion failures."""
import argparse
import hashlib
import json
import subprocess
from pathlib import Path


import sys as _rodak_sys
_RODAK_TOOLS = str(Path(__file__).resolve().parents[2] / 'tools')
if _RODAK_TOOLS not in _rodak_sys.path:
    _rodak_sys.path.insert(0, _RODAK_TOOLS)
from rodak_paths import resolve_source  # noqa: E402

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--idf-path', required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    suite = Path(__file__).resolve().parent
    root = suite.parents[1]
    source = resolve_source('phone_os/voice_audio_frontend.cc', root).read_text()
    header = resolve_source('phone_os/voice_audio_frontend.h', root).read_text()
    diagnostic = resolve_source('phone_os/voice_afe_observation.h', root).read_text()
    return_marker = '''                    const int64_t api_return_us = esp_timer_get_time();
#if defined(RODAKOS_RELEASE_TESTS)
                    VoiceFeedProgressSnapshot feed_progress;
                    CloseVoiceFeedProgress(feed_progress_ticket, api_return_us, feed_progress);
#endif
                    afe_producer_diagnostics_.Publish(AfeProducerStage::kReturnedWaitPublish, generation,
                        stream_epoch, feed_call, api_return_us, written, AfeElapsedUs(api_begin_us, api_return_us));
                    xSemaphoreTake(mutex_, portMAX_DELAY);'''
    late_return = '''                    xSemaphoreTake(mutex_, portMAX_DELAY);
                    const int64_t api_return_us = esp_timer_get_time();
#if defined(RODAKOS_RELEASE_TESTS)
                    VoiceFeedProgressSnapshot feed_progress;
                    CloseVoiceFeedProgress(feed_progress_ticket, api_return_us, feed_progress);
#endif
                    afe_producer_diagnostics_.Publish(AfeProducerStage::kReturnedWaitPublish, generation,
                        stream_epoch, feed_call, api_return_us, written, AfeElapsedUs(api_begin_us, api_return_us));'''
    release_before_log = '''                xSemaphoreGive(mutex_);
#if defined(RODAKOS_RELEASE_TESTS)
                VoiceTickSnapshot tick_snapshot;
                tick_token = FreezeVoiceTickObservation(generation, epoch, tick_token,
                    gap.first_stall, observed_us, false, tick_snapshot);
                VoiceFeedProgressSnapshot feed_progress;
                if (producer.stage == AfeProducerStage::kApiBoundary &&
                    producer.generation == generation && producer.epoch == epoch) {
                    SnapshotOpenVoiceFeedProgress(generation, epoch, producer.sequence, feed_progress);
                } else {
                    feed_progress.identity.generation = generation;
                    feed_progress.identity.epoch = epoch;
                    feed_progress.identity.sequence = producer.sequence;
                    feed_progress.status = kVoiceFeedProgressStale;
                    feed_progress.flags = kVoiceFeedProgressProducerUnaligned | kVoiceFeedProgressArmAfterUnknown;
                }
                // Logging can block while Capture advances the live feed identity.
                LogVoiceTickObservation("stall", tick_snapshot);
                LogVoiceFeedProgress("open", feed_progress);
#endif
                ESP_LOGW(TAG, "AFE input stalled:'''
    after_log = '                LogAfeProducerObservation(producer, generation, epoch, stalls, gap.first_stall, observed_us);'
    assert source.count(return_marker) == source.count(release_before_log) == source.count(after_log) == 1
    cases = [
        ('return_after_business_lock', source.replace(return_marker, late_return),
         'AFE SDK return is visible before the frontend credit publication lock',
         'AFE_RETURN_OBSERVED returned_visible=0', 'check failed: returned_visible'),
        ('stall_log_inside_business_lock', source.replace(release_before_log,
             release_before_log.replace('                xSemaphoreGive(mutex_);\n', '', 1)).replace(after_log,
             after_log + '\n                xSemaphoreGive(mutex_);'),
         'AFE stalled logger never owns the credit publication mutex',
         'AFE_LOG_UNLOCK_OBSERVED producer_progressed=0', 'check failed: producer_progressed')]
    reports = []
    for name, content, scenario, marker, assertion in cases:
        directory = args.output / name
        directory.mkdir(parents=True, exist_ok=True)
        fixture_source = directory / 'voice_audio_frontend.cc'
        fixture_source.write_text(content)
        includes = directory / 'include'
        (includes / 'phone_os').mkdir(parents=True, exist_ok=True)
        (includes / 'phone_os/voice_audio_frontend.h').write_text(header)
        (includes / 'phone_os/voice_afe_observation.h').write_text(diagnostic)
        build = directory / 'build'
        commands = [
            ['cmake', '-S', str(suite), '-B', str(build), '-G', 'Ninja',
             '-DCMAKE_BUILD_TYPE=Debug', '-DRODAK_FRONTEND_NEGATIVE_CHILD=ON',
             '-DRODAK_FRONTEND_OBSERVATION_TESTS=ON',
             f'-DRODAKOS_IDF_PATH={args.idf_path}',
             f'-DRODAK_VOICE_FRONTEND_SOURCE={fixture_source}',
             f'-DRODAK_VOICE_FRONTEND_INCLUDE_ROOT={includes}'],
            ['cmake', '--build', str(build), '-j', '4']]
        for index, command in enumerate(commands):
            result = subprocess.run(command, capture_output=True, text=True, timeout=90)
            (directory / f'build-{index}.log').write_text(result.stdout + result.stderr)
            if result.returncode:
                raise AssertionError(f'{name}: build failure is not a detected negative')
        result = subprocess.run([str(build / 'rodakos_voice_audio_frontend_identity_tests'), scenario],
                                capture_output=True, text=True, timeout=15)
        combined = result.stdout + result.stderr
        detected = result.returncode == 1 and marker in combined and assertion in combined
        detected = detected and '1 tests, 1 failures' in combined
        report = {'name': name, 'scenario': scenario,
                  'sourceSha256': hashlib.sha256(content.encode()).hexdigest(),
                  'headerSha256': hashlib.sha256(header.encode()).hexdigest(),
                  'diagnosticHeaderSha256': hashlib.sha256(diagnostic.encode()).hexdigest(),
                  'returncode': result.returncode, 'stdout': result.stdout, 'stderr': result.stderr,
                  'detected': detected}
        (directory / 'result.json').write_text(json.dumps(report, indent=2) + '\n')
        reports.append(report)
        if not detected:
            raise AssertionError(f'{name}: exact diagnostic assertion was not detected: {report}')
    (args.output / 'results.json').write_text(json.dumps(reports, indent=2) + '\n')


if __name__ == '__main__':
    main()
