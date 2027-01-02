# Types

This chapter defines the types of AOO, how type expressions are written, and how values of each type are laid out in memory.

## Primitive types

The primitive types are built into the language, and their names are built-in names ([Built-in names](lexical.md#built-in-names)):

| Type | Size in bytes | Values |
|---|---|---|
| `bool` | 1 | `true` and `false` |
| `u8`, `u16`, `u32`, `u64` | 1, 2, 4, 8 | Unsigned integers |
| `i8`, `i16`, `i32`, `i64` | 1, 2, 4, 8 | Signed integers in two's complement |
| `usize`, `isize` | The size of an address | Unsigned and signed integers in two's complement |
| `f32`, `f64` | 4, 8 | IEEE 754 binary32 and binary64 floating-point numbers |
| `void` | 0 | A single value that holds nothing |

The integer types are the unsigned and signed types above, from `u8` to `isize`. The integer types, `f32` and `f64` are the primitive numeric types. `bool` isn't a numeric type ([`as`](expressions.md#as)). Every primitive type is a type of its own, also when two of them have the same size and the same values: `usize == u64` is `false` on every target, a `u64` isn't converted to a `usize` implicitly, except as an offset in [pointer arithmetic](#pointer-arithmetic), and a trait can be implemented separately for both ([Type identity](#type-identity), [Implicit conversions](expressions.md#implicit-conversions)).

`usize` and `isize` are as wide as an address on the target platform, and they're also used for sizes, lengths and indexes. There is no separate integer type for addresses: a pointer converts to `usize` and back ([`as`](expressions.md#as)).

A `bool` is one byte. The compiler always stores `false` as `0` and `true` as `1`, and it reads a byte with any other value as `true`, so a byte that is not `0`, for example one reached through a pointer conversion, is never undefined behavior. Operations on `bool` values work on their truth, not on their bytes: two `bool` values that are both `true` are equal.

There is no character type. A character literal is an integer of the type of a code unit ([Character literals](lexical.md#character-literals)).

The alignment of a primitive type depends on the target platform ([Layout](#layout)). `void` holds nothing. Its only value is written `void` ([The value of `void`](#the-value-of-void)).

### Floating-point constants and bit conversions

The floating-point types have two built-in constants, a static function `fromBits` and a method `toBits` with a `self` receiver. The integer type for the bits is `u32` for `f32` and `u64` for `f64`.

| Member | `f32` | `f64` |
|---|---|---|
| `inf` | Positive infinity, bits `0x7f800000` | Positive infinity, bits `0x7ff0000000000000` |
| `nan` | Quiet NaN, bits `0x7fc00000` | Quiet NaN, bits `0x7ff8000000000000` |
| `fromBits` | `f32 fromBits(u32 bits)` | `f64 fromBits(u64 bits)` |
| `toBits` | `u32 toBits(self)` | `u64 toBits(self)` |

`fromBits` takes the bits of the unsigned integer as the IEEE 754 encoding of the result, with the sign in the most significant bit. `toBits` does the inverse. Both preserve every bit, including the sign of zero and the sign, quiet bit and payload of a NaN. Every bit pattern is valid. For example, `f32:fromBits(0x3f800000)` is `1.0f32`, while `0x3f800000 as f32` converts the integer numerically ([`as`](expressions.md#as)).

```aoo
f32 lower = -f32:inf;
u64 sign = (-0.0f64).toBits(); // 0x8000000000000000
u32 bits = f32:fromBits(0x7fc00001).toBits(); // 0x7fc00001
```

These constants and conversions can be used in [compile-time known expressions](compile-time.md#compile-time-known-expressions).

### The value of `void`

An expression of type `void` is a `void` expression, such as a call of a function returning `void`. Where the expected type is `void` ([Expected type](expressions.md#expected-type)), `void` itself can be written as a value and is a `void` expression that does nothing. This is mainly useful for an argument whose parameter type became `void` through a comptime parameter ([`void` through comptime parameters](#void-through-comptime-parameters)), as in `seen.insert(7, void)` for a `Map<u32, void> seen`. Where a nullable pointer or a nullable closure value is expected, `void` is the null value instead ([Nullable pointers](#nullable-pointers), [Nullable closure types](#nullable-closure-types)).

Using `void` as a value anywhere else is a compile error, as in `auto x = void;`. Whether `void` is a type or a value never depends on anything but its position: a comptime argument is a type or a value according to its parameter ([Comptime parameters](compile-time.md#comptime-parameters)), an operand of `==` or `!=` is a type if the other operand is a type and null otherwise, so `v == void` for a `v` of type `void` is a compile error, and in place of a name in a pattern, a destructuring or a loop, `void` only says that nothing is bound ([Payload bindings](statements.md#payload-bindings), [Destructuring](statements.md#destructuring), [Loops](statements.md#loops)).

### `void` through comptime parameters

Writing a type that is always `void` as the type of a variable, a field, a parameter, an array element or a payload ([Payloads](#payloads)) is a compile error, because such a declaration would hold nothing. A type is always `void` if it's `void` whatever the comptime parameters of the enclosing declarations are, after each type alias in it is replaced with its original type ([Type aliases](#type-aliases)) and each `type(expr)` with the type of `expr` ([Type expressions](#type-expressions)). The parameters of an alias aren't parameters of an enclosing declaration, because each use of the alias gives their arguments:

```aoo
type Same<type T> = T;
type Always<type T> = void;

void finish() {}

void store<type T>(~T value) {
    T a = value; // OK: `T` isn't always `void`.
    Same<T> b = a; // OK: The same type as `T`.
    Same<void> c = finish(); // Error: `Same<void>` is always `void`.
    Always<T> d = finish(); // Error: `Always<T>` is `void` whatever `T` is.
}
```

A type that isn't always `void` can become `void` through a comptime parameter of an enclosing declaration, as `T` in `Slot<void>` for a type `Slot<type T>` with a field `T value`. This is allowed, so that generic code works for `void` without a specialization:

1. A variable, field, parameter or array element of type `void` has size `0` and holds nothing, and so does an array of them, such as `T[4]` for a `void` `T`.
2. It's initialized or assigned with a `void` expression, such as a call of a function returning `void` or `void` itself ([The value of `void`](#the-value-of-void)), and reading it is a `void` expression, so `T v = make();` and `use(v)` work whatever `T` is. A field of type `void` can be left out of a value construction, as if it had a default value ([Value construction](expressions.md#value-construction)).
3. A parameter of type `void` stays in the parameter list, so a call passes the same number of arguments whatever `T` is, and its argument is a `void` expression.
4. A function returning `void` can return such a value with `return expr;` or an expression body ([`return`](statements.md#return)), so `T get(self) => self.value;` works for a `void` `T`.
5. Dereferencing a pointer `T*` for such a `T` gives a place of type `void`, which is read, assigned and destroyed like the variables above without accessing any memory, so `T load<type T>(T* p) => *p;` works for `void`. Pointer arithmetic, indexing and slicing on it are still compile errors, because its pointee has size `0` ([Pointer arithmetic](#pointer-arithmetic)).

## Type expressions

`type(expr)` evaluates to the static type of `expr` and is itself a type expression, usable in declaration position, in comptime arguments, or anywhere a type name is. The inner expression is consumed by the type checker and never evaluated at runtime. The static type doesn't carry a `!` at its outermost level, because that `!` only says whether the place can be modified ([Postfix type constructs](#postfix-type-constructs)): for `u8! x`, `type(x)` is `u8`, so `type(x)! y` declares a mutable `u8`. A `?` at the outermost level is part of the type and is kept: for `u8*? p`, `type(p)` is `u8*?`.

Inside a value expression, a type expression can be written as an operand of `==` and `!=` ([Type identity](#type-identity)), as an operand of a trait query ([Trait queries](traits.md#trait-queries)), as a comptime argument, as the target type of `as` ([`as`](expressions.md#as)) and as an argument of a compiler identifier that takes types, such as `#error` ([Compiler identifiers](compiler-identifiers.md)). Elsewhere a type is only named as a part of another construct, such as a value construction `Type {...}`, an enum variant construction `Enum:Variant` or a path like `T:type:size` or `Counter:bump`, so `auto p = u8*;` is a compile error.

### Postfix type constructs

A postfix type construct is a type-expression construct that takes the type expression immediately to its left as its operand and constructs or qualifies another type. A postfix type construct can consist of multiple tokens and can contain type or value operands; it is not required to be one token.

The currently defined postfix type constructs are:

1. `*`, which constructs a pointer type ([Pointer types](#pointer-types)).
2. `?`, which adds nullability to a pointer type or to a closure type without captures ([Nullable pointers](#nullable-pointers), [Nullable closure types](#nullable-closure-types)).
3. `!`, which adds mutability ([Mutability](ownership.md#mutability)).
4. `[]`, which constructs a slice type ([Slices](#slices)).
5. `[N]`, where `N` is a compile-time known unsigned integer expression ([Compile-time known expressions](compile-time.md#compile-time-known-expressions)), which constructs an array type ([Arrays](#arrays)).
6. `(ParamType1, ParamType2, ...)`, which constructs a function type whose return type is the left operand and whose parameter types are the types inside the parentheses ([Callable types](#callable-types)). The parameter list can be empty.

They fall into two kinds:

1. Type attributes: `!` and `?`. They don't change the representation of a value, only the operations allowed on it. Converting between types that differ only in type attributes, such as `T!*` to `T*`, `T*` to `T*?` or `p??`, doesn't void the source, except for an array whose elements don't have implicit `dup` ([Changing type attributes](expressions.md#changing-type-attributes), [Nullable pointers](#nullable-pointers)).
2. Type constructors: `*`, `[]`, `[N]` and function types. They construct a type with a different representation and different operations. Converting to a type with a different base type or different type constructors is a type conversion, which is written with `as` and voids the source ([Conversions](expressions.md#conversions)), such as `T*` to `void*` or a pointer to `usize`.

For a multi-token postfix type construct, the first token is its introducer. The introducer is `[` for both `[]` and `[N]`, and `(` for a function type. Whether a bracket construct is a slice or an array is determined by whether a value expression remains between `[` and `]` after trivia is discarded.

No trivia is allowed between the last token of the left operand and the introducer of a postfix type construct. Trivia inside a multi-token postfix type construct follows the ordinary trivia rules ([Trivia](lexical.md#trivia)), so it doesn't affect whether the construct is considered to be attached to the left operand. For example, `Type [N]` is invalid because of the trivia ` ` between `Type` and `[`, but `Type[N]` and `Type[ N ]` are valid; `Type *` in `Type * value` is invalid (the whole expression would be parsed as a multiplication expression) because of the trivia ` ` in `Type *`, but `Type* value` and `Type*value` are valid and equivalent.

Postfix type constructs have higher precedence than every non-postfix type-expression construct and associate from left to right. The result of each construct is the left operand of the next one. Applying a construct to a type for which it is not defined is a compile error. So is applying one to `auto`, except for the `!` of a mutable variable ([Variable declarations](statements.md#variable-declarations)).

### Closure type construct

A closure type `[CaptureType1, CaptureType2, ...]ReturnType(ParamType1, ParamType2, ...)` ([Closure types](#closure-types)) is read as a whole before the postfix type constructs after it apply. A `[` at the start of a type expression can only begin its capture list, because the brackets of slices and arrays are postfix type constructs. The capture list is followed by the return type and then by the parameter list, which is the first function type introducer after the return type. So the return type can have any postfix type constructs except a function type, as in `[u64]u8*(u64)`, whose return type is `u8*`. A return type that is a function type is written in grouping parentheses, as in `[u64](u64(u64))(u64)` ([Grouping and disambiguation](#grouping-and-disambiguation)), and a return type that begins with `[` is a closure type of its own, as in `[u64][u8]u8(u8)(u64)`, whose return type is `[u8]u8(u8)`.

The closure type is the left operand of the postfix type constructs after its parameter list. So `[u64]u64(u64)*` is a pointer to a closure value, `[u64]u64(u64)[3]` is an array of three closure values, `[u64!]u64()!` is a mutable closure type, and `[u64]u64(u64)(u64)` is a function type whose return type is the closure type `[u64]u64(u64)`.

Trivia is allowed inside the brackets and between `]` and the return type, so `[ u64! ] u64(u64)` is valid. The parameter list follows the rule of postfix type constructs and must be directly adjacent to the return type, so `[u64] u64 (u64)` is invalid. Its parameters are written as defined in [Parameter lists of callable types](#parameter-lists-of-callable-types).

### Grouping and disambiguation

A `(` at the start of a type expression begins grouping parentheses, `(TypeExpression)`, which make the type expression inside a single operand of the constructs around it. For example, `(u32~>void)*` is a pointer to an iterator ([Iterator types](#iterator-types)), and `[u64](u64(u64))(u64)` is a closure type whose return type is the function type `u64(u64)`. The parentheses can also hold an intersection of traits if a `*` follows them, as in `(Draw & Click)*` or `(Draw & Click)!*` ([Trait pointers](traits.md#trait-pointers)). A `(` directly adjacent to the end of a type is the introducer of a function type instead.

At a position where both a declaration and an expression can begin, such as the start of a statement, tokens beginning with `[`, `(`, `..` or `..=` are parsed as a type expression if they form a complete type expression followed by a declaration name, and as an expression otherwise ([Range types](#range-types)). A lambda expression always has a body, `{` or `=>`, after its parameter list, while a closure type in a declaration is followed by the declaration name, so `[u64]u64(u64) f = g;` is a declaration and `([] u64 () => 1)();` is an expression statement.

## Type identity

Types, traits and enums can be compared using `==` and `!=`. Both operands must be concrete ([Comptime parameters](compile-time.md#comptime-parameters)). The equal comparison is `true` if one of the following conditions is met, and `false` otherwise:

1. Both are the same type or trait.
2. Both are instantiations of the same parametric declaration, and the arguments for each of its comptime parameters are the same type, trait or compile time value, where whether type and trait are the same is determined recursively with the same rules, and whether two compile time values are the same is defined by the type of the parameter ([Comptime parameters](compile-time.md#comptime-parameters)).
3. Both are unions, or both are intersections, with the same members, as defined in [Unions and intersections](traits.md#unions-and-intersections).

A declaration is identified by the declaration itself, not by its name or its parameters. Types declared with the same name in different modules, and private ones in different files of a module, are different declarations ([Declaration blocks](#declaration-blocks)), so if the modules `a` and `b` each declare `Box<type T>`, `a:Box<u8> == b:Box<u8>` is `false`. A type alias is the same type as its original type, so `originalType == aliasName` is `true` ([Type aliases](#type-aliases)).

Comparing a parametric type or trait that still needs comptime arguments is a compile error, because two of them can stand for the same types and still give different types for the same arguments. For `type Swap<type A, type B> = Map<B, A>;`, every `Map<X, Y>` is a `Swap<Y, X>`, but `Swap<u8, u16>` isn't `Map<u8, u16>`, so neither answer to `Swap == Map` would be right. Whether a type is an instantiation of a parametric type is asked with `in`, as in `Map in T` ([Requirements](traits.md#requirements)).

```aoo
type Map<type K, type V> {...}
type NumTo<type V> = Map<u16, V>;

void compare<type T>() {
    bool a = NumTo<u8> == Map<u16, u8>; // OK: `true`.
    bool b = NumTo == Map; // Error: Both operands still need comptime arguments.
    bool c = T == Map; // Error: `Map` still needs its comptime arguments. Write `Map in T`.
    bool d = Map in T; // OK
}
```

## Type aliases

A type alias is declared with the syntax `type AliasName = ExistingType;`, where `ExistingType` is a type expression or the name of a parametric type, as in `type Both = Tuple;`, or selects one of several types ([Selecting the type of an alias](#selecting-the-type-of-an-alias)). An alias of a parametric type is used with its comptime arguments like the type itself, as in `Both<u8, u16>`.

An alias is not a new type. It's another name for the original type, so they can be used in place of each other without any conversion ([Type identity](#type-identity)).

An alias can declare comptime parameters, written after its name like those of a type, as in `type Pair<type T> = Tuple<T, T>;` ([Comptime parameters](compile-time.md#comptime-parameters)). It's used with comptime arguments, and `Pair<u8>` is the same type as `Tuple<u8, u8>`. Deduction sees through it, matching the original type with its parameters replaced ([Comptime argument deduction](compile-time.md#comptime-argument-deduction)).

An alias can give some of the arguments of a parametric type and leave the others to its own parameters, in any position, as in `type NumTo<type V> = Map<u16, V>;`. `NumTo` is then a parametric type like `Map`, and it can be used wherever a parametric type can: with its comptime arguments, as the original type of another alias, to call a static member function or to construct a variant with deduced arguments ([Deducing the parameters of a type](compile-time.md#deducing-the-parameters-of-a-type)), as the type that an implementation covers ([Trait implementations](traits.md#trait-implementations)), and as a requirement ([Requirements](traits.md#requirements)). The same goes for enums and, with a trait alias, for traits ([Trait aliases](traits.md#trait-aliases)).

A type alias can be declared at the top level of a file or as a statement in a block, such as a function body. A top-level alias is visible in its file, and with `public` or `export` it can also be used outside it, like the other top-level declarations ([Visibility of top-level declarations](program.md#visibility-of-top-level-declarations)). An alias can't stand for a type that is written with the alias itself, directly or through other aliases, because replacing it would never end. So `type A = B*;` together with `type B = A*;` is a compile error that reports the cycle, even though a pointer has a known size. A recursive structure is declared with a named type instead, as in `type Node { Link next; }` with `type Link = Node*?;`. The same goes for trait aliases ([Trait aliases](traits.md#trait-aliases)).

An alias declared in a block is visible from the end of its declaration statement to the end of that block, like a local variable. Its original type can use the comptime parameters of the enclosing declarations, like a local parametric constant ([Parametric constants](compile-time.md#parametric-constants)). An alias can't be declared in the body of a type or a trait.

### Selecting the type of an alias

The type of an alias can be selected at compile time with an `if` or a `match`, which is written directly after the `=`:

```aoo
type Bits<usize N> = if (N > 32) u64 else if (N > 16) u32 else if (N > 8) u16 else u8;

type Word<usize Align> = match Align {
    1 => u8;
    2 => u16;
    4 => u32;
    8 => u64;
    else => #error("Invalid alignment: ", Align); // Error for `Word<3>`. It does nothing for `Word<4>`.
};

type BitSet<usize Size, usize Align := 8> {
    Word<Align>[(Size + Align * 8 - 1) / (Align * 8)] words;
}
```

The alias stands for the selected type, as if that type were written directly after the `=`. So `Bits<9>` and `Bits<16>` are both `u16`, and `Bits<9> == Bits<16>` is `true`. The following rules apply:

1. The `if` is written with parentheses around its condition and with an `else`. The condition must be a compile-time known condition, and the matched expression of the `match` must be compile-time known ([Compile-time known expressions](compile-time.md#compile-time-known-expressions)). They can use the comptime parameters of the alias and, in a block, those of the enclosing declarations. A declaration can't be the condition.
2. Each branch, and each arm after its `=>`, is written without braces. It's anything that can be written after the `=` of an alias, including another `if` or `match`, or a call of [`#error`](compiler-identifiers.md#error), which makes the compilation fail if it's selected.
3. Only the selected branch or arm is checked, like in any other `if` or `match` that is resolved at compile time ([Compile-time `if`](compile-time.md#compile-time-if), [Compile-time `match`](compile-time.md#compile-time-match)). The branches don't need a common type. The patterns of a `match` are checked as usual, so they must be exhaustive, and the selected arm can use the payload that its pattern binds, as in `Some(n) => u8[n];`.
4. Neither form can be written anywhere else that a type can, such as in a larger type or as the type of a field, so an `if` or a `match` anywhere else always begins a statement or a value. The alias is used there instead, as in `Word<Align>[4]`. A trait alias can't select its trait this way.
5. Nothing is deduced through a selection that depends on a comptime parameter which isn't known yet ([Comptime argument deduction](compile-time.md#comptime-argument-deduction)). For `void store<usize N>(Bits<N> value)`, a `u16` could come from any `N` from 9 to 16, so `N` must be given in the call, as in `store<9>(value)`.
6. An alias still can't be defined with itself, even in a branch that wouldn't be selected, so `type Nested<usize N> = if (N == 0) u8 else Nested<N - 1>*;` is a compile error.

## NoReturn type

The NoReturn type is spelled `^`. It has no values and represents an expression whose evaluation does not complete normally. Calls to functions returning `^`, control-flow expressions that leave the current expression, and infinite loops with no reachable `break` have type `^`.

A named function returning NoReturn is declared with syntax `^ functionName(...)`, a function type returning NoReturn is written as `^(ParamType1, ParamType2, ...)`, and a closure type returning NoReturn as `[CaptureType1, ...]^(ParamType1, ...)`, as in `[]^()`. Every reachable path through a function returning `^` must diverge. Reaching the end of its body or executing a `return` that completes the call normally is a compile error.

An expression of type `^` can be used where an expression of any other type is expected because it never produces a value. No expression of another type can be converted or cast to `^`.

The `^` spelling is only allowed as the direct return type of a named function, lambda, function type or closure type, as the return type of an iterator type, as in `u32*~>^` ([Iterator types](#iterator-types)), as the argument of a `type` comptime parameter, as in `Step<u32, ^>`, and as an operand of `==` and `!=`, as in `R == ^`. It cannot be written as the type of a variable, field, parameter or payload, and postfix type constructs cannot be applied to it, except for the parameter list of a function type, as in `^(u8)`, whose return type it is ([Postfix type constructs](#postfix-type-constructs)).

In value expressions, a `^` between two operands remains the binary bitwise-XOR operator. It denotes NoReturn only where a type or an operand begins. `^=` remains the compound bitwise-XOR assignment operator and never denotes NoReturn.

### `^` through comptime parameters

A type that becomes `^` through a comptime parameter is allowed where `^` can't be written directly, like `void` ([`void` through comptime parameters](#void-through-comptime-parameters)), so that generic code works for it without a specialization. For example, an adapter declared over `Y~>R` accepts a `u64~>^`. No value of type `^` exists, so the code that would need one is checked but never runs:

1. A variable, field, parameter or payload can have the type `^`. It has size `0`. Evaluating its initial value or its argument never completes, so the variable is never initialized, the function is never called and a value with such a field is never constructed. Using a place of type `^` is an expression of type `^`, so `return r;` for such an `r` is valid in any function, including one that returns `^`.
2. A variant whose payload type is `^` can never be constructed. Its pattern is still allowed, and its arm never runs. The variant is matched and unwrapped like any other variant with a payload, so a `match` still has to cover it.
3. Applying a postfix type construct to a comptime parameter that is `^`, as in `T*` or `T[]`, is a compile error in that instantiation, as it is for a `^` written directly. The parameter list of a function type is the exception here too, so `R(u8)` is `^(u8)` if `R` is `^`.

`^` implements no trait, so it's only accepted by a comptime parameter declared with `type`.

```aoo
Y~>R skip<type Y, type R>(~(Y~>R) source, ~usize count) {
    for (usize! i = 0; i < count; i++) {
        match source() {
            Yielded(item) {}
            Returned(last) { return last; } // OK: Never runs if `R` is `^`.
        };
    }

    for {
        match source() {
            Yielded(item) { yield item; }
            Returned(last) { return last; }
        };
    }
}

void useSkip(~u64~>^ naturals) {
    auto rest = skip(~naturals, 10); // OK: `R` is `^`, so `rest` is a `u64~>^`.
    u64 next = rest(); // Error: Resuming `rest` gives a `Step<u64, ^>`, like in generic code.
    u64 item = rest() else match { Returned(last) => last; }; // OK: The handler never runs, because `rest` never finishes.
}
```

## Pointers

### Pointer types

Adding a `*` to an existing concrete type makes a new type that is a non-nullable immutable pointer to the original type. The immutable means the pointer itself cannot be mutated (to point to another address) and it has nothing to do with the mutability of the pointee.

The `*` must stick to the right side of the existing type with no trivia in between ([Postfix type constructs](#postfix-type-constructs)).

`void` holds nothing, so `!` doesn't change it: `void!` is the same type as `void`, and `void!*` is the same type as `void*`. The compiler emits a warning for a `void!` written directly, but not for one that comes from a comptime parameter, as in `T!*` with `T` being `void`. A `void*` can't be dereferenced, because there is no value to reach: it's converted to a pointer to a concrete type first, as in `*(raw as u32*)`. A pointer `T*` that is a `void*` only through a comptime parameter can be, and gives a place of type `void` ([`void` through comptime parameters](#void-through-comptime-parameters)). A `void*` doesn't record whether its pointee is mutable, so converting a pointer to `void*` and back with `as` restores whatever mutability the user asserts ([`as`](expressions.md#as)).

### Nullable pointers

Adding `?` after a pointer type makes it nullable. For example, `Type*?` is a nullable pointer to `Type`. `?` can be added directly after any type expression that gives a non-nullable pointer type, with no trivia in between, however it's written: `u8*?`, `(u8*)?`, `Handle?` for an alias `type Handle = u8*;`, and `T?` where the comptime parameter `T` is a pointer type. It can also be added after a closure type without captures ([Nullable closure types](#nullable-closure-types)). After any other type, including one that is already nullable or has a `!` at its outermost level, it's a compile error, so a mutable nullable pointer is written `u8*?!`.

Nullable pointers can hold the null value, which is represented with `void`. It can be assigned to any nullable pointer type as a value expression, and used to check if a nullable pointer is null using the syntax `ptr == void` or `ptr != void`. The other uses of `void` as a value are defined in [The value of `void`](#the-value-of-void).

A nullable pointer can also be used directly as the condition of an `if` or a `for` statement, as in `if ptr { ... }`, which is the same as `if ptr != void { ... }`. This follows the general rule for conditions ([Conditions](expressions.md#conditions)): every nullable pointer type has a built-in `op if` that returns `false` for null and `true` otherwise. A non-nullable pointer has no `op if` and can't be used as a condition, because it would always be `true`.

A non-nullable pointer converts to a nullable pointer implicitly, except as an argument of a call ([Implicit conversions](expressions.md#implicit-conversions)), and explicitly with `as`, as in `ptr as T*?`. Adding `??` after a pointer object with no trivia in between casts it to a non-nullable pointer type: `ptr??` is short for `ptr as T*` where `ptr` is a `T*?`, keeping the mutability of the pointee ([Changing type attributes](expressions.md#changing-type-attributes)). Being postfix, it can be followed by `->` without parentheses, as in `ptr??->field`. This type attribute conversion doesn't void the pointer object ([Conversions](expressions.md#conversions)).

A nullable pointer has the same representation as the non-nullable pointer type ([Postfix type constructs](#postfix-type-constructs)). A null pointer has all of its bits zero, like in C. For a nullable trait pointer ([Trait pointers](traits.md#trait-pointers)), both of its parts are zero.

A non-nullable pointer never holds null. Producing a null value of a non-nullable pointer type is undefined behavior, whether it's produced by `??` or `as` on a null pointer, or read from storage that holds null through a pointer whose pointee type is a non-nullable pointer, as after `u8*?* as u8**` ([Changing type attributes](expressions.md#changing-type-attributes)). `??` doesn't check its operand, so applying it to a null pointer is undefined behavior. A nullable pointer can be unwrapped with a check through `expr else handler` ([Unwrapping with `else`](statements.md#unwrapping-with-else)).

A nullable pointer can't be dereferenced with `*` or `->`, used in pointer arithmetic, indexed or sliced ([Pointer arithmetic](#pointer-arithmetic)). Doing so is a compile error. The pointer has to become non-nullable first, either without a check through `??`, as in `ptr??->field`, `*ptr??` or `T* q = ptr??;`, or with a check through `T* q = ptr else handler;`. Comparing a nullable pointer with `void` and using it as a condition don't dereference it and are allowed.

### Pointer arithmetic

Pointer types have built-in support for pointer arithmetic. The following operations are supported:

1. Adding or subtracting `usize` or `isize` to a pointer, which moves the pointer by that many elements. The pointer must point to a type whose size is not `0` (`void` has size `0` and thus `void*` is not allowed for this kind of arithmetic).
2. Subtracting two pointers of the same type, which returns the distance between them in number of elements in `isize`. If the distance isn't a whole number of elements or doesn't fit into an `isize`, which can only happen with pointers into different objects or with misaligned ones, it's undefined behavior.

An integer of another type converts implicitly to `usize` or `isize`, whichever has its signedness, if it isn't wider. Unlike in the other [implicit conversions](expressions.md#implicit-conversions), it can also have the same size, so a `u64` can be added to a pointer on a 64-bit target. This also holds for the index and the bounds below. They have no expected type, so a numeric literal without a type suffix takes the smallest integer type that can hold its value, as `1` in `p + 1` takes `u8` and `-1` in `p[-1]` takes `i8` ([Types of numeric literals](lexical.md#types-of-numeric-literals)).

To do byte-based pointer arithmetic, the pointer needs to be cast to `u8*` or `usize` first.

A pointer can also be indexed and sliced like a slice:

1. `p[i]`, where `i` is a `usize` or an `isize`, is the place `*(p + i)`.
2. `p[a..b]` is a slice of the `b - a` elements starting at `p + a`, and `p[a..=b]` also includes the element at `p + b` ([Ranges](expressions.md#ranges)). The bounds are `usize` or `isize` like `i`, so `p[-1..1]` holds the element before `p` and the element at `p`. `p[..b]` and `p[..=b]` start at `p` ([Ranges](expressions.md#ranges)). If the range is empty, such as when `a` is greater than `b`, the slice is empty. `p[a..]` is a compile error, because a pointer doesn't know where the elements end.

The elements of the slice have the pointee mutability of the pointer, so slicing a `T!*` gives a `T![]` and slicing a `T*` gives a `T[]`. Neither indexing nor slicing is checked: the programmer asserts that every element reached is valid ([Pointer safety](ownership.md#pointer-safety)).

Pointer arithmetic, indexing and slicing need a pointee type with a known size that isn't `0`, so they aren't allowed on `void*` or on trait pointers ([Trait pointers](traits.md#trait-pointers)). They aren't allowed on nullable pointers either ([Nullable pointers](#nullable-pointers)).

## Slices

A slice is a view into a contiguous sequence of elements. The syntax for slice type is `Type[]`, where `Type` is the type of the elements in the slice. `==` compares the elements of two slices, not their addresses ([Equality of arrays, slices and enums](expressions.md#equality-of-arrays-slices-and-enums)).

A slice is made of two parts, laid out in this order like fields ([Layout](#layout)):

1. A pointer to the first element of the slice, type `Type*`.
2. The count of elements included in the slice, type `usize`.

The parts have no names. The member function `ptr()` returns the pointer and `len()` returns the count, both with a `self` receiver. The pointer of an empty slice isn't null, but it must not be dereferenced.

Where the expected type is a slice type, `[]` is an empty slice of that type, as in `u8![] buffer = [];`, and with its type name it's written `u8![] []` ([Initializer lists without a type name](expressions.md#initializer-lists-without-a-type-name)). Its pointer is aligned for the element type and isn't the address of any object. It's compile-time known, so it can be a default value or the initial value of a global variable ([Compile-time known expressions](compile-time.md#compile-time-known-expressions)). An initializer list with elements never makes a slice, because the slice would need an array to refer to, and `{}` is a compile error for a slice type.

`[]` is a type constructor ([Postfix type constructs](#postfix-type-constructs)) like `*`, and it can be combined with other postfix type constructs, like `Type![]` for a slice of mutable elements (whose `ptr()` returns `Type!*`), `Type*?[]!` for a slice of nullable pointer elements that is mutable itself (whose `ptr()` returns `Type*?*`), and so on.

A slice is created by slicing an array, another slice or a pointer with a range, as in `array[1..3]` or `p[..n]` ([Pointer arithmetic](#pointer-arithmetic), [Indexing and slicing](expressions.md#indexing-and-slicing)), by a string literal where no array is expected, as in `auto name = "AOO";` ([Encoding](lexical.md#encoding)), or as an empty slice with `[]`.

Contrary to ordinary compound types, the mutability of a slice doesn't affect the mutability of its elements. You can also think of it as the slice type constructor having two slots for controlling mutability: one for the slice itself and one for the elements, so the slice's mutability doesn't affect the elements' mutability. It's also consistent with pointer types and function types, whose mutability of pointee and parameters are also independent from the mutability of the pointer and function value itself.

Slices don't own the data they point to, so destroying a slice doesn't destroy its elements ([Destruction](ownership.md#destruction)).

Slices can be indexed with a `usize` and sliced with a range ([Indexing and slicing](expressions.md#indexing-and-slicing)). `s[i]` is the element at index `i`, which is mutable only if the element type is, and slicing a slice gives a slice with the same element type.

## Arrays

An array is an owning continuous sequence of elements with a fixed size known at compile time. The syntax for array type is `Type[N]`, where `Type` is the type of the elements in the array and `N` is a compile-time known unsigned integer expression ([Compile-time known expressions](compile-time.md#compile-time-known-expressions)) that specifies the number of elements in the array. `N` is a part of the type and different values of `N` means different types.

`[N]` is a type constructor ([Postfix type constructs](#postfix-type-constructs)). It behaves like the slice type constructor `[]`.

Arrays don't have any named fields and can only be initialized with the positional syntax: `Type[N] [value1, value2, ..., valueN]`.

Brackets attached directly to a type pack always apply to the pack. `Ts[2]` selects its third type, and `Ts[]` and `Ts[auto]` are invalid on the pack. In a list of type arguments, write `...'a(Ts'a[2])` for arrays of length two and `...'a(Ts'a[])` for slices of each type. The same [element selection](compile-time.md#binding-pack-elements) rule applies to value indexing and slicing.

The length of an array type can be written `auto` when something next to it decides the length. In the declared type of a variable with an initializer, each `auto` length is deduced from the type of the initializer, as in `u16[auto] name = "AOO";`, which declares a `u16[3]` ([Encoding](lexical.md#encoding)), or `u8[auto] copy = other;`. In a positional initializer, it's the number of values after [list expansion](compile-time.md#list-expansion), so `u8[auto] [1, 2, 3]` is a `u8[3]`. In the type of a comptime value parameter, it's deduced from the argument or the default value, so `Name` in `void greet<u8[auto] Name>()` is a `u8[3]` in `greet<"AOO">()`, and in a comptime value pack such as `u8[auto]... Names`, each element has the length of its own argument ([Parameter packs](compile-time.md#parameter-packs)). A length that can't be deduced this way is a compile error. `auto` can't be written as the length anywhere else, such as in a runtime parameter type, a field type, a return type, a comptime argument or the target type of `as`, because nothing there decides the length.

Arrays can be indexed and sliced like slices ([Indexing and slicing](expressions.md#indexing-and-slicing)). `a[i]` is an element of `a`, so it's a mutable place if `a` is one, and a prvalue if `a` is a prvalue ([Places and prvalues](expressions.md#places-and-prvalues)). Slicing an array gives a slice with mutable elements if the expected type of the slicing is a slice with mutable elements, which needs `a` to be a mutable place or a prvalue, and a slice with immutable elements otherwise.

Destroying an array destroys its elements ([Destruction](ownership.md#destruction)).

For an array type `A`, the reflection item `A:type:is_array` is `true`, `A:type:ElementType` is the element type, and `A:type:len` is the element count as a `usize` ([`type` items](reflection.md#type-items)). For a type that isn't an array, `is_array` is `false`, and the other two items exist only if another type category provides them.

Arrays don't decay into pointers.

## Compound types

A type declared with `type` is a compound type.

### Declaration blocks

Type declaration blocks have the following syntax: `type TypeName { ... }` for regular types and `type TypeName [...]` for positional types.

Multiple type declaration blocks naming the same type are merged, including member functions, in-type trait impls, and operators. The blocks of a public or exported type are merged across the module, and those of a private type across its file ([Visibility of top-level declarations](program.md#visibility-of-top-level-declarations)). All blocks must use the same block syntax (curly or square) and have the same visibility, so a block written with `public` and one written with `export` are a compile error. A block without a visibility keyword takes the visibility of its top-level section and is private before the first section. A private block in a different file from the public blocks of the same name declares a separate, private type.

All blocks of a parametric type must declare the same comptime parameters: the same names, kinds, requirements and default values, in the same order. So a second block of `type Box<type T := u8>` also starts with `type Box<type T := u8>`, and `type Box<type U := u8>` and `type Box<type T>` are compile errors. The meaning of a named comptime argument then doesn't depend on the block. The conditions of the blocks can differ ([Conditional declarations](compile-time.md#conditional-declarations)).

However, fields must all live in exactly one block. Adding a field in a second block is a compile error.

Same type name in different module paths are not the same type, and thus not merged. The same goes for private types with the same name in different files of a module.

### Type bodies

A type body can only contain fields ([Fields](#fields)), except in an enum body ([Enum declarations](#enum-declarations)), member functions, including static ones, operators, in-type trait impls, the `dup` declaration ([`dup`](ownership.md#dup)), the destructor ([Destruction](ownership.md#destruction)) and visibility specifiers ([Visibility](#visibility)). An enum body can also contain its variants and its `else:` section ([Failure variants](#failure-variants)). Nothing else can be declared in a type or enum body: there are no nested types, enums or traits, no type aliases ([Type aliases](#type-aliases)), no global variables and no parametric constants ([Parametric constants](compile-time.md#parametric-constants)). Modules are the only way to group declarations under a name ([Modules](program.md#modules)).

### Fields

Field declarations may appear in one of the declaration bodies of a type.

The syntax of field declaration is `Type fieldName;`. If the field has a default value, the syntax is `Type fieldName = defaultValue;`. Every name in the field declaration must be unique in the whole type declaration.

A default value must be a compile-time known expression that can also hold address constants, like the default value of a parameter, and it can use the comptime parameters of the type ([Compile-time known expressions](compile-time.md#compile-time-known-expressions), [Address constants](compile-time.md#address-constants), [Default values](functions.md#default-values)). So `u8 limit = 255;`, `usize size = T:type:size;` and `u8[] title = "untitled";` are valid, while a default value that calls a function or reads a mutable global variable is a compile error. Every value construction that leaves the field out gets the default value as a new prvalue ([Value construction](expressions.md#value-construction)). Reflection gives the default value of a field too ([Field handles](reflection.md#field-handles)).

Several fields of the same type can be declared together, as in `public f32 width, height;` or `u8 low = 0, high = 255;`, like several variables ([Variable declarations](statements.md#variable-declarations)). `Type` and the visibility written before it apply to every field, and each field has its own default value, if any. The fields are declared from left to right, which is their order in the layout and in the positional syntax ([Layout](#layout), [Value construction](expressions.md#value-construction)).

Mutable type attribute is not allowed in field declarations. All fields' mutability is determined by the outside type instance's mutability. A field that code outside of the type shouldn't change is declared `private` and read through a `public` member function.

How a value of a compound type is constructed is defined in [Value construction](expressions.md#value-construction), and how it's laid out in memory in [Layout](#layout).

### Field packs

A positional type with a type parameter pack ([Parameter packs](compile-time.md#parameter-packs)) can hold one value of each type in the pack in a field pack, declared with `Ts... name;`, as in `type Tuple<type... Ts> [ public Ts... items; ]`. `Ts` must be a comptime parameter pack of the type itself, declared with `type...`, `enum...` or a trait, as in `Display... Ts`, and written without type attributes. Any other element type is a compile error: `u8... bytes`, because nothing decides how many elements it has, and patterns such as `Ts*... pointers`, which are written as one field whose type expands the pack instead, as in `Tuple<...Ts*> pointers;` ([List expansion](compile-time.md#list-expansion)). A field pack declaration declares exactly one field pack and has no default value, so `Ts... a, b;` and `Ts... items = 0;` are compile errors. Its name is unique in the type like the name of a field. A field pack in a type declared with braces is a compile error, because its elements have no names and are only initialized by position.

A type can declare several field packs. In each instantiation of the type, every field pack is replaced by one field for each element of its pack, in order, at the position of the field pack in the declaration order. These fields are the elements of the field pack. So `Tuple<u8, String>` has a field of type `u8` followed by a field of type `String`, and `Tuple<>` has no fields, which makes it a type of size `0` ([Layout](#layout)). The elements have no names and have the visibility of the field pack declaration ([Visibility](#visibility)). Otherwise they're fields like the others, so the rules that go through the fields in declaration order cover them: the layout, the positional syntax and spreads ([Value construction](expressions.md#value-construction)), positional destructuring ([Destructuring](statements.md#destructuring)), implicit `dup` ([`dup`](ownership.md#dup)), destruction ([Destruction](ownership.md#destruction)) and the field handles of `T:type:fields` ([Reflection items](reflection.md#reflection-items)). The named syntax of an initializer list can give the elements only through field handles or a spread, and named destructuring can't name a field pack, because the elements have no names.

`value.name`, where `name` is a field pack of the type of `value`, is a value pack whose elements are the elements of the field pack in `value`. Like a field of `value`, each of them is a place if `value` is a place, and a prvalue if `value` is a prvalue ([Places and prvalues](expressions.md#places-and-prvalues)). It's used like a value pack of runtime parameters, through expansion, indexing, iteration with `for ... in` and `:len`, and never as a single value ([Parameter packs](compile-time.md#parameter-packs)). So `value.items[0]` is the first element, `value.items:len` is the number of elements, and `sink(...value.items)` passes every element. The elements of a place are mutable when `value` is ([Mutability](ownership.md#mutability)), and each one is moved out and voided like any other field, as in `consumeAll(...(~value.items))` for a named place `value` ([Moving and voiding](ownership.md#moving-and-voiding)). `p->items` is the same as `(*p).items`.

A field pack isn't itself a field. It never meets a field requirement ([Field requirements](traits.md#field-requirements)), a partial void contract can't name it ([Void contracts](functions.md#void-contracts)), and it has no path, so `T:items` is a compile error. Its elements have no paths either, and reflection reaches them only through `T:type:fields`, where they're field handles that aren't named ([Reflection handles](reflection.md#reflection-handles)).

```aoo
type Tuple<type... Ts> [
public:
    Ts... items;
]

type Named<type... Ts> {
    Ts... items; // Error: A field pack is only declared in a positional type.
}

type Pointers<type... Ts> [
    Ts*... targets; // Error: Write the field as `Tuple<...Ts*> targets;`.
    u8... bytes; // Error: The element type of a field pack must be a type parameter pack of the type.
]

void sink<type... Ts>(Ts... values) {}

void tuples(Tuple<u8, u16> t, Tuple<u8, u16>! m) {
    u8 first = t.items[0]; // OK
    usize count = t.items:len; // OK: `count` is 2.
    sink(...t.items); // OK: Passes `t.items[0]` and `t.items[1]`.
    auto all = t.items; // Error: A pack isn't a single value.
    t.items[1] = 2; // Error: `t` is immutable.
    m.items[1] = 2; // OK
    Tuple<u8, u16> built = [1, 2]; // OK: Each value initializes one element.
    auto empty = Tuple<> []; // OK: A type without fields.
    usize offset = Tuple<u8, u16>:items:offset; // Error: A field pack has no path.
}
```

## Visibility

Every field and member function declared in a compound type has `private` visibility by default. Every member function declared in an enum, and every field requirement and member function declared in a trait, has `public` visibility by default. An enum has no fields to protect and its variants are always public, so its member functions are usually written for other code to call; a helper that shouldn't be called from outside is declared `private`.

Operator functions have no visibility ([Operator overloading](expressions.md#operator-overloading)). An operator exists so that code outside of the type can use its syntax, and a helper that only the type uses is a private member function, so an operator of a type can be used wherever the type is visible. Writing `public` or `private` before an operator function, in a type, an enum or a trait, is a compile error, and a `public:` or `private:` section doesn't apply to it.

The `public` keyword and `private` keyword can be used to explicitly set the visibility of fields and member functions with two syntax forms:

`public Type fieldName;` or `private Type fieldName;`. In this form, the visibility applies only to the single field or member function being declared, and has higher precedence than the second form.

```aoo
public:
    Type fieldName;
    Type fieldName2;
```

In this form, the visibility applies to all fields and member functions declared after it until the next visibility specifier or the end of the type/trait body. The top level of a file can have the same sections ([Visibility of top-level declarations](program.md#visibility-of-top-level-declarations)).

Every field and member function with `private` visibility is only accessible within the type body and the traits implemented for the type. Every field and member function with `public` visibility is accessible from anywhere, also in generic code that reaches the type through a comptime parameter. The type of a public member can't be less visible than the type that declares it ([Types in the interface of a declaration](program.md#types-in-the-interface-of-a-declaration)).

The type body includes all of its declaration blocks ([Declaration blocks](#declaration-blocks)), and the traits implemented for the type are the bodies of its trait implementations, wherever they're written ([Trait implementations](traits.md#trait-implementations)). Other declarations of the same module, such as free functions, can't access private members. This is intended: the visibility of a top-level declaration decides which files and modules can name it ([Visibility of top-level declarations](program.md#visibility-of-top-level-declarations)), and the visibility of a member decides what the rest of the code, including the type's own file, can see of a type. A function of the module that needs private members is declared as a static member function of the type ([Methods and receivers](functions.md#methods-and-receivers)).

A member of a trait, a field requirement or a member function, can be declared `private` in the same two forms. It's accessible only within the trait body, including the default bodies of its member functions, and within the bodies of the implementations of the trait ([Trait implementations](traits.md#trait-implementations)). So a private member function is a helper that the default bodies share, and code that uses the trait, directly or through a trait pointer ([Trait pointers](traits.md#trait-pointers)), can't call it. An implementation must still provide a private member function that has no default body.

## Enums

### Enum declarations

An enum is declared with `enum Name { ... }`. Its comptime parameters, its tag type ([Tag type](#tag-type)), the traits it meets ([Trait implementations](traits.md#trait-implementations)) and its condition ([Conditional declarations](compile-time.md#conditional-declarations)) are written in this order before the body, as in `enum Name<type T> as u8 for Trait if T:type:size <= 8 { ... }`.

The body starts with the variants, separated by `,`. Only the `dup` declaration can be written before them, as in `enum Flag { dup = auto; On, Off }` ([`dup`](ownership.md#dup)). Any other member before a variant is a compile error, and so is a member between two variants. A `,` after the last variant is optional. Each variant is a name, optionally followed by a payload ([Payloads](#payloads)) and then a discriminant ([Discriminants](#discriminants)), as in `Alice(AliceData) = 66`. The `else:` section begins between two variants, after the `,` of the earlier one ([Failure variants](#failure-variants)). The variants end at the `}` of the body or at the next member. If a complete member declaration can be read starting at a candidate variant, it is read as a member, as in `enum E { X, Y(T) f(self) => y; }`, where `Y(T)` is the return type of `f`, the function type `Y(T)` ([Function types](#function-types)), and `X` is the last variant. In `enum Coin { Heads, Tails bool isHeads(self) => true; }`, a member can only start at `bool`, so `Tails` is the last variant. The other members follow as in a type body ([Type bodies](#type-bodies)), except that they're public by default ([Visibility](#visibility)) and that there are no fields: an enum's data is held only in the payloads of its variants, so declaring a field in an enum body is a compile error.

An enum must declare at least one variant, so `enum Never {}` is a compile error. An enum has as many values as its variants together, so an enum without variants would have no values, and no expression of its type could complete normally: it would be the NoReturn type under a second name ([NoReturn type](#noreturn-type)). A type without fields is different: it has exactly one value and holds nothing, like `void` ([Layout](#layout)).

An enum can be declared in several declaration blocks, which are merged like those of a compound type ([Declaration blocks](#declaration-blocks)). Every block must write the same `for` traits and the same tag type, so a block that leaves out `for Trait` or `as Type`, or writes a different one, is a compile error. All of its variants must be in one block, like the fields of a compound type, so declaring a variant in a second block is a compile error.

```aoo
enum Shape as u8 {
    Circle(f64),
    Square(f64) = 4,
    Empty // OK: The last `,` is optional before a member.

    public f64 area(self) => match self {
        Circle(r) => 3.14 * r * r;
        Square(a) => a * a;
        Empty => 0.0;
    };
}

enum Shape as u8 {
    Triangle, // Error: All variants of `Shape` must be in one declaration block.
}

enum Shape { // Error: Every declaration block of `Shape` must write `as u8`.
    public bool isEmpty(self) => match self { Empty => true; else => false; };
}
```

### Tag type

The `as` keyword can be used in enums to specify the type of the tag. The syntax is `enum E as Type`. `Type` must resolve to a primitive unsigned integer type, such as `u8` or `usize`, or to `void`, which gives an enum without a tag ([Enums without a tag](#enums-without-a-tag)). The tag of each variant in `E` has the size of `Type`, so the largest discriminant of an enum with the tag type `usize` depends on the target platform ([Primitive types](#primitive-types)).

If the number of variants in the enum exceeds the number of values `Type` can represent, which is its maximum value plus one, it's a compile error. So `enum E as u8` can have at most 256 variants.

If any of the explicitly assigned variants in the enum has a discriminant value that exceeds the maximum value of `Type`, it's a compile error.

If not specified, the default tag type is the smallest unsigned integer type that can fit all the variants.

### Discriminants

Enums' discriminant values can be explicitly assigned with `= value` after the variant name. The assigned value must be a compile-time known expression ([Compile-time known expressions](compile-time.md#compile-time-known-expressions)) that evaluates to an unsigned integer.

If not specified, the first variant's discriminant value is `0`, and each subsequent variant's discriminant value is one greater than the previous variant's discriminant value.

If the next variant's discriminant value exceeds the maximum value of the enum's tag type, and the compiler cannot widen the tag type anymore (due to explicit tag type or the tag type being already the largest possible), it's a compile error instead of looping around the range.

If two variants in the same enum have the same discriminant value, regardless of whether it's assigned explicitly or implicitly, it's a compile error.

### Payloads

Variants in an enum can have an optional payload of the form `Variant(Type)`. The payload can be of any type that isn't always `void` ([`void` through comptime parameters](#void-through-comptime-parameters)): writing `Variant(void)` is a compile error, and a variant without a payload is written without the parentheses.

A payload type that becomes `void` through a comptime parameter, as `T` in `Ok(T)` of `Result<void, E>`, is allowed, and the payload holds nothing. The variant can be constructed, matched and unwrapped like a variant written without parentheses, as in `Ok`, and also with its payload like any other variant, as in `Ok(finish())` or `Ok(void)` with a `void` expression and the pattern `Ok(v)`, so that generic code works for it ([Payload bindings](statements.md#payload-bindings)).

### Failure variants

An enum can mark some of its variants as failures with an `else:` section. Variants before `else:` are success variants, and variants after it are failure variants:

```aoo
enum Result<type T, type E> {
    Ok(T),
else:
    Err(E),
}
```

An enum with an `else:` section must have exactly one success variant and at least one failure variant, and it can have only one `else:` section. The section doesn't change discriminants, payloads or matching. A value of such an enum can be unwrapped with `expr else handler` ([Unwrapping with `else`](statements.md#unwrapping-with-else)).

### Enums without a tag

An enum whose tag type is `void`, as in `enum Bits as void { whole(u32), halves(u16[2]) }`, has no tag ([Tag type](#tag-type)). A value of it doesn't record which variant it holds: the program has to know. Its tag has size `0`, so its payload storage starts at the beginning of the value ([Layout](#layout)), and the payloads of all of its variants overlap there, like the members of a C union ([Unions](c-interop.md#unions)).

Every variant of an enum without a tag must have a payload, and the type of every payload must have implicit `dup`. The enum has implicit `dup` too ([`dup`](ownership.md#dup)), so moving, duplicating and destroying a value never depend on which variant it holds. Declaring a destructor or `dup = void;`, with or without a condition, would take the implicit `dup` away, so either is a compile error in such an enum.

Every operation that reads the tag is a compile error on an enum without a tag: matching it with `match` ([`match`](statements.md#match)), unwrapping it with `else` ([Unwrapping with `else`](statements.md#unwrapping-with-else)), comparing it with `==` or `!=` ([Built-in operators](expressions.md#built-in-operators)) and reading it with the reflection item `E:enum:tag_of`, which such an enum doesn't have ([`enum` items](reflection.md#enum-items)). So are a discriminant and an `else:` section in its declaration ([Discriminants](#discriminants), [Failure variants](#failure-variants)).

A value is constructed like a value of any enum, as in `Bits:whole(1)`, or `whole(1)` where `Bits` is the expected type ([Enum variant construction](expressions.md#enum-variant-construction)). The bytes of the payload storage that the payload doesn't cover are zero. `Bits {}` constructs a value whose payload storage is all zero bytes.

`value.name`, where `name` is a variant of the enum, is the place of the payload of `name`, at the beginning of the payload storage ([Member access](expressions.md#member-access)). It's mutable if `value` is a mutable place ([Mutability](ownership.md#mutability)). Reading it gives the bytes of the payload storage as a value of the payload type, whichever variant was written last, and it isn't checked: reading bytes that aren't a valid value of the payload type, such as null as a non-nullable pointer, is undefined behavior, as producing such a value anywhere is ([Nullable pointers](#nullable-pointers)). Assigning to it writes the bytes of the payload and leaves the other bytes of the payload storage unchanged. Like a payload of any enum, it can't be voided on its own ([Moving and voiding](ownership.md#moving-and-voiding)). `value.name` on an enum with a tag is a compile error; its payloads are reached with `match` or `else`.

```aoo
enum Bits as void {
    whole(u32),
    halves(u16[2]),
}

enum Mixed as void {
    count(u32),
    empty, // Error: A variant of an enum without a tag must have a payload.
}

enum Closing as void {
    raw(u32),

    ~self {} // Error: An enum without a tag can't have a destructor.
}

void bits() {
    Bits! b = whole(0x0001'0002); // OK
    u16[2] parts = b.halves; // OK: The bytes of `whole`, read as `u16[2]`.
    b.halves = [1, 2]; // OK
    Bits zero = Bits {}; // OK: Every byte is zero.
    match b { whole(w) {} halves(h) {} }; // Error: An enum without a tag can't be matched.
    ~b.whole; // Error: A payload can't be voided on its own.
}
```

## Callable types

A callable type is a type whose values can be called with `f(args)`. There are three kinds of callable types: closure types, function types and iterator types ([Iterator types](#iterator-types)). Their values are called callable values: closure values, function values and iterators respectively. Closure types and function types are built from a signature, a return type and a parameter list, and the rest of this section defines them. Calling an iterator resumes it, always with an empty argument list ([Iterator values](#iterator-values)). The representations of closure values and function values are defined in [Representation](#representation).

### Closure types

A closure type is written `[CaptureType1, CaptureType2, ...]ReturnType(ParamType1, ParamType2, ...)`. The types in the brackets are the types of the captures of a lambda ([Lambdas and captures](functions.md#lambdas-and-captures)) in the order of its capture list, including their mutability, as in `[u64!, std:memory:SharedPtr<Resource>]u64(u64)`. The names of the captures aren't part of the type. The brackets can be empty, as in `[]u64(u64)`. Lambdas with the same capture types and the same signature have the same closure type, even if their bodies differ. A closure value holds its captures by value, so it isn't allocated anywhere: like any other value, it's stored in the variable, field or temporary that holds it. The parsing of closure types is defined in [Closure type construct](#closure-type-construct).

### Function types

A function type is written `ReturnType(ParamType1, ParamType2, ...)`, as in `u64(u64)`. A function value can hold any closure value or function value with the same signature. Its captures are stored in a block allocated on the heap, which is shared by all of its copies.

### Parameter lists of callable types

Each parameter in the parameter list of a closure type or a function type is written like a runtime parameter declaration without its name: `T` for an immutable view parameter, `T!` for a mutable view parameter ([View parameters](functions.md#view-parameters)), and `~T` for a void contract parameter ([Void contracts](functions.md#void-contracts)). No trivia is allowed after `~`. These markers are part of the signature, so `void(Text)`, `void(Text!)` and `void(~Text)` are three different types, and none of them converts to another, even when the parameter type has implicit `dup`. Writing `~T!` in a type is a compile error: whether a function modifies an argument it owns can't be observed by its caller, so a parameter declared `~T! name` appears as `~T` in the type.

A parameter list can contain list expansions of a type pack ([List expansion](compile-time.md#list-expansion)), as in `R(...Args)` or `[]void(u8, ...Args)`, with the markers written in the pattern, as in `void(...Args!)` for mutable view parameters and `void(...(~Args))` for void contract parameters. The pack isn't deduced from such a list, so its elements must be known in another way. The capture list of a closure type can't contain an expansion.

```aoo
void callWith<type F, type... Args>(F f, ~Args... args) if (void(...(~Args)) in F) => f(...(~args)); // OK: `Args` is deduced from `args`.
```

A call through a closure value or a function value is written and checked like a direct call of a function with those parameters: an argument for `T!` that is a place is written with `!` and must be mutable, while a prvalue grants mutable access without `!` ([Places and prvalues](expressions.md#places-and-prvalues)), an argument for `~T` that is a named place is written with `~` and is voided ([Moving and voiding](ownership.md#moving-and-voiding)), unless `T` has implicit `dup` and the argument is written without `~`, in which case it's duplicated ([Void contracts](functions.md#void-contracts)), and the arguments follow [Access overlap](ownership.md#access-overlap). Parameter names and default values aren't part of the type, so a call through a closure value or a function value passes every argument positionally ([Named arguments](functions.md#named-arguments), [Default values](functions.md#default-values)).

A function declaration or a lambda used as a value has the parameters of its declaration in its type. A member function used as a value through its path, as in `auto bump = Counter:bump;`, has its receiver as a parameter at the position where it's declared: a `self` receiver becomes `T`, `self!` becomes `T!`, and `~self` becomes `~T` ([Methods and receivers](functions.md#methods-and-receivers)). That's the first parameter, except in the right form of an operator function, so `V op-(i32 n, self)` in a type `V` gives `[]V(i32, V)` ([Operator overloading](expressions.md#operator-overloading)). A function with a partial void contract ([Void contracts](functions.md#void-contracts)) can't be used as a value, because a closure type or a function type can't say which fields it voids. A lambda that takes the whole value, as in `[] void (~Pair p) => takeFirst(~p)`, can be used instead.

### Closure and function values

A lambda expression evaluates to a value of its closure type. A function declaration used as a value evaluates to a value of the closure type `[]ReturnType(ParamType1, ParamType2, ...)`.

A function declaration is not a variable holding a callable value. Whenever it is used as a value, it materializes a new closure value of type `[]R(P1, P2, ...)` as a prvalue, which can be converted to the function type `R(P1, P2, ...)` with `as` without allocating. Assigning or passing this value does not void the declaration or remove its name binding; the declaration remains available for subsequent calls and materializations. Variables holding callable values still follow the ordinary voiding rules.

Unlike C/C++, taking address from a function declaration using `&` like `&fn_decl` is forbidden. To explicitly create a closure value, assign the function to a variable of the proper type (or use `auto`), like `auto fn = fn_decl;`, or pass the function as an argument to a suitable parameter.

Taking the address of a closure value or a function value works exactly as taking the address of any other value and doesn't result in a function value.

### Parametric functions as values

A parametric function can be used as a value once its comptime arguments are known, because each instantiation has code of its own. The arguments can be written, as in `auto f = id<u8>;`. If some of them are left out, the expected type of the value ([Expected type](expressions.md#expected-type)) must be a closure type without captures or its nullable type, and they're deduced from it:

1. The parameter list and the return type of the function are matched against those of the closure type part by part, as in a call ([Comptime argument deduction](compile-time.md#comptime-argument-deduction)). The number of parameters and the markers `~` and `!` must be the same.
2. A comptime parameter that is still unknown takes its default value. One without a default value is a compile error asking for the argument, and so is one that is deduced differently in two places.
3. The requirements and the condition of the function are checked, and the instantiation must have exactly the signature of the closure type, because callable types don't convert to each other.

The operand of `as` has no expected type, so the arguments are written there, as in `id<u8> as u8(~u8)`. A member function without a receiver that is named through a parametric type without its comptime arguments is treated in the same way ([Deducing the parameters of a type](compile-time.md#deducing-the-parameters-of-a-type)).

```aoo
T id<type T>(~T x) => x;
void register([]u8(~u8) callback) {}

void parametricValues() {
    []u8(~u8) a = id; // OK: `id<u8>`.
    register(id); // OK: The parameter has a known type.
    auto b = id<u16>; // OK
    auto c = id; // Error: Nothing gives `T` a type. Write `id<u8>`.
    []u16(~u8) d = id; // Error: `T` is `u8` from the parameter and `u16` from the return type.
    []u8(u8) e = id; // Error: `id` takes its parameter as `~T`.
    u8(~u8) f = id<u8> as u8(~u8); // OK
}
```

### Converting closure values to function values

A closure value is converted to the function type with the same signature with `as` ([Conversions](expressions.md#conversions)), as in `u64(u64) f = handler as u64(u64);` or `register(handler as u64(u64))`. There's no implicit conversion, so using a closure value where a function value is expected is a type error. Like other `as` conversions, it voids a named place, unless its type has implicit `dup`, in which case it's duplicated, and `~` isn't written on its operand ([Moving and voiding](ownership.md#moving-and-voiding)). `as auto` takes the function type from the context, as in `register(handler as auto)`. A lambda with an expression body must be put in parentheses before `as`, as in `([u64 base = 1] u64 (u64 v) => v + base) as u64(u64)`, because otherwise `as` would be part of its body.

Converting a closure value with captures allocates a block, sets its count to 1, moves the capture group into it and copies the code pointer. If the allocation fails, the program panics ([Terminology](introduction.md#terminology)). Converting a closure value without captures copies the code pointer and sets the block pointer to null, without allocating.

A nullable closure value can't be converted, because a function value has no null state. It's made non-nullable first, as in `callback?? as void()` or `auto f = callback else return;` ([Nullable closure types](#nullable-closure-types)).

### Comparing closure and function values

Closure values of a closure type without captures, and of its nullable type, can be compared with `==` and `!=` ([Built-in operators](expressions.md#built-in-operators)). Two of them are equal exactly when they come from the same function declaration or the same lambda expression, in the same instantiation, which is when their code pointers are the same ([Representation](#representation)). An instantiation is given by the comptime arguments of the declarations around the expression and, if it's written in the body of a loop over a pack or in the pattern of an expansion, also by the position of the element that the body or the pattern is instantiated for ([Iterating a pack](compile-time.md#iterating-a-pack), [Expansion](compile-time.md#expansion)). So a lambda in the body of `for type T in Ts` gives a different closure value for each element, even if two elements are the same type. So two materializations of the same declaration are equal, and two declarations with the same signature aren't, even if their bodies are the same: the compiler gives every declaration and lambda expression its own code and doesn't merge code that happens to be identical. A nullable closure value is compared with `void` as defined in [Nullable closure types](#nullable-closure-types).

Function values of the same function type can be compared too. Two of them are equal exactly when they have the same code pointer and the same block pointer: when one is a `dup` of the other, or when both were converted from closure values without captures that are equal ([Converting closure values to function values](#converting-closure-values-to-function-values)). The comparison tells whether two function values are copies of the same one, not whether they behave the same, so converting the same closure value with captures twice, as in `dup c as u64(u64)` and `c as u64(u64)`, gives two function values that aren't equal. This lets a program find a function value it stored before, for example to remove a callback it registered.

Closure values of a closure type with captures can't be compared, because a closure value holds its captures by value and has no identity of its own, and the captures might not be comparable.

### `dup` of closure and function values

The `dup` mode ([`dup`](ownership.md#dup)) of a closure type or a function type is fixed:

1. A closure type without captures, such as `[]u64(u64)`, has implicit `dup`, like a pointer.
2. A closure type with at least one capture has explicit `dup`, like a type that doesn't declare its `dup` mode. If the type of any of its captures has `dup` disabled, for example because it has a destructor, the closure type has `dup` disabled too.
3. A function type has explicit `dup`. `dup f` copies the function value and increments the count of its shared block. It's the only `dup` that does more than a bitwise copy, and function types are the only types with a destructor whose `dup` isn't disabled. `dup` of a value that holds function values by value, such as a compound type with a function type field, does this for each of them ([`dup`](ownership.md#dup)).

`dup` of a function value whose block pointer isn't null increments the count. Destroying such a function value decrements the count, and when the count reaches 0, calls the destroy function if it isn't null and frees the block. Only `dup` and destruction change the count. Moving a function value, passing it to a view parameter and calling it don't.

So a call doesn't keep the block alive. Destroying the last copy of a function value while a call of it is running, for example by assigning to it through a pointer in its own body, isn't checked ([Pointer safety](ownership.md#pointer-safety)). It destroys the captures and frees the block at once, and using a capture later in that call is undefined behavior. A body that can cause this makes a copy first, as in `void() running = dup *p;`, and keeps it until it has finished using the captures.

The count isn't atomic. Duplicating or destroying copies of the same function value on different threads at the same time is a data race, and so is calling them at the same time if a call changes a mutable capture. Preventing such races is up to the program, for example by duplicating on only one thread and handing other threads pointers to the function value, by using locks, or by giving each thread its own closure value.

Sharing a value that has a destructor between several closure values or function values is written explicitly, for example with `std:memory:SharedPtr` and its `share` member function.

### Nullable closure types

Adding `?` after a closure type without captures makes it nullable, as in `[]i32(~void*?, ~void*?)?`, the type of a C function pointer ([Pointers](c-interop.md#pointers)). A value of it holds a closure value or null, which is written `void`. It has the representation of the closure type, which is a pointer to the code ([Representation](#representation)), and null has all of its bits zero. Adding `?` after a closure type with captures or after a function type is a compile error.

A nullable closure type works like a nullable pointer type ([Nullable pointers](#nullable-pointers)): `void` can be assigned to it and compared with it, it can be used as a condition, the non-nullable closure type converts to it implicitly except as an argument of a call ([Implicit conversions](expressions.md#implicit-conversions)), `??` makes it non-nullable without a check, and `expr else handler` unwraps it with a check ([Unwrapping with `else`](statements.md#unwrapping-with-else)). Producing null as a value of a closure type that isn't nullable is undefined behavior. A nullable closure value can't be called, so it's made non-nullable first, as in `callback??(x)` or `auto f = callback else return;`. It has implicit `dup`, like the closure type ([`dup` of closure and function values](#dup-of-closure-and-function-values)).

```aoo
void callbacks([]i32(~i32)? callback, []i32(~i32) plain) {
    if callback { callback??(1); } // OK
    callback(1); // Error: `callback` is nullable. Write `callback??(1)` or unwrap it with `else` first.
    auto f = callback else return; // OK: `f` is a `[]i32(~i32)`.
    []i32(~i32)? maybe = plain; // OK: An implicit conversion.
    bool none = maybe == void; // OK
    [u8]i32(~i32)? captured = void; // Error: A closure type with captures can't be nullable.
    i32(~i32)? shared = void; // Error: A function type can't be nullable.
}
```

### Representation

Closure values and function values have the following representations, and the representation of iterators is defined in [Iterator values](#iterator-values):

1. A closure value of type `[C1, C2, ...]R(P1, P2, ...)` holds a pointer to the code, followed by its capture group: the captures in the order of the capture list, laid out like the fields of a compound type. A closure value of type `[]R(P1, P2, ...)` holds only the code pointer.
2. A function value of type `R(P1, P2, ...)` holds a pointer to the code, followed by a nullable pointer to a block allocated on the heap. The block holds a count of type `usize`, a nullable pointer to a function that destroys the capture group, and the capture group. The destroy pointer is null if no capture needs to be destroyed by running code, which is the case when the reflection item `needs_destroy` is `false` for the type of every capture ([`type` items](reflection.md#type-items)). So a capture whose type has no destructor but holds a field with one, or a capture of a function type, needs the destroy function ([Destruction](ownership.md#destruction)). The block pointer is null if the value that was converted to the function value had no captures.

The parts have no names and are laid out in the order listed above, like fields ([Layout](#layout)). The code receives a pointer to the capture group in addition to the arguments, except the code of a C-compatible closure type, which follows the C calling convention ([C-compatible closure types](c-interop.md#c-compatible-closure-types)).

```aoo
import std:memory:SharedPtr;

u64 apply<type F>(F f, u64 x) if (u64(u64) in F) => f(x);

u64(u64)(u64) add3From42() {
    SharedPtr<Resource> a = SharedPtr<Resource>:adopt(Resource {value = 42});
    return [a] (u64(u64)) (u64 b) {
        return [SharedPtr<Resource> a = a.share(), b] u64 (u64 c) {
            return a.get()??->value + b + c;
        } as auto;
    } as auto;
}

void example() {
    u64! total = 0;
    [u64]u64(u64) addTen = [u64 base = 10] u64 (u64 v) => v + base; // A closure value; nothing is allocated.
    apply([u64!* sum = &total!] u64 (u64 v) { *sum += v; return *sum; }, 5); // A pointer to a local variable.
    auto! next = [u64! count = 0] u64 () { count += 1; return count; }; // A mutable capture.
    u64(u64) shared = addTen as u64(u64); // `addTen` is moved into a block on the heap.
    u64(u64) other = dup shared; // Both function values share the block.
}
```

## Iterator types

An iterator type is written `YieldType~>ReturnType`, as in `u32*~>void`. A value of an iterator type is an iterator. Iterator types are callable types ([Callable types](#callable-types)), and calling an iterator resumes it. It's created by calling a generator function ([Generator functions](functions.md#generator-functions)), and each time it's resumed, it runs until it produces a value of the yield type or finishes with a value of the return type.

### Iterator type construct

`~>` is a type constructor written between two type expressions. It has lower precedence than every postfix type construct and than the closure type construct ([Closure type construct](#closure-type-construct)), so `u32*~>bool*` is an iterator type whose yield type is `u32*` and whose return type is `bool*`, and `[u64]u64(u64)~>void` is an iterator type that yields closure values. Grouping parentheses make an iterator type the operand of other constructs ([Grouping and disambiguation](#grouping-and-disambiguation)): `(u32~>bool)*` is a pointer to an iterator, and `(u32~>bool)[4]` is an array of four iterators.

`~>` doesn't chain. A yield type or a return type that is itself an iterator type is written in grouping parentheses, as in `(u32~>void)~>void`, and `u32~>u32~>void` is a compile error. Trivia is allowed around `~>`.

### Iterator values

An iterator holds a pointer to its frame, which stores the state of its generator function: its parameters, the local variables that are alive at a `yield`, and where to continue. The layout of a frame isn't specified.

An iterator is resumed by calling it with an empty argument list, as in `g()`. The result is a value of the standard library enum `std:iterator:Step<Y, R>` ([Standard library](program.md#standard-library)), where `Y` is the yield type and `R` is the return type. Its success variant `Yielded(Y)` holds a produced value, or nothing if `Y` is `void`, and its failure variant `Returned(R)` holds the value the iterator finished with, or nothing if `R` is `void` ([Failure variants](#failure-variants), [Payloads](#payloads)). So `if (auto item = g()) { ... }` runs its branch with each produced value ([Unwrapping declarations](statements.md#unwrapping-declarations)). The same goes for an iterator whose return type is `^`: it never finishes, so the `Step<Y, ^>` never holds `Returned`, but it's matched and unwrapped like any other `Step` ([`^` through comptime parameters](#-through-comptime-parameters)). A loop over an iterator binds the produced values themselves, without a `Step` ([Iteration](statements.md#iteration)). Calling an iterator that has finished panics, because there's no value to return a second time, while a loop over it runs zero times ([Iteration](statements.md#iteration)). Resuming an iterator whose body is running, for example from a function that its body calls, panics in both cases.

An iterator refers to its frame the way a pointer refers to its pointee, and immutability is shallow over it, as over pointers and function values ([Mutability](ownership.md#mutability)): an immutable iterator can be resumed, and nothing is written at the call site.

An iterator type has `dup` disabled ([`dup`](ownership.md#dup)), because a copy would either share the frame with the original, so that resuming one advances the other, or copy a frame that may hold pointers into itself. Moving an iterator moves only the pointer, so its frame stays where it is.

Destroying an iterator destroys the values its frame holds and releases the frame ([Generator functions](functions.md#generator-functions)).

### Frame storage

The frame of an iterator is allocated on the heap when the iterator is created. If the allocation fails, the program panics ([Terminology](introduction.md#terminology)). The frame isn't allocated when both of these are true:

1. The call that creates the iterator is directly the iterable of a `for ... in` loop ([Loops](statements.md#loops)) or an argument for a view parameter ([View parameters](functions.md#view-parameters)). This includes a call of an iteration operator made by the loop itself or by an `in` expression that is such an argument ([Iteration](statements.md#iteration)).
2. The call names the generator function that it calls, so the function is known at compile time, or it calls a built-in iteration operator. This isn't the case for a call through a closure value or a function value, including one created from a generator lambda, for a call through a trait pointer ([Trait pointers](traits.md#trait-pointers)), or for a call of an ordinary function that returns an iterator, whose frame is created by another call inside that function.

The frame is then stored like a temporary of the loop or the call. If the loop is in a generator function and the iterator is alive at a `yield`, the frame is stored inside the frame of that generator function. A frame can't contain itself, so if storing frames inside each other would form a cycle of generator functions with the same comptime arguments, as in a recursive generator function or in two that loop over each other, the inner frames that are part of the cycle can be allocated instead. The implementation can also avoid allocating in other cases ([Implementation freedom](introduction.md#implementation-freedom)).

> Note: To store a frame without allocating, the caller needs its size, so an implementation makes the body of a generator function available to the modules that call it, as for parametric declarations.

```aoo
u32~>void countdown(~u32 from) {
    for (u32! current = from; current > 0; current--) {
        yield current;
    }
}

u32~>void fromTen() => countdown(10);

void example() {
    u32~>void numbers = countdown(3); // The frame is allocated, because `numbers` stores the iterator.
    if (auto first = numbers()) {} // `numbers` is immutable, but it can be resumed.
    u32~>void moved = numbers; // Moves the pointer to the frame.
    u32~>void copy = dup moved; // Error: Iterator types have `dup` disabled.
    for auto n in countdown(5) {} // The frame is stored with the loop, without allocating.
    for auto n in fromTen() {} // The frame can be allocated, because `fromTen` isn't a generator function.
    auto lambda = [] u32~>void () { yield 1; };
    for auto n in lambda() {} // The frame can be allocated, because `lambda` is a closure value.
}
```

## Range types

A range type is the type of a range ([Ranges](expressions.md#ranges)). It's written like the range with the type of its bounds in place of each bound, and there's one range type for each form of a range:

| Range | Range type | Fields |
|---|---|---|
| `start..end` | `T..T` | `start` and `end` |
| `start..=end` | `T..=T` | `start` and `end` |

A range that leaves out a bound, such as `start..`, isn't a value and has no range type, because only a slicing supplies the missing bound ([Range bounds](expressions.md#range-bounds)). So `T..`, `..T` and `..=T` aren't types, and writing them is a compile error.

`T` must be a primitive integer type, and both types of `T..T` and `T..=T` must be the same, so `usize..usize` is valid and `u8..u16` is a compile error. A range type is built into the language, like a slice type, and doesn't depend on any declaration of the standard library.

The fields are public and have the type `T` ([Visibility](#visibility)), and reflection lists them in `fields`, although a range type isn't a compound type ([`type` items](reflection.md#type-items)). They're laid out in the order of the table, `start` before `end`, like the fields of a compound type ([Layout](#layout)). A range type has implicit `dup` ([`dup`](ownership.md#dup)), and it has the built-in iteration operators `op in` and `op in!`, which take the range as `~self`, produce the values of the range in increasing order and finish with `void` ([Iteration](statements.md#iteration)).

The range type construct has the precedence of the iterator type construct, lower than every postfix type construct and than the closure type construct ([Iterator type construct](#iterator-type-construct)). The two don't combine without grouping parentheses, so a range type is written as an operand of other constructs in parentheses, as in `(u8..u8)*` for a pointer to a range, `(u8..u8)~>void` for an iterator that yields ranges, and `u8~>(u8..u8)` for one that finishes with a range ([Grouping and disambiguation](#grouping-and-disambiguation)). Trivia is allowed around `..` and `..=`.

```aoo
void ranges(usize n) {
    usize..usize all = 0..n; // OK
    usize first = all.start; // OK: `0`.
    u8..=u8 digits = 0..=9; // OK
    ..=u8 small = ..=9; // Error: A range that leaves out a bound has no range type.
    u8..u16 mixed = 0..9; // Error: Both bounds of a range type must have the same type.
    (u8..u8)* p = &digits; // Error: `&digits` is a `(u8..=u8)*`.
    u8..u8* q = void; // Error: A range type is written in parentheses before `*`, as in `(u8..u8)*`.
}
```

## Layout

A value of a type is laid out in memory with its fields in declaration order. The compiler never reorders fields. Each field is placed at the lowest offset after the previous field that is a multiple of the field type's alignment, and the size of the type is rounded up to a multiple of its own alignment, which is the largest alignment of its fields. Built-in types that are described as made of parts, such as slices ([Slices](#slices)), closure values and function values ([Representation](#representation)) and trait pointers ([Trait pointers](traits.md#trait-pointers)), lay out their parts the same way.

A type without fields, such as `type Unit {}`, has size `0` and alignment `1`, and so does an array of length `0`, whatever its element type. Values of such types occupy no storage, and pointers to them can't be used for pointer arithmetic ([Pointer arithmetic](#pointer-arithmetic)).

A type can't hold itself by value, directly or through the fields, array elements, enum payloads or captures that it or the types it holds by value hold, because its size would be infinite. Such a cycle, as in `type Node { u8 tag; Node next; }`, is a compile error naming the fields that form it. Holding the type through a pointer, a slice or a function value, whose captures are stored in a block on the heap, is valid, as in `type Node { u8 tag; Node*? next; }`.

An enum value is laid out like a type with two fields: first the tag, whose type is the tag type ([Tag type](#tag-type)), then the payload storage. The payloads of all variants share the same payload storage, which holds the payload of the active variant. Its size is the largest size among the payload types, and its alignment is the largest alignment among them. An enum without payloads holds only its tag, and an enum without a tag holds only its payload storage ([Enums without a tag](#enums-without-a-tag)).

For every concrete type `T`, the reflection item `T:type:size` is the number of bytes a value of `T` occupies, including padding, as a compile-time known `usize` ([Compile-time known expressions](compile-time.md#compile-time-known-expressions)). It's also the distance in bytes between two adjacent elements of `T[N]`, so `T[N]:type:size` is `N * T:type:size`. The value depends on the target platform. A type can't be larger than the maximum value of `isize`, so the distance between two places in one value always fits into an `isize`. The compiler computes the exact size, including padding, when it needs the layout of the type, for example for a value of the type or for its `size` item, and it's a compile error if the size is over the limit. Naming the type only as a pointee or an element type of a slice doesn't need its layout. For a type whose body is a hole ([Holes](program.md#holes)), it's unknown.

The reflection item `T:type:align` is the alignment of `T` in bytes, as a compile-time known `usize`. It's a power of two, and `T:type:size` is a multiple of it. A value of `T` is always stored at an address that is a multiple of it. The alignment of a primitive type depends on the target platform, an array of nonzero length has the alignment of its element type, an array of length `0` has alignment `1` as described above, and the alignment of a type with fields is defined above. For a type whose body is a hole ([Holes](program.md#holes)), it's unknown.