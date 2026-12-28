"""Check that concrete type errors are diagnosed before lowering."""

import argparse
from collections.abc import Callable, Iterator
from pathlib import Path

from check_runner import CheckRunner, add_jobs, task
from test_frontend import check, diagnostics, run


def deferred_checks(executable: Path) -> Iterator[tuple[str, Callable[[], None]]]:
    box = "type Box<type T> { public T value; }"
    point = "type Point { public i32 x; }"
    enum = "enum Choice<type T> { Empty, Value(T) }"
    method = "type S { public T id<type T>(self, T value) => value; }"
    initial = "Box<i32> x {value = 2};"

    def main(body: str, declarations: str = "") -> str:
        return declarations + "\ni32 main() { " + body + " return 0; }"

    rejected = (
        (main(initial + "if x {return 7;}", box), ("type.condition",)),
        (main(initial + "for x {break;}", box), ("type.condition",)),
        (main(initial + "if x && true {return 7;}", box), ("type.condition",)),
        (main("Choice<i32> x = Empty; if x {return 7;}", enum), ("type.condition",)),
        (main(initial + "bool b = !x;", box), ("type.condition",)),
        (main(initial + "i32 v = x as i32;", box), ("type.cast",)),
        (main("Box<i32> x = missing;", box), ("type.unknown-name",)),
        (main("Point! p {x = 1}; p++;", point), ("type.increment",)),
        (main("Point! p {x = 1}; p--;", point), ("type.increment",)),
        (main("Point p {x = 1}; i32 v = *p;", point), ("type.dereference",)),
        (main("f(true, false);", "void f(auto x) {}"), ("type.parameter-type",)),
        (main("f(true, false);", "void f([]void(auto) x) {}"), ("type.parameter-type",)),
        ("void f(auto* x) {}", ("type.parameter-type",)),
        ("auto* f() { for {} }", ("type.return-type",)),
        ("type Box<type T> { public void f(self, []void(auto) x) {} }", ("type.parameter-type",)),
        ("type Box<type T> { public []auto(i32) f(self) {} }", ("type.return-type",)),
        (main("Missing<i32> m = true;"), ("type.unknown-name",)),
        (main("Point<i32> m = true;", point), ("type.argument-count",)),
        (main("u8<i32> m = true;"), ("type.argument-count",)),
        (main("Box m = true;", box), ("type.deduction-missing",)),
        ("type Box<type T> {} bool mode = Box:type:dup_auto;", ("own.dup-type",)),
        (main("Box<i32>:Missing m = true;", box), ("resolve.type-member",)),
        (main("Box<i32>:Missing<u8> m = true;", box), ("resolve.type-member",)),
        (main("", "Missing<i32> f() {bool b = 5; return missing;}"),
         ("type.unknown-name", "type.literal-type", "type.unknown-name")),
        (main("S s {}; bool b = s.id<i32>;", method), ("type.bound-method-value",)),
        (main("Point:x<i32>(false);", point), ("type.argument-count",)),
        (main("Point p {x = 0}; p.x<i32>;", point), ("type.argument-count",)),
        (main("Point p {x = 0}; p:x(false);", point), ("type.field-path",)),
        (main("auto f = Point:x;", point), ("type.field-path",)),
        (main("Point p {x = 0}; auto f = p:x;", point), ("type.field-path",)),
        (main("S s {}; s.id<i32>();", method), ("type.argument-count",)),
        (main("S s {}; S* p = &s; auto f = p->id<i32>;", method), ("type.bound-method-value",)),
    )
    accepted = (
        main(initial + "if x {return 7;}", "type Box<type T> { public T value; bool op if(self) => true; }"),
        main(initial + "i32 value = x as i32;", "type Box<type T> { public T value; op i32(~self) => 3; }"),
        main("Choice<i32> a = Value(7); Choice<i32> b = Empty;", enum),
        main("Point! p {x = 1}; p++; p--; Point* addr = &p; i32 v = (*addr).x;",
             "type Point { public i32 x; void op++(self!) { self.x++; } void op--(self!) { self.x--; } }"),
        main("i32 x = 1; i32* a = &x; i32 y = *a; bool b = same(Box<i32>{value = y});",
             box + " bool same<type T>(Box<T> x) => Box<T> == Box<T>;"),
        main("i32 y = id(); i32 z = use([]i32(i32 v) => v, auto);",
             "i32 id(i32 x := 7) => x; i32 use([]i32(i32) f, i32 x := 1) => f(x);"),
        main("Box<i32> x = Box:make(3i32);", "type Box<type T> { public T x; public Box<T> make(T x) => {x = x}; }"),
        main("S s {}; i32 z = s.id<i32>(1); S* p = &s; i32 w = p->id<i32>(z); auto f = S:id<i32>; i32 n = f(s, w);",
             method),
        main("Holder h {f = read}; i32 x = h.f(1); usize n = Holder:f:index;",
             "i32 read(i32 x) => x; type Holder { public []i32(i32) f; }"),
        main("Box<i32> x {value = 1};", "type Store<type T> { public T value; } type Box = Store;"),
        main("Defaults first {}; Alias second {}; Pack third {};", "type Defaults<usize N := 1, usize M := N> {} "
             "type Alias = Defaults; type Pack<type... Ts> {}"),
    )
    for number, (code, expected) in enumerate(rejected, 1):
        yield task(check_rejected, executable, code, expected, label=f"rejected[{number}]")
    for number, code in enumerate(accepted, 1):
        yield task(check_accepted, executable, code, label=f"accepted[{number}]")


def check_rejected(executable: Path, code: str, expected: tuple[str, ...]) -> None:
    result = run(executable, "--no-std", "--emit", "types", "--literal-code", code)
    actual = tuple(item[-1] for item in diagnostics(result))
    check(result.returncode == 1 and actual == expected, f"{code}\n{result.stderr.decode()}")


def check_accepted(executable: Path, code: str) -> None:
    result = run(executable, "--no-std", "--emit", "ir", "--literal-code", code)
    check(result.returncode == 0 and not result.stderr, f"{code}\n{result.stderr.decode()}")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    add_jobs(parser)
    options = parser.parse_args()
    compiler = options.executable.resolve()
    checks = CheckRunner(options.jobs)
    checks.run(deferred_checks(compiler))
    checks.finish()
    print("Concrete type and callable diagnostics passed.")


if __name__ == "__main__":
    main()