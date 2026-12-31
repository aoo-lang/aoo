from collections.abc import Callable, Iterator
from pathlib import Path
import re

from check_runner import task

from test_frontend import ROOT, check, diagnostic_messages, diagnostics, run


ENUMS = """enum E { One, Two }
enum Maybe<type T> { Some(T), None }
"""

VALUES = """type Point { public E e; }

bool a<E V>() => V == One;
bool b<E V>() => One != V;
bool c<Maybe<u8> V>() => V == None;
bool d<type T, Maybe<T> V>() => V == None;
bool e<E V>() { auto copy = V; return copy == One; }
bool f<Point V>() => V.e == One;
bool g<E[2] V>() => V[0] == One;
bool h<E... Vs>() => Vs[0] == One;
bool i<E... Vs>() => ...&&(Vs == One);

type Writer<E V> {
    public u8 step(self) => if (V == One) 4 else 1;
}

trait Mark {}
type Marked<E V> if V == One {}
trait Mark in Marked<E V> if V == One {}
void good<E V>() if V == One { #error_if(V != One); }
void conditions() { good<E:One>(); Marked<E:One> m {}; #error_if(!(Mark in Marked<E:One>)); }
"""

PACKS = """type Tuple<type... Ts> [ public Ts... items; ]

bool fixed(E... values) => values[0] == One;
bool nested(E[]... values) => values[0][0] == One;
bool copied(E... values) { auto first = dup values[0]; return first == One; }
bool generic<type T>(Maybe<T>... values) => values[0] == None;
bool tupleFixed<type T>(Tuple<E, T> tuple) => tuple.items[0] == One;
bool tupleRest<type... Ts>(Tuple<E, ...Ts> tuple) => tuple.items[0] == One;

bool fold(E... values) => ...&&(values == One);
void accept(bool b) {}
void expand(E... values) { ...accept(values == One); for auto v in values { accept(v == One); } }
"""

OPERATIONS = """type Box<type T> {
    public E e;
    E op+(self, u8 n) => dup self.e;
    E op+(u8 n, self) => dup self.e;
    E op-(self) => dup self.e;
    E* op[](self, u8 n) => &self.e;
    Maybe<T> op*(self, u8 n) => Maybe<T>:None;
}

bool add<type T>(Box<T> box) => (box + 1) == One;
bool negate<type T>(Box<T> box) => -box == One;
bool index<type T>(Box<T> box) => box[1] == One;
bool variable<type T>(Box<T> box) { auto e = box + 1; return e == One; }
bool maybe<type T>(Box<T> box) => (box * 1) == None;
bool right<type T>(Box<T> box) => (1 + box) == One;
"""

METHODS = """trait Put {
    u8 put(self, E value);
    u8 op+(self, E value);
}

type Cell<type T> { public T value; }

trait Put in Cell<type T> {
    u8 put(self, E value) => 1;
    u8 op+(self, E value) => self.put(One);
}

type Inner<type T> {
    public T value;

    trait Put {
        u8 put(self, E value) => 1;
        u8 op+(self, E value) => 1;
    }

    public u8 call(self) => self.put(One);
}

u8 method<type T>(Cell<T> cell) => cell.put(One);
u8 operation<type T>(Cell<T> cell) => cell + One;

trait Other {
    u8 put(self, E value);
    u8 value(self, type(self) other) => other.put(One);
    u8 pointer(self, type(self)* other) => other->put(One);
}
"""


def known_variant_contexts():
    yield VALUES, """
void first() {
    a<E:One>(); b<E:One>(); c<Maybe<u8>:None>(); d<E, Maybe<E>:None>(); e<E:One>();
    f<Point {e = E:One}>(); g<[E:One, E:Two]>(); h<E:One, E:Two>(); i<E:One, E:Two>();
    Writer<E:One> writer {}; writer.step();
}
""", """
void second() {
    a<E:Two>(); b<E:Two>(); c<Maybe<u8>:Some(2)>(); d<u8, Maybe<u8>:None>(); e<E:Two>();
    f<Point {e = E:Two}>(); g<[E:Two, E:One]>(); h<E:Two>(); i<E:Two>();
    Writer<E:Two> writer {}; writer.step();
}
"""
    yield PACKS, """
void use(E[] s, Tuple<E, E> t) {
    fixed(E:One); nested(s); copied(E:One); generic<E>(Maybe<E>:None);
    tupleFixed<E>(t); tupleRest<E>(t); fold(E:One); expand(E:One);
}
""", """
void second(E[] s, Tuple<E, u8> t) {
    fixed(E:Two, E:One); nested(s, s); copied(E:Two, E:One); generic<u8>(Maybe<u8>:None);
    tupleFixed<u8>(t); tupleRest<u8>(t); fold(E:Two, E:One); expand(E:Two, E:One);
}
"""
    operations = "void first(Box<E> box) { add(box); negate(box); index(box); variable(box); maybe(box); right(box); }"
    yield OPERATIONS, operations, operations.replace("first", "second").replace("<E>", "<u8>")
    methods = """trait Other in E { u8 put(self, E value) => 1; }
void first(Cell<E> cell, Inner<E> inner, E x, E* p) {
    method(cell); operation(cell); inner.call(); x.value(x); x.pointer(p);
}
"""
    second = """trait Other in u8 { u8 put(self, E value) => 1; }
void second(Cell<u8> cell, Inner<u8> inner, u8 x, u8* p) {
    method(cell); operation(cell); inner.call(); x.value(x); x.pointer(p);
}
"""
    yield METHODS, methods, second
    for owner in ("Cell<type T> if T == u8", "Cell<u8>"):
        yield METHODS.replace("in Cell<type T>", "in " + owner), second, ""

    receivers = """type Point { public E e; METHOD }
type Tuple<type... Ts> [ public Ts... items; ]
type Box<type T> { public Point p; Point op+(self, u8 n) => dup self.p; }
u8 v<Point V>() => V.put(One);
u8 p(Point... values) => values[0].put(One);
u8 t<type T>(Tuple<Point, T> tuple) => tuple.items[0].put(One);
u8 b<type T>(Box<T> box) => (box + 1).put(One);
"""
    first = "void first(Point a, Tuple<Point, E> x, Box<E> y) { v<Point {e = E:One}>(); p(a); t(x); b(y); }"
    second = "void second(Point a, Tuple<Point, u8> x, Box<u8> y) { v<Point {e = E:Two}>(); p(a, a); t(x); b(y); }"
    method = "u8 put(self, E e) => 1;"
    yield receivers.replace("METHOD", "public " + method), first, second
    yield "trait Put { u8 put(self, E e); } " + receivers.replace("METHOD", "trait Put { " + method + " }"), first, second

    trait = """trait Into<type A> { u8 put(self, A value); A op+(self, u8 n); }
type Cell<type T> { public E e; }
trait Into<E> in Cell<type T> {
    u8 put(self, E value) => 1;
    E op+(self, u8 n) => dup self.e;
}
u8 method<type T>(Cell<T> cell) => cell.put(One);
bool operation<type T>(Cell<T> cell) => (cell + 1) == One;
"""
    first = "void first(Cell<E> a) { method(a); operation(a); }"
    yield trait, first, first.replace("first", "second").replace("<E>", "<u8>")


