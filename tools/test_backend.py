"""Compile and run the Windows x64 slice. Linking requires an x64 VS developer environment."""

from __future__ import annotations

import argparse
from collections.abc import Callable, Iterator
from itertools import product
import os
from pathlib import Path
import re
import struct
import subprocess

import check_process
from check_runner import DISABLE_UNUSED, CheckRunner, add_jobs, isolated, task
from stage_schema import Validator, is_array, is_object, records
from test_frontend import RunnerOptions, check, diagnostic_messages
from test_mir import functions as mir_functions
from type_checks.checker_leftovers import UNREACHABLE_BREAK_PICK


CASES = Path(__file__).resolve().parent / "run"
EXITS = {
    "callable_type_expansion": 42, "constructed_trait": 42, "noreturn_adapter": 42,
    "nested_generic_layout": 42, "nested_implemented_types": 42, "expanded_callable_deduction": 42,
    "nested_implementation_packs": 42,
    "requirements_membership": 42, "alias_member_deduction": 42, "void_ownership": 42,
    "completeness_construction": 42, "completeness_comptime": 42,
    "completeness_access": 42, "completeness_flow": 42,
    "completeness_consuming": 42, "completeness_nullable": 42,
    "abandoned_arguments": 42, "completeness_dup": 42,
    "dependent_types": 20,
    "type_aliases": 42, "saturating_float": 42, "bool_bytes": 42, "pointer_slice_ranges": 42,
    "conditional_dup_branches": 42,
    "minimal": 7, "calls": 42, "floating": 42, "layout": 42, "pointer": 42,
    "array": 15, "range": 13, "slice": 12, "tagged": 42, "untagged": 86, "literal": 100,
    "generic": 42, "evaluation": 21, "nullable": 42, "equality": 42, "empty_slice": 0, "mutable_view": 42,
    "propagation": 42, "destruction": 42, "transfers": 42, "ownership_views": 42, "partial_contract": 42, "dup_modes": 42,
    "c_keyword_types": 42, "operator_resolution": 42, "comparison_operators": 42, "reachability": 42,
    "comptime_values": 42, "parametric_members": 42, "unwrap_blocks": 42, "unwrap_expressions": 42,
    "static_initializers": 42, "aggregate_parameters": 42, "parametric_constants": 42, "dependent_array_lengths": 42,
    "comptime_conditions": 42, "callable_defaults": 42, "lambda_comptime": 42, "call_results": 42,
    "trait_methods": 42, "trait_path_calls": 42, "trait_forwarding": 42, "trait_generic": 42, "trait_dispatch": 42, "trait_slices": 42, "end_operator": 42, "std_reflection": 42,
    "trait_self": 42, "trait_query_order": 42, "trait_private": 42, "trait_dependent": 42,
    "trait_conversions": 42, "trait_parameters": 42, "trait_linked": 42,
    "trait_default_arguments": 42, "trait_declaration_order": 42, "trait_member_paths": 42, "trait_default_queries": 42,
    "trait_value_arguments": 42, "trait_generic_operators": 42, "trait_function_constants": 42, "trait_self_constraints": 42,
    "operator_candidates": 42, "operator_paths": 42,
    "container_array": 42, "container_string": 42, "container_clone": 42, "container_ownership": 42,
    "container_trait": 42, "untagged_generic": 42, "enum_variant_context": 42,
    "variant_prvalues": 42, "parametric_destructuring": 42, "trait_mutability": 42, "comptime_mutability": 42,
}
# Each marker begins at the source location of the operation that must panic.
PANICS = {
    "overflow": ("integer overflow", "a + b"),
    "division": ("division by zero", "a / b"),
    "div_overflow": ("integer overflow", "a % b"),
    "shift": ("shift out of range", "a << count"),
    "bounds": ("index out of bounds", "a[i]"),
    "slice_bounds": ("slice out of bounds", "a[i..]"),
    "wrapping": ("integer overflow", "a + b"),
}


def invoke(exe: Path, *args: str | Path, cwd: Path, env: dict[str, str] | None = None,
           timeout: float = 60) -> subprocess.CompletedProcess[bytes]:
    return check_process.run([exe, *args], capture_output=True, cwd=cwd, env=env, timeout=timeout, check=False)


def compile_command(compiler: Path, *args: str | Path, cwd: Path, timeout: float = 60) -> subprocess.CompletedProcess[bytes]:
    return invoke(compiler, *DISABLE_UNUSED, *args, cwd=cwd, timeout=timeout)


# Some run cases intentionally test compile-time assertions and discarded code.
# List the exact source lines, keeping every other warning a test failure.
UNREACHABLE = {
    "aggregate_parameters": (22, 23, 24, 25),
    "c_keyword_types": (6,),
    "comptime_conditions": (31, 32, 34),
    "comptime_mutability": (79,),
    "comptime_values": (14, 15),
    "completeness_construction": (57, 58, 73),
    "completeness_comptime": (49, 50, 51, 52, 56),
    "container_clone": (27, 28),
    "container_ownership": (17,),
    "dup_modes": (14, 17, 18, 19, 20),
    "operator_resolution": (74, 85),
    "parametric_constants": (18, 19, 20),
    "parametric_destructuring": (41,),
    "static_initializers": (24, 25),
    "trait_generic": (13,),
    "trait_methods": (35,),
    "trait_mutability": (*range(48, 60), *range(90, 97)),
    "trait_query_order": (16, 17, 18),
    "type_aliases": (42, 43, 46, 51),
    "unwrap_blocks": (25,),
    "value_if_blocks": (3, 3),
    "branch_arrow_exits": (19, 19, 115, 117),
}


def compile_ok(compiler: Path, cwd: Path, *args: str | Path, unreachable: tuple[int, ...] = (), timeout: float = 60) -> bytes:
    result = compile_command(compiler, *args, cwd=cwd, timeout=timeout)
    source = str(args[0]) if isinstance(args[0], Path) else "<literal-code>"
    expected = [(source, line, "warning", "flow.unreachable") for line in unreachable]
    actual = [(m[1], int(m[2]), m[6], m[7]) for m, _ in diagnostic_messages(result)]
    check(result.returncode == 0 and actual == expected, f"{args}: {result.stderr.decode(errors='replace')}")
    return result.stdout


def run_case(compiler: Path, cwd: Path, name: str, expected: int | tuple[str, str], *flags: str) -> None:
    source = CASES / f"{name}.aoo"
    image = cwd / "program.exe"
    compile_ok(compiler, cwd, source, *flags, "-o", image, unreachable=UNREACHABLE.get(name, ()))
    result = invoke(image, cwd=cwd)
    check(not result.stdout, f"{name}: unexpected stdout {result.stdout!r}")
    if isinstance(expected, int):
        check(result.returncode == expected and not result.stderr,
              f"{name}: exit {result.returncode}, expected {expected}, stderr {result.stderr!r}")
    else:
        reason, marker = expected
        text = source.read_text(encoding="utf-8")
        offset = text.index(marker)
        line = text.count("\n", 0, offset) + 1
        column = offset - text.rfind("\n", 0, offset)
        message = f"panic: {reason}\nat {source}:{line}:{column}\n".encode()
        check(result.returncode != 0 and result.stderr.replace(b"\r\n", b"\n") == message,
              f"{name}: exit {result.returncode}, stderr {result.stderr!r}, expected {message!r}")


def outputs(compiler: Path, cwd: Path) -> None:
    sample = CASES / "minimal.aoo"
    flags = ("--target", "x86_64-windows-msvc")
    compile_ok(compiler, cwd, "--literal-code", "module empty;", "-c", *flags)
    obj = (cwd / "a.obj").read_bytes()
    machine, sections = struct.unpack_from("<HH", obj)
    check(machine == 0x8664 and sections > 0, "invalid AMD64 COFF header")
    for kind, marker in (("ir", b'i32 @main('), ("asm", b'main:')):
        args = (sample, "--emit", kind, "-O2", "--optimize-for", "size")
        stdout = compile_ok(compiler, cwd, *args)
        check(marker in stdout, f"invalid {kind} dump")
        dest = cwd / kind
        compile_ok(compiler, cwd, *args, "--emit", f"{kind}={dest}")
        check(dest.read_bytes() == stdout.replace(b"\r\n", b"\n"), f"{kind} file differs from stdout")
    image = cwd / "existing.exe"
    image.write_bytes(b"original")
    for code in ("module library;", "i32 main() { ... }", "i32 main() => 2147483647 + 1;"):
        result = compile_command(compiler, "--literal-code", code, "--no-wrappable-checks", "--output", image, cwd=cwd)
        check(result.returncode and result.stderr and image.read_bytes() == b"original", f"failed output replaced for {code}")
    copied = cwd / "input.aoo"
    copied.write_bytes(sample.read_bytes())
    result = compile_command(compiler, copied, "-o", copied, cwd=cwd)
    check(result.returncode and copied.read_bytes() == sample.read_bytes(), "output overwrote its source")
    help_text = compile_ok(compiler, cwd, "--help").decode()
    lines = help_text.splitlines()
    normalized_help = "\n".join(lines)
    check(lines[0] == "" and lines[1] != "" and all(a or b for a, b in zip(lines, lines[1:])), "help blank lines")
    check(lines[-1].startswith("Copyright \N{COPYRIGHT SIGN}"), "help does not end with the copyright notice")
    splashes = re.findall(r'^ +"(.+)",?$', (CASES.parents[1] / "src/boot/splashes.hpp").read_text(encoding="utf-8"), re.MULTILINE)
    check(len(splashes) > 1 and lines[-6] in splashes and lines[-5] == "", help_text)
    check(lines[3:5] == ["Usage: aoo [OPTIONS] [FILES...]", "       aoo lsp [OPTIONS]"], help_text)
    sections = {
        "GENERAL": ["-h, --help", "-v, --version"],
        "INPUTS": ["FILES...", "--literal-code CODE", "--no-std", "--std", "--no-std-module MODULE", "--std-module MODULE"],
        "C HEADERS": ["-I DIR", "-D NAME[=VALUE]"],
        "COMPILATION": ["--flag NAME", "--no-flag NAME", "--option NAME=VALUE",
                        "--target TARGET:{x86_64-windows-msvc}", "-O LEVEL", "--optimize-for GOAL:{speed, size}",
                        "--instantiation-depth N", "--no-wrappable-checks", "--wrappable-checks",
                        "--no-warning CODE", "--warning CODE", "--warnings-as-errors", "--no-warnings-as-errors"],
        "LINKING": ["-L DIR", "-l NAME", "--crt MODE:{static, dynamic}"],
        "WINDOWS": ["--windows-subsystem SUBSYSTEM:{console, windows}"],
        "OUTPUT": ["--emit KIND:{token, cst, ast, names, types, mir, ir, asm, obj, exe}[=PATH]", "-c", "-o, --output FILE"],
        "SUBCOMMANDS": ["lsp"],
    }
    labels = [line[:-1] for line in lines if line.endswith(":") and line[:-1].isupper()]
    check(labels == list(sections), repr(labels))
    for label, options in sections.items():
        section = normalized_help.split(label + ":\n", 1)[1].split("\n\n", 1)[0]
        check([row.strip().split("  ", 1)[0] for row in section.splitlines() if re.match(r"^  \S", row)]
              == options, f"{label}: {section}")
    column = lines[lines.index("GENERAL:") + 1].index("Display this help")
    for option in (sections["COMPILATION"][3], sections["COMPILATION"][5], sections["OUTPUT"][0]):
        row = lines.index("  " + option)
        check(re.match(rf"^ {{{column}}}\S", lines[row + 1]) is not None, f"Misaligned help for {option}")
    optimization = next(line for line in lines if line.startswith("  -O LEVEL"))
    check(optimization[column:] == "Optimization level from 0 through 3 (default: 0).", optimization)
    check("Start the language server over standard input and output." in " ".join(help_text.split()), help_text)
    bare = invoke(compiler, cwd=cwd)
    bare_lines = bare.stdout.decode().splitlines()
    check(bare_lines[-6] in splashes, bare.stdout.decode())
    bare_lines[-6] = lines[-6]
    check(not bare.returncode and not bare.stderr and bare_lines == lines, "no arguments did not print the help")
    result = compile_command(compiler, "-O", "2", cwd=cwd)
    check(result.returncode == 1 and b"no input file" in result.stderr, "options without input succeeded")


def stage_outputs(compiler: Path, cwd: Path) -> None:
    source = CASES / "reachability.aoo"
    kinds = ("token", "cst", "ast", "names", "types", "mir")
    args = [part for kind in kinds for part in ("--emit", f"{kind}={kind}.jsonl")]
    ir = compile_ok(compiler, cwd, source, *args, "--emit", "ir", "--emit", "asm=program.s", "-c", "--emit", "exe")
    for kind in kinds:
        data = (cwd / f"{kind}.jsonl").read_bytes()
        check(bool(records(kind, data)), f"missing {kind} records")
        check(data.splitlines() == compile_ok(compiler, cwd, source, "--emit", kind).splitlines(),
              f"combining outputs changed {kind}")
    check(b".unused(" not in ir and all(re.search(rb"define internal i32 @aoo\.[^(]+\." + name + rb"\(", ir)
                                          for name in (b"main", b"invoke", b"callback", b"globalOnly")), "incorrect reachable IR definitions")
    check(ir == compile_ok(compiler, cwd, source, "--emit", "ir"), "combining outputs changed IR")
    check((cwd / "program.s").read_bytes().splitlines() == compile_ok(compiler, cwd, source, "--emit", "asm").splitlines(),
          "combining outputs changed assembly")
    image = cwd / "reachability.exe"
    check(invoke(image, cwd=cwd).returncode == 42, "default executable path or indirect call failed")
    obj = cwd / "reachability.obj"
    symbols = check_process.run(["dumpbin", "/nologo", "/symbols", obj], cwd=cwd, stdout=subprocess.PIPE, check=True).stdout
    sections = re.findall(rb"\b(SECT[0-9A-F]+)\s+notype\s+\(\)\s+\w+\s+\|\s+(?:main|aoo\.[\d.]+\.(?:main|invoke|callback|globalOnly))\s*$",
                          symbols, re.MULTILINE)
    check(len(sections) == len(set(sections)) == 5, f"expected five distinct function sections: {sections!r}")

    data_sections = re.findall(rb"\b(SECT[0-9A-F]+)\s+notype\s+Static\s+\|\s+aoo\.(?:global|argc|argv)\s*$", symbols, re.MULTILINE)
    check(len(data_sections) == len(set(data_sections)) == 3, f"expected three distinct data sections: {data_sections!r}")

    code = ("--no-std", "--literal-code", "i32 main() => 7;")
    compile_ok(compiler, cwd, *code)
    check(invoke(cwd / "a.exe", cwd=cwd).returncode == 7, "implicit executable or literal stem failed")
    compile_ok(compiler, cwd, *code, "--emit", "obj=old.obj", "-c")
    check(not (cwd / "old.obj").exists(), "-c did not replace the earlier object path")
    compile_ok(compiler, cwd, *code, "-c", "--emit", "obj=new.obj")
    check((cwd / "new.obj").exists(), "explicit object path after -c was ignored")
    compile_ok(compiler, cwd, *code, "--emit", "ast=-")
    check(len(records("ast", (cwd / "-").read_bytes())) == 1, "dash was not a literal file path")

    first = ["--emit", "ir", "-o", "old.ll", "-O2", "--optimize-for", "speed", "--target", "x86_64-windows-msvc",
             "--literal-code", "i32 helper() => 42; // first fragment"]
    last = ["--emit", "ir", "-o", "new,ir.ll", "-O0", "--optimize-for", "size", "--target", "x86_64-windows-msvc",
            "--literal-code", "i32 main() => helper();"]
    compile_ok(compiler, cwd, *first, *last)
    merged = compile_ok(compiler, cwd, "--emit", "ir", "--literal-code", first[-1] + "\n" + last[-1])
    check(not (cwd / "old.ll").exists() and (cwd / "new,ir.ll").read_bytes().splitlines() == merged.splitlines()
          and b".helper(" in merged, "spliced arguments changed the effective inputs or optimization level")
    compile_ok(compiler, cwd, *code, "--emit", "ast=old,ast.jsonl", "--emit", "ast=new,ast.jsonl")
    check(not (cwd / "old,ast.jsonl").exists() and records("ast", (cwd / "new,ast.jsonl").read_bytes()),
          "repeated kind or comma in an emit path failed")
    for flags, error in (
        (["--emit", "ir", "-c", "-o", "multi"], b"-o"),
        (["--emit", "ir=a.ll", "-o", "b.ll"], b"-o"),
        (["--emit", "ast", "--emit", "ir"], b"stdout"),
        (["--emit", "ast=collision", "--emit", "obj=./COLLISION"], b"same path"),
        (["--emit", "ast,mir"], b"invalid --emit"),
        (["--target", "x86_64-pc-windows-msvc"], b"--target"),
        (["--dump", "ast"], b"--dump"),
        (["--dump-to", "old"], b"--dump-to"),
    ):
        result = compile_command(compiler, *code, *flags, cwd=cwd)
        check(result.returncode and error in result.stderr and not result.stdout, f"unexpected result for {flags}: {result.stderr!r}")
    check(not (cwd / "collision").exists(), "output path conflict created a file")

    broken = ("--literal-code", "i32 bad() => missing(); i32 main() => 0;")
    check(bool(records("ast", compile_ok(compiler, cwd, *broken, "--emit", "ast"))), "AST ran name resolution")
    bad = compile_command(compiler, *broken, "--emit", "ast", "--emit", "ir=bad.ll", cwd=cwd)
    check(bad.returncode and b"type.unknown-name" in bad.stderr and records("ast", bad.stdout)
          and not (cwd / "bad.ll").exists(), "diagnostic lost the AST or published native output")
    check(b"`missing`" in bad.stderr and b"1 | " + broken[1].encode() in bad.stderr and b"^~~~~~~" in bad.stderr,
          f"missing source range in the CLI error: {bad.stderr!r}")
    warned = compile_command(compiler, "--literal-code", "i32 main() { u16 a = 1; u16 b = a as u16; return 3; }",
                    "--emit", "types", "--emit", "ir=warn.ll", "--emit", "exe=warn.exe", cwd=cwd)
    check(warned.returncode == 0 and b"warning[type.redundant-cast]" in warned.stderr and records("types", warned.stdout)
          and (cwd / "warn.ll").stat().st_size > 0 and (cwd / "warn.exe").is_file(), f"warning suppressed output: {warned.stderr!r}")
    check(b"1 | i32 main()" in warned.stderr and b"^" in warned.stderr, f"missing warning snippet: {warned.stderr!r}")
    check(invoke(cwd / "warn.exe", cwd=cwd).returncode == 3, "wrong exit code after an AOO warning")
    header = cwd / "warning.h"
    header.write_text("#warning diagnostic from C header", encoding="utf-8")
    warned = compile_command(compiler, header, "--literal-code", "i32 main() => 42;", "-o", "header-warning.exe", cwd=cwd)
    check(warned.returncode == 0 and b"diagnostic from C header" in warned.stderr and (cwd / "header-warning.exe").is_file(),
          f"C warning suppressed output: {warned.stderr!r}")
    check(invoke(cwd / "header-warning.exe", cwd=cwd).returncode == 42, "wrong exit code after a C header warning")
    bad = compile_command(compiler, "--literal-code", "u8 unused() => 300; i32 main() => 42;", "--emit", "ir", cwd=cwd)
    check(bad.returncode and b"type.literal-range" in bad.stderr and not bad.stdout, "unreachable type error was pruned")


