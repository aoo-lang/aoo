<img alt="AOO logo" width="150" src="resources/manul-512.png" />

# AOO

A programming language for Pallas's cats (manuls), and for any other model with a small context window and few active parameters, like the human brain.

AOO is NOT memory safe. Thanks for asking.

## Goals

1. Modernize C. No more bizarre, ancient issues that make you feel like you're excavating a dinosaur fossil.
2. Debloat C++. No more things implicitly blowing up the world, no more 50k lines of code (or compiler error message), and no more undefined behavior lurking in everyday code.
3. Unsafe-ize Rust. The world is full of unsafe things, and we need to embrace them. Let the strong LLMs write Rust and ship the boring parts. WE want to play with the unsafe world and have fun with it.
4. Make programming fun for humans and cats, because we are adorable and we deserve it. Honk!

## Philosophy

### Check what's free, trust the programmer with the rest

AOO is C with ownership checks, not Rust without lifetimes. The compiler checks everything it can check without costing expressiveness: moves, voiding, destruction and mutable access for every local, parameter and global that is reached without a dereference. Any check that would forbid programs you might reasonably want to write is left to you. Pointers are plain, unchecked addresses, and what you do through them is your business.

### No references

C++ references are like the wiring in your walls. On parameters they're everywhere, and you can't write a function without them; everywhere else they're rare, but touching one will probably get you a shock you never saw coming. Rust references are safe, but their lifetimes cost a human brain too much. AOO has neither. Data is held by values and pointers, nothing else.

Parameters are the one controlled exception. A parameter is a view of its argument: the compiler decides whether it is passed by value or by address, and you never need to know which. Views only flow downward, into callees, loop bodies and `match` arms. They are never returned, stored or bound to a variable, so they can never dangle. Frankly this is only a small convenience so you don't have to write `&`, `*` or `->` all the time like in C.

### Visible at the call site

You can tell what a call does to your variables by reading the call. `x!` grants mutable access, and `~x` hands `x` over to be voided (moved away or destroyed). Nothing is mutated or moved behind your back. `!` is always mutability and always postfix; `~` is always voiding and always prefix.

### The last developer holds all the power

Like C and C++, AOO trusts the programmer who is writing the code RIGHT NOW. Privacy guards against accidents, not against a developer who deliberately reaches in. There is always a way around hiding, but it takes deliberately verbose syntax, so nobody uses it by accident.

### Few rules, few symbols

Before AOO gets a new rule, it asks whether an existing rule already covers the case. Special cases are folded into general constructs, the symbol budget is tight, and there is one way to do each thing.

- No overloading. A name means one declaration.
- No exceptions. A panic aborts the program, and failures are ordinary enum values handled with `else`.
- Effects aren't values. Assignment, `++`, `--` and `~x` produce `void`, so those bizarre `c++ + ++c`, `x = y = z` and `if (x = y)` simply don't exist.
- Parametric code uses compile-time parameters and reflection, not templates.

### A clear line between the language and the library

AOO works hard to keep two things apart. The language is what the compiler does: it is fixed, and you can't change it. The standard library is there for your convenience: it's ordinary code, and you can rewrite or replace any part of it whenever you like.

Learning a language is hardest when the two are mixed up. C++ is the famous example: its `std` is full of black magic. `std::move` looks like an operation but is just a cast, `std::initializer_list` is a library type that the compiler builds out of braces, and many type traits can't be written in C++ at all.

So in AOO, whatever the compiler does has syntax of its own. A destructor is a `~self {}` block, not an implementation of a trait with a magic name. No library name pretends to be a language feature, and no language feature hides behind a library name. Where a language rule does depend on a standard-library item, the specification names it explicitly.

### No surprises from the compiler

Whether a program compiles doesn't depend on how clever the compiler is: what is compile-time known is decided by fixed rules, not by optimization. Globals are initialized with compile-time known values, so there is no initialization order to get wrong and no destruction order at exit. Even the build script is plain AOO code.

## Status

The frontend is a header-only C++23 library under `src/frontend/`, entered through `frontend.hpp`. `syntax/` lexes, parses and lowers to an AST, `resolve/` resolves modules, imports and names across files, and `types/` runs type checking for signatures, initializers, calls and returns. Free functions with ordinary `type` parameters accept explicit type arguments and deduce omitted ones from runtime arguments and the expected return type. Each concrete signature and checked body appears in `--emit types` under the defining file’s `instances`. Unsuffixed numeric literals are evaluated exactly and converted once their context supplies a type. MIR supports ownership analysis and native code generation for Windows x64. The specification lives in [specs/](specs/README.md).

Use `export "C"` on a top-level function to expose its name to a C caller. For example, `export "C" i32 twice(~i32 value) => value + value;` can be compiled with `aooc -c twice.aoo` and linked with a C file declaring `int twice(int);`. Captureless functions and lambdas with C-compatible signatures can also be passed as callbacks.

The development compiler loads [std/](std/) automatically. An installation places these same files under `lib/aoo/std/` beside the `bin/` directory. The library provides string output through `std:io`, user panics through `std:panic`, allocation through `std:mem`, and the `std:iterator:Step` enum.

Exact arithmetic uses imath from the LLVM submodule, which CMake builds into `aooc`. Unicode identifiers and NFC validation use ICU: the Windows SDK's copy on Windows, the `uc` development package elsewhere.

`aooc` checks all given files as one program. Pass `.aoo` files or source directories positionally. A `.h` input supplies C declarations to every program module, with `-I DIR` and `-D NAME[=VALUE]` controlling preprocessing. Pass `.obj` and `.lib` files directly or use `-L DIR` and `-l NAME` to link libraries. Use `--no-std` or repeat `--no-std-module MODULE` to replace shipped modules; each file's module name comes from its `module` declaration. `--literal-code CODE` accepts inline source. Repeat it to join snippets with a newline. Without output options, `aooc` writes an executable. Repeat `--emit KIND[=PATH]` to request several outputs in one compilation. The JSON Lines kinds are `token`, `cst`, `ast`, `names`, `types` and `mir`. Each stream starts with a version header described in [schemas/](schemas/README.md). The native kinds are `ir`, `asm`, `obj` and `exe`. Text defaults to stdout. Objects and executables default to the first input stem, or `a` for literal code. Use `-c` for `--emit obj` and `-o FILE` for a single output lacking an explicit path. Each `tools/test_*.py` takes the `aooc` path as its argument.

```powershell
.\aooc.exe main.aoo libraries
.\aooc.exe --emit types --literal-code 'T id<type T>(T x) => x; u8 a = id(255); u16 b = id<u16>(300);'
python -B tools/test_types.py out/windows-x64-debug/aooc.exe
```