"""Run fixed-seed batches, retaining one scorecard and every wall time per map."""
import argparse
import json
from pathlib import Path
import platform
import statistics
import subprocess
import sys


def validate(result):
    rows = result['matches']
    if len(rows) != result['worlds']:
        raise ValueError('Missing matches')
    for tick, red, blue, kills in rows:
        if not (0 < tick <= result['limit'] and 0 <= min(red, blue) < 3 and
                max(red, blue) <= 3 and kills >= 0 and
                (tick == result['limit'] or max(red, blue) == 3)):
            raise ValueError('Invalid final match state')
    metrics = {
        'world_ticks': sum(r[0] for r in rows),
        'red_wins': sum(r[1] == 3 for r in rows),
        'blue_wins': sum(r[2] == 3 for r in rows),
        'unfinished': sum(max(r[1:3]) < 3 for r in rows),
        'kills': sum(r[3] for r in rows),
        'captures': sum(r[1] + r[2] for r in rows),
    }
    for key, value in metrics.items():
        if result[key] != value:
            raise ValueError(f'{key} does not match the scorecard')


def collect(args, data):
    def run(workers, ticks):
        cmd = [str(args.binary.resolve()), '--json', '--worlds', '1024', '--bots', '32',
               '--workers', str(workers), '--seed', '1000', '--ticks', str(ticks), '--stride', '64']
        result = json.loads(subprocess.check_output(cmd + data))
        validate(result)
        return result

    # Compare every match and the final observation for all 32,768 actors.
    reference = run(1, 256)
    parallel = run(args.workers, 256)
    for key in ('matches', 'observations_sha256', 'map_sha256'):
        if reference[key] != parallel[key]:
            raise ValueError(f'Serial/parallel mismatch in {key}')
    if reference['world_ticks'] != 1024 * 256:
        raise ValueError('Every lane must complete the prefix')

    scorecard, samples = None, []
    for i in range(args.runs):
        result = run(args.workers, 40000)
        samples.append({k: result.pop(k) for k in ('setup_s', 'simulation_s')})
        if scorecard is not None and scorecard != result:
            raise ValueError(f'Result changed on repetition {i + 1}')
        scorecard = result
        print(f"{result['map']} {i+1}/{args.runs}  {samples[-1]['simulation_s']:.4f} s"
              f"  {result['unfinished']} unfinished", file=sys.stderr, flush=True)
    scorecard['prefix'] = {'ticks': 256, 'serial_workers': 1,
                           'observations_sha256': reference['observations_sha256']}
    scorecard['samples'] = samples
    scorecard['median_s'] = statistics.median(s['simulation_s'] for s in samples)
    return scorecard


def hardware():
    system = platform.system()
    cpu = platform.processor()
    if system == 'Darwin':
        system = 'macOS ' + platform.mac_ver()[0]
        cpu = subprocess.check_output(['sysctl', '-n', 'machdep.cpu.brand_string'], text=True).strip()
    elif system == 'Linux' and Path('/proc/cpuinfo').is_file():
        for line in Path('/proc/cpuinfo').read_text().splitlines():
            if line.startswith('model name'):
                cpu = line.split(':', 1)[-1].strip()
                break
    return {'cpu': cpu, 'system': system, 'arch': platform.machine()}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--binary', type=Path, default=Path('build/cudatf'))
    parser.add_argument('--workers', type=int, default=8, choices=range(1, 65), metavar='N')
    parser.add_argument('--runs', type=int, default=5)
    parser.add_argument('--tf', help='also run ctf_turbine using your local tf directory')
    parser.add_argument('--output', type=Path, required=True, help='write JSON after all checks pass')
    args = parser.parse_args()
    if args.runs < 1:
        parser.error('at least one run is required')
    maps = [collect(args, [])]
    if args.tf:
        maps.append(collect(args, ['--tf', args.tf, '--map', 'ctf_turbine']))
    report = {'machine': hardware(), 'maps': maps}
    # Keep large scorecards compact while leaving the protocol and timings readable.
    body = json.dumps(report, indent=2)
    for score in maps:
        rows = score['matches']
        block = json.dumps(rows, indent=2).replace('\n', '\n      ')
        compact = ',\n        '.join(','.join(json.dumps(r, separators=(',', ':'))
                  for r in rows[i:i+8]) for i in range(0, len(rows), 8))
        body = body.replace(block, '[\n        ' + compact + '\n      ]', 1)
    args.output.write_text(body + '\n')


if __name__ == '__main__':
    main()