def check_written_operands(executable: Path) -> None:
    for definition, first, second in known_variant_contexts():
        for calls in dict.fromkeys(("", first, first + second)):
            source = ENUMS + definition + calls
            result = run(executable, "--emit", "mir", "--literal-code", source)
            check(result.returncode == 0 and not result.stderr, source + result.stderr.decode())

    deduction = """T id<type T>(T v) => dup v;
void a<E V>() { auto v = id(V); #error_if(type(v) != E); bool test = V == E:One; }
void b(E... xs) { auto v = id(xs[0]); #error_if(type(v) != E); bool test = xs[0] == E:One; }
void use(Box<E> box) { a<E:One>(); b(E:One); bool c = (box + 1) == E:One; }
"""
    result = run(executable, "--emit", "mir", "--literal-code", ENUMS + OPERATIONS + deduction)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())

    pack = ("void first() { f(E:One, E:Two); }", "void second() { f(1u8, 2u8); }")
    cell = ("void first(Cell<E> a) { f(a); }", "void second(Cell<u8> a) { f(a); }")
    into = ("trait Into<type A> { u8 put(self, A value); } type Cell<type T> { public T x; } "
            "trait Into<T> in Cell<type T> { u8 put(self, T value) => 1; } u8 f<type T>(Cell<T> cell) => cell.put(One);")
    for definition, (first, second) in (
        ("void f<type T>(T... values) { for auto v in values { bool b = v == One; } }", pack),
        ("void f<type... Ts>(Ts... values) { for auto v in values { auto w = dup v; bool b = w == One; } }", pack),
        ("bool f<type T>(T... values) => values[0] == One;", pack),
        ("bool f<type... Ts>(Ts... values) => values[0] == One;", pack),
        ("bool f<type T, T V>() => V == One;", ("void first() { f<E, E:One>(); }", "void second() { f<u8, 2>(); }")),
        ("type Tuple<type... Ts> [ public Ts... items; ] bool f<type T>(Tuple<E, T> tuple) => tuple.items[1] == One;",
         ("void first(Tuple<E, E> a) { f(a); }", "void second(Tuple<E, u8> a) { f(a); }")),
        ("trait Get { E get(self); } trait Get in E { E get(self) => E:One; } trait Get in u8 { E get(self) => E:Two; } "
         "bool f<Get T>(T target) => target.get() == One;", ("void first() { f(E:One); }", "void second() { f(1u8); }")),
        ("type Cell<type T> { public T e; T op+(self, u8 n) => dup self.e; } bool f<type T>(Cell<T> a) => (a + 1) == One;", cell),
        ("trait Put { u8 put(self, E value); } type Cell<type T> { public T x; public u8 put(self, T value) => 2; } "
         "trait Put in Cell<type T> { u8 put(self, E value) => 1; } u8 f<type T>(Cell<T> cell) => cell.put(One);", cell),
        (into, cell),
    ):
        for caller in ("", first, first + second):
            source = ENUMS + definition + caller
            result = run(executable, "--emit", "mir", "--literal-code", source)
            # The generic implementation is selected only for a concrete owner.
            expected = [] if definition == into and not caller else [(3, definition.rindex("One") + 1, "type.unknown-name")]
            check([(line, col, code) for _, line, col, _, _, code in diagnostics(result)] == expected,
                  source + result.stderr.decode())
            if definition != into:
                check(not any("\nIn " in message for match, message in diagnostic_messages(result) if match[6] == "error"),
                      result.stderr.decode())