def schema_errors() -> None:
    for data in (b'', b'{"kind":"ast","schema":1}', b'{"kind":"mir","schema":2}', b'{"kind":"mir","schema":true}',
                 b'{"kind":"mir","schema":1}\n{"file":"x","function":"f"}'):
        try:
            records("mir", data)
        except ValueError:
            continue
        raise AssertionError(f"invalid MIR stream accepted: {data!r}")
    check(records("mir", b'{"kind":"mir","schema":1,"future":true}') == [], "additional header field rejected")
    try:
        Validator({"$defs": {"unused": {"unsupported": True}}})
    except ValueError as error:
        check("unsupported schema keywords" in str(error), str(error))
    else:
        raise AssertionError("unknown keyword in unused definition passed validation")


def c_interop(compiler: Path, cwd: Path) -> int:
    fixtures = CASES.parent / "fixtures" / "c"
    obj = cwd / "answer.obj"
    lib = cwd / "answer.lib"
    for command in (["cl", "/nologo", "/c", "/TC", "/DWITH_ANSWER", str(fixtures / "answer.c"), f"/Fo{obj}"],
                    ["lib", "/nologo", f"/OUT:{lib}", str(obj)],
                    ["cl", "/nologo", "/LD", "/DDATA_EXPORTS", f"/Tc{fixtures / 'dll_data.h'}", "/link", "/OUT:data.dll", "/IMPLIB:data.lib"]):
        build = check_process.run(command, cwd=cwd, capture_output=True, check=False)
        check(build.returncode == 0, (build.stdout + build.stderr).decode(errors="replace"))
    # Resolve a nested include through -I. A directory input alone has no C headers.
    header = cwd / "public.h"
    header.write_text('#include <answer.h>', encoding="utf-8")
    cases: list[tuple[str, list[Path | str], int]] = [
        ("c_answer", [header, "-I", fixtures, "-D", "WITH_ANSWER", obj], 42),
        ("c_answer", [header, "-I", fixtures, "-DWITH_ANSWER=1", "-L", cwd, "-l", "answer"], 42),
        ("c_answer", [header, "-I", fixtures, "-DWITH_ANSWER", lib], 42),
        ("c_strlen", [fixtures / "strings.h"], 7),
        ("c_static_addresses", [fixtures / "static_address.h", obj], 42),
        ("c_dll_addresses", [fixtures / "dll_data.h", cwd / "data.lib"], 42),
    ]
    for flags in ((), ("-O2",)):
        for source, inputs, expected in cases:
            image = cwd / "c-program.exe"
            linked = compile_command(compiler, CASES / f"{source}.aoo", *inputs, *flags, "-o", image, cwd=cwd)
            check(linked.returncode == 0 and not linked.stderr, linked.stderr.decode(errors="replace"))
            env = {**os.environ, "AOO_C_INTEROP_TEXT": "runtime"} if source == "c_strlen" else None
            result = invoke(image, cwd=cwd, env=env)
            check(result.returncode == expected and not result.stdout and not result.stderr,
                  f"{source} {flags} {inputs}: exit {result.returncode}, stderr {result.stderr!r}")
    return 2 * len(cases)


def empty_c_parentheses(compiler: Path, cwd: Path) -> int:
    fixtures = CASES.parent / "fixtures/c"
    obj = cwd / "empty_parentheses.obj"
    built = check_process.run(["cl", "/nologo", "/c", "/TC", str(fixtures / "empty_parentheses.c"), f"/Fo{obj}"],
                              cwd=cwd, capture_output=True, check=False)
    check(built.returncode == 0, (built.stdout + built.stderr).decode(errors="replace"))
    inputs = (CASES / "c_empty_parentheses.aoo", fixtures / "empty_parentheses.h", obj, "--no-std")
    for flags in ((), ("-O2",)):
        image = cwd / "empty_parentheses.exe"
        compile_ok(compiler, cwd, *inputs, *flags, "-o", image)
        result = invoke(image, cwd=cwd)
        check(result.returncode == 42 and not result.stdout and not result.stderr, repr(result))
    ir = compile_ok(compiler, cwd, *inputs, "--emit", "ir").decode()
    check(re.search(r"\bcall i32 @ready\(\)", ir) and not re.search(r"\bcall i32 \(\.\.\.\) @ready\(", ir), ir)

    invalid = (
        ('import "C":ready; i32 bad() => ready(1);', "type.argument-count", "(1)"),
        ('i32 key(~i32 value) => value; void* address = key as void*;', "type.global-initializer", "key as void*"),
        ('void f([]i64() value) { auto x = value as []i32(~i32); }', "type.cast", "value as []i32(~i32)"),
        ('void f([]i32(~i32)? value) { auto x = value as void*; }', "type.cast", "value as void*"),
        ('void f(void* value) { auto x = value as []i32(i32); }', "type.cast", "value as []i32(i32)"),
        ('void f(void* value) { auto x = value as [u8]i32(~i32); }', "type.cast", "value as [u8]i32(~i32)"),
        ('void f(void* value) { auto x = value as i32(~i32); }', "type.cast", "value as i32(~i32)"),
        ('void f([]i32(~i32) value) { auto x = value as u8*; }', "type.cast", "value as u8*"),
    )
    for source, code, site in invalid:
        result = compile_command(compiler, "--no-std", fixtures / "empty_parentheses.h", "--literal-code", source, "--emit", "mir", cwd=cwd)
        found = [(int(row[2]), int(row[3]), row[7]) for row, _ in diagnostic_messages(result) if row[6] == "error"]
        check(result.returncode == 1 and found == [(1, source.index(site) + 1, code)], result.stderr.decode())
    return 2


def crt_and_subsystem(compiler: Path, cwd: Path) -> int:
    fixtures = CASES.parent / "fixtures" / "c"
    header = fixtures / "crt_probe.h"
    image = cwd / "crt.exe"

    def c_tool(*command: str | Path) -> bytes:
        output = check_process.run(command, cwd=cwd, capture_output=True, check=False)
        check(output.returncode == 0, (output.stdout + output.stderr).decode(errors="replace"))
        return output.stdout

    def object_file(name: str, setting: str, *defines: str) -> Path:
        path = cwd / f"{name}.obj"
        c_tool("cl", "/nologo", "/c", "/TC", setting, *defines, fixtures / "crt_probe.c", f"/Fo{path}")
        return path

    def archive(name: str, *members: Path) -> Path:
        path = cwd / f"{name}.lib"
        c_tool("lib", "/nologo", f"/OUT:{path}", *members)
        return path

    library_source = """import "C":{library_alloc, library_free, library_print, malloc, free};
import std:io:println;
i32 main() {
    void*? library = library_alloc(8);
    if !library { return 1; }
    free(library);
    void*? own = malloc(8);
    if !own { return 2; }
    library_free(own);
    println("aoo");
    library_print();
    return 0;
}
"""
    allocators = {
        mode: archive(f"allocate ({mode})", object_file(f"allocation ({mode})", option, "/DCRT_ALLOCATOR"))
        for mode, option in (("static", "/MT"), ("dynamic", "/MD"))
    }
    for expected, flags in (
        ("static", ()), ("dynamic", ("--crt", "dynamic")),
        ("static", ("--crt", "dynamic", "--crt", "static")),
        ("dynamic", ("--crt", "static", "--crt", "dynamic")),
    ):
        linked = compile_command(compiler, "--literal-code", library_source, header, allocators[expected], *flags, "-o", image, cwd=cwd)
        check(linked.returncode == 0 and not linked.stderr, linked.stderr.decode(errors="replace"))
        program = invoke(image, cwd=cwd)
        check(program.returncode == 0 and program.stdout.replace(b"\r\n", b"\n") == b"aoo\nlibrary\n"
              and not program.stderr, repr(program))
        imports = c_tool("dumpbin", "/nologo", "/dependents", image).lower()
        for dll in (b"vcruntime140.dll", b"api-ms-win-crt-"):
            check((dll in imports) == (expected == "dynamic"), imports.decode(errors="replace"))

    crt_call = 'import "C":{malloc,free}; i32 main() { void*? p = malloc(8); free(p); return 0; }'
    for mode in ("static", "dynamic"):
        args = ("--no-std", "--literal-code", crt_call, header, "--crt", mode)
        ir = compile_ok(compiler, cwd, *args, "--emit", "ir")
        declaration, = (line for line in ir.splitlines() if line.startswith(b"declare ") and b"@malloc(" in line)
        check((b"dllimport" in declaration) == (mode == "dynamic"), repr(declaration))
        obj = cwd / f"aoo-{mode}.obj"
        compile_ok(compiler, cwd, *args, "--windows-subsystem", "windows", "-c", "-o", obj)
        directives = c_tool("dumpbin", "/nologo", "/directives", obj)
        check(b"defaultlib" not in directives.lower(), directives.decode(errors="replace"))

    for source in ("format_streams", "container_array", "wrapping"):
        for flags in ((), ("-O2",)):
            outcomes: list[tuple[int, bytes, bytes]] = []
            for mode in ("static", "dynamic"):
                compile_ok(compiler, cwd, CASES / f"{source}.aoo", *flags, "--crt", mode, "-o", image,
                           unreachable=UNREACHABLE.get(source, ()))
                result = invoke(image, cwd=cwd)
                outcomes.append((result.returncode, result.stdout, result.stderr))
            check(outcomes[0] == outcomes[1], f"{source} {flags}: {outcomes!r}")

    # Only the members read by the linker contribute CRT directives.
    md = object_file("probe (md)", "/MD", "/DPROBE=probe")
    mt = object_file("probe (mt)", "/MT", "/DPROBE=probe")
    other = object_file("probe other", "/MD", "/DPROBE=probe_other")
    debug = archive("debug", object_file("probe debug", "/MDd", "/DPROBE=probe", "/DCRT_NOOP"))
    no_directives = object_file("without directives", "/MD", "/DPROBE=probe", "/DCRT_NOOP", "/Zl")
    dynamic = archive("dynamic (with spaces)", md, other)
    mixed = archive("mixed (one archive)", mt, other)
    static = archive("static", mt)
    standalone = archive("other", other)
    one_call = 'import "C":probe; i32 main() { probe(17); return 0; }'
    both_calls = 'import "C":{probe, probe_other}; i32 main() { probe(17); probe_other(23); return 0; }'

    def link(source: str, *inputs: Path | str, names: tuple[str, ...], help: bytes = b"", fail: bool = False) -> bytes:
        result = compile_command(compiler, "--literal-code", source, header, *inputs, "-o", image, cwd=cwd)
        stderr = result.stderr
        check((result.returncode != 0) == fail, stderr.decode(errors="replace"))
        warnings = [line for line in stderr.splitlines() if line.startswith(b"warning[link.crt-mismatch]:")]
        check(len(warnings) == len(names) and all(any(f"'{name}'".encode() in line for line in warnings) for name in names),
              stderr.decode(errors="replace"))
        check(all(part not in stderr for part in (b"Directives:", b"Reading ", b"Loaded ")), stderr.decode(errors="replace"))
        if help:
            check(help in stderr, stderr.decode(errors="replace"))
        if fail:
            check(stderr.index(b"warning[link.crt-mismatch]") < stderr.index(b"error: COFF link failed"), stderr.decode(errors="replace"))
        return stderr

    for inputs, name in (
        ((dynamic,), dynamic.name),
        (("-L", cwd, "-l", dynamic.stem), dynamic.name),
        ((md,), md.name),
    ):
        link(one_call, *inputs, names=(name,), help=b"Add '--crt dynamic'.")
        check(invoke(image, cwd=cwd).returncode == 0, name)
    link(both_calls, dynamic, names=(dynamic.name,), help=b"Add '--crt dynamic'.")
    for directory in ("left", "right"):
        (cwd / directory).mkdir()
    left = archive("left/engine", object_file("left/piece", "/MD", "/DPROBE=probe"))
    right = archive("right/engine", object_file("right/piece", "/MD", "/DPROBE=probe_other"))
    link(both_calls, left, right, names=(str(left), str(right)), help=b"Add '--crt dynamic'.")
    link(one_call, mixed, names=())
    link(one_call, no_directives, names=())
    for inputs, names in (((mixed,), (mixed.name,)), ((static, standalone), (static.name, standalone.name))):
        messages = link(both_calls, *inputs, names=names, help=b"use the same C runtime")
        check(b"static" in messages and b"dynamic" in messages and b"Add '--crt" not in messages, repr(messages))
    link(one_call, debug, names=(debug.name,), help=b"with /MT")
    link(library_source, allocators["dynamic"], names=(allocators["dynamic"].name,), help=b"Add '--crt dynamic'.", fail=True)

    default_panic = None
    for subsystem, flags in (
        (3, ()), (2, ("--windows-subsystem", "windows")),
        (3, ("--windows-subsystem", "windows", "--windows-subsystem", "console")),
        (2, ("--windows-subsystem", "console", "--windows-subsystem", "windows")),
    ):
        compile_ok(compiler, cwd, CASES / "wrapping.aoo", *flags, "-o", image)
        data = image.read_bytes()
        pe, = struct.unpack_from("<I", data, 0x3c)
        check(data[pe:pe + 4] == b"PE\0\0" and struct.unpack_from("<H", data, pe + 24 + 68)[0] == subsystem, flags)
        result = invoke(image, cwd=cwd)
        outcome = (result.returncode, result.stdout, result.stderr)
        if default_panic is None:
            default_panic = outcome
            check(result.returncode != 0 and b"panic: integer overflow" in result.stderr, repr(result))
        else:
            check(outcome == default_panic, repr(result))
    for option, value in (("--crt", "manual"), ("--windows-subsystem", "gui")):
        output = compile_command(compiler, option, value, "--literal-code", "i32 main() => 0;", cwd=cwd)
        check(output.returncode and option.encode() in output.stderr, output.stderr.decode(errors="replace"))
    return 28


def completeness_c(compiler: Path, cwd: Path) -> int:
    fixtures = CASES.parent / "fixtures/c"
    header = fixtures / "completeness.h"
    obj = cwd / "completeness.obj"
    build = check_process.run(["cl", "/nologo", "/std:c11", "/c", str(fixtures / "completeness.c"), f"/Fo{obj}"],
                              cwd=cwd, capture_output=True, check=False)
    check(build.returncode == 0, (build.stdout + build.stderr).decode(errors="replace"))
    for flags in ((), ("-O2",)):
        image = cwd / "program.exe"
        compile_ok(compiler, cwd, CASES / "completeness_c.aoo", "--no-std", header, obj, *flags, "-o", image)
        result = invoke(image, cwd=cwd)
        check(result.returncode == 42 and not result.stdout and not result.stderr, repr(result))
    for code, expected in (
        ('import "C":struct_Logger;', "resolve.c-type"),
        ('import "C":struct_NestedPrototype;', "resolve.c-declaration"),
        ('import "C":inspect_varargs; trait T {} void f(T* p) { inspect_varargs(1, p); }', "type.c-variadic-argument"),
        ('import "C":inspect_varargs; void f(u32[2] a) { inspect_varargs(1, a); }', "type.c-variadic-argument"),
    ):
        result = compile_command(compiler, header, "--no-std", "--literal-code", code, "--emit", "mir", cwd=cwd)
        actual = [m[7] for m, _ in diagnostic_messages(result)]
        check(result.returncode == 1 and actual == [expected], f"{code}: {result.stderr.decode(errors='replace')}")
    origin = 'import "C":{NestedBlue, NestedRed, runtime_limit}; '
    for code, marker, expected in (
        ("void f(i32 n) { match n { NestedBlue {} else {} }; }", "", ""),
        ("void f(i32 n) { match n { NestedRed..=NestedBlue {} else {} }; }", "", ""),
        ("i32 f() => 1 / NestedRed;", "1 / NestedRed", "type.integer-operation"),
        ("u8 f(u8[3] a) => a[NestedBlue as usize];", "a[NestedBlue as usize]", "type.index-bounds"),
        ("void f(u32 n) { match n { runtime_limit {} else {} }; }", "runtime_limit {}", "type.constant-pattern"),
    ):
        source = origin + code
        result = compile_command(compiler, header, "--no-std", "--literal-code", source, "--emit", "mir", cwd=cwd)
        issues = [(m[3], m[7]) for m, _ in diagnostic_messages(result)]
        want = [(str(source.index(marker) + 1), expected)] if marker else []
        check(result.returncode == bool(want) and issues == want, f"{code}: {result.stderr.decode(errors='replace')}")
    return 2


