"""Cross-check live RandomEvents.asi runs against RandomEvents.log and the probe's result."""


def verify(artifacts, result, rows):
    log_path = artifacts / "RandomEvents.log"
    if not log_path.is_file():
        raise ValueError("missing RandomEvents.log")
    log = log_path.read_text(encoding="utf-8", errors="replace")
    if "RandomEvents.asi: enabled=1" not in log:
        raise ValueError("RandomEvents.asi did not load its configuration")

    if result["verdict"] != "PASS":
        return

    if " spawned: " not in log or " ended: outcome 1," not in log:
        raise ValueError("missing spawn or Helped ending in RandomEvents.log")
    if result.get("last_outcome") != 1 or result.get("last_reward", 0) <= 0 or result.get("money_delta", 0) <= 0:
        raise ValueError("no paid Helped ending")
    if result["scenario"] == "random-events/thief-return":
        # the "?" must never be a contact point (type 5): coop takes those for story mission starts
        if result.get("question_sprite") != 37 or result.get("question_type") != 4:
            raise ValueError("the waiting event's blip is not a question-mark coordinate blip")
