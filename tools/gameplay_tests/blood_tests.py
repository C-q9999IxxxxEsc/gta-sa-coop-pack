"""Build-time glue between Blood's x64 test host and the i686 planner."""
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile

if __package__.startswith('tools.'):
    from tools import build
else:
    import build

ROOT = build.ROOT
HOST = ROOT / 'modpack/tests/driving_host'
VM = (build.blood_driver.PACKAGE, ROOT / 'modpack/tests/driving', Path(__file__).parent / 'simulator')


def check(blood, package):
    subprocess.run([blood, 'check', '--offline', '--all-errors'], cwd=package, timeout=60, check=True)


def catalog():
    """No second test registry. The batch adapter binds discovered names at link time."""
    header = ROOT / 'build/driving_cases.inc'
    key = hashlib.sha256(Path(__file__).read_bytes())
    key.update(build.blood_driver.VERSION.encode())
    for path in sorted(HOST.glob('*.blood')):
        key.update(path.name.encode())
        key.update(path.read_bytes())
    stamp = '// ' + key.hexdigest() + '\n'
    if header.exists() and header.read_text().startswith(stamp):
        return
    blood = build.blood_driver.executable()
    check(blood, HOST)

    def names(*args):
        data = subprocess.check_output([blood, 'test', '--offline', '--list', '--json', *args], cwd=HOST, timeout=60)
        choices = json.loads(data)['choices']
        result = {c['name'] for c in choices}
        if not result or len(result) != len(choices) or not all(re.fullmatch('[a-z][a-z0-9-]*', n) for n in result):
            raise ValueError(f'Expected unique Blood test slugs: {choices}')
        return result

    decisions = names('--tag', 'decision')
    drives = names('--tag', 'drive')
    hard = names('--tag', 'hard')  # only on request
    if len(decisions) + len(drives) + len(hard) != len(names()) or decisions | drives | hard != names():
        raise ValueError('Every driving_host test must have exactly one of @tag("decision"), "drive" or "hard"')
    declarations, rows = [], []
    for name in sorted(decisions) + sorted(drives) + sorted(hard):
        symbol = 'lab_case_' + name.replace('-', '_')
        count = 128 if name in decisions else 0 if name in hard else 24 if name == 'journey' else 8
        declarations.append(f'extern "C" void {symbol}(unsigned);')
        rows.append(f'    {{"property-{name}", {symbol}, {count}}},')
    header.parent.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=header.parent) as tmp:
        out = Path(tmp) / header.name
        out.write_text(stamp + '\n'.join([*declarations, 'constexpr Case catalog[] = {', *rows, '};', '']))
        out.replace(header)


def host_env():
    """Prefer an explicitly configured Clang. Otherwise use this checkout's LLVM-MinGW."""
    env = dict(os.environ, BLOOD_NO_VERDICT_CACHE='1')  # the child executable is outside Blood's source graph
    if env.get('BLOOD_CC'):
        return env
    clang = build.TC / 'x86_64-w64-mingw32-clang.exe'
    source = ROOT / 'tools/blood_mingw.c'
    key = hashlib.sha256(source.read_bytes())
    key.update(f'{clang}:{clang.stat().st_mtime_ns}'.encode())
    exe = ROOT / 'build' / ('blood-cc-' + key.hexdigest()[:16] + '.exe')
    if not exe.exists():
        exe.parent.mkdir(exist_ok=True)
        subprocess.run([clang, '-municode', '-O2', f'-DCLANG_PATH=L"{clang.as_posix()}"', source, '-o', exe], check=True)
    env['BLOOD_CC'] = str(exe)
    return env


def planner_tests(*args):
    blood = build.blood_driver.executable()
    check(blood, HOST)
    subprocess.run([blood, 'test', '--engine', 'native', '--offline', *args], cwd=HOST, env=host_env(), check=True)


def survey(exe, case, seed, trials):
    """Run every world, also after a failure, and count what goes wrong where."""
    raw = subprocess.run([exe, '--survey', 'property-' + case, str(seed), str(trials)], capture_output=True, text=True)
    rows = [json.loads(line) for line in raw.stdout.splitlines()]
    if raw.returncode or not rows or rows.pop() != dict(case='property-' + case, seed=seed, trials=trials) \
            or [r['seed'] for r in rows] != list(range(seed, seed + trials)):
        raise ValueError(f'No complete survey of {case!r}: {raw.stderr[-300:]}')
    failed = [r for r in rows if r['assertion']]
    unfair, bumped = (sum(k in r['inputs'] for r in rows) for k in ('unfair', 'bumped'))
    print(f'{case}: {len(failed)} of {trials} worlds failed ({100 * len(failed) / trials:.1f}%)'
          + (f', {unfair} left out because the reference driver failed too' if unfair else '')
          + (f', {bumped} left out because a car ran into ours while it stood still' if bumped else ''))
    keys = sorted({k for r in rows for k, v in r['inputs'].items()} - {'ms', 'gap-mm', 'unfair', 'bumped', 'hit', 'speed-cm'})
    for key in keys:
        values = sorted({r['inputs'][key] for r in rows if key in r['inputs']})
        if 1 < len(values) <= 7:
            rates = []
            for value in values:
                part = [r for r in rows if r['inputs'].get(key) == value]
                rates.append(f"{value}: {sum(bool(r['assertion']) for r in part)}/{len(part)}")
            print(f'  {key:9}', '  '.join(rates))
    for r in failed:
        i = r['inputs']
        what = ('scenery', 'car ahead', 'cross traffic')[i['hit']] if r['assertion'] == 'no-contact' and 'hit' in i else ''
        print(f"  seed {r['seed']}: {r['assertion']} {what} at {i.get('ms', 0) / 1000:.1f} s, "
              + ', '.join(f'{k} {i[k]}' for k in ('gap-mm', 'speed-cm', 'level') if k in i))
    return rows
