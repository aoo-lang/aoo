# C interoperability

This chapter defines how an AOO program uses declarations of C headers and how C code calls AOO functions. AOO interoperates only through the C ABI of the target platform.

## Importing C declarations

A path that starts with the string literal `"C"` names a declaration of the C headers that the build gives for the module of the file ([Modules](program.md#modules)). Such a path is written only in an import or a re-export, like the full path of a declaration of another module, as in `import "C":strlen;`, `import "C":{malloc, free};` or `import "C":size_t as Size;`, and code names the imported declaration by its name or its alias ([Imports](program.md#imports), [Paths](program.md#paths)). `"C":strlen(text)` in code is a compile error. C declarations live in one flat namespace and are items only, so `import "C":*;`, braces after `"C":` that end with `*` and `import module "C";` are compile errors. A C declaration can be re-exported like any other declaration ([Re-exports](program.md#re-exports)). A name that the headers don't declare is a compile error.

The declarations that can be imported this way are functions ([Calling C functions](#calling-c-functions)), global variables, types and the constants of enums ([C types](#c-types)). Preprocessor macros are never imported, whether they expand to a constant, an expression or anything else. A program that needs a value such as `EOF` declares it in AOO, and the standard library does so for the values it uses. A declaration that differs between targets, including the import itself, is written in a top-level `if` ([Top-level `if`](program.md#top-level-if)).

The names of C declarations are translated as follows:

1. A struct, union or enum tag gets the prefix `struct_`, `union_` or `enum_`, so `struct stat` is `"C":struct_stat`. C keeps tags apart from other names, so `struct stat` and the function `stat` can both be imported. A typedef name, as in `typedef struct {...} Vector2;`, keeps its name.
2. A name that is an AOO keyword or a built-in name ([Keywords](lexical.md#keywords), [Built-in names](lexical.md#built-in-names)) gets `_` appended, so a field `type` is `type_` and a field `i32` is `i32_`. If the result is still taken in the same scope, which is the C namespace for top-level names and the type for fields and variants, `_` is appended again until it isn't.

A name that the translation leaves unchanged always keeps its spelling. A name that the translation makes, which is a changed name as above, `bitsN` or `anonymousN` ([Structs](#structs)) or the name of a C keyword type ([Primitive C types](#primitive-c-types)), gets `_` appended as in rule 2 if it's taken. If several made names collide, tags come first, then the other changed names, then `bitsN`, `anonymousN` and the C keyword types, each in the order of their declarations in the headers. So if the headers declare both `struct X` and a function `struct_X`, the function is `"C":struct_X` and the struct is `"C":struct_X_`. The names depend only on the headers, never on what a file imports. They can differ between modules that are given different headers, so `type:name` of the struct is `"struct_X"` in either case ([`type` items](reflection.md#type-items)).

The name used for linking is always the C name: a function `match` imported as `"C":match_` still calls the symbol `match`.

```aoo
import "C":{strlen, stat, struct_stat}; // OK
import "C":*; // Error: C declarations can't be imported with `*`.
import "C":EOF; // Error: `EOF` is a macro, and macros aren't imported.

usize measure() => strlen(c"aoo"); // OK
usize count() => "C":strlen(c"aoo"); // Error: A C declaration is only reached through an import. Write `strlen`.
```

## C types

Each C type is translated to an AOO type. A declaration that uses a C type without a translation, such as `long double`, `_Complex double` or `__int128`, can't be imported, and naming it is a compile error.

The alignment of each primitive type on a target is the alignment that the C compiler of the target gives it as a member of a struct ([Layout](types.md#layout)).

### Primitive C types

| C type | AOO type |
|---|---|
| `_Bool` | `bool` |
| `float`, `double` | `f32`, `f64` |
| `void` | `void` |
| `char`, `unsigned char`, `signed char` | `u8`, `u8`, `i8` |
| `short`, `int`, `long`, `long long` | The signed integer type of the same width on the target |
| `unsigned short`, `unsigned int`, `unsigned long`, `unsigned long long` | The unsigned integer type of the same width on the target |
| `size_t`, `uintptr_t` | `usize` |
| `ptrdiff_t`, `intptr_t`, `ssize_t` | `isize` |

`char` is always `u8`, whether it's signed on the target or not. `size_t` and the other types in the last two rows are typedefs in C, but they're translated to `usize` and `isize` whatever type they're defined as, because they hold sizes, indexes and addresses. Every other typedef is a type alias of the translation of its type ([Type aliases](types.md#type-aliases)).

The C keyword types are also available as type aliases through `"C"`, with the words of the name joined by `_`: `"C":char`, `"C":signed_char`, `"C":unsigned_char`, `"C":short`, `"C":unsigned_short`, `"C":int`, `"C":unsigned_int`, `"C":long`, `"C":unsigned_long`, `"C":long_long` and `"C":unsigned_long_long`. They're imported like other C declarations, as in `import "C":{int, unsigned_long};`, after which `int` and `unsigned_long` name them. A type alias is the same type as its original type, so `"C":long` is `i64` on a target where `long` is 64 bits wide and `i32` on one where it's 32 bits wide, and code that names it compiles on both.

> Note: This chapter writes translated types such as `[]"C":int(~void*?)` with these aliases, because the type that an alias stands for depends on the target. This is only a notation and isn't valid code, which imports the alias and names it as `int`.

### Pointers

Every pointer is translated to a nullable pointer at every level, because C doesn't say which pointers can be null ([Nullable pointers](types.md#nullable-pointers)). A pointee is mutable unless it's `const`. So `char*` is `u8!*?`, `const char*` is `u8*?`, `char**` is `u8!*?!*?` and `char* const*` is `u8!*?*?`. A `const` on the pointer itself, as in `char* const p`, has no translation, because the mutability of a binding isn't part of a type ([Mutability](ownership.md#mutability)). `void*` and `const void*` are both `void*?`, because `void*` doesn't record the mutability of its pointee ([Pointer types](types.md#pointer-types)).

An array parameter, as in `int values[]`, is a pointer, as in C. A pointer to a variadic function, as in `int (*log)(const char*, ...)`, has no translation, because a closure type can't express its extra arguments ([Variadic functions](#variadic-functions)). A pointer to any other function is translated to a nullable C-compatible closure type, as in `[]"C":int(~void*?, ~void*?)?` for `int (*)(const void*, const void*)` ([C-compatible closure types](#c-compatible-closure-types)). Empty parentheses mean that the function has no parameters ([Empty parentheses](#empty-parentheses)), so `int (*)()` is `[]"C":int()?`.

### Structs

A struct is translated to a compound type with its members as fields in the same order ([Compound types](types.md#compound-types)). An array member `T member[N]` is a field of type `T[N]` ([Arrays](types.md#arrays)). The fields are public ([Visibility](types.md#visibility)), and each field has the zero value of its type as its default value: `0` for a number, `false` for `bool`, null for a pointer or a nullable closure type, and all bytes zero for an array, a struct or a union. So `struct_stat! st = {};` is a value whose bytes are all zero, and a value construction can name only the fields it sets ([Value construction](expressions.md#value-construction)). A translated struct has implicit `dup` ([`dup`](ownership.md#dup)).

AOO lays out the fields of a compound type in the order C does, with the same padding ([Layout](types.md#layout)), so the translated type has the layout of the C struct. A struct whose layout these rules can't express, such as a packed struct, a struct with a member of extra alignment, or a struct with a flexible array member, is translated to an incomplete type instead ([Incomplete types](#incomplete-types)).

A run of consecutive bit-fields, as in `unsigned ready : 1; unsigned mode : 3;`, is translated to one field of the unsigned integer type that has the size of the storage the C compiler gives the run, named `bitsN`, where `N` counts the runs of the struct from `0`. The program reads and writes the bit-fields with shifts and masks. A bit-field of width `0` ends a run without being part of one.

An anonymous struct or union member, as in `struct { int kind; union { int i; float f; }; }`, is translated to a field named `anonymousN`, where `N` counts the anonymous members of the struct from `0`, and its members are reached through it, as in `value.anonymous0.i`.

### Unions

A union is translated to an enum without a tag ([Enums without a tag](types.md#enums-without-a-tag)) with one variant for each member, in order, whose payload is the type of the member. A bit-field is a variant of its own, named `bitsN`, where `N` counts the bit-fields of the union from `0`, because every member of a union starts at the same address. Its payload is the unsigned integer type that has the size of the storage the C compiler gives it, and a bit-field of width `0` isn't a variant. An anonymous member is a variant named `anonymousN`, where `N` counts the anonymous members of the union. A union whose size, alignment or members can't be expressed this way is translated to an incomplete type ([Incomplete types](#incomplete-types)). So `union Value { int i; float f; };` is `enum union_Value as void { i("C":int), f(f32) }`, and `value.f` reads the member `f`. Its default value as a field has all bytes zero, as does `union_Value {}`.

### Enums

An enum type is translated to a type alias of the integer type that the C compiler of the target uses for it, so `enum Color` is the type alias `"C":enum_Color`. A C enum doesn't restrict its values to its constants, so it isn't translated to an AOO enum ([Enums](types.md#enums)). Reflection sees the integer type, so `"C":enum_Color` has no `enum` items, and its `type:name` is the name of the integer type, such as `"i32"` ([`type` items](reflection.md#type-items)). Each constant of the enum is an immutable global variable of that integer type, whose value is compile-time known ([Global variables](program.md#global-variables), [Compile-time known expressions](compile-time.md#compile-time-known-expressions)), as in `"C":RED`.

### Incomplete types

A struct or a union that the headers declare without defining it, as `FILE` usually is, is translated to an incomplete type. A struct or a union whose layout can't be expressed is too ([Structs](#structs)).

An incomplete type has no values: it can only be the pointee of a pointer, as in `FILE!*?`. Declaring a variable, a field, a parameter or an array of it, constructing a value of it, dereferencing a pointer to it with `*` or `->`, pointer arithmetic, indexing and slicing on a pointer to it ([Pointer arithmetic](types.md#pointer-arithmetic)), and its reflection items `type:size` and `type:align` are compile errors. Its other `type` items exist as for any type translated from C, such as `type:name` and `type:module` ([`type` items](reflection.md#type-items)). An incomplete type has no fields or variants, so its `type:is_compound` and `type:is_enum` are `false`. A pointer to it can be passed, stored, compared and converted with `as` like any other pointer.

### Identity across modules

Each module translates the headers that the build gives for it, so several modules can translate the same C declaration. What they get is one declaration if both of these are true:

1. For a struct or a union, the definition is at the same place in the same header file. For a function, a global variable or a constant of an enum, the C name is the same. An incomplete type that is only declared, like `FILE`, is identified by its tag.
2. The translations are the same, including the layout, the names and types of the fields or variants, and the types of parameters and return values. The name that a module uses for the declaration doesn't matter, because a `_` can be appended to it in one module and not in another.

So a `struct_stat*` made in one module can be passed to another one, and two re-exports of `struct_stat` name the same type ([Type identity](types.md#type-identity), [Re-exports](program.md#re-exports)). If the first point is true and the second isn't, for example because the build gives the modules different macro definitions, the program is a compile error that reports both translations. Definitions at different places are different types, even if they have the same name and the same fields, and so are an incomplete type of one module and the complete type of another one. A pointer to one of them is converted to a pointer to the other through `void*` ([`as`](expressions.md#as)).

### Global variables

A global variable of C is a global variable of its translated type, which is mutable unless it's `const` ([Global variables](program.md#global-variables)). It's initialized by the C code that defines it, so its value isn't compile-time known.

```aoo
import "C":{FILE, fopen, struct_stat, union_Value, size_t};

void types() {
    struct_stat! st = {}; // OK: Every byte is zero.
    FILE!* file = fopen(c"data.txt", c"r") else return; // OK
    FILE copy = *file; // Error: `FILE` is an incomplete type, which has no values.
    union_Value v = {}; // OK: Every byte is zero.
    usize size = 0;
    size_t same = size; // OK: `size_t` is `usize`.
}
```

## Calling C functions

An imported C function has a `~T` parameter for each parameter of the C function, because C passes every argument by value ([Void contracts](functions.md#void-contracts)), and returns the translation of its return type. A function declared `_Noreturn` or `[[noreturn]]` returns `^` ([NoReturn type](types.md#noreturn-type)). The types of the parameters follow [C types](#c-types), so `long strtol(const char* s, char** end, int base)` is imported as `"C":long strtol(~u8*? s, ~u8!*?!*? end, ~"C":int base)`. Every C-compatible type has implicit `dup`, so an argument that is a named place is duplicated and is written without `~` ([C-compatible closure types](#c-compatible-closure-types)).

A C function is called with positional arguments only. The names of its parameters aren't part of its declaration in C, so a named argument is a compile error ([Named arguments](functions.md#named-arguments)).

An argument for a parameter of a C function isn't converted ([Implicit conversions](expressions.md#implicit-conversions)), but it's matched without the type attributes, which C doesn't have: the type of the argument must be the type of the parameter after removing every `!` and `?` from both, at every level, including inside the parameter lists of closure types. Type attributes don't change the representation of a value ([Postfix type constructs](types.md#postfix-type-constructs)), so the argument is passed with its bits unchanged. One check remains: if the parameter is a pointer whose pointee is mutable and isn't `void`, which is a pointer to a non-`const` object in C, the pointee of the argument must be mutable too, so a pointer to a local variable is written as `&value!`. A C function that doesn't modify an object it takes without `const` is given the pointer with `as`, as in `&value as T!*` or `c"text" as u8!*`.

What a C function does isn't checked. The program is responsible for passing arguments that the C function accepts, such as a non-null pointer where it needs one, and for what the C function does with them ([Pointer safety](ownership.md#pointer-safety)). A C function that stores null into a non-nullable pointer of the program causes undefined behavior, as producing such a null value does in AOO ([Nullable pointers](types.md#nullable-pointers)).

The return value and the fields of translated structs are not matched this way: they have exactly their translated types, with every level nullable and mutable unless `const`. The outermost level can be converted implicitly, as in `u8* home = getenv(c"HOME") else return;`, and inner levels are changed with `as` ([Changing type attributes](expressions.md#changing-type-attributes)). Calls through a closure value follow the ordinary rules even when its type comes from C ([Callable types](types.md#callable-types)).

### Empty parentheses

A C function declared with empty parentheses, as in `int ready();`, has no parameters, like one declared with `(void)`. This applies to every function type in the headers, including the ones that function pointers point to. It's the rule of C23, and it's used whichever version of C the headers are written for.

> Note: Before C23, empty parentheses left the parameters unspecified, so an old header can also declare a function that takes arguments in this way. Passing it an argument is a compile error. It's called after giving the build a header that declares its parameters.

If the headers declare the same function several times and one of the declarations gives its parameters, the function has those parameters.

### Variadic functions

A variadic C function, such as `int printf(const char* format, ...)`, takes extra arguments after its parameters. C applies its default argument promotions to the extra arguments, so an extra argument must have a type that these promotions don't change: `i32`, `u32`, `i64`, `u64`, `isize`, `usize`, `f64`, a pointer type other than a trait pointer ([Trait pointers](traits.md#trait-pointers)), a C-compatible closure type or a translated struct or union type. A narrower integer, `f32` and `bool` are compile errors, and are converted with `as` or written as a value `if` instead, as in `x as f64` or `if (flag) 1i32 else 0i32` ([`as`](expressions.md#as), [`if`](statements.md#if)). An extra argument whose type depends on its expected type has the expected type `"C":int` if it's an integer literal, and `f64` if it's a floating-point literal ([Expected type](expressions.md#expected-type)).

A variadic C function can't be used as a value, because a closure type can't express its extra arguments.

```aoo
import "C":{int, strlen, strtol, getenv, qsort, printf};

int compare(~void*? a, ~void*? b) {...}
int compareViews(void*? a, void*? b) {...}

void calls(u8[] text, i32![] numbers, f32 ratio) {
    strlen(text.ptr()); // OK: `u8*` matches `u8*?`.
    u8*?! end = void;
    strtol(c"12x", &end!, 10); // OK: `u8*?!*` matches `u8!*?!*?`, and its pointee is mutable.
    strtol(c"12x", &end, 10); // Error: `char**` points to a non-const object. Write `&end!`.
    strtol(s := c"12x", end := &end!, base := 10); // Error: A C function takes positional arguments only.
    u8* home = getenv(c"HOME") else return; // OK
    qsort(numbers.ptr() as void*, numbers.len(), i32:type:size, compare); // OK
    qsort(numbers.ptr() as void*, numbers.len(), i32:type:size, compareViews); // Error: `compareViews` takes views, not `~void*?`.
    printf(c"%d %f\n", 42, ratio as f64); // OK: `42` is a `"C":int`.
    printf(c"%f\n", ratio); // Error: An `f32` is promoted by C. Write `ratio as f64`.
    auto print = printf; // Error: A variadic C function can't be used as a value.
}
```

## C-compatible closure types

A type is C-compatible if it is one of these:

1. An integer type, `f32`, `f64` or `bool` ([Primitive types](types.md#primitive-types)).
2. A pointer type, nullable or not, except a trait pointer ([Pointers](types.md#pointers), [Trait pointers](traits.md#trait-pointers)).
3. A C-compatible closure type, nullable or not.
4. A struct or a union translated from C, except an incomplete type ([Structs](#structs), [Unions](#unions)).

An array isn't C-compatible, even if it's the type of a field of a translated struct, because C never passes an array by value. It's passed inside a struct or through a pointer.

A C-compatible closure type is a closure type without captures whose parameters are all `~T` with a C-compatible `T`, and whose return type is C-compatible, `void` or `^`, as in `[]i32(~void*?, ~void*?)` ([Closure types](types.md#closure-types)). The code of its values follows the C calling convention of the target and receives no pointer to a capture group, unlike other closure types ([Representation](types.md#representation)). So a function declaration or a lambda whose closure type is C-compatible can be given to C code as a function pointer, and a C function pointer can be called as a closure value. A function that C code calls back declares its parameters with `~`, as in `i32 compare(~void*? a, ~void*? b)`; with view parameters its type isn't C-compatible.

An imported C function used as a value is a value of a C-compatible closure type, as in `auto measure = strlen;` after `import "C":strlen;`.

### Converting to `void*`

A value of a C-compatible closure type is converted to `void*` and back with `as`, and a nullable one to `void*?` and back ([`as`](expressions.md#as)). The `void*` holds the address of the code. This is how a program calls a function whose type isn't known from a declaration, such as one that it finds by name in a dynamic library. C functions that find one return either a `void*`, like `dlsym`, or a function pointer of a placeholder type, like `GetProcAddress`. A closure type isn't converted directly to another one, so a placeholder type is converted through `void*`, like a pointer to another type of pointee.

The user asserts the type of the function, which isn't checked. The conversion itself is valid for any address, but calling the result is undefined behavior unless the address is the one of a function whose return type and parameter types are the ones of the closure type, apart from the type attributes `!` and `?` inside them. Reading or writing memory through a pointer converted from such a `void*` is undefined behavior too, because there is code at the address and not an object.

The following example has a header with `void* dlsym(void* library, const char* name);` and `long long (*GetProcAddress(void* library, const char* name))();`.

```aoo
import "C":{dlsym, GetProcAddress};

void plugins(void* library) {
    void* found = dlsym(library, c"run") else return;
    auto run = found as []i32(~i32); // OK: The program asserts the type of `run`.
    i32 result = run(3); // OK: Undefined behavior if `run` has other parameters or another return type.

    auto placeholder = GetProcAddress(library, c"run") else return; // OK: `placeholder` is a `[]i64()`.
    placeholder(3); // Error: `placeholder` has no parameters.
    auto direct = placeholder as []i32(~i32); // Error: A closure type isn't converted directly to another one. Write `placeholder as void* as []i32(~i32)`.
    auto same = placeholder as void* as []i32(~i32); // OK

    auto views = found as []i32(i32); // Error: `[]i32(i32)` takes a view, so it isn't C-compatible.
}
```

> Note: Converting a value of a C-compatible closure type to a function type ([Converting closure values to function values](types.md#converting-closure-values-to-function-values)) can need an adapter, because the code of a function value receives a pointer to a capture group.

## Exporting functions to C

`export "C"` written before a top-level function gives C code a symbol for it, named after the function without the path of its module, as in `export "C" i32 compare(~void*? a, ~void*? b) {...}`. The closure type of the function must be C-compatible ([C-compatible closure types](#c-compatible-closure-types)), so every parameter is `~T`, and the function can't have comptime parameters or be a generator function ([Generator functions](functions.md#generator-functions)). `export "C"` also exports the function to other modules, as `export` does ([Exports](program.md#exports)).

`export "C"` can only be written before a top-level function, not before a member, a type, a global variable or anything else. Two functions exported to C with the same name in one program are a compile error, even if they're in different modules.

A function exported to C can be part of a prebuilt library ([Entry point](program.md#entry-point)), and then any code that can call C functions can call it.

```aoo
export "C" i32 compare(~void*? a, ~void*? b) {...} // OK
export "C" i32 compareViews(void*? a, void*? b) {...} // Error: A function exported to C takes every parameter as `~T`.
export "C" T first<type T>(~T* values) {...} // Error: A function exported to C can't have comptime parameters.
export "C" usize total(~u8[] bytes) {...} // Error: A slice isn't C-compatible.
export "C" u64 limit = 10; // Error: `export "C"` can only be written before a function.
```