def completeness_overlap_panic(compiler: Path, cwd: Path) -> int:
    source = CASES / "completeness_overlap_panic.aoo"
    code = source.read_text(encoding="utf-8")
    marker = code.index("data[index(1)]!", code.index("data[index(0)]!"))
    line = code.count("\n", 0, marker) + 1
    column = marker - code.rfind("\n", 0, marker)
    expected = f"LRXpanic: overlapping arguments\nat {source}:{line}:{column}\n".encode()
    for flags in ((), ("--no-wrappable-checks", "-O2")):
        image = cwd / "program.exe"
        compile_ok(compiler, cwd, source, *flags, "-o", image)
        result = invoke(image, cwd=cwd)
        check(result.returncode != 0 and not result.stdout and result.stderr.replace(b"\r\n", b"\n") == expected,
              f"{flags}: exit {result.returncode}, stdout {result.stdout!r}, stderr {result.stderr!r}, expected {expected!r}")
    return 2


def indirect_overlap(compiler: Path, cwd: Path) -> int:
    # Both accesses have the same storage path. The runtime indices can
    # differ, and there must be no call when they designate the same place.
    common = ('import std:io:eprint; void set(u8! a, u8! b) { eprint("called"); a = 4; b = 2; }\n'
              'type Holder { public u8[2] xs; }\n')
    cases = (
        ("Holder! storage = {xs = [1, 2]}; Holder!* p = &storage!;", "p->xs[i]!", "p->xs[j]!", "storage.xs[0]", "storage.xs[1]"),
        ("u8[2]! a = [1,2]; u8[2]! b = [3,4]; u8![][2] rows = [a[..], b[..]]; u8![][] s = rows[..];",
         "s[i][j]!", "s[j][i]!", "a[1]", "b[0]"),
    )
    source = cwd / "indirect.aoo"
    image = cwd / "program.exe"
    count = 0
    for setup, first, second, left, right in cases:
        for overlap in (False, True):
            source.write_text(common + f"i32 main() {{ {setup}\n"
                              f"usize! i = 0, j = {int(not overlap)};\n"
                              f"set({first}, {second});\n"
                              f"return ({left} as i32) * 10 + ({right} as i32); }}", encoding="utf-8")
            column = len(f"set({first}, ") + 1
            for flags in ((), ("-O2",)):
                compile_ok(compiler, cwd, source, *flags, "-o", image)
                result = invoke(image, cwd=cwd)
                if overlap:
                    expected = f"panic: overlapping arguments\nat {source}:5:{column}\n".encode()
                    check(result.returncode != 0 and not result.stdout and result.stderr.replace(b"\r\n", b"\n") == expected,
                          f"{second} {flags}: {result!r}")
                else:
                    check(result.returncode == 42 and not result.stdout and result.stderr == b"called", repr(result))
                count += 1
    for setup, place, replacement, value in (
        ("R! a = {n=1}; R! b = {n=2}; R!*! p = &a!;", "p->n!", "p = &b!;", "a.n+b.n"),
        ("i32[1]! a = [1]; i32[1]! b = [2]; i32![][1] first = [a[..]]; i32![][1] second = [b[..]]; i32![][]! s = first[..];",
         "s[0][0]!", "s = second[..];", "a[0]+b[0]"),
    ):
        source.write_text("type R { public i32 n; } bool yes() => true; void set(i32! a, u8 mid, i32! b) { a = 20; b = 22; }\n"
                          f"i32 main() {{ {setup} set({place}, if (yes()) {{ {replacement} break 1; }} else 0, {place}); return {value}; }}",
                          encoding="utf-8")
        for flags in ((), ("-O2",)):
            compile_ok(compiler, cwd, source, *flags, "-o", image)
            result = invoke(image, cwd=cwd)
            check(result.returncode == 42 and not result.stdout and not result.stderr, repr(result))
            count += 1
    return count


def diverging_expressions(compiler: Path, cwd: Path) -> int:
    common = "type R { public u8 n,m; } enum E { Pick(R), Stop } u8 echo(u8 n) => n; ^ die() { for {} }\n"
    cases = (
        ("u8 p = EXIT; return p;", "x", 3), ("u8! p = 1; p = EXIT; return p;", "x", 3),
        ("return x + EXIT;", "x", 6), ("return EXIT;", "x", 3), ("u8[2] p = [x, EXIT]; return p[1];", "x", 3),
        ("R p = {n = EXIT, m = 3}; return p.n;", "x", 3), ("u8[2] p = [EXIT; 2]; return p[1];", "x", 3),
        ("E p = Pick(R {n = EXIT, m = 1}); return 3;", "x", 3),
        ("u8! v = 1; auto p = &v!; *p := EXIT; return v;", "x + 0", 3),
        ("bool c = x == EXIT; return if (c) 3 else 0;", "x", 3), ("bool c = EXIT == x; return if (c) 3 else 0;", "x", 3),
        ("return EXIT as u8;", "x", 3), ("u8 z = x; u8* p = ptr else EXIT; return *p;", "&z", 3),
        ("bool c = !EXIT; return if (c) 3 else 0;", "false", 3), ("if (EXIT) { return 3; } return 4;", "true", 3),
        ("bool c = flag && EXIT; return if (c) 3 else 0;", "true", 3), ("bool c = EXIT || flag; return if (c) 3 else 0;", "false", 3),
        ("u8 z = x; return *EXIT;", "&z", 3), ("u8[2] a = [x, 5]; return a[EXIT];", "0usize", 3),
        ("u8[2] a = [x, 5]; return a[EXIT..][0];", "0usize", 3), ("u8[2] a = [x, 5]; return a[..EXIT][0];", "1usize", 3),
        ("u8[2] a = [x, 5]; return a[EXIT..1][0];", "0usize", 3), ("u8[2] a = [x, 5]; return a[0..EXIT][0];", "1usize", 3),
        ("u8! v = 1; v += EXIT; return v;", "x", 4), ("u8! v = 2; v *= EXIT; return v;", "x", 6),
        ("return echo(EXIT);", "x", 3), ("return EXIT + x;", "x", 6),
        ("u8 z = x; u8*? p = &z; return *(EXIT??);", "p", 3),
        ("u8 z = x; u8*? p = &z; if (auto val = EXIT) { return *val; } return 0;", "p", 3),
        ("u8 z = x; u8*? p = &z; for auto val = EXIT { return *val; } return 0;", "p", 3),
        ("u8 z = x; u8*? p = &z; u8* q = EXIT else return 0; return *q;", "p", 3),
        ("return 1 + EXIT;", "x", 4), ("return 1 << EXIT;", "0u8", 1),
        ("return if (1 == EXIT) 3 else 0;", "1u8", 3), ("return if ('a' == EXIT) 3 else 0;", "97u8", 3),
    )
    count = 0
    for mode in ("return", "match", "parametric", "break", "continue", "noreturn"):
        defs: list[str] = []
        checks: list[str] = []
        for i, (body, fallback, expected) in enumerate(cases):
            generic = ""
            if mode == "parametric":
                expr = f"(if (B) {{ return 7; }} else {fallback})"
                generic = "<bool B>"
            elif mode == "match":
                expr = "(match x { 3 { return 7; } else { return 8; } })"
            elif mode == "noreturn":
                expr = "die()"
            elif mode == "return":
                expr = "(if (flag) { return 7; } else { return 8; })"
            else:
                expr = f"(if (flag) {{ {mode} 'outer; }} else {{ {mode} 'outer; }})"
            snippet = body.replace("EXIT", expr)
            if mode in ("break", "continue"):
                snippet = f"bool! again = true; 'outer: for (; again; again = false) {{ {snippet} }} return 7;"
            elif mode == "noreturn":
                snippet = f"if flag {{ {snippet} }} return 7;"
            defs.append(f"u8 probe{i}{generic}(u8 x, bool flag, u8*? ptr) {{ {snippet} }}\n")
            flag = "false" if mode == "noreturn" else "true"
            yes = "<true>" if generic else ""
            checks.append(f"if (probe{i}{yes}(3, {flag}, void) != 7) return {i+1};\n")
            if generic:
                checks.append(f"if (probe{i}<false>(3, true, void) != {expected}) return {i+101};\n")
        path = cwd / f"{mode}.aoo"
        path.write_text(common + "".join(defs) + "i32 main() {\n" + "".join(checks) + "return 42; }", encoding="utf-8")
        for opt in ((), ("-O2",)):
            image = cwd / "exit.exe"
            result = compile_command(compiler, path, "--no-std", *opt, "-o", image, cwd=cwd)
            notes = [(int(m[2]), m[6], m[7]) for m, _ in diagnostic_messages(result)]
            check(result.returncode == 0 and notes and all(2 <= line <= len(cases) + 1 and severity == "warning" and code == "flow.unreachable"
                  for line, severity, code in notes), f"{mode}: {result.stderr.decode()}")
            program = invoke(image, cwd=cwd)
            check(program.returncode == 42 and not program.stdout and not program.stderr, f"{mode} {opt}: {program!r}")
            count += 1
    return count


def loop_head_exits(compiler: Path, cwd: Path) -> int:
    source = cwd / "loop-head.aoo"
    source.write_text(
        "u8 leave(bool flag, u8*? p) { for auto value = (if (flag) { break; } else p) { return *value; } return 7; }\n"
        "u8 repeat(u8*? p) { bool! once = true; for auto value = (if (once) { once = false; continue; } else p) { return *value; } return 0; }\n"
        "i32 main() { u8 n = 35; u8*? p = &n; return (leave(true, p) as i32) + (repeat(p) as i32); }",
        encoding="utf-8",
    )
    for flags in ((), ("-O2",)):
        image = cwd / "loop-head.exe"
        compile_ok(compiler, cwd, source, "--no-std", *flags, "-o", image)
        result = invoke(image, cwd=cwd)
        check(result.returncode == 42 and not result.stdout and not result.stderr, repr(result))
    return 2


def noreturn_call_runs(compiler: Path, cwd: Path) -> int:
    header = cwd / "exit.h"
    header.write_text("void exit(int status);", encoding="utf-8")
    source = cwd / "never.aoo"
    source.write_text('import "C":exit; bool ready() => true; ^ die() { exit(42); for {} }\n'
                      "i32 main() { if (ready()) { return 1 + die(); } return 3; }", encoding="utf-8")
    for flags in ((), ("-O2",)):
        image = cwd / "never.exe"
        compile_ok(compiler, cwd, source, header, "--no-std", *flags, "-o", image)
        result = invoke(image, cwd=cwd)
        check(result.returncode == 42 and not result.stdout and not result.stderr, repr(result))
    return 2


def diverging_range_runs(compiler: Path, cwd: Path) -> int:
    source = cwd / "diverging-range.aoo"
    source.write_text(
        "^ die() { for {} }\n"
        "u8 fromBranch(bool flag) { auto x = 0..(if (flag) { return 7; } else { return 8; }); }\n"
        "u8 fromCall(bool flag) { if flag { auto x = 0..=die(); } return 35; }\n"
        "i32 main() => (fromBranch(true) + fromCall(false)) as i32;",
        encoding="utf-8",
    )
    for flags in ((), ("-O2",)):
        image = cwd / "diverging-range.exe"
        compile_ok(compiler, cwd, source, "--no-std", *flags, "-o", image)
        result = invoke(image, cwd=cwd)
        check(result.returncode == 42 and not result.stdout and not result.stderr, repr(result))
    return 2


def partial_construction_exits(compiler: Path, cwd: Path) -> int:
    common = ("i32! history = 0; type Res { public i32 n; ~self { history = history * 10 + self.n; } } "
              "type Parts { public Res a,b,c,d; } enum Msg { All(Parts), Empty } "
              "Res make(i32 n) { if (n == 9) history = 99; return Res {n=n}; } "
              "void send(~Res a, ~Res b, ~Res c, ~Res d) { history = 99; }\n")
    setups = ("Parts r = Parts {a=make(2),b=make(4),c=EXIT,d=make(9)};",
              "Res[4] r = [make(2),make(4),EXIT,make(9)];",
              "Msg r = All(Parts {a=make(2),b=make(4),c=EXIT,d=make(9)});",
              "send(make(2),make(4),EXIT,make(9));")
    cases: list[str] = []
    checks: list[str] = []
    for setup in setups:
        for mode in ("return", "break", "continue", "parametric"):
            i = len(cases)
            generic = "<bool B>" if mode == "parametric" else ""
            expr = "(if (B) { return; } else make(8))" if generic else f"(if (flag) {{ {mode}; }} else {{ {mode}; }})"
            body = setup.replace("EXIT", expr)
            if mode in ("break", "continue"):
                body = f"bool! once = true; for (; once; once = false) {{ {body} }}"
            cases.append(f"void probe{i}{generic}(bool flag) {{ {body} }}\n")
            call = "<true>" if generic else ""
            checks.append(f"history = 0; probe{i}{call}(true); if (history != 42) return {i+1};\n")
    source = cwd / "cleanup.aoo"
    source.write_text(common + "".join(cases) + "i32 main() {\n" + "".join(checks) + "return 42; }", encoding="utf-8")
    for flags in ((), ("-O2",)):
        image = cwd / "cleanup.exe"
        compile_ok(compiler, cwd, source, "--no-std", *flags, "-o", image)
        result = invoke(image, cwd=cwd)
        check(result.returncode == 42 and not result.stdout and not result.stderr, repr(result))
    return 2


def c_exports_and_std(compiler: Path, cwd: Path) -> None:
    fixtures = CASES.parent / "fixtures/c"
    library = cwd / "callbacks.obj"
    image = cwd / "callbacks.exe"
    for flags in ((), ("-O2",)):
        compile_ok(compiler, cwd, "--no-std", CASES / "c_callbacks.aoo", fixtures / "callbacks.h",
                   *flags, "--emit", f"obj={library}")
        link = check_process.run(["cl", "/nologo", str(fixtures / "callbacks.c"), f"/Fo{cwd / 'host.obj'}",
                               str(library), f"/Fe{image}"], cwd=cwd, capture_output=True, check=False)
        check(link.returncode == 0, (link.stdout + link.stderr).decode(errors="replace"))
        host = invoke(image, cwd=cwd)
        check(host.returncode == 42 and not host.stderr and not host.stdout, f"C host {flags}: {host}")
        compile_ok(compiler, cwd, "--no-std", *flags, "-o", image, "--literal-code", 'export "C" i32 main() => 42;')
        check(invoke(image, cwd=cwd).returncode == 42, "exported main was not callable by the CRT")

        compile_ok(compiler, cwd, CASES / "standard_library.aoo", *flags, "-o", image)
        program = invoke(image, cwd=cwd)
        check(program.returncode == 42 and program.stdout.splitlines() == ["a\0b中".encode()]
              and program.stdout.endswith(b"\n") and program.stderr.replace(b"\r\n", b"\n") == b"err\n",
              f"standard library {flags}: {program}")
        compile_ok(compiler, cwd, *flags, "-o", image, "--literal-code",
                   'import std:panic; i32 main() { panic("reason"); }')
        panic = invoke(image, cwd=cwd)
        check(panic.returncode != 0 and not panic.stdout and panic.stderr.replace(b"\r\n", b"\n") == b"panic: reason\n",
              f"user panic {flags}: {panic}")

    other = cwd / "other.aoo"
    other.write_text('module other; export "C" i32 answer() => 1;', encoding="utf-8")
    duplicate = compile_command(compiler, other, "--no-std", "--emit", "types", "--literal-code",
                       'module first; export "C" i32 answer() => 2;', cwd=cwd)
    check(duplicate.returncode == 1 and b"type.c-export-duplicate" in duplicate.stderr, "duplicate C export accepted")


def shorthand_conversions(compiler: Path, cwd: Path) -> int:
    code = """
type Cfg { public i64 tail; }
type Fraction { public f64 part; }
i32 fixed = -9;
type Fixed { public i64 fixed; }
i32! changing = -11;
type Global { public i64 changing; }
Fixed constant = {fixed};
Cfg short(i32 tail) => {tail};
Cfg full(i32 tail) => {tail = tail};
Cfg reassign(i32 tail) {
    Cfg! result = {tail = 0};
    result = {tail};
    return result;
}
Fraction fraction(f32 part) => {part};
Global globalValue() => {changing};
i32 main() {
    if short(-9).tail != full(-9).tail { return 1; }
    if short(-9).tail != -9 || reassign(-9).tail != -9 { return 2; }
    if fraction(-1.25).part != -1.25 { return 3; }
    if constant.fixed != -9 || globalValue().changing != -11 { return 4; }
    return 42;
}
"""
    image = cwd / "shorthand.exe"
    for flags in ((), ("-O2",)):
        compile_ok(compiler, cwd, "--literal-code", code, "-o", image, *flags)
        program = invoke(image, cwd=cwd)
        check(program.returncode == 42 and not program.stdout and not program.stderr, repr(program))
    return 2


def unreachable_break_runs(compiler: Path, cwd: Path) -> int:
    code = UNREACHABLE_BREAK_PICK + """
i32 main() {
    if (pick(true) != 1) return 1;
    if (pick(false) != 49) return 2;
    return 0;
}"""
    image = cwd / "unreachable-break.exe"
    for flags in ((), ("-O2",)):
        compile_ok(compiler, cwd, "--no-std", "--literal-code", code, "-o", image, *flags, unreachable=(4,))
        result = invoke(image, cwd=cwd)
        check(result.returncode == 0 and not result.stderr, f"{flags}: {result.returncode}: {result.stderr!r}")
    return 2


