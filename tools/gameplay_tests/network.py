"""One guest, one private loopback server. Apply a single one-way fault after the fixture barrier."""
from contextlib import contextmanager
import heapq
import json
import random
import select
import socket
import threading
import time


SCHEMA_VERSION = 2
PROFILES = {
    "delay": {"delay_ms": 150},
    "jitter": {"delay_ms": 100, "jitter_ms": 60},
    "loss": {"drop_probability": .05},
    "reorder": {"hold_probability": .1, "hold_ms": 120},
    "cut": {"cut_ms": 1000},
}
DIRECTIONS = ("to-guest", "from-guest")
META_KEYS = frozenset({"packet", "recv_ns", "ms", "direction", "size", "delay_ms", "sent_ns", "sent_ms", "pending"})


def _action_label(delay):
    if delay < 0:
        return "drop"
    if delay == 0:
        return "forward"
    return f"delay {delay} ms"


def expected_delay_ms(profile, rng, elapsed_ns):
    """Negative means drop. Consume random draws only in the affected direction."""
    if "cut_ms" in profile:
        return -1 if elapsed_ns < profile["cut_ms"] * 1_000_000 else 0
    if "drop_probability" in profile:
        return -1 if rng.random() < profile["drop_probability"] else 0
    if "hold_probability" in profile:
        return profile["hold_ms"] if rng.random() < profile["hold_probability"] else 0
    jitter = profile.get("jitter_ms", 0)
    return profile["delay_ms"] + rng.randint(-jitter, jitter)


def delay_ms(profile, rng, elapsed_ms):
    """Negative means drop. Consume random draws only in the affected direction."""
    return expected_delay_ms(profile, rng, round(elapsed_ms * 1_000_000))


