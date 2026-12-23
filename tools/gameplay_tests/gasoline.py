"""Check Gasoline's default gameplay contract against native state and recorded inputs."""
import struct

from . import capture as flight
from .temporal import exactly_once, expect, expect_rate, in_order, monotonic, stable, ticks_after


DRAIN = "gasoline/fuel-drain-and-stall"
STATION = "gasoline/station-refuel"
CAN = "gasoline/canister-buy-and-refuel"
SEEDS = {DRAIN: ("seed low fuel", 57), STATION: ("seed stalled empty", 30),
         CAN: ("seed stalled and hold canister", 30)}
KINDS = {DRAIN: 1, STATION: 2, CAN: 3}
# FuelFlight.h: world and clock in Frame, driver handle and net ID in
# Vehicle, skip the rest of the two vehicles, then read the input markers.
SAMPLE = struct.Struct("<I4xI48xiH106xIiiBB2x")


def capture(path, result, rows, *, require_complete=True):
    info, identity, payload = flight.read(path, result["run_id"], b"GASFLT01")
    handle, kind, prefix, recorded = identity
    if (kind != KINDS[result["scenario"]] or prefix or recorded != rows[-1]["tick"]
            or handle != rows[-1]["veh_handle"] or len(payload) != SAMPLE.size * info["ticks"]):
        raise ValueError("stale or unrelated fuel capture")
    if info["truncated"]:
        if require_complete:
            raise ValueError(f"{path.name}: truncated fuel capture")
        return info
    if recorded != info["ticks"]:
        raise ValueError("missing fuel capture ticks")
    samples = list(SAMPLE.iter_unpack(payload))
    for i, sample in enumerate(samples, 1):
        if sample[0] != result["world"] or sample[4] != i:
            raise ValueError(f"unrelated fuel frame at tick {i}")
    for row in rows:
        if row["event"] not in ("fuel state", "seed applied", "buy applied"):
            continue
        if not 1 <= row["tick"] <= recorded:
            raise ValueError("fuel event outside capture")
        _, clock, driver, net, index, target, seed, buy, held = samples[row["tick"] - 1]
        if (clock != row["tick_ms"] or held != row["hold"]
                or (row["event"] == "seed applied" and (target, seed) != (handle, row["seed_fuel"]))
                or (row["event"] == "buy applied" and not buy)):
            raise ValueError(f"fuel inputs disagree at tick {row['tick']}")
        if row["event"] == "fuel state" and row["veh_handle"] >= 0:
            if (driver, net) != (handle, row["net_id"]):
                raise ValueError(f"fuel vehicle disagrees at tick {index}")
    if require_complete:
        meta = flight.validate("gasoline", path)
        if (meta["world"] != result["world"] or meta["scenario"] != KINDS[result["scenario"]]
                or meta["handle"] != handle or meta["ticks"] != info["ticks"] or meta["prefix"] != 0):
            raise ValueError(f"{path.name}: validator metadata disagrees with timeline")
        info["metadata"] = meta
    return info


def check_purchase(rows, start_money):
    buy = exactly_once(rows, "pulse buy canister")
    applied = exactly_once(rows, "buy applied")
    payment = exactly_once(rows, "charge money")
    stable([buy, applied, payment], veh_handle=-1, driver_handle=-1, canister=0)
    stable([applied, payment], tick=buy["tick"] + 1)
    in_order(rows, (
        ("on-foot buy", lambda r: r is buy),
        ("buy input", lambda r: r is applied),
        ("purchase payment", lambda r: r is payment),
        ("inventory gain", lambda r: r["event"] == "fuel state" and r["canister"] == 1
         and r["veh_handle"] == -1 and r["tick"] == payment["tick"]),
        ("enter car", lambda r: r["event"] == "fuel state" and r["veh_handle"] >= 0 and r["canister"] == 1),
    ))
    expect(payment, "canister-price", -150, payment["money"] - start_money)


