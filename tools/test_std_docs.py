"""Compile and run every AOO code block in the shipped standard library's docs.

Examples are main-body fragments with optional leading imports. Use "// standalone"
for a complete program. Each example must check its result (for example, return
a nonzero status on failure), or specify expected output or a nonzero exit.
Use one "// stdout: text" or "// stderr: text" per expected line, "// exit: N"
for an expected status other than 0, and "// stdin: text" or "// arg: text"
for each input line or argument. Text after the colon is literal UTF-8.
Use "// exit: nonzero" when the status depends on the platform.
"""

import argparse
from collections import defaultdict
from collections.abc import Iterator, Sequence
from dataclasses import dataclass
from functools import partial
from pathlib import Path
import re
import subprocess
import sys
from tempfile import TemporaryDirectory
from typing import Literal

import check_process
from check_runner import CheckRunner, add_jobs
from stage_schema import records
from test_frontend import TRIVIA, parse_token


ROOT = Path(__file__).resolve().parents[1]
LIBRARY = ROOT / "std"
FENCE = re.compile(r"^( {0,3})(`{3,}|~{3,})(.*)$")
QUOTE = re.compile(r"^ {0,3}>[ \t]?")
LIST_ITEM = re.compile(r"^( {0,3})(?:[-+*]|[0-9]{1,9}[.)])(?: +|$)")
IMPORT = re.compile(r'(?:[ \t\r\n]|//[^\n]*|/\*.*?\*/)*\bimport\s+(?:[^;"]|"[^"\n]*")*?;[ \t]*(?://[^\n]*)?(?:\n|$)', re.DOTALL)
DIRECTIVE = re.compile(r"^[ \t]*// (stdout|stderr|stdin|arg|exit): ?(.*)$")
ASSERTION = re.compile(r"\b(?:if|else|match)\b[\s\S]*?\breturn\s+[1-9][0-9]*\s*;")


class Options(argparse.Namespace):
    executable: Path
    jobs: int


@dataclass(frozen=True)
class DocLine:
    number: int
    column: int
    text: str

    def trim(self, width: int) -> "DocLine":
        return DocLine(self.number, self.column + width, self.text[width:])


@dataclass(frozen=True)
class Example:
    source: Path
    opening: int
    lines: list[DocLine]

    @property
    def location(self) -> str:
        return f"{self.source.relative_to(ROOT).as_posix()}:{self.opening}"


@dataclass(frozen=True)
class Expectations:
    status: int | Literal["nonzero"]
    stdout: bytes
    stderr: bytes
    stdin: bytes
    args: list[str]


def doc_groups(data: bytes, spans: Sequence[tuple[int, int]]) -> Iterator[list[DocLine]]:
    """A token ends a documentation text. Blank lines and other trivia do not."""
    for begin, end in spans:
        group: list[DocLine] = []
        for trivia in TRIVIA.finditer(data, begin, end):
            content = trivia[0]
            if not content.startswith(b"///") or content.startswith(b"////"):
                continue
            offset = trivia.start()
            line_start = data.rfind(b"\n", 0, offset) + 1
            prefix = 4 if content.startswith(b"/// ") else 3
            column = len(data[line_start:offset].decode("utf-8")) + prefix + 1
            group.append(DocLine(data.count(b"\n", 0, offset) + 1, column,
                                 content[prefix:].removesuffix(b"\r").decode("utf-8")))
        if group:
            yield group


