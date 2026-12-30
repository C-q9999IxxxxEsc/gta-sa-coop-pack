"""Build the self-driving mod's Rust code: for the mod, and as part of the offline programs around it."""
import os
from pathlib import Path
import shutil
import subprocess

ROOT = Path(__file__).resolve().parents[1]
MOD = ROOT / 'modpack/mods/self-driving'
LAB = ROOT / 'modpack/tests/driving'
RIDES = ROOT / 'tools/gameplay_tests/simulator'
TARGET = 'i686-pc-windows-gnullvm'
OUT = ROOT / 'build/rust'
LINKER = None  # llvm-mingw's clang, set by build.py


def cargo(command, crate, *args):
    exe = shutil.which('cargo') or Path.home() / '.cargo/bin/cargo.exe'
    if not Path(exe).is_file():
        raise RuntimeError('Self-driving needs Rust. Install it from https://rustup.rs')
    # From the mod, so that rustup picks the version in its rust-toolchain.toml.
    subprocess.run([exe, command, '--quiet', '--release', '--locked', '--manifest-path', crate / 'Cargo.toml',
                    '--target', TARGET, '--target-dir', OUT, *args], cwd=MOD, check=True,
                   env={**os.environ, 'CARGO_TARGET_I686_PC_WINDOWS_GNULLVM_LINKER': str(LINKER)})


def library():
    """The planner for C++ to link."""
    cargo('rustc', MOD, '--features', 'plugin', '--crate-type', 'staticlib')
    return OUT / TARGET / 'release/libself_driving.a'


def program(crate):
    cargo('build', crate)
    return OUT / TARGET / 'release' / {LAB: 'lab.exe', RIDES: 'rides.exe'}[crate]


def test(crate):
    cargo('test', crate)


def needed(sources):
    """Whether any of these C++ files calls the planner."""
    return any((ROOT / s) == MOD / 'src/driving/planner_driver.cpp' for s in sources)
