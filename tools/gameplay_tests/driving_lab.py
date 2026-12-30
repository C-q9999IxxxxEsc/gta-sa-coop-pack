"""Count what goes wrong in generated drives. The worlds are in modpack/tests/driving/src."""
import json
import subprocess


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