def check_balance(rows):
    """Reconcile every debit with GTA's balance, independently of the plugin's return code."""
    initial = previous = rows[0]["money"]
    for row in rows:
        balance = row["money"]
        if (balance != previous) != (row["event"] == "charge money"):
            raise ValueError("charge event and native balance change disagree")
        if balance < 0 or row["money_delta"] != balance - initial:
            raise ValueError("inconsistent native balance and charge total")
        previous = balance
    return initial


def check_station(row, elapsed, initial, payments):
    expect_rate(row, "station-fill-rate", row["fuel"], initial=30, per_second=60, elapsed_ms=elapsed, cap=1000)
    seconds, extra = divmod(elapsed, 1000)
    partial = row["fuel"] == 1000 and extra >= 250
    total = seconds * 20 + ((extra * 20 + 500) // 1000 if partial else 0)
    expect(row, "station-price", -total, row["money"] - initial)
    expect(row, "station-charge-count", seconds + int(partial), payments)
    expect(row, "station-filling", int(row["fuel"] < 1000), row["refueling"])


def check_inputs(rows, scenario):
    label, seed = SEEDS[scenario]
    request = exactly_once(rows, label)
    applied = exactly_once(rows, "seed applied")
    handle = request["veh_handle"]
    if handle < 0:
        raise ValueError("wrong seed or vehicle")
    stable([request, applied], seed_handle=handle, seed_fuel=seed, engine_on=int(scenario == DRAIN),
           canister=int(scenario == CAN), hold=int(scenario == CAN))
    direction = "engine off" if scenario == DRAIN else "engine on"
    engine = exactly_once(rows, direction)
    in_order(rows, (
        ("tracked vehicle", lambda r: r["event"] == "fuel state" and r["veh_handle"] == handle),
        ("seed request", lambda r: r is request),
        ("seed input", lambda r: r is applied),
        ("seeded state", lambda r: r["event"] == "fuel state" and r["tick"] == applied["tick"]),
        ("engine transition", lambda r: r is engine and r["engine_target"] == handle),
        ("engine confirmation", lambda r: r["event"] == "fuel state" and r["tick"] == engine["tick"]),
    ))
    if applied["tick"] != request["tick"] + 1:
        raise ValueError("invalid seed baseline")
    return request, applied, engine


def check_identity(rows, handle):
    # Bind the actual driver, telemetry and log to one fixture, allowing an
    # initially local car to acquire its first network ID.
    first = next(r for r in rows if r["event"] == "fuel state" and r["veh_handle"] >= 0)
    driving = rows[rows.index(first):]
    stable(driving, veh_handle=handle, driver_handle=handle, model=445, reported_handle=handle)
    net = 0
    for r in driving:
        if net and r["net_id"] != net:
            raise ValueError("vehicle network identity changed")
        net = r["net_id"]
        if r["event"] == "fuel state" and r["reported_net_id"] != net:
            raise ValueError("wrong telemetry vehicle")

    return first


def check_progress(rows, scenario, initial, request, applied, engine):
    # State callbacks close a tick. Engine and money callbacks precede them
    # and still carry the previous fuel reading.
    states = [r for r in rows[rows.index(applied):] if r["event"] == "fuel state"]
    if scenario == STATION:
        monotonic(states, "fuel")
    payments = [r for r in rows if r["event"] == "charge money"]
    if scenario == STATION and any(r["tick"] <= request["tick"] for r in payments):
        raise ValueError("station charged before seed")
    previous_fuel = applied["seed_fuel"]
    transition = None
    for r, ms in ticks_after(request, states, max_delta_ms=250):
        fuel = r["fuel"]
        if scenario != DRAIN:
            expect(r, "stopped-for-refill", 1, r["stopped"])
        if scenario == DRAIN:
            expect(r, "idle-drain", max(54, 57 - ms // 2000), fuel)
        elif scenario == STATION:
            check_station(r, ms, initial, sum(p["tick"] <= r["tick"] for p in payments))
        else:
            expect(r, "canister-hold", 1, r["hold"])
            expect(r, "canister-refill", 30 if ms < 2000 else 1000, fuel)
        expect(r, "canister-inventory", int(scenario == CAN and ms < 2000), r["canister"])
        if scenario != STATION:
            expect(r, "unexpected-refueling", 0, r["refueling"])
        expect(r, "engine-threshold", int(fuel >= 55), r["engine_on"])
        expect(r, "stall-threshold", int(fuel < 55), r["stalled"])
        if (previous_fuel < 55) != (fuel < 55):
            transition = r
        previous_fuel = fuel

    if not transition or transition["tick"] != engine["tick"] or engine["engine_on"] != transition["engine_on"]:
        raise ValueError("engine command and observed threshold crossing disagree")
    final = rows[-1]
    for key in ("tick", "fuel", "stalled", "engine_on", "refueling", "canister", "money", "reported_net_id"):
        if final[key] != states[-1][key]:
            raise ValueError(f"unconfirmed final {key}")
    expect(final, "final-fuel", 54 if scenario == DRAIN else 1000, final["fuel"])
    return transition


def check_log(log, scenario, initial, first, transition):
    handle = first["veh_handle"]
    init = f"init handle={handle} netId={first['net_id']} model=445 sub=0 fuel={first['fuel']} garage="
    events = [init]
    if scenario == DRAIN:
        events.append(f"stall handle={handle} netId={transition['net_id']} sub=0 fuel=54")
    elif scenario == STATION:
        events.extend([f"restart handle={handle} fuel={transition['fuel']} (station)",
                       f"refuel complete handle={handle} fuel=1000"])
    else:
        events.insert(0, f"canister bought price=150 money={initial}")
        events.append(f"canister refuel handle={handle} fuel=1000")
    observed = []
    for line in log:
        if line.startswith(("init ", "stall ", "restart ", "refuel ", "canister ")):
            observed.append(init if line in (init + "0", init + "1") else line)
    if observed != events:
        raise ValueError("vehicle or fuel transitions disagree with Gasoline.log")


def verify(artifacts, result, rows):
    log = (artifacts / "Gasoline.log").read_text(encoding="utf-8", errors="replace").splitlines()
    if "Connected to co-op vehicle fuel API v1." not in log:
        raise ValueError("Gasoline.asi did not bind to co-op vehicle fuel API v1")
    scenario = result["scenario"]
    if scenario not in SEEDS:
        raise ValueError("missing Gasoline scenario contract")
    run = rows[1:-1] if rows[0]["step"] == "ready" else rows[:-1]
    if any(r["event"] == "seed applied" for r in run):
        result["capture"] = capture(artifacts / "fuel.gfl", result, run, require_complete=result["verdict"] == "PASS")
    if result["verdict"] != "PASS":
        return
    monotonic(run, "elapsed_ms", "game_ms", "tick", "tick_ms")
    for before, after in zip(run, run[1:]):
        if before["tick"] == after["tick"] and before["tick_ms"] != after["tick_ms"]:
            raise ValueError("conflicting input clock within tick")
    initial = check_balance(run)
    if scenario == CAN:
        check_purchase(run, initial)
    elif scenario == DRAIN and any(r["event"] == "charge money" for r in run):
        raise ValueError("unexpected payment during drain")
    request, applied, engine = check_inputs(run, scenario)
    first = check_identity(run, request["veh_handle"])
    transition = check_progress(run, scenario, initial, request, applied, engine)
    check_log(log, scenario, initial, first, transition)
    for key, event, count in (("engine_on_calls", "engine on", int(scenario != DRAIN)),
                              ("engine_off_calls", "engine off", int(scenario == DRAIN))):
        observed = 0
        for r in run:
            observed += int(r["event"] == event)
            if r[key] != observed:
                raise ValueError(f"conflicting {event} counter at tick {r['tick']}")
        if observed != count:
            raise ValueError(f"unexpected {event} count")
    if result["final_fuel"] != run[-1]["fuel"]:
        raise ValueError("summary fuel disagrees with final observation")
    for key in ("engine_on_calls", "engine_off_calls", "money_delta", "final_fuel"):
        if result[key] != run[-1][key] or result[key] != rows[-1][key]:
            raise ValueError(f"conflicting {key} summary")
