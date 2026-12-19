"""Keep test subprocess trees inside the lifetime of their checks."""

from __future__ import annotations

from collections.abc import Callable, Iterator, Mapping, Sequence
from contextlib import contextmanager
import os
from pathlib import Path
from queue import Empty, Queue
import signal
import subprocess
from threading import Lock, current_thread, main_thread
from time import monotonic
from typing import TypeVar


_lock = Lock()
_children: set[Callable[[], None]] = set()
_interrupted = False
DRIVER_PROCESS_GROUP = "AOO_TEST_DRIVER_PROCESS_GROUP"
T = TypeVar("T")


if os.name == "nt":
    import ctypes
    from ctypes import wintypes

    if DRIVER_PROCESS_GROUP in os.environ:
        # CTRL_BREAK_EVENT would otherwise terminate the driver without unwinding.
        signal.signal(signal.SIGBREAK, signal.default_int_handler)

    class _BasicLimits(ctypes.Structure):
        _fields_ = [("per_process_time", ctypes.c_int64), ("per_job_time", ctypes.c_int64),
                    ("flags", wintypes.DWORD), ("minimum_working_set", ctypes.c_size_t),
                    ("maximum_working_set", ctypes.c_size_t), ("active_process_limit", wintypes.DWORD),
                    ("affinity", ctypes.c_size_t), ("priority", wintypes.DWORD),
                    ("scheduling", wintypes.DWORD)]

    class _ExtendedLimits(ctypes.Structure):
        _fields_ = [("basic", _BasicLimits), ("io_counters", ctypes.c_uint64 * 6),
                    ("memory_limits_and_peaks", ctypes.c_size_t * 4)]

    _kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    _kernel.CreateJobObjectW.argtypes = (wintypes.LPVOID, wintypes.LPCWSTR)
    _kernel.CreateJobObjectW.restype = wintypes.HANDLE
    _kernel.SetInformationJobObject.argtypes = (wintypes.HANDLE, ctypes.c_int, wintypes.LPVOID, wintypes.DWORD)
    _kernel.SetInformationJobObject.restype = wintypes.BOOL
    _kernel.AssignProcessToJobObject.argtypes = (wintypes.HANDLE, wintypes.HANDLE)
    _kernel.AssignProcessToJobObject.restype = wintypes.BOOL
    _kernel.CloseHandle.argtypes = (wintypes.HANDLE,)
    _kernel.CloseHandle.restype = wintypes.BOOL
    _resume_process = ctypes.WinDLL("ntdll").NtResumeProcess
    _resume_process.argtypes = (wintypes.HANDLE,)
    _resume_process.restype = wintypes.LONG

    class _Job:
        def __init__(self) -> None:
            self.handle = _kernel.CreateJobObjectW(None, None)
            if not self.handle:
                raise ctypes.WinError(ctypes.get_last_error())
            limits = _ExtendedLimits()
            limits.basic.flags = 0x2000  # JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
            if not _kernel.SetInformationJobObject(self.handle, 9, ctypes.byref(limits), ctypes.sizeof(limits)):
                error = ctypes.WinError(ctypes.get_last_error())
                self.close()
                raise error

        def start(self, process: subprocess.Popen[bytes]) -> None:
            handle = int(getattr(process, "_handle"))
            if not _kernel.AssignProcessToJobObject(self.handle, handle):
                raise ctypes.WinError(ctypes.get_last_error())
            if (status := _resume_process(handle)) < 0:
                raise OSError(f"NtResumeProcess failed with status {status:#x}")

        def close(self) -> None:
            if self.handle:
                _kernel.CloseHandle(self.handle)
                self.handle = None


def _start(command: Sequence[str | Path], **options: object) -> tuple[subprocess.Popen[bytes], Callable[[], None]]:
    if os.name == "nt":
        job = _Job()
        try:
            # Attach the suspended process before it can start any descendants.
            process = subprocess.Popen(command, creationflags=0x4 | subprocess.CREATE_NEW_PROCESS_GROUP, **options)
            try:
                job.start(process)
            except BaseException:
                process.kill()
                with process:
                    raise
            return process, job.close
        except BaseException:
            job.close()
            raise

    grouped = DRIVER_PROCESS_GROUP in os.environ
    process = subprocess.Popen(command, start_new_session=not grouped, **options)

    def stop() -> None:
        try:
            if not grouped:
                os.killpg(process.pid, signal.SIGKILL)
            elif process.poll() is None:
                process.kill()
        except ProcessLookupError:
            pass

    return process, stop


def stop_children() -> None:
    global _interrupted
    with _lock:
        _interrupted = True
        for stop in _children:
            stop()


@contextmanager
def popen(command: Sequence[str | Path], **options: object) -> Iterator[subprocess.Popen[bytes]]:
    with _lock:
        if _interrupted:
            raise KeyboardInterrupt
        process, stop = _start(command, **options)
        _children.add(stop)
    with process:
        try:
            yield process
        finally:
            with _lock:
                stop()
                _children.remove(stop)


def _interruptible(operation: Callable[[float | None], T], timeout: float | None,
                   pending: type[Exception]) -> T:
    if os.name != "nt" or current_thread() is not main_thread():
        return operation(timeout)
    deadline = monotonic() + timeout if timeout is not None else None
    while True:
        remaining = max(0.0, deadline - monotonic()) if deadline is not None else None
        try:
            return operation(0.1 if remaining is None else min(remaining, 0.1))
        except pending as error:
            if remaining is not None and remaining <= 0.1:
                if isinstance(error, subprocess.TimeoutExpired):
                    error.timeout = timeout
                raise


def receive(inbox: Queue[T], timeout: float) -> T:
    return _interruptible(lambda interval: inbox.get(timeout=interval), timeout, Empty)


def wait_for_exit(process: subprocess.Popen[bytes], timeout: float | None = None) -> int:
    return _interruptible(process.wait, timeout, subprocess.TimeoutExpired)


def run_driver(command: Sequence[str | Path]) -> int:
    with popen(command, env={**os.environ, DRIVER_PROCESS_GROUP: "1"}) as process:
        try:
            return wait_for_exit(process)
        except KeyboardInterrupt:
            # Let the driver cancel checks and remove its temporary directories
            # before popen closes the job or kills the process group.
            try:
                if os.name == "nt":
                    process.send_signal(signal.CTRL_BREAK_EVENT)
                else:
                    os.killpg(process.pid, signal.SIGINT)
                wait_for_exit(process, 5)
            except (OSError, subprocess.TimeoutExpired):
                pass
            raise


def run(command: Sequence[str | Path], *, cwd: Path | None = None, env: Mapping[str, str] | None = None,
        capture_output: bool = False, stdout: int | None = None, stderr: int | None = None,
        timeout: float | None = None, check: bool = False) -> subprocess.CompletedProcess[bytes]:
    if capture_output:
        if stdout is not None or stderr is not None:
            raise ValueError("stdout and stderr may not be used with capture_output")
        stdout = stderr = subprocess.PIPE
    with popen(command, cwd=cwd, env=env, stdout=stdout, stderr=stderr) as process:
        output, errors = _interruptible(lambda interval: process.communicate(timeout=interval), timeout,
                                        subprocess.TimeoutExpired)
        result = subprocess.CompletedProcess(command, process.wait(), output, errors)
    if check:
        result.check_returncode()
    return result