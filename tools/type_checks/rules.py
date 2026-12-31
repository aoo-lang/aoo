from collections.abc import Callable, Iterator
from pathlib import Path
from typing import cast

from check_runner import task
from stage_schema import records
from test_frontend import check, diagnostic_messages, diagnostics, run, ROOT

from .dump import Dump


def type_cases(executable: Path) -> Iterator[tuple[str, Callable[[], None]]]:
    twice = "usize twice(usize n) => n * 2; "
    conditional = twice + "type Cond<type T> if T == u8 { public usize a = twice(2); }"
    cases: list[tuple[str, str | None, str]] = [
        (conditional, "type.default-constant", "twice(2)"),
        (conditional + " Cond<u8> c = {};", "type.default-constant", "twice(2)"),
        ("type Cond<type T> if T == u8 { public usize size = T:type:size; } Cond<u8> c = {};", None, ""),
        (twice + "type Gen<type T> { public usize a = twice(2); }", "type.default-constant", "twice(2)"),
        (twice + "type Plain { public usize a = twice(2); }", "type.default-constant", "twice(2)"),
        ("u8 k<u8 N> = N; u8 a<type A>() => k<1>; u8 b<type B>() => if (true) k<2> else k;"
         " u8 c<type C>() => (k);", "type.constant-arguments", "k);"),
        ("u8 k<u8 N> = N; u8 f<type T>() => if (true) k else k;", "type.constant-arguments", "k else"),
        ("void f(bool flag) { if flag {} else if true {} else { missing(); } }", "type.unknown-name", "missing"),
        ("u8 f(bool flag) => if (flag) 1 else if (true) 2 else absent;", "type.unknown-name", "absent"),
        ("void f() { u8 x = 1; if false { auto p = &x; } if (x == 1) {} else { absent(); } }", None, ""),
        ("void f<type T>(T x) { u8 a=1; if (a==1) {} else { absent(); } if T:type:is_array { auto p=&a; } }"
         " void call() { f(1u8); }", None, ""),
        ("u8*? p = void; void ready() if !p {}", None, ""),
        ("void bad<type T>() if false { Missing:item(); } void f() { bad<u8>(); }",
         "type.declaration-condition", "bad<u8>"),
        ("type X<usize N> if N > 2 { public u8 a; } X<N> make<usize N>() => {a=1}; void f() { make<1>(); }",
         "type.declaration-condition", "make<1>"),
        ("type Box<type T> { public T x; public Box<T> wrap(T v) => {x=v}; public Box<T> copy(self) => self:wrap(self.x); }"
         " u8 f() { Box<u8> a={x=2}; return a.copy().x; }", None, ""),
        ("type T {} bool f() => T:type:is_condition;", "resolve.reflection-item", "is_condition"),
        ("type Empty {} type Values<type T> { T!*? p; public void set(self!, ~T v) { self.p??[1] := v; } } "
         "void f(Values<Empty>! a) { a.set(Empty {}); }", "type.pointer-size", "self.p"),
        ("type Empty {} type Box<type T> { T value; } void f(Box<Empty>!* p) { p[0]; }", "type.pointer-size", "p[0]"),
        ("type Empty {} void f(Empty* p) { p + 1; }", "type.pointer-size", "p + 1"),
        ("enum Zero as void { z(u8[0]) } void f(Zero!* p) { p[1]; }", "type.pointer-size", "p[1]"),
        ("type Entry { public u8 n; } type Read { Entry* p; Entry* op[](self, usize i) => self.p + i; } "
         "void f(Read! a) { a[0].n = 1; }", "type.index", "a[0]"),
        ("type T { bool op if(self, i32 extra) => true; }", "type.condition-receiver", "bool op"),
        ("trait X {} type T { trait X { bool op if(self) => true; } }", "parse.condition-context", "if("),
        ("trait X {} type T {} u8 f(T t) => (X in t)[0];", "type.operator-operand", "(X in"),
        ("enum E { A, B bool op if(self) => true; } bool f(E e) => !e;", None, ""),
        ('import "C":long as WinLong; WinLong f() => 2147483648;', "type.literal-range", "2147483648"),
        ('import "C":char; char f() => -1;', "type.literal-range", "-1"),
        ('import "C":int as Count; i32 f() => (Count);', "type.name-category", "Count)"),
        ('import "C":short; short<u8> f() => 1;', "type.argument-count", "<u8>"),
        ('import "C":short; i32 f() => short<u8>;', "type.argument-count", "<u8>"),
        ("int f() => 1;", "type.unknown-name", "int"),
        ("type A { public u16 owner; public bool count; } u16 f(A a) { auto {o = owner, count} = a; return o; }", None, ""),
        ("type A { public: u16 owner; bool count; } u8 f(A a) { auto! {o = owner, count} = a; return o; }",
         "type.mismatch", "o;"),
        ("type A { public u8 owner; } void f(A a) { auto {o = missing} = a; }", "type.destructuring-field", "missing"),
        ("type A { u8 key; } void f(A a) { auto {visible = key} = a; }", "type.private-field", "key}"),
        ("type A { private u8 key; } type A { u8 read(A a) { auto {local = key} = a; return local; } }", None, ""),
        ("type A { public: private u8 key; u16 id; } u16 f(A a) { auto {v = id} = a; return v; }", None, ""),
        ("type A { public: private u8 key; } void f(A a) { auto {k = key} = a; }", "type.private-field", "key}"),
        ("type A { public u8 get() => 1; } void f(A a) { auto {method = get} = a; }", "type.destructuring-field", "get}"),
        ("void f(u8 a) { auto {o = owner} = a; }", "type.destructuring-source", "a;"),
        ("T id<type T>(T x) => x; void probe() { u8 n = id<u8>(300); }", "type.literal-range", "300"),
        ("T id<type T>(T x) => x; void probe() { u16 n = id<u16>(300); u8 m = id<u8>(255); }", None, ""),
        ("T pick<type T>(T x, T y) => x; void probe() { auto a = pick(1, 2u16); auto b = pick(2u16, 1); }", None, ""),
        ("T pick<type T>(T x, T y) => x; void probe() { auto a = pick(1u8, 2u16); }", "type.deduction-conflict", "2u16"),
        ("T pick<type T>(T x, T y) => x; void probe() { auto a = pick<u16>(1u8, 2u16); }", "type.mismatch", "1u8"),
        ("T id<type T>(T x) => x; void probe() { auto n = id(1); }", "type.deduction-missing", "id(1)"),
        ("T id<type T>(T x) => x; void probe() { u8 n = id(1); u64 m = id(1u32); }", None, ""),
        ("T id<type T := u8>(T x) => x; void probe() { auto n = id(300); }", "type.literal-range", "300"),
        ("T id<type T := u8>(T x) => x; void probe() { u16 n = id(300); }", None, ""),
        ("T id<type T>(T x) => x; void probe() { u8 n = id<T := u8>(1); }", None, ""),
        ("T id<type T>(T x) => x; void probe() { auto n = id<3>(1); }", "type.argument-type", "3>"),
        ("T constant<type T>() { type A = T; A x = 300; return x; } void probe() { u16 a = constant(); u8 b = constant(); }", "type.literal-range", "300"),
        ("T id<type T>(T x) => x; void probe() { u32 ch = id('A'); auto bytes = id(\"abc\"); }", None, ""),
        ("T f<type T>(T x) => f(x); void probe() { u8 n = f(1); }", None, ""),
        ("T id<type T>(T x) => x; T other<type T>(T x) => id<T>(x); void probe() { u16 n = other(1); }", None, ""),
        ("T make<type T>() => 1; T id<type T>(T x) => x; void probe() { u8 n = id(make()); }", None, ""),
        ("T id<type T>(T x) => x; void probe() { auto n = id(id(1u8)); }", None, ""),
        ('T id<type T>(T x) => x; void probe() { auto s = id(id("abc")); }', None, ""),
        ("T make<type T := u16>() => 1; T id<type T>(T x) => x; void probe() { auto n = id(make()); }", None, ""),
        ("T make<type T := u8>() => 300; void probe() { u16 n = make<auto>(); }", "type.literal-range", "300"),
        ("U make<type T := u16, type U := T>() => 300; void probe() { auto n = make(); }", None, ""),
        ("T* first<type T>(T[] xs) => xs.ptr(); u8!* head(u8![] xs) => first(xs);", None, ""),
        ("T* first<type T>(T[] xs) => xs.ptr(); u8* head(u8[2] xs) => first(xs);", "type.mismatch", "xs);"),
        ("T*? find<type T>(T*? p) => p; void f(u8* p) { find(p); }", "type.mismatch", "p);"),
        ("T!* make<type T>() { for {} } type Node {} void probe() { Node*? n = make(); }", None, ""),
        ("T[2] f<type T>(T[2] x) => x; u16[2] g(u16[2] x) => f(x);", None, ""),
        ("U apply<type T, type U>(T x, []U(T) f) => f(x); void probe() { auto n = apply(1u8, [] u16 (u8 v) => v); }", None, ""),
        ("T id<type T>(T x) => dup x; enum E { A, B(u8) } void probe() { E e = id(B(255)); }", None, ""),
        ("T id<type T>(T x) => x; void probe() { u8[2] xs = id([1, 300]); }", "type.literal-range", "300"),
        ("T shift<type T>(T x) => x << 8; void probe() { auto a = shift(1u16); auto b = shift(1u8); }", "type.literal-shift", "8;"),
        ("T id<type T>(T x) => x; T wrap<type T := u8>(T x) => x; void probe() { auto a = wrap(id(1)); }", None, ""),
        ("T id<type T>(T x) => x; u8[2] f() => id<u8[2]>([1, 2]);", None, ""),
        ("T id<type T>(T x) => x; u8[2] f() => id<u8[2]>([1, 300]);", "type.literal-range", "300"),
        ("T id<type T>(T x) => x; u8!* f(u8!* x) => id<u8!*>(x);", None, ""),
        ("void f<type T>() {} void g() { f<u16(u8)>(); f<u16..u16>(); }", None, ""),
        ("void f<type T>() { f<T*>(); } void g() { f<u8>(); }", "type.instantiation-depth", "f<T*>"),
        ("T f<type T>(T x) => g<T>(x); T g<type T>(T x) => f<T>(x); void probe() { u16 n = f(300); }", None, ""),
        ("u16 f(u8 v) => v;", None, ""),
        ("u8 f(u8 v) => g(v); u8 g(u8 v) => f(v);", None, ""),
        ("u8 f(u8 v) => v; u16 g() => f(300) + 1;", "type.literal-range", "300"),
        ("u16 f(u16 v) => v + 1;", None, ""),
        ("type S { public u8 n; } bool f(S x) => x.n;", "type.mismatch", "x.n"),
        ("u8 f(bool flag) => if (flag) 3 else 300;", "type.literal-range", "300"),
        ("u8 f(u16 v) { return v; }", "type.mismatch", "v;"),
        ("void f() { return true; }", "type.mismatch", "true"),
        ("u8 f() { return; }", "type.return-value", "return"),
        ("^ f() { return; }", "type.noreturn", "return"),
        ("void f() {} void g() => f();", None, ""),
        ("bool a = false; u8 b = a;", "type.mismatch", "a;"),
        ("u8 f(u16 x) => 1; u8 g(u8 x) => f(x);", "type.mismatch", "x);"),
        ("u16 f(u16 x) => x; u16 g(u8 x) => f(x as u16);", None, ""),
        ("void f(u8 x, bool y := true) {} void g() { f(x := 5); f(1, auto); }", None, ""),
        ("void f(u8 x := 1) {} void g() { f(); }", None, ""),
        ("void f(u8 x) {} void g() { f(auto); }", "type.argument-default", "auto"),
        ("void f(u8 x) {} void g() { f(bad := 1); }", "type.argument-name", "bad"),
        ("void f(u8 x) {} void g() { f(x := 1, x := 2); }", "type.duplicate-argument", "x := 2"),
        ("void f() { u8 x = 1; x(); }", "type.not-callable", "x();"),
        ("bool f() => unknown();", "type.unknown-name", "unknown"),
        ("type A = B; type B = A;", "type.declaration-cycle", "type A"),
        ("void f() { type Byte = u8; Byte x = 255; }", None, ""),
        ("u8 f() { u8 x = 255; return x; }", None, ""),
        ("i8 low = -128; u64 high = 0xffff'ffff'ffff'ffff;", None, ""),
        ("i8 low = -129;", "type.literal-range", "-129"),
        ("u64 high = 18446744073709551616;", "type.literal-range", "184467"),
        ("u16 x = 256u8;", "type.literal-range", "256"),
        ("auto x = 1;", "type.literal-type", "1"),
        ("u8 sum = 200 + 100;", "type.literal-range", "200"),
        ("u8 sum = (200 + 100) - 45;", None, ""),
        ("u8[(1 << 5) / 16] a = [1, 2];", None, ""),
        ("u8[2u64] a = [1, 2];", None, ""),
        ("i16..i16 r = (0 - 1)..(127 + 1);", None, ""),
        ("auto r = (0 - 1)..(1 << 63);", "type.literal-range", "(1 <<"),
        ("void f(u8* p) { auto s = p[(0 - 1)..(127 + 1)]; }", None, ""),
        ("u8 s = 1i8 << (2 * 4);", "type.literal-shift", "(2 *"),
        ("u8 whole = 8 / 2; f32 half = 7 / 2;", None, ""),
        ("u8 fraction = 7 / 2;", "type.literal-type", "7"),
        ("auto sum = 1 + 2;", "type.literal-type", "1"),
        ("u8 integralFloat = 0.5 * 2;", "type.literal-type", "0.5"),
        ("u8 rest = 7 / 2 % 2;", "type.literal-integer", "7"),
        ("f32 bottom = 1 / (1 << 150);", "type.literal-range", "1 /"),
        ("f32 top = (1 << 128) - (1 << 103);", "type.literal-range", "(1"),
        ("u8 inverted = !0;", "type.literal-width", "!0"),
        ("f64 invalid = 1 / (5 - 5);", "type.literal-zero", "1 /"),
        ("u64 big = 1 << 40; i8 low = -64 * 2;", None, ""),
        ("u8 value = (1 << 1024) / (1 << 1024);", None, ""),
        ("u16 value = 7 << (1 - 2);", "type.literal-shift", "7"),
        ("bool cmp = (1 / 0) < 8;", "type.literal-zero", "1 /"),
        ("u8 f(u8 x) => x; u8 g() => f(100 + 200);", "type.literal-range", "100"),
        ("u8 f() => (2 * 150) as u8;", "type.literal-range", "(2"),
        ("void f(u8[2] xs) { u8 x = xs[0 - 1]; }", "type.literal-range", "0 -"),
        ("auto x = 255u8; auto y = true;", None, ""),
        ("f32 x = 3; f64 y = 5e-324; u32 z = 0x10f32;", None, ""),
        ("f32 x = 1e-50;", "type.literal-range", "1e-50"),
        ("u16 x = 1.5;", "type.literal-type", "1.5"),
        ('u16[2] face = "😀"; u32 ch = \'中\';', None, ""),
        ('u16[1] face = "😀";', "type.mismatch", '"'),
        ('u16[auto] x = "中";', None, ""),
        ('u16 ch = \'😀\';', "type.literal-encoding", "'"),
        ('u16[1] x = "\\x41";', "type.literal-encoding", '"'),
        ("type L {} void close(~L x) => ~x;", None, ""),
        ("type L {} L bad(~L x) { return ~x; }", "type.mismatch", "~x;"),
        ("type L {} L bad(~L x) => ~x;", "type.mismatch", "~x;"),
        ("type L {} void f(~L x) { L other = ~x; }", "type.mismatch", "~x;"),
        ("type L {} void read(L x) {} void f(~L x) { read(~x); }", "type.mismatch", "~x);"),
        ("type L {} void take(~L x) {} void f(~L x) { take(~x); }", None, ""),
        ("type L { public u8 n; } void take(L x) ~x.n {} void f(~L x) { take(~x); }", None, ""),
        ("type L {} T take<type T>(~T x) => x; L f(~L x) => take(~x);", None, ""),
        ("enum E { Item(u16) } E f(~u16 x) => E:Item(~x);", None, ""),
        ("void f(~u8 a) { auto x = a; ~x; }", None, ""),
        ("void take(~u8 n) {} void f(u8* p) { take(~p[0]); }", "type.void-place", "~p[0]"),
        ("void f(u8[] a, usize..usize r) { ~a[r]; }", "type.void-place", "~a[r]"),
        ("void f(u8!* p) { ~*p; }", None, ""),
        ("void f() { ~true; }", "type.void-place", "~true"),
        ("u16[] f(u16[4] a, usize..usize r) => a[r];", None, ""),
        ("u16[] f(u16[] a, u8..=u8 r) => a[(r)];", None, ""),
        ("u16![] f(u16!* p, isize..isize r) => p[r];", None, ""),
        ("u16[] f(u16[] a, i8..i8 r) => a[r];", "type.slice-bounds", "r];"),
        ("u16 f(u16[] a, usize i) => a[i];", None, ""),
        ("u16 f(u16[] a, usize..usize r) => a[r];", "type.mismatch", "a[r]"),
        ('u8[] banner = "AOO"; void wide(u16[] text) {} void f() { wide("hello"); }', None, ""),
        ('u32[] f() => "hello";', None, ""),
        ('void f(u8[] text := ("hi")) {}', None, ""),
        ('type V { public u8[] s; } void f(V v := V {s = "hi"}) {}', None, ""),
        ('enum E { S(u8[]) } void f(E e := E:S("hi")) {}', None, ""),
        ('u8![] f() => "hi";', "type.literal-mutability", '"hi"'),
        ('i16[] f() => "hi";', "type.literal-encoding", '"hi"'),
        ('u16[] f() => "\\x41";', "type.literal-encoding", '"'),
        ('u8[] f() => c"hi";', "type.mismatch", 'c"'),
        ('u8[] f(u8[2] a) => a;', "type.mismatch", "a;"),
        ('void first<type T>(T[] a) {} void f() { first("abc"); }', "type.mismatch", '"abc"'),
        ('void first<type T>(T[] a) {} void f() { first<u16>("abc"); }', None, ""),
        ('void pair<type T>(T[] text, T n) {} void f() { pair("abc", 1u16); }', None, ""),
        ("type Exit = i32; Exit main() => 0;", None, ""),
        ("type Exit = u8; Exit main() => 0;", "type.entry-result", "Exit main"),
        ("enum E { A } void f(E e) { match e { 0 {} }; }", "type.variant-pattern", "0 {}"),
        ("u8 f<type T>(T x) => match x { else => 1; };", "parse.match-only-else", "else"),
        ("void f(u8*? p) { u8* v = p else match { 0 {} }; }", "type.unwrap-match", "0 {}"),
        ("enum E { Ok(u8), else: Bad } void f(E e) { u8 v = e else { break true; }; }", "type.mismatch", "true"),
        ("enum E { Ok, else: Bad } u8 f(E e) => if (true) { e else { break 1; }; break 2; } else 0;",
         "type.unwrap-block-value", "break 1"),
        ("void f(u8*! p, i8! n, u8 k) { p += 1; p -= n; n <<= k; }", None, ""),
        ("void f(bool x, bool y) { x += y; }", "type.binary-operator", "x +="),
        ("void f(u8 x, u16 y) { x += y; }", "type.mismatch", "x +="),
        ("void f(u8 n) { n[0]; }", "type.index", "n[0]"),
        ("void f() { +true; }", "type.unary-operator", "+true"),
        ("void f(u8 n) { for auto x in n {} }", "type.iterable", "n {}"),
        ("u8 f() { for (; true; ) {} }", None, ""),
        ("u8 f() { for { if (false) break; } }", None, ""),
        ("type P {} enum E { A(P) } bool f(E a, E b) => a == b;", "type.comparison", "a =="),
        ("enum E { A(u8), B } bool f(E a, E b) => a == b;", None, ""),
        ("u8*? f(u8!* p) => p;", None, ""),
        ("u8!* f(u8* p) => p;", "type.mismatch", "p;"),
        ("u8*? f() => void;", None, ""),
        ("enum E { A, B(u8) } E f() => B(255); E g() => E:A;", None, ""),
        ("enum E { A, B(u8) } E f() => B(300);", "type.literal-range", "300"),
        ("enum E { A } E f(u8 A) => A;", "type.ambiguous-variant", "A;"),
        ("type T { public u8 n; } T f() => T { n = 300 };", "type.literal-range", "300"),
        ("u8 read<u8 N>() => N; u8 f(u8 x) => read<x>();", "type.comptime-value", "x>()"),
        ("type Buf<u8 N> {} void f(u8 x) { Buf<x> b {}; }", "type.comptime-value", "x> b"),
        ("type Ptr<u8* P> {} u8[2] data = [1, 2]; void f(usize i) { Ptr<&data[i]> p {}; }",
         "type.comptime-value", "&data[i]"),
        ("type Ptr<u8* P> {} u8 data = 3; u8* p = &data; void f() { Ptr<p> x {}; }",
         "type.comptime-value", "p> x"),
        ("type Key<u8 N> {} void f() { u8 n = 2; Key<n> k {}; u8* p = &n; }", None, ""),
        ("type Key<u8 N> {} void f() { u8 n = 2; u8* p = &n; Key<n> k {}; }",
         "type.comptime-value", "n> k"),
        ("type Pair { public u8 x; } type Key<Pair P> {} void f(u8 n) { Key<Pair {x = n}> k {}; }",
         "type.comptime-value", "Pair {x"),
        ("type Ptr<u8* P> {} type R { public u8 n; } R obj {n = 2}; R* p = &obj; void f() { Ptr<&p->n> k {}; }",
         "type.comptime-value", "&p->n"),
        ("type Key<Box<u8> P> {} type Box<type T> { public T v; } void f(u8 n) { Key<Box<u8> {v = n}> k {}; }",
         "type.comptime-value", "Box<u8> {v"),
        ("void f<usize N>(u8[N + 1] a) {}", None, ""),
        ("void f<usize N>(u8[N + 1] x) {} void g(u8[4] x) { f(x); }",
         "type.deduction-missing", "f(x)"),
        ("void f<usize N>(u8[N + 1] x) {} void g(u8[4] x) { f<2>(x); }",
         "type.mismatch", "x);"),
        ("void f<usize N>(u8[N + 1] x, u8[N] y) {} void g(u8[2] x, u8[2] y) { f(x, y); }",
         "type.mismatch", "x, y);"),
        ("u8[N + 1] f<usize N>() => [0; N + 1]; void g() { u8[2] x = f(); }",
         "type.deduction-missing", "f();"),
        ("u8[N + 1] f<usize N>() => [0; N + 1]; void g() { u8[2] x = f<2>(); }",
         "type.mismatch", "f<2>()"),
        ("void f<u8 N>(u8[N + 1] x) {} void g(u8[1] x) { f<255>(x); }",
         "type.integer-operation", "N + 1"),
        ("void f<usize N>(u8[N == 1] x) {} void g(u8[1] x) { f<1>(x); }",
         "type.array-length", "N == 1"),
        ("usize read(usize v) => v; void f<usize N>(u8[read(N)] x) {} void g(u8[1] x) { f<1>(x); }",
         "type.array-length", "read(N)"),
        ("type B<usize M> { public u8[M * 2] bytes; } void g() { B<2> b {bytes = [3, 4, 5]}; }",
         "type.initializer-count", "]};"),
        ("usize width<usize N>(u8[width<N + 1>([1])] a) => N; void g(u8[1] a) { width<1>(a); }",
         "type.array-length", "width<N + 1>"),
        ("u8 f() => 1; u8 unused = f();", "type.global-initializer", "f();"),
        ("bool f() => true; bool unused = false && f();", "type.global-initializer", "false"),
        ("u8 a = 1; u8 b = 2; bool same = &a == &b;", "type.address-constant", "&a"),
        ("u8 x = 1; usize location = &x as usize;", "type.address-constant", "&x"),
        ("u8 x = 1; u8* next = &x + 1;", "type.address-constant", "&x"),
        ("bool valid<u8[auto]... Pieces, type... Ts> = Pieces:len == 0 || Pieces:len == Ts:len + 1; "
         "void log<u8[auto]... Pieces, type... Ts>(Ts... args) if valid<...Pieces, ...Ts> {} "
         'void use() { log(); log("plain"); log(f"text"); log(f"a{1u32}b"); }', None, ""),
        ("usize count<type... Ts> = Ts:len; void check() if count<> == 0 {}", None, ""),
        ("usize count<type... Ts := u8; u16> = Ts:len; void check() if count<> == 2 {}", None, ""),
        ("usize count<type... Ts> = Ts:len; usize x = count;", "type.constant-arguments", "count;"),
        ("usize count<type... Ts, usize N> = Ts:len + N; usize x = count<u32>;",
         "type.constant-arguments", "count<u32>"),
        ("u8 k<u8 N> = N; u8 f() => k;", "type.constant-arguments", "k;"),
        ("u8 k<u8 N, u8 M> = N + M; u8 f() => k<1>;", "type.constant-arguments", "k<1>"),
        ("u8 k<u8 N> = k<N>; u8 f() => k<2>;", "type.constant-cycle", "k<2>"),
        ("u8 f() => 1; u8 k<u8 N> = f(); u8 value = k<1>;", "type.constant-initializer", "f();"),
        ("u8 f(u8 v) => v; u8 k<u8 N> = if (true) f(N) else 0;", "type.constant-initializer", "if (true)"),
        ("u8 x = 1; u8* alias<type T> = &x;", "type.constant-initializer", "&x"),
        ("void same<type T, usize N>(T[N] a, T[N] b) {} void f(u8[2] a, u8[3] b) { same(a, b); }",
         "type.deduction-conflict", "b);"),
        ("void same<usize N>(u8[N] a) {} void f(u8[2] a) { same<3>(a); }", "type.mismatch", "a);"),
        ("u8 f<u8 N>() => N; u8 g() => f<256>();", "type.literal-range", "256"),
        ("type Box<usize N> {} void f() { Box<N := 1, N := 2> b {}; }", "type.duplicate-argument", "N := 2"),
        ("type Box<type T> { Box<T> make(~T x) => {}; } void f() { Box:make(1u8); }", "type.private-field", "make(1u8)"),
    ]
    for number, (source, code, marker) in enumerate(cases, 1):
        yield task(check_case, executable, source, code, marker, label=f"check_cases[{number}]")