def code_blocks(path: Path, lines: list[DocLine]) -> Iterator[Example]:
    """Read fenced and indented code, retaining the line associated with each byte."""
    index = 0
    paragraph = False
    while index < len(lines):
        line = lines[index]
        index += 1
        if not line.text.strip():
            paragraph = False
            continue
        if quote := QUOTE.match(line.text):
            quoted = [line.trim(quote.end())]
            while index < len(lines) and (quote := QUOTE.match(lines[index].text)):
                quoted.append(lines[index].trim(quote.end()))
                index += 1
            yield from code_blocks(path, quoted)
            paragraph = False
            continue
        if item := LIST_ITEM.match(line.text):
            margin = item.end()
            items = [line.trim(margin)]
            while index < len(lines):
                continuation = lines[index]
                if continuation.text.strip() and not continuation.text.startswith(" " * margin):
                    break
                items.append(continuation.trim(min(margin, len(continuation.text))))
                index += 1
            yield from code_blocks(path, items)
            paragraph = False
            continue
        if (opening := FENCE.match(line.text)) and (not opening[2].startswith("`") or "`" not in opening[3]):
            indent = len(opening[1])
            delimiter = opening[2]
            info = opening[3].strip().split(maxsplit=1)
            example: list[DocLine] = []
            while index < len(lines):
                body = lines[index]
                index += 1
                close = FENCE.match(body.text)
                if close and close[2].startswith(delimiter) and not close[3].strip():
                    break
                leading = len(body.text) - len(body.text.lstrip(" "))
                example.append(body.trim(min(indent, leading)))
            if not info or info[0] == "aoo":
                yield Example(path, line.number, example)
            paragraph = False
            continue
        if not paragraph and line.text.startswith(("    ", "\t")):
            indented = [line.trim(1 if line.text.startswith("\t") else 4)]
            while index < len(lines):
                body = lines[index]
                if not body.text.startswith(("    ", "\t")) and body.text.strip():
                    break
                trim = 1 if body.text.startswith("\t") else min(4, len(body.text))
                indented.append(body.trim(trim))
                index += 1
            while indented and not indented[-1].text.strip():
                indented.pop()
            yield Example(path, line.number, indented)
            continue
        paragraph = True


def verify_compiler(result: subprocess.CompletedProcess[bytes], location: str, generated: Path | None = None,
                    lines: Sequence[DocLine | None] = ()) -> None:
    if result.returncode == 0 and not result.stderr:
        return
    diagnostics = result.stderr.decode("utf-8", errors="replace").strip()
    if generated is not None:
        pattern = re.compile(rf"{re.escape(str(generated))}:(\d+):(\d+)")

        def original(match: re.Match[str]) -> str:
            line = int(match[1])
            if 0 < line <= len(lines) and (source := lines[line - 1]) is not None:
                return f"{location.rsplit(':', 1)[0]}:{source.number}:{source.column + int(match[2]) - 1}"
            return location

        diagnostics = pattern.sub(original, diagnostics.replace(generated.as_posix(), str(generated)))
    raise ValueError(f"{location}: compiler exited with {result.returncode}\n{diagnostics}")


def extract(executable: Path, temporary: Path) -> list[Example]:
    """Use lexer trivia to avoid interpreting comments in literals or block comments."""
    result = check_process.run([executable, "--literal-code", "i32 main() => 0;", "--emit", "token",
                                "--emit", f"names={temporary / 'std.names'}", "--emit", f"types={temporary / 'std.types'}"],
                               cwd=temporary, capture_output=True, timeout=120)
    verify_compiler(result, "std/ documentation and links")
    print("Standard library documentation and links: no compiler warnings")
    spans: defaultdict[Path, list[tuple[int, int]]] = defaultdict(list)
    for row in records("token", result.stdout):
        token = parse_token(row)
        if token["file"] == "<literal-code>":
            continue
        path = Path(token["file"]).resolve()
        if not path.is_relative_to(LIBRARY):
            raise ValueError(f"standard library was loaded from outside the checkout: {path}")
        spans[path].append((token["leadingBegin"], token["leadingEnd"]))
        if token["trailingBegin"] != token["trailingEnd"]:
            spans[path].append((token["trailingBegin"], token["trailingEnd"]))
    paths = set(LIBRARY.rglob("*.aoo"))
    if paths != spans.keys():
        missing = ", ".join(path.relative_to(ROOT).as_posix() for path in sorted(paths - spans.keys()))
        raise ValueError(f"compiler token dump did not cover every standard library source: {missing}")
    return [example for path in sorted(paths)
            for group in doc_groups(path.read_bytes(), spans[path])
            for example in code_blocks(path, group)]


