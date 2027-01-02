from __future__ import annotations

import os
import re
from pathlib import Path
from typing import Any

from test_frontend import check

from .client import Message, Client, server, units


def c_headers(compiler: Path, root: Path) -> None:
    app = root / "native.aoo"
    header = root / "inc" / "helper.h"
    header.parent.mkdir()
    header.write_bytes(b"int answer(void);")
    (root / "api.h").write_bytes(b"#include <helper.h>\n#ifndef READY\n#error missing definition\n#endif")
    program: Message = {"name": "native", "arguments": ["native.aoo", "--no-std", "api.h", "-I", "inc", "-DREADY=1"]}
    with server(compiler, root, [program]) as client:
        client.open(app, 'import "C":answer; i32 main() => answer();')
        check(not client.diagnostics(app), "missing header search path or definition")
        prefix = "/* 中😺 */ int x = "
        client.open(header, "#warning check\n" + prefix + ";")
        items = client.diagnostics(header)
        check([d["severity"] for d in items] == [2, 1], repr(items))
        check(all(d["code"].startswith("c.") for d in items), repr(items))
        check(items[1]["range"]["start"] == {"line": 1, "character": units(prefix)}, repr(items))
        check(client.diagnostics(app), "invalid header did not affect the program")
        client.edit(header, 2, "int answer(void);")
        check(not client.diagnostics(header, 2) and not client.diagnostics(app), "header fix was ignored")
        info = client.request("aoo/programs", uri=app.as_uri(), forRun=True)
        check(set(info["files"]) == {app.as_uri(), header.as_uri()}, f"missing transitive header: {info}")
        client.edit(header, 3, "#error\nint answer(void);")
        empty, = client.diagnostics(header, 3)
        check(empty["severity"] == 1 and empty["code"].startswith("c.") and empty["message"] == empty["code"], repr(empty))


def crt_header_configuration(compiler: Path, root: Path) -> None:
    app = root / "crt.aoo"
    header = root / "crt.h"
    header.write_text("#ifdef _DLL\nunsigned short crt_value(void);\n#else\nunsigned char crt_value(void);\n#endif",
                      encoding="utf8")
    source = 'import "C":crt_value;\ni32 main() => crt_value() as i32;'
    base = [app.name, header.name, "--no-std"]
    with server(compiler, root, [{"name": "crt", "arguments": base}]) as client:
        client.open(app, source)
        check(not client.diagnostics(app), "The default C header translation reported errors")

        def run_arguments() -> list[str]:
            return client.request("aoo/programs", uri=app.as_uri(), forRun=True)["arguments"]

        def c_decl() -> str:
            answer = client.request("textDocument/hover", textDocument={"uri": app.as_uri()},
                                    position={"line": 1, "character": len("i32 main() => ")})
            contents = answer["contents"]
            return "\n".join(contents) if isinstance(contents, list) else contents["value"]

        default = run_arguments()
        check("--crt" not in default and "--windows-subsystem" not in default, repr(default))
        check("unsigned char crt_value" in c_decl(), c_decl())

        for mode, expected in (("dynamic", "unsigned short"), ("static", "unsigned char")):
            args = [*base, "--crt", mode, "--windows-subsystem", "windows"]
            client.send("workspace/didChangeConfiguration", {"settings": {"aoo": {
                "programs": [{"name": "crt", "arguments": args}],
            }}})
            run = run_arguments()
            check(run[run.index("--crt") + 1] == mode and run[run.index("--windows-subsystem") + 1] == "windows", repr(run))
            declaration = c_decl()
            check(expected + " crt_value" in declaration, declaration)


def cached_header_dependencies(compiler: Path, root: Path) -> None:
    app, entry = root / "cache-deps.aoo", root / "cache-deps.h"
    low, high = root / "cache-low", root / "cache-high"
    low.mkdir()
    dependency = low / "choice.h"
    header = b"#warning same on warm pass\nint answer(void);\nint another(void);\n"
    dependency.write_bytes(header)
    includes = b'#include <choice.h>\n#if __has_include("extra.h")\n#include "extra.h"\n#endif\n'
    entry.write_bytes(includes)
    log = root / "cache-deps.log"
    programs = [{"name": "cache-deps", "arguments": [
        app.name, entry.name, "--no-std", "-I", high.name, "-I", low.name,
    ]}]

    def code(name: str, version: int) -> str:
        return f'import "C":{name}; i32 main() => {name}(); // revision {version}'

    with server(compiler, root, programs, log=log) as client:
        def hover(name: str, version: int) -> Any:
            source = code(name, version)
            return client.request("textDocument/hover", textDocument={"uri": app.as_uri()},
                                  position={"line": 0, "character": source.rindex(name)})

        def edit(name: str, version: int) -> list[Message]:
            client.edit(app, version, code(name, version))
            return client.diagnostics(app, version)

        client.open(app, code("answer", 1))
        old = hover("answer", 1)
        check(old and "answer" in str(old), repr(old))
        check(not client.diagnostics(app), "cold pass failed")
        warnings = client.diagnostics(dependency, None)
        check(len(warnings) == 1 and warnings[0]["severity"] == 2, repr(warnings))
        check(not edit("answer", 2) and hover("answer", 2) == old, "warm pass changed the known hover")
        check(client.diagnostics(dependency, None) == warnings, "cache lost previous Clang warnings")
        check(not edit("another", 3) and "another" in str(hover("another", 3)), "translator reused the old imports")
        client.diagnostics(dependency, None)

        # No watched-file notifications. Preserve length and mtime across the edit.
        before = dependency.stat()
        dependency.write_bytes(header.replace(b"answer", b"absent"))
        os.utime(dependency, ns=(before.st_atime_ns, before.st_mtime_ns))
        after = dependency.stat()
        check((before.st_size, before.st_mtime_ns) == (after.st_size, after.st_mtime_ns), "test metadata changed")
        check(any(item["code"] == "resolve.c-declaration" for item in edit("answer", 4)), "unchanged metadata masked changed bytes")
        client.diagnostics(dependency, None)

        high.mkdir()
        (high / "choice.h").write_bytes(b"int answer(void);\n")
        check(not edit("answer", 5), "the newly created search directory did not shadow the fallback")
        client.diagnostics(dependency, None)
        (root / "extra.h").write_bytes(b"int extra(void);\n")
        check(not edit("extra", 6) and "extra" in str(hover("extra", 6)), "a previous negative __has_include answer persisted")

        # Adding an overlay must change the Clang input and should still allow
        # reusing its parsed result on later AOO-only edits.
        shadow = high / "choice.h"
        client.open(shadow, "int overlay(void);")
        check(any(item["code"] == "resolve.c-declaration" for item in edit("answer", 7)), "the unsaved overlay was ignored")
        check(not edit("overlay", 8) and "overlay" in str(hover("overlay", 8)), "the warm overlay was not translated")
        info = client.request("aoo/programs", uri=app.as_uri(), forRun=True)
        check(shadow.as_uri() in info["files"], repr(info))
        client.close(shadow)
        check(not edit("answer", 9), "closing the overlay did not restore the disk declaration")
        entry.write_bytes(b"#error broken header\n")
        for version in (10, 11):
            check(any(item["code"] == "resolve.c-declaration" for item in edit("answer", version)),
                  "a failed parse exposed the previously cached declaration")
            errors = client.diagnostics(entry, None)
            check(any("broken header" in item["message"] for item in errors), repr(errors))
        entry.write_bytes(includes)
        check(not edit("answer", 12), "repairing the header did not restore imports")

    lines = log.read_text(encoding="utf-8")
    check(lines.count("C headers cache=hit") >= 3 and lines.count("C headers cache=invalidated") >= 3
          and lines.count("C headers cache=bypass") == 2, lines)