def branch_conversions(compiler: Path, cwd: Path) -> int:
    code = """
u64 numeric(bool c, u32 x, u32 y) => if (c) x else y;
u8*? nullable(bool c, u8!* x, u8!* y) => if (c) x else y;
u8[] sliceChoice(bool c, u8![] x, u8![] y) => if (c) x else y;
i64 signedMatch(u8 k, i32 x, i32 y) => match k { 0 => x; else => y; };
i64 initialized(bool c, i32 x, i32 y) {
    i64 n = if (c) x else y;
    return n;
}
i64 assigned(u8 k, i32 x, i32 y) {
    i64! n = 0;
    n = match k { 0 => x; else => y; };
    return n;
}
i64 returned(bool c, i32 x, i32 y) {
    return if (c) { break x; } else y;
}
i64 selected(i32 n) { return if (true) n else 0i32; }
i32 main() {
    if numeric(true, 12, 31) != 12 || numeric(false, 12, 31) != 31 { return 1; }
    if signedMatch(0, -9, -11) != -9 || signedMatch(1, -9, -11) != -11 { return 2; }
    if initialized(true, -9, -11) != -9 || initialized(false, -9, -11) != -11 { return 3; }
    if assigned(0, -9, -11) != -9 || assigned(1, -9, -11) != -11 { return 4; }
    if returned(true, -9, -11) != -9 || returned(false, -9, -11) != -11 || selected(-9) != -9 { return 5; }
    u8[1]! a = [12], b = [31];
    if *nullable(true, &a[0]!, &b[0]!)?? != 12 { return 6; }
    if *nullable(false, &a[0]!, &b[0]!)?? != 31 { return 7; }
    if sliceChoice(true, a[..], b[..])[0] != 12 { return 8; }
    if sliceChoice(false, a[..], b[..])[0] != 31 { return 9; }
    return 42;
}
"""
    image = cwd / "branch-conversions.exe"
    line = code[:code.index("else 0i32")].count("\n") + 1
    for flags in ((), ("-O2",)):
        compile_ok(compiler, cwd, "--literal-code", code, "-o", image, *flags, unreachable=(line,))
        program = invoke(image, cwd=cwd)
        check(program.returncode == 42 and not program.stdout and not program.stderr, repr(program))
    return 2


def container_panics(compiler: Path, cwd: Path) -> int:
    stdlib = compiler.parent.parent / "lib/aoo/std"
    if not stdlib.is_dir():
        stdlib = CASES.parents[1] / "std"
    library = stdlib / "container/array.aoo"
    cases = {
        "emptyPop": "pop from empty array",
        "insertPastEnd": "index out of bounds",
        "removeEnd": "index out of bounds",
        "spareIndex": "index out of bounds",
        "spareSlice": "slice out of bounds",
        "stringIndex": "index out of bounds",
        "reversedSlice": "slice out of bounds",
        "countOverflow": "array capacity overflow",
        "byteOverflow": "array capacity overflow",
        "allocation": "allocation failed",
    }
    image = cwd / "container.exe"
    for name, reason in cases.items():
        inputs: list[str | Path] = [CASES / "container_panics.aoo"]
        code = f"import container_panics:{name}; i32 main() {{ {name}(); return 0; }}"
        if name == "allocation":
            inputs.extend(allocation_shim(cwd))
            code = ('import "C":failCaptureAllocation; import container_panics:allocation; '
                    'i32 main() { failCaptureAllocation(); allocation(); return 0; }')
        for flags in ((), ("--no-wrappable-checks", "-O2")):
            compile_ok(compiler, cwd, *inputs, *flags, "--literal-code", code, "-o", image)
            program = invoke(image, cwd=cwd)
            message = program.stderr.replace(b"\r\n", b"\n")
            expected = f"panic: {reason}\n".encode()
            if name in {"spareIndex", "spareSlice", "stringIndex", "reversedSlice"}:
                location = re.fullmatch(rb"at ([^\r\n]+):\d+:\d+\n", message[len(expected):])
                check(location is not None and Path(location[1].decode("utf-8")) == library, f"{name}: {message!r}")
                message = message[:len(expected)]
            check(program.returncode != 0 and not program.stdout and message == expected, f"{name} {flags}: {program}")
    return 2 * len(cases)


def allocation_shim(cwd: Path) -> tuple[Path, Path]:
    header = CASES / "callable_allocator.h"
    obj = cwd / "callable_allocator.obj"
    build = check_process.run(["cl", "/nologo", "/c", "/TC", "/Zl", "/Oi-", str(CASES / "callable_allocator.c"), f"/Fo{obj}"],
                           cwd=cwd, capture_output=True, check=False)
    check(build.returncode == 0, (build.stdout + build.stderr).decode(errors="replace"))
    return header, obj


def callable_runs(compiler: Path, cwd: Path, allocator: tuple[Path, Path]) -> int:
    header, obj = allocator
    cases: list[tuple[str, list[str | Path]]] = [
        ("callable_values", []),
        ("callable_sharing", []),
        ("callable_evaluation", []),
        ("callable_shared_ptr", []),
        ("callable_shared_ptr", [
            "--no-std-module", "std:memory",
            CASES.parents[1] / "std/targets/x86_64-windows-msvc/runtime.h",
            CASES.parents[1] / "std/memory.aoo",
            CASES.parents[1] / "std/memory/box.aoo",
            CASES.parents[1] / "std/memory/dyn.aoo",
            CASES.parents[1] / "tests/examples/shared_ptr.aoo",
        ]),
        ("callable_runtime_c", [header, obj]),
    ]
    mir = cwd / "callable.jsonl"
    image = cwd / "callable.exe"
    for name, args in cases:
        source = CASES / f"{name}.aoo"
        for flags in ((), ("-O2",)):
            compile_ok(compiler, cwd, source, *args, *flags, "--emit", f"mir={mir}", "--emit", f"exe={image}")
            bodies = [row for row in records("mir", mir.read_bytes()) if row.get("file") == str(source)]
            check(bodies and all(row["complete"] for row in bodies), f"{name}: incomplete MIR")
            result = invoke(image, cwd=cwd)
            check(result.returncode == 42 and result.stdout == result.stderr == b"", f"{name} {flags}: {result}")

    source = CASES / "callable_allocation_failure.aoo"
    code = source.read_text(encoding="utf-8")
    start = code.index("([i32 n")
    line = code.count("\n", 0, start) + 1
    column = start - code.rfind("\n", 0, start)
    expected = f"panic: function capture allocation failed\nat {source}:{line}:{column}\n".encode()
    for flags in ((), ("-O2", "--no-wrappable-checks")):
        compile_ok(compiler, cwd, source, header, obj, *flags, "-o", image)
        result = invoke(image, cwd=cwd)
        check(result.returncode != 0 and result.stdout == b"" and result.stderr.replace(b"\r\n", b"\n") == expected,
              f"allocation failure {flags}: {result}, expected {expected!r}")
    return 2 * len(cases) + 2


def no_std_if_runs(compiler: Path, cwd: Path) -> int:
    image = cwd / "no-std-if.exe"
    runs = 0
    for condition, expected in (("true", 1), ("false", 0)):
        source = f"i32 main() {{ if {condition} {{ return 1; }} else {{ return 0; }} }}"
        for flags in ((), ("-O2",)):
            compile_ok(compiler, cwd, "--no-std", *flags, "--literal-code", source, "-o", image, unreachable=(1,))
            result = invoke(image, cwd=cwd)
            check(result.returncode == expected and not result.stdout and not result.stderr,
                  f"if {condition} {flags}: exit {result.returncode}, expected {expected}, "
                  f"stdout {result.stdout!r}, stderr {result.stderr!r}")
            runs += 1
    return runs


def pack_and_format_checks(compiler: Path) -> Iterator[tuple[str, Callable[[], int | None]]]:
    examples = CASES.parents[1] / "tests/examples"
    greeting = b"Hello world!\n" + b"".join(f"{n} * {n} = {n * n}\n".encode() for n in range(10))
    stream = ("x={}42\n中文|a\0b|a\0b|a\0b|true|false\n"
              "255|65535|4294967295|18446744073709551615|18446744073709551615\n"
              "-128|-32768|-2147483648|-9223372036854775808|-1|0\n").encode() + b"1" * 40 + b"\n"
    cases = (
        (examples / "helloworld.aoo", (), greeting, b""),
        (examples / "trait_pointer.aoo", (), b"Car drives 160 km.\nBoat sails 60 km.\nPlane flies 1800 km.\n", b""),
        (examples / "json.aoo", (), b'Oslo: 600 g\n{"destination":"Oslo","weights":[120,180,250]}\n', b""),
        (CASES / "format_display.aoo", (), b"(3, 4) = (3, 4)\n", b""),
        (CASES / "format_streams.aoo", (), stream, "\n[{中文}]donefalse\n".encode()),
        (CASES / "format_without_std.aoo", ("--no-std",), b"", b""),
        (CASES / "parameter_packs.aoo", ("--no-std",), b"", b""),
        (CASES / "packs_in_element_types.aoo", ("--no-std",), b"", b""),
        (CASES / "signature_expansions.aoo", ("--no-std",), b"", b""),
        (CASES / "separate_pack_parameters.aoo", ("--no-std",), b"", b""),
        (CASES / "pack_call_distribution.aoo", ("--no-std",), b"", b""),
        (CASES / "field_packs.aoo", ("--no-std",), b"", b""),
        (CASES / "pack_ownership.aoo", ("--no-std",), b"", b""),
        (CASES / "pack_expansion.aoo", ("--no-std",), b"", b""),
        (CASES / "pack_folds.aoo", ("--no-std",), b"", b""),
        (CASES / "pack_reflection.aoo", ("--no-std",), b"", b""),
        (CASES / "dispatch_slots.aoo", ("--no-std",), b"", b""),
        (CASES / "alias_pack_deduction.aoo", ("--no-std",), b"", b""),
        (CASES / "value_if_blocks.aoo", (), b"30 4 5 6 7\n", b""),
        (CASES / "compile_time_match.aoo", ("--no-std",), b"", b""),
        (CASES / "branch_arrow_exits.aoo", ("--no-std",), b"", b""),
        (CASES / "void_mutable_views.aoo", ("--no-std",), b"", b""),
        (CASES / "variant_operands.aoo", ("--no-std",), b"", b""),
        (CASES / "nested_pack_aliases.aoo", ("--no-std",), b"", b""),
    )
    for source, options, stdout, stderr in cases:
        yield isolated(pack_and_format_run, compiler, source, options, stdout, stderr,
                       label=f"pack_and_format_run {source.name}")
    yield isolated(format_display_ir, compiler)


def pack_and_format_run(compiler: Path, cwd: Path, source: Path, options: tuple[str, ...],
                        stdout: bytes, stderr: bytes) -> int:
    mir = cwd / "pack-format.jsonl"
    image = cwd / "pack-format.exe"
    for flags in ((), ("-O2",)):
        timeout = 240 if source == CASES.parents[1] / "tests/examples/json.aoo" else 60
        compile_ok(compiler, cwd, source, *options, *flags, "--emit", f"mir={mir}", "--emit", f"exe={image}",
                   unreachable=UNREACHABLE.get(source.stem, ()), timeout=timeout)
        bodies = records("mir", mir.read_bytes())
        incomplete = [row["function"] for row in bodies if not row["complete"]]
        check(bodies and not incomplete, f"{source.name} {flags}: incomplete MIR {incomplete}")
        if source.name == "format_without_std.aoo":
            for name in ("bytes", "wide", "scalar", "emptyScalar", "fixedWide"):
                instances = [row for row in bodies if row["function"] == name and "instance" in row]
                check(len(instances) == 1, f"{name}: explicit and formatted arguments used different instances")
        if source.name == "alias_pack_deduction.aoo":
            instances = [row["result"] for row in bodies if row["function"] == "of"]
            check(sorted(instances) == ["Row<u16, u8>", "Row<u8, u16>", "Row<u8>"],
                  f"Aliased and direct calls have different instances: {instances}")
        if source.name == "compile_time_match.aoo":
            check(not any(row["function"] == "unused" for row in bodies), "discarded match arm instantiated unused")
            check(not any(op["op"] == "symbol.unused" for row in bodies for block in row["blocks"]
                          for op in block["instructions"]), "discarded match arm lowered a call")
            switches = {row["function"] for row in bodies if any(block["exit"]["kind"] == "switch" for block in row["blocks"])}
            check({"runtime", "recover"} <= switches and not switches & {"season", "selected", "consume", "borrow", "spread", "labeled"},
                  repr(switches))
        program = invoke(image, cwd=cwd)
        check(program.returncode == 0 and program.stdout.replace(b"\r\n", b"\n") == stdout
              and program.stderr.replace(b"\r\n", b"\n") == stderr,
              f"{source.name} {flags}: exit {program.returncode}, stdout {program.stdout!r}, stderr {program.stderr!r}")
    return 2


def format_display_ir(compiler: Path, cwd: Path) -> None:
    display_source = CASES / "format_display.aoo"
    ir = compile_ok(compiler, cwd, display_source, "--emit", "ir")
    display_tables = [line for line in ir.splitlines() if line.startswith(b"@trait.table") and b".format_dyn" in line]
    check(len(display_tables) == 2 and all(b"constant { ptr }" in line for line in display_tables),
          f"unexpected Display slots: {display_tables!r}")
    static = display_source.read_text(encoding="utf-8").split("\ni32 main()", 1)[0]
    static += '\ni32 main() { Point p = {x = 3, y = 4}; println(staticPoint(p)); return 0; }'
    ir = compile_ok(compiler, cwd, "--literal-code", static, "--emit", "ir")
    check(b"@trait.table" not in ir and not re.search(rb"\bcall\b[^\n]* %[^ ]+\(", ir),
          "concrete formatting introduced indirect dispatch")


def pack_and_format_errors(compiler: Path, cwd: Path) -> None:
    partition = "void take(u64... wide, u32... narrow) {} void exercise() { "
    cases = (
        ("type.argument-distribution", partition + "take(false); }"),
        ("type.argument-ambiguity", partition + "take(1, 2); }"),
        ("type.pack-length", "void take<type... Ts>(Ts... values) {} "
         "void mix<type... Ts, type... Us>(Ts... left, bool marker, Us... right) "
         "{ take(...(left == right)); } void exercise() { mix(1u8, true, 1u8, 2u8); }"),
        ("type.integer-operation", "bool result<bool B>() => B; "
         "bool fold<i32... Ns>() => result<...&&(10 / Ns > 5)>(); void exercise() { fold<1, 0>(); }"),
        ("type.condition", "bool fold<type... Ts>(Ts... values) => ...&&(values); "
         "void exercise() { fold(false, 0u8); }"),
        ("type.pack-fold", "i32 sum(i32... values) => ...+(values); i32 exercise() => 7 + sum();"),
        ("type.pack-fold", "u32 flags(u32... values) => ...|(values); u32 exercise() => flags();"),
        ("type.pack-fold", "trait Union<type... Ts> = ...|(Ts); bool exercise() => Union<> in u8;"),
        ("resolve.pack-expansion", "bool exercise() => ...&&(true);"),
        ("type.pack-length", "type Sep {} bool fold(bool... flags, Sep sep, u8... values) => ...&&(flags && values == 0); "
         "void exercise() { fold(false, Sep {}, 0u8, 1u8); }"),
        ("own.parameter-address", "void take(i32*... xs) {} "
         "void address(i32... xs) { take(...(&xs)); } void exercise() { address(1); }"),
        ("type.pack-index", "u8 index(u8... values) => values[1]; void exercise() { index(1u8); }"),
        ("own.access-overlap", "void edit<type... Ts>(Ts!... values) {} "
         "void exercise() { u8! n = 0; edit(n!, n!); }"),
        ("own.missing-void-marker", "type Item { ~self {} } void take<type... Ts>(~Ts... values) {} "
         "void exercise() { Item item = {}; take(item); }"),
    )
    for diagnostic, source in cases:
        result = compile_command(compiler, "--no-std", "--emit", "mir", "--literal-code", source, cwd=cwd)
        check(result.returncode == 1 and diagnostic.encode() in result.stderr, f"{source}: {result.stderr!r}")

    printing = "import std:io:print; void exercise() { "
    unprintable = 'import std:io:print; type Item {} void exercise() { print(Item {}); }'
    for source, expected in ((unprintable, (b"type.constraint", b"Printable")),
                             (printing + 'print<"prefix">(1u8); }', (b"type.declaration-condition",))):
        result = compile_command(compiler, "--emit", "mir", "--literal-code", source, cwd=cwd)
        check(result.returncode == 1 and all(part in result.stderr for part in expected), f"{source}: {result.stderr!r}")


def standard_stream_modes(compiler: Path, cwd: Path, link_mode: str, subsystem: str,
                          optimization: tuple[str, ...]) -> int:
    image = cwd / "stream.exe"
    regular = r'''import std:io:{print, eprint};
i32 main() {
    print(1f32, "|出😀\0\n");
    print(u8[3] [0xff, 0, 0xe4]);
    eprint("错😀\0\n");
    return 0;
}'''
    user = '''import std:{panic, io:print};
i32 main() { print("before:中文😀"); panic("user:中文😀"); }'''
    builtin = '''import std:io:print;
i32 divide(i32 divisor) => 1 / divisor;
i32 main() { print("before:中文😀"); return divide(0); }'''
    without_std = '''i32 divide(i32 divisor) => 1 / divisor;
i32 main() => divide(0);'''
    runs = 0
    flags = ("--crt", link_mode, "--windows-subsystem", subsystem, *optimization)
    for name, source in (("printed", regular), ("user", user), ("内建", builtin), ("独立", without_std)):
        file = cwd / f"{name}.aoo"
        file.write_text(source, encoding="utf-8")
        std_options: tuple[str, ...] = ("--no-std",) if source == without_std else ()
        compile_ok(compiler, cwd, file, *flags, *std_options, "-o", image, timeout=120)
        split = invoke(image, cwd=cwd)
        if source == regular:
            check(split.returncode == 0 and split.stdout == "1.0|出😀\0\r\n".encode() + b"\xff\0\xe4"
                  and split.stderr == "错😀\0\r\n".encode(), repr(split))
            runs += 1
            continue
        if source == user:
            expected = "panic: user:中文😀\r\n".encode()
        else:
            failed_line = 1 if source == without_std else 2
            expected = f"panic: division by zero\r\nat {file}:{failed_line}:28\r\n".encode()
        prefix = b"" if source == without_std else "before:中文😀".encode()
        joined = check_process.run([image], cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60, check=False)
        check(split.returncode == joined.returncode == 3 and split.stdout == prefix
              and split.stderr == expected and joined.stdout == prefix + expected,
              f"{link_mode} {subsystem} {name}: {split!r}, {joined!r}")
        runs += 2
    return runs


