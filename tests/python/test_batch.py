import os
from pathlib import Path
import sys
import tempfile
import time
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "python"))
import lobex_batch as batch


def square(value):
    return value * value


def overlap(index, folder):
    path = Path(folder)
    (path / str(index)).write_text(str(os.getpid()))
    deadline = time.monotonic() + 15
    while len(list(path.iterdir())) < 3:
        if time.monotonic() > deadline:
            raise RuntimeError("workers did not overlap")
        time.sleep(.01)
    return os.getpid()


def fail_first(index):
    if index == 0:
        raise ValueError("intentional fixture failure")
    time.sleep(.3)
    return index


def crash_worker():
    os._exit(7)


class BatchTests(unittest.TestCase):
    def test_automatic_and_explicit_workers(self):
        for cpus, expected in ((1, 1), (2, 1), (20, 19), (128, 127)):
            with patch.object(batch, "available_cpus", return_value=cpus):
                self.assertEqual(batch.resolve_workers(), expected)
                self.assertEqual(batch.resolve_workers(3), 3)
        for invalid in (-1, 1.5, True):
            with self.assertRaises(ValueError):
                batch.resolve_workers(invalid)

    def test_unknown_cpu_count(self):
        with patch.object(batch.os, "name", "unknown"), \
             patch.object(batch.os, "process_cpu_count", None, create=True), \
             patch.object(batch.os, "sched_getaffinity", None, create=True), \
             patch.object(batch.os, "cpu_count", return_value=None):
            self.assertEqual(batch.resolve_workers(), 1)

    def test_available_affinity_precedes_host_count(self):
        with patch.object(batch.os, "process_cpu_count", None, create=True), \
             patch.object(batch.os, "sched_getaffinity", return_value={1, 2, 3}, create=True):
            self.assertEqual(batch.resolve_workers(), 2)

    def test_empty_and_serial_parallel_equivalence(self):
        self.assertEqual(list(batch.run_jobs(square, [], workers=0)), [])
        jobs = [(index,) for index in range(12)]
        serial = {r.index: r.value for r in batch.run_jobs(square, jobs, 1)}
        parallel = {r.index: r.value for r in batch.run_jobs(square, jobs, 3)}
        self.assertEqual(serial, parallel)

    def test_real_process_concurrency(self):
        with tempfile.TemporaryDirectory() as folder:
            results = list(batch.run_jobs(overlap, [(i, folder) for i in range(3)], 3))
        self.assertTrue(all(r.error is None for r in results), results)
        self.assertEqual(len({r.value for r in results}), 3)

    def test_failure_stops_dispatch_and_drains(self):
        results = list(batch.run_jobs(fail_first, [(i,) for i in range(20)], 2))
        self.assertEqual({r.index for r in results}, {0, 1})
        self.assertIsInstance(next(r.error for r in results if r.index == 0), ValueError)
        serial = list(batch.run_jobs(fail_first, [(0,), (1,)], 1))
        self.assertEqual(len(serial), 1)

    def test_worker_crash_is_reported(self):
        results = list(batch.run_jobs(crash_worker, [(), ()], 2))
        self.assertEqual(len(results), 2)
        self.assertTrue(all(r.error is not None for r in results))


if __name__ == "__main__":
    unittest.main()
