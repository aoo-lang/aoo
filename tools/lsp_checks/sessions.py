from __future__ import annotations

from collections import Counter
from pathlib import Path

import check_process
from test_frontend import ROOT, check

from .client import Message, server, units, compare


def subcommand(compiler: Path, root: Path) -> None:
    folder = root / "lsp"
    folder.mkdir()
    (folder / "main.aoo").write_bytes(b"i32 main() => 42;")
    for args in (["./lsp", "--emit", "types"], ["--emit", "types", "lsp"]):
        output = check_process.run([compiler, *args, "--no-std"], cwd=root, capture_output=True, timeout=10, check=True)
        check(b"main.aoo" in output.stdout and not output.stderr, repr(output))
    for option in ("-h", "--help"):
        result = check_process.run([compiler, "lsp", option], cwd=root, capture_output=True, timeout=10, check=True)
        help_text = result.stdout.decode()
        check(not result.stderr and help_text.splitlines()[0] == "Usage: aoo lsp [--stdio]", repr(result))
        check("OPTIONS:" in help_text and "-h, --help" in help_text and "for editors" in help_text, help_text)
        check("Accepted for compatibility. The language server always uses standard input and output, with or without this option."
              in " ".join(help_text.split()), help_text)
    with server(compiler, root, stdio=True) as client:
        check(client.capabilities["documentHighlightProvider"], repr(client.capabilities))
    for args in (["--emit", "types"], ["--stdio", "--stdio"], ["--help", "--stdio"]):
        invalid = check_process.run([compiler, "lsp", *args], cwd=root, capture_output=True, timeout=10, check=False)
        check(invalid.returncode == 1 and not invalid.stdout
              and invalid.stderr.splitlines() == [b"Usage: aoo lsp [--stdio]"], repr(invalid))


def single_file(compiler: Path, root: Path) -> None:
    path = root / "源 #%.aoo"
    code = ("void* plain(void!* x) => x;\r\ni32 main() {\r\n"
            "    /* 😺中文 */ u8 a = 1; u8 a = 2; return missing;\r\n}")
    path.write_bytes(code.encode())
    with server(compiler, root) as client:
        client.channel.write(b"Content-Length: 1\r\n\r\n{")
        client.channel.flush()
        malformed = check_process.receive(client.inbox, 10)
        check(not isinstance(malformed, Exception) and malformed["error"]["code"] == -32700, repr(malformed))
        client.open(path, code)
        items = client.diagnostics(path)
        compare(compiler, path, items)
        shadowing = next(d for d in items if d["code"] == "resolve.shadowing")
        check("Previous binding" not in shadowing["message"] and str(path) not in shadowing["message"], repr(shadowing))
        check(shadowing["relatedInformation"][0]["message"] == "Previous binding", repr(shadowing))
        previous = shadowing["relatedInformation"][0]["location"]
        check(previous["uri"] == path.as_uri(), repr(previous))
        check(previous["range"]["start"]["character"] == units("    /* 😺中文 */ u8 "), repr(previous))
        check(any(d["severity"] == 2 for d in items), "warning missing")
        client.edit(path, 2, "i32 main(")
        client.edit(path, 3, "i32 main() => 42;")
        prefix = "i32 main() => /* 😺 */ "
        client.edit(path, 4, prefix + "bad;")
        client.edit(path, 3, "stale")
        items = client.diagnostics(path, 4)
        span = {"start": {"line": 0, "character": units(prefix)}, "end": {"line": 0, "character": units(prefix) + 3}}
        check(len(items) == 1 and items[0]["range"] == span, repr(items))
        client.edit(path, 5, "42", span)
        check(not client.diagnostics(path, 5), "unsaved fix was ignored")
        client.edit(path, 6, "i32 main() { i32 x = 42; ~x; return x; }")
        check([d["code"] for d in client.diagnostics(path, 6)] == ["own.use-void"], "missing MIR diagnostic")
        check(path.read_bytes() == code.encode(), "edited the disk file")
        client.close(path)
        check(not client.diagnostics(path, None), "diagnostics survived close")
        for example in ("trait_pointer", "parameters_and_pointers"):
            path = ROOT / "tests" / "examples" / f"{example}.aoo"
            client.open(path, path.read_bytes().decode())
            compare(compiler, path, client.diagnostics(path))
            client.close(path)
            check(not client.diagnostics(path, None), "diagnostics survived close")


def standard_library(compiler: Path) -> None:
    cases = (
        ("io/print.aoo", "std:io", (), ("format", "internal")),
        ("memory.aoo", "std:memory", ("malloc", "free"), ()),
        ("std.aoo", "std", ("_set_abort_behavior", "abort", "aoo_stderr", "aoo_stdout", "fflush"), ("io", "io", "internal")),
    )
    for name, module, c_declarations, disabled_imports in cases:
        relative = Path("std") / name
        path = ROOT / relative
        result = check_process.run([compiler, "--emit", "types", relative], cwd=ROOT, capture_output=True, timeout=20)
        check(result.returncode == 0 and result.stdout and not result.stderr, f"{path}: {result.stderr.decode()}")
        with server(compiler, ROOT) as client:
            client.open(path, path.read_text("utf-8"))
            items = client.diagnostics(path)
            check(not items, f"{path}: {items}")
            for flags in (["--no-std"], ["--no-std-module", module]):
                program: Message = {"name": "without-std", "arguments": [str(relative), *flags]}
                client.send("workspace/didChangeConfiguration", {"settings": {"programs": [program]}})
                items = client.diagnostics(path)
                expected = Counter(
                    ("resolve.c-declaration", f"The C headers provide no importable declaration named `{symbol}`.")
                    for symbol in c_declarations
                )
                if name == "io/print.aoo":
                    expected[("resolve.missing-export", "Module `std:io` does not export `ByteSink`.")] += 1
                if flags == ["--no-std"]:
                    expected.update(("resolve.unknown-module", f"No such module `{name}`.") for name in disabled_imports)
                actual = Counter((d["code"], d["message"]) for d in items if d["severity"] == 1 and d["code"].startswith("resolve."))
                check(actual == expected, f"{path} {flags}: {actual} != {expected}")
                compare(compiler, path, items, *flags, allow_other_files=True)


def multiple_files(compiler: Path, root: Path) -> None:
    app = root / "app.aoo"
    dep = root / "src" / "nested" / "lib.aoo"
    dep.parent.mkdir(parents=True)
    code = "import math:answer;\ni32 main() => answer();"
    source = "module math;\nexport i32 answer() => 42;"
    dep.write_bytes(source.encode())
    app.write_bytes(code.encode())
    first: Message = {"name": "z-main", "arguments": ["app.aoo", "src", "--no-std", "--emit", "mir=ignored.jsonl", "-O2"]}
    second: Message = {"name": "a-alone", "arguments": ["app.aoo", "--no-std"]}
    with server(compiler, root, [first, second]) as client:
        client.open(app, code)
        info = client.request("aoo/programs", uri=app.as_uri(), forRun=True)
        check(info["selected"] == "z-main" and info["programs"] == ["z-main", "a-alone"], repr(info))
        check("mir=ignored.jsonl" not in info["arguments"] and "--no-std" in info["arguments"], repr(info))
        check(not client.diagnostics(app), "failed to resolve the recursive input")
        client.open(dep, source.replace("answer", "different"))
        check(bool(client.diagnostics(app)), "unsaved library did not invalidate the caller")
        check(not client.diagnostics(dep), "library has errors")
        client.close(dep)
        check(not client.diagnostics(app), "library did not revert to disk on close")
        client.request("aoo/selectProgram", uri=app.as_uri(), name="a-alone")
        items = client.diagnostics(app)
        check(items, "switching programs failed")
        compare(compiler, app, items, "--no-std")
        client.send("workspace/didChangeConfiguration", {"settings": {"aoo": {"programs": [first]}}})
        check(not client.diagnostics(app), "configuration did not refresh the program")
        dep.write_bytes(source.replace("answer", "gone").encode())
        client.send("workspace/didChangeWatchedFiles", {"changes": [{"uri": dep.as_uri(), "type": 2}]})
        check(bool(client.diagnostics(app)), "on-disk dependency change was ignored")
        check(not (root / "ignored.jsonl").exists(), "analyzing the program created compiler output")