def check_variant_operands(executable: Path) -> None:
    check_written_operands(executable)
    program = (ROOT / "tools/run/variant_operands.aoo").read_text(encoding="utf-8")
    trait = program.split("type Impl", 1)[0]
    operators = program.split("type X", 1)[1].split("type Counter", 1)[0]
    header = trait.split("trait Q", 1)[0]
    for source in (trait, program, header + "type X" + operators,
                   header + "trait Into<type A> { u8 put(self, Maybe<A> value); u8 a(self) => self.put(None); }"):
        result = run(executable, "--emit", "mir", "--literal-code", source)
        check(result.returncode == 0 and not result.stderr, result.stderr.decode())

    for definition in (
        "trait Same { bool same(self, type(self) other); bool a(self) => self.same(One); }",
        "trait Into<type A> { u8 put(self, A value); u8 a(self) => self.put(One); }",
        "type X<type T> { u8 op+(self, T value) => 1; } u8 add<type T>(X<T> x) => x + One;",
        "type X<type T> { public E* p; E* op[](self, T value) => self.p; } E at<type T>(X<T> x) => dup x[One];",
        "u8 add<type T>(T x) => x + One;",
        "u8 at<type T>(T x) => dup x[One];",
    ):
        source = header.replace("\n", " ") + definition
        result = run(executable, "--emit", "mir", "--literal-code", source)
        check([(col, code) for _, _, col, _, _, code in diagnostics(result)]
              == [(source.rindex("One") + 1, "type.unknown-name")], result.stderr.decode())


def check_pack_variant_names(executable: Path) -> None:
    header = ("enum E { One, Two } void g(bool b) {} trait P { u8 put(self, E value); } "
              "trait P in E { u8 put(self, E value) => 1; } trait P in u8 { u8 put(self, E value) => 2; } ")
    for definition in (
        "void f<type... Ts>(Ts... values) { for auto v in values { bool b = v == One; } }",
        "void f<type T, type... Ts>(T a, Ts... values) { for auto v in values { bool b = a == One; } }",
        "void f<type... Ts>(Ts... values) { ...g(values == One); }",
        "bool f<type... Ts>(Ts... values) => values[0] == One;",
        "bool f<type... Ts>(Ts... values) => ...&&(values == One);",
        "void f<type... Ts>(Ts... values) { for auto v in values { type(v) w = One; } }",
        "void f<type... Ts>(Ts... values) { for auto v in values { v.put(One); } }",
    ):
        calls = []
        for args in ([], ["E:One"], ["E:One", "E:Two"], ["1u8", "2u8"], ["E:One", "2u8"]):
            if not args and "values[0]" in definition:
                continue
            if "T a," in definition:
                args = ["E:Two", *args]
            calls.append(f"f({', '.join(args)});")
        for caller in ("", *calls, " ".join(calls)):
            source = header + definition + (f" void use() {{ {caller} }}" if caller else "")
            result = run(executable, "--emit", "mir", "--literal-code", source)
            check([(col, code) for _, _, col, _, _, code in diagnostics(result)]
                  == [(len(header) + definition.index("One") + 1, "type.unknown-name")], source + result.stderr.decode())
    good = (header + "void f<type... Ts>(Ts... values) { for auto v in values { "
            "(P in v).put(One); P:put(v, One); bool b = v == E:One; } } "
            "void bound<type... Ts>(E One, Ts... values) { for auto v in values { bool b = v == One; } } "
            "void use() { f(E:One, E:Two); bound(E:One, E:Two); }")
    result = run(executable, "--emit", "mir", "--literal-code", good)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())


def check_dependent_variants(executable: Path) -> None:
    header = ("enum E { One, Two } enum Maybe<type T> { Some(T), None } "
              "type Box<type T> { public T value; public E fixed; } "
              "T get<type T>(T x) => dup x; ")
    cases = (
        "bool r = *pointer == One;",
        "bool r = One == items[0];",
        "bool r = box.value == One;",
        "auto copy = dup a; bool r = copy != One;",
        "for auto item in items { bool r = item == One; }",
        "bool r = a == (if (flag) { break One; } else dup a);",
        "bool r = get<T>(a) == One;",
        "match m { Some(x) { bool r = x < One; } None {} };",
    )
    for body in cases:
        for element in ("", "E", "u8"):
            instance_body = body.replace("else dup a", "else E:Two") if element != "u8" else body
            definition = ("void compare<type T>(T a, T* pointer, T[] items, Box<T> box, bool flag, Maybe<T> m) { "
                          + instance_body + " } ")
            caller = (f"void use({element} a, {element}* p, {element}[] s, Box<{element}> b, Maybe<{element}> m) "
                      "{ compare(a, p, s, b, true, m); }") if element else ""
            source = header + definition + caller
            result = run(executable, "--emit", "mir", "--literal-code", source)
            expected = definition.index("One") + len(header) + 1
            check([(col, code) for _, _, col, _, _, code in diagnostics(result)] == [(expected, "type.unknown-name")],
                  result.stderr.decode())
            check(not any("\nIn " in message for match, message in diagnostic_messages(result) if match[6] == "error"),
                  result.stderr.decode())

    methods = ("trait P { u8 put(self, E value); } type Target { trait P { u8 put(self, E value) => 1; } } "
               "trait P in E { u8 put(self, E value) => 1; } trait P in u8 { u8 put(self, E value) => 1; } ")
    for declarator, use in (
        ("void compare<P T>(T target) { target.put(One); } ", "void use(TYPE target) { compare(target); }"),
        ("type Owner<type T> { T value; public bool compare(self) => self.value == One; } ",
         "void use(Owner<TYPE> target) { target.compare(); }"),
    ):
        source = header + methods + declarator
        for caller in ("", use.replace("TYPE", "E"), use.replace("TYPE", "u8")):
            result = run(executable, "--emit", "mir", "--literal-code", source + caller)
            check([(col, code) for _, _, col, _, _, code in diagnostics(result)]
                  == [(source.rindex("One") + 1, "type.unknown-name")], result.stderr.decode())

    good = (header + methods + "void known<P T>(T target) { (P in target).put(One); P:put(target, One); (P in T):put(target, One); } "
            "bool fixed<type T>(Box<T> b) => b.fixed == One; Maybe<T> empty<type T>() => None; "
            "bool bound<type T>(T a, T One) => a == One; bool ordinary(E a) => a == One; "
            "bool callable<type T>(T a, []T() One) => a == One(); "
            "bool local<type T>(T ignored) { E e = E:One; return e == One; } "
            "void use(Target target, Box<u8> b) { known(target); fixed(b); auto no = empty<u8>(); "
            "bound(1u8, 1u8); callable(E:One, [] E () => E:One); local(1u8); }")
    result = run(executable, "--emit", "mir", "--literal-code", good)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())

    for expected_type, name, error in (("T", "Dependent", True), ("E", "Fixed", False)):
        declaration = f"enum E {{ One, Two }} type {name}<type T> {{ bool op==(self, {expected_type} value) => true; }} "
        for comparison in ("box == One", "(if (flag) { break One; } else dup other) != box"):
            definition = (f"bool compare<type T>({name}<T> box, {expected_type} other, bool flag) => {comparison}; ")
            for element in ("", "E", "u8"):
                other = element if error else "E"
                caller = (f"bool use({name}<{element}> box, {other} other) => compare(box, other, true);") if element else ""
                source = declaration + definition + caller
                result = run(executable, "--emit", "mir", "--literal-code", source)
                expected = [(len(declaration) + definition.index("One") + 1, "type.unknown-name")] if error else []
                check([(col, code) for _, _, col, _, _, code in diagnostics(result)] == expected, result.stderr.decode())
                check(not any("\nIn " in message for match, message in diagnostic_messages(result) if match[6] == "error"),
                      result.stderr.decode())


