"""Cross-check live Gasoline.asi gameplay runs against Gasoline.log and timeline evidence."""


def verify(artifacts, result, rows):
    log_path = artifacts / "Gasoline.log"
    if not log_path.is_file():
        raise ValueError("missing Gasoline.log")
    log = log_path.read_text(encoding="utf-8", errors="replace")
    if "Connected to co-op vehicle fuel API v1." not in log:
        raise ValueError("Gasoline.asi did not bind to co-op vehicle fuel API v1")

    if result["verdict"] != "PASS":
        return

    scenario = result["scenario"]
    if scenario == "gasoline/fuel-drain-and-stall":
        if result.get("engine_off_calls", 0) < 1 or result.get("final_fuel", 999) >= 55:
            raise ValueError("missing native engine stall on empty tank")
        if "stall handle=" not in log:
            raise ValueError("missing stall entry in Gasoline.log")
    elif scenario == "gasoline/station-refuel":
        if (result.get("engine_on_calls", 0) < 1 or result.get("final_fuel", 0) != 1000
                or result.get("money_delta", 0) >= 0):
            raise ValueError("incomplete station refuel, restart, or money charge")
        if "refuel complete" not in log:
            raise ValueError("missing refuel complete entry in Gasoline.log")
    elif scenario == "gasoline/canister-buy-and-refuel":
        if (result.get("engine_on_calls", 0) < 1 or result.get("final_fuel", 0) != 1000
                or result.get("money_delta", 0) != -150):
            raise ValueError("incomplete canister buy or refuel evidence")
        if "canister bought" not in log or "canister refuel" not in log:
            raise ValueError("missing canister log entries in Gasoline.log")
