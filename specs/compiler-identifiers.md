# Compiler identifiers

This chapter defines the compiler identifiers, which name what the compiler itself provides, such as the target platform of the program.

## Names and modules

A compiler identifier is written as a path whose first part starts with `#`, as in `#arith:wrapping` ([Compiler identifiers](lexical.md#compiler-identifiers), [Paths](program.md#paths)). It names something that the compiler provides, not a declaration of a module.

The path of a compiler identifier ends with the name of a member, and each part before it names a compiler module, which groups related members and can contain other compiler modules. There can be any number of compiler modules, including none. So `#name` is a member that isn't in a compiler module, `#arith:wrapping` is the member `wrapping` of the compiler module `#arith`, and `#a:b:name` is the member `name` of the compiler module `b` in `#a`. If the member gives a type or a value, a longer path continues from it like from any other type or value, so in `#target:Os:Windows` and `#target:Os:type:size`, the compiler identifier is `#target:Os`.

A compiler module isn't a module of the program. It can't be imported, re-exported or given an alias, and a compiler identifier is always written with its whole path. What a member gives is used like any other type or value, so `type Os = #target:Os;` and `bool onWindows = #target:os == Windows;` are valid declarations.

The names `#field`, `#variant`, `#arg` and `#param` only describe reflection handles and are never compiler identifiers ([Handle items](reflection.md#handle-items)).

## Required and optional identifiers

The compiler identifiers that this chapter defines are either required or optional. A compiler must provide every required compiler identifier and may leave out an optional one. If it provides one of them, it must give it exactly the meaning that this specification defines.

| Compiler identifier | Kind | Definition |
|---|---|---|
| `#arith:wrapping` | Optional | [`#arith:wrapping`](#arithwrapping) |
| `#build:flag` | Required | [`#build:flag`](#buildflag) |
| `#build:option` | Required | [`#build:option`](#buildoption) |
| `#error` | Required | [`#error`](#error) |
| `#error_if` | Required | [`#error_if`](#error_if) |
| `#target:arch`, `#target:os`, `#target:c_library` | Required | [`#target`](#target) |
| `#target:Arch`, `#target:Os`, `#target:CLibrary` | Required | [`#target`](#target) |

A compiler can also provide extensions, whose meaning it decides itself. An extension is always in a compiler module named after the compiler, as in `#aoo:trace` for a compiler named `aoo`. The names `arith`, `build`, `error`, `error_if`, `restrict`, `target` and `volatile` are reserved for this specification, so a compiler can't use them for the compiler module of its extensions. A later version of this specification can reserve more names, but never one that is already the name of a compiler. A compiler doesn't have to provide the extensions of another one, but it can, with the same names and meanings.

The path of a compiler identifier that the compiler doesn't provide tells where it would come from:

1. If the path has only one part, as in `#name`, or starts with a reserved name, only this specification could define it.
2. If the path starts with the name of the compiler itself, it would be one of its own extensions.
3. Otherwise, it's an extension of another compiler.

Using a compiler identifier that the compiler doesn't provide is a compile error, with two exceptions: an extension of another compiler is ignored where a modifier can be written ([Modifiers of other compilers](#modifiers-of-other-compilers)), and a branch that is discarded at compile time can contain any of them ([Identifiers in discarded branches](#identifiers-in-discarded-branches)).

## Forms and positions

A compiler identifier consists of its path and, if its definition gives it arguments, an argument list in parentheses, with no trivia between the two. So in `#name (x)`, the `(` isn't an argument list of `#name`. The definition decides what the arguments are, so they aren't bound by the rules for the parameters of functions: an argument can be a condition or a type, for example, and arguments of any kinds can be mixed. They can't be named ([Named arguments](functions.md#named-arguments)). A compiler identifier with an argument list isn't a function, and it can't be used as a value without its arguments.

A compiler identifier can be written between any two tokens where its definition allows it. Those that this specification defines have one of these forms:

1. A value or an expression, such as `#target:os` or `#arith:wrapping(expr)`, which is written where an expression can be.
2. A type, such as `#target:Os`, which is written where a type can be.
3. A modifier, which is written before a declaration, a parameter, a capture, a field, an enum variant or a statement and applies to it as a whole, including every variable or field that it declares. It comes before everything else of what it applies to, such as `export`, `public` or `~`. Several modifiers can be written one after another, and their order has no meaning.

A modifier is never a part of a type. It doesn't change the type of what it applies to, so type identity, deduction, the signatures of trait implementations and reflection don't see it, and a value that is copied or converted doesn't take it along ([Type identity](types.md#type-identity), [Signatures of implementations](traits.md#signatures-of-implementations)). This specification doesn't define any modifier yet.

An extension can have any of these forms or another one, in which case the compiler also decides how the tokens after it are read.

### Modifiers of other compilers

An extension of another compiler that the compiler doesn't provide is ignored where a modifier can be written. The program then means the same as without the path and the argument list of the extension, and the compiler warns about each such extension at least once. The code that is left is checked as usual, so it's a compile error if it isn't valid. The extension is also ignored if nothing follows that it could apply to, so `void f(#vendor:here) {}` means the same as `void f() {}`.

Another compiler can choose the syntax of its arguments freely, so they can be any text whose brackets match. The brackets are `(` and `)`, `[` and `]`, and `{` and `}`, which must be closed in the reverse order in which they're opened. `<` and `>` don't count, because they're also operators. These rules apply to the text:

1. The text is divided into tokens and trivia as usual, so a bracket in a literal or a comment doesn't count. The content of a literal isn't checked, so `"\d"` and `'ab'` are allowed.
2. A character that can't begin a token, such as `@`, counts as a token of its own ([Operators and punctuation](lexical.md#operators-and-punctuation)). The same applies to a quote if its literal doesn't end on the same line, unless it begins a raw string.
3. A raw string and a block comment must be terminated.

Text whose brackets don't match, such as the source code of another language with a `(` in one of its own comments, can be written as a raw string, as in `#vendor:code(r#"..."#)` ([Raw strings](lexical.md#raw-strings)).

```aoo
void fill(u8!* to, u8 value, usize count) {
    #vendor:unroll(4) for (usize! i = 0; i < count; i++) { to[i] = value; } // OK: A compiler that doesn't provide `#vendor:unroll` runs the plain loop.
    #vendor:Block first = loadBlock(to); // Error if the compiler doesn't provide `#vendor:Block`: `first = loadBlock(to);` is left, but there's no variable `first`.
    u32 bits = #vendor:count_bits(value); // Error if the compiler doesn't provide `#vendor:count_bits`: No modifier can be written here.
}
```

So an extension must be defined in such a way that ignoring it is harmless: if a program is valid both with it and without it, the program must also be correct without it. A modifier can therefore make a program faster or add checks to it, for example. An extension that a program can't do without needs a form that leaves no valid code behind when it's ignored, such as a value.

### Identifiers in discarded branches

A branch that is discarded at compile time can contain compiler identifiers that the compiler doesn't provide, so a file can use the extensions of several compilers. This applies to the blocks of a compile-time `if`, of a top-level `if` and of the arms of a compile-time `match` ([Compile-time `if`](compile-time.md#compile-time-if), [Top-level `if`](program.md#top-level-if), [Compile-time `match`](compile-time.md#compile-time-match)). The compiler doesn't know how such an identifier affects the tokens around it, so a discarded block that contains one only needs to be made of tokens with matching brackets, instead of being syntactically valid. As in the arguments of an ignored extension, the same brackets count, the content of literals isn't checked, and a character that can't begin a token counts as a token of its own ([Modifiers of other compilers](#modifiers-of-other-compilers)).

```aoo
u32 countBits(u32 x) {
    if #build:flag("vendor-intrinsics") {
        return #vendor:count_bits(x); // Error only if the flag is set and the compiler doesn't provide `#vendor:count_bits`.
    } else {
        u32! bits = 0;
        for (u32! rest = x; rest != 0; rest >>= 1) { bits += rest & 1; }
        return bits;
    }
}
```

## `#arith:wrapping`

`#arith:wrapping(expr)` has the type and the value of `expr`, and every wrappable operation written in `expr` wraps instead of panicking ([Wrappable operations](expressions.md#wrappable-operations)). It's compile-time known if `expr` is.

## `#build:flag`

`#build:flag(name)` is a compile-time known `bool` that tells whether the build sets the flag `name` ([Modules](program.md#modules)). `name` must be a compile-time known `u8[]` or `u8[N]`, such as a string literal ([Encoding](lexical.md#encoding), [Compile-time known expressions](compile-time.md#compile-time-known-expressions)). It's `false` for every flag that the build doesn't set, including one that nothing else mentions.

```aoo
void check(u8[] data) {
    if #build:flag("extra-checks") { validate(data); } // Only compiled if the build sets the flag.
}
```

## `#build:option`

`#build:option(name)` is the text that the build gives to the option `name` ([Modules](program.md#modules)). It's compile-time known and follows the same rules as a string literal with this text ([Encoding](lexical.md#encoding)), so it's a `u8[]` in UTF-8 without an expected type, and an array where one is expected. `name` is written as for [`#build:flag`](#buildflag). The text is empty for every option that the build doesn't set, including one that nothing else mentions, so a program can't tell such an option from one that is set to an empty text. Flags and options are separate, so setting the flag `backend` doesn't set the option `backend`.

```aoo
if #build:option("backend") == "metal" { import module app:metal as backend; }
else { import module app:vulkan as backend; }
```

## `#error`

`#error(pieces...)` makes the compilation fail with a message of the program. The message is made of the pieces, which are joined without anything between them. There can be any number of them, including none, and each piece is one of these:

1. A compile-time known `u8[]` or `u8[N]`, such as a string literal or the name of a type or a field, which gives its text as it is ([Encoding](lexical.md#encoding), [Reflection items](reflection.md#reflection-items)).
2. Another compile-time known value of a primitive type, such as `42` or `true`. A character literal is an integer, so it gives a number ([Character literals](lexical.md#character-literals)).
3. A compile-time known value of an enum with a tag, which gives the name of its variant.
4. A type or a trait, which gives its name as it's written in code, with its comptime arguments, such as `Array<u8*>`.
5. A formatted string, which supplies its text and its interpolations as pieces, in order ([Formatted strings](lexical.md#formatted-strings)). Each interpolation is a piece of one of the kinds above, so `f"{T} has no order"` and `T, " has no order"` give the same message.

A list expansion can supply pieces, as in `#error("unsupported: ", ...Ts)` ([List expansion](compile-time.md#list-expansion)). Anything else is a compile error. The exact text of the pieces of rules 2 to 4 isn't specified, because it's only meant to be read by people. If the message is empty, as in `#error()` and `#error("")`, the compiler shows a text of its own instead.

The expression has the type `^`, so it can be written where a value of any type is expected ([NoReturn type](types.md#noreturn-type)). It's a compile error with this message wherever it's compiled:

1. In the body of a parametric declaration, it's reported for each instantiation that contains it, and not if there's none ([Checking parametric declarations](compile-time.md#checking-parametric-declarations)).
2. In a branch or an arm that a compile-time `if` or `match` discards, it does nothing ([Compile-time `if`](compile-time.md#compile-time-if), [Compile-time `match`](compile-time.md#compile-time-match)).
3. Everywhere else, it's always reported, even if the code around it would never run.

It can also be written at the top level of a file, followed by `;`, which is useful in a branch of a top-level `if` ([Top-level `if`](program.md#top-level-if)), and in place of a type that an alias selects ([Selecting the type of an alias](types.md#selecting-the-type-of-an-alias)).

```aoo
u64 hashOf<type T>(T value) {
    if Hash in T { return value.hash(); }
    else { #error(T, " doesn't implement `Hash`."); }
}

if #target:os == Windows { import module app:windows as platform; }
else if #target:os == Linux { import module app:linux as platform; }
else { #error("This program doesn't support ", #target:os, "."); }
```

## `#error_if`

`#error_if(condition, pieces...)` makes the compilation fail if `condition` is `true`. `condition` must be a compile-time known condition ([Compile-time known expressions](compile-time.md#compile-time-known-expressions)), and the pieces are those of [`#error`](#error). `#error_if(condition, pieces...);` is the same as `if condition { #error(pieces...); }`, so wherever it's written, the pieces only need to be syntactically valid if the condition is `false`, while the condition is always checked. The expression has the type `void`. If the message is empty, as in `#error_if(condition)` and `#error_if(condition, "")`, the error reports the condition.

It can also be written at the top level of a file, followed by `;`. Its condition can use the names of the file there, unlike the condition of a top-level `if`, because it doesn't choose any declarations.

```aoo
type Header {
    u32 magic;
    u32 size;
}

#error_if(Header:type:size != 8, "`Header` must have 8 bytes, but it has ", Header:type:size, ".");

void store<type T>(T value) {
    #error_if(T:type:needs_destroy, T, " can't be stored, because it owns something.");
    #error_if(!(Clone in T)); // The error reports the condition.
}
```

## `#target`

The compiler module `#target` describes the platform that the program is compiled for. Its values are compile-time known prvalues, like literals ([Places and prvalues](expressions.md#places-and-prvalues)), and each has an enum type of `#target`:

| Value | Type | Variants |
|---|---|---|
| `#target:arch`, the processor architecture | `#target:Arch` | `X86_64`, `Aarch64` |
| `#target:os`, the operating system | `#target:Os` | `Windows`, `Linux` |
| `#target:c_library`, the C library | `#target:CLibrary` | `Ucrt`, `Glibc` |

The enums are used like enums declared in the program ([Enums](types.md#enums)), so a variant is written `#target:Os:Windows`, or `Windows` where its enum is the expected type, and a name that isn't a variant is a compile error. Variants are added for new targets, so code that handles every variant of one of these enums may need a change then.

The values are used in a compile-time `if` or `match` ([Compile-time `if`](compile-time.md#compile-time-if), [Compile-time `match`](compile-time.md#compile-time-match)), in the condition of a declaration ([Conditional declarations](compile-time.md#conditional-declarations)) and in a top-level `if`, which chooses the declarations and the imports of a file ([Top-level `if`](program.md#top-level-if)). The width of an address is given by `usize:type:size` ([`type` items](reflection.md#type-items)).

```aoo
usize pageSize() {
    if #target:os == Windows { return 4096; } // OK: Only this branch is compiled on Windows.
    else { return queryPageSize(); }
}
```

## Not yet specified

- `#restrict`, a modifier that promises that a pointer isn't aliased, which every compiler accepts and may ignore.
- `#volatile:read(p)` and `#volatile:write(p, value)`, which access memory without being removed, merged or reordered with each other.