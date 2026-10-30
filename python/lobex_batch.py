"""Lobex batch execution: isolated session processes, ordered events within each session.

No third-party dependencies. Call run_jobs from an ``if __name__ == '__main__'``
guard. Jobs and their callable must be picklable (use a module-level function).
"""
from __future__ import annotations

import argparse
import concurrent.futures as futures
from contextlib import ExitStack
from dataclasses import dataclass
import multiprocessing
import os
from typing import Any


def available_cpus() -> int:
    """Logical CPUs available to this process, falling back to the host count."""
    process_count = getattr(os, "process_cpu_count", None)
    if process_count is not None:
        count = process_count()
        if count:
            return max(1, count)
    affinity = getattr(os, "sched_getaffinity", None)
    if affinity is not None:
        try:
            return max(1, len(affinity(0)))
        except OSError:
            pass
    if os.name == "nt":
        import ctypes
        from ctypes import wintypes
        kernel = ctypes.WinDLL("kernel32", use_last_error=True)
        kernel.GetCurrentProcess.restype = wintypes.HANDLE
        kernel.GetProcessAffinityMask.argtypes = [wintypes.HANDLE,
            ctypes.POINTER(ctypes.c_size_t), ctypes.POINTER(ctypes.c_size_t)]
        kernel.GetProcessAffinityMask.restype = wintypes.BOOL
        process_mask, system_mask = ctypes.c_size_t(), ctypes.c_size_t()
        if kernel.GetProcessAffinityMask(kernel.GetCurrentProcess(),
                ctypes.byref(process_mask), ctypes.byref(system_mask)):
            if process_mask.value:
                return process_mask.value.bit_count()
    return max(1, os.cpu_count() or 1)


def resolve_workers(requested: int = 0) -> int:
    """0 selects available logical CPUs minus one; explicit positive values override."""
    if not isinstance(requested, int) or isinstance(requested, bool) or requested < 0:
        raise ValueError("workers must be a nonnegative integer (0 = automatic)")
    return requested or max(1, available_cpus() - 1)


@dataclass(frozen=True)
class JobResult:
    index: int
    value: Any = None
    error: BaseException | None = None


def run_jobs(function, jobs, workers: int = 0):
    """Yield completion records with stable input indices, in completion order.

    Each job is a tuple of positional arguments. At most the resolved worker
    count is in flight. On an ordinary job exception, stop dispatching new work
    and drain already submitted jobs. Early generator close/interrupt also waits
    for submitted jobs; callers must bound their own job/subprocess run times.
    Sessions must use independent state, explicit seeds and distinct output paths.
    """
    count = resolve_workers(workers)
    jobs = list(jobs)
    if not jobs:
        return
    count = min(count, len(jobs))
    if count == 1:
        for index, arguments in enumerate(jobs):
            try:
                result = JobResult(index, function(*arguments))
            except Exception as error:
                yield JobResult(index, error=error)
                return
            yield result
        return

    with ExitStack() as stack:
        pools = []
        remaining = count
        while remaining:
            size = min(61, remaining) if os.name == "nt" else remaining
            pool = stack.enter_context(futures.ProcessPoolExecutor(
                max_workers=size, mp_context=multiprocessing.get_context("spawn")))
            pools.append((pool, size))
            remaining -= size
        iterator = iter(enumerate(jobs))
        pending = {}
        failed = False

        def submit(pool):
            item = next(iterator, None)
            if item is not None:
                index, arguments = item
                pending[pool.submit(function, *arguments)] = (pool, index)

        for pool, size in pools:
            for _ in range(size):
                submit(pool)
        while pending:
            done, _ = futures.wait(pending, return_when=futures.FIRST_COMPLETED)
            ready = []
            for future in done:
                pool, index = pending.pop(future)
                try:
                    result = JobResult(index, future.result())
                except Exception as error:
                    result = JobResult(index, error=error)
                    failed = True
                ready.append((pool, result))
            for pool, result in ready:
                yield result
            if not failed:
                for pool, _ in ready:
                    submit(pool)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--workers", type=int, default=0)
    options = parser.parse_args()
    try:
        print(resolve_workers(options.workers))
    except ValueError as error:
        parser.error(str(error))