def verify(artifacts, report):
    """Audit forwarding order, timing, and seeded profile decisions on both directions."""
    if report.get("schema_version") != SCHEMA_VERSION:
        raise ValueError("unverifiable network log: missing schema_version=2 evidence")
    profile_name = report.get("profile")
    if profile_name not in PROFILES:
        raise ValueError(f"unverifiable network log: unknown profile {profile_name!r}")
    expected_profile = PROFILES[profile_name]
    if report.get("parameters") != expected_profile:
        raise ValueError(
            f"network parameters mismatch for {profile_name}: expected {expected_profile}, "
            f"observed {report.get('parameters')}"
        )
    impaired_dir = report.get("direction")
    if impaired_dir not in DIRECTIONS:
        raise ValueError(f"invalid network direction: {impaired_dir!r}")
    activation_ns = report.get("activation_ns")
    if not isinstance(activation_ns, int) or isinstance(activation_ns, bool) or activation_ns < 0:
        raise ValueError("unverifiable network log: missing integer activation_ns")
    if "armed_ack_ns" in report and report["armed_ack_ns"] != activation_ns:
        raise ValueError(
            f"activation boundary mismatch: armed_ack_ns={report['armed_ack_ns']} != activation_ns={activation_ns}"
        )
    seed = report.get("seed")
    if not isinstance(seed, int) or isinstance(seed, bool):
        raise ValueError("unverifiable network log: missing integer seed")
    total_packets = report.get("packets")
    if not isinstance(total_packets, int) or isinstance(total_packets, bool) or total_packets < 0:
        raise ValueError("unverifiable network log: invalid packet count")

    by_id = {}
    send_order = []
    with (artifacts / report["packet_log"]).open() as log:
        for line in log:
            row = json.loads(line)
            if not isinstance(row, dict) or not set(row).issubset(META_KEYS):
                raise ValueError(f"unexpected keys in relay log row: {sorted(row) if isinstance(row, dict) else row!r}")
            number = row.get("packet")
            direction = row.get("direction")
            if not isinstance(number, int) or isinstance(number, bool) or not 1 <= number <= total_packets:
                raise ValueError(f"invalid datagram identity: {number}")
            if number in by_id:
                raise ValueError(f"duplicate packet {number} ({direction}): expected unique ID, observed duplicate")
            if direction not in DIRECTIONS:
                raise ValueError(f"packet {number}: invalid direction {direction!r}")
            recv_ns = row.get("recv_ns")
            if not isinstance(recv_ns, int) or isinstance(recv_ns, bool) or recv_ns < 0:
                raise ValueError(f"unverifiable packet {number} ({direction}): missing integer recv_ns")
            delay = row.get("delay_ms")
            if not isinstance(delay, int) or isinstance(delay, bool):
                raise ValueError(f"packet {number} ({direction}): invalid delay_ms {delay!r}")
            has_sent = "sent_ns" in row
            is_pending = row.get("pending") is True
            if delay < 0:
                if has_sent or is_pending or "sent_ms" in row:
                    raise ValueError(
                        f"packet {number} ({direction}): expected dropped terminal state, "
                        f"observed sent={has_sent} pending={is_pending}"
                    )
            elif is_pending:
                if delay == 0 or has_sent or "sent_ms" in row:
                    raise ValueError(
                        f"packet {number} ({direction}): expected delayed pending packet without send timestamp, "
                        f"observed delay={delay} sent={has_sent}"
                    )
            else:
                sent_ns = row.get("sent_ns")
                if not isinstance(sent_ns, int) or isinstance(sent_ns, bool):
                    raise ValueError(
                        f"packet {number} ({direction}): expected sent_ns for forwarded packet, observed {sent_ns!r}"
                    )
                due_ns = recv_ns + delay * 1_000_000
                if sent_ns < due_ns:
                    raise ValueError(
                        f"packet {number} ({direction}): expected send >= {due_ns} ns ({_action_label(delay)}), "
                        f"observed early send at {sent_ns} ns"
                    )
                send_order.append(row)
            by_id[number] = row

    if len(by_id) != total_packets:
        missing = next(i for i in range(1, total_packets + 1) if i not in by_id)
        raise ValueError(f"incomplete relay log: missing packet {missing}")

    # Verify receive order and independently reconstruct every seeded decision.
    rng = random.Random(seed)
    prev_recv_ns = 0
    affected = dropped = pending = delivered_delayed = 0
    for number in range(1, total_packets + 1):
        row = by_id[number]
        direction = row["direction"]
        recv_ns = row["recv_ns"]
        if recv_ns < prev_recv_ns:
            raise ValueError(
                f"packet {number} ({direction}): expected monotonic recv_ns >= {prev_recv_ns}, observed {recv_ns}"
            )
        prev_recv_ns = recv_ns
        eligible = recv_ns >= activation_ns and direction == impaired_dir
        exp_delay = expected_delay_ms(expected_profile, rng, recv_ns - activation_ns) if eligible else 0
        obs_delay = row["delay_ms"]
        if obs_delay != exp_delay:
            raise ValueError(
                f"packet {number} ({direction}): expected {_action_label(exp_delay)} "
                f"(profile={profile_name}, eligible={eligible}), observed {_action_label(obs_delay)}"
            )
        if exp_delay != 0:
            affected += 1
        if exp_delay < 0:
            dropped += 1
        elif row.get("pending") is True:
            pending += 1
        elif exp_delay > 0:
            delivered_delayed += 1

    # Verify send order and overtakes in the impaired direction only.
    latest = dict.fromkeys(DIRECTIONS, 0)
    reordered = 0
    for row in send_order:
        number = row["packet"]
        direction = row["direction"]
        if number < latest[direction]:
            if direction == impaired_dir:
                reordered += 1
            else:
                raise ValueError(
                    f"packet {number} ({direction}): expected in-order forwarding in clean direction, "
                    f"observed overtake of packet {latest[direction]}"
                )
        else:
            latest[direction] = number

    report.update(
        affected=affected,
        dropped=dropped,
        reordered=reordered,
        forwarded=len(send_order),
        pending_at_shutdown=pending,
    )
    if not affected:
        raise ValueError(f"network fault ({profile_name}) did not occur; try another network seed")
    if profile_name == "delay" and delivered_delayed == 0:
        raise ValueError("network fault (delay) did not deliver any delayed packet before shutdown")
    if profile_name == "reorder" and not reordered:
        raise ValueError("network fault (reorder) did not produce any overtaking in the impaired direction")


