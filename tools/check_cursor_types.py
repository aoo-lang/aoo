"""Compare full and cursor-local expression facts for each source body using the Debug server."""

from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import re
from typing import cast

from lsp_checks.client import Message, server

Fact = tuple[int | None, int, int, int, str, str, int, bool]


def position(payload: bytes, at: int) -> dict[str, int]:
    return {"line": payload.count(b"\n", 0, at),
            "character": len(payload[payload.rfind(b"\n", 0, at) + 1:at].decode("utf-8").encode("utf-16-le")) // 2}


def compare(compiler: Path, root: Path, source: Path) -> tuple[int, int, list[str]]:
    source_bytes = source.read_bytes()
    payload = source_bytes.decode("utf-8")
    document = {"uri": source.as_uri()}
    mismatches: list[str] = []
    count = 0
    program: Message = {"name": source.stem, "arguments": [str(source)]}
    with server(compiler, root, [program]) as client:
        client.timeout = 120
        client.open(source, payload)
        client.diagnostics(source)
        full: Message = client.request("aoo/cursorTypes", textDocument=document, position={"line": 0, "character": 0}, full=True)
        # The file can refer to other inputs that belong to a named native fixture.
        if not full:
            return 0, 0, [f"{source.name}: full type snapshot unavailable"]
        full_facts = [cast(Fact, tuple(fact)) for fact in full["facts"]]
        bodies = [cast(tuple[int, int, int], tuple(body)) for body in full["bodies"]]
        for body, begin, end in bodies:
            cursor: Message = client.request("aoo/cursorTypes", textDocument=document, position=position(source_bytes, begin))
            if not cursor:
                mismatches.append(f"{source.name}@{begin}: cursor type snapshot unavailable")
                continue
            local_facts = [cast(Fact, tuple(fact)) for fact in cursor["facts"]]
            actual = {(owner, expr, symbolic): (value, expected, category)
                      for owner, expr, at, finish, value, expected, category, symbolic in local_facts
                      if begin <= at and finish <= end and owner in (None, body)}
            for owner, expr, at, finish, value, expected, category, symbolic in full_facts:
                if not (begin <= at and finish <= end and owner in (None, body)):
                    continue
                if value in {"deferred", "error", "auto"}:
                    continue
                key = (owner, expr, symbolic)
                count += 1
                wanted = (value, expected, category)
                got = actual.get(key)
                if got != wanted:
                    mismatches.append(f"{source.name}@{at}, expr {expr}: {wanted!r} != {got!r}")
    return len(bodies), count, mismatches


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("compiler", type=Path)
    parser.add_argument("files", type=Path, nargs="*")
    parser.add_argument("-j", type=int, default=12)
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    files: list[Path] = [file.resolve() for file in args.files] if args.files else [
        path for path in sorted((root / "tools/run").glob("*.aoo"))
        if re.search(rb"\bimport\s+(?:module\s+)?std(?::|\b)", path.read_bytes())
    ]
    compiler = args.compiler.resolve()
    bodies = facts = failures = 0
    with ThreadPoolExecutor(max_workers=args.j) as workers:
        for source, (file_bodies, file_facts, problems) in zip(files, workers.map(lambda source: compare(compiler, root, source), files)):
            bodies += file_bodies
            facts += file_facts
            failures += len(problems)
            print(f"{source.name}: {file_bodies} bodies, {file_facts} facts, {len(problems)} mismatches", flush=True)
            for problem in problems:
                print(f"  {problem}", flush=True)
    print(f"{len(files)} programs, {bodies} bodies, {facts} facts, {failures} mismatches")
    return int(failures != 0)


if __name__ == "__main__":
    raise SystemExit(main())