"""Render the last Downtown stop in the car's frame from a saved probe timeline."""
import argparse
import json
import math
from pathlib import Path
from xml.sax.saxutils import escape

from .diagnostics import traffic_stop


def render(rows, stop):
    row = rows[stop["line"] - 1]
    fx, fy = row["forward"]
    heading = math.atan2(-fx, fy)
    # One metre = 14 pixels. Forward is up; the car is at the origin.
    def local(x, y):
        dx, dy = x - row["x"], y - row["y"]
        return (dx * fy - dy * fx) * 14, -(dx * fx + dy * fy) * 14

    svg = ['<svg xmlns="http://www.w3.org/2000/svg" width="800" height="760" viewBox="0 0 800 760">',
           '<rect width="800" height="760" fill="#121923"/>',
           '<g font-family="monospace" font-size="15" fill="#edf1f7">',
           f'<text x="20" y="28">{escape(stop["event"])} at {row["travel_ms"]/1000:.2f}s'
           f' | {escape(str(stop["history"][-1]["decision"]))} | {row["speed_mps"]:.1f} m/s</text>',
           '<svg x="20" y="44" width="760" height="560" viewBox="-380 -350 760 560">',
           '<rect x="-380" y="-350" width="760" height="560" fill="#1e2938"/>']
    for i in range(-350, 351, 70):
        svg.append(f'<path d="M{i} -350V210 M-380 {i}H380" stroke="#354254"/>')
    for angle, distance in zip((-38, -15, 0, 15, 38, -162, 162), row.get("rays", [])):
        base = -38 if abs(angle) < 90 else 38
        svg.append(f'<path d="M0 {base}v{-14*distance:.1f}" transform="rotate({angle} 0 {base})" stroke="#8b9caf"/>')
    if "pursuit" in row:
        x, y = local(*row["pursuit"])
        svg.append(f'<path d="M0 0L{x:.1f} {y:.1f}" stroke="#78e6a3" stroke-width="3" stroke-dasharray="6 4"/>')
        svg.append(f'<circle cx="{x:.1f}" cy="{y:.1f}" r="5" fill="#78e6a3"/>')

    # Transform previous samples into the final frame so a stationary car
    # doesn't appear to move when our own vehicle turns or backs up.
    trails = {}
    for frame in stop["history"]:
        sample = rows[frame["line"] - 1]
        sx, sy = sample["forward"]
        for key, (ahead, right) in frame["ahead_right"].items():
            x, y = local(sample["x"] + sx * ahead + sy * right, sample["y"] + sy * ahead - sx * right)
            trails.setdefault(key, []).append(f"{x:.1f},{y:.1f}")
    for points in trails.values():
        svg.append(f'<polyline points="{" ".join(points)}" fill="none" stroke="#f4cb73" stroke-width="2"/>')
    for ob in row["nearby"]:
        x, y = ob["right"] * 14, -ob["ahead"] * 14
        opacity = .35 if abs(ob["dz"]) > 3.5 else 1
        svg.append(f'<g transform="translate({x:.1f} {y:.1f})" opacity="{opacity}">')
        if ob["kind"] == "ped":
            svg.append('<circle r="7" fill="#ee97c1"/>')
        else:
            angle = math.degrees(heading - ob["heading"])
            svg.append(f'<path transform="rotate({angle:.1f})" d="M0 -31L15 -22V31H-15V-22Z" fill="#c37d42"/>')
        svg.append(f'<text text-anchor="middle" y="5" font-size="12">{int(ob["id"])}</text></g>')
    svg.extend(['<path d="M0 -34L16 -24V34H-16V-24Z" fill="#63bbfa"/>', '</svg>',
                '<text x="20" y="630">5 m grid | blue: ride | green: aim | grey: rays | gold: 2 s tracks</text>',
                '<text x="20" y="654">Vehicles (orange) and people (pink) labelled by handle. Sizes approximate.</text>'])
    for i, (name, path) in enumerate(stop["candidates"].items()):
        label = escape(str(path["conflict"]))
        if label != "clear":
            label += f' at {path["meters"]:.1f} m'
        svg.append(f'<text x="20" y="{684 + i * 22}">{name}: {label}</text>')
    return "\n".join([*svg, "</g></svg>"])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("run", type=Path)
    directory = parser.parse_args().run
    rows = [json.loads(line) for line in (directory / "timeline.jsonl").read_text(encoding="utf-8").splitlines()]
    stop = traffic_stop(rows).get("stop")
    if not stop:
        parser.error("no recorded traffic stop in this timeline")
    output = directory / "stop.svg"
    output.write_text(render(rows, stop), encoding="utf-8")
    print(output)


if __name__ == "__main__":
    main()
