"""Check the JSON parser, typed conversion, formatting and ownership behavior."""

from __future__ import annotations

import argparse
from pathlib import Path
from shutil import which

from check_runner import CheckRunner, add_jobs, isolated
from test_backend import allocation_shim, compile_command, compile_ok, invoke
from test_frontend import RunnerOptions, check, diagnostic_messages


RUN = Path(__file__).resolve().parent / "run"
MODES: tuple[tuple[str, ...], ...] = ((), ("-O2",), ("--no-wrappable-checks",))


def native(compiler: Path, cwd: Path, name: str, *flags: str) -> int:
    image = cwd / f"{name}.exe"
    inputs: tuple[Path, ...] = ()
    if name == "json_construction":
        inputs = allocation_shim(cwd)
    elif name == "json_core":
        inputs = (RUN / "json_object_seed.aoo",)
    compile_ok(compiler, cwd, RUN / f"{name}.aoo", *inputs, *flags, "-o", image, timeout=240)
    result = invoke(image, cwd=cwd)
    check(result.returncode == 42 and not result.stdout and not result.stderr, f"{name} {flags}: {result!r}")
    return 1


def panics(compiler: Path, cwd: Path, *flags: str) -> int:
    header = "import module std:json; import std:{container:Map, text:String, json:{Json, JsonWriteOptions, ToJson}};"
    cases = (
        ("i32 main() { json:format(Json:Float(f64:fromBits(0x7FF8000000000001u64))); return 0; }",
         "non-finite JSON number"),
        ("i32 main() { f64[2] values = [1.0, f64:fromBits(0x7FF0000000000000u64)]; json:format(values); return 0; }",
         "non-finite JSON number"),
        ("type Custom { trait ToJson { Json toJson(self, JsonWriteOptions options) "
         "=> Json:Float(f64:fromBits(0xFFF0000000000000u64)); } } "
         "i32 main() { json:format(Custom {}); return 0; }",
         "non-finite JSON number"),
        ('i32 main() { json:format(Json:Text(String:new("\\xFF")), nanAsNull := true); return 0; }',
         "invalid UTF-8 in JSON text"),
        ('i32 main() { Map<String, Json>! fields = Map<String, Json>:new(); '
         'fields.insert(String:new("\\xED\\xA0\\x80"), Json:Null); '
         'json:format(Json:Object(~fields), nanAsNull := true); return 0; }',
         "invalid UTF-8 in JSON text"),
    )
    image = cwd / "json-panic.exe"
    for code, message in cases:
        compile_ok(compiler, cwd, "--literal-code", f"{header} {code}", *flags, "-o", image, timeout=240)
        result = invoke(image, cwd=cwd)
        expected = f"panic: {message}\r\n".encode()
        check(result.returncode == 3 and not result.stdout and result.stderr == expected, f"{code} {flags}: {result!r}")
    return len(cases)


def out_of_range(compiler: Path, cwd: Path, *flags: str) -> int:
    code = """\
import module std:json;
import std:{text:String, json:JsonError};
i32 main() {
    match json:parse<u8>("300") {
        Ok(value) { return 1; }
        Err(error) {
            return match error {
                Mismatch(details) => if (details.message == "300 doesn't fit in u8") 42 else 2;
                Syntax(details) => 3;
            };
        }
    };
}
"""
    image = cwd / "json-out-of-range.exe"
    compile_ok(compiler, cwd, "--literal-code", code, *flags, "-o", image, timeout=240)
    result = invoke(image, cwd=cwd)
    check(result.returncode == 42 and not result.stdout and not result.stderr, f"JSON out-of-range message {flags}: {result!r}")
    return 1