def standard_stream_exports(compiler: Path, cwd: Path) -> None:
    c_export = 'module panic_export; export "C" i32 checked(~i32 divisor) => 1 / divisor;'
    for mode in ("static", "dynamic"):
        callees: list[list[bytes]] = []
        for options in ((), ("--no-std",)):
            ir = compile_ok(compiler, cwd, *options, "--crt", mode, "--literal-code", c_export, "--emit", "ir")
            check(re.search(rb"^define (?!internal)[^\n]* @checked\(", ir, re.MULTILINE) is not None, "C export lost")
            check(b"flushPendingConsoleOutput" not in ir, "unexpected pending-console flush dependency")
            panic_body = ir.split(b"define internal void @aoo.panic(", 1)[1].split(b"\n}", 1)[0]
            check(b"@fwrite(" in panic_body and b"@WriteConsoleW(" in panic_body, "missing panic output branch")
            callees.append(re.findall(rb'\bcall [^@\n]*@("[^"\n]+"|[-\w.$]+)\(', panic_body))
        check(callees[0] == callees[1], f"{mode} CRT: panic callees differ with --no-std: {callees}")


def exported_field_pack(compiler: Path, cwd: Path) -> int:
    library = cwd / "library.aoo"
    library.write_text("module library; export type Tuple<type... Ts> [ public Ts... items; ]", encoding="utf-8")
    source = '''import library:Tuple;
i32 main() {
    Tuple<u8, u16> pair = [7, 35];
    auto [x, y] = pair;
    return x as i32 + y as i32;
}'''
    image = cwd / "tuple.exe"
    runs = 0
    for flags in ((), ("-O2",)):
        compile_ok(compiler, cwd, "--no-std", "--literal-code", source, library, *flags, "-o", image)
        result = invoke(image, cwd=cwd)
        check(result.returncode == 42 and not result.stdout and not result.stderr, repr(result))
        runs += 1
    return runs


def iterator_runs(compiler: Path, cwd: Path, allocator: tuple[Path, Path]) -> int:
    ordinary: tuple[tuple[str, tuple[str | Path, ...]], ...] = (
        ("generators", ()),
        ("iterator_never_finishes", ()),
        ("iterator_lifetimes", ()),
        ("iterator_lifetimes", ("--no-std", CASES.parent / "fixtures" / "std" / "iterator.aoo")),
        ("builtin_iterators", ()),
        ("condition_loop_heads", ()),
        ("iterator_allocations", allocator),
        ("iterator_adapter_allocations", allocator),
        ("iterator_without_step", ("--no-std",)),
    )
    panics: tuple[tuple[str, tuple[str | Path, ...], str, str], ...] = (
        ("iterator_finished", (), "resuming a finished iterator", "iterator();"),
        ("iterator_recursive_resume", (), "resuming a running iterator", "(*iteratorSlot)();"),
        ("iterator_recursive_destroy", (), "destroying a running iterator", "~*slot;"),
        ("iterator_allocation_failure", allocator, "iterator frame allocation failed", "u8~>void generator()"),
    )
    image = cwd / "iterator.exe"
    dump = cwd / "iterator.jsonl"
    for flags in ((), ("-O2", "--no-wrappable-checks")):
        for name, inputs in ordinary:
            source = CASES / f"{name}.aoo"
            compile_ok(compiler, cwd, source, *inputs, *flags, "--emit", f"mir={dump}", "--emit", f"exe={image}")
            bodies = mir_functions(dump.read_bytes())
            check(bodies and all(row["complete"] for row in bodies), f"{name}: incomplete MIR")
            if name == "iterator_adapter_allocations":
                captured = {local["type"] for row in bodies if row["function"] == "map" and "generatorReturn" in row
                            for local in row["locals"] if local["name"] == "f"}
                check(captured == {"[u32!]u32(u32)!", "u32(u32)!", "[]u32(u32)!"}, f"map changed callable representations: {captured}")
            for row in bodies:
                if "generatorReturn" not in row:
                    continue
                block = row["blocks"][0]
                check(block["exit"]["kind"] == "generator-start", f"{name}: missing generator entry")
                check(len(block["exit"]["edges"]) == 2, f"{name}: missing unstarted cleanup")
                for block in row["blocks"]:
                    exit = block["exit"]
                    if exit["kind"] == "yield":
                        suspended = exit.get("suspendedLocals", [])
                        check(len(exit["edges"]) == 2 and all(row["locals"][i]["name"] != "$yield" for i in suspended),
                              f"{name}: incorrect suspension or cleanup metadata")
            result = invoke(image, cwd=cwd)
            check(result.returncode == 42 and result.stdout == result.stderr == b"", f"{name} {flags}: {result}")

        for name, inputs, reason, marker in panics:
            source = CASES / f"{name}.aoo"
            compile_ok(compiler, cwd, source, *inputs, *flags, "-o", image)
            text = source.read_text(encoding="utf-8")
            start = text.index(marker)
            line = text.count("\n", 0, start) + 1
            column = start - text.rfind("\n", 0, start)
            expected = f"panic: {reason}\nat {source}:{line}:{column}\n".encode()
            result = invoke(image, cwd=cwd)
            check(result.returncode == 3 and not result.stdout and result.stderr.replace(b"\r\n", b"\n") == expected,
                  f"{name} {flags}: {result}, expected {expected!r}")
    return 2 * (len(ordinary) + len(panics))


def visibility_runs(compiler: Path, cwd: Path) -> int:
    helper = cwd / "visibility_generic.aoo"
    left = cwd / "visibility_left.aoo"
    right = cwd / "visibility_right.aoo"
    implementation = """import execute:{{run, Score}};
import std:{{format:Display, io:{{ByteSink, println}}}};
u8 global = {value};
u8 helper() => global;
trait Local {{ u8 score(self); }}
type Node {{}}
trait Local in Node {{ u8 score(self) => helper(); }}
trait Score in Node {{ u8 value(self) => helper(); }}
u8 dispatch<type T>(T value) => value.score();
export u8 {name}<type T>(T value) {{
    Node node {{}};
    return helper() + dispatch(node);
}}
export u8 {through}() {{ Node node {{}}; return run(node); }}
type Label {{}}
trait Display in Label {{
    void format<ByteSink S>(self, S! out) => (ByteSink in out).append("{name}");
}}
export void {print}() {{ Label label {{}}; println(label); }}
"""
    left.write_text("module peers;\n" + implementation.format(value=5, name="left", through="runLeft", print="printLeft"),
                    encoding="utf-8")
    right.write_text("module peers;\n" + implementation.format(value=16, name="right", through="runRight", print="printRight"),
                     encoding="utf-8")
    helper.write_text("""module execute;
export trait Score { u8 value(self); }
export u8 run<Score T>(T item) => item.value();
""", encoding="utf-8")
    client = cwd / "visibility_main.aoo"
    client.write_text("""import peers:{left, right, runLeft, runRight, printLeft, printRight};
i32 main() {
    printLeft();
    printRight();
    return (left(0u8) + right(0u8) + runLeft() + runRight()) as i32;
}
""", encoding="utf-8")
    for inputs in ((left, right, helper, client), (client, helper, right, left)):
        for flags in ((), ("-O2",)):
            image = cwd / "visibility.exe"
            compile_ok(compiler, cwd, *inputs, *flags, "-o", image)
            program = invoke(image, cwd=cwd)
            check(program.returncode == 63 and program.stdout.splitlines() == [b"left", b"right"]
                  and not program.stderr, f"private declarations {inputs} {flags}: {program}")
    return 4


def reexport_runs(compiler: Path, cwd: Path) -> int:
    declarations = cwd / "shapes.aoo"
    declarations.write_text("""module shapes;
public:
type Point { public i32 x; }
i32 original(module:Point point) => point.x;
""", encoding="utf-8")
    facade = cwd / "facade.aoo"
    facade.write_text("""module shapes;
export module:{Point as Position, original as measure};
export module:Position as Location;
""", encoding="utf-8")
    client = cwd / "client.aoo"
    client.write_text("""import shapes:{Location, measure};
import std:io:{print as say, *};
bool originalName() => Location:type:name == "Point";
i32 main() {
    if (!originalName()) return 1;
    say("renamed");
    Location point = {x = 42};
    return measure(point);
}
""", encoding="utf-8")
    for inputs in ((facade, declarations, client), (client, declarations, facade)):
        image = cwd / "reexport.exe"
        compile_ok(compiler, cwd, *inputs, "-o", image)
        program = invoke(image, cwd=cwd)
        check(program.returncode == 42 and program.stdout == b"renamed" and not program.stderr, repr(program))
    return 2


def allocator_runs(compiler: Path, cwd: Path) -> int:
    allocator = allocation_shim(cwd)
    return callable_runs(compiler, cwd, allocator) + iterator_runs(compiler, cwd, allocator) + function_trait_closures(compiler, cwd, allocator)


def aggregate_storage(compiler: Path, cwd: Path) -> int:
    source = CASES / "aggregate_storage.aoo"
    image, ir_path = cwd / "aggregate_storage.exe", cwd / "aggregate_storage.ll"
    for flags in ((), ("-O2",)):
        compile_ok(compiler, cwd, source, "--no-std", *flags, "--emit", f"ir={ir_path}", "--emit", f"exe={image}")
        program = invoke(image, cwd=cwd)
        check(program.returncode == 42 and not program.stdout and not program.stderr, f"{flags}: {program!r}")
        if flags:
            continue
        ir = ir_path.read_text(encoding="utf-8")
        functions = dict(re.findall(r"^define [^\n]* @aoo\.\d+\.\d+\.([\w.]+)\([^\n]*\{\n(.*?)^}", ir, re.MULTILINE | re.DOTALL))
        memcpy = r"call void @llvm\.memcpy\.[^(]+\([^\n]*, i64 {}, i1 false\)"
        for name, size in (("fixedCopy", 8), ("staticFieldCopy", 16), ("moveCopy", 4)):
            check(re.search(memcpy.format(size), functions[name]) is not None, f"{name}: no {size}-byte memcpy")
        for name in ("sameRootCopy", "copyThroughAlias", "dynamicCopy", "traitCopy", "generate.resume"):
            body = functions[name]
            # These functions may still copy between independent temporary roots.
            # An access through the original storage must retain a typed load.
            check(re.search(r"\bload (?:%[\w.]+\.Pair|\[2 x i32\]),", body) is not None,
                  f"{name}: no aggregate load")
        for name in ("emptyCopy", "generate.init", "generate.resume", "generate.destroy"):
            check("@llvm.memcpy." not in functions[name], f"{name}: unexpected memcpy")
        check("alloca ptr" not in functions["fixedCopy"] and "load ptr" not in functions["fixedCopy"],
              "fixed scalar and aggregate locals should use their own storage")
        for name in ("rebindLoop", "generate.resume"):
            check("load ptr" in functions[name], f"{name}: missing indirect address slot")
    return 2


def enum_storage(compiler: Path, cwd: Path) -> int:
    source = CASES / "enum_storage.aoo"
    image, ir_path = cwd / "enum_storage.exe", cwd / "enum_storage.ll"
    for flags in ((), ("-O2",)):
        compile_ok(compiler, cwd, source, "--no-std", *flags, "--emit", f"ir={ir_path}", "--emit", f"exe={image}")
        program = invoke(image, cwd=cwd)
        check(program.returncode == 42 and not program.stdout and not program.stderr, f"{flags}: {program!r}")
        if flags:
            continue
        ir = ir_path.read_text(encoding="utf-8")
        functions = dict(re.findall(r"^define [^\n]* @aoo\.\d+\.\d+\.([\w.]+)\([^\n]*\{\n(.*?)^}", ir, re.MULTILINE | re.DOTALL))
        clear = r"call void @llvm\.memset\.[^(]+\(ptr align 1 ([^,]+), i8 0, i64 33, i1 false\)"
        check(re.search(r"store %aoo\.\d+\.Boundary zeroinitializer,", functions["boundary"]) is not None,
              "32-byte enum must keep its ordinary zero store")
        for name in ("boundary", "zero"):
            check("@llvm.memset." not in functions[name], f"{name}: unexpected memset")
        for name, tag, payload in (("bigPayload", 2, r"\[32 x i8\]"), ("smallPayload", 1, "i8"), ("noPayload", 0, None)):
            body = functions[name]
            cleared = re.search(clear, body)
            check(cleared is not None, f"{name}: missing complete enum zeroing")
            storage = re.escape(cleared[1])
            pattern = rf"store i8 {tag}, ptr {storage}, align 1"
            if payload is not None:
                pattern += (rf"[\s\S]*?([^\s]+) = getelementptr i8, ptr {storage}, i64 1"
                            rf"[\s\S]*?store {payload} [^,]+, ptr \1, align 1")
            check(re.search(pattern, body[cleared.end():]) is not None, f"{name}: tag or payload out of order")
        body = functions["untagged"]
        cleared = re.search(clear, body)
        check(cleared is not None, "untagged: missing complete enum zeroing")
        stores = re.findall(rf"store i8 ([^,]+), ptr {re.escape(cleared[1])}, align 1", body[cleared.end():])
        check(len(stores) == 1, "untagged: expected only the payload at offset zero")
        check(len(re.findall(clear, functions["stream.resume"])) == 3, "generator variant zeroing")
    return 2


def function_trait_closures(compiler: Path, cwd: Path, allocator: tuple[Path, Path]) -> int:
    source = CASES / "function_trait_closures.aoo"
    for flags in ((), ("-O2",)):
        image = cwd / "function_trait_closures.exe"
        compile_ok(compiler, cwd, source, *allocator, *flags, "-o", image)
        program = invoke(image, cwd=cwd)
        check(program.returncode == 42 and not program.stdout and not program.stderr, repr(program))

    function, closure = cwd / "function.aoo", cwd / "closure.aoo"
    function.write_text("module polydispatch; public trait Overlap {}\ntrait Overlap in u8() {}", encoding="utf-8")
    closure.write_text("module polydispatch; trait module:Overlap in []u8() {}", encoding="utf-8")
    for sources in ((function, closure), (closure, function)):
        result = compile_command(compiler, "--no-std", *sources, "--emit", "mir", cwd=cwd)
        diagnostics = [(row[1], int(row[2]), int(row[3]), row[7]) for row, _ in diagnostic_messages(result) if row[6] == "error"]
        check(result.returncode == 1 and diagnostics == [(str(closure), 1, 35, "type.duplicate-implementation")], result.stderr.decode())

    conditioned = "trait Overlap {} trait Overlap in u8() if true {} trait Overlap in []u8() if false {}\n"
    call = "bool probe() => Overlap in []u8();"
    compile_ok(compiler, cwd, "--no-std", "--literal-code", conditioned + call, "--emit", "mir")
    result = compile_command(compiler, "--no-std", "--literal-code", conditioned.replace("if false", "if true") + call, "--emit", "mir", cwd=cwd)
    diagnostics = [(int(row[2]), row[7]) for row, _ in diagnostic_messages(result) if row[6] == "error"]
    check(result.returncode == 1 and diagnostics == [(2, "type.duplicate-implementation")], result.stderr.decode())
    return 2


def trait_order(compiler: Path, cwd: Path) -> None:
    client = CASES / "trait_order_client.aoo"
    library = CASES / "trait_order_library.aoo"
    for inputs in ((client, library), (library, client)):
        for flags in ((), ("-O2",)):
            image = cwd / "order.exe"
            compile_ok(compiler, cwd, *inputs, *flags, "-o", image)
            program = invoke(image, cwd=cwd)
            check(program.returncode == 6 and not program.stdout and not program.stderr,
                  f"trait constraints {inputs} {flags}: {program}")


def reflection_runs(compiler: Path, cwd: Path) -> int:
    header = CASES.parent / "fixtures/c-interop.h"
    runtime = CASES / "reflection_runtime.aoo"
    fixes = CASES / "reflection_fixes.aoo"
    paths = CASES / "reflection_paths.aoo"
    library = CASES / "reflection_origin_library.aoo"
    facade = CASES / "reflection_origin_facade.aoo"
    module = CASES / "reflection_origin_c.aoo"
    origins = CASES / "reflection_origins.aoo"
    cases: tuple[tuple[tuple[Path | str, ...], bytes], ...] = (
        ((CASES / "reflection_items.aoo", "--no-std"), b""),
        ((runtime,), b"active=1\nid=44\nbalance=-7\nlead=7\n[1]=8\n[2]=9\n"),
        ((fixes, "--no-std"), b""),
        ((paths, "--no-std"), b""),
        ((origins, library, facade, module, header, "--no-std"), b""),
        ((origins, module, facade, library, header, "--no-std"), b""),
    )
    for inputs, stdout in cases:
        for flags in ((), ("-O2",)):
            image = cwd / "reflection.exe"
            mir = cwd / "reflection.jsonl"
            compiled = compile_command(compiler, *inputs, *flags, "--emit", f"mir={mir}", "--emit", f"exe={image}", cwd=cwd)
            warnings = {
                runtime: (("factory():type:size", "type.unevaluated-path"), ("result = match input", "flow.unreachable")),
                fixes: (("point():x:name", "type.unevaluated-path"), ("return false;", "flow.unreachable"),
                        ("match e { (v)", "flow.unreachable"), ("if (!plainType", "flow.unreachable"),
                        ("if (!indexValue", "flow.unreachable")),
                paths: (("make(7):x:Type;", "type.unevaluated-path"), ("make(7):x:Type(u8)", "type.unevaluated-path"),
                        ("get().point:x:Type", "type.unevaluated-path"), ("((make(n))):x:Type", "type.unevaluated-path"),
                        ("make(7):x:Type ==", "type.unevaluated-path"), ("return 4;", "flow.unreachable")),
            }
            text = Path(inputs[0]).read_text(encoding="utf-8")
            expected_warnings: set[tuple[int, str]] = {
                (text[:text.index(marker)].count("\n") + 1, code)
                for marker, code in warnings.get(Path(inputs[0]), ())
            }
            actual = {(int(match[2]), match[7]) for match, _ in diagnostic_messages(compiled)}
            check(compiled.returncode == 0 and actual == expected_warnings, compiled.stderr.decode())
            bodies = records("mir", mir.read_bytes())
            check(bodies and all(row["complete"] for row in bodies), f"{inputs}: incomplete MIR")
            program = invoke(image, cwd=cwd)
            check(program.returncode == 0 and not program.stderr and program.stdout.replace(b"\r\n", b"\n") == stdout,
                  f"{inputs} {flags}: exit {program.returncode}, stdout {program.stdout!r}, stderr {program.stderr!r}")
    return 2 * len(cases)