def check_value_if_variant_names(executable: Path) -> None:
    header = ENUMS + """enum F { One, Two }
type Point { public E e; public F other; public E get(self) => One; public u8 put(self, E value) => 1; }
type Box<type U> { public U value; }
type Put<type U> { public u8 put(self, U value) => 1; }
E make() => One;
E blocked<type T>() { #error_if(T == u8); return E:Two; }
U identity<type U>(U value) => dup value;
"""
    cases = (
        ("bool f<type T>(E x, E y) => (if (T == u8) x else y) == One;", "f<TYPE>(E:One, E:Two);"),
        ("bool f<E V>() => (if (V == One) V else Two) == One;", "f<E:VALUE>();"),
        ("bool f<type T>() { auto x = if (T == u8) make() else make(); return x == One; }", "f<TYPE>();"),
        ("bool f<type T>(E x, E y, E z) => One == (if (T == u8) x else if (T == u16) y else z);",
         "f<TYPE>(E:One, E:Two, E:One);"),
        ("bool f<usize N>(E x, E y) => (if (N > 1) x else y) == One;", "f<NUMBER>(E:One, E:Two);"),
        ("bool f<type T>(E x, E y) => dup (if (T == u8) x else y) == One;", "f<TYPE>(E:One, E:Two);"),
        ("bool f<type T>(E* x, E* y) => *(if (T == u8) x else y) == One;", "f<TYPE>(e, e);"),
        ("bool f<type T>(Point* p, Point* q) => (if (T == u8) p else q)->e == One;", "f<TYPE>(p, p);"),
        ("u8 f<type T>(Point* p, Point* q) => (if (T == u8) p else q)->put(One);", "f<TYPE>(p, p);"),
        ("bool f<type T>(Point* p, Point* q) => (if (T == u8) p->e else q->e) == One;", "f<TYPE>(p, p);"),
        ("bool f<type T>(Point* p, Point* q) => (if (T == u8) p->get() else q->get()) == One;", "f<TYPE>(p, p);"),
        ("bool f<type T>(E x, E y) => (if (T == u8) identity<E>(x) else identity<E>(y)) == One;",
         "f<TYPE>(E:One, E:Two);"),
        ("bool f<type T>(Maybe<T> a, Maybe<T> b) => (if (T == u8) a else b) == None;",
         "f<TYPE>(Maybe<TYPE>:None, Maybe<TYPE>:Some(1));"),
        ("bool f<type T>() => None == (if (T == u8) Maybe<T>:None else Maybe<u8>:None);", "f<TYPE>();"),
        ("""bool f<type T>(Maybe<T> a, Maybe<u8> b) {
    auto picked = if (T == u8) dup b else dup a;
    if (T == u8) { #error_if(type(picked) != Maybe<u8>); }
    else { #error_if(type(picked) != Maybe<u16>); }
    return picked == None;
}""", "f<TYPE>(Maybe<TYPE>:None, Maybe<u8>:None);"),
        ("bool f<type T>(E x, E y) => (if (T == u8) { break dup x; } else { break dup y; }) == One;",
         "f<TYPE>(E:One, E:Two);"),
        ("bool f<type T>(E x) => (if (T == u8) x else blocked<T>()) == One;", "f<TYPE>(E:One);"),
        ("bool f<type T>(E x, E y) => (if (T == u8) x else if (true) y else missing()) == One;", "f<TYPE>(E:One, E:Two);"),
        ("bool f<type T>(E x, F y) { E e = if (T == u8) dup x else Two; return e == One; }", "f<TYPE>(E:One, F:Two);"),
        ("bool f<type T, usize N>(T x, T y) => (if (N > 1) x else y) == E:One;", "f<E, NUMBER>(E:One, E:Two);"),
        ("bool f<type T, usize N>(T x, T y, T One) => (if (N > 1) x else y) == One;", "f<E, NUMBER>(E:One, E:Two, E:Two);"),
    )

    def callers(template: str) -> tuple[str, str]:
        parameters = "(E* e, F* other, Point* p, Box<E>* xe, Box<F>* xf, Put<E>* pe, Put<F>* pf)"
        return (f"void first{parameters} {{ " + template.replace("TYPE", "u8").replace("VALUE", "One").replace("NUMBER", "2") + " }",
                f"void second{parameters} {{ " + template.replace("TYPE", "u16").replace("VALUE", "Two").replace("NUMBER", "1") + " }")

    for definition, template in cases:
        first, second = callers(template)
        for calls in ("", first, first + "\n" + second):
            source = "\n".join((header, definition, calls))
            result = run(executable, "--emit", "mir", "--literal-code", source)
            check(result.returncode == 0 and not result.stderr, source + result.stderr.decode())

    rejected = (
        ("bool f<type T>(E x, F y) => (if (T == u8) x else y) == One;", "f<TYPE>(E:One, F:Two);"),
        ("bool f<type T>(E x, F y) => One != (if (T == u8) x else y);", "f<TYPE>(E:One, F:Two);"),
        ("bool f<type T, usize N>(T x, T y) => (if (N > 1) x else y) == One;", "f<E, NUMBER>(E:One, E:Two);"),
        ("bool f<type T, usize N>(E x, T y) => (if (N > 1) x else y) == One;", "f<E, NUMBER>(E:One, E:Two);"),
        ("bool f<type T>(E x, F y) { auto chosen = if (T == u8) dup x else dup y; return chosen == One; }",
         "f<TYPE>(E:One, F:Two);"),
        ("bool f<type T>(E x, F y) => (if (T == u8) x else if (T == u32) y else x) == One;", "f<TYPE>(E:One, F:Two);"),
        ("bool f<type T>(E* x, F* y) => *(if (T == u8) x else y) == One;", "f<TYPE>(e, other);"),
        ("bool f<type T>(Point* p) => (if (T == u8) p->e else p->other) == One;", "f<TYPE>(p);"),
        ("bool f<type T>(Box<E>* x, Box<F>* y) => (if (T == u8) x else y)->value == One;", "f<TYPE>(xe, xf);"),
        ("u8 f<type T, usize N>(Point* x, T* y) => (if (N > 1) x else y)->put(One);", "f<Point, NUMBER>(p, p);"),
        ("u8 f<type T>(Put<E>* x, Put<F>* y) => (if (T == u8) x else y)->put(One);", "f<TYPE>(pe, pf);"),
        ("bool f<type T, usize N>(Maybe<T> a, Maybe<F> b) => (if (N > 1) a else b) == Some(One);",
         "f<E, NUMBER>(Maybe<E>:None, Maybe<F>:None);"),
        ("""void f<type T>(E x, F y) {
    bool a = (if (T == u8) x else y) == One;
    bool b = One == (if (T == u8) x else y);
}""", "f<TYPE>(E:One, F:Two);"),
    )
    for definition, template in rejected:
        first, second = callers(template)
        expected = [(line, text.index("One") + 1, "type.unknown-name")
                    for line, text in enumerate(definition.splitlines(), header.count("\n") + 2) if "One" in text]
        for calls in ("", first, first + "\n" + second, second + "\n" + first):
            source = "\n".join((header, definition, calls))
            result = run(executable, "--emit", "mir", "--literal-code", source)
            actual = [(line, col, code) for _, line, col, _, _, code in diagnostics(result)]
            check(actual == expected, source + result.stderr.decode())
            check(not any("\nIn " in message for match, message in diagnostic_messages(result) if match[6] == "error"),
                  result.stderr.decode())


