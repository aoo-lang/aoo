<img alt="AOO logo" width="150" src="resources/manul-512.png" />

# AOO

A programming language for Pallas's cats (manuls), and for any other model with a small context window and few active parameters, like the human brain.

AOO is NOT memory safe. Thanks for asking.

## Goals

1. Modernize C. No more bizarre, ancient issues that make you feel like you're excavating a dinosaur fossil.
2. Debloat C++. No more things implicitly blowing up the world, no more 50k lines of code (or compiler error message), and no more undefined behavior lurking in everyday code.
3. Unsafe-ize Rust. The world is full of unsafe things, and we need to embrace them. Let the strong LLMs write Rust and ship the boring parts. WE want to play with the unsafe world and have fun with it.
4. Make programming fun for humans and cats, because we are adorable and we deserve it. Honk!

## Example

```aoo
import std:io:println;

type Cat {
    // A C++-style `public:` section works too.
    public u8[] name;
    public u32 naps;

    // Destructor.
    ~self { println(f"{self.name} went home."); }
}

// Prints every field of a value, without macros.
// Generics need no `template` boilerplate, and `T` is deduced from the argument.
void show<type T>(T value) {
    // Reflection is ordinary code: this loops over the fields of `T`, unrolled at compile time.
    for auto field in T:type:fields {
        // f-strings are split at compile time, so no format string is parsed at runtime.
        println(f"{field:name} = {value.(field)}");
    }
}

u16 nap(Cat! cat) {
    // return cat.naps++; // Error: `++` returns `void`, so there is no old or new value to guess.
    cat.naps++;
    // Narrowing needs a cast, and the last expression is never returned implicitly.
    return cat.naps as u16;
}

// `Cat`'s `~self` runs when this function ends.
void adopt(~Cat cat) {}

i32 main() {
    Cat! cat = {name = "Mochi", naps = 0}; // `!` means mutable.
    show(cat);   // `show` can only read `cat`. Same as `show<Cat>(cat)`.
    nap(cat!);   // `nap` can change it.
    adopt(~cat); // `adopt` takes it away.
    // show(cat);   // Error: `cat` is gone.
    return 0;
}
```

## Philosophy

- **Check what's free, trust the programmer with the rest.** AOO is C with ownership checks, not Rust without lifetimes. The compiler checks moves, destruction and mutable access wherever that costs no expressiveness. Pointers are plain, unchecked addresses, and what you do through them is your business.
- **No references.** C++ references are like the wiring in your walls: touch one and you'll probably get a shock you never saw coming. Rust lifetimes cost a human brain too much. In AOO, data is held by values and pointers, nothing else. Parameters are views of their arguments, but they can't be returned or stored, so they never dangle.
- **Visible at the call site.** `x!` grants mutable access, and `~x` hands `x` over to be moved away or destroyed. Nothing is mutated or moved behind your back.
- **The last developer holds all the power.** Privacy guards against accidents, not against a developer who deliberately reaches in. There is always a way around hiding, but it is too verbose to use by accident.
- **Few rules, few symbols.** There is one way to do each thing: no overloading, no exceptions, no templates. Assignment and `++` produce `void`, so bizarre things like `c++ + ++c` and `if (x = y)` simply don't exist.
- **A clear line between the language and the library.** Whatever the compiler does has syntax of its own, and no library name pretends to be a language feature. The standard library is ordinary code that you can rewrite or replace.
- **No surprises from the compiler.** Whether a program compiles depends on fixed rules, not on how clever the optimizer is. Globals have no initialization order to get wrong. Even the build script is plain AOO code.

## Status

AOO is in early development. The compiler, `aoo`, turns `.aoo` files into native programs on Windows x64, but it does not implement the whole language yet.

The language is defined in [specs/](specs/README.md).
The standard library lives in [std/](std/).

```powershell
.\aoo.exe main.aoo
```