def check_case(executable: Path, source: str, code: str | None, marker: str) -> None:
    result = run(executable, "--emit", "types", "--literal-code", source)
    actual = [(c, d) for _, _, c, _, _, d in diagnostics(result)]
    expected = [] if code is None else [(source.index(marker) + 1, code)]
    check(actual == expected and result.returncode == int(code is not None),
          f"{source}: expected {expected}, got {result.stderr.decode()}")
    check(bool(records("types", result.stdout)), "type analysis produced no file record")


def check_audited_examples(executable: Path) -> None:
    root = ROOT
    cases: dict[str, list[tuple[str, str | None]]] = {
        "ownership/moving_and_voiding.aoo": [
            ("return ~logger;", "type.mismatch"), ("=> ~logger; // Error", "type.mismatch"),
            ("=> ~logger; // OK", None), ("consume(~b);", None),
        ],
        "expressions/indexing_and_slicing.aoo": [("part = a[window];", None)],
        "expressions/conversions.aoo": [("void!* ptr20", None)],
        "compile-time/comptime_parameters.aoo": [('first("abc");', "type.mismatch")],
        "lexical/string_and_character_literals.aoo": [
            ('takeText("hello");', None), ('takeWide("hello");', None), ('name = "AOO";', None),
            ('buffer = "abc";', "type.literal-mutability"), ('signed = "abc";', "type.literal-encoding"),
            ('view = bytes;', "type.mismatch"),
        ],
        "program/global_variables.aoo": [('motto = "less is more";', None)],
    }
    for fixture, markers in cases.items():
        path = root / "tests" / fixture
        lines = path.read_text(encoding="utf-8").splitlines()
        errors = diagnostics(run(executable, "--emit", "types", path, "--no-std", root / "tools/fixtures/std"))
        for marker, expected in markers:
            locations = [i for i, line in enumerate(lines, 1) if marker in line]
            check(len(locations) == 1, f"{fixture}: expected one source line containing {marker!r}")
            actual = [code for name, line, _, _, _, code in errors if Path(name) == path and line == locations[0]]
            check(actual == ([] if expected is None else [expected]), f"{fixture}:{locations[0]}: {actual}")


