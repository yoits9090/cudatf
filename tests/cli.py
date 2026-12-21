"""Executable-level tests using only the generated arena."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from benchmark import validate
from relay import generate

BINARY = sys.argv.pop(1)


def run(*args):
    data = json.loads(subprocess.check_output([BINARY, '--json', *map(str, args)]))
    validate(data)
    return data


class Cli(unittest.TestCase):
    def test_limits(self):
        for bad in ('--worlds 0', '--worlds 4097', '--worlds 1 --workers 2', '--bots 33',
                    '--ticks -1', '--ticks 0', '--map test', '--tf path', '--workers 0',
                    '--seed 999999999999999999999', '--stride', '--stride 0', '--bogus 1'):
            with self.subTest(options=bad):
                proc = subprocess.run([BINARY, *bad.split()], capture_output=True)
                self.assertEqual(proc.returncode, 2)
                self.assertIn(b'Usage:', proc.stderr)
                self.assertFalse(proc.stdout)

    def test_parallel(self):
        def sample(workers, stride, seed):
            return run('--workers', workers, '--stride', stride, '--worlds', 12,
                       '--ticks', 513, '--seed', seed)
        serial = sample(1, 1, 1000)
        parallel = sample(4, 64, 1000)
        for key in ('matches', 'observations_sha256', 'map_sha256'):
            self.assertEqual(serial[key], parallel[key])
        self.assertNotEqual(serial['observations_sha256'], sample(4, 64, 1001)['observations_sha256'])

    def test_full_batch(self):
        result = run('--worlds', 1024, '--bots', 32, '--ticks', 64)
        self.assertEqual(result['world_ticks'], 1024 * 64)
        self.assertEqual(result['unfinished'], 1024)
        self.assertEqual(result['bots'], 32)
        self.assertEqual(result['map'], 'relay')

    def test_finish(self):
        a = run('--worlds', 8, '--ticks', 40000, '--workers', 1)
        b = run('--worlds', 8, '--ticks', 40000, '--workers', 4, '--stride', 127)
        self.assertEqual(a['matches'], b['matches'])
        self.assertEqual(a['observations_sha256'], b['observations_sha256'])
        self.assertEqual(a['unfinished'], 0)
        self.assertGreater(len(set(map(tuple, a['matches']))), 1)

    def test_fixture_protects_existing_files(self):
        with tempfile.TemporaryDirectory() as d:
            target = Path(d)
            archive = target / 'tf2_misc_dir.vpk'
            archive.write_bytes(b'original')
            with self.assertRaises(SystemExit):
                generate(target)
            self.assertEqual(archive.read_bytes(), b'original')
            archive.unlink()
            generate(target)
            generate(target)
            arena = target / 'maps/relay.bsp'
            arena.write_bytes(b'modified')
            with self.assertRaises(SystemExit):
                generate(target)
            self.assertEqual(arena.read_bytes(), b'modified')


if __name__ == '__main__':
    unittest.main()
