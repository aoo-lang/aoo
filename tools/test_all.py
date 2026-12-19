"""Run all compiler test drivers in sequence, or select drivers by name."""

import argparse
import os
from pathlib import Path
import sys
from time import perf_counter

from check_process import run_driver
from check_runner import add_jobs


def main() -> int:
    tools = Path(__file__).resolve().parent
    drivers = {path.stem.removeprefix("test_"): path for path in sorted(tools.glob("test_*.py"))
               if path.name != "test_all.py"}
    parser = argparse.ArgumentParser(description=__doc__, epilog=f"Available drivers: {', '.join(drivers)}.")
    parser.add_argument("executable", help="path to the built aoo executable")
    parser.add_argument("drivers", nargs="*", metavar="DRIVER", help="driver names such as types lsp (default: all)")
    add_jobs(parser)
    parser.set_defaults(jobs=None)
    options = parser.parse_intermixed_args()
    selected = options.drivers or list(drivers)
    for name in selected:
        if name not in drivers:
            parser.error(f"unknown driver: {name}")
    if not Path(options.executable).is_file():
        parser.error(f"executable not found: {options.executable}")
    python = sys.executable
    if os.name == "nt" and not Path(python).is_file():
        # A launcher may exit on Ctrl+Break before the interpreter has cleaned up.
        import _winapi
        python = _winapi.GetModuleFileName(0)
    if not Path(python).is_file():
        parser.error("could not find the Python executable")

    started = perf_counter()
    results = []
    jobs = ["-j", str(options.jobs)] if options.jobs is not None else []
    for name in selected:
        print(f"Running {drivers[name].name}", flush=True)
        driver_start = perf_counter()
        code = run_driver([python, "-B", drivers[name], options.executable, *jobs])
        results.append((name, code, perf_counter() - driver_start))

    print("\nDriver results")
    for name, code, elapsed in results:
        status = f"FAIL (exit {code})" if code else "PASS"
        print(f"{drivers[name].name:<23} {status:<16} {elapsed:7.2f}s")
    print(f"Total {perf_counter() - started:.2f}s")
    return int(any(code for _, code, _ in results))


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except KeyboardInterrupt:
        raise SystemExit(130) from None