def check_selected_value_if_sources(executable: Path) -> None:
    header = ENUMS + """enum F { One, Two }
type Cell {
    public E value;
    public E[2] items;
    public E pick<type U>(self) => dup self.value;
    public E make(Cell c) => dup c.value;
    E* op[](self, u8 index) => &self.value;
    E op+(self, u8 amount) => dup self.value;
    op E(~self) => dup self.value;
}
trait Tag { E tagOf(self); E defaultTag(self) => self.tagOf(); }
trait Tag in Cell { E tagOf(self) => dup self.value; }
U same<type U>(U value) => dup value;
E V0<type U> = E:One;
U V1<type U, U V> = V;
"""
    expressions = (
        ("slice", "a[0]"),
        ("fieldIndex", "cell.items[0]"),
        ("sliceIndex", "a[0..1][0]"),
        ("customIndex", "cell[0]"),
        ("closure", "callback()"),
        ("lambda", "([] E () => E:One)()"),
        ("traitMethod", "cell.tagOf()"),
        ("traitDefault", "cell.defaultTag()"),
        ("traitPath", "Tag:tagOf(cell)"),
        ("implementationPath", "(Tag in Cell):tagOf(cell)"),
        ("genericMethod", "cell.pick<u8>()"),
        ("deducedCall", "same(x)"),
        ("binaryOperator", "cell + 1"),
        ("conversion", "dup cell as E"),
        ("matchValue", "match x { One => E:One; Two => E:Two; }"),
        ("block", "{ E temporary = E:One; break dup temporary; }"),
        ("constructedField", "(Cell {value = E:One, items = [E:One, E:Two]}).value"),
        ("constant", "V0<T>"),
        ("staticCall", "Cell:make(cell)"),
        ("conditional", "if (T == u8) E:One else E:Two"),
        ("dereferencedCall", "*a.ptr()"),
    )
    parameters = "(E x, E[] a, Cell cell, []E() callback)"
    comparison = (
        ("Left", "=> One == (VALUE);"),
        ("Right", "=> (VALUE) == One;"),
        ("Auto", "{ auto chosen = (VALUE); return chosen == One; }"),
    )
    for name, expression in expressions:
        definitions = []
        calls = []
        if expression.startswith("{"):
            baseline, arm = "if (x == E:One) " + expression + " else E:Two", expression
        elif expression.startswith("if ") or expression.startswith("match "):
            baseline, arm = expression, f"({expression})"
        else:
            baseline = arm = expression
        for side, template in comparison:
            own = side == "Auto" and name in {"slice", "fieldIndex", "sliceIndex", "customIndex", "dereferencedCall"}
            plain, branch = (f"dup ({baseline})", f"dup ({arm})") if own else (baseline, arm)
            fixed = "dup x" if side == "Auto" else "x"
            for placement, value in (
                ("Alone", plain), ("ThenArm", f"if (T == u8) {branch} else {fixed}"),
                ("ElseArm", f"if (T == u8) {fixed} else {branch}"),
            ):
                function = name + placement + side
                definitions.append(f"bool {function}<type T>{parameters} " + template.replace("VALUE", value))
                calls.append(f"{function}<TYPE>(x, a, cell, callback);")
        first = f"void first{parameters} {{ " + " ".join(calls).replace("TYPE", "u8") + " }"
        second = f"void second{parameters} {{ " + " ".join(calls).replace("TYPE", "u16") + " }"
        for applications in ("", first, first + "\n" + second):
            source = "\n".join((header, *definitions, applications))
            result = run(executable, "--emit", "mir", "--literal-code", source)
            check(result.returncode == 0 and not result.stderr, source + result.stderr.decode())

    existing = """bool both<type T>(E[] x, E[] y) => (if (T == u8) x[0] else y[0]) == One;
bool chain<usize N>(E x, E[] y) => (if (N > 2) y[0] else if (N == 1) x else y[0]) == One;
void use(E x, E[] a) { both<u8>(a, a); both<u16>(a, a); chain<3>(x, a); chain<1>(x, a); chain<0>(x, a); }
"""
    result = run(executable, "--emit", "mir", "--literal-code", header + existing)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())

    casts = """E direct<type T>(E x, E[] a) => (if (T == u8) dup x else dup a[0]) as E;
E copied<type T>(E x, E[] a) => (dup (if (T == u8) x else a[0])) as E;
E aliased<type T>(E x, E[] a) { auto v = if (T == u8) dup x else dup a[0]; return dup v as E; }
E projected<type T>(Cell* c, Cell*[] a) => dup ((if (T == u8) c else a[0])->value) as E;
void use(E x, E[] a, Cell* c, Cell*[] cells) {
    direct<u8>(x, a); direct<u16>(x, a); copied<u8>(x, a); copied<u16>(x, a);
    aliased<u8>(x, a); aliased<u16>(x, a); projected<u8>(c, cells); projected<u16>(c, cells);
}
"""
    result = run(executable, "--emit", "mir", "--literal-code", header + casts)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())

    for definition, call in (
        ("bool f<type T, usize N>(T a, E[] b) => (if (N == 0) a else b[0]) == One;", "f<E, STEP>(E:One, a);"),
        ("bool f<type T, usize N>(T[] a, T[] b) => (if (N == 0) a[0] else b[0]) == One;", "f<E, STEP>(a, a);"),
        ("bool f<type T, usize N>(T[] a, E[] b) => (if (N == 0) a[0] else b[0]) == One;", "f<E, STEP>(a, a);"),
        ("bool f<type T, T V, usize N>(E e) => (if (N == 0) V1<T, V> else e) == One;", "f<E, E:One, STEP>(E:One);"),
        ("bool f<type T, usize N>(T a, E x, E[] b) => (if (N == 0) x else if (N == 1) a else b[0]) == One;",
         "f<E, STEP>(E:One, E:One, a);"),
        ("bool f<usize N>(E x, F y, E[] a) => (if (N == 0) a[0] else if (N == 1) x else y) == One;",
         "f<STEP>(E:One, F:One, a);"),
    ):
        first = "void first(E[] a) { " + call.replace("STEP", "0") + " }"
        second = "void second(E[] a) { " + call.replace("STEP", "1") + " }"
        for applications in ("", first, first + "\n" + second, second + "\n" + first):
            source = "\n".join((header, definition, applications))
            result = run(executable, "--emit", "mir", "--literal-code", source)
            expected = [(header.count("\n") + 2, definition.rindex("One") + 1, "type.unknown-name")]
            check([(line, col, code) for _, line, col, _, _, code in diagnostics(result)] == expected,
                  source + result.stderr.decode())
            check(not any("\nIn " in message for match, message in diagnostic_messages(result) if match[6] == "error"),
                  result.stderr.decode())

    # These two uses share the constant value and its instance. Only the
    # declaration that spells its type with T must reject the short name.
    fixed = "bool fixed<usize N>(E e) => (if (N == 0) V1<E, E:One> else e) == One;\n"
    varying = "bool varying<type T, T V, usize N>(E e) => (if (N == 0) V1<T, V> else e) == One;\n"
    fixed_call = "fixed<0>(E:One);"
    varying_call = "varying<E, E:One, 0>(E:One);"
    for calls in (fixed_call + varying_call, varying_call + fixed_call):
        result = run(executable, "--emit", "mir", "--literal-code",
                     header + fixed + varying + f"void use() {{ {calls} }}")
        expected = [(header.count("\n") + 2, varying.rindex("One") + 1, "type.unknown-name")]
        check([(line, col, code) for _, line, col, _, _, code in diagnostics(result)] == expected, result.stderr.decode())