def rejection_cases() -> list[tuple[str, str, str]]:
    cases = [
        ("from payload enum",
         "enum Choice { Empty, Number(u8) } i32 main() { json:from(Choice:Empty); return 0; }",
         "Cannot write Choice with payload variants. Implement ToJson."),
        ("format payload enum",
         "enum Choice { Empty, Number(u8) } i32 main() { json:format(Choice:Empty); return 0; }",
         "Cannot write Choice with payload variants. Implement ToJson."),
        ("from untagged enum",
         "enum Overlay as void { Byte(u8) } i32 main() { json:from(Overlay:Byte(0)); return 0; }",
         "Cannot write Overlay with payload variants. Implement ToJson."),
        ("parse untagged enum",
         'enum Overlay as void { Byte(u8) } i32 main() { json:parse<Overlay>("{}"); return 0; }',
         "Cannot choose a variant of Overlay. Implement JsonVariant or FromJson."),
        ("parse Hidden without default",
         'type Hidden { u8 secret; } i32 main() { json:parse<Hidden>("{}"); return 0; }',
         "Cannot read Hidden from JSON. Implement FromJson for a custom representation."),
        ("parse required private field",
         'type Mixed { u8 hidden; public: u8 shown; } i32 main() { json:parse<Mixed>("{}"); return 0; }',
         "Cannot construct a private or unnamed field of Mixed without a default. Implement FromJson."),
        ("parse byte slice",
         'i32 main() { json:parse<u8[]>("\\\"text\\\""); return 0; }',
         "Cannot read u8[] from JSON. Implement FromJson for a custom representation."),
    ]
    hidden = (
        ("Hidden", "Hidden {}", "type Hidden { u8 secret = 0; }"),
        ("Unnamed<u8>", "Unnamed<u8> [1u8]", "type Unnamed<type... Ts> [ public Ts... values; ]"),
        ("Box<u8>", "Box:adopt(1u8)", ""),
        ("SharedPtr<u8>", "SharedPtr:adopt(1u8)", ""),
        ("Map<u8, u8>", "Map<u8, u8>:new()", ""),
        ("HashMap<u8, u8>", "HashMap<u8, u8>:new()", ""),
        ("SortedMap<u8, u8>", "SortedMap<u8, u8>:new()", ""),
    )
    for target, value, decl in hidden:
        cases.append((
            f"parse {target}",
            f'{decl} i32 main() {{ json:parse<{target}>("{{}}"); return 0; }}',
            "from JSON. Implement FromJson for a custom representation.",
        ))
        cases.append((
            f"from {target}",
            f"{decl} i32 main() {{ json:from({value}); return 0; }}",
            "to JSON. Implement ToJson for a custom representation.",
        ))
    return cases


def invalid(compiler: Path, cwd: Path, code: str, message: str, diagnostic_code: str = "type.compiler-error") -> None:
    source = ("import module std:json; import std:{container:{Map, HashMap, SortedMap}, "
              f"memory:{{Box, SharedPtr}}}}; {code}")
    result = compile_command(compiler, "--literal-code", source, "--emit", f"mir={cwd / 'invalid.jsonl'}", cwd=cwd, timeout=240)
    diagnostics = list(diagnostic_messages(result))
    check(result.returncode == 1 and len(diagnostics) == 1 and diagnostics[0][0][6] == "error"
          and diagnostics[0][0][7] == diagnostic_code
          and message.encode() in result.stderr, result.stderr.decode(errors="replace"))


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    add_jobs(parser)
    options = parser.parse_args(namespace=RunnerOptions())
    compiler = options.executable.resolve()
    check(which("cl") is not None, "run from an x64 Visual Studio developer environment")
    runner = CheckRunner(options.jobs)
    rejections = rejection_cases()
    untagged_void = "enum Single<type T> as void { One(T) } "
    untagged_rejections = (
        ("parse", 'json:parse<Single<void>>("\\\"One\\\"")', "variantFromName"),
        ("from", "json:from(Single<void>:One)", "variantName"),
    )
    counts = runner.run([
        *(isolated(native, compiler, name, *flags, label=f"{name} {flags}")
          for name in ("json_core", "json_conversion", "json_grouped", "json_construction") for flags in MODES),
        *(isolated(panics, compiler, *flags, label=f"JSON panic paths {flags}") for flags in MODES),
        *(isolated(out_of_range, compiler, *flags, label=f"JSON out-of-range message {flags}") for flags in MODES),
        *(isolated(invalid, compiler, code, message, label=f"JSON rejection {name}")
          for name, code, message in rejections),
        *(isolated(invalid, compiler, f"{untagged_void} void probe() {{ {expression}; }}",
                   f"The condition of `{function}` is false for these arguments.", "type.declaration-condition",
                   label=f"JSON rejection {name} untagged enum with void payload")
          for name, expression, function in untagged_rejections),
    ])
    runner.finish()
    print(f"Passed {len(rejections) + len(untagged_rejections)} JSON compile-time rejections", flush=True)
    print(f"Passed {sum(count for count in counts if count is not None)} JSON native checks")


if __name__ == "__main__":
    main()