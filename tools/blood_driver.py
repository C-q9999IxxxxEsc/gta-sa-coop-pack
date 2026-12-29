"""Offline Blood builds for the freestanding i686 planner and test packages."""
import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import urllib.request
import zipfile

ROOT = Path(__file__).resolve().parents[1]
MOD = ROOT / 'modpack/mods/self-driving'
PACKAGE = MOD / 'blood'
SDK = ROOT / 'build/blood'
VERSION = '0.0.26'
SHA256 = '99ce754484151e748bb0a02d67c5e2889c25ba56f1b1a805a28bc4d96d3f3cbb'


def install():
    """Explicit, local install. Building the mod never downloads or updates tools."""
    if (SDK / 'bin/blood.exe').exists():
        return
    name = f'blood-{VERSION}-windows-x86_64.zip'
    SDK.parent.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=SDK.parent) as tmp:
        archive = Path(tmp) / name
        urllib.request.urlretrieve(f'https://github.com/anomalyco/blood/releases/download/v{VERSION}/{name}', archive)
        with archive.open('rb') as f:
            if hashlib.file_digest(f, 'sha256').hexdigest() != SHA256:
                raise RuntimeError('Blood SDK checksum mismatch')
        with zipfile.ZipFile(archive) as z:
            z.extractall(Path(tmp) / 'sdk')
        (Path(tmp) / 'sdk').rename(SDK)


def executable():
    blood = os.environ.get('BLOOD') or (SDK / 'bin/blood.exe')
    if not Path(blood).is_file():
        blood = shutil.which('blood')
    if not blood or not subprocess.check_output([blood, '--version'], text=True).startswith(f'blood {VERSION} '):
        raise RuntimeError(f'Self-driving needs Blood {VERSION}. Run python tools/blood_driver.py')
    return Path(blood).resolve()


def lab_ir(text):
    # 0.0.26 wraps exports that call foreign services in arena/TLS bookkeeping,
    # even with only stack storage. Drop just the known entry/exit blocks of
    # void lab exports. Keep argument checks, body and traps. native_ir below
    # still rejects any remaining runtime dependency (including real allocation).
    def unwrap(match):
        block = match[0]
        if '@__blood_export_enter' not in block:
            return block
        start = block.index('  %xframe = alloca')
        body = block.index('cs_sv_done:\n') + len('cs_sv_done:\n')
        end = block.index('  %base_out = load ptr, ptr %base_ptr')
        if not (start < body < end and '@__blood_export_leave' in block[end:] and
                block.endswith('cs_rs_done_n:\n  ret void\n}')):
            raise ValueError('Unexpected Blood lab export wrapper')
        return block[:start] + block[body:end] + '  ret void\n}'
    return re.sub(r'^define ccc void @lab_\w+\(.*?^}', unwrap, text, flags=re.M | re.S)


def native_ir(text):
    # Blood has no i686 backend. Its wasm32 C ABI has matching 32-bit pointers,
    # slice counts and flat f32/u32 records. Never link the wasm runtime, pass
    # structs by value, or use heap/thread services. Keep the generated checks.
    if 'target triple = "wasm32-unknown-unknown"' not in text:
        raise ValueError('Expected Blood wasm32 LLVM IR')
    if re.search(r'call .*@(?:__blood_(?:export|arena)|llvm\.wasm\.|malloc\b|free\b)', text):
        raise ValueError('Driver must not require the wasm or Blood runtime')
    text = re.sub(r'^(?:target (?:triple|datalayout)|@llvm.used) = .*$', '', text, flags=re.M)
    text = re.sub(r' "(?:target-cpu|target-features|wasm-export-name)"="[^"]*"', '', text)
    # Invalid FFI or slice access must still fail closed, not become unchecked UB.
    return re.sub(r'^declare hidden (void @__blood_trap_\w+\([^)]*\).*noreturn.*)$',
                  r'define internal \1 { call void @llvm.trap() unreachable }', text, flags=re.M)


def objects(sources, compiler):
    consumers = {'planner_runtime.cpp', 'driving_arbiter.cpp', 'trajectory_rollout.cpp',
                 'trajectory_planning.cpp', 'plan_follower.cpp', 'world_prediction.cpp'}
    if not any((ROOT / s).parent == MOD and Path(s).name in consumers for s in sources):
        return []
    return compile_package(PACKAGE, 'driver', compiler)


def compile_package(package, name, compiler):
    """Independent, offline caches: editing a test must not rebuild the shipped planner."""
    key = hashlib.sha256(Path(__file__).read_bytes())
    for path in sorted(package.glob('*.blood')):
        # These packages use Blood's default test batch, excluded by `build`.
        if path.name.endswith(('_tests.blood', '_spec.blood')) or path.name == 'tests.blood':
            continue
        key.update(path.name.encode())
        key.update(path.read_bytes())
    compiler = Path(compiler)
    for tool in sorted([compiler, *compiler.parent.glob('clang-*.exe'), compiler.with_name('libclang-cpp.dll')]):
        if tool.exists():
            info = tool.stat()
            key.update(f'{tool}:{info.st_size}:{info.st_mtime_ns}'.encode())
    dest = ROOT / 'build' / name / key.hexdigest()[:20]
    if dest.exists():
        return sorted(dest.glob('*.o'))
    blood = executable()
    dest.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=dest.parent) as tmp:
        ir = Path(tmp) / 'ir'
        subprocess.run([blood, 'build', name, '--emit', 'cdylib', '--emit-ir', '--target',
                        'wasm32-unknown-unknown', '--offline', '-o', ir,
                        # Sharing a store with `check` and `test` makes 0.0.26 restage everything (2.2 s, not 0.7).
                        '--db', dest.parent / 'store'], cwd=package, check=True)
        output = Path(tmp) / 'objects'
        output.mkdir()
        shards = sorted(ir.glob('*-shard_[0-9]*.ll'))
        if not shards:
            raise RuntimeError('No Blood application shards')
        for shard in shards:
            text = shard.read_text()
            shard.write_text(native_ir(lab_ir(text) if name == 'lab' else text), encoding='utf-8')
            subprocess.run([compiler, '-O3', '-msse2', '-Wno-override-module', '-c', shard,
                            '-o', output / (shard.stem + '.o')], check=True)
        if not dest.exists():
            output.rename(dest)
    return sorted(dest.glob('*.o'))


if __name__ == '__main__':
    install()
