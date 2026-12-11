"""Build mutated LightService units and require each lock/lifecycle regression to be detected."""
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

ROOT = Path(__file__).resolve().parents[2]
SOURCE = resolve_source('phone_os/light_service.cc', ROOT)
SUITE = ROOT / 'tests/light_service'
# LF digest of the last LightService that used std::recursive_mutex with public re-entry
# (git show 0a8a096d27c76f59970ffb716db92523eaaebcaa:main/phone_os/light_service.cc).
RECURSIVE_BASELINE_SHA256 = '63e9ab27ef9b424f2ec4df9dfad985ca84b41827804f12f7c29269e9d17a5309'
REENTRY_EXIT = 3
REENTRY_MARKER = 'LIGHT_LOCK_REENTRY_TIMEOUT path='
DISCOVERY = (
    '    std::vector<LightState> lights;\n'
    '    std::vector<BoardLightDevice> board_lights;\n'
    '    std::vector<std::optional<RgbColor>> overlays;\n')
PUBLISH = (
    '    lights_.swap(lights);\n'
    '    board_lights_.swap(board_lights);\n'
    '    overlays_.swap(overlays);\n')


def sha256_hex(raw):
    return hashlib.sha256(raw).hexdigest()


def public_reentry(signature):
    def mutate(source):
        start = source.index(signature)
        end = source.index('\n}\n', start)
        body = source[start:end]
        assert body.count('    EnsureInitializedLocked();\n') == 1, signature
        return source[:start] + body.replace(
            '    EnsureInitializedLocked();\n', '    if (!initialized_) Init();\n') + source[end:]
    return mutate


def init_reenters_is_available(source):
    anchor = 'static_cast<unsigned>(lights_.size()));\n    return IsAvailableLocked();\n'
    assert source.count(anchor) == 1
    return source.replace(anchor, anchor.replace('IsAvailableLocked()', 'IsAvailable()'))


def partial_publish(source):
    assert source.count(DISCOVERY) == 1 and source.count(PUBLISH) == 1
    source = source.replace(DISCOVERY, '').replace(PUBLISH, '')
    for name in ('board_lights', 'lights', 'overlays'):
        source = source.replace(f'        {name}.', f'        {name}_.')
    return source


def discovery_repeats(source):
    anchor = '    initialized_ = true;\n'
    assert source.count(anchor) == 1
    return source.replace(anchor, '')


def load_recursive_baseline(path):
    raw = path.read_bytes().decode().replace('\r\n', '\n')
    if sha256_hex(raw.encode()) != RECURSIVE_BASELINE_SHA256:
        raise RuntimeError(f'{path}: not the recorded recursive-mutex LightService source')
    return raw.replace('std::recursive_mutex', 'std::mutex')


def reentry(path):
    return {'exit': REENTRY_EXIT, 'marker': REENTRY_MARKER + path}


def assertion(test, check):
    return {'exit': 1, 'marker': f'[FAIL] {test}: ', 'check': f': check failed: {check}'}


LOCK_TEST = 'Light public paths take the plain lock once and never re-enter it'
VARIANTS = [
    ('init-reenters-is-available', init_reenters_is_available, reentry('Init')),
    ('toggle-reenters-init', public_reentry('bool LightService::Toggle('), reentry('Toggle')),
    ('apply-reenters-init', public_reentry('bool LightService::Apply('), reentry('Apply')),
    ('overlay-reenters-init', public_reentry('esp_err_t LightService::SetOverlay('),
     reentry('SetOverlay(color)')),
    ('patch-by-id-reenters-init', public_reentry('LightApplyResult LightService::ApplyLightPatch(const std::string&'),
     reentry('ApplyLightPatch(id)')),
    ('locked-patch-reenters-init', public_reentry('LightApplyResult LightService::ApplyLightPatchLocked('),
     reentry('ApplyLightPatch(index)')),
    ('discovery-commits-repeatedly', discovery_repeats,
     assertion(LOCK_TEST, 'fake_light::clear_calls.load() == 1u')),
    ('discovery-publishes-partial-table', partial_publish,
     assertion('Light discovery allocation failure publishes no partial light table', 'listed == 0u')),
]


def build_and_run(folder, source, idf_path):
    folder.mkdir()
    candidate = folder / 'light_service.cc'
    candidate.write_text(source, encoding='utf-8', newline='\n')
    build = folder / 'build'
    configure = ['cmake', '-S', str(SUITE), '-B', str(build), '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Debug',
                 '-DRODAKOS_IDF_PATH=' + idf_path, '-DLIGHT_SERVICE_SOURCE=' + str(candidate)]
    for index, command in enumerate([configure, ['cmake', '--build', str(build), '-j', '4']]):
        result = subprocess.run(command, capture_output=True, timeout=300, check=False)
        (folder / f'build-{index}.log').write_bytes(result.stdout + result.stderr)
        if result.returncode != 0:
            raise RuntimeError(folder.name + ': build failure is not regression detection')
    command = [str(build / 'rodakos_light_service_tests')]
    result = subprocess.run(command, capture_output=True, timeout=60, check=False)
    raw = result.stdout + result.stderr
    (folder / 'result.log').write_bytes(raw)
    return command, result.returncode, raw, sha256_hex(candidate.read_bytes())


def detected(expected, exit_code, output):
    if exit_code != expected['exit'] or 'Sanitizer' in output or 'runtime error:' in output:
        return False
    lines = output.splitlines()
    if 'check' not in expected:
        timeouts = [line for line in lines if line.startswith(REENTRY_MARKER)]
        return timeouts == [expected['marker']]
    return any(line.startswith(expected['marker']) and line.endswith(expected['check']) for line in lines)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--idf-path', default='')
    parser.add_argument('--recursive-baseline', type=Path, required=True,
                        help='light_service.cc from the recorded recursive-mutex commit')
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=False)
    production = SOURCE.read_bytes().decode().replace('\r\n', '\n')
    baseline = load_recursive_baseline(args.recursive_baseline)
    variants = [('recursive-source-on-plain-mutex', lambda _source: baseline, reentry('Init')), *VARIANTS]
    records = []

    command, exit_code, raw, digest = build_and_run(args.output / 'production', production, args.idf_path)
    output = raw.decode('utf-8', errors='replace')
    if exit_code != 0 or ' 0 failures' not in output:
        raise RuntimeError('production unit must pass before controls\n' + output)
    records.append({'name': 'production', 'detected': False, 'exitCode': exit_code, 'command': command,
                    'sourceSha256': digest, 'resultSha256': sha256_hex(raw)})
    print('Production passed', flush=True)

    for name, mutate, expected in variants:
        source = mutate(production)
        if source == production:
            raise RuntimeError(name + ': mutation did not change the unit')
        command, exit_code, raw, digest = build_and_run(args.output / name, source, args.idf_path)
        output = raw.decode('utf-8', errors='replace')
        if not detected(expected, exit_code, output):
            raise RuntimeError(f'{name}: intended failure not identified (exit {exit_code})\n{output}')
        records.append({'name': name, 'detected': True, 'exitCode': exit_code, 'expected': expected,
                        'command': command, 'sourceSha256': digest, 'resultSha256': sha256_hex(raw)})
        print('Detected ' + name, flush=True)

    summary = {'productionSha256': sha256_hex(SOURCE.read_bytes()), 'variants': len(variants),
               'detected': sum(record['detected'] for record in records), 'records': records}
    (args.output / 'summary.json').write_text(json.dumps(summary, indent=2) + '\n', encoding='utf-8')
    print(f"{summary['detected']}/{len(variants)} light lock controls detected", flush=True)


if __name__ == '__main__':
    main()
