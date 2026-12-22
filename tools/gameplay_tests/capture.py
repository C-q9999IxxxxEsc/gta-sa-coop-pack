"""Validate the common Trace.h envelope before publishing a replay link."""
import hashlib
import json
import struct
import subprocess


HEADER = struct.Struct("<8s32s4i2I")


def checksum(data):
    value = 2166136261
    for byte in data:
        value = ((value ^ byte) * 16777619) & 0xFFFFFFFF
    return value


def read(path, run, magic):
    if not HEADER.size + 4 <= path.stat().st_size <= 64 * 1024 * 1024:
        raise ValueError(f"incomplete or oversized capture: {path.name}")
    data = path.read_bytes()
    tag, source, *identity, truncated, count = HEADER.unpack_from(data)
    if tag != magic or source != run.encode("ascii") or not 1 <= count <= 4096:
        raise ValueError(f"stale or unrelated capture: {path.name}")
    if checksum(memoryview(data)[:-4]) != struct.unpack_from("<I", data, len(data) - 4)[0]:
        raise ValueError(f"capture checksum mismatch: {path.name}")
    info = dict(file=path.name, ticks=count, truncated=bool(truncated), sha256=hashlib.sha256(data).hexdigest())
    return info, identity, memoryview(data)[HEADER.size:-4]


def validate(suite_name, path, *, role=None):
    """Run the native replay adapter's validation-only mode without decision code."""
    from . import native

    label = f"{role}/{path.name}" if role else path.name
    catalog = native.suites()
    exe = native.binary(suite_name, catalog[suite_name], replay=True)
    proc = subprocess.run([exe, "--validate", path], capture_output=True, text=True, timeout=30)
    if proc.returncode != 0:
        reason = (proc.stderr or proc.stdout).strip().splitlines()
        detail = reason[-1] if reason else f"exit {proc.returncode}"
        raise ValueError(f"{label}: {detail}")
    try:
        meta = json.loads(proc.stdout)
    except json.JSONDecodeError as exc:
        raise ValueError(f"{label}: invalid validator metadata: {exc}") from exc
    if not isinstance(meta, dict):
        raise ValueError(f"{label}: validator did not emit a JSON object")
    return meta