def standard_library_foundation_runs(compiler: Path, cwd: Path) -> int:
    header = CASES.parent / "fixtures/c-interop.h"
    cases = (
        ("trait_reflected_signature", ("--no-std",)),
        ("constructed_iterator_receiver", ()),
        ("expanded_match_payload", ("--no-std",)),
        ("reflection_field_defaults", ("--no-std", header)),
    )
    image = cwd / "program.exe"
    mir = cwd / "program.jsonl"
    typed = cwd / "types.jsonl"
    for name, options in cases:
        source = CASES / f"{name}.aoo"
        for flags in ((), ("-O2",)):
            compile_ok(compiler, cwd, source, *options, *flags, "--emit", f"types={typed}",
                       "--emit", f"mir={mir}", "--emit", f"exe={image}")
            check(bool(records("types", typed.read_bytes())), f"{name} {flags}: no type records")
            functions = records("mir", mir.read_bytes())
            check(bool(functions) and all(row["complete"] for row in functions), f"{name} {flags}: incomplete MIR")
            result = invoke(image, cwd=cwd)
            check(result.returncode == 42 and not result.stdout and not result.stderr,
                  f"{name} {flags}: exit {result.returncode}, stdout {result.stdout!r}, stderr {result.stderr!r}")
    return 2 * len(cases)


def standard_library_foundation_errors(compiler: Path, cwd: Path) -> None:
    step_source = """u8~>void items() { yield 7; }
void read() { u8~>void source = items(); source(); }"""
    endless_source = """u8~>^ items() { for { yield 7; } }
void read() {
    auto source = items();
    for auto item in source { break; }
    source();
}"""
    cases: tuple[tuple[str, tuple[tuple[int, int, str], ...]], ...] = (
        ("""
trait Apply<type Y> { F:type:ReturnType apply<type F, type G>(self, F f, G g); }
type Seven {
    trait Apply<u8> { G:type:ReturnType apply<type F, type G>(self, F f, G g) => g(7); }
}
""".strip(), ((3, 41, "type.trait-signature"),)),
        ("""
trait Apply<type Y> { F:type:ReturnType apply<type F>(self, F f); }
type Seven { trait Apply<u8> { F:type:ReturnType apply<type F>(self!, F f) => f(7); } }
""".strip(), ((2, 50, "type.trait-signature"),)),
        ("""
trait Apply<type Y> { F:type:ReturnType apply<type F>(self, F f); }
type Seven { trait Apply<u8> { F:type:ElementType apply<type F>(self, F f) => f[0]; } }
""".strip(), ((2, 51, "type.trait-signature"),)),
        (step_source, ((2, 42, "type.iterator-step-missing"),)),
        (endless_source, ((5, 5, "type.iterator-step-missing"),)),
        ("""
type First { public u8 number = Second:number:default_value; }
type Second { public u8 number = First:number:default_value; }
""".strip(), ((2, 47, "type.declaration-cycle"),)),
        ("""
type Settings { u8 retries = 3; }
u8 read(Settings settings) => settings.(Settings:retries);
""".strip(), ((2, 41, "type.private-field"),)),
        ("""
type Settings { public u8[] title = "untitled"; }
bool compare = Settings:title:default_value == "untitled";
""".strip(), ((2, 16, "type.global-initializer"),)),
        ("""
type Settings { public u8 port; }
u8 value = Settings:port:default_value;
""".strip(), ((2, 26, "type.field-default"),)),
        ("""
type Owned {
    public u32 n;
    ~self {}
}
type Settings { public Owned item = {n = 5}; }
""".strip(), ((5, 37, "type.default-constant"),)),
        ("""
type Need { public u32 value; }
Need missing<type T>() => T {};
i32 main() { Need value = missing<Need>(); return 0; }
""".strip(), ((2, 30, "type.missing-field"),)),
        ("""
enum Made<type T> { Ok(T), else: Bad }
type Digit { public u32 n; ~self {} }
Made<T> make<type T>(~T value) => Ok(~value);
void consume(~Digit value) {}
void check<type... Ts>(~Ts... values) {
    ...'t(match make(~values't) { Ok(v) { consume(~v); consume(~v); } Bad {} });
}
i32 main() { check(Digit {n = 1}, Digit {n = 2}); return 0; }
""".strip(), ((6, 64, "own.use-void"), (6, 64, "own.use-void"))),

    )
    for source, expected in cases:
        result = compile_command(compiler, "--no-std", "--literal-code", source, "--emit", "mir", cwd=cwd)
        issues = tuple((int(issue[2]), int(issue[3]), issue[7]) for issue, _ in diagnostic_messages(result))
        check(result.returncode == 1 and issues == expected, result.stderr.decode())

    step = cwd / "step.aoo"
    step.write_text("""module std:iterator;
export enum Step<type Y, type R> { Yielded(Y), Returned(R) }""", encoding="utf-8")
    for source, line, column in ((step_source, 2, 42), (endless_source, 5, 5)):
        result = compile_command(compiler, "--no-std", "--literal-code", source, step, "--emit", "mir", cwd=cwd)
        issues = tuple((int(issue[2]), int(issue[3]), issue[7]) for issue, _ in diagnostic_messages(result))
        check(result.returncode == 1 and issues == ((line, column, "type.iterator-step-shape"),), result.stderr.decode())

    direct = """u32~>^ items() { for { yield 7; } }
void read() {
    auto it = items();
    u32 n = it();
}"""
    result = compile_command(compiler, "--literal-code", direct, "--emit", "mir", cwd=cwd)
    issues = tuple((int(issue[2]), int(issue[3]), issue[7]) for issue, _ in diagnostic_messages(result))
    check(result.returncode == 1 and issues == ((4, 13, "type.mismatch"),), result.stderr.decode())


def language_identity_runs(compiler: Path, cwd: Path) -> int:
    image = cwd / "language.exe"
    mir = cwd / "language.mir"
    target = CASES / "target_branches.aoo"
    header = CASES.parent / "fixtures/top_level_if.h"
    for flags, expected in (((), 7), (("-D", "extended"), 7), (("--flag", "extended"), 42),
                            (("--flag", "extended", "--flag", "extended"), 42),
                            (("--flag", "extended,other"), 7), (("--flag", "扩展"), 42)):
        compile_ok(compiler, cwd, target, header, *flags, "-o", image)
        result = invoke(image, cwd=cwd)
        check(result.returncode == expected and not result.stdout and not result.stderr, repr(result))
    pair = (CASES / "trait_intersection.aoo", CASES / "trait_intersection_lib.aoo")
    for flags, inputs in (((), pair), (("-O2",), pair[::-1])):
        compile_ok(compiler, cwd, *inputs, *flags, "--emit", f"mir={mir}", "--emit", f"exe={image}")
        functions = mir_functions(mir.read_bytes())
        check(any(block["exit"].get("dispatchComponent") is not None for function in functions for block in function["blocks"]),
              "intersection dispatch is missing from MIR")
        result = invoke(image, cwd=cwd)
        check(result.returncode == 42 and not result.stdout and not result.stderr, repr(result))
    return 8


def statement_and_option_runs(compiler: Path, cwd: Path) -> int:
    image = cwd / "case.exe"
    cases = (
        ("expansion_statements", (), b""),
        ("trait_pointer_forwarding", (), b""),
        ("build_options", (), b"false::"),
        ("build_options", ("--flag", "flavor"), b"true::"),
        ("build_options", ("--flag", "flavor", "--no-flag", "flavor"), b"false::"),
        ("build_options", ("--no-flag", "flavor", "--flag", "flavor"), b"true::"),
        ("build_options", ("--option", "flavor="), b"false::"),
        ("build_options", ("--option", "flavor=red"), b"false:red:red"),
        ("build_options", ("--option", "flavor=old", "--option", "flavor=new"), b"false:new:new"),
        ("build_options", ("--flag", "flavor", "--option", "flavor=a=b"), b"true:a=b:a=b"),
        ("build_options", ("--option", "flavor=\u96ea"), "false:\u96ea:\u96ea".encode()),
    )
    for source, flags, stdout in cases:
        compile_ok(compiler, cwd, CASES / f"{source}.aoo", *flags, "-o", image)
        result = invoke(image, cwd=cwd)
        check(result.returncode == 0 and result.stdout == stdout and not result.stderr, (source, flags, result))
    for flag, value, expected in (
        ("--option", "ssl", "--flag ssl"),
        ("--flag", "a=b", "--option a=b"),
        ("--no-flag", "a=b", "--option a=b"),
        ("--flag", "", "name"),
        ("--no-flag", "", "name"),
        ("--option", "=value", "name"),
    ):
        result = compile_command(compiler, flag, value, "--literal-code", "void main() {}", cwd=cwd)
        check(result.returncode and expected in result.stderr.decode(), result.stderr.decode())
    source = 'import std:io:print; void f() { print("loaded"); }'
    switches = (
        (("--std", "--no-std"), False),
        (("--no-std", "--std"), True),
        (("--std-module", "std:io", "--no-std-module", "std:io"), False),
        (("--no-std-module", "std:io", "--std-module", "std:io"), True),
        (("--no-std", "--std-module", "std:io"), False),
    )
    for flags, available in switches:
        result = compile_command(compiler, *flags, "--literal-code", source, "--emit", "types", cwd=cwd)
        check((result.returncode == 0) == available, (flags, result.stderr.decode()))
    run_case(compiler, cwd, "wrapping", 1, "--wrappable-checks", "--no-wrappable-checks")
    run_case(compiler, cwd, "wrapping", PANICS["wrapping"], "--no-wrappable-checks", "--wrappable-checks")
    return len(cases) + 8 + len(switches)


def syntax_comparison_diagnostics(compiler: Path, cwd: Path) -> int:
    prefix = ("u32 f(u32 x) => x; type C { public void g(self) {} } "
              "void check(u32 a, u32! b, u8[2] s, C c, u8*? p) { ")
    for marker, pattern in (
        (" (", "u32 case = f (a);"), (" (", "c.g ();"), (" [", "u8 case = s [0];"),
        (" [", "u8 case = s [..][0];"), (" [", "u8 case = s [..=1][0];"),
        (" ++", "b ++;"), (" --", "b --;"), (" ??", "auto case = p ??;"),
        (" /* gap */", "c.g /* gap */ ();"), (" (", "f<u8> (a);"),
    ):
        code = prefix + pattern + " }"
        output = compile_command(compiler, "--no-std", "--literal-code", code, "--emit", "types", cwd=cwd)
        error, = diagnostic_messages(output)
        column = len(prefix) + pattern.index(marker) + 1
        check(output.returncode == 1 and error[0][7] == "parse.postfix-adjacency"
              and int(error[0][3]) == column, output.stderr.decode())
    for code in (
        "void g(u8 x) {} void f(bool b, u8 a) { if (b) (g(a)); }",
        "type Triple [public u8 a,b,c;] Triple value = Triple [1,2,3];",
        "enum En:u8 { A = 1 (u8*) get(self) => as u8*; }",
        "void f() { auto fn = [] u32 (u32 a) => a; }",
        "void f(u8 a, u8 b, bool c) { if a == b (c); }",
        "void f(u8 a) { 1 (a); }",
        'void f(u8 a) { "x" (a); }',
        "void f(u8 a, u8 b, u8 c) { a <b> (c); }",
        "void f() {} void g() { f \n (); }",
        "u32 f(u32 x, bool c) { return x + if (c) 1 else 2; }",
        "u32 f(u32 x) { return (x + ) (x); }",
    ):
        output = compile_command(compiler, "--no-std", "--literal-code", code, "--emit", "types", cwd=cwd)
        check(b"parse.postfix-adjacency" not in output.stderr, output.stderr.decode())
    original = 'import std:io:println; void f(u8 a) { println<"dwa", "4t"> (a); }'
    output = compile_command(compiler, "--literal-code", original, "--emit", "types", cwd=cwd)
    issue, = diagnostic_messages(output)
    check(issue[0][7] == "parse.postfix-adjacency" and int(issue[0][3]) == original.index(" (a)") + 1,
          output.stderr.decode())
    code = "u8 f<type T>(T s) => s [0]; void g(u8[1] a, u8[2] b) { f(a); f(b); }"
    output = compile_command(compiler, "--no-std", "--literal-code", code, "--emit", "types", cwd=cwd)
    check([match[7] for match, _ in diagnostic_messages(output)] == ["parse.postfix-adjacency"], output.stderr.decode())
    code = "type A { public u8 x; } u8 f(A[1] s) => s [0].nope;"
    output = compile_command(compiler, "--no-std", "--literal-code", code, "--emit", "types", cwd=cwd)
    check([match[7] for match, _ in diagnostic_messages(output)] == ["parse.postfix-adjacency", "type.unknown-member"],
          output.stderr.decode())
    output = compile_command(compiler, "--no-std", "--literal-code", "void f() {} void g() { ...f(); }",
                    "--emit", "mir", cwd=cwd)
    check([match[7] for match, _ in diagnostic_messages(output)] == ["resolve.pack-expansion"], output.stderr.decode())
    prefix = "u8 g() => 7; ^ die() { for {} } void f(i32 a, u8 b, f64 c, bool flag) { "
    for expression in (
        "a < 3", "a < 1 + 2", "a < (-3)", "3 < (4)", "a < (3)", "(3) < a", "a == (3)",
        "a < ((3))", "a < (1 + 2)", "c < (3.5)", "a > (3)", "a <= (3)", "a != (3)",
        "(if (die()) g() else 5) == 3", "(if (die()) g() else 5) < 3", "(if (die()) 5 else 6) == 3",
        "(if (if (flag) { return; } else { return; }) g() else 5) == 3",
        "3 == (if (die()) g() else 5)", "(if (die()) g() else 5) == b",
    ):
        output = compile_command(compiler, "--no-std", "--literal-code", prefix + f"bool case = {expression}; }}",
                        "--emit", "types", cwd=cwd)
        check(output.returncode == 0 and all(match[6] == "warning" for match, _ in diagnostic_messages(output)),
              output.stderr.decode())
    compile_ok(compiler, cwd, "--no-std", "--literal-code", prefix + "i32 num = a + (3); }", "--emit", "types")
    compile_ok(compiler, cwd, "--no-std", "--literal-code",
               "bool test<type T>(T x) => x < ((3)); bool f(u8 x) => test(x);", "--emit", "types")
    for expression, expected in (("b < (300)", "type.literal-range"), ("b < 300", "type.literal-range"),
                                 ("(if (die()) g() else 1 / 0) == 3", "type.literal-zero")):
        output = compile_command(compiler, "--no-std", "--literal-code", prefix + f"bool case = {expression}; }}",
                        "--emit", "types", cwd=cwd)
        issue, = diagnostic_messages(output)
        check(issue[0][7] == expected, output.stderr.decode())
    return 50


def declaration_and_dup_conditions(compiler: Path, cwd: Path) -> int:
    equivalent = (
        ("u8[2] global = [1, 2];", "u8[2] global [1, 2];"),
        ("u8[2] xs = [1; 2], ys = [3, 4];", "u8[2] xs[1; 2], ys [3, 4];"),
        ("u8[auto] items = [...x];", "u8[auto] items [...x];"),
        ("u8[3] items = [... = x];", "u8[3] items [...=(x)];"),
        ("auto [j, k] = xs;", "auto[j, k] = xs;"),
        ("auto! [m, n] = xs;", "auto![m, n] = xs;"),
        ("u8[1] it = [1]", "u8[1] it [1]"),
    )
    code = """u8[2] global = [1, 2];
u8 spread(u8[3] x) { u8[3] items = [... = x]; return items[2]; }
u8 expanded(u8... x) { u8[auto] items = [...x]; return items[0]; }
i32 main() {
    u8[2] xs = [1; 2], ys = [3, 4];
    auto [j, k] = xs;
    { auto! [m, n] = xs; m++; }
    for (u8[1] it = [1]; j > 20;) {}
    return (j + k + ys[0] + global[0] + spread([1, 2, 3]) + expanded(4u8)) as i32;
}
"""
    shorthand = code
    for original, replacement in equivalent:
        shorthand = shorthand.replace(original, replacement)
    def normal(value: object) -> object:
        if is_array(value):
            return [normal(item) for item in value]
        if is_object(value):
            return {key: normal(item) for key, item in value.items() if key not in {"begin", "end"}}
        return value
    texts = [compile_ok(compiler, cwd, "--no-std", "--literal-code", text, "--emit", "mir") for text in (code, shorthand)]
    check([normal(row) for row in records("mir", texts[0])] == [normal(row) for row in records("mir", texts[1])],
          "Declaration shorthand changed MIR")
    image = cwd / "shorthand.exe"
    for text in (code, shorthand):
        compile_ok(compiler, cwd, "--no-std", "--literal-code", text, "-o", image)
        check(invoke(image, cwd=cwd).returncode == 13, "Declaration shorthand changed the native result")

    declarations = """trait Number { u8 kind(self); }
trait Number in u8 { u8 kind(self) => 1; }
enum Tag { A, B }
usize Limit = 3;
type A1<type T> { public T v; dup = MODE if Number in T; }
type A2<type T> { public T v; dup = MODE if T:type:size == 1; }
type A3<type T> { public u8 v; dup = MODE if T:type:is_enum; }
type A4<type T, usize N> { public T[N] v; dup = MODE if N > 2; }
type A5<type T> { public T v; dup = MODE if Limit > 2; }
type A6<type T> { public T v; dup = MODE if T:type:dup_auto && T:type:size == 1; }
"""
    image = cwd / "conditions.exe"
    count = 4
    for mode in ("auto", "void"):
        source = declarations.replace("MODE", mode)
        for name, yes, no in (("A1", "u8", "u16"), ("A2", "u8", "u16"), ("A3", "Tag", "u8"),
                              ("A4", "u8, 3", "u8, 2"), ("A5", "u8", ""), ("A6", "u8", "u16")):
            source += f'\n#error_if(!{name}<{yes}>:type:dup_{mode}, "true condition");'
            if no:
                source += f'\n#error_if({name}<{no}>:type:dup_{mode}, "false condition");'
        if mode == "auto":
            source += "\nu8 copy(A1<u8> a) { A1<u8> result = a; return a.v + result.v; }"
            source += "\ni32 main() => copy(A1<u8> {v = 3}) as i32;"
            compile_ok(compiler, cwd, "--no-std", "--literal-code", source, "-o", image)
            check(invoke(image, cwd=cwd).returncode == 6, "Implicit duplication did not keep the source available")
        else:
            compile_ok(compiler, cwd, "--no-std", "--literal-code", source, "--emit", "types")
        count += 11
    for source, expected in (
        ("type A<type T> { public T v; dup = auto if A<T>:type:dup_auto; } void f(A<u8> a) { A<u8> b = a; }", ["own.dup-cycle"]),
        ("trait Number { u8 kind(self); } type A<type T> { public T v; dup = auto if Number in A<T>; } "
         "trait Number in A<type T> if A<T>:type:dup_auto { u8 kind(self) => 1; } "
         "void f(A<u8> a) { A<u8> b = a; }", ["own.dup-cycle"]),
        ("type W<type T> { public T v; } type A { public u8 v; dup = void if !W<A>:type:dup_void; } "
         "void copy(W<A> w) { W<A> x = dup w; }", ["own.dup-cycle"]),
        ("type A { public u8 v; dup = auto if A[1]:type:dup_auto; } bool x = A[1]:type:dup_auto;", ["own.dup-cycle"]),
        ("type A { public u8 v; dup = auto if true || A:type:dup_auto; } "
         "type B<type T> { public T v; dup = auto if T == u8 || B<T>:type:dup_auto; } "
         "type C { public u8 v; dup = auto if false && C:type:dup_auto; } "
         "bool a = A:type:dup_auto; bool b = B<u8>:type:dup_auto; bool c = C:type:dup_auto;", []),
        ("type A<type T> { public T v; dup = auto if Unknown; } void f(A<u8> a) { A<u8> b = a; }", ["type.unknown-name"]),
        ("type A<type T> { public T v; dup = auto if T:type:dup_auto; } "
         "void eat<type T>(~T t) {} void f<type T>(A<T> a) { eat(a); }", []),
        ("type Text { ~self {} } type A<type T> { public T v; dup = auto if T:type:dup_auto && Text:type:dup_auto; } "
         "void eat<type T>(~T t) {} void f<type T>(A<T> a) { eat(a); }", ["own.missing-void-marker"]),
    ):
        output = compile_command(compiler, "--no-std", "--literal-code", source, "--emit", "mir", cwd=cwd)
        check([match[7] for match, _ in diagnostic_messages(output) if match[6] == "error"] == expected,
              output.stderr.decode())
        count += 1
    return count