PARAMETRIC_BRANCH_SETUP = """enum E { One, Two }
enum F { One, Two }
type Cell<type U> {
    public U value;
    public U[2] items;
    public U pick<type S>(self) => dup self.value;
    public U make(Cell<U> c) => dup c.value;
    U* op[](self, u8 index) => &self.value;
    U op+(self, u8 amount) => dup self.value;
    op U(~self) => dup self.value;
}
trait Tag<type U> { U tagOf(self); U defaultTag(self) => self.tagOf(); }
trait Tag<U> in Cell<type U> { U tagOf(self) => dup self.value; }
U same<type U>(U value) => dup value;
U V<type U, U Value> = Value;
"""


def parametric_branch_checks(executable: Path) -> Iterator[tuple[str, Callable[[], None]]]:
    arms = (
        "v",
        "slice[0]",
        "cell.items[0]",
        "slice[0..1][0]",
        "cell[0]",
        "callback()",
        "([] ENUM () => ENUM:One)()",
        "cell.tagOf()",
        "cell.defaultTag()",
        "Tag<ENUM>:tagOf(cell)",
        "(Tag<ENUM> in Cell<ENUM>):tagOf(cell)",
        "cell.pick<u8>()",
        "same(v)",
        "cell + 1",
        "dup cell as ENUM",
        "(match v { One => ENUM:One; Two => ENUM:Two; })",
        "{ ENUM temporary = ENUM:One; break dup temporary; }",
        "(Cell<ENUM> {value = ENUM:One, items = [ENUM:One, ENUM:Two]}).value",
        "V<ENUM, ENUM:One>",
        "Cell<ENUM>:make(cell)",
        "(if (N == 0) ENUM:One else ENUM:Two)",
        "*slice.ptr()",
    )
    for arm in arms:
        yield task(check_parametric_branch_arm, executable, arm, label=f"check_parametric_branch_arm {arm}")
    yield task(check_parametric_branch_sources, executable)


