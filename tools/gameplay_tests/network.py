"""One guest, one private loopback server. Apply a single one-way fault after the fixture barrier."""
from contextlib import contextmanager
import heapq
import json
import random
import select
import socket
import threading
import time


PROFILES = {
    "delay": {"delay_ms": 150},
    "jitter": {"delay_ms": 100, "jitter_ms": 60},
    "loss": {"drop_probability": .05},
    "reorder": {"hold_probability": .1, "hold_ms": 120},
    "cut": {"cut_ms": 1000},
}
DIRECTIONS = ("to-guest", "from-guest")


def delay_ms(profile, rng, elapsed_ms):
    """Negative means drop. Consume random draws only in the affected direction."""
    if "cut_ms" in profile:
        return -1 if elapsed_ms < profile["cut_ms"] else 0
    if "drop_probability" in profile:
        return -1 if rng.random() < profile["drop_probability"] else 0
    if "hold_probability" in profile:
        return profile["hold_ms"] if rng.random() < profile["hold_probability"] else 0
    jitter = profile.get("jitter_ms", 0)
    return profile["delay_ms"] + rng.randint(-jitter, jitter)


def verify(artifacts, report):
    """Audit forwarding order and timing, including the clean side of a one-way fault."""
    latest = dict.fromkeys(DIRECTIONS, 0)
    seen = set()
    affected = dropped = reordered = pending = 0
    with (artifacts / report["packet_log"]).open() as log:
        for line in log:
            row = json.loads(line)
            number, direction = row["packet"], row["direction"]
            if number in seen or not 1 <= number <= report["packets"] or direction not in latest:
                raise ValueError(f"invalid datagram identity: {number}")
            seen.add(number)
            delay = row["delay_ms"]
            if delay:
                if direction != report["direction"] or row["ms"] < report["activation_ms"]:
                    raise ValueError(f"impaired the wrong direction or setup at packet {number}")
                affected += 1
            if delay < 0:
                dropped += 1
            elif row.get("pending"):
                pending += 1
            else:
                if row["sent_ms"] - row["ms"] < delay - .002:  # timestamps rounded to microseconds
                    raise ValueError(f"packet {number} forwarded too early")
                if number < latest[direction]:
                    reordered += 1
                latest[direction] = max(number, latest[direction])
    if len(seen) != report["packets"]:
        raise ValueError("incomplete relay log")
    report.update(affected=affected, dropped=dropped, reordered=reordered,
                  forwarded=len(seen) - dropped - pending, pending_at_shutdown=pending)
    if not affected or (report["profile"] == "reorder" and not reordered):
        raise ValueError("network fault did not occur; try another network seed")


class Relay:
    def __init__(self, server_port, report):
        self.server = ("127.0.0.1", server_port)
        self.report = report
        self.profile = report["parameters"] = PROFILES[report["profile"]]
        self.rng = random.Random(report["seed"])
        self.active = None
        self.error = None
        self.stop = threading.Event()
        self.start = time.monotonic()
        report.update(packet_log="packets.jsonl", packets=0)

    def activate(self):
        self.active = time.monotonic()
        self.report.update(activation="observer seeded", activation_ms=round((self.active - self.start) * 1000, 3))

    def check(self):
        if self.error:
            raise RuntimeError(f"loopback relay failed: {self.error}") from self.error

    def run(self, sock, log):
        guest = None
        queue = []

        def forward(data, dest, event):
            sock.sendto(data, dest)
            event["sent_ms"] = round((time.monotonic() - self.start) * 1000, 3)
            log.write(json.dumps(event) + "\n")

        try:
            while not self.stop.is_set():
                now = time.monotonic()
                while queue and queue[0][0] <= now:
                    _, _, data, dest, event = heapq.heappop(queue)
                    forward(data, dest, event)
                timeout = min(.025, max(0, queue[0][0] - now)) if queue else .025
                if not select.select([sock], [], [], timeout)[0]:
                    continue
                data, addr = sock.recvfrom(65535)
                now = time.monotonic()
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
                if self.active is not None and now >= self.active and direction == self.report["direction"]:
                    delay = delay_ms(self.profile, self.rng, (now - self.active) * 1000)
                self.report["packets"] += 1
                number = self.report["packets"]
                # Never save the contents of the session, password or world transfer.
                event = dict(packet=number, ms=round((now - self.start) * 1000, 3),
                             direction=direction, size=len(data), delay_ms=delay)
                if delay < 0:
                    log.write(json.dumps(event) + "\n")
                elif delay:
                    heapq.heappush(queue, (now + delay / 1000, number, data, dest, event))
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