def check_lowering_inputs(executable: Path) -> None:
    source = """type Cell { public u8 n; public u8 get(self) => self.n; }
enum E { Some(u8), else: None }
u8*? promote(u8!* p) => p;
u64 read(Cell c) => c.get();
u8 viaPath(Cell c) => Cell:get(c);
u8 fallback(E e) { u8 x = e else 17; return x; }
u8 choose(E e) => match e { Some(n) { break n; } None => 0; };
u8 byte = #arith:wrapping(250u8 + 10);
u8 shifted = #arith:wrapping(1u8 << 9u8);
u64 high = 0x8000000000000000u64 >> 1u8;
u8* advance(u8* base, u16 offset) => base + offset;
enum Wide { First = 255, Next }
u16*~>void arrayIt(u16[4] a) => in a;
u16!*~>void sliceIt(u16![] s) => in s;
u32!*~>void rangeIt() => in (0u32..10);
"""
    result = run(executable, "--emit", "types", "--literal-code", source)
    check(not diagnostics(result), result.stderr.decode())
    file = cast(Dump, records("types", result.stdout)[0])
    spellings = [entry["spelling"] for entry in file["types"]]
    expressions = {source[e["begin"]:e["end"]]: e for e in file["expressions"]}
    wide = next(t for t in file["types"] if t["spelling"] == "Wide")
    check("tagType" in wide and spellings[wide["tagType"]] == "u16"
          and [d["value"] for d in wide.get("discriminants", [])] == ["255", "256"], "wrong inferred enum tag")
    for source_expr, wanted in [("in a", "u16*~>void"), ("in s", "u16!*~>void"), ("in (0u32..10)", "u32!*~>void")]:
        check(spellings[expressions[source_expr]["type"]] == wanted, f"wrong iterator type for {source_expr}")
    place = expressions["self.n"]
    call = expressions["c.get()"]
    check(place.get("category") == "place" and "target" in place, "field storage lost its declaration")
    check(call.get("category") == "prvalue" and call.get("receiver") == "self"
          and call.get("target") == expressions["Cell:get(c)"].get("target") and "target" in call,
          "the two spellings of a method call must select the same declaration")
    check([spellings[x["target"]] for x in call.get("conversions", [])] == ["u64"], "missing return widening")
    check([(x["kind"], spellings[x["target"]]) for x in expressions["p"].get("conversions", [])]
          == [("removeMutability", "u8*"), ("nullable", "u8*?")], "lost a pointer conversion")
    check([spellings[x["target"]] for x in expressions["offset"].get("conversions", [])] == ["usize"],
          "missing pointer offset conversion")
    check(expressions["0x8000000000000000u64 >> 1u8"].get("constantBits") == "0x4000000000000000",
          "unsigned right shift propagated the sign bit")
    match_expr = next(e for text, e in expressions.items() if text.startswith("match e"))
    patterns = match_expr.get("patterns", [])
    check([p["arm"] for p in patterns] == [0, 1] and "binding" in patterns[0]
          and spellings[patterns[0]["binding"]["type"]] == "u8", "missing match binding")
    check("variant" in patterns[1] and expressions["e else 17"].get("failures") == [patterns[1]["variant"]],
          "wrong failure variant")
    check(any(s.get("target", {}).get("index") == file["expressions"].index(match_expr)
              for s in file["statements"]), "missing value break target")
    check(expressions["#arith:wrapping(250u8 + 10)"].get("constantBits") == "0x4"
          and expressions["#arith:wrapping(1u8 << 9u8)"].get("constantBits") == "0x2", "wrong wrapping result")


