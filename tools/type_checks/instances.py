from collections.abc import Callable, Iterator
import subprocess
from pathlib import Path
from typing import cast

import check_process
from check_runner import task
from instantiation_cases import (
    COUNT,
    COUNTER,
    DEPTH,
    INFINITE,
    PAIR,
    addressed_global_guards,
    evaluations,
    limited_cases,
    stress_cases,
)
from stage_schema import records
from test_frontend import check, diagnostic_messages, diagnostics, run
from test_modules import write

from .dump import Dump


def check_nominal_types(executable: Path, root: Path) -> None:
    left = write(root, "left.aoo", "module left; export type T {} export T id(T x) => x;")
    right = write(root, "right.aoo", "module right; export type T {}")
    exports = write(root, "exports.aoo", "module api; export left:{T, id};")
    source = "import api:{T as A, id}; import right:T as B; A good(A x) => id(x); A bad(B x) => id(x);"
    caller = write(root, "caller.aoo", source)
    for order in ((caller, left, right, exports), (exports, right, left, caller)):
        result = run(executable, "--emit", "types", *order)
        errors = [(p, c, code) for p, _, c, _, _, code in diagnostics(result)]
        check(errors == [(str(caller), source.rindex("x);") + 1, "type.mismatch")], result.stderr.decode())
        check(result.returncode == 1, "invalid call succeeded")
        names = run(executable, "--emit", "names", *order)
        check(names.returncode == 0, "an earlier dump entered the type checker")


def check_type_depth(executable: Path) -> None:
    depth = "type.instantiation-depth"
    record = "type B<type T> { public B<T*>* up; } "
    enum = "enum E<type T> { A(E<T*>*), N } "
    mutual = "type A<type T> { public C<T*>* next; } type C<type T> { public A<T>* back; } "
    cases: list[tuple[str, list[tuple[str, str]]]] = [
        (record, []),
        (record + "void use(B<u8> b) {}", [("up", depth)]),
        (record + "void use(B<u8>* b) {}", [("up", depth)]),
        (record.replace("* up", "[] up") + "void use(B<u8> b) {}", [("up", depth)]),
        (enum + "void use(E<u8> e) {}", [("A(", depth)]),
        (record.replace("T*>", "T>") + "void use(B<u8>* b) {}", []),
        (mutual + "void use(A<u8> a) {}", [("back", depth)]),
        ("import std:container:Array; void use(Array<Array<Array<u8>>> values) {}", []),
        (record + enum + "void use(B<u8> b, B<u16> other, E<u8> e) {} u8 wrong() => false;",
         [("up", depth), ("A(", depth), ("false", "type.mismatch")]),
        ("type Node { Node child; }", [("child", "type.recursive-layout")]),
        (record.replace("* up", " up") + "void use(B<u8> b) {}", [("<u8>", "type.layout-cycle")]),
        (enum.replace("*)", ")") + "void use(E<u8> e) {}", [("<u8>", "type.layout-cycle")]),
    ]
    for source, markers in cases:
        result = run(executable, "--instantiation-depth", "64", "--emit", "types", "--literal-code", source,
                     shipped_std=source.startswith("import"))
        actual = sorted((line, col, code) for _, line, col, _, _, code in diagnostics(result))
        expected = sorted((1, source.index(marker) + 1, code) for marker, code in markers)
        check(result.returncode == int(bool(expected)) and actual == expected, f"{source}: {result.stderr.decode()}")
        if source.startswith(mutual):
            # Count each declaration separately, even with twice as many links.
            dump = cast(Dump, records("types", result.stdout)[0])
            names = {item["spelling"] for item in dump["types"]}
            for name, first in (("A", 0), ("C", 1)):
                instances = {s for s in names if s.startswith(name + "<u8") and s.endswith(">")}
                check(instances == {f"{name}<u8{'*' * i}>" for i in range(first, first + 64)}, repr(instances))
            check(b"A<...>" in result.stderr and b"***" not in result.stderr, result.stderr.decode())


