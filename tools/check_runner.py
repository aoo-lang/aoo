"""Run independent driver checks with ordered output and a shared job limit."""

from __future__ import annotations

import argparse
from collections.abc import Callable, Iterable
from concurrent.futures import Future, ThreadPoolExecutor, wait
from contextlib import redirect_stdout
from functools import partial
from io import StringIO
import os
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
from threading import local
import traceback
from typing import TextIO, TypeVar, cast

from check_process import stop_children


T = TypeVar("T")
UNUSED_CODES = ("unused.variable", "unused.parameter", "unused.import", "unused.declaration")
DISABLE_UNUSED = tuple(argument for code in UNUSED_CODES for argument in ("--no-warning", code))


def add_jobs(parser: argparse.ArgumentParser) -> None:
    def positive(value: str) -> int:
        jobs = int(value)
        if jobs < 1:
            raise argparse.ArgumentTypeError("jobs must be positive")
        return jobs

    default = max(1, (os.cpu_count() or 1) * 3 // 4)
    parser.add_argument("-j", "--jobs", type=positive, default=default, metavar="N",
                        help=f"parallel checks per driver (default: {default}; 1 runs serially)")


def task(function: Callable[..., T], *args: object, label: str | None = None) -> tuple[str, Callable[[], T]]:
    return label or function.__name__, partial(function, *args)


def isolated(function: Callable[..., T], compiler: Path, *args: object,
             label: str | None = None, subdir: str = "") -> tuple[str, Callable[[], T]]:
    def check() -> T:
        with TemporaryDirectory(dir=compiler.parent) as directory:
            return function(compiler, Path(directory) / subdir, *args)

    return label or function.__name__, check


class CheckOutput:
    """Give each worker its own stdout while preserving each check's normal prints."""

    def __init__(self, stream: TextIO):
        self.stream = stream
        self.worker = local()

    def write(self, value: str) -> int:
        return getattr(self.worker, "stream", self.stream).write(value)

    def flush(self) -> None:
        getattr(self.worker, "stream", self.stream).flush()

    def check(self, function: Callable[[], T]) -> tuple[str, T | None, BaseException | None]:
        output = StringIO()
        self.worker.stream = output
        try:
            return_value = function()
        except (Exception, SystemExit) as error:
            # The pool never sees this exception. Only this wrapper precedes the check.
            tb = error.__traceback__
            if tb is not None and tb.tb_next is not None:
                error.__traceback__ = tb.tb_next
            return output.getvalue(), None, error
        finally:
            del self.worker.stream
        return output.getvalue(), return_value, None


class CheckRunner:
    def __init__(self, jobs: int):
        self.jobs = jobs
        self.failures: list[tuple[str, BaseException]] = []

    def run(self, tasks: Iterable[tuple[str, Callable[[], T]]], *, sequential: bool = False) -> list[T]:
        return list(self.iterate(tasks, sequential=sequential))

    def iterate(self, tasks: Iterable[tuple[str, Callable[[], T]]], *, sequential: bool = False) -> Iterable[T]:
        if self.jobs == 1:
            for _, function in tasks:
                yield function()
        else:
            yield from self._parallel(list(tasks), sequential)

    def _parallel(self, tasks: list[tuple[str, Callable[[], T]]], sequential: bool) -> list[T]:
        output = CheckOutput(sys.stdout)
        pool = None if sequential else ThreadPoolExecutor(max_workers=self.jobs)
        futures: list[Future[tuple[str, T | None, BaseException | None]]] = []
        results: list[T] = []
        try:
            with redirect_stdout(cast(TextIO, output)):
                if pool:
                    for _, function in tasks:
                        futures.append(pool.submit(output.check, function))
                completed = (_resolve(future) for future in futures) if pool else (output.check(fn) for _, fn in tasks)
                for (name, _), (text, value, error) in zip(tasks, completed, strict=True):
                    sys.stdout.write(text)
                    if error is None:
                        results.append(cast(T, value))
                    else:
                        self.failures.append((name, error))
        except KeyboardInterrupt:
            for future in futures:
                future.cancel()
            stop_children()
            raise
        finally:
            if pool:
                pool.shutdown(cancel_futures=True)
        return results

    def finish(self) -> None:
        if self.failures:
            sys.stdout.flush()
            for name, error in self.failures:
                print(f"FAIL {name}: {str(error) or type(error).__name__}", file=sys.stderr)
                sys.stderr.writelines(traceback.format_exception(error))
            raise SystemExit(1)


def _resolve(future: Future[T]) -> T:
    # An unbounded condition wait can prevent Python from handling Ctrl+C on Windows.
    while not future.done():
        wait((future,), timeout=0.1)
    return future.result()