class Relay:
    def __init__(self, server_port, report):
        self.server = ("127.0.0.1", server_port)
        self.report = report
        self.profile = dict(PROFILES[report["profile"]])
        report["parameters"] = dict(self.profile)
        report["schema_version"] = SCHEMA_VERSION
        self.rng = random.Random(report["seed"])
        self.active_ns = None
        self.last_recv_ns = -1
        self.error = None
        self.stop = threading.Event()
        self.start_ns = time.perf_counter_ns()
        report.update(packet_log="packets.jsonl", packets=0)

    def activate(self):
        # Ensure the activation boundary is strictly past every pre-arm packet timestamp,
        # even on platforms or Python versions with coarse clock granularity.
        while True:
            now_ns = time.perf_counter_ns()
            rel_ns = now_ns - self.start_ns
            if rel_ns > self.last_recv_ns:
                self.active_ns = now_ns
                break
        self.report.update(
            activation="observer seeded",
            activation_ns=rel_ns,
            activation_ms=round(rel_ns / 1_000_000, 3),
        )
        return rel_ns

    def check(self):
        if self.error:
            raise RuntimeError(f"loopback relay failed: {self.error}") from self.error

    def run(self, sock, log):
        guest = None
        queue = []

        def forward(data, dest, event):
            sock.sendto(data, dest)
            sent_ns = time.perf_counter_ns() - self.start_ns
            event["sent_ns"] = sent_ns
            event["sent_ms"] = round(sent_ns / 1_000_000, 3)
            log.write(json.dumps(event) + "\n")

        try:
            while not self.stop.is_set():
                now_ns = time.perf_counter_ns()
                while queue and queue[0][0] <= now_ns:
                    _, _, data, dest, event = heapq.heappop(queue)
                    forward(data, dest, event)
                timeout = min(.025, max(0, (queue[0][0] - now_ns) / 1e9)) if queue else .025
                if not select.select([sock], [], [], timeout)[0]:
                    continue
                data, addr = sock.recvfrom(65535)
                now_ns = time.perf_counter_ns()
                if addr == self.server:
                    direction, dest = "to-guest", guest
                else:
                    guest = guest or addr
                    if addr != guest:
                        continue
                    direction, dest = "from-guest", self.server
                if dest is None:
                    continue
                delay = 0
                if self.active_ns is not None and now_ns >= self.active_ns and direction == self.report["direction"]:
                    delay = expected_delay_ms(self.profile, self.rng, now_ns - self.active_ns)
                self.report["packets"] += 1
                number = self.report["packets"]
                rel_ns = now_ns - self.start_ns
                self.last_recv_ns = rel_ns
                # Never save the contents of the session, password or world transfer.
                event = dict(
                    packet=number,
                    recv_ns=rel_ns,
                    ms=round(rel_ns / 1_000_000, 3),
                    direction=direction,
                    size=len(data),
                    delay_ms=delay,
                )
                if delay < 0:
                    log.write(json.dumps(event) + "\n")
                elif delay:
                    heapq.heappush(queue, (now_ns + delay * 1_000_000, number, data, dest, event))
                else:
                    forward(data, dest, event)
        except Exception as exc:
            self.error = exc
        finally:
            for *_, event in queue:
                log.write(json.dumps(event | dict(pending=True)) + "\n")


@contextmanager
def relay(session, artifacts, report):
    port, password = session
    proxy = Relay(port, report)
    with socket.socket(type=socket.SOCK_DGRAM) as sock, (artifacts / report["packet_log"]).open("w") as log:
        sock.bind(("127.0.0.1", 0))
        thread = threading.Thread(target=proxy.run, args=(sock, log), daemon=True)
        thread.start()
        try:
            yield proxy, (sock.getsockname()[1], password)
        finally:
            proxy.stop.set()
            thread.join()
            proxy.check()