DEPTH_OPTION = "--instantiation-depth"


def verify_instantiation_limit(executable: Path, source: str, expected: str | None,
                               *depths: int, stress: bool = False) -> str:
    flags = [part for depth in depths for part in (DEPTH_OPTION, str(depth))]
    result = check_process.run([executable, "--no-std", "--emit", "types", "--literal-code", source, *flags],
                               stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, timeout=240 if stress else 20)
    codes = [d[-1] for d in diagnostics(result)]
    message = result.stderr.decode()
    check(codes == ([expected] if expected else []) and result.returncode == int(bool(expected)),
          f"{source[:100]} {depths}: {message}")
    if expected == DEPTH and "stack space" not in message:
        check(DEPTH_OPTION in message and str(depths[-1] if depths else 256) in message, message)
    return message


def check_instantiation_limits(executable: Path) -> None:
    option = DEPTH_OPTION
    help_text = run(executable, "--help").stdout.decode()
    row = " ".join(help_text.split(option, 1)[1].split("--no-wrappable-checks", 1)[0].split())
    check(row.startswith("N Maximum depth of nested instantiations.") and "(default: 256)" in row, help_text)
    for invalid in ("-1", "0", "1.5", "invalid", "18446744073709551616"):
        bad = run(executable, option, invalid, "--emit", "types", "--literal-code", "void f() {}")
        check(bad.returncode != 0 and option.encode() in bad.stderr, invalid)

    for source in limited_cases().values():
        verify_instantiation_limit(executable, source, None, 4)
        verify_instantiation_limit(executable, source, DEPTH, 3)
    for source in evaluations(257).values():
        verify_instantiation_limit(executable, source, DEPTH)
    for depth, limit in ((4, 3), (257, 256)):
        result = run(executable, "--instantiation-depth", str(limit), "--emit", "types",
                     "--literal-code", addressed_global_guards(depth))
        codes = [match[7] for match, _ in diagnostic_messages(result)]
        check(result.returncode == 0 and codes == ["flow.unreachable"] * depth, result.stderr.decode())
    verify_instantiation_limit(executable, COUNTER + "u64 x = count<200>;", None)
    verify_instantiation_limit(executable, COUNTER + "u64 x = count<300>;", DEPTH)
    verify_instantiation_limit(executable, COUNTER + "u64 x = count<300>;", None, 2, 400)
    verify_instantiation_limit(executable, COUNTER + "u64 x = count<300>;", DEPTH, 400, 2)


def check_instantiation_stress(executable: Path, source: str, limit: int, code: str) -> None:
    message = verify_instantiation_limit(executable, source, code, limit, stress=True)
    if source == INFINITE:
        check("stack space" in message and DEPTH_OPTION not in message, message)
    if source == PAIR:
        context, = (line for line in message.splitlines() if line.startswith("  In "))
        notes = [line for line in message.splitlines() if line.startswith("note: ")]
        check("Pair<...>" in context and len(context) < 400, message)
        check(any("intermediate instantiation(s) omitted" in note for note in notes)
              and 1 <= sum("Instantiated here" in note for note in notes) <= 8, message)
    if code == COUNT:
        check("65,536" in message, message)


def instantiation_limit_checks(executable: Path) -> Iterator[tuple[str, Callable[[], None]]]:
    yield task(check_instantiation_limits, executable)
    for source, limit, code in stress_cases():
        declaration = source.split(" {", 1)[0]
        label = f"check_instantiation_stress {declaration} (depth {limit})"
        yield task(check_instantiation_stress, executable, source, limit, code, label=label)


