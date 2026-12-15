"""Verify DevHotReload's acknowledgement and the exact shadow DLL before triggering."""
from hashlib import sha256
import re
import time


def generations(text, pid, plugin):
    marker = rf"\[PID {pid}\] \[Host\] (?:RE)?LOADED {re.escape(plugin)} \(#(\d+)\)$"
    return [int(n) for n in re.findall(marker, text, re.MULTILINE)]


def confirm(directory, text, pid, plugin, expected, digest):
    """Only a successful *new* generation in this PID can authorize a run."""
    for line in text.splitlines():
        if f"[PID {pid}] [Host]" in line and any(error in line for error in (
                "FAILED", "NOT HOT-RELOADABLE", "ABI MISMATCH", "UNLOADED", "session ended")):
            raise ValueError(line)
    loaded = generations(text, pid, plugin)
    if not loaded:
        return None
    if loaded != [expected]:
        raise ValueError(f"expected generation {expected}, saw {loaded}")
    shadows = list((directory / ".shadow").glob(f"pid_{pid}_*/{plugin}.*.dll"))
    if len(shadows) != 1:
        raise ValueError(f"expected one loaded shadow for {plugin}, found {len(shadows)}")
    if sha256(shadows[0].read_bytes()).hexdigest() != digest:
        raise ValueError("loaded shadow hash differs from requested binary")
    return shadows[0].name


def deploy(game, mod, plugin, pid, report, deadline):
    import dev
    from modpack import sha

    directory = game / "scripts/hotreload"
    log = directory / "DevHotReload.log"
    target = directory / f"{plugin}.asi"
    if (game / "scripts" / target.name).exists():
        raise ValueError(f"static {plugin} is present alongside hot reload")
    digest = sha(mod)
    report["sha256"][target.relative_to(game).as_posix()] = digest

    def read():
        return log.read_text(encoding="utf-8", errors="replace") if log.exists() else ""

    before = read()
    previous = generations(before, pid, plugin)
    expected = previous[-1] + 1 if previous else 1
    report.update(step="reload", expected=f"{plugin} generation {expected} with matching shadow hash")
    # Copy even an unchanged binary. A real Shutdown/Init cycle clears dispatch
    # samples, reservations and cooldowns, including after a gameplay failure.
    dev.atomic_copy(mod, target)
    limit = min(deadline, time.monotonic() + 5)

    def verify():
        text = read()
        if not text.startswith(before):
            raise ValueError("reload log replaced during run")
        return confirm(directory, text[len(before):], pid, plugin, expected, digest)

    while time.monotonic() < limit:
        shadow = verify()
        if shadow:
            report.update(generation=expected, shadow=shadow)
            return verify
        time.sleep(.025)
    raise ValueError(f"no successful acknowledgement of {plugin} generation {expected}")
