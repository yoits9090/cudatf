"""Check saved benchmark totals and optionally compare a fresh CLI run."""
import argparse
import json
import math
from pathlib import Path
import re
import statistics

from benchmark import validate


def verify(report):
    by_map = {}
    for score in report['maps']:
        name = score['map']
        validate(score)
        if name in by_map:
            raise ValueError(f'Repeated scorecard for {name}')
        by_map[name] = score
        samples = score['samples']
        if not all(math.isfinite(s[k]) and s[k] > 0 for s in samples
                   for k in ('setup_s', 'simulation_s')):
            raise ValueError('Invalid timing')
        if score['median_s'] != statistics.median(s['simulation_s'] for s in samples):
            raise ValueError('Incorrect median')
        for digest in (score['map_sha256'], score['observations_sha256'],
                       score['prefix']['observations_sha256']):
            if not re.fullmatch('[a-f0-9]{64}', digest):
                raise ValueError('Invalid checksum format')
        print(f"{name}   {score['worlds']:,} matches   {score['unfinished']} unfinished   "
              f"{score['world_ticks']/score['median_s']:,.0f} world ticks/s")
    if not by_map:
        raise ValueError('Empty scorecard')
    return by_map


def compare(reference, run):
    validate(run)
    for key in ('map', 'map_sha256', 'worlds', 'bots', 'limit', 'seed', 'matches',
                'observations_sha256'):
        if reference[key] != run[key]:
            raise ValueError(f"Different {key} for {run['map']}")
    print(f"{run['map']}   all match rows and the final observation digest agree")


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('report', type=Path)
    parser.add_argument('runs', nargs='*', type=Path, help='JSON from cudatf --json')
    args = parser.parse_args()
    scores = verify(json.loads(args.report.read_text()))
    for path in args.runs:
        current = json.loads(path.read_text())
        compare(scores[current['map']], current)