def check_generic_instances(executable: Path, root: Path) -> None:
    operator = "T sum<type T>(T a, T b) => a + b;"
    use = "Point f(Point a) => sum(a, a);"
    result = run(executable, "--emit", "types", "--literal-code", f"type Point {{}}\n{operator}\n{use}")
    check([d[-1] for d in diagnostics(result)] == ["type.binary-operator", "type.instantiation"], result.stderr.decode())
    lines = result.stderr.decode().splitlines()
    check("Operator `+` is not defined for `Point` and `Point`." in lines[0] and lines[1] == "  In `sum<Point>`.", repr(lines))
    check(lines.count("2 | " + operator) == lines.count("3 | " + use) == 1, repr(lines))

    definition = "module lib; export T id<type T>(T x) { type A = T; A local = 7; return x; }"
    lib = write(root, "lib_generic.aoo", definition)
    api = write(root, "api_generic.aoo", "module api; export lib:id;")
    source = ("import api:id as f; import module lib; void calls() { "
              "u8 a = f<u8>(255); u16 b = lib:id<u16>(300); u8 c = f(1); u64 wide = f(1u8); }")
    user = write(root, "use_generic.aoo", source)
    for order in ((user, lib, api), (api, lib, user)):
        result = run(executable, "--emit", "types", *order)
        check(result.returncode == 0, result.stderr.decode())
        files = {f["file"]: f for f in (cast(Dump, row) for row in records("types", result.stdout))}
        provider, caller = files[str(lib)], files[str(user)]
        spellings = {entry["id"]: entry["spelling"] for entry in provider["types"]}
        instances = {spellings[item["arguments"][0]]: item for item in provider["instances"]}
        check(len(provider["instances"]) == 2 and set(instances) == {"u8", "u16"}, "wrong specialization set")
        check(not caller["instances"], "specialization attached to the caller's file")
        calls = {source[e["begin"]:e["end"]]: e for e in caller["expressions"]}
        for text, name in (("f<u8>(255)", "u8"), ("lib:id<u16>(300)", "u16"), ("f(1)", "u8"), ("f(1u8)", "u8")):
            instance = instances[name]
            check(calls[text].get("instance") == instance["id"] and spellings[calls[text]["type"]] == name, text)
            check(spellings[instance["signature"]] == f"[]{name}({name})", "wrong concrete signature")
            body = {definition[e["begin"]:e["end"]]: e for e in instance["expressions"]}
            check(body["7"].get("constantBits") == "0x7" and spellings[body["7"]["type"]] == name, "lost literal context")
            check(spellings[body["x"]["type"]] == name, "an instance lost its parameter binding")
    arrays = write(root, "arrays.aoo", "module arrays; usize pad = 1; export T[N + pad] filled<type T, usize N>(T x) => [x; N + pad];")
    consumer = write(root, "array_uses.aoo", "import arrays:filled; usize pad = 9; void use() { "
                     "u8[3] a = filled<u8, 2>(7); u8[5] b = filled<u8, 4>(8); u8[3] c = filled<u8, 1 + 1>(9); }")
    for order in ((arrays, consumer), (consumer, arrays)):
        result = run(executable, "--emit", "types", *order)
        check(result.returncode == 0, result.stderr.decode())
        provider = next(f for f in (cast(Dump, row) for row in records("types", result.stdout)) if f["file"] == str(arrays))
        spellings = {entry["id"]: entry["spelling"] for entry in provider["types"]}
        signatures = [spellings[item["signature"]] for item in provider["instances"]]
        check(sorted(signatures) == ["[]u8[3](u8)", "[]u8[5](u8)"], "dependent bounds must use the declaration scope and canonical arguments")
    constants = write(root, "constants.aoo", "module constants; export u16 doubled<u16 N> = 2 * N;")
    exports = write(root, "exports.aoo", "module exports; export constants:doubled;")
    reads = write(root, "reads.aoo", "import exports:doubled as twice; u16 a = twice<1 + 2>; u16 b = twice<N := 3>; u16 c = twice<7>;")
    for order in ((reads, constants, exports), (exports, constants, reads)):
        result = run(executable, "--emit", "types", *order)
        check(result.returncode == 0, result.stderr.decode())
        files = {f["file"]: f for f in (cast(Dump, row) for row in records("types", result.stdout))}
        check(len(files[str(constants)]["instances"]) == 2, "equal constant arguments must reuse one instantiation")
        uses = {e.get("constantBits") for e in files[str(reads)]["expressions"] if e.get("builtin") == "comptime-value"}
        check(uses == {"0x6", "0xe"}, "constant imports must preserve their values in either file order")
    left = write(root, "left_payload.aoo", "module left; export type Payload {}")
    right = write(root, "right_payload.aoo", "module right; export type Payload {}")
    nominal = write(root, "nominal_calls.aoo", "import left:Payload as A; import right:Payload as B; "
                    "T id<type T>(T x) => x; void call(A a, B b) { id(a); id(b); }")
    result = run(executable, "--emit", "types", nominal, left, right)
    check(result.returncode == 0, result.stderr.decode())
    caller = next(f for f in (cast(Dump, row) for row in records("types", result.stdout)) if f["file"] == str(nominal))
    types = {entry["id"]: entry["spelling"] for entry in caller["types"]}
    check({types[item["arguments"][0]] for item in caller["instances"]} == {"left:Payload", "right:Payload"},
          "same-spelled nominal type arguments must keep their declaration identity")
    source = ("u8 take<u8 N>() => N; f64 value<f64 F>() => F; void calls() { "
              "take<1 + 2>(); take<N := 3>(); take<4>(); value<0.0>(); value<-0.0>(); }")
    result = run(executable, "--literal-code", source, "--emit", "types")
    check(result.returncode == 0, result.stderr.decode())
    dump = cast(Dump, records("types", result.stdout)[0])
    call_instances = {source[e["begin"]:e["end"]]: e["instance"] for e in dump["expressions"] if "instance" in e}
    check(len(dump["instances"]) == 4 and call_instances["take<1 + 2>()"] == call_instances["take<N := 3>()"]
          and call_instances["take<4>()"] != call_instances["take<N := 3>()"]
          and call_instances["value<0.0>()"] != call_instances["value<-0.0>()"],
          "computed scalar arguments must preserve their bit identity and reuse the matching instance")
    bad = write(root, "bad_generic.aoo", "import api:id; u8 bad = id<u8>(300);")
    result = run(executable, "--emit", "types", lib, api, bad)
    check([(p, c) for p, _, _, _, _, c in diagnostics(result)] == [(str(bad), "type.literal-range")],
          result.stderr.decode())