def check_containers(executable: Path) -> None:
    source = """import std:{container:Array, text:String};
type Unique { public u8 n; dup = void; }
void check(Array<Unique>! a, Unique[] items, String text, Array<u8> bytes) {
    a.clone();
    a.append(items);
    dup a;
    dup text;
    bytes[0] = 1;
    u16[1] wide = [1];
    bool same = text == wide;
}
void frozen(Array<Unique> values) { values[0].n = 1; }"""
    result = run(executable, "--emit", "mir", "--literal-code", source, shipped_std=True)
    actual = sorted((line, code) for _, line, _, _, _, code in diagnostics(result))
    check(actual == [(4, "type.declaration-condition"), (5, "type.declaration-condition"),
                     (6, "own.disabled-dup"), (7, "own.disabled-dup"), (8, "own.immutable"),
                     (10, "type.declaration-condition"), (12, "own.immutable")], result.stderr.decode())
    empty = "import std:container:Array; type Empty {} void f() { auto a = Array<Empty>:new(); }"
    result = run(executable, "--emit", "types", "--literal-code", empty, shipped_std=True)
    check({row[-1] for row in diagnostics(result)} == {"type.pointer-size"}, result.stderr.decode())

    frozen = """import std:{container:Array, text:String};
type Entry { public i32 n; }
trait Up { i32 n; void up(self!); i32 read(self); }
trait Up in Entry {
    void up(self!) { self.n++; }
    i32 read(self) => self.n;
}
void frozen(Array<Entry> a, String s, u16[1] wide) {
    (Up in a[0]).up();
    (Up in a[0]).n = 1;
    (Up in a[0]).read();
    bool reverse = wide == s;
}"""
    result = run(executable, "--emit", "mir", "--literal-code", frozen, shipped_std=True)
    actual = sorted((line, code) for _, line, _, _, _, code in diagnostics(result))
    check(actual == [(9, "own.immutable"), (10, "own.immutable"), (12, "type.declaration-condition")], result.stderr.decode())