def constraint_and_forwarding_diagnostics(compiler: Path, cwd: Path) -> int:
    prefix = "import std:io:println; void test(u32~>^ input) { "
    for call in ('println(f"x{input}y");', "println(input);"):
        code = prefix + call + " }"
        result = compile_command(compiler, "--literal-code", code, "--emit", "types", cwd=cwd)
        issue, = diagnostic_messages(result)
        check(issue[0][7] == "type.constraint" and int(issue[0][3]) == code.index("input", len(prefix)) + 1
              and "`Printable`" in issue[1] and b"Parameter declared here" in result.stderr, result.stderr.decode())
    nested = ("import std:format:Printable; void show<Printable T>(T[] values) {} "
              "void test((u32~>^)[] values) { show(values); }")
    result = compile_command(compiler, "--literal-code", nested, "--emit", "types", cwd=cwd)
    issue, = diagnostic_messages(result)
    check(issue[0][7] == "type.constraint" and int(issue[0][3]) == nested.rindex("values") + 1, result.stderr.decode())
    path = "\n".join((
        "import std:io:println;",
        "void first<type T>(T x) { println(x); }",
        "void second<type T>(T x) { first(x); }",
        "void third<type T>(T x) { second(x); }",
        "void fourth<type T>(T x) { third(x); }",
        "void caller(u32~>^ bad) { fourth(bad); }",
    ))
    result = compile_command(compiler, "--literal-code", path, "--emit", "mir", cwd=cwd)
    notes = re.findall(r"^note: Instantiated here at <literal-code>:(\d+):", result.stderr.decode(), re.MULTILINE)
    check(notes == ["3", "4", "5", "6"], result.stderr.decode())
    for clause, expected in (("type(self):type:size > 1", []), ("N:type:size > 1", ["type.trait-required"])):
        source = ("trait S { u32 a(self); u32 b<type N>(self, N n) if " + clause + "; } "
                  "trait S in u8 { u32 a(self) => 1; }")
        result = compile_command(compiler, "--no-std", "--literal-code", source, "--emit", "types", cwd=cwd)
        check([issue[7] for issue, _ in diagnostic_messages(result)] == expected, result.stderr.decode())
    trait, override = cwd / "trait.aoo", cwd / "override.aoo"
    trait.write_text("module shapes; export trait Shape { u32 n<type T>(self, T x) => 1; } trait Shape in Shape*;",
                     encoding="utf8")
    override.write_text("module app; import shapes:Shape; type Square { trait Shape { u32 n<type T>(self, T x) => 2; } }",
                        encoding="utf8")
    messages: list[bytes] = []
    for inputs in ((trait, override), (override, trait)):
        result = compile_command(compiler, "--no-std", *inputs, "--emit", "types", cwd=cwd)
        issue, = diagnostic_messages(result)
        check(Path(issue[0][1]) == override and issue[0][7] == "type.trait-pointer-default"
              and b"note: Forwarding implementation" in result.stderr, result.stderr.decode())
        messages.append(result.stderr)
    check(messages[0] == messages[1], repr(messages))
    for source, expected in (
        ("trait S {} trait S in S*; trait S in S*;", "type.duplicate-implementation"),
        ("trait S { void g<type T>(self!, T value) {} } trait S in S*;", "type.trait-pointer-forwarding"),
    ):
        result = compile_command(compiler, "--no-std", "--literal-code", source, "--emit", "types", cwd=cwd)
        check([issue[7] for issue, _ in diagnostic_messages(result)] == [expected], result.stderr.decode())
    return 10


def foreign_modifier_runs(compiler: Path, cwd: Path) -> int:
    source = """i32 sum<type T>(T value) {
    i32! result = 0;
    if T == i32 || T == u8 {
        #vendor:deep:unroll(4 -> [#target:unsupported, unknown tokens]) for (i32! i = 0; i < (value as i32); i++) { result += 1; }
    }
    if false { #vendor:discarded i32 unused = 1; }
    return result;
}
i32 offset(i32 x) { #vendor:applied return x + 40; }
i32 main() => offset(sum(1i32) + sum(1u8) + sum(1u16));"""

    def without_locations(value: object) -> object:
        if is_object(value):
            return {key: without_locations(item) for key, item in value.items() if key not in {"begin", "end"}}
        if is_array(value):
            return [without_locations(item) for item in value]
        return value

    plain = source.replace("#vendor:deep:unroll(4 -> [#target:unsupported, unknown tokens]) ", "")
    plain = plain.replace("#vendor:discarded ", "").replace("#vendor:applied ", "")
    image, mir = cwd / "foreign-modifier.exe", cwd / "foreign-modifier.jsonl"
    lowerings: list[object] = []
    for code, expected in ((source, [(4, "parse.ignored-compiler-identifier"), (9, "parse.ignored-compiler-identifier")]), (plain, [])):
        compiled = compile_command(compiler, "--no-std", "--literal-code", code, "--emit", f"mir={mir}", "--emit", f"exe={image}", cwd=cwd)
        messages = [(int(match[2]), match[7]) for match, _ in diagnostic_messages(compiled) if match[7] != "flow.unreachable"]
        check(compiled.returncode == 0 and messages == expected, compiled.stderr.decode())
        lowerings.append(without_locations(records("mir", mir.read_bytes())))
        result = invoke(image, cwd=cwd)
        check(result.returncode == 42 and not result.stdout and not result.stderr, repr(result))
    check(lowerings[0] == lowerings[1], "Ignoring a modifier changed MIR other than source offsets")
    return 2


def spec_rule_diagnostics(compiler: Path, cwd: Path) -> int:
    cycles = (
        ("trait Tr {} trait Tr in A if A:type:dup_auto {} type A { public u8 v; dup = auto if Tr in A; }", "Tr in A"),
        ("trait Tr {} type A { public u8 v; dup = auto if Tr in A; trait Tr if A:type:dup_auto {} }", "Tr in A"),
        ("trait Tr {} trait Tr in B if A:type:dup_auto {} type B {} type A { public u8 v; dup = auto if Tr in B; }", "Tr in B"),
    )
    cases = [
        ("enum E { A, B public u8 A(self) => 1; } E f() => E:A;", ["type.duplicate-member"]),
        ("trait S<type T> { op T(~self); op u8(~self); } bool q = S<u8> in u8;", ["type.duplicate-member"]),
        ("trait S<type T> { T height<type U>(self, U value) => self.absent(); }", ["type.unknown-member"]),
        ("enum E {...} E f<type T>(T value) => Unknown(1u8); E g() => f(1u8);", ["parse.hole"]),
        ("void f() { u8[4] s = [0; 4]; u8* p = &s [1]; }", ["parse.postfix-adjacency"]),
        ("void f(u8[4]! s) { s [1]++; }", ["parse.postfix-adjacency"]),
        ("type A<type T> { public T v; dup = auto if (if (T == u8) true else A<T>:type:dup_auto); } "
         "bool q = A<u16>:type:dup_auto;", ["own.dup-cycle"]),
        ("trait S<type T> { T first(self); u32 rank<type N>(self, N value) => 1; } "
         "trait S<u8> in S<u8>*; type C<type T> { public T item; } "
         "trait S<T> in C<type T> { T first(self) => self.item; u32 rank<type N>(self, N value) => 2; } "
         "trait Z {} trait Z in u8 if S<u8> in C<u8> {} bool q = Z in u8;", ["type.trait-pointer-default"]),
    ]
    cases.extend((
        ("u8 f<u8 N>(u8 value) { u8 upper = N; return match value { 0..upper => 1; 3 => 2; else => 3; }; } "
         "u8 g() => f<10>(1);", []),
        ("usize size = (void!):type:size; u8[auto] name = void:type:name;", []),
    ))
    for declarations, query in cycles:
        for first, second in ((query, "A:type:dup_auto"), ("A:type:dup_auto", query)):
            cases.append((f"{declarations} bool first = {first}; bool second = {second};", ["own.dup-cycle"]))
    for source, expected in cases:
        result = compile_command(compiler, "--no-std", "--literal-code", source, "--emit", "mir", cwd=cwd)
        actual = [match[7] for match, _ in diagnostic_messages(result) if match[6] == "error"]
        check(result.returncode == bool(expected) and actual == expected, result.stderr.decode())
    alpha, omega = cwd / "alpha.aoo", cwd / "omega.aoo"
    alpha.write_text("module m; export type X { public u8 item; }", encoding="utf-8")
    omega.write_text("module m; export type X { public u16 item(self) => 2; } u8 g(X a) => a.item;", encoding="utf-8")
    for first, second in ((alpha, omega), (omega, alpha)):
        result = compile_command(compiler, "--no-std", first, second, "--emit", "mir", cwd=cwd)
        text = result.stderr.decode()
        issues = [match for match, _ in diagnostic_messages(result) if match[6] == "error"]
        check(result.returncode == 1 and len(issues) == 1 and issues[0][1].endswith("omega.aoo")
              and (issues[0][2], issues[0][3], issues[0][7]) == ("1", "38", "type.duplicate-member")
              and re.search(r"(?m)^note: Previous declaration at .*alpha\.aoo:1:37\.", text), text)
    return len(cases) + 2


def second_round_spec_diagnostics(compiler: Path, cwd: Path) -> int:
    duplicate = "type F<type T> { public u8 n; public u8 a(self) => 1; public u8 a(self) => self.n; }"
    generic_default = "trait S { void a<type N>(self, N value) { value.zork(); } } type X { trait S {} } "
    match = "u8 f<u8 N>(u8 x) => match x { 0..10 => 1; 0..N => 2; 3 => 4; else => 3; };"
    cases = [
        ("type G { bool op if(self) => true; bool op if(self) => false; }", [(1, 36, "type.duplicate-member")]),
        ("trait Q {} usize V<Q* P> = 1;", [(1, 20, "type.comptime-parameter")]),
        ("type Drop { ~self {} } trait Z { void m<Drop P>(self); }", [(1, 41, "type.comptime-parameter")]),
        ("enum E {...} u8 h() => E:make(badarg);", [(1, 9, "parse.hole"), (1, 31, "type.unknown-name")]),
        ("type T {...} u8 h() => T:make(badarg);", [(1, 9, "parse.hole"), (1, 31, "type.unknown-name")]),
        ("type T {...} void f(T t){ t[noIndex]; }", [(1, 9, "parse.hole"), (1, 29, "type.unknown-name")]),
        ("u8 g(u8 x) => x; void f(u8! a) { for a = g (3); a < 3; a++ {} }", [(1, 43, "parse.postfix-adjacency")]),
    ]
    type_uses = ("", " void t(F<u8> x){ x.a(); }", " void t(F<u8> x, F<u16> y){ x.a(); y.a(); }")
    cases.extend((duplicate + use, [(1, 65, "type.duplicate-member")]) for use in type_uses)
    call_uses = ("", "void use(X x) { x.a(1u8); x.a(1u8); }", "void use(X x) { x.a(1u8); x.a(1u16); }")
    cases.extend((generic_default + use, [(1, 49, "type.unknown-member")] * i) for i, use in enumerate(call_uses))
    match_uses = ("", " u8 u() => f<8>(3);", " u8 u() => f<8>(3); u8 v() => f<20>(3);")
    cases.extend((match + use, [(1, 54, "type.unreachable-pattern")]) for use in match_uses)
    for source, expected in cases:
        result = compile_command(compiler, "--no-std", "--literal-code", source, "--emit", "mir", cwd=cwd)
        actual = [(int(issue[2]), int(issue[3]), issue[7]) for issue, _ in diagnostic_messages(result) if issue[6] == "error"]
        check(result.returncode == bool(expected) and actual == expected, result.stderr.decode())
    return len(cases)


def third_round_spec_diagnostics(compiler: Path, cwd: Path) -> int:
    generic = ("void pair<type T>(T first, T second) {} "
               "void f<type T>(T value) { pair(value); pair(first := value, first := value); }")
    conditional = ("type W<type T> { public void put(self, T item) if T == u8 {} } "
                   "void f<type T>(W<T> w, T item) { w.put(item, item); }")
    pack = "void one(u8 x) {} void f<type... Ts>(Ts... xs) { one(...xs); }"
    loop = "u8 g(u8 a) => a; void f(u8 a) { for u8! i = g (a); i < g (3); i++ {} }"
    loop_positions = [loop.index(token) + 2 for token in ("g (a)", "g (3)")]
    cases: list[tuple[str, list[tuple[int, int, str]]]] = [
        (conditional, []),
        (pack + " void use() { f(1u8); }", []),
        (loop, [(1, col, "parse.postfix-adjacency") for col in loop_positions]),
        ("type R { ~self {} }\nvoid f<R P>() {}\nvoid g() { f<(R {})>(); }",
         [(2, 8, "type.comptime-parameter")]),
        ("trait R {...} type X { trait R {} } void f(X x){ x.zork(unknown); }",
         [(1, 10, "parse.hole"), (1, 57, "type.unknown-name")]),
    ]
    names = (
        (pack.replace("one(...xs)", "one(...xs, zork := 1u8)"), "zork", "type.argument-name"),
        (pack.replace("one(...xs)", "one(...xs, x := 1u8, x := 2u8)"), "x :=", "type.duplicate-argument"),
        ("void one<type P, type... Rest>() {} void f<type... Ts>() { one<...Ts, zork := u8>(); }",
         "zork", "type.argument-name"),
        ("void one<type P, type... Rest>() {} void f<type... Ts>() { one<...Ts, P := u8, P := u8>(); }",
         "P :=", "type.duplicate-argument"),
    )
    cases.extend((source, [(1, source.rindex(name) + 1, code)]) for source, name, code in names)
    calls = ("", " void use() { f(1u8); }", " void use() { f(1u8); f(1u16); }")
    generic_issues = [(1, generic.index("(value)") + 1, "type.argument-count"),
                      (1, generic.rindex("first :=") + 1, "type.duplicate-argument")]
    cases.extend((generic + use, generic_issues) for use in calls)
    for declaration, item in (("type T {...}", "T"), ("type T [...]", "T"),
                              ("enum E {...}", "E"), ("type P<type A> {...}", "P<u8>")):
        source = (f"{declaration} void f({item} item) {{ if item {{}} bool same = item == 1; "
                  f"{item} first = item; {item} second = item; }}")
        cases.append((source, [(1, source.index("...") + 1, "parse.hole")]))
    independent = "type T {...} void f(T item) { bool x = item == unknown; auto y = item + another; }"
    cases.append((independent, [(1, 9, "parse.hole"),
                                (1, independent.index("unknown") + 1, "type.unknown-name"),
                                (1, independent.index("another") + 1, "type.unknown-name")]))
    for source, expected in cases:
        result = compile_command(compiler, "--no-std", "--literal-code", source, "--emit", "mir", cwd=cwd)
        actual = [(int(issue[2]), int(issue[3]), issue[7]) for issue, _ in diagnostic_messages(result) if issue[6] == "error"]
        check(result.returncode == bool(expected) and actual == expected, result.stderr.decode())
    return len(cases)


