import json
import os
import subprocess
import sys
import tempfile
import unittest

SCRIPT = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'tiling_thresholds.py')


class TilingThresholdsTest(unittest.TestCase):
    def run_script(self, *arguments):
        done = subprocess.run([sys.executable, SCRIPT, *arguments], capture_output=True, text=True, timeout=300)
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
        return done.stdout

    def test_runs_on_this_system(self):
        # The results of other computers are what it's for, so it has to run on every system. How fast anything was
        # doesn't matter here.
        with tempfile.TemporaryDirectory() as folder:
            file = os.path.join(folder, 'result.json')
            self.assertIn('Result:', self.run_script('--quick', '--out', file))
            with open(file, encoding='utf-8') as f:
                result = json.load(f)
            self.assertTrue(result['machine']['cpu'])
            for limit in ('band', 'ring'):
                found = result[limit]
                self.assertEqual(len(found['costs']), 3)
                self.assertIn(found['fastest'], found['values'])
                for plans in found['measured'].values():
                    self.assertGreater(len(plans), 1)  # the limits do something
                    self.assertTrue(all(ms > 0 for plan in plans for ms in plan['ms']))
            self.assertEqual(self.run_script('--compare', file, file).count('One value for all of them'), 2)

            # Two thirds of the L3 cache there is for each thread on average, but not more than those with the least
            # have, and 1 MiB without an L3, which is also the most when some threads have none. The core looks that up
            # in a way of its own, so this also tells whether it finds it on this system.
            self.assertEqual(result['band']['own'], 128 * 2**10)
            l3 = [cache[1:] for cache in result['machine']['caches'] if cache[0] == 3]
            fits = 2**20
            if l3:
                average = sum(size * count for size, _, count in l3) / sum(shared * count for _, shared, count in l3)
                fits = min(average * 2 / 3, *(size / shared for size, shared, _ in l3))
                if sum(shared * count for _, shared, count in l3) < result['machine']['threads']:
                    fits = min(fits, 2**20)
            self.assertAlmostEqual(result['ring']['own'], min(max(fits, 2**19), 2**22), delta=2**12)


if __name__ == '__main__':
    unittest.main()
