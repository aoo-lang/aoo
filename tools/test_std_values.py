"""Run the standard library value and SipHash interoperability checks."""

from __future__ import annotations

import argparse
from functools import partial
from pathlib import Path
from tempfile import TemporaryDirectory

import check_process
from check_runner import DISABLE_UNUSED, CheckRunner, add_jobs, isolated
from stage_schema import records
from test_frontend import check, diagnostics
from test_modules import install_compiler
from type_checks.std_reflection import check_reflection_rejections, check_type_names


CASES = Path(__file__).resolve().parent / "run"


class Options(argparse.Namespace):
    executable: Path
    jobs: int


def native(compiler: Path, root: Path, flags: tuple[str, ...]) -> None:
    image = root / "std-values.exe"
    mir = root / "std-values.jsonl"
    source = CASES / "std_values.aoo"
    vectors = CASES / "std_hash_vectors.aoo"
    seed_check = CASES / "std_hash_seed.aoo"
    build = check_process.run([compiler, *DISABLE_UNUSED, source, vectors, seed_check, *flags, "--emit", f"exe={image}",
                               "--emit", f"mir={mir}"], cwd=root, capture_output=True, timeout=90)
    check(build.returncode == 0 and not build.stderr and not build.stdout,
          (build.stdout + build.stderr).decode("utf-8", errors="replace"))
    bodies = records("mir", mir.read_bytes())
    complete = {row["function"] for row in bodies if row["complete"]}
    check({"main", "checkValues", "checkHash", "checkHashVectors", "finishBytes"} <= complete,
          "standard value or hash checks did not lower to complete MIR")
    result = check_process.run([image], cwd=root, capture_output=True, timeout=10)
    check(result.returncode == 0 and not result.stdout and not result.stderr,
          f"{flags}: exit {result.returncode}, stdout {result.stdout!r}, stderr {result.stderr!r}")


def invalid_ordering(compiler: Path, root: Path) -> None:
    source = 'import std:text:String; bool invalid(String s) => s < 42u8;'
    failed = check_process.run([compiler, *DISABLE_UNUSED, "--emit", "types", "--literal-code", source],
                               cwd=root, capture_output=True, timeout=30)
    found = diagnostics(failed)
    check([(line, column, code) for _, line, column, _, _, code in found] ==
          [(1, source.index("s <") + 1, "type.declaration-condition")], failed.stderr.decode("utf-8", errors="replace"))


def seed_across_modules(compiler: Path, root: Path) -> None:
    # Run the shipped AOO Hash implementations with a deterministic stand-in for the OS.
    isolated_root = root / "hash-modules"
    installed = install_compiler(compiler, isolated_root)
    std = isolated_root / "lib" / "aoo" / "std"
    target = std / "targets" / "x86_64-windows-msvc"
    target.mkdir(parents=True)
    library = CASES.parents[1] / "std"
    fixed = """#pragma once
#include <stdlib.h>

static inline unsigned int *test_draws(void) {
    static unsigned int draws;
    return &draws;
}

static inline int rand_s(unsigned int *word) {
    const unsigned int words[6] = {
        0x55667788, 0x11223344, 0x03020100, 0x07060504, 0x0b0a0908, 0x0f0e0d0c
    };
    unsigned int count = (*test_draws())++;
    if (count >= 6) {
        return 1;
    }
    *word = words[count];
    return 0;
}
"""
    (target / "hash.h").write_text(fixed, encoding="utf-8", newline="\n")
    for name in ("hash.aoo", "values.aoo"):
        (std / name).write_bytes((library / name).read_bytes())
    (std / "internal").mkdir()
    for name in ("hash.aoo", "copy.aoo"):
        (std / "internal" / name).write_bytes((library / "internal" / name).read_bytes())
    (std / "core.aoo").write_text(
        '''module std;
import "C":{abort, test_draws};
export ^ panic(u8[] message) { abort(); }
export trait Clone { type(self) clone(self); }
export u32 draws() => *test_draws()??;''',
        encoding="utf-8", newline="\n")
    (std / "container.aoo").write_text(
        '''module std:container;
import std:internal:hash:hashSeed;
export u64 seed() => hashSeed();''',
        encoding="utf-8", newline="\n")
    header = isolated_root / "application.h"
    header.write_text("static inline int test_ordinary_scope(void) { return 42; }", encoding="utf-8", newline="\n")
    source = '''import std:{Hash, draws, container:seed as containerSeed, internal:hash:hashSeed};
import "C":test_ordinary_scope;
type Composite {
public:
    u8[] first, second;
    trait Hash { u64 hash(self, u64 seed) => Hash:hash(self.second, Hash:hash(self.first, seed)); }
}
i32 main() {
    if test_ordinary_scope() != 42 || draws() != 0 { return 1; }
    u64 keySeed = containerSeed();
    if keySeed != 0x1122334455667788u64 || draws() != 2 { return 2; }
    u8[2] suffix = [0xFE, 0x12];
    Composite key = {first = "a\\0b", second = suffix[..]};
    if Hash:hash(key, keySeed) != 0x0E174566288D4703u64 { return 3; }
    if hashSeed() != keySeed || containerSeed() != keySeed { return 4; }
    if draws() != 6 { return 5; }
    return 0;
}'''
    image = isolated_root / "shared-state.exe"
    build = check_process.run([installed, *DISABLE_UNUSED, header, "--literal-code", source, "--emit", f"exe={image}"],
                               cwd=isolated_root, capture_output=True, timeout=30)
    check(build.returncode == 0 and not build.stdout and not build.stderr,
          (build.stdout + build.stderr).decode("utf-8", errors="replace"))
    result = check_process.run([image], cwd=isolated_root, capture_output=True, timeout=10)
    check(result.returncode == 0 and not result.stdout and not result.stderr,
          f"hash process state: exit {result.returncode}, stdout {result.stdout!r}, stderr {result.stderr!r}")


def run_native(compiler: Path, directory: Path, flags: tuple[str, ...]) -> None:
    with TemporaryDirectory(dir=directory) as temporary:
        native(compiler, Path(temporary), flags)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    add_jobs(parser)
    options = parser.parse_args(namespace=Options())
    executable = options.executable.resolve()
    runner = CheckRunner(options.jobs)
    with TemporaryDirectory(dir=executable.parent) as temporary:
        root = Path(temporary)
        runner.run([
            ("default", partial(run_native, executable, root, ())),
            ("optimized", partial(run_native, executable, root, ("-O2",))),
            ("no-wrappable-checks", partial(run_native, executable, root, ("--no-wrappable-checks",))),
            ("incompatible-string-ordering", partial(invalid_ordering, executable, root)),
            ("shared-state-across-modules", partial(seed_across_modules, executable, root)),
            isolated(check_type_names, executable),
            isolated(check_reflection_rejections, executable),
        ])
        runner.finish()
    print("passed standard value ownership, numeric traits, 64 SipHash vectors, seeded hashing and byte ordering")


if __name__ == "__main__":
    main()