def check_variant_context(executable: Path) -> None:
    source = """import std:container:Array;
enum Tok { value(i32), last, removed }
enum Maybe<type T> { Some(T), None }
type Cell<type T> {
    public T item;
    public T take(self, T input) => dup input;
    public T bad(self) => removed;
    public void write(self!) { self.item = last; }
}
trait Missing<type T> {
    T get(self) => value(1);
}
type Holder { trait Missing<Tok> {} }
T pick<type T>(T a, T b) => dup a;
T bad<type T>(T input) {
    T a = value(3);
    T! b = last;
    b = removed;
    Cell<T>! x = {item = last};
    x.item = value(3);
    x.take(removed);
    pick<T>(last, input);
    pick(input, last);
    Array<T>! v = Array<T>:new();
    v.push(value(1));
    v[0] = removed;
    T[1]! r = [last];
    r[0] = value(1);
    Maybe<T> inner = Some(last);
    return if (true) last else input;
}
void test(Cell<Tok>! c, Holder h) {
    bad(Tok:last);
    c.bad();
    c.write();
    h.get();
}"""
    result = run(executable, "--emit", "types", "--literal-code", source, shipped_std=True)
    actual = sorted((line, code) for _, line, _, _, _, code in diagnostics(result))
    unknown = [7, 8, 11, *range(16, 24), *range(25, 31)]
    check(actual == [(line, "type.unknown-name") for line in unknown], result.stderr.decode())