def check_parametric_branch_arm(executable: Path, arm: str) -> None:
    setup = PARAMETRIC_BRANCH_SETUP
    parameters = "(E ev, F fv, E[] eslice, F[] fslice, Cell<E> ecell, Cell<F> fcell, []E() ecallback, []F() fcallback)"
    arguments = "(ev, fv, eslice, fslice, ecell, fcell, ecallback, fcallback)"

    def specialize(kind: str) -> str:
        return re.sub(r"\b(v|slice|cell|callback)\b", lambda match: kind.lower() + match[0], arm.replace("ENUM", kind))

    left, right = specialize("E"), specialize("F")
    match_left = f"0 {left}" if left.startswith("{") else f"0 => {left};"
    match_right = f"else {right}" if right.startswith("{") else f"else => {right};"
    for expr in (f"if (N == 0) {left} else {right}", f"if (N == 2) ev else if (N == 0) {left} else {right}",
                 f"match N {{ {match_left} {match_right} }}"):
        definition = f"bool checkIt<u8 N>{parameters} => ({expr}) == One;"
        first = f"void first{parameters} {{ checkIt<0>{arguments}; }}\n"
        second = f"void second{parameters} {{ checkIt<1>{arguments}; }}\n"
        for applications in ("", first, first + second, second + first):
            source = setup + definition + "\n" + applications
            result = run(executable, "--emit", "mir", "--literal-code", source)
            actual = [(line, col, code) for _, line, col, _, _, code in diagnostics(result)]
            check(actual == [(setup.count("\n") + 1, definition.rindex("One") + 1, "type.unknown-name")],
                  source + result.stderr.decode())
            check(not any("\nIn " in message for match, message in diagnostic_messages(result) if match[6] == "error"),
                  result.stderr.decode())


def check_parametric_branch_sources(executable: Path) -> None:
    setup = PARAMETRIC_BRANCH_SETUP
    valid = """bool uncertain<u8 N>(E[] a) => (match N { 0 => a[0]; else => missing(); }) == One;
bool named<u8 N>(E[] a, F[] b, F One) => (match N { 0 => b[0]; else => a[0]; }) == One;
E typed<u8 N>(E[] a) => match N { 0 => dup a[0]; else => Two; };
bool inferred<u8 N>(E[] a) => (match N { 0 => a[0]; else => Two; }) == One;
bool inferredIf<u8 N>(E[] a) => (if (N == 0) a[0] else Two) == One;
F bad(u8 input) => One;
bool badCall<u8 N>(E[] a) => (match N { 0 => a[0]; else => bad("wrong"); }) == One;
bool known(u8 argument) {
    return (match 4u8 { 4 => E:One; else => missing(); }) == One;
}
void calls(E[] a, F[] b) { uncertain<0>(a); named<0>(a, b, F:One); typed<1>(a); inferred<1>(a); inferredIf<1>(a); badCall<0>(a); }
"""
    result = run(executable, "--emit", "mir", "--literal-code", setup + valid)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())

    partial = "bool partial<type T>(E x, F[] y) => (if (T == u8) x else y[0]) == One;"
    first = "void first(E x, F[] y) { partial<u8>(x, y); }\n"
    second = "void second(E x, F[] y) { partial<u16>(x, y); }\n"
    for calls in ("", first, first + second, second + first):
        result = run(executable, "--emit", "mir", "--literal-code", setup + partial + "\n" + calls)
        actual = [(line, col, code) for _, line, col, _, _, code in diagnostics(result)]
        check(actual == [(setup.count("\n") + 1, partial.rindex("One") + 1, "type.unknown-name")], result.stderr.decode())
        check(not any("\nIn " in message for match, message in diagnostic_messages(result) if match[6] == "error"),
              result.stderr.decode())

    bad_projection = """type Box<type T> { public T value; }
Box<F> badBox(u8 n) => {value = F:One};
bool keepIf<u8 N>(Box<E> x) => (if (N == 0) x else badBox("wrong")).value == One;
bool keepMatch<u8 N>(Box<E> x) => (match N { 0 => x; else => badBox("wrong"); }).value == One;
void useBoxes(Box<E> x) { keepIf<0>(x); keepMatch<0>(x); }
"""
    result = run(executable, "--emit", "mir", "--literal-code", setup + bad_projection)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())