def fourth_round_spec_diagnostics(compiler: Path, cwd: Path) -> int:
    declaration = ("trait S { u8 area(self); } "
                   "u8 f<type T>(T x) => S:area(x, 1); "
                   "u8 g<type T>(T x) => (S in x).zork();")
    uses = ("", " void use(X x) { f(x); g(x); }", " void use(X x,Y y) { f(x); g(x); f(y); g(y); }")
    impl = " type X { trait S { u8 area(self) => 1; } } type Y { trait S { u8 area(self) => 1; } }"
    cases = [(declaration + impl + use, [(1, declaration.index(", 1") + 3, "type.argument-count"),
                                         (1, declaration.index("zork") + 1, "type.unknown-member")]) for use in uses]
    for body in ("type X { trait R { u8 q(self) => 1; } }", "type X {} trait R in X { u8 q(self) => 1; }"):
        cases.append(("trait R {...} " + body, [(1, 10, "parse.hole")]))
    pack = "trait S { void a<type... Ts>(self, Ts... args); } void f<type T>(T x) { S:a(x, zork := 1u8); }"
    cases.append((pack, [(1, pack.index("zork") + 1, "type.argument-name")]))
    for source, expected in cases:
        result = compile_command(compiler, "--no-std", "--literal-code", source, "--emit", "mir", cwd=cwd)
        actual = [(int(issue[2]), int(issue[3]), issue[7]) for issue, _ in diagnostic_messages(result) if issue[6] == "error"]
        check(result.returncode == 1 and actual == expected, result.stderr.decode())
    return len(cases)


def remaining_spec_diagnostics(compiler: Path, cwd: Path) -> int:
    declaration = (
        "trait Shape { u8 area(self, bool rounded); void fill(self, u8! color); }\n"
        "void a<Shape T>(T value) { Shape:area(value, 1u8); }\n"
        "void b<Shape T>(T value) { bool wrong = Shape:area(value, true); }\n"
        "void c<Shape T>(T value) { bool wrong = (Shape in value).area(true); }\n"
        "void d<Shape T>(T value) { u8! color = 1; Shape:fill(value, color); }\n"
    )
    expected = [(2, 46, "type.mismatch"), (3, 41, "type.mismatch"),
                (4, 41, "type.mismatch"), (5, 61, "own.view-marker")]
    implementations = (
        f"type {name} {{ trait Shape {{ u8 area(self, bool rounded) => 1; void fill(self, u8! color) {{}} }} }} "
        f"void use{name}({name} value) {{ a(value); b(value); c(value); d(value); }}"
        for name in ("X", "Y")
    )
    first, second = implementations
    cases = [(declaration + suffix, expected) for suffix in ("", first, first + "\n" + second)]
    cases.extend((
        ("trait R {...} type X { trait R { u8 q(self) => zork; } }",
         [(1, 10, "parse.hole"), (1, 48, "type.unknown-name")]),
        ("trait R {...} type X<type T> {} trait R in X<type T> { u8 q(self) => zork; }",
         [(1, 10, "parse.hole"), (1, 70, "type.unknown-name")]),
        ("trait R {} type X { trait R { u8 q(self) => zork; } }", [(1, 34, "type.trait-member")]),
        ("trait Z<type A> { u8 z(self,A val); } void test<type A,type T>(T v) "
         "{ bool b = Z<A>:z(v, 1); bool c = (Z<A> in v).z(1); }",
         [(1, 80, "type.mismatch"), (1, 103, "type.mismatch")]),
        ("enum E { One, Two } trait Z<type A> { u8 z(self,A val); } void test<type A,type T>(T v) "
         "{ u8 b = Z<A>:z(v, One); u8 c = (Z<A> in v).z(One); }",
         [(1, 108, "type.unknown-name"), (1, 135, "type.unknown-name")]),
    ))
    for source, expected in cases:
        result = compile_command(compiler, "--no-std", "--literal-code", source, "--emit", "mir", cwd=cwd)
        actual = [(int(issue[2]), int(issue[3]), issue[7]) for issue, _ in diagnostic_messages(result) if issue[6] == "error"]
        check(result.returncode == bool(expected) and actual == expected, result.stderr.decode())
    return len(cases)


def requirement_and_void_diagnostics(compiler: Path, cwd: Path) -> None:
    def diagnostics(source: str) -> list[tuple[int, int, str]]:
        result = compile_command(compiler, "--no-std", "--literal-code", source, "--emit", "mir", cwd=cwd)
        return [(int(row[2]), int(row[3]), row[7]) for row, _ in diagnostic_messages(result) if row[6] == "error"]

    for value, suffix in (("Even in T", ""), ("Even in T", "\nvoid call() { probe<u8>(); }"),
                          ("false && Even in T", "\nvoid call() { probe<u8>(); }")):
        expression = f"bool probe<type T>() => {value};"
        actual = diagnostics("type Even<usize N> = u8[N * 2];\n" + expression + suffix)
        check(actual == [(2, expression.index("Even") + 1, "type.deduction-missing")], repr(actual))

    for expression, token in (("Map == Map", "Map"), ("Into == Into", "Into"), ("Map != u8", "Map"), ("T == Map", "Map")):
        line = f"bool probe<type T>() => {expression};"
        actual = diagnostics("type Map<type T> {}\ntrait Into<type T> {}\n" + line)
        check(actual == [(3, line.index(token) + 1, "type.deduction-missing")], repr(actual))

    constrained = "trait Draw {} trait Click {} void f<Draw T>() {}\nvoid call() { f<Draw>(); f<Draw & Click>(); }"
    checked = diagnostics(constrained)
    check(checked == [(2, 15, "type.constraint"), (2, 26, "type.constraint")], repr(checked))

    for kind, literal in (("void", "void"), ("u8", "1u8")):
        prefix = "void sink<type T>(~T value) {}\n"
        for body, code in (("T v = input; v = input;", "own.immutable"),
                           ("T v = input; sink<T>(~v); sink<T>(~v);", "own.use-void")):
            definition = f"void bad<type T>(~T input) {{ {body} }}\n"
            found = diagnostics(prefix + definition + f"void useIt() {{ bad<{kind}>({literal}); }}")
            check(len(found) == 1 and found[0][0] == 2 and found[0][2] == code, repr(found))

    zero_width = """type Box<type T> { public T value; public u8 kept; }
T read<type T>(T* p) => *p;
void put<type T>(T!* p, ~T v) { *p = v; }
u8 f(void* address) {
    Box<void> box = {value = void, kept = 8};
    put<void>(address, read<void>(address));
    return box.kept;
}
i32 main() {
    u8 value = 8;
    return f(&value as void*) as i32;
}
"""
    ir = compile_ok(compiler, cwd, "--no-std", "--literal-code", zero_width, "--emit", "ir").decode()
    check(re.search(r"^define internal void @.*\.read\.\d+\(", ir, re.MULTILINE)
          and re.search(r"^define internal void @.*\.put\.\d+\(", ir, re.MULTILINE)
          and not re.search(r"\b(load|store) \[0 x i8\]", ir), ir)


def alias_member_instances(compiler: Path, cwd: Path) -> None:
    source = CASES / "alias_member_deduction.aoo"
    bodies = mir_functions(compile_ok(compiler, cwd, source, "--no-std", "--emit", "mir"))
    methods = [row for row in bodies if row["function"] == "of"]
    check(len(methods) == 1 and methods[0]["complete"], repr(methods))
    invalid = """enum Res<type T, type E> { Good(T), Bad(E) }
type NumRes<type T> = Res<T, u16>;
void f(Res<u8, u8> r) { match r { NumRes:Good(v) {} Bad(e) {} }; }
"""
    result = compile_command(compiler, "--no-std", "--literal-code", invalid, "--emit", "mir", cwd=cwd)
    codes = [row[7] for row, _ in diagnostic_messages(result) if row[6] == "error"]
    check(result.returncode == 1 and codes == ["type.variant-pattern"], result.stderr.decode())


def dependent_short_variant_names(compiler: Path, cwd: Path) -> None:
    source = """enum E { One, Two }
enum Maybe<type T> { None, Some(T) }
trait Holder<type A> { u8 put(self, A value); }
void take<type A>(A first, A second) {}
A keep<type A>(~A One) => One;
type Box<type A> {
public:
    A value;
    void write(self, A value) {}
    void accept(A value) {}
}
type Pair<type A> [public A value;]
void f<type A, Holder<A> T>(A a, T holder) {
    Holder<A>:put(holder, One); // invalid
    bool left = a == One; // invalid
    bool right = One == a; // invalid
    (Holder<A> in holder).put(One); // invalid
    take<A>(a, One); // invalid
    Box<A> bad = {value = One}; // invalid
    A copy = One; // invalid
    Box<A> box = {value = dup a};
    box.write(One); // invalid
    Box<A>:accept(One); // invalid
    Pair<A> tuple = [One]; // invalid
    A[1] items = [One]; // invalid
    auto lambda = [] void (A val) {};
    lambda(One); // invalid

    Maybe<A> okay = None;
    match okay { None {} Some(v) {} };
    take<E>(E:One, One);
    { u8 One = 1; bool named = One == 1; }
}
"""
    expected = [(i, line.rindex("One") + 1, "type.unknown-name")
                for i, line in enumerate(source.splitlines(), 1) if line.endswith("// invalid")]
    for kind, value in (("", ""), ("E", "E:One"), ("u8", "1u8")):
        use = (f"type X {{ trait Holder<{kind}> {{ u8 put(self, {kind} value) => 1; }} }}\n"
               f"void useIt(X x) {{ f({value}, x); keep({value}); }}") if kind else ""
        result = compile_command(compiler, "--no-std", "--literal-code", source + use, "--emit", "mir", cwd=cwd)
        actual = sorted((int(row[2]), int(row[3]), row[7]) for row, _ in diagnostic_messages(result) if row[6] == "error")
        check(result.returncode == 1 and actual == expected and "  In `f<" not in result.stderr.decode(), result.stderr.decode())


def unwrap_match_equivalence(compiler: Path, cwd: Path) -> int:
    source = (CASES / "unwrap_expressions.aoo").read_text(encoding="utf8")
    variants = (
        ("lookup(false, 0) else return 7", "lookup(false, 0)", "{ return 7; }"),
        ("open(3) else return 7", "open(3)", "{ return 7; }"),
        ("lookup(false, 9) else 1", "lookup(false, 9)", "=> 1;"),
        ("lookup(true, i) else 9", "lookup(true, i)", "=> 9i32;"),
        ("lookup(false, 0) else i + 1", "lookup(false, 0)", "=> i + 1;"),
        ("lookup(false, 0) else 42", "lookup(false, 0)", "=> 42i32;"),
        ("lookup(false, 0) else {\n        Item local = item(3);\n        yield 7;\n        break local.id;\n    }",
         "lookup(false, 0)", "{ Item local = item(3); yield 7; break local.id; }"),
    )
    for written, operand, failure in variants:
        check(written in source, written)
        source = source.replace(written, f"match {operand} {{ Value(result) => result; Missing {failure} }}")
    pack = "lookup(values != 0, values) else return 7"
    check(pack in source, pack)
    source = source.replace(pack, "match lookup(values != 0, values) { Value(n) {} Missing { return 7; } }")
    companion = cwd / "match_equivalent.aoo"
    companion.write_text(source, encoding="utf8", newline="\n")
    image = cwd / "match_equivalent.exe"
    for flags in ((), ("-O2",)):
        compile_ok(compiler, cwd, companion, *flags, "-o", image)
        result = invoke(image, cwd=cwd)
        check(result.returncode == 42 and not result.stdout and not result.stderr, repr(result))

    borrow = ("type Item { ~self {} } enum Maybe { Hit(Item), else: Missing } "
              "void both(Maybe view, Item value) {} void use(~Maybe name) { both(name, EXPR); }")
    constants = "enum Maybe { Hit(i32), else: Missing } Maybe lookup(i32 key) => if (key == 1) Hit(key) else Missing; "
    rejected = (
        (borrow, "name else return", "match ~name { Hit(item) => item; Missing { return; } }", "own.access-overlap"),
        (constants + "i32 global = EXPR;", "lookup(1) else 3",
         "match lookup(1) { Hit(item) => item; Missing => 3i32; }", "type.global-initializer"),
        (constants + "i32 f(i32 value := EXPR) => value; i32 use() => f();", "lookup(1) else 3",
         "match lookup(1) { Hit(item) => item; Missing => 3i32; }", "type.default-constant"),
    )
    for template, unwrap, match, code in rejected:
        for expression in (unwrap, match):
            result = compile_command(compiler, "--no-std", "--emit", "mir", "--literal-code",
                                     template.replace("EXPR", expression), cwd=cwd)
            errors = [row[7] for row, _ in diagnostic_messages(result) if row[6] == "error"]
            check(result.returncode == 1 and errors == [code], result.stderr.decode())
    return 2


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    add_jobs(parser)
    options = parser.parse_args(namespace=RunnerOptions())
    compiler = options.executable.resolve()
    optimized = ("floating", "destruction", "transfers", "completeness_access", "completeness_flow", "completeness_consuming",
                 "completeness_nullable", "abandoned_arguments", "operator_resolution", "comparison_operators", "comptime_values", "parametric_members", "unwrap_blocks", "unwrap_expressions",
                 "static_initializers", "aggregate_parameters", "parametric_constants", "dependent_array_lengths", "comptime_conditions",
                 "lambda_comptime", "call_results", "callable_defaults", "trait_methods", "trait_path_calls", "trait_forwarding", "trait_generic",
                 "trait_dispatch", "trait_slices", "end_operator", "std_reflection", "trait_self", "trait_query_order", "trait_private",
                 "trait_dependent", "trait_conversions", "trait_parameters", "trait_linked",
                 "trait_default_arguments", "trait_declaration_order", "trait_member_paths", "trait_default_queries",
                 "trait_value_arguments", "trait_generic_operators", "trait_function_constants", "trait_self_constraints",
                 "operator_candidates", "operator_paths", "container_array", "container_string",
                 "container_clone", "container_ownership", "container_trait", "untagged_generic", "enum_variant_context",
                 "variant_prvalues", "parametric_destructuring", "trait_mutability", "comptime_mutability", "type_aliases",
                 "saturating_float", "bool_bytes", "pointer_slice_ranges", "conditional_dup_branches",
                 "requirements_membership", "alias_member_deduction", "void_ownership")

    def native(name: str, expected: int | tuple[str, str], *flags: str) -> tuple[str, Callable[[], None]]:
        return isolated(run_case, compiler, name, expected, *flags, label=" ".join((name, *flags)))

    def backend_checks() -> Iterator[tuple[str, Callable[[], int | None]]]:
        yield task(schema_errors)
        yield isolated(outputs, compiler)
        yield isolated(stage_outputs, compiler)
        yield isolated(no_std_if_runs, compiler)
        yield isolated(c_interop, compiler)
        yield isolated(empty_c_parentheses, compiler)
        yield isolated(crt_and_subsystem, compiler)
        yield isolated(completeness_c, compiler)
        yield isolated(completeness_overlap_panic, compiler)
        yield isolated(indirect_overlap, compiler)
        yield isolated(diverging_expressions, compiler)
        yield isolated(loop_head_exits, compiler)
        yield isolated(noreturn_call_runs, compiler)
        yield isolated(diverging_range_runs, compiler)
        yield isolated(partial_construction_exits, compiler)
        yield isolated(c_exports_and_std, compiler)
        yield isolated(allocator_runs, compiler)
        yield isolated(aggregate_storage, compiler)
        yield isolated(enum_storage, compiler)
        yield isolated(container_panics, compiler)
        yield isolated(pack_and_format_errors, compiler)
        for link_mode, subsystem, flags in product(("static", "dynamic"), ("console", "windows"), ((), ("-O2",))):
            optimization = flags[0] if flags else "default optimization"
            label = f"standard_stream_modes {link_mode} {subsystem} {optimization}"
            yield isolated(standard_stream_modes, compiler, link_mode, subsystem, flags, label=label)
        yield isolated(standard_stream_exports, compiler)
        yield isolated(exported_field_pack, compiler)
        yield from pack_and_format_checks(compiler)
        yield isolated(visibility_runs, compiler)
        yield isolated(reexport_runs, compiler)
        yield isolated(reflection_runs, compiler)
        yield isolated(standard_library_foundation_runs, compiler)
        yield isolated(standard_library_foundation_errors, compiler)
        yield isolated(language_identity_runs, compiler)
        yield isolated(statement_and_option_runs, compiler)
        yield isolated(syntax_comparison_diagnostics, compiler)
        yield isolated(declaration_and_dup_conditions, compiler)
        yield isolated(constraint_and_forwarding_diagnostics, compiler)
        yield isolated(foreign_modifier_runs, compiler)
        yield isolated(shorthand_conversions, compiler)
        yield isolated(branch_conversions, compiler)
        yield isolated(unreachable_break_runs, compiler)
        yield isolated(unwrap_match_equivalence, compiler)
        yield isolated(spec_rule_diagnostics, compiler)
        yield isolated(second_round_spec_diagnostics, compiler)
        yield isolated(third_round_spec_diagnostics, compiler)
        yield isolated(fourth_round_spec_diagnostics, compiler)
        yield isolated(remaining_spec_diagnostics, compiler)
        yield isolated(requirement_and_void_diagnostics, compiler)
        yield isolated(alias_member_instances, compiler)
        yield isolated(dependent_short_variant_names, compiler)
        yield from (native(name, expected) for name, expected in EXITS.items())
        yield native("completeness_dup", EXITS["completeness_dup"], "-O2")
        yield native("nested_implemented_types", EXITS["nested_implemented_types"], "--no-std")
        yield native("nested_implementation_packs", EXITS["nested_implementation_packs"], "--no-std")
        for name in ("completeness_construction", "completeness_comptime"):
            yield native(name, EXITS[name], "--no-std")
            yield native(name, EXITS[name], "--no-std", "-O2")
        yield from (native(name, EXITS[name], "-O2") for name in optimized)
        yield isolated(trait_order, compiler)
        yield from (native(name, panic) for name, panic in PANICS.items())
        yield native("wrapping", 1, "--no-wrappable-checks", "-O2")
        yield native("shift", 4, "--no-wrappable-checks")
        for name in ("division", "bounds", "slice_bounds", "div_overflow"):
            yield native(name, PANICS[name], "--no-wrappable-checks", "-O2")

    checks = CheckRunner(options.jobs)
    native_runs = sum(result for result in checks.iterate(backend_checks()) if result is not None)
    checks.finish()
    native_runs += len(EXITS) + len(optimized) + len(PANICS) + 24
    print(f"Passed {native_runs} native runs and CLI output checks.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())