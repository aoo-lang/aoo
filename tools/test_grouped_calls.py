"""Check that explicit call targets keep their meaning inside grouping parentheses."""

import argparse
from pathlib import Path

from check_runner import CheckRunner, add_jobs, task
from stage_schema import records
from test_frontend import check, diagnostic_messages, run


CALLS = """T ident<type T>(T value) => value;
T max<type T>(T a, T b) { if a > b { return a; } return b; }
i32 count<type... Ts>(Ts... args) => args:len as i32;
type X {
    public i32 n;
    public i32 read(self) => self.n;
    public T id<type T>(self, T value) => value;
    public i32 score<type T>(self, T value, i32 bias := 2) => self.n + value * bias;
    public void add<type T>(self!, T value) { self.n += value; }
    public i32 take<type T>(~self, T value) => self.n + value;
}
type Holder { public []i32(i32) callback; }
i32 written() => (ident<i32>)(3);
i32 inferred(i32 a, i32 b) => (max)(a, b);
i32 throughMember(X obj) => ((obj.id<i32>))(3);
i32 throughPath(X obj) => (X:id<i32>)(obj, 3);
i32 throughValuePath(X obj) => (obj:id<i32>)(obj, 3);
i32 throughPointer(X* p, i32 input) => ((p->id))(input);
i32 ordinary(X obj) => (((obj).read))();
i32 named(X obj, i32 value, i32 bias) => ((obj.score<i32>))(bias := bias, value := value);
i32 defaults(X obj) => (obj.score<i32>)(3);
void mutableReceiver(X!* p, i32 input) { ((p->add))(input); }
i32 consuming() => ((X {n = 2}.take<i32>))(3);
i32 packed(i32 a, i32 b) => ((count))(a, b, true);
i32 empty() => (count)();
i32 throughField(Holder h) => ((h.callback))(3);
"""

# These calls instantiate a declaration. Check the inner name and every group
# separately so a lowering-only workaround cannot hide a missing type fact.
SPECIALIZED = (
    ("(ident<i32>)(3)", 1, "[]i32(i32)", ""),
    ("(max)(a, b)", 1, "[]i32(i32,i32)", ""),
    ("((obj.id<i32>))(3)", 2, "[]i32(X,i32)", "self"),
    ("(X:id<i32>)(obj, 3)", 1, "[]i32(X,i32)", ""),
    ("(obj:id<i32>)(obj, 3)", 1, "[]i32(X,i32)", ""),
    ("((p->id))(input)", 2, "[]i32(X,i32)", "self"),
    ("((obj.score<i32>))(bias := bias, value := value)", 2, "[]i32(X,i32,i32)", "self"),
    ("(obj.score<i32>)(3)", 1, "[]i32(X,i32,i32)", "self"),
    ("((p->add))(input)", 2, "[]void(X!,i32)", "self!"),
    ("((X {n = 2}.take<i32>))(3)", 2, "[]i32(~X,i32)", "~self"),
    ("((count))(a, b, true)", 2, "[]i32(i32,i32,bool)", ""),
    ("(count)()", 1, "[]i32()", ""),
)


def grouped_call_types(executable: Path) -> None:
    result = run(executable, "--emit", "types", "--literal-code", CALLS)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())
    row, = records("types", result.stdout)
    expressions = {(item["begin"], item["end"]): item for item in row["expressions"]}
    spelling = {item["id"]: item["spelling"].replace(", ", ",") for item in row["types"]}
    instances = {item["id"]: item for item in row["instances"]}
    for call, depth, signature, receiver in SPECIALIZED:
        start = CALLS.index(call)
        end = start + call.index(")(") + 1
        invocation = expressions[start, start + len(call)]
        target = invocation["target"]
        instance = invocation["instance"]
        check(spelling[instances[instance]["signature"]] == signature, call)
        for level in range(depth + 1):
            callee = expressions[start + level, end - level]
            check(spelling[callee["type"]] == signature, f"{call} at depth {level}: {callee}")
            check(callee.get("target") == target and callee.get("instance") == instance, repr(callee))
            check(callee.get("receiver", "") == receiver and callee.get("category") == "prvalue", repr(callee))
    ordinary = "((obj).read)"
    start = CALLS.index(ordinary)
    check(expressions[start, start + len(ordinary)].get("receiver") == "self", "lost the receiver of an ordinary method call")


def grouped_call_mir(executable: Path) -> None:
    result = run(executable, "--emit", "mir", "--literal-code", CALLS)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())
    functions = list(records("mir", result.stdout))
    check(all(function["complete"] for function in functions), repr([f["function"] for f in functions if not f["complete"]]))
    bodies = {function["function"]: function for function in functions}
    for name, count in (("named", 3), ("defaults", 3), ("throughPath", 2), ("throughValuePath", 2),
                        ("mutableReceiver", 2), ("ordinary", 1), ("packed", 3), ("empty", 0)):
        function = bodies[name]
        call, = (block["exit"] for block in function["blocks"] if block["exit"]["kind"] == "call")
        check(len(call["inputs"]) == count and "target" in call, repr((name, call)))
        if name == "named":
            inputs = [function["locals"][item["place"]["local"]]["name"] for item in call["inputs"]]
            check(inputs == ["obj", "value", "bias"], repr(inputs))
    result = run(executable, "--emit", "ir", "--literal-code", CALLS)
    check(result.returncode == 0 and not result.stderr and result.stdout, result.stderr.decode())

    counter = ("type Counter { public u64 value; public void add(self!, u64 n) { self.value += n; } "
               "public void reset(self!, u64 n) { self.value = n; } } ")
    cases = (
        ("void eat(~i32 x) {} i32 main() { i32 x = 1; eat((~x)); return 0; }", ()),
        ("void eat(~i32 x) {} i32 main() { i32 x = 1; eat((~x)); return x; }", ("own.use-void",)),
        ("i32 main() { i32 x = 7; i32* p = &(x); return *p; }", ()),
        ("i32 main() { i32! x = 2; x = (x); return x; }", ("own.self-assignment",)),
        (counter + "i32 main() { Counter! c {value = 4}; "
         "auto bump = [Counter!* p = &c!] void (u64 n) => p->add(n); bump(2); return c.value as i32; }", ()),
        (counter + "void bad(Counter! c, bool ready) { (if (ready) c.add else c.reset)(1); }",
         ("type.bound-method-value", "type.bound-method-value")),
        (counter + "void bad(Counter! c) { auto f = (c.add); }", ("type.bound-method-value",)),
        ("void f(i32 x) {} void bad() { (f) (1); }", ("parse.postfix-adjacency",)),
    )
    for source, expected in cases:
        result = run(executable, "--emit", "ir", "--literal-code", source)
        messages = [match for match, _ in diagnostic_messages(result)]
        codes = tuple(match[7] for match in messages)
        check(codes == expected, f"{source}\n{result.stderr.decode()}")
        check(result.returncode == int(any(match[6] == "error" for match in messages)), repr(codes))
        if result.returncode == 0:
            check(result.stdout, f"no IR for {source}")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    add_jobs(parser)
    options = parser.parse_args()
    compiler = options.executable.resolve()
    checks = CheckRunner(options.jobs)
    checks.run([
        task(grouped_call_types, compiler),
        task(grouped_call_mir, compiler),
    ])
    checks.finish()
    print("Grouped call typing, MIR and diagnostics passed.")


if __name__ == "__main__":
    main()