"""Render the Relay scorecard in the README. Requires Pillow 10+ and Arial or DejaVu."""
import argparse
from collections import Counter
from functools import lru_cache
import json
from pathlib import Path
import statistics

from PIL import Image, ImageDraw, ImageFont

from benchmark import validate


PAPER, INK, MUTED = '#10151d', '#f5f6f8', '#a8b5c7'
RED, BLUE, RULE = '#ff795f', '#66bcf8', '#303b49'
SCALE = 2


@lru_cache(maxsize=None)
def font(size, bold):
    for path in (('Arial Bold.ttf', 'DejaVuSans-Bold.ttf') if bold
                 else ('Arial.ttf', 'DejaVuSans.ttf')):
        try:
            return ImageFont.truetype(path, SCALE * size)
        except OSError:
            pass
    raise RuntimeError('Install Arial or DejaVu Sans to render this chart')


def draw_report(data, output):
    report = next(x for x in data['maps'] if x['map'] == 'relay')
    validate(report)
    rows = report['matches']
    if len(rows) != 1024 or report['unfinished']:
        raise ValueError('This chart expects 1,024 finished Relay matches')
    elapsed = statistics.median(x['simulation_s'] for x in report['samples'])
    if elapsed != report['median_s']:
        raise ValueError('Inconsistent median')
    width, height = 1600, 730
    img = Image.new('RGB', (width * SCALE, height * SCALE), PAPER)
    pen = ImageDraw.Draw(img)

    def text(x, y, label, size, fill=INK, bold=False, anchor='ls'):
        pen.text((x * SCALE, y * SCALE), label, anchor=anchor, fill=fill, font=font(size, bold))

    def rect(x, y, w, h, fill, radius=0):
        box = (round(x*SCALE), round(y*SCALE), round((x+w)*SCALE)-1, round((y+h)*SCALE)-1)
        if radius:
            pen.rounded_rectangle(box, radius=radius*SCALE, fill=fill)
        else:
            pen.rectangle(box, fill=fill)

    # Seed order runs left to right, top to bottom. Each cell is one complete match.
    text(55, 70, 'RELAY', 25, bold=True)
    text(596, 70, 'One square per match', 25, MUTED, anchor='rs')
    for i, (_, red, _, _) in enumerate(rows):
        rect(55 + i % 32 * 17, 100 + i // 32 * 17, 14, 14, RED if red == 3 else BLUE, 2)
    for x, key, label, color in [(55, 'red_wins', 'red wins', RED), (338, 'blue_wins', 'blue wins', BLUE)]:
        rect(x, 671, 18, 18, color, 3)
        text(x + 32, 689, f'{report[key]} {label}', 26, bold=True)

    rect(651, 48, 2, 642, RULE)
    left, right = 712, 1542
    text(left, 116, '1,024 matches', 80, bold=True)
    machine = data['machine']['cpu']
    text(left, 175, f"{len(rows)*report['bots']:,} bots    /    {report['workers']} CPU workers    /    {machine}",
         31, MUTED)
    rect(left, 214, right-left, 2, RULE)
    text(left, 303, f'{elapsed:.2f} s', 62, bold=True)
    text(left, 347, f"median of {len(report['samples'])} runs", 27, MUTED)
    text(1118, 303, f"{report['world_ticks']/elapsed/1e6:.2f}M", 62, bold=True)
    text(1118, 347, 'world ticks per second', 27, MUTED)
    rect(left, 389, right-left, 2, RULE)

    text(left, 450, 'Match duration', 33, bold=True)
    text(right, 449, 'Simulated seconds', 25, MUTED, anchor='rs')
    bins = Counter((tick*15//5000, red == 3) for tick, red, _, _ in rows)
    # Dynamic axis bounds accommodate fresh runs on other architectures.
    n = max(20, 5 * (max(k[0] for k in bins)//5 + 1))
    peak = max(bins[i, True] + bins[i, False] for i in range(n))
    step = max(50, ((peak + 99) // 100) * 50)
    x0, x1, base = left + 66, right - 26, 638
    dx = (x1 - x0) / n
    scale = 150 / (2 * step)
    for y in (0, step, step*2):
        height_y = base - y*scale
        rect(x0, height_y, x1-x0, 2, RULE)
        text(x0 - 15, height_y, str(y), 22, MUTED, anchor='rm')
    for i in range(n):
        y = base
        for team, color in ((True, RED), (False, BLUE)):
            h = bins[i, team]*scale
            if h:
                y -= h
                rect(x0 + dx*i + 2, y, dx-4, h, color)
    for i in range(0, n+1, 5):
        text(x0 + dx*i, 683, str(i*5), 24, MUTED, anchor='ms')

    img.resize((width, height), Image.Resampling.LANCZOS).save(output, optimize=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('report', type=Path, nargs='?', default=Path('benchmarks/m5.json'))
    parser.add_argument('--output', type=Path, default=Path('docs/benchmark.png'))
    args = parser.parse_args()
    draw_report(json.loads(args.report.read_text()), args.output)
