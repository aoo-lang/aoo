"""Shared compiler and language server inputs for instantiation limits."""

DEPTH = "type.instantiation-depth"
COUNT = "type.instantiation-count"
COUNTER = "u64 count<u64 N> = if (N == 0) 0 else 1 + count<N - 1>; "
PAIR = "type Pair<type A, type B> {} void f<type T>() { f<Pair<T, T>>(); } void g() { f<u8>(); }"
FUNCTION = "void f<type T>() { f<T*>(); } void g() { f<u8>(); }"
RECORD = "type B<type T> { public B<T*>* up; } void use(B<u8>* b) {}"
BRANCH = "void f<type T>() { f<T*>(); f<T*[1]>(); } void g() { f<u8>(); }"
BRANCH_TYPE = "type B<type T> { public B<T*>* up; public B<T*[1]>* down; } void use(B<u8>* b) {}"
INFINITE = "u64 count<u64 N> = 1 + count<N + 1>; u64 x = count<1>;"


def evaluations(depth: int) -> dict[str, str]:
    conditions: list[str] = []
    arrays: list[str] = []
    fields: list[str] = []
    for i in range(depth):
        end = i + 1 == depth
        prefix = f"type G{i}<usize N>"
        child = f"G{i + 1}<N>"
        condition = "N == 1" if end else f"{child}:type:size == 1"
        length = "N + 0" if end else f"{child}:type:size + N - N"
        initial = "N" if end else f"{child} {{}}.x"
        conditions.append(f"{prefix} if {condition} {{ public u8 x; }}")
        arrays.append(f"{prefix} {{ public u8[{length}] arr; }}")
        fields.append(f"{prefix} {{ public usize x = {initial}; }}")
    use = "void use(G0<1> g) {}"
    return {
        "constant": COUNTER + f"u64 x = count<{depth - 1}>;",
        "condition": "\n".join([*conditions, use]),
        "array": "\n".join([*arrays, use]),
        "field": "\n".join([*fields, use]),
    }


def addressed_global_guards(depth: int) -> str:
    # Taking an immutable global's address does not make the preceding
    # branch runtime-dependent, even across a chain longer than the limit.
    guards = [f"u8 a{i} = 1;" for i in range(depth + 1)]
    guards.append("void test() { if a0 == 1 {} }")
    guards.extend(f"void expose{i}() {{ if a{i + 1} == 0 {{ auto p = &a{i}; }} }}" for i in range(depth))
    return "\n".join(guards)


def limited_cases() -> dict[str, str]:
    return {
        **evaluations(4),
        "function": "void f<usize N>() { if N > 0 { f<N - 1>(); } } void run() { f<3>(); }",
        "type": ("type S<type A, type B, type C, type D> { public S<B, C, D, D>* up; } "
                 "void use(S<u8, u16, u32, u64> x) {}"),
    }


def stress_cases() -> list[tuple[str, int, str]]:
    return [(BRANCH, 256, COUNT), (BRANCH_TYPE, 256, COUNT), (PAIR, 256, DEPTH),
            (INFINITE, 1_000_000, DEPTH), (FUNCTION, 1_000_000, COUNT), (RECORD, 1_000_000, COUNT)]