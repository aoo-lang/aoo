# Program structure

This chapter defines how a program is divided into files and modules, what the top level of a file can contain, and how names from other modules are imported.

## Modules

The `module` keyword declares the module a file belongs to. A module declaration can only appear as the first tokens of a file: the `module` keyword followed by a module identifier or a module path, as in `module app;` or `module app:stats;`. A module declaration anywhere else is a compile error.

A file can have no module declaration, in which case it can only be used as the main entry point of an executable. Such a file belongs to the root module of the executable. The root module has no path, so nothing can import it, and an executable can have only one file without a module declaration. That file declares the entry point of the executable ([Entry point](#entry-point)).

The files of a program are the files that the build gives to the compiler. The build is either the command line of the compiler, which gives the files it lists, or a build program, which is an AOO program that uses the build interface of the standard library and decides which files are compiled. A build program is itself compiled with the standard library that comes with the compiler, because the standard library of the program it builds is one of the things it decides ([Standard library](#standard-library)). Which module a file belongs to is decided only by its module declaration, not by the name or the directory of the file, and a module is made of all the files that declare it. A module path such as `app:stats` is a name, and its parts don't have to correspond to directories.

Every prefix of a module path is a module too, and the modules whose paths continue it by one name are its submodules. If the files of a program declare `std:io` and `std:container`, then `std` is a module whose submodules are `io` and `container`, even if no file declares `module std;`. Such a module has no declarations of its own, and it can be imported like any other module ([Imports](#imports)).

Modules are the only way to group declarations under a name. A type or enum body can't contain nested types, enums or traits ([Compound types](types.md#compound-types)).

## Standard library

The standard library is made of the modules whose paths begin with `std`, such as `std:io` and `std:container`. They're ordinary modules: the build gives their files to the compiler like the other files of the program ([Modules](#modules)), and nothing in the language reserves the name `std`. By default, the build gives the files of the standard library that comes with the compiler. It can give other files instead, for all of its modules or for some of them, so a program can use its own implementation of the standard library. A file of the program that declares a `std` module belongs to that module like any other file that declares it.

The language depends on one declaration of the standard library: the enum `std:iterator:Step<Y, R>`, which is the result of resuming an iterator ([Iterator values](types.md#iterator-values)). It must have the comptime parameters `type Y` and `type R`, the success variant `Yielded(Y)` and the failure variant `Returned(R)`, in an `else:` section ([Failure variants](types.md#failure-variants)). If the standard library given to the compiler doesn't declare it in this form, resuming an iterator by calling it, as in `g()`, is a compile error at the call. Nothing else in the language needs it, because an iterator-based loop resumes its iterator without producing a `Step` ([Iteration](statements.md#iteration)).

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

A program can also be built as a static or dynamic prebuilt library instead of an executable. A prebuilt library has no entry point, so every file of the program needs a module declaration. Code outside the program calls it through functions exported to C ([Exporting functions to C](c-interop.md#exporting-functions-to-c)).

```aoo
i32 main() { // OK
    return 0;
}
```

## Top-level declarations

The top level of a file can contain a module declaration, imports, re-exports, visibility sections, types, enums, traits, trait implementations, functions, aliases, parametric constants, global variables ([Global variables](#global-variables)), top-level `if`s ([Top-level `if`](#top-level-if)), and `#error` and `#error_if` ([`#error`](compiler-identifiers.md#error), [`#error_if`](compiler-identifiers.md#error_if)). Other statements, such as an assignment, a call, a loop or voiding a place with `~place;`, can only be written in a function body.

A name declared at the top level or bound by an import is visible throughout the file, even before the declaration or import. A visibility section affects which other files can use a declaration, as described below.

### Visibility of top-level declarations

A type or enum declaration block, a trait, a function, a global variable, a type alias, a trait alias and a parametric constant at the top level can be written with one of the keywords `private`, `public` and `export`, which decides where else than in its own file the declaration can be used:

| Written with | Can be used in |
|---|---|
| `private`, or none of the three outside a `public:` section | its own file |
| `public`, or no keyword in a `public:` section | the other files of its module too |
| `export` | the other files of its module and other modules too ([Exports](#exports)) |

`export` includes what `public` gives, so only one of the three can be written: `export public` and `private export` are compile errors. They can't be written before a module declaration, an import or a trait implementation, and `public` and `private` can't be written before a re-export either ([Re-exports](#re-exports)). A declaration before the first section is private unless it has a keyword.

`public:` and `private:` can also be written at the top level as sections, like in the body of a type ([Visibility](types.md#visibility)). The section sets the visibility of the top-level declarations that follow it until the next section or the end of the file. A keyword written before a declaration takes precedence over the section. There is no `export:` section, so `export` is written before each exported declaration, also inside a section, or the declaration is exported by a re-export as below. Imports, re-exports and trait implementations have no visibility and don't end a section. The module declaration has no visibility either and must still come first, before any section ([Modules](#modules)).

```aoo
module app;

import std:io:print;

type Cache {...} // OK: Private, because it's before the first section.

public:

type Point {...} // OK: Public.
export type Circle {...} // OK: The keyword takes precedence over the section.
trait Area in Point {...} // OK: A trait implementation has no visibility, and the section doesn't apply to it.

private:

i32 helper() => 0; // OK: Private.
public i32 shared() => 1; // OK: Public.
export: // Error: There is no `export:` section. Write `export` before each declaration.
```

A public declaration can also be exported by a re-export in any file of its module, as in `export module:count;` ([Re-exports](#re-exports)). It's then an exported declaration wherever these rules speak of one, as if it were written with `export`, but other modules know it only by the names that its re-exports give. So a module can list everything that it exports in one file, while the declarations in its other files are written with `public`.

Only the file that contains a declaration can use its name directly. Another file of the module reaches a public or exported declaration in one of two ways:

1. With `module:name`, where `module` stands for the module of the file, as in `module:count` ([Paths](#paths)).
2. With an import, as in `import math:count;` in a file of the module `math`, after which `count` can be written directly ([Imports](#imports)).

So the names that can be written directly in a file come only from the file itself, and a declaration added to another file never collides with them, unless the file imports it with `*`.

Private declarations of different files are independent of each other, even if the files belong to the same module and the declarations have the same name. A private declaration can also have the name of a public or exported declaration of another file. Two public or exported declarations of a module can't have the same name, unless they're declaration blocks of one type or enum ([Declaration blocks](types.md#declaration-blocks)).

```aoo
// a.aoo
module math;

i32 helper() => 1; // OK: Used only in `a.aoo`.
public i32 shared() => 10; // OK
export i32 first() => helper() + shared(); // OK
export public i32 both() => 0; // Error: `export` already includes what `public` gives.
```

```aoo
// b.aoo
module math;

import math:first; // OK: `first` can be written directly in this file.

i32 helper() => 2; // OK: Not the `helper` of `a.aoo`.
i32 shared() => 20; // OK: A private declaration. `module:shared` is still the one of `a.aoo`.
export i32 second() => helper() + shared() + first(); // OK: `33`, with the `helper` and the `shared` of `b.aoo`.
```

```aoo
// c.aoo
module math;

i32 third() {
    i32 shared = module:shared(); // OK: The local variable doesn't collide with the function, whose name isn't in scope here.
    i32 value = first(); // Error: `first` isn't a name in scope. Write `module:first()` or import it.
    return shared + module:helper(); // Error: Both functions named `helper` are private to their files.
}
```

```aoo
// main.aoo
import math:first; // OK
import math:shared; // Error: `shared` is public, so it can be used only in `math`. Only exported declarations can be imported by other modules.
```

### Top-level `if`

An `if` at the top level of a file chooses which declarations the file contains, for example depending on the target platform. It's written like an `if` statement whose branches are blocks, with an optional `else`, which can be followed by another `if` ([`if`](statements.md#if)). A branch can contain everything that the top level can, including imports, re-exports, trait implementations, other top-level `if`s and `#error`, which reports a target that the file doesn't support, but not a module declaration.

```aoo
module app:c;

if #target:c_library == Ucrt {
    import "C":_errno;
    public i32 errno() => *_errno()??;
} else {
    import "C":__errno_location;
    public i32 errno() => *__errno_location()??;
}
```

The condition is made only of compiler identifiers ([Compiler identifiers](compiler-identifiers.md)), literals, operators and grouping parentheses, and must be a compile-time known `bool` ([Compile-time known expressions](compile-time.md#compile-time-known-expressions)). It can't use any other name, because the names of the file are only known once its declarations are chosen. The only exception is a variant written without its enum in a comparison, like `Ucrt` above, which is always looked up in the enum and never in the file ([Comparison operators](expressions.md#comparison-operators)).

The declarations of the taken branch belong to the file as if they were written in place of the `if`, so they're visible throughout the file. The other branches only need to be syntactically valid: their declarations don't exist, and their imports aren't resolved, so they can name modules and C declarations that the target doesn't have. They can also contain compiler identifiers that the compiler doesn't provide ([Identifiers in discarded branches](compiler-identifiers.md#identifiers-in-discarded-branches)). Different branches can therefore declare the same name.

The section that applies before an `if` also applies at the start of each branch ([Visibility of top-level declarations](#visibility-of-top-level-declarations)). A section written in a branch ends with the branch.

### Types in the interface of a declaration

A top-level declaration can't expose a type or a trait that is less visible than the declaration itself, where `private` is less visible than `public` and `public` less than `export`. So the interface of a public declaration can't mention a private type or trait, and the interface of an exported one can mention only exported ones. Otherwise, code could get values of a type that it can't name. The interface of a declaration is made of:

1. The parameter types and the return type of a function, including the yield type of a generator function.
2. The type of a global variable or a parametric constant.
3. The type or the traits that an alias stands for, including every type that it can select ([Selecting the type of an alias](types.md#selecting-the-type-of-an-alias)).
4. The public fields, the public member functions and the operator functions of a type or an enum, and the payloads of an enum ([Visibility](types.md#visibility)).
5. The public field requirements and member functions and the operator functions of a trait.
6. The requirements and the default types of the comptime parameters of any of these ([Comptime parameters](compile-time.md#comptime-parameters)).

Nothing else belongs to the interface, such as the body of a function, a private member, the default value of a parameter or a field, or the condition of a declaration ([Conditional declarations](compile-time.md#conditional-declarations)). An exported type can therefore keep private types in its private fields, and a type that other code should pass around without looking inside is exported with private fields.

The rule is about the types themselves, not about how they're written. A type inferred with `auto` counts like a written one, and a private alias of an exported type counts as the exported type. A type made of other types, such as `Node*`, `Array<Node>` or `Node(u8)`, is as visible as the least visible of them. Built-in types, comptime parameters and C declarations can be mentioned everywhere.

The comptime arguments that other code gives aren't part of an interface, so a private type can be given to a generic function of another module. The function then handles values of the type as values of its comptime parameter, and two private types with the same name stay different types there ([Type identity](types.md#type-identity)).

```aoo
module math;

type Node { // Private to this file.
    public i32 value;
}

Node* local(Node* node) => node; // OK: Both are private.
public Node* find() {...} // Error: `Node` is private, but `find` is public. Write `public type Node` or make `find` private.
export type Alias = Node; // Error: `Alias` would let other modules name `Node`.

export type Tree {
    Node*? root = void; // OK: The field is private.
    public Node*? top(self) => self.root; // Error: `top` is a public member of an exported type.
}

public type Shared {...}
export void use(Shared shared) {...} // Error: `Shared` is public, but `use` is exported.
```

## Scopes

A name is visible in the scope it's declared in and in the scopes nested in it. The scopes of a file nest in this order:

1. The scope of the file, which holds the top-level declarations of the file and the names that the imports of the file bind ([Imports](#imports)). The declarations of the other files of its module aren't in it ([Visibility of top-level declarations](#visibility-of-top-level-declarations)).
2. The scope of a declaration, which holds its comptime parameters ([Comptime parameters](compile-time.md#comptime-parameters)) and, for a function, its receiver and runtime parameters. The comptime parameters of a type are visible in its member functions.
3. The scopes in a function body: blocks ([Blocks](statements.md#blocks)), the heads of `if` and of loops, `match` arms and lambdas.

A name can't be declared where the same name is already visible, so no declaration hides another one. A local variable, a parameter, a comptime parameter, a loop variable, a `match` binding or an unwrapping declaration that has the name of a visible local variable, parameter, imported name or top-level declaration is a compile error. An imported name that collides with another name is given a different one with `as` ([Imports](#imports)). Names declared in scopes that don't nest, such as the variables of two loops one after the other, can be the same.

Fields, member functions and enum variants aren't names in any scope, so a local variable or a parameter can have the name of a field. They're reached through a value or a path ([Paths](#paths), [Methods and receivers](functions.md#methods-and-receivers)). Statement and expansion labels share a separate label scope, and the body of a lambda doesn't see the statement labels outside it ([`break` and `continue`](statements.md#break-and-continue), [Binding pack elements](compile-time.md#binding-pack-elements)).

The body of a lambda doesn't see the local variables, receivers and runtime parameters of the enclosing scopes ([Lambdas and captures](functions.md#lambdas-and-captures)), so they don't count in it: a capture, a parameter or a local variable of a lambda can have the name of a local variable or a runtime parameter outside the lambda, as the capture `[x]` does. The comptime parameters of the enclosing declarations are visible in the body. The captures, the parameters and the local variables of one lambda can't have the same name as each other, and none of them can have the name of a comptime parameter of an enclosing declaration, an imported name or a top-level declaration, apart from the exception for modules below.

A local variable, a runtime parameter, a capture, a loop variable, a `match` binding or an unwrapping declaration can have the name of a module that the file imports with `import module` ([Imports](#imports)). Neither one hides the other, because the place where the name is written shows which one it means:

1. Directly before `:`, the name is the module, as in `path:join(a, b)`.
2. Directly before `:type` or `:enum`, the name is the variable, as in `path:type:size`. These are keywords, so a module has no member with such a name, and they begin the [reflection items](reflection.md#reflection-items) of the type of the variable.
3. Everywhere else, the name is the variable, as in `path.len()` and `type(path)`. So a static member function of its type is written `type(path):new()`.

A runtime parameter pack and a loop variable that stands for a reflection handle can't have the name of an imported module, because their items directly follow the name, as in `args:len` ([Reflection items](reflection.md#reflection-items), [Reflection handles](reflection.md#reflection-handles)). Neither can a comptime parameter or a top-level declaration.

```aoo
import std:io:print;

u64 limit = 10;

type Counter<type T> {
    public u64 value;

    public void add<type T>(self!, T amount) {...} // Error: `T` is already a comptime parameter of `Counter`.
    public void set(self!, u64 value) => self.value = value; // OK: The field `value` isn't a name in scope.
}

void run(u64 count) {
    u64! total = 0; // OK
    for auto i in 0..count { total += i; } // OK
    for auto i in 0..count { total -= i; } // OK: The first `i` isn't visible any more.
    if count > limit {
        u64 total = 1; // Error: `total` is already declared in an enclosing scope.
    }
    u64 count = 1; // Error: `count` is a parameter.
    u64 limit = 5; // Error: `limit` is a top-level declaration of the file.
    u64 print = 0; // Error: `print` is imported. Import it with another name with `as`.
    auto add = [total] u64 (u64 v) => v + total; // OK: A capture can have the name of the variable it's initialized from.
    auto twice = [total] u64 (u64 total) => total * 2; // Error: `total` is already a capture of the lambda.
}
```

```aoo
import module std:path;
import std:text:String;

void store(u8[] folder) {
    String path = path:join(folder, "today.txt"); // OK: `path:` is the module, and the variable is a `String`.
    usize length = path.len(); // OK: The variable.
    usize size = path:type:size; // OK: The size of `String`.
    String copy = path:new(""); // Error: The module `std:path` has no `new`.
    String empty = type(path):new(""); // OK
}
```

## Paths

A single colon `:` is the declaration traverser, while `.` is the member access operator. No trivia is allowed on either side of `:` in a path, so `std : io` isn't a path. A path such as `text:String` or `String:new` reaches a declaration through the modules and declarations that contain it, while `name.len()` calls a member function on a value.

A path in code starts from a name in scope ([Scopes](#scopes)): a local name, a top-level declaration of the file, an imported declaration, or a module imported with `import module`, from which the path continues through its submodules and their declarations ([Imports](#imports)). A full module path is written only in a module declaration, an import and a re-export, so nothing in another module can be reached without an import. After `import module std:text;`, the type `String` of `std:text` is written `text:String`, and `std:text:String` in code is a compile error, unless the file also imports the module `std`. Declarations of C headers are reached the same way, through an import ([Importing C declarations](c-interop.md#importing-c-declarations)).

A path in code can also start with `module:`, written without trivia, which stands for the module of the file. `module:name` reaches the public or exported declaration `name` of that module, including a re-exported one, whichever file it's in, and the path can continue from it, as in `module:Pair:new` ([Visibility of top-level declarations](#visibility-of-top-level-declarations)). It means the same in every file of the module: it never reaches a private declaration, not even one of the file itself. It doesn't reach a submodule either, which needs an import like any other module. Outside code, `module:name` is written only in a re-export ([Re-exports](#re-exports)), so `import module:name;` is a compile error.

A path can also start with a compiler identifier, such as `#target:Os`, and continue from the type or the value that it gives, as in `#target:Os:Windows` ([Compiler identifiers](compiler-identifiers.md#names-and-modules)).

A module and a declaration can have the same path ([Imports](#imports)). When a step of a path from a module reaches both a submodule and a declaration of that module with the same name, the step is an ambiguity error, whatever follows it. A path from a module reaches only the declarations that the file could import from it, so a private declaration is never one of the two, nor is a public one outside its module ([Visibility of top-level declarations](#visibility-of-top-level-declarations)). The compiler doesn't prefer either one, because then adding a submodule or an export would silently change what an existing path means. The target is chosen with an import and an alias instead, as in `import app:stats as counter;` for the declaration and `import module app:stats as flags;` for the module.

A path can also start from a value expression, which stands for its static type, as if `type(value)` were written ([Type expressions](types.md#type-expressions)): `value:name` is the same as `type(value):name`, and the value expression isn't evaluated. Like `type(value)`, the path doesn't carry a `!` at the outermost level of the type, but keeps a `?` there ([Type expressions](types.md#type-expressions)). A variable with the name of an imported module only starts a path in front of `:type` and `:enum` ([Scopes](#scopes)). So in a member function of `SharedPtr<T>` with a `self!` receiver, `self:adopt` is `SharedPtr<T>:adopt`. A pointer isn't followed: for a value `p` of type `SharedPtr<T>*`, `p:adopt` looks for `adopt` in the pointer type, which has no such member, so it's a compile error, while `(*p):adopt` names it without reading through `p`. Because the value expression isn't evaluated, the compiler emits a warning when it contains a call, as in `makeBox():wrap(5)`, whose `makeBox()` never runs. This is also how a namespace of reflection items follows a value, as in `value:type:size` ([Reflection items](reflection.md#reflection-items)). A value in a trait query at the start of a path follows the same rules, so `(Trait in value):name` is the same as `(Trait in type(value)):name` ([Trait queries](traits.md#trait-queries)).

A field, a member function or an enum variant has no members of its own. In a path like `T:x`, where `x` is a field, a member function or a variant of `T`, nothing declared in code can follow `x`.

```aoo
import module std:text;

void greet() {
    text:String name = text:String:new("AOO"); // OK: `text` is an imported module.
    std:text:String other = name; // Error: `std` isn't a name in scope. Import the module or the declaration first.
    text:String third = name:new("AOO"); // OK: `name:new` is `text:String:new`, and `name` isn't evaluated.
}
```

```aoo
// The module `app` declares `export type Stats { public u64 get() {...} }` and `export Stats stats = {};`.
// Its submodule `app:stats` declares `export u64 get() {...}`.
import module app;
import app:stats as counter;
import module app:stats as flags;

void report() {
    u64 a = app:stats:get(); // Error: `app:stats` is both the variable `stats` of `app` and the module `app:stats`. Import the one you mean with an alias.
    u64 b = counter:get(); // OK: `Stats:get`, reached through the type of the variable.
    u64 c = flags:get(); // OK: The function `get` of the module `app:stats`.
}
```

## Imports

Only explicitly exported items and whole modules are visible to import, and for the files of a module also its own public items. A module can't be written with `export`, because modules are always visible to import.

An import binds names in the scope of its file ([Scopes](#scopes)), and it binds either items or modules, never both:

1. An import without the `module` keyword imports items, which are the declarations that a module exports, including its re-exports ([Re-exports](#re-exports)), and for an import of the file's own module also its public declarations ([Visibility of top-level declarations](#visibility-of-top-level-declarations)). After `import std:text:String;`, `String` names the type.
2. An import with `module` written directly after `import` imports modules. After `import module std:io;`, `io` names the module, and `io:print` reaches the function `print` in it ([Paths](#paths)).

Every name before the last one in an import path is a module. The last one must be an item in an import without `module` and a module in an import with `module`, so `import std:io;` and `import module std:io:print;` are compile errors. A module and a declaration can have the same path, as the module `app:stats` and a declaration `stats` of the module `app`: `import app:stats;` imports the declaration and `import module app:stats;` the module. A path in code that reaches both of them is a compile error ([Paths](#paths)).

`import path:*` imports what `path` contains directly. Without `module`, these are the items that the module exports, and the public ones of the file's own module, so `import std:io:*;` imports every item that `std:io` exports. With `module`, these are the submodules of `path`, each named by the last name of its path, so `import module std:*;` imports every submodule of `std`, as `io`, `container` and so on, but not `std:container:array`. There is no import of a whole tree of modules: a module path is only a name, and the modules below a path aren't a unit that an import takes together. An import without `module` never binds a module and one with `module` never binds an item, so `import std:*;` doesn't make `io:print` a path.

An import can give an imported item or module a local alias with `as`, as in `import std:container:Array as Arr;` or `import module std:io as stdio;`. There is no separate alias keyword. `*` can't have an alias.

Curly braces import one or more items or modules from the same path in a single import, as in `import std:{io:print, text:String};` or `import module std:{io, container as box};`:

1. The braces can only appear in the last segment of an import path.
2. They can be nested to import from submodules, as in `import path:{item1, module1:{item2, item3}};`.
3. An item or a module in the braces can have an alias with `as`.
4. An item or a module in the braces can be `*` only as the last one, and only when no other one has a path, as described below. A path in the braces can end with `*`, as in `import path:{item1, module1:*}`.
5. The braces must hold at least one item or module, so `import path:{};` is a compile error. They can hold a single one: `import path:{item1};` is the same as `import path:item1;`.
6. `module` is only written directly after `import`, never in the braces, so every name that the braces import is of the same kind.

When every other item in the braces is a single name, without a path, the last item can be `*`. On its own it's the same as without the braces, so `import std:io:{*};` is the same as `import std:io:*;`. With items before it, the braces import everything that `path:*` would import, and the items before `*` change how some of it is imported: `name as other` binds it as `other` instead of `name`, and `name as void` leaves it out. So `import std:io:{print as say, readLine as void, *};` imports what `import std:io:*;` imports, except that `print` is bound as `say` and `readLine` isn't bound. With `module`, the same holds for modules, as in `import module std:{io as stdio, *};`. Each item before `*` must have `as` and must name something that `*` reaches. The same name can't appear twice before `*`, even with different aliases or with `as void` for one of them. This restriction applies only to braces ending in `*`. An item without `as` there is a compile error, because `*` already imports it, and so are a name that `*` doesn't reach and `*` in braces that also hold a path. `as void` is written only in such braces, so `import std:io:readLine as void;` and `import std:io:{print, readLine as void};` are compile errors.

A path that starts with `"C"` names a declaration of C headers, and it's imported in the same way, as in `import "C":strlen;` ([Importing C declarations](c-interop.md#importing-c-declarations)). C declarations are items only.

An import, including its aliases, only takes effect in the file it's written in. The other files of the same module don't see the names it imports and need their own imports. Importing a name that is the same as the name of a top-level declaration of the file is a compile error. The declarations of the other files of the module don't count ([Visibility of top-level declarations](#visibility-of-top-level-declarations)). An import with `*` may reach a declaration that the file itself declares under the same name, as `import math:*;` does in a file of `math`. That isn't an error, and the import doesn't bind the name again.

A file binds each name once. When two imports of a file, or one import with braces or `*`, bind the same name to different declarations or different modules, the import that binds it the second time is a compile error. Binding the same declaration or module again under the same name isn't an error. A re-export names the original declaration ([Re-exports](#re-exports)), so `import std:*;` beside `import std:text:String;`, where `std` re-exports `std:text:String`, binds `String` once. An import with `*` binds every name it reaches, whether or not the file uses it.

```aoo
import std:io:*; // OK
import std:container:Array as Arr; // OK
import module std:io; // OK
import module std:container as box; // OK
import std:io; // Error: `io` is a module. Use `import module std:io`.
import module std:io:print; // Error: `print` isn't a module. Use `import std:io:print`.
import path:{item1 as alias1, item2, module1:{item3, module2:*}}; // OK
import module path:{module1, module2 as other, module3:*}; // OK
import path:{module module1, item1}; // Error: `module` is only written directly after `import`.
import path:{item1}; // OK: The same as `import path:item1;`.
import path:{}; // Error: The braces must hold at least one item.
import std:io:{print as say, readLine as void, *}; // OK: Everything from `std:io:*`, with `print` as `say` and without `readLine`.
import module std:{io as stdio, *}; // OK
import std:io:{print as say, print as void, *}; // Error: `print` appears twice before `*`.
import std:io:{print, *}; // Error: `*` already imports `print`. Write `std:io:*`.
import path:{item1 as alias1, module1:*, *}; // Error: `*` can't end braces that hold a path.
import std:io:readLine as void; // Error: `as void` is only written before `*` in braces.
export module aa; // Error: Modules cannot be explicitly written to export.
```

## Exports

`export` is written before a top-level declaration to let other modules import it ([Imports](#imports)), as in `export type SharedPtr<type T> { ... }` or `export u64 limit = 1000;`. It can be written before a type or enum declaration block, a trait, a function, a global variable, a type alias, a trait alias and a parametric constant. A declaration without `export` can only be used inside its own module, unless a re-export of the module exports it, and only inside its own file unless it's `public` ([Visibility of top-level declarations](#visibility-of-top-level-declarations), [Re-exports](#re-exports)). `export "C"` written before a function also gives C code a symbol for it ([Exporting functions to C](c-interop.md#exporting-functions-to-c)).

All declaration blocks of a type or an enum must have the same visibility after sections and explicit keywords are taken into account ([Declaration blocks](types.md#declaration-blocks)). The type or enum is exported if all its blocks are written with `export` or if they're public and the module exports it with `export module:`.

`export` can't be written before a module declaration, an import, a trait implementation or a member of a type or a trait. Modules are always visible to import, a trait implementation has no visibility ([Trait implementations](traits.md#trait-implementations)), and the visibility of members is set with `public` and `private` ([Visibility](types.md#visibility)).

### Re-exports

A re-export makes a declaration that already exists importable from the current module, under its own name or under another one. It's written like an import with `export` instead of `import`, as in `export std:text:String;`, and then other modules can import it as `import app:String;`. With `as`, as in `export std:container:Array as Vector;`, other modules import it as `app:Vector` and can't import it as `app:Array`. One or more names can be re-exported with curly braces, following the rules of imports, as in `export std:container:{Map, Array as Vector};`, and `export path:*;` re-exports every name that `path` exports directly. Braces can end with `*` as in imports, to re-export every name that `path` exports directly except the ones renamed or left out before it, as in `export mylib:json:{Error as JsonError, dump as void, *};`. `export module` followed by a path is a compile error.

A re-export with a full path names a declaration that another module exports, directly or through its own re-exports. The path can't lead into the current module, as `export app:Point;` in `app` does: a declaration of the current module is exported with `export` written before it, or with `export module:` as below. A submodule is another module, so `export app:shapes:Point;` in `app` re-exports a declaration of `app:shapes`. A declaration of C headers is re-exported in the same way, as in `export "C":strlen;` or `export "C":strlen as c_strlen;` ([Importing C declarations](c-interop.md#importing-c-declarations)). It's told apart from `export "C"` before a function by the `:` after `"C"` ([Exporting functions to C](c-interop.md#exporting-functions-to-c)). `export "C":*;` and braces after `"C":` that end with `*` are compile errors, like `import "C":*;`.

`export module:name;`, where `module:` is written without trivia as in code ([Paths](#paths)), exports a public declaration of the current module, whichever file of the module it's in. One or more names can be written in curly braces, as in `export module:{Point, Polygon as Shape};`. Only names follow `module:`: a longer path and `*` are compile errors, also `*` as the last item in the braces, because it would export every public declaration of the module, and a private declaration is never reached, as in code. When several variables are declared together, exporting one of them this way leaves the others unchanged.

A public declaration exported this way must meet all the rules for an exported declaration ([Types in the interface of a declaration](#types-in-the-interface-of-a-declaration)). If its interface is valid for a public declaration but invalid for an exported one, the error is reported at each `export module:` that exports it, with the location of the declaration and of the offending member, if any. An error that already applies to the public declaration is reported at the declaration itself.

With `as`, `module:` can also name an already exported declaration, including one reached through a re-export. For example, after `export std:container:Array as Vector;`, the module can write `export module:Vector as List;`. Both names refer to the original `Array`. These re-exports can appear in either order and in different files of the module.

Each name given by `export module:` must add a new name to the module's exports. For a public `Point`, `export module:Point;` and `export module:Point as Position;` can appear together in either order. Repeating either one is a compile error. If `Point` is declared with `export`, only the second adds a name. In any re-export, an alias that repeats the source name is a compile error, as in `export std:io:print as print;`, which is written without `as`.

A re-export isn't a declaration, and it binds no name in the file it's written in ([Scopes](#scopes)). A file uses a re-exported declaration as it would without the re-export: through its own declaration, `module:name` or an import. So `export std:text:String;` together with `import std:text:String;` is valid, and without the import, `String` isn't a name in that file. The names that the re-exports give belong to the module: every file of the module reaches them as `module:name` or with an import of the module, like its public declarations, and other modules import them. A file can't re-export a name that one of its own top-level declarations or imports binds to a different declaration, as `export std:io:print as show;` beside `i32 show() {...}`, because `show` and `module:show` would name different declarations in that file.

A re-export doesn't make a new declaration: the name it gives refers to the original declaration, so `app:String == std:text:String` and `app:Vector == std:container:Array`. Reflection gives the name and the module of the original declaration ([`type` items](reflection.md#type-items)), and a re-exported declaration keeps the documentation written where it's declared ([Documentation comments](lexical.md#documentation-comments)).

Re-exports can reach each other, as when the module `a` writes `export b:*;` and the module `b` writes `export a:*;`. That isn't an error: a re-export never makes a declaration, so each module exports every declaration that its own exported declarations and its re-exports reach, and here `a` and `b` both export the declarations of both. A re-export of a name that only reaches other re-exports and never a declaration, as `export b:x;` in `a` and `export a:x;` in `b` with no `x` declared in either, is a compile error at each of them. Names that re-exports give are compared by the declaration they refer to. When the re-exports of a module give it one name for two different declarations, or give it the name of one of its own public or exported declarations for a different declaration, the module has two such declarations with the same name, which is a compile error. Reaching the same declaration again isn't a conflict, as `left` of `a` comes back to `a` through `export a:*;` in `b`, and neither is giving one declaration two names, as `export std:container:{Array, Array as Vector};` does.

```aoo
module app;

import std:text:String;

export std:text:String; // OK: `String` can be written in this file because of the import, not the re-export.
export std:io:{print, readLine}; // OK
export std:io:*; // OK
export std:container:Array as Vector; // OK: Other modules import it as `app:Vector`, not as `app:Array`.
export std:file:{File as FsFile, remove as void, *}; // OK: Everything that `std:file` exports, with `File` as `FsFile` and without `remove`.
export std:file:{File, *}; // Error: `*` already re-exports `File`. Write `std:file:*`.
export std:io:print as print; // Error: The alias repeats the name. Write `export std:io:print;`.
export app:Point; // Error: The path leads into `app`. Write `export` before the declaration or `export module:Point;`.
export trait Clone in Point {...} // Error: A trait implementation isn't exported.
```

A module can keep its declarations public and export them from one file:

```aoo
// shapes.aoo
module app;

public type Point {...}
public type Polygon {...}
export type Circle {...}
private type Cache {...}
public type Edge {...}
public type Mesh {
    public Edge*? first(self) {...}
}

// app.aoo
module app;

export module:{Point, Polygon as Shape}; // OK: Other modules import `app:Point` and `app:Shape`, but not `app:Polygon`.
export module:Shape as Outline; // OK: `Shape` and `Outline` both name `Polygon`.
export module:Polygon as Shape; // Error: `Shape` is already exported.
export module:Circle as Disk; // OK: `Circle` is exported, and other modules can also import it as `app:Disk`.
export module:Circle; // Error: `Circle` is already exported as `Circle`.
export module:Cache; // Error: `Cache` is private to `shapes.aoo`.
export module:Mesh; // Error: The public member `first` of `Mesh` mentions `Edge`, which isn't exported.
export module:shapes:Line; // Error: Only a name can follow `module:`. Write `export app:shapes:Line;`.

Point origin = {}; // Error: `Point` isn't a name in this file. Write `module:Point` or import it.
```

## Global variables

A variable declared at the top level of a file is a global variable. A global variable exists for the whole run of the program: it already holds its initial value before any code of the program runs, and it's never destroyed, not even when the program ends.

The initial value of a global variable must be a compile-time known expression ([Compile-time known expressions](compile-time.md#compile-time-known-expressions)), which can also hold the addresses of global variables, as in `Node* head = &first;` ([Address constants](compile-time.md#address-constants)). Unlike elsewhere, a value whose type has a destructor can be constructed in it, as long as everything else about the value is compile-time known, because a global variable is never destroyed. So `Array<u64>! samples = {};` is valid if every field of `Array<u64>` has a default value. The value has to become the value of the variable or a part of it. If destroying another value would run a destructor, as in `u8 n = (Entry {resource = {}, number = 2}).number;` for a `resource` with a destructor, it's a compile error, because no code of the program can run then. As a result, the initial value never depends on the order in which modules are loaded, and no code can see a global variable before it's initialized. Because a call of a user-defined function is never compile-time known, `String name = String:new("");` isn't a valid global variable. A global that needs a value computed at run time can be a nullable pointer that the program sets once it starts, as in `Config*?! config = void;`.

A global variable can be declared mutable, as in `u64! counter = 0;`, and then assigned in any function that can see it. It can't be voided ([Moving and voiding](ownership.md#moving-and-voiding)), and a pointer to a place in a temporary scope can't be stored into it ([Pointer safety](ownership.md#pointer-safety)). Taking its address doesn't restrict it any further, because it's never voided anyway, and the pointer to the variable stays valid for the whole run of the program.

Like other top-level declarations, a global variable can be used only in its own file by default, in the other files of its module with `public`, and also in other modules with `export` ([Visibility of top-level declarations](#visibility-of-top-level-declarations)). The body of a lambda uses global variables without capturing them ([Lambdas and captures](functions.md#lambdas-and-captures)).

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

## Unused names

The compiler emits a warning for a name that a program declares or imports but never uses. It does so for:

1. A local variable, which here includes a loop variable, a `match` binding, a variable of a destructuring and a capture, and a local alias.
2. A runtime parameter.
3. A name that an import binds ([Imports](#imports)). Each name in braces counts on its own, and an import with `*` is unused if none of the names it binds is used.
4. A top-level declaration that isn't exported ([Visibility of top-level declarations](#visibility-of-top-level-declarations)).

Receivers, comptime parameters, fields, member functions and enum variants are never reported.

### What counts as a use

Every mention of a name is a use of it, also in code that is never evaluated, such as `type(x)`, or never reached, with these exceptions:

1. Changing a local or global variable that owns its value, or a part of it, with a built-in assignment, `++` or `--` isn't a use of the variable. So a variable that is only assigned and never read is unused. A mutable view doesn't own its value, so assigning to it is a use.
2. A mention of a top-level declaration inside itself isn't a use, such as the recursive call of a function. The declaration blocks of a type or an enum and the trait implementations for it count as parts of it.
3. A link in a documentation comment is a use of an imported name, but not of a top-level declaration ([Documentation comments](lexical.md#documentation-comments)).

Some code uses a name without mentioning it, or can't show which names it uses:

1. A call, an operator or a field access that finds its member through a trait in scope uses the name of that trait ([Method resolution](traits.md#method-resolution)).
2. A name written in code that is discarded at compile time, or in the arguments of an ignored extension of another compiler ([Modifiers of other compilers](compiler-identifiers.md#modifiers-of-other-compilers)), counts as a use of whatever has that name there. Discarded code can be in a compile-time `if` or `match` and in a top-level `if` ([Compile-time `if`](compile-time.md#compile-time-if), [Compile-time `match`](compile-time.md#compile-time-match), [Top-level `if`](#top-level-if)). So an import that only the code for another target needs isn't reported.
3. A hole uses every name that code written in its place could use ([Holes](#holes)). The same applies to code with a compile error that leaves unknown what its names stand for.

If several imports bind the same name to the same declaration, a use of the name is a use of all of them.

### Names that aren't reported

Some names are needed even though nothing uses them, so there's no warning for:

1. A variable or a parameter that owns its value if destroying the value runs code, as the reflection item `needs_destroy` tells ([`type` items](reflection.md#type-items)), because it can be there for its destructor. In a parametric declaration, this includes a value whose type depends on a comptime parameter, unless no argument can make its destruction run code.
2. A name that begins with `_`, such as `_width`, which shows that it's unused on purpose. It's an ordinary name in every other way, so it can still be used. This doesn't apply to a name that an import binds, because an unused import can always be removed.
3. A parameter of a function whose signature is decided elsewhere: a function of a trait or of a trait implementation, an operator function, a function exported to C ([Exporting functions to C](c-interop.md#exporting-functions-to-c)), a lambda, and a function that the program uses as a value.
4. A parameter of an exported function or of a public member function of an exported type or enum, because code outside the program can pass it, also by name ([Named arguments](functions.md#named-arguments)).
5. The function `main` of the file without a module declaration ([Entry point](#entry-point)).

Trait implementations have no name and are never reported.

```aoo
import std:io:println; // OK
import std:io:print; // OK: The compiler emits a warning, because `print` is never used.
import std:text:String; // OK

type Pair {
public:
    u64 left;
    u64 right;
}

u64 countdown(u64 n) => if (n == 0) 0 else countdown(n - 1); // OK: The compiler emits a warning. Only `countdown` itself mentions it.

enum Half {
    Even(u64),
else:
    Odd,
}

Half halve(u64 n) => if (n % 2 == 0) Even(n / 2) else Odd; // OK

void report(Pair pair, u64 width) { // OK: The compiler emits a warning about `width`.
    u64! steps = 0; // OK: The compiler emits a warning, because `steps` is only assigned.
    steps += 1;
    String title = String:new("report"); // OK: No warning, because destroying a `String` runs code.
    for u64 i in 0..3 { println("tick"); } // OK: The compiler emits a warning about `i`. Write `for 0..3`.
    auto [left, right] = pair; // OK: The compiler emits a warning about `right`. Write `auto [left, void]`.
    if (auto _half = halve(left)) println("even"); // OK: No warning, because the name begins with `_`.
    println(left);
}

void clear(Pair! pair) { // OK: No warning, because the assignment changes the caller's `Pair`.
    pair.left = 0;
}

i32 main() {
    Pair! pair = {left = 1, right = 2};
    clear(pair!);
    report(pair, 80);
    return 0;
}
```

## Holes

`...` written as the whole content of a body marks a hole: a part of the program that is elided, such as a function that isn't written yet or a declaration whose details don't matter to the surrounding code. Whitespace and comments around the `...` are allowed. A hole can be written in these places:

1. A block, written `{...}`, such as the body of a function, a lambda, a `match` arm or a loop. The block has type `^` ([NoReturn type](types.md#noreturn-type)), so it satisfies any return type or expected value.
2. The body of a type, enum or trait declaration block, such as `type Table {...}`, `type Pair [...]`, `enum Token {...}` or `trait Shape {...}`. The members declared in that block are unknown. Other declaration blocks of the same type aren't affected ([Compound types](types.md#compound-types)).
3. The initializer list of a value construction, written `Type {...}` or `Type [...]` ([Value construction](expressions.md#value-construction)). The expression is a value of `Type` whose fields are unknown.

A hole is always a compile error, in every build, because the elided part has nothing to generate code from. The error is reported once, at the hole, and doesn't cascade: analysis continues as if the hole were filled with something valid. Code that relies on what a hole leaves unknown, such as accessing a field or calling a method of a type whose body is a hole, isn't reported. In the design tests under `tests/`, the `// OK` and `// Error` expectation of a line describes its behavior apart from the errors of its holes.

A hole isn't an expression. `...` can't be used on its own as an operand, an argument, an initializer, or a statement next to other statements, so `u8 x = ...;`, `f(...)` and `{ prepare(); ... }` are compile errors. A spread has `... =`, a list expansion and an expansion statement have a pattern, and a fold has an operator and a parenthesized pattern ([Expansion](compile-time.md#expansion)).