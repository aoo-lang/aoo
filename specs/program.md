# Program structure

This chapter defines how a program is divided into files and modules, what the top level of a file can contain, and how names from other modules are imported.

## Modules

The `module` keyword declares the module a file belongs to. A module declaration can only appear as the first tokens of a file: the `module` keyword followed by a module identifier or a module path, as in `module app;` or `module app:stats;`. A module declaration anywhere else is a compile error.

A file can have no module declaration, in which case it can only be used as the main entry point of an executable. Such a file belongs to the root module of the executable. The root module has no path, so nothing can import it, and an executable can have only one file without a module declaration. That file declares the entry point of the executable ([Entry point](#entry-point)).

The files of a program are the files that the build gives to the compiler. The build is either the command line of the compiler, which gives the files it lists, or a build program, which is an AOO program that uses the build interface of the standard library and decides which files are compiled. A build program is itself compiled with the standard library that comes with the compiler, because the standard library of the program it builds is one of the things it decides ([Standard library](#standard-library)). Which module a file belongs to is decided only by its module declaration, not by the name or the directory of the file, and a module is made of all the files that declare it. A module path such as `app:stats` is a name, and its parts don't have to correspond to directories.

Modules are the only way to group declarations under a name. A type or enum body can't contain nested types, enums or traits ([Compound types](types.md#compound-types)).

## Standard library

The standard library is made of the modules whose paths begin with `std`, such as `std:io` and `std:container`. They're ordinary modules: the build gives their files to the compiler like the other files of the program ([Modules](#modules)), and nothing in the language reserves the name `std`. By default, the build gives the files of the standard library that comes with the compiler. It can give other files instead, for all of its modules or for some of them, so a program can use its own implementation of the standard library. A file of the program that declares a `std` module belongs to that module like any other file that declares it.

The language depends on one declaration of the standard library: the enum `std:iterator:Step<Y, R>`, which is the result of resuming an iterator ([Iterator values](types.md#iterator-values)). It must have the comptime parameters `type Y` and `type R`, the success variant `Yielded(Y)` and the failure variant `Returned(R)`, in an `else:` section ([Failure variants](types.md#failure-variants)). If the standard library given to the compiler doesn't declare it in this form, resuming an iterator by calling it, as in `g()`, is a compile error at the call. Nothing else in the language needs it: an iterator-based loop resumes its iterator without producing a `Step` ([Iteration](statements.md#iteration)).

```aoo
module std:iterator;

export enum Step<type Y, type R> { // OK: The form that resuming an iterator needs.
    Yielded(Y),
else:
    Returned(R),
}
```

## Entry point

The entry point of an executable is a function declared as `i32 main()` in the file without a module declaration ([Modules](#modules)). Running the executable calls `main`, and its return value becomes the exit code of the process; how the operating system receives the code depends on the platform. Declaring `main` with another signature in that file is a compile error.

`main` takes no parameters. The command-line arguments and the environment variables of the process are provided by the standard library, which only reads them when the program asks for them.

```aoo
i32 main() { // OK
    return 0;
}
```

## Top-level declarations

The top level of a file contains only declarations: the module declaration, imports, types, enums, traits, functions and global variables ([Global variables](#global-variables)). Statements, such as an assignment, a call, a loop or voiding a place with `~place;`, can only be written in a function body.

A top-level declaration is visible in the whole module, whatever the order of declarations and whichever file of the module it's in. Other modules can import it only if it's declared with `export` ([Exports](#exports), [Imports](#imports)).

## Paths

A single colon `:` is the declaration traverser, while `.` is the member access operator. No trivia is allowed on either side of `:` in a path, so `std : io` isn't a path. A path such as `std:container:String` or `String:new` reaches a declaration through the modules and declarations that contain it, while `text.len()` calls a member function on a value.

A field, a member function or an enum variant has no members of its own. In a path like `T:x`, where `x` is a field, a member function or a variant of `T`, nothing declared in code can follow `x`.

## Imports

Only explicitly exported items and whole modules are visible to import. A module can't be written with `export`, because modules are always visible to import.

An import names an item by its path, as in `import std:container:String;`. Importing a whole module requires the `module` keyword, as in `import module std:io;`. It only saves writing the full path of the module, and doesn't import the names declared in the module.

`import path:*` imports every directly exported name from `path`. `import path:**`, whose two `*` are written without trivia between them, recursively imports every exported name from `path`, from all of its direct descendant modules, and so on. The recursion is unbounded and transitive.

> Note: The compiler has to detect cycles while it imports recursively. The lexer doesn't have to read `**` as one token; the parser can combine two `*` tokens into a recursive import.

An import can give an imported name a local alias with `as`, as in `import std:container:Array as Arr;`. There is no separate alias keyword.

More than one item can be imported from the same path in a single import with curly braces, as in `import std:{io:print, container:String};`:

1. The braces can only appear in the last segment of an import path.
2. They can be nested to import from submodules, as in `import path:{item1, module1:{item2, item3}};`.
3. An item in the braces can have an alias with `as`.
4. An item in the braces can't be `*` or `**`.
5. Braces around a single item are a compile error, to keep the code style consistent.

A path that starts with `"C"` names a declaration of C headers, and it's imported in the same way, as in `import "C":strlen;` ([Importing C declarations](c-interop.md#importing-c-declarations)).

An import, including its aliases, only takes effect in the file it's written in. The other files of the same module don't see the names it imports and need their own imports. This differs from the top-level declarations of a module, which are visible in all of its files ([Top-level declarations](#top-level-declarations)). Importing a name that is the same as the name of a top-level declaration of the module is a compile error, in whichever file of the module that declaration is.

```aoo
import std:io:*; // OK
import std:container:Array as Arr; // OK
import module std:io; // OK
import std:io; // Error: `io` is a module. Use `import module std:io`.
import path:{item1 as alias1, item2, module1:{item3, module2:*}}; // OK
import path:{item1}; // Error: Only one item found in `{item1}`. Remove the curly braces.
export module aa; // Error: Modules cannot be explicitly written to export.
```

## Exports

`export` is written before a top-level declaration to let other modules import it ([Imports](#imports)), as in `export type SharedPtr<type T> { ... }` or `export u64 limit = 1000;`. It can be written before a type or enum declaration block, a trait, a function, a global variable, a type alias, a trait alias and a parametric constant. A declaration without `export` can only be used inside its own module. `export "C"` written before a function also gives C code a symbol for it ([Exporting functions to C](c-interop.md#exporting-functions-to-c)).

A type or an enum declared in several declaration blocks is exported if its blocks are written with `export`, and either all of them or none of them must be ([Declaration blocks](types.md#declaration-blocks)).

`export` can't be written before a module declaration, an import, a trait implementation or a member of a type or a trait. Modules are always visible to import, a trait implementation can be used wherever both its trait and its type are visible ([Trait implementations](traits.md#trait-implementations)), and the visibility of members is set with `public` and `private` ([Visibility](types.md#visibility)).

### Re-exports

A re-export makes a declaration of another module importable from the current module under the same name. It's written like an import with `export` instead of `import`, as in `export std:container:String;`, and then other modules can import it as `import app:String;`. More than one name can be re-exported with curly braces, following the rules of imports, as in `export std:container:{String, Array};`, and `export path:*;` re-exports every name that `path` exports directly. `export path:**;`, `export module` and an alias with `as` are compile errors.

A declaration of C headers can be re-exported in the same way, as in `export "C":strlen;`, so that other modules can import it from the current module ([Importing C declarations](c-interop.md#importing-c-declarations)). It's told apart from `export "C"` before a function by the `:` after `"C"` ([Exporting functions to C](c-interop.md#exporting-functions-to-c)). `export "C":*;` is a compile error, like `import "C":*;`.

A re-export is a top-level declaration of the current module, so the name is visible in every file of the module, and importing the same name in one of its files is a compile error ([Imports](#imports)). It doesn't make a new declaration: the re-exported name refers to the original declaration, so `app:String == std:container:String`, and reflection gives the module of the original declaration ([`type` items](reflection.md#type-items)). The re-exported declaration must be visible to the current module.

```aoo
module app;

export std:container:String; // OK
export std:io:{print, read}; // OK
export std:io:*; // OK
export std:container:**; // Error: A re-export can't be recursive.
export std:container:Array as Arr; // Error: A re-export keeps the name of its declaration.
import std:container:String; // Error: `String` is already a top-level declaration of `app`.
export trait Clone in Point {...} // Error: A trait implementation isn't exported.
```

## Global variables

A variable declared at the top level of a file is a global variable. A global variable exists for the whole run of the program: it already holds its initial value before any code of the program runs, and it's never destroyed, not even when the program ends.

The initial value of a global variable must be a compile-time known expression ([Compile-time known expressions](compile-time.md#compile-time-known-expressions)). As a result, the initial value never depends on the order in which modules are loaded, and no code can see a global variable before it's initialized. Because a function call is never compile-time known, `String name = String:new("");` isn't a valid global variable. A global that needs a value computed at run time can be a nullable pointer that the program sets once it starts, as in `Config*?! config = void;`.

A global variable can be declared mutable, as in `u64! counter = 0;`, and then assigned in any function that can see it. It can't be voided ([Moving and voiding](ownership.md#moving-and-voiding)), and a pointer to a place in a temporary scope can't be stored into it ([Pointer safety](ownership.md#pointer-safety)). Taking its address doesn't restrict it any further, because it's never voided anyway, and the pointer to the variable stays valid for the whole run of the program.

A global variable declared without `export` can be used only inside its own module, in any of the files of that module. With `export`, other modules can also import it ([Imports](#imports)). The body of a lambda uses global variables without capturing them ([Lambdas and captures](functions.md#lambdas-and-captures)).

```aoo
module app:stats;

u64! requests = 0;
export u64 limit = 1000;
u8[4] magic = u8[4] [1, 2, 3, 4];
String banner = String:new(""); // Error: A global variable needs a compile-time known initial value.

void handle() {
    requests += 1; // OK
    ~requests; // Error: Global variables cannot be voided.
}
```

## Holes

`...` written as the whole content of a body marks a hole: a part of the program that is elided, such as a function that isn't written yet or a declaration whose details don't matter to the surrounding code. Whitespace and comments around the `...` are allowed. A hole can be written in these places:

1. A block, written `{...}`, such as the body of a function, a lambda, a `match` arm or a loop. The block has type `^` ([NoReturn type](types.md#noreturn-type)), so it satisfies any return type or expected value.
2. The body of a type, enum or trait declaration block, such as `type Table {...}`, `type Pair [...]`, `enum Token {...}` or `trait Shape {...}`. The members declared in that block are unknown. Other declaration blocks of the same type aren't affected ([Compound types](types.md#compound-types)).
3. The initializer list of a value construction, written `Type {...}` or `Type [...]` ([Value construction](expressions.md#value-construction)). The expression is a value of `Type` whose fields are unknown.

A hole is always a compile error, in every build, because the elided part has nothing to generate code from. The error is reported once, at the hole, and doesn't cascade: analysis continues as if the hole were filled with something valid. Code that relies on what a hole leaves unknown, such as accessing a field or calling a method of a type whose body is a hole, isn't reported. In the design tests under `tests/`, the `// OK` and `// Error` expectation of a line describes its behavior apart from the errors of its holes.

A hole isn't an expression. `...` can't be used on its own as an operand, an argument, an initializer, or a statement next to other statements, so `u8 x = ...;`, `f(...)` and `{ prepare(); ... }` are compile errors. This keeps a hole apart from the other uses of `...`: the spread `...existingValue` ([Value construction](expressions.md#value-construction)) precedes its operand, a list expansion like `args...` ([Parameter packs](compile-time.md#parameter-packs)) follows a complete item, a fold like `Ts | ...` ([Parameter packs](compile-time.md#parameter-packs)) is the right operand of a binary operator, and a hole is the only thing between the brackets of its body.