def binding_pattern_checks(executable: Path) -> Iterator[tuple[str, Callable[[], None]]]:
    def expect(source: str, lines: list[int], code: str = "type.unknown-name") -> None:
        result = run(executable, "--emit", "types", "--literal-code", source, shipped_std=True)
        actual = sorted((line, diagnostic) for _, line, _, _, _, diagnostic in diagnostics(result))
        check(actual == [(line, code) for line in lines], result.stderr.decode())

    yield task(expect, """enum Tok { value(i32), last, other }
enum Maybe<type T> { Some(T), None }
enum Result<type T> { Ok(T), else: Fail }
void check<type T>(~Maybe<T>! m, T!*? p, ~Result<T> r, ~Result<T> u, T[2]! s) {
    if T == Tok {
        match m! { Some(x) { x = last; } None {} };
        if (auto q = p) { *q = last; }
        auto ptr = p else return;
        *ptr = last;
        T v = r else last;
        T w = u else { break dup last; };
        for auto! x in s! { x = dup last; }
        auto! [a, b] = dup s;
        a = dup last;
        auto f = [] void (T! z) { z = dup last; };
        auto g = [] T (T z) => dup z;
        g(last);
        auto! h = [T! c = dup last] void () {};
        auto! inferred = Maybe:Some(dup s[0]);
        match inferred! { Some(x) { x = last; } None {} };
        auto edit = [] void (~T! z) { z = last; };
    }
}
void instantiate(Maybe<Tok> m, Tok!*? p, Result<Tok> r, Tok[2]! s) { check<Tok>(dup m, p, dup r, dup r, s!); }""",
               [6, 7, 9, 10, 11, 12, 14, 15, 17, 18, 20, 21], label="binding_patterns generic bindings")

    yield task(expect, """enum Tok { value(i32), last, other }
void probe<type T>(T(T) f, []T(T) g, T seed) {
    if T == Tok {
        f(last);
        g(last);
        auto! a = f(seed);
        auto! b = g(seed);
        a = last;
        b = last;
        auto! c = [T! x = dup seed] void () { x = last; };
        T(T) h = dup f;
        h(last);
        auto! d = h(seed);
        d = last;
    }
}
void check(Tok(Tok) f, []Tok(Tok) g, Tok seed) { probe<Tok>(f, g, seed); }""",
               [4, 5, 8, 9, 10, 12, 14], label="binding_patterns callable signatures")

    yield task(expect, """enum Tok { value(i32), last, other }
void unknown<type F>(F fn) {
    fn(last);
    auto! v = fn(Tok:last);
    v = last;
}
void check([]Tok(Tok) f) { unknown(f); }""", [3, 5], label="binding_patterns dependent callable")

    yield task(expect, """enum Tok { value(i32), last }
type Box<type T> {
    public T x;
    T op-(self) => dup self.x;
    T op+(self, i32 rhs) => dup self.x;
    T op+(i32 lhs, self) => dup self.x;
}
void mainCase<type T>(Box<T> b) {
    if T == Tok {
        auto! x = -b;
        x = last;
        auto! y = b + 1i32;
        y = last;
        auto! z = 1i32 + b;
        z = last;
        auto! q = Box<T>:op-(b);
        q = last;
        auto! r = Box<Tok>:op+(1i32, b);
        r = last;
    }
}
void test(Box<Tok> b) { mainCase<Tok>(b); }""", [11, 13, 15, 17], label="binding_patterns operator results")

    yield task(expect, """enum Tok { value(i32), last }
type Util { V op+<type V>(self, V other) => dup other; }
void probe<type T>(Util u, T seed) {
    if T == Tok {
        auto! x = u + seed;
        x = last;
        auto! y = Util:op+(u, seed);
        y = last;
        auto! z = Util:op+<Tok>(u, seed);
        z = last;
        auto! v = Util:op+<T>(u, seed);
        v = last;
    }
}
void test(Util u, Tok t) { probe(u,t); }""", [6, 8, 12], label="binding_patterns generic operator results")

    yield task(expect, """enum Tok { value(i32), End }
void take(~Tok t) {}
void f(Tok End) {
    take(End);
    take((End));
    Tok t = End;
}""", [4, 5, 6], "type.ambiguous-variant", label="binding_patterns ambiguous variant")