def expectations(example: Example) -> Expectations:
    values: defaultdict[str, list[str]] = defaultdict(list)
    for line in example.lines:
        if marker := DIRECTIVE.fullmatch(line.text):
            values[marker[1]].append(marker[2])
    if len(values["exit"]) > 1:
        raise ValueError(f"{example.location}: several expected exit codes")
    exit_text = values["exit"][0] if values["exit"] else "0"
    status = "nonzero" if exit_text == "nonzero" else int(exit_text)
    if not (status or values["stdout"] or values["stderr"]):
        code = "\n".join(line.text for line in example.lines if not line.text.lstrip().startswith("//"))
        if not ASSERTION.search(code):
            raise ValueError(f"{example.location}: add a result assertion or an output expectation")

    def stream(name: str) -> bytes:
        return "".join(f"{line}\n" for line in values[name]).encode("utf-8")

    return Expectations(status, stream("stdout"), stream("stderr"), stream("stdin"), values["arg"])


def program(example: Example) -> list[DocLine | str]:
    source = "\n".join(line.text for line in example.lines) + "\n"
    if any(line.text.strip() == "// standalone" for line in example.lines):
        return list(example.lines)
    offset = 0
    while match := IMPORT.match(source, offset):
        offset = match.end()
    imports = source.count("\n", 0, offset)
    return [*example.lines[:imports], "i32 main() {", *example.lines[imports:], "return 0;", "}"]


def check_example(executable: Path, temporary: Path, example: Example) -> tuple[int, int]:
    expected = expectations(example)
    lines = program(example)
    compiled = executed = 0
    with TemporaryDirectory(dir=temporary) as directory:
        cwd = Path(directory)
        source = cwd / "example.aoo"
        source.write_text("\n".join(line.text if isinstance(line, DocLine) else line for line in lines),
                          encoding="utf-8", newline="\n")
        input_file = cwd / "input"
        input_file.write_bytes(expected.stdin)
        for flags in ((), ("-O2",)):
            mode = flags[0] if flags else "default"
            work = cwd / mode
            work.mkdir()
            image = work / "example.exe"
            result = check_process.run([executable, source, "--emit", f"exe={image}", *flags],
                                       cwd=work, capture_output=True, timeout=120)
            verify_compiler(result, example.location,
                            source, [line if isinstance(line, DocLine) else None for line in lines])
            compiled += 1
            with input_file.open("rb") as stdin:
                with check_process.popen([image, *expected.args], cwd=work, stdin=stdin,
                                         stdout=subprocess.PIPE, stderr=subprocess.PIPE) as child:
                    stdout, stderr = child.communicate(timeout=20)
                    status = child.returncode
            actual = status, stdout.replace(b"\r\n", b"\n"), stderr.replace(b"\r\n", b"\n")
            wanted = expected.status, expected.stdout, expected.stderr
            status_matches = status != 0 if expected.status == "nonzero" else status == expected.status
            if not status_matches or actual[1:] != wanted[1:]:
                raise ValueError(f"{example.location} ({mode}): expected exit/stdout/stderr {wanted!r}, got {actual!r}")
            executed += 1
    return compiled, executed


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path, help="path to the built aoo executable")
    add_jobs(parser)
    options = parser.parse_args(namespace=Options())
    executable = options.executable.resolve()
    if not executable.is_file():
        parser.error(f"executable not found: {executable}")

    runner = CheckRunner(options.jobs)
    with TemporaryDirectory(dir=executable.parent) as directory:
        temporary = Path(directory)
        examples = extract(executable, temporary)
        print(f"Extracted {len(examples)} standard library documentation examples", flush=True)
        if not examples:
            raise ValueError("std/: no documentation examples found")
        results = runner.run((example.location, partial(check_example, executable, temporary, example))
                             for example in examples)
        print(f"Passed {len(results)} examples with {sum(count for count, _ in results)} compilations "
              f"and {sum(count for _, count in results)} executions (default and -O2)")
        runner.finish()
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, ValueError, subprocess.TimeoutExpired) as error:
        print(f"FAIL {error}", file=sys.stderr)
        raise SystemExit(1) from None
    except KeyboardInterrupt:
        raise SystemExit(130) from None