def check_comptime_conditions(executable: Path, root: Path) -> None:
    source = ("usize size<type T>(T x) { if T:type:is_array { return T:type:len; } else { return 1; } }"
              " void f(u8[2] x) { size(x); size(7u8); }")
    result = run(executable, "--emit", "types", "--literal-code", source)
    check(result.returncode == 0, result.stderr.decode())
    dump = cast(Dump, records("types", result.stdout)[0])
    choices = [expr["compileTimeBranch"] for instance in dump["instances"] for expr in instance["expressions"]
               if "compileTimeBranch" in expr]
    check(sorted(choices) == [False, True], "each instance must record its own compile-time branch")

    fields = write(root, "ring_fields.aoo", "module rings; export type Ring<type T, usize N> if N > 0 { public T[N] items; }")
    methods = write(root, "ring_methods.aoo",
                    "module rings; export type Ring<type T, usize N> if T:type:size <= 4 { public usize length(self) => N; }")
    good = write(root, "ring_good.aoo", "import rings:Ring; usize f(Ring<u16, 3> r) => r.length();")
    bad = write(root, "ring_bad.aoo", "import rings:Ring; type Bad = Ring<u64, 1>;")
    for order in ((fields, methods), (methods, fields)):
        result = run(executable, "--emit", "mir", good, *order)
        check(result.returncode == 0, result.stderr.decode())
        result = run(executable, "--emit", "types", *order, bad)
        check([(path, code) for path, _, _, _, _, code in diagnostics(result)] == [(str(bad), "type.declaration-condition")]
              and b"T:type:size <= 4" in result.stderr and str(methods).encode() in result.stderr, result.stderr.decode())