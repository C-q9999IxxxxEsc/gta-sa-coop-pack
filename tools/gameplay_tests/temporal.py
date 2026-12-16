"""Assertions over ordered probe events. Missing evidence is distinct from observed misbehavior."""


class Violation(ValueError):
    def __init__(self, row, name, expected, actual):
        self.details = dict(assertion=name, elapsed_ms=row["elapsed_ms"], event=row["event"], tick=row.get("tick"),
                            expected=expected, actual=actual)
        super().__init__(f"{name} at {row['elapsed_ms']} ms: expected {expected}, observed {actual}")


def expect(row, name, expected, actual):
    if expected != actual:
        raise Violation(row, name, expected, actual)


def exactly_once(rows, event):
    matches = [r for r in rows if r["event"] == event]
    if len(matches) != 1:
        raise ValueError(f"expected exactly one '{event}' event, found {len(matches)}")
    return matches[0]


def stable(rows, **fields):
    for row in rows:
        for field, value in fields.items():
            if row[field] != value:
                raise ValueError(f"{field} changed at {row['elapsed_ms']} ms: expected {value}, got {row[field]}")


def monotonic(rows, *fields):
    for before, after in zip(rows, rows[1:]):
        for field in fields:
            if after[field] < before[field]:
                raise ValueError(f"{field} went backwards at {after['elapsed_ms']} ms")


def expect_rate(row, name, actual, *, initial, per_second, elapsed_ms, cap):
    """Whole units, allowing float accumulation to round down on an exact boundary."""
    whole, remainder = divmod(per_second * elapsed_ms, 1000)
    expected = min(cap, initial + whole)
    if elapsed_ms and not remainder and initial + whole <= cap and actual == expected - 1:
        return
    expect(row, name, expected, actual)


def in_order(rows, milestones):
    """Match distinct observations, including transitions in the same frame."""
    remaining = iter(rows)
    for label, matches in milestones:
        if not any(matches(row) for row in remaining):
            raise ValueError(f"missing or out-of-order {label} evidence")


def ticks_after(start, observations, *, max_delta_ms):
    """Yield (observation, simulated elapsed ms) from the input clock, including the first tick."""
    previous = start
    elapsed = 0
    for row in observations:
        if row["tick"] != previous["tick"] + 1 or row["tick_ms"] < previous["tick_ms"]:
            raise ValueError(f"missing or out-of-order observation at tick {row['tick']}")
        elapsed += min(row["tick_ms"] - previous["tick_ms"], max_delta_ms)
        yield row, elapsed
        previous = row