def check_redundant_casts(executable: Path) -> None:
    code = '''
type Id<type T> = T;
T identity<type T>(T value) => value;
type Cell<type T> {
public:
    T value;
    void test(self) {
        u16 a = self.value as u16;
        T b = self.value as T; // redundant
    }
}
void convert<type T, type U>(T value, U other, u16 n) {
    u16 a = value as u16;
    T b = value as T; // redundant
    T c = n as T;
    u16 d = n as u16; // redundant
    T e = other as T;
    Id<T> f = value as Id<T>; // redundant
    u16 g = value as Id<u16>;
    auto saved = value;
    T h = saved as T; // redundant
    u16 i = saved as u16;
    T j = identity(value) as T; // redundant
    u16 k = identity(value) as u16;
    T l = identity(n) as T;
    u16 m = identity(n) as u16; // redundant
    T o = value as auto; // redundant
    u16 p = value as auto;
    T q = value as type(value); // redundant
    u16 r = value as type(n);
    T s = (if (true) value else value) as T; // redundant
    u16 t = (if (true) value else value) as u16;
    auto sum = value + value;
    u16 u = sum as u16;
    T v = (value + value) as T;
    u16 w = (n + n) as u16; // redundant
    u16 literal = 1 as u16;
}
void negation<type T>(T x, i32 n) {
    i32 a = (-x) as i32;
    i32 b = (-n) as i32; // redundant
}
void lengths<usize N, usize M>(u8[N] value) {
    u8[3] a = value as u8[3];
    u8[M] b = value as u8[M];
    u8[N] c = value as u8[N]; // redundant
}
void pointers<type T>(T!* p) {
    T* a = p as T*;
    T!* b = p as T!*; // redundant
}
type Concrete {
public:
    u16 value;
    u16 get(self) => self.value;
    u16 op+(self, u16 n) => n;
}
void inferred_member<type T>(T value, u16 n) {
    u16 field = value.value as u16;
    u16 method = value.get() as u16;
    u16 arithmetic = (value + n) as u16;
}
void slice_ptr<type T>(T[] source) {
    auto p = source.ptr();
    void* erased = p as void*;
    T* same = p as T*; // redundant
}
void test(u16 n, i32 signed, u8[3] bytes, void* ptr, Cell<u16> c, Concrete d, void[] slice) {
    convert<u16, u16>(n, n, n);
    negation(signed, signed);
    lengths<3, 3>(bytes);
    pointers<void>(ptr);
    c.test();
    inferred_member(d, n);
    slice_ptr(slice);
}
'''
    result = run(executable, "--no-std", "--literal-code", code, "--emit", "types")
    check(result.returncode == 0, result.stderr.decode())
    expected = [row for row, line in enumerate(code.splitlines(), 1) if line.endswith("// redundant")]
    actual = [int(match[2]) for match, _ in diagnostic_messages(result)
              if match[6] == "warning" and match[7] == "type.redundant-cast"]
    check(sorted(actual) == expected, f"Expected redundant casts on {expected!r}, got {actual!r}: {result.stderr.decode()}")

    calls = "import std:memory:free; void check(void* p, u16!* q) { free<void>(p); free<u16>(q); }"
    result = run(executable, "--literal-code", calls, "--emit", "types", shipped_std=True)
    check(result.returncode == 0 and "type.redundant-cast" not in result.stderr.decode(), result.stderr.decode())


