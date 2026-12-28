"""Verify the four hashed containers' probe counts and storage transitions."""

from __future__ import annotations

import argparse
from functools import partial
from pathlib import Path
from tempfile import TemporaryDirectory

import check_process
from check_runner import CheckRunner, add_jobs
from stage_schema import records
from test_frontend import check


RUN = Path(__file__).resolve().parent / "run"
CONTAINERS = ("Map", "Set", "HashMap", "HashSet")
MODES: tuple[tuple[str, ...], ...] = ((), ("-O2",), ("--no-wrappable-checks",))


class Options(argparse.Namespace):
    executable: Path
    jobs: int


def run(compiler: Path, root: Path, options: tuple[str, ...]) -> bytes:
    with TemporaryDirectory(dir=root) as dirname:
        directory = Path(dirname)
        image, mir = directory / "hash-containers.exe", directory / "hash-containers.jsonl"
        sources = (RUN / "hash_containers.aoo", RUN / "hash_container_structure.aoo")
        built = check_process.run([compiler, *sources, *options, "--emit", f"mir={mir}", "--emit", f"exe={image}"],
                                  cwd=directory, capture_output=True, timeout=90)
        check(built.returncode == 0 and not built.stdout and not built.stderr, built.stderr.decode("utf-8", errors="replace"))
        bodies = records("mir", mir.read_bytes())
        check(bodies and all(body["complete"] for body in bodies), "incomplete hash container MIR")
        result = check_process.run([image], cwd=directory, capture_output=True, timeout=30)
        check(result.returncode == 0 and not result.stderr,
              f"{options}: exit {result.returncode}, stderr {result.stderr!r}, stdout {result.stdout!r}")
        return result.stdout


def check_trace(output: bytes) -> None:
    observed: dict[tuple[str, int], list[tuple[int, int, int, int, int, int]]] = {}
    for line in output.decode("ascii").splitlines():
        name, seed_text, stage_text, hit_text, miss_text, insert_text, tombs_text, rebuild_text = line.split()
        seed, stage, hits, misses, inserts, tombs, rebuilds = map(
            int, (seed_text, stage_text, hit_text, miss_text, insert_text, tombs_text, rebuild_text)
        )
        window = observed.setdefault((name, seed), [])
        check(stage == len(window), f"unexpected stage {line}")
        check(hits > 0 and misses > 0 and inserts > 0 and tombs >= 0 and rebuilds > 0, line)
        if window:
            _, first_hits, first_misses, first_inserts, _, _ = window[0]
            check(rebuilds > window[-1][-1], f"rebuilding stopped in {line}")
            check(hits <= first_hits + 128 and misses <= first_misses + 256 and inserts <= first_inserts + 256, line)
        window.append((stage, hits, misses, inserts, tombs, rebuilds))
    check(set(observed) == {(name, seed) for name in CONTAINERS for seed in (0, 41)}, repr(observed))
    check(all(len(windows) == 4 for windows in observed.values()), repr(observed))


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    add_jobs(parser)
    options = parser.parse_args(namespace=Options())
    compiler = options.executable.resolve()
    runner = CheckRunner(options.jobs)
    scratch = compiler.parent / "scratch" / "round-15"
    scratch.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(prefix="hash-containers-", dir=scratch) as temporary:
        root = Path(temporary)
        results = runner.run((str(flags), partial(run, compiler, root, flags)) for flags in MODES)
        runner.finish()
    for result in results:
        check_trace(result)
    check(len(set(results)) == 1, "optimization or wrappable checks changed the probe trace")
    print(results[0].decode("ascii"), end="")
    print("passed 32 probe windows across four hashed containers in three compiler modes")


if __name__ == "__main__":
    main()