def check_compile_time_match_patterns(executable: Path) -> None:
    for subject, pattern, code in (
        ("E s = A;", "B(payload)", "type.pattern-payload"),
        ("E s = A;", "Unknown", "type.variant-pattern"),
        ("E s = V;", "B(payload)", "type.pattern-payload"),
        ("E s = V;", "Unknown", "type.variant-pattern"),
    ):
        source = f"enum E {{ A, B }} void checkIt<E V>() {{ {subject} match s {{ A {{}} {pattern} {{}} else {{}} }}; }}"
        if pattern.startswith("B("):
            source = source.replace(" else {}", "")
        expected = [(source.index(pattern) + 1, code)]
        for call in ("", "void first() { checkIt<E:A>(); }"):
            result = run(executable, "--emit", "mir", "--literal-code", source + call)
            check([(col, actual) for _, _, col, _, _, actual in diagnostics(result)] == expected, result.stderr.decode())

    previously_discarded = """enum E { A, B }
void checkIt<type T>() {
    E e = A;
    match e { A {} B { missing(); } };
    match e { A {} B { missing(); } };
    usize n = 4;
    match n { 4 {} else { usize* pointer = &n; } };
    type Known = u8[n];
}
void use() { checkIt<u8>(); }
"""
    result = run(executable, "--emit", "mir", "--literal-code", previously_discarded)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())

    outer_in_loop = """void checkIt(bool running) {
    usize n = 4;
    for (; running;) {
        match n { 4 {} else { usize* pointer = &n; } };
        type Unknown = u8[n];
    }
}
"""
    result = run(executable, "--emit", "mir", "--literal-code", outer_in_loop)
    check([(line, code) for _, line, _, _, _, code in diagnostics(result)] == [(5, "type.array-length")], result.stderr.decode())

    consuming_condition = """enum E { A, B }
void test() {
    E e = A;
    if ((match ~e { A => 1; B => 2; }) == 1) {}
    E moved = e;
}
"""
    result = run(executable, "--emit", "mir", "--literal-code", consuming_condition)
    check([(line, code) for _, line, _, _, _, code in diagnostics(result)] == [(5, "own.use-void")], result.stderr.decode())

    address = """u8 anchor = 1;
enum Limit { Address(u8*), Empty }
void test<Limit L>() {
    match L { Address(p) {} Empty { missing(); } };
}
void use() { test<Limit:Address(&anchor)>(); }
"""
    result = run(executable, "--emit", "mir", "--literal-code", address)
    check([(line, code) for _, line, _, _, _, code in diagnostics(result)] == [(4, "type.unknown-name")], result.stderr.decode())


def check_variant_handle_sources(executable: Path) -> None:
    header = ENUMS + "enum F { One, Two } enum M { Y(u8), N } void use(bool comparison) {}\n"
    valid = (
        "bool a<type T>() => (E:enum:variants[0]) == One;\n"
        "bool b<type T>() { auto x = (E:enum:variants[0]); return One == x; }\n"
        "void c<type T>() { for auto v in E:enum:variants { bool same = (v) == One; } }\n"
        "bool d<type T>() => N == (M:enum:variants[0])(3);\n"
        "bool e<type T>() => (Maybe<T>:enum:variants[1]) == None;\n"
        "void g<type T>() { ...use((E:enum:variants) == One); }\n"
        "void h<E V>() { for auto v in V:enum:variants { bool same = (v) == One; } }\n"
    )
    caller = "void one() { a<u8>(); b<u8>(); c<u8>(); d<u8>(); e<u8>(); g<u8>(); h<E:One>(); }"
    second = caller.replace("void one", "void two").replace("<u8>", "<u16>").replace("h<E:One>", "h<E:Two>")
    for calls in ("", caller, caller + "\n" + second):
        source = header + valid + calls
        result = run(executable, "--emit", "mir", "--literal-code", source)
        check(result.returncode == 0 and not result.stderr, source + result.stderr.decode())

    for definition in (
        "bool f<type T, usize N>() => (T:enum:variants[0]) == One;",
        "bool f<type T, usize N>() { auto v = (T:enum:variants[0]); return One == v; }",
        "void f<type T, usize N>() { for auto v in T:enum:variants { bool same = (v) == One; } }",
    ):
        first = "void first() { f<E, 0>(); }"
        second = "void second() { f<E, 1>(); }"
        for calls in ("", first, first + "\n" + second):
            result = run(executable, "--emit", "mir", "--literal-code", header + definition + "\n" + calls)
            expected = [(header.count("\n") + 1, definition.rindex("One") + 1, "type.unknown-name")]
            check([(line, col, code) for _, line, col, _, _, code in diagnostics(result)] == expected,
                  result.stderr.decode())
            check(not any("\nIn " in message for match, message in diagnostic_messages(result) if match[6] == "error"),
                  result.stderr.decode())