def shared_header_cache(compiler: Path, root: Path) -> None:
    header, clock = root / "cache-shared.h", root / "cache-clock.h"
    header.write_bytes(b"int answer(void);\n#ifdef DIFFERENT\nint isolated(void);\n#endif\n")
    clock.write_bytes(b"#define CLOCK __TIME__\nstatic const char now[] = CLOCK;\nint answer(void);\n")
    shared = [root / f"cache-shared{i}.aoo" for i in range(20)]
    distinct = [root / f"cache-distinct{i}.aoo" for i in range(8)]
    timed = root / "cache-clock.aoo"
    programs = [
        {"name": path.stem, "arguments": [path.name, header.name, "--no-std"]} for path in shared
    ] + [
        {"name": path.stem, "arguments": [path.name, header.name, "--no-std", f"-DDIFFERENT={i}"]}
        for i, path in enumerate(distinct)
    ] + [{"name": timed.stem, "arguments": [timed.name, clock.name, "--no-std"]}]
    log = root / "cache-shared.log"

    def open_program(client: Client, path: Path, name: str) -> None:
        text = f'import "C":{name}; i32 main() => {name}();'
        client.open(path, text)
        check(not client.diagnostics(path), f"bad result for {path.name}")

    def events() -> list[str]:
        return re.findall(r"C headers cache=\w+.*", log.read_text(encoding="utf-8"))

    with server(compiler, root, programs, log=log) as client:
        for path in shared:
            open_program(client, path, "answer")
        cold_and_shared = events()
        check(len(cold_and_shared) == 20 and "cache=miss" in cold_and_shared[0] and
              all("cache=hit" in line for line in cold_and_shared[1:]), repr(cold_and_shared))
        for path in distinct:
            open_program(client, path, "isolated")
        check(any("entries=8" in line and "evictions=1" in line for line in events()), repr(events()))
        text = 'import "C":answer; i32 main() => answer();'
        client.edit(shared[0], 2, text + " // after eviction")
        check(not client.diagnostics(shared[0], 2) and "cache=miss" in events()[-1], repr(events()))
        open_program(client, timed, "answer")
        client.edit(timed, 2, text + " // clock")
        check(not client.diagnostics(timed, 2), "time macro bypass changed the result")
        check(all("cache=bypass" in line for line in events()[-2:]), repr(events()[-2:]))


def header_case(compiler: Path, root: Path) -> None:
    if not root.drive:
        return
    # VS Code sends a lower-case drive even if the include directory uses an upper-case one.
    root = Path(root.anchor.lower(), *root.parts[1:]) / "case"
    app = root / "main.aoo"
    header = root / "Inc" / "h.h"
    header.parent.mkdir(parents=True)
    header.write_bytes(b"int answer(void);")
    (root / "api.h").write_bytes(b"#include <h.h>")
    upper = Path(root.anchor.upper(), *header.parent.parts[1:])
    for include in ("Inc", "inc", header.parent.as_posix(), upper.as_posix()):
        program: Message = {"name": "case", "arguments": ["main.aoo", "api.h", "-I", include]}
        with server(compiler, root, [program]) as client:
            client.open(app, 'import "C":answer; i32 main() => answer();')
            check(not client.diagnostics(app), f"-I {include}: disk header not found")
            client.open(header, header.read_text("utf-8"))
            check(not client.diagnostics(app), f"-I {include}: opening the header changed the program")
            client.edit(header, 2, "int renamed(void);")
            items = client.diagnostics(app)
            check(any(d["code"] == "resolve.c-declaration" for d in items), f"-I {include}: edit ignored: {items}")
            client.close(header)
            check(not client.diagnostics(app), f"-I {include}: closing did not restore the disk header")