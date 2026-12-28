from __future__ import annotations

from pathlib import Path

import check_process
from lsp_checks.client import Message, server
from test_frontend import check, run

from .support import MARKDOWN, Token, definition, hover, point, span, token_map


def module_and_variable(compiler: Path, root: Path) -> None:
    library = root / "channel.aoo"
    source = """module probe:channel;
export type Reader { public i32 value; }
export Reader read() => {value = 3};"""
    library.write_text(source, encoding="utf-8")
    path = root / "module_variable.aoo"
    code = """import module probe:channel as io;
type Socket {
    public i32 value;
    public Socket new() => {value = 5};
}
enum Signal { Go, Stop }
i32 inspect(Socket io) {
    io:Reader reader = io:read();
    Socket local = (io):new();
    Socket typed = type(io):new();
    return io.value + reader.value + local.value + typed.value + (io:type:size as i32) - 4;
}
usize variants(Signal io) => io:enum:variants:len;
i32 main() => inspect(Socket:new()) - 18;"""
    path.write_text(code, encoding="utf-8")
    exe = root / ("module_variable.exe" if compiler.suffix == ".exe" else "module_variable")
    for flags in ((), ("-O2",)):
        compiled = run(compiler, "--no-std", library, path, *flags, "--emit", f"exe={exe}")
        check(compiled.returncode == 0 and not compiled.stderr, compiled.stderr.decode("utf-8"))
        result = check_process.run([exe], capture_output=True, timeout=20, check=False)
        check(result.returncode == 0 and not result.stdout and not result.stderr, repr(result))

    uri = path.as_uri()
    doc = {"uri": uri}
    program: Message = {"name": "module and variable", "arguments": [path.name, library.name, "--no-std"]}
    parameter = code.index("Socket io") + len("Socket ")
    module_sites = [code.index("io:Reader"), code.index("io:read")]
    local_sites = [code.index("(io):new") + 1, code.index("type(io)") + 5, code.index("io:type"), code.index("io.value")]
    enum_parameter = code.index("Signal io") + len("Signal ")
    enum_use = code.index("io:enum")

    def local_location(at: int) -> Message:
        return {"uri": uri, "range": span(code, at, "io")}

    module_location = {"uri": library.as_uri(), "range": span(source, source.index("channel"), "channel")}
    with server(compiler, root, [program], capabilities=MARKDOWN, stdio=True) as client:
        client.open(path, code)
        check(not (issues := client.diagnostics(path)), repr(issues))
        semantic = token_map(client, uri, code)
        for sites, destination, kind, signature in (
            (module_sites, module_location, "namespace", "(alias = probe:channel) module io"),
            (local_sites, local_location(parameter), "aooConstant", "Socket io"),
            ([enum_use], local_location(enum_parameter), "aooConstant", "Signal io"),
        ):
            for at in sites:
                check(definition(client, uri, code, at) == destination, f"{kind} jump at byte {at}")
                hover(client, uri, code, at, "io", signature)
                pos = point(code, at)
                check(semantic.get((pos["line"], pos["character"])) == Token("io", kind, False), f"{kind} token at {pos}")
            refs = client.request("textDocument/references", textDocument=doc, position=point(code, sites[0]),
                                  context={"includeDeclaration": True})
            expected = [destination, *(local_location(at) for at in sites)]
            if kind == "namespace":
                expected.append({"uri": uri, "range": span(code, code.index("channel"), "channel")})
                expected.append(local_location(code.index("as io") + len("as ")))
            check(len(refs) == len(expected) and all(site in refs for site in expected), repr((refs, expected)))

        broken = code.replace("Socket local = (io):new();", "Socket local = io:new();\n    io:absent();")
        client.edit(path, 2, broken)
        missing = client.diagnostics(path, 2)
        check(len(missing) == 2 and all(item["code"] == "resolve.path-item" for item in missing), repr(missing))
        by_line = {item["range"]["start"]["line"]: item["message"] for item in missing}
        check("type(io):new" in by_line[point(broken, broken.index("io:new"))["line"]], repr(missing))
        check("help:" not in by_line[point(broken, broken.index("io:absent"))["line"]], repr(missing))