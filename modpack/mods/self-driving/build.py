"""Build the Windows x86 ASI and player ZIP. No game or modpack required."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import zipfile

ROOT = Path(__file__).resolve().parent
OUT = ROOT / 'build'
VERSION = '0.1.0-alpha.3'
TARGET = 'i686-pc-windows-gnullvm'


def build_planner():
    cargo = shutil.which('cargo') or Path.home() / '.cargo/bin/cargo.exe'
    if not Path(cargo).is_file():
        raise SystemExit('Install Rust from https://rustup.rs')
    subprocess.run([cargo, 'rustc', '--release', '--locked', '--features', 'plugin', '--crate-type', 'staticlib', '--target', TARGET,
                    '--target-dir', OUT / 'rust'], cwd=ROOT, check=True)
    return OUT / 'rust' / TARGET / 'release/libself_driving.a'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--package', action='store_true')
    args = parser.parse_args()
    os.chdir(ROOT)
    bin_dir = Path(os.environ.get('LLVM_MINGW', ROOT / 'toolchain/llvm-mingw')) / 'bin'
    cpp = (bin_dir / 'i686-w64-mingw32-clang++.exe').resolve()
    if not cpp.is_file():
        parser.error('Set LLVM_MINGW to the llvm-mingw directory containing bin/')
    OUT.mkdir(exist_ok=True)
    target = json.loads(Path('mod.json').read_text())['build']
    sources = [p for pattern in target['sources'] for p in sorted(Path('.').glob(pattern))]
    flags = ['-std=c++20', '-O2', '-march=i686', '-msse2', '-mfpmath=sse', '-fno-strict-aliasing',
             '-DNOMINMAX', '-DWIN32_LEAN_AND_MEAN', '-D_WIN32_WINNT=0x0601', '-D_CRT_SECURE_NO_WARNINGS',
             '-Wall', '-Wextra', '-Wno-missing-field-initializers', '-Werror',
             *['-I' + d for d in target['includes']]]

    def compile_one(source):
        obj = OUT / 'obj' / source.with_suffix('.o')
        obj.parent.mkdir(exist_ok=True, parents=True)
        subprocess.run([cpp, *flags, '-c', source, '-o', obj], check=True)
        return obj

    with ThreadPoolExecutor(max_workers=min(12, os.cpu_count() or 1)) as workers:
        planner = workers.submit(build_planner)
        units = list(workers.map(compile_one, sources))
    asi = OUT / 'SelfDriving.asi'
    subprocess.run([cpp, '-static', '-s', '-Wl,--no-insert-timestamp,--gc-sections', '-shared', *units,
                    planner.result(), *target['libs'], '-o', asi], check=True)
    print(asi.relative_to(ROOT), flush=True)
    if args.package:
        dist = ROOT / 'dist'
        dist.mkdir(exist_ok=True)
        archive = dist / f'SelfDriving-{VERSION}-SA-1.0-US.zip'
        # Only the freshly linked plugin, configuration and notices. Never walk a game directory.
        with zipfile.ZipFile(archive, 'w', compression=zipfile.ZIP_DEFLATED) as z:
            z.write(asi, 'scripts/SelfDriving.asi')
            z.write('SelfDriving.ini', 'scripts/SelfDriving.ini')
            for name in ['README.md', 'COMPATIBILITY.md', 'LICENSE', 'CHANGELOG.md']:
                z.write(name, 'SelfDriving/' + name)
        checksum = hashlib.sha256(archive.read_bytes()).hexdigest()
        archive.with_suffix('.zip.sha256').write_text(f'{checksum}  {archive.name}\n', encoding='ascii')
        print(archive.relative_to(ROOT))


if __name__ == '__main__':
    main()