def check_control_flow(executable: Path) -> None:
    never, dead = "flow.never-returns", "flow.unreachable"

    def verify(source: str, *warnings: str) -> None:
        output = run(executable, "--emit", "types", "--literal-code", source)
        actual = [(m[6], m[7]) for m, _ in diagnostic_messages(output)]
        check(output.returncode == 0 and actual == [("warning", w) for w in warnings], output.stderr.decode() or source)

    stop = "^ stop() { for {} } "
    verify("i32 a() { for {} }", never)
    verify("void a() { for (; true; ) {} }", never)
    verify("type C { public u8 a(self) { for {} } }", never)
    verify("i32 main() { for {} }")
    verify("i32 a(bool b) { if b { return 1; } else for {} }")
    verify("void a(bool b) { if b { for {} } }")
    verify("void a(bool b) { for { if b { break; } } }")
    verify("void a(u8*? p) { u8* q = p else return; for {} }")
    verify("void a() { auto fn = []u8() { return 1; }; for {} }", never)
    verify("i32 a() { if 1 == 3 { return 1; } else for {} }", never, dead)
    verify("i32 a() { if false { missing(); } else if true { return 1; } else { missing(); } }", dead, dead)
    verify("u8 a() => if (true) 1 else missing();", dead)
    verify("i32 a() { for { if false { break; } } }", never, dead)
    verify(stop + "void a() { stop(); }", never)
    verify(stop + "i32 a() => stop();", never)
    verify(stop + "i32 a() { return stop(); }", never)
    verify(stop + "i32 a(bool b) => if (b) stop() else 1;")
    for calls in ("", "g(1u8);", "g(1u16);", "g(1u8); g(1u16);"):
        caller = f" void use() {{ {calls} }}"
        verify("u8 g<type T>(T x) { for (; T == u8; ) {} return 2; }" + caller)
        verify("void g<type T>(T x) { for { if T == u8 { break; } } return; }" + caller)
        verify("u8 g<type T>(T x) { for { for { break; } } }" + caller, never)
        verify("u8 g<type T>(T x) { 'outer: for { for { break 'outer; } } return 1; }" + caller)
        verify("u8 g<type T>(T x) { if T == u8 { for {} } else for {} }" + caller, never)
        verify("u8 g<type T>(T x) { if 1 == 3 { return 1; } else for {} }" + caller, dead, never)
        verify("u8 g<type T>(T x) { if T == u8 { return 1; } else for {} }" + caller)
        verify(stop + "void g<type T>(T x) { stop(); }" + caller, never)