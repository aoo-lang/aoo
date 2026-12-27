# Reflection

This chapter defines reflection items, which give compile-time information about types, traits and packs, and reflection handles, which stand for the members and comptime arguments of types and traits.

## Reflection items

A reflection item is information that the compiler provides about a type, a trait, a pack or a reflection handle. It's usually written `subject:namespace:item`, as in `T:type:size`. The namespace is one of the keywords `type`, `enum` and `trait`, so a reflection item never collides with a static member declared in a type, such as `T:new`.

There is one namespace for each kind of declaration:

1. `type` applies to every concrete type, including enums, pointers, trait pointers, slices, arrays and callable types. The items of type constructors ([Postfix type constructs](types.md#postfix-type-constructs)), such as arrays, slices and pointers, belong to it, because type constructors aren't declared with a keyword of their own.
2. `enum` applies only to enum types. It adds the items that only enums have on top of `type`, so an enum type has both its `type` items and its `enum` items. Using it on anything else is a compile error.
3. `trait` applies only to traits. Traits aren't types, so `Tr:type:item` on a trait and `T:trait:item` on a type are compile errors, and the two namespaces don't share items. A trait pointer such as `Tr*` is a type, so it has `type` items.

Reflection only applies to concrete types and traits ([Comptime parameters](compile-time.md#comptime-parameters)). A parametric type or trait that still has required comptime parameters, such as `StaticArray<u8>` for a type declared as `type StaticArray<type T, usize N>`, isn't a subject, and writing a namespace after it is a compile error. Reflection on the comptime parameters of a parametric declaration, such as `T:type:size` in its body, is evaluated for each instantiation, when they are concrete.

A value expression followed by a namespace stands for its static type, as it does at the start of any path ([Paths](program.md#paths)), and the expression isn't evaluated: `value:type:size` is the same as `type(value):type:size`. That static type doesn't carry a `!` at its outermost level, which belongs to the place, but keeps a `?` there ([Type expressions](types.md#type-expressions)). So for `u8! x` and `u8*? p`, `x:type:is_mutable` and `type(x):type:is_mutable` are `false`, while `u8!:type:is_mutable` is `true`, and `p:type:is_nullable` is `true`. No item reads a value through `:`. The tag of an enum value is read by calling the item `E:enum:tag_of`, which takes the value as an argument ([`enum` items](#enum-items)).

A pack ([Parameter packs](compile-time.md#parameter-packs)) has no namespaces, because nothing declared in code can follow it. Its items are written directly after it, as in `Ts:len`, `args:len` or `T:type:fields:len`.

A path step on a pack always applies to the pack itself. If `Pieces` holds arrays, `Pieces:len` counts the arrays and `Pieces:type:len` is an error, including in a pattern. Use `...'p(Pieces'p:type:len)` for the lengths of the individual arrays. Likewise `T:type:fields:len` counts fields and `...'f(T:type:fields'f:name)` supplies their names ([Binding pack elements](compile-time.md#binding-pack-elements)).

An item produces a value, a type, a trait, a pack or a function. Items that produce a type or a trait are written in PascalCase, like `ElementType`, and can be used anywhere a type expression or a trait can. Items that produce a value, a pack or a function are written in snake_case, like `size`, `fields` and `tag_of`. An item that produces a value or a function is compile-time known ([Compile-time known expressions](compile-time.md#compile-time-known-expressions)), except for a name whose expected type is a slice, as described below, and for the item `value` of an argument and the item `default_value` of a field that hold an address constant ([Address constants](compile-time.md#address-constants)). Calling a function item runs at runtime like any other call, unless the rules for that item say otherwise.

Some items exist only for some subjects. Many of them are guarded by a `bool` item whose name starts with `is_`, so code can check the guard before using the item, usually in a compile-time resolved `if` ([Compile-time `if`](compile-time.md#compile-time-if)) or a declaration condition ([Conditional declarations](compile-time.md#conditional-declarations)). Using an item that doesn't exist for its subject is a compile error.

The names that items produce, such as `name`, follow the same rules as string literals ([Encoding](lexical.md#encoding)). Without an expected type, a name is a `u8[N]`, where `N` is the number of its bytes, and with one, it's encoded for it, as in `u8[] text = f:name;` for a field handle `f` or an argument for a parameter `u16[] text`. The tables and lists below give the type without an expected type. As an array, a name is compile-time known, so names can be compared with `==` and `!=` at compile time ([Built-in operators](expressions.md#built-in-operators), [Compile-time known expressions](compile-time.md#compile-time-known-expressions)). As a slice, it isn't, and it's treated like an address constant instead ([Address constants](compile-time.md#address-constants)). So `u8[auto] name<type T> = T:type:name;` is a valid parametric constant, and `u8[] name<type T> = T:type:name;` is a compile error.

## `type` items

The `type` items are:

| Item | Produces | Exists for | Meaning |
|---|---|---|---|
| `size` | `usize` | every type except an [incomplete C type](c-interop.md#incomplete-types) | The size in bytes, including padding ([Layout](types.md#layout)). |
| `align` | `usize` | every type except an [incomplete C type](c-interop.md#incomplete-types) | The alignment in bytes ([Layout](types.md#layout)). |
| `dup_auto`, `dup_void` | `bool` | every type | Whether `dup` is implicit or disabled ([`dup`](ownership.md#dup)). |
| `needs_destroy` | `bool` | every type | Whether destroying a value of the type runs code ([Destruction](ownership.md#destruction)). It's `true` if the type has a destructor, if a field, an array element, an enum payload or a capture it holds by value needs it, if it's an iterator type, whose values release their frame ([Iterator types](types.md#iterator-types)), or if it's a function type, whose values release their shared block when destroyed ([Callable types](types.md#callable-types)). It's `false` for primitive types, pointers and slices. |
| `is_named` | `bool` | every type | Whether the type has a name: it's declared with `type` or `enum` ([Compound types](types.md#compound-types)), or it's a built-in type with a name, such as `u8` and `bool`. A type translated from C with a name, including an incomplete type, is named too ([C types](c-interop.md#c-types)). It's `false` for the types built by type constructors, such as `u8*`, `u8[]`, `u8[4]`, trait pointers and callable types. |
| `name` | `u8[N]` | named types | The name of the type, without its module path, its comptime arguments or its type attributes ([Postfix type constructs](types.md#postfix-type-constructs)). For `std:container:HashMap<u8, u64>` it's `"HashMap"`, and for `u8!` it's `"u8"`. An alias gives the name of its original type ([Type aliases](types.md#type-aliases)). A type translated from C has its translated name, so `struct stat` is `"struct_stat"`, but without any `_` that is only appended because the name is taken in a module ([Importing C declarations](c-interop.md#importing-c-declarations)). |
| `module` | `u8[N]` | named types | The full path of the module that declares the type, such as `"std:container"` ([Modules](program.md#modules)). It's `""` for built-in types and for the types of the root module, which has no path ([Modules](program.md#modules)). For a type translated from C, it's `"\"C\""`, the string literal `"C"` with its quotes as written in an import, so it can't be the path of a module ([C types](c-interop.md#c-types)). An alias gives the module of its original type, so a C typedef that is translated to an alias of `u32` gives `""`. Private types in different files of a module can have the same `name` and `module` ([Visibility of top-level declarations](program.md#visibility-of-top-level-declarations)), so only `==` tells whether two types are the same. |
| `args` | a pack of argument handles | named types | The comptime arguments of the type in order ([Comptime parameters](compile-time.md#comptime-parameters)). It's empty for a type without comptime parameters. Each element of an argument for a parameter pack is an element of `args`, so `Tuple<u8, u16>` has two arguments even if it's declared with one parameter `type... Ts`. The item `parameter_index` of a handle tells which parameter the argument belongs to, so for `type Zip<type... Ks, type... Vs>`, the arguments of `Zip<Ks := u8, Vs := u16>` and `Zip<Ks := u8; u16>` can be told apart ([Handle items](#handle-items)). |
| `is_mutable` | `bool` | every type | Whether the type carries the mutable type attribute `!` ([Postfix type constructs](types.md#postfix-type-constructs)). Each level of a type carries its own attributes, so `u8![]:type:is_mutable` is `false`, and `u8![]:type:ElementType:type:is_mutable` is `true`. |
| `is_nullable` | `bool` | every type | Whether the type carries the nullable type attribute `?` ([Nullable pointers](types.md#nullable-pointers)), as `u8*?` does. |
| `is_array` | `bool` | every type | Whether the type is an array type ([Arrays](types.md#arrays)). |
| `is_slice` | `bool` | every type | Whether the type is a slice type ([Slices](types.md#slices)). |
| `is_pointer` | `bool` | every type | Whether the type is a pointer type, nullable or not, whose pointee is a type. It's `false` for trait pointers ([Trait pointers](traits.md#trait-pointers)). |
| `is_enum` | `bool` | every type | Whether the type is an enum type. It guards the `enum` namespace. |
| `is_compound` | `bool` | every type | Whether the type is declared with `type` ([Compound types](types.md#compound-types)). It guards `fields`, together with `is_range`. It's `false` for an incomplete type translated from C, which has no fields ([Incomplete types](c-interop.md#incomplete-types)). |
| `is_closure` | `bool` | every type | Whether the type is a closure type, including one without captures such as `[]u64(u64)` ([Closure types](types.md#closure-types)). |
| `is_function` | `bool` | every type | Whether the type is a function type, such as `u64(u64)` ([Function types](types.md#function-types)). |
| `is_iterator` | `bool` | every type | Whether the type is an iterator type, such as `u32*~>void` ([Iterator types](types.md#iterator-types)). |
| `is_trait_pointer` | `bool` | every type | Whether the type is a trait pointer, nullable or not ([Trait pointers](traits.md#trait-pointers)). |
| `is_range` | `bool` | every type | Whether the type is a range type, such as `u8..u8` or `usize..=usize` ([Range types](types.md#range-types)). It guards `is_inclusive` and, together with `is_compound`, `fields`. |
| `is_inclusive` | `bool` | range types | Whether the range includes its end, as `T..=T` does. |
| `ElementType` | a type | arrays, slices, pointers, range types | The element type of an array or a slice, the pointee type of a pointer, or the type of the bounds of a range type, with its type attributes, so `u8![]:type:ElementType` is `u8!`, and for `type Digits = u8..=u8;`, `Digits:type:ElementType` is `u8`. |
| `len` | `usize` | arrays | The number of elements ([Arrays](types.md#arrays)). The length of a slice isn't part of its type, so a slice has no `len` item; call `len()` on the slice instead ([Slices](types.md#slices)). |
| `fields` | a pack of field handles | compound types, range types | Every field of the type, including private ones ([Visibility](types.md#visibility)), in declaration order ([Fields](types.md#fields)). Each element of a field pack is a field of its own here, at the position of the field pack ([Field packs](types.md#field-packs)). A range type has the fields `start` and `end`, in this order ([Range types](types.md#range-types)). |
| `ReturnType` | a type | closure, function and iterator types | The return type, with its type attributes. For an iterator type `Y~>R` it's `R`, the type the iterator finishes with, not the result of resuming it, which [Iterator values](types.md#iterator-values) defines. It can be `^`, as for `[]^()` ([NoReturn type](types.md#noreturn-type)), which `is_noreturn` tells apart. |
| `is_noreturn` | `bool` | closure, function and iterator types | Whether the return type is `^`, as for `[]^()` and `u32*~>^`. |
| `params` | a pack of parameter handles | closure and function types | The parameters of the signature in order ([Parameter lists of callable types](types.md#parameter-lists-of-callable-types)). It's empty for an empty parameter list. |
| `captures` | a pack of parameter handles | closure types | The captures in the order of the capture list ([Closure types](types.md#closure-types)). It's empty for a closure type without captures, such as `[]u64(u64)`. |
| `YieldType` | a type | iterator types | The yield type, with its type attributes ([Iterator types](types.md#iterator-types)). |
| `ElementTrait` | a trait | trait pointers | The trait or the intersection of traits that the pointer points to, so `Draw!*?:type:ElementTrait` is `Draw` ([Trait pointers](traits.md#trait-pointers)). |
| `is_element_mutable` | `bool` | trait pointers | Whether the trait pointer reaches its pointee mutably, as `Draw!*` does. A trait isn't a type, so `ElementTrait` can't carry this `!` the way `ElementType` carries the `!` of a pointee. |

A type built by type constructors is taken apart one level at a time. For example, `u8![]*` is a pointer, so `is_pointer` is `true`, and its `ElementType` is `u8![]`. That is a slice, whose `ElementType` is `u8!`, which is named `"u8"` and has `is_mutable` set to `true`.

A `!` at the outermost level of the subject only affects `is_mutable`. Every other `type` item, including the `is_` guards, and every `enum` item exists and gives the same result as for the type without this `!`, because it only says whether a value can be modified ([Postfix type constructs](types.md#postfix-type-constructs)). For example, for `type Buffer = u8[4]!;`, `Buffer:type:is_array` is `true`, `Buffer:type:len` is `4`, and `Buffer:type:ElementType` is `u8`.

Callable types and trait pointers are taken apart the same way. `[u64!]u8*(~Text, u8!)` is a closure type, whose `ReturnType` is `u8*`, whose `captures` hold one handle whose `Type` is `u64!`, and whose `params` hold a void contract parameter of type `Text` and a mutable view parameter of type `u8!`. A function declaration isn't a subject of reflection, but its signature is reflected through the closure type it has when used as a value, as in `type(twice):type:ReturnType` for a function declaration `twice` ([Closure and function values](types.md#closure-and-function-values)). Parameter names and default values aren't part of a callable type ([Parameter lists of callable types](types.md#parameter-lists-of-callable-types)), so reflection can't reach them.

## `enum` items

The `enum` items, for an enum type `E`, are:

| Item | Produces | Meaning |
|---|---|---|
| `E:enum:TagType` | a type | The tag type ([Tag type](types.md#tag-type)), which is `void` for an enum without a tag. |
| `E:enum:variants` | a pack of variant handles | Every variant of the enum, in declaration order. The number of variants is `E:enum:variants:len`. |
| `E:enum:tag_of` | a function | Called as `E:enum:tag_of(value)`, it returns the discriminant value of the active variant of `value`. |

`E:enum:tag_of` is a function that behaves as if it were declared `E:enum:TagType tag_of(E value)` ([Function declarations](functions.md#function-declarations)). Its parameter is a view parameter ([View parameters](functions.md#view-parameters)), so a call doesn't move, void or duplicate its argument, and it can be used on any enum value, including one whose type has `dup` disabled. The path `E:enum:tag_of` is resolved at compile time like any other path; only the call reads the value, at runtime. A call of `E:enum:tag_of` is compile-time known if its argument is ([Compile-time known expressions](compile-time.md#compile-time-known-expressions)). Like any function, it can be used as a value, as in `auto tagOf = Shape:enum:tag_of;`. The type can also come from the value, as in `value:enum:tag_of(value)` ([Paths](program.md#paths)). Calling it is the only way to read a tag as an integer, because `as` doesn't convert enums to integers ([Conversions](expressions.md#conversions)). An enum without a tag has no `tag_of` item, so writing it is a compile error ([Enums without a tag](types.md#enums-without-a-tag)).

## `trait` items

The `trait` items are:

| Item | Produces | Exists for | Meaning |
|---|---|---|---|
| `is_named` | `bool` | every trait | Whether the trait is declared with `trait Name`. It's `false` for unions and intersections ([Unions and intersections](traits.md#unions-and-intersections)) and for a function type written in place of a trait ([Trait queries](traits.md#trait-queries)). |
| `name` | `u8[N]` | named traits | The name of the trait, without its module path or its comptime arguments. |
| `module` | `u8[N]` | named traits | The full path of the module that declares the trait, or `""` for the root module. As for types, private traits in different files can have the same `name` and `module`. |
| `args` | a pack of argument handles | named traits | The comptime arguments of the trait in order, like the `args` of a type. |

## Reflection handles

A reflection handle, or a handle for short, is a compile-time value that stands for a member of a type, such as a field or a variant ([Compound types](types.md#compound-types)), for a comptime argument of a type or a trait, or for a parameter or a capture of a callable type ([Callable types](types.md#callable-types)). A field `x` of a type `T` and a variant `V` of an enum `E` are named by their paths `T:x` and `E:V`, except the elements of a field pack, which have no paths ([Field packs](types.md#field-packs)), and the members and arguments can also be reached through the packs `T:type:fields`, `E:enum:variants` and `T:type:args`. Parameters and captures have no paths, so they are only reached through the packs `F:type:params` and `F:type:captures`. Reflection can name every member, including private ones ([Visibility](types.md#visibility)); visibility only restricts reaching a member's value.

A handle has no members of its own ([Compound types](types.md#compound-types)), so its items are written directly after it without a namespace, as in `T:x:offset` or `E:V:tag`. Writing a namespace after a handle is a compile error.

A handle only exists at compile time. It can be written as the path of a member, taken from a pack of handles with a compile-time known index, as in `T:type:fields[0]`, selected in a pattern as in `T:type:fields'f`, or bound by a loop over a pack of handles ([Iterating a pack](compile-time.md#iterating-a-pack)). It can't be passed as an argument, returned, stored in a binding or a field, or used in `type(...)`. To let a function choose a member, pass its index as a comptime argument, as in `sortBy<Person, Person:age:index>(people!)`.

### Handle items

The items of each kind of handle are listed below as the fields of a built-in type whose name starts with `#`. These types only describe the handles and can't be written in code. Each field is an item. A field declared with `type` or `trait` is an item that produces a type or a trait.

```
#field {                 // A field x of a compound type or a range type T, written T:x or taken from T:type:fields.
    type Type;           // The declared type of x ([Fields](types.md#fields)). For an element of a field pack, it's the element's type in the pack.
    bool is_named;       // Whether x has a name. It's false for the elements of a field pack ([Field packs](types.md#field-packs)).
    u8[N] name;          // The name of x, like "x". Exists only if is_named is true.
    usize index;         // The position of x among all fields in declaration order, with each element of a field pack counted, starting from 0.
    usize offset;        // The distance in bytes from the start of a value of T to x ([Layout](types.md#layout)).
    bool is_public;      // Whether x is public ([Visibility](types.md#visibility)).
    bool has_default;    // Whether x has a default value ([Fields](types.md#fields)).
    Type default_value;  // The default value of x. Exists only if has_default is true.
}

#variant {               // A variant V of an enum E, written E:V or taken from E:enum:variants.
    E:enum:TagType tag;  // The discriminant value of V ([Discriminants](types.md#discriminants)). It doesn't exist for an enum without a tag ([Enums without a tag](types.md#enums-without-a-tag)).
    type PayloadType;    // The payload type of V, or void if it has no payload ([Payloads](types.md#payloads)).
    u8[N] name;          // The name of V, like "Circle".
}

#arg {                   // A comptime argument, taken from the args of a type or a trait.
    usize index;         // The position of the argument, starting from 0.
    usize parameter_index; // The position of the comptime parameter that the argument is for, starting from 0. Every element of a parameter pack has the position of the pack.
    bool is_type;        // Whether the argument is a type, including an enum type.
    bool is_trait;       // Whether the argument is a trait.
    bool is_value;       // Whether the argument is a comptime value.
    type Type;           // The type that was passed. Exists only if is_type is true.
    trait Trait;         // The trait that was passed. Exists only if is_trait is true.
    auto value;          // The value that was passed, of the parameter's type. Exists only if is_value is true.
}

#param {                 // A parameter of a closure type or a function type, taken from F:type:params, or a capture of a closure type, taken from F:type:captures.
    type Type;           // The type of the parameter or the capture, with its type attributes, like u8! for a mutable view parameter. For a void contract parameter ~T, it's T.
    usize index;         // The position in the parameter list or the capture list, starting from 0.
    bool is_void_contract; // Whether the parameter is written ~T ([Void contracts](functions.md#void-contracts)). It's false for every capture, because a capture list holds no ~.
}
```

### Field handles

A field handle `f` reaches the field it stands for with `obj.(f)`, which is the same place as `obj.x` for the field `x` of `type(obj)`. `p->(f)` is the same as `(*p).(f)`. A value construction can also initialize the field with `.(f) = value` ([Value construction](expressions.md#value-construction)). These are the only ways to go from a handle to a value. The compiler must be able to tell that `f` is a field of `type(obj)`, ignoring type attributes: `f` must be written as `T:x` or taken from `T:type:fields`, and `T` must be `type(obj)`. In a parametric declaration, this is checked for each instantiation. `obj.(f)` follows the visibility of the field like `obj.x` does, so reaching a private field this way outside of the type body is a compile error.

The value of a private field can still be reached from anywhere through its offset with pointer arithmetic ([Pointer arithmetic](types.md#pointer-arithmetic)). Like other pointer arithmetic, this isn't checked, and the programmer is responsible for using the right type and keeping the value valid:

```aoo
auto secret = (&obj as void* as u8* + T:hidden:offset) as void* as T:hidden:Type*;
```

The item `default_value` gives the default value of a field without constructing a value of its type. Each use gives it as a new prvalue of the declared type of the field, as a value construction that leaves the field out does ([Fields](types.md#fields)), so generic code can fill in a field that its input doesn't mention. It exists for private fields too, because a default value belongs to the declaration and isn't the value of a field in any object. A field that is `void` through a comptime parameter can be left out of a value construction, so its `has_default` is `true` and its `default_value` is a `void` expression ([`void` through comptime parameters](types.md#void-through-comptime-parameters)). `has_default` is `false` for the elements of a field pack and the fields of a range type, and `true` for the fields of a type translated from a C struct, whose default values are zero ([Structs](c-interop.md#structs)).

A default value can use the default value of another field, as in `u16 port = Settings:port:default_value;`. A default value that needs itself this way, directly or through other fields, is a compile error.

```aoo
type Settings {
    public u16 port = 8080;
    public Point origin;
    u8 retries = 3;
}

bool optional = Settings:port:has_default; // true
u16 usual = Settings:port:default_value; // OK: `8080`
u8 attempts = Settings:retries:default_value; // OK: `3`, although `retries` is private.
Point start = Settings:origin:default_value; // Error: `origin` has no default value, so this item doesn't exist.
```

### Variant handles

A variant name such as `Shape:Circle` can be used directly to construct or match a variant, as in `Shape:Circle(1.0)` and `Shape:Circle(r)`. It can also name a handle, as in `Shape:Circle:tag`.

To use a handle taken from `E:enum:variants` in place of a variant name, enclose the handle in parentheses. This applies to a directly indexed element such as `(Shape:enum:variants[1])`, an element selected in an expansion such as `(E:enum:variants'v)`, and a loop binding such as `(v)`. The handle identifies the enum, so no expected type is needed ([Expected type](expressions.md#expected-type)). For example, `(Shape:enum:variants[1])(1.0)` constructs a circle when `Circle` is the second variant of `Shape`.

Without the parentheses the element is still a handle. Its items are available, as in `v:name` and `Shape:enum:variants[1]:tag`. Storing the handle, as in `auto value = v;` or `auto value = Shape:enum:variants[0];`, is a compile error. Calling it, as in `v(payload)` or `Shape:enum:variants[1](payload)`, is also a compile error.

The parentheses in `(v)` are part of the handle syntax, like those in `obj.(f)`. Additional [grouping parentheses](expressions.md#grouping-parentheses) preserve its meaning, so `((v))` means the same as `(v)`. For a field handle `f`, using `(f)` alone as a value is a compile error. Write `obj.(f)` or `p->(f)` ([Field handles](#field-handles)).

In an expression, `(v)(payload)` and `(v)` follow [Enum variant construction](expressions.md#enum-variant-construction). In a [match pattern](statements.md#patterns), `(v)(name)` and `(v)` match the variant selected by the handle. It must belong to the matched enum, and a payload binding, or `void` in its place, requires a payload. A bare name in a pattern always looks up a variant of the matched enum, even if a handle of the same name is in scope. Thus `v(name)` matches a variant named `v`, while `(v)(name)` matches the variant selected by the handle.

### Example

```aoo
enum Shape as u8 {
    Empty,
    Circle(f64) = 4,
    Square(f64)
}

usize count = Shape:enum:variants:len; // 3
u8 circle = Shape:Circle:tag; // 4
type Radius = Shape:Circle:PayloadType; // f64
type Byte = u8![]:type:ElementType; // u8!

u8 tagOf(Shape shape) => Shape:enum:tag_of(shape); // Read at runtime.

void debug<enum E>(E value) {
    for auto v in E:enum:variants {
        if v:PayloadType == void {
            if (E:enum:tag_of(value) == v:tag) print(v:name);
        }
        else {
            match value {
                (v)(payload) {
                    print(v:name);
                    print(payload);
                }
                else {}
            };
        }
    }
}

bool parse<enum E>(u8[] text, E! out) {
    for auto v in E:enum:variants {
        if v:PayloadType == void {
            if equal(text, v:name) { // `equal` compares two sequences of bytes.
                out = (v);
                return true;
            }
        }
    }
    return false;
}

void printFields<type T>(T obj) if T:type:is_compound {
    for auto f in T:type:fields {
        if f:is_public { // Resolved at compile time, so `obj.(f)` is only checked for public fields.
            if f:is_named {
                print(f:name);
            }
            else { // An element of a field pack has no name.
                print(f:index);
            }
            print(obj.(f));
        }
    }
}

void printType<type T>() { // Grouping parentheses that some nested types need are left out.
    if T:type:is_pointer {
        printType<T:type:ElementType>();
        print("*");
    }
    else if T:type:is_array {
        printType<T:type:ElementType>();
        print("[");
        print(T:type:len);
        print("]");
    }
    else if T:type:is_slice {
        printType<T:type:ElementType>();
        print("[]");
    }
    else if T:type:is_range {
        printType<T:type:ElementType>();
        print("..");
        if (T:type:is_inclusive) print("=");
        printType<T:type:ElementType>();
    }
    else if T:type:is_trait_pointer {
        if (T:type:ElementTrait:trait:is_named) print(T:type:ElementTrait:trait:name);
        if (T:type:is_element_mutable) print("!");
        print("*");
    }
    else if T:type:is_closure || T:type:is_function {
        if T:type:is_closure {
            print("[");
            for auto c in T:type:captures {
                if (c:index > 0) print(", ");
                printType<c:Type>();
            }
            print("]");
        }
        if T:type:is_noreturn { print("^"); }
        else { printType<T:type:ReturnType>(); }
        print("(");
        for auto p in T:type:params {
            if (p:index > 0) print(", ");
            if (p:is_void_contract) print("~");
            printType<p:Type>();
        }
        print(")");
    }
    else if T:type:is_iterator {
        printType<T:type:YieldType>();
        print("~>");
        if T:type:is_noreturn { print("^"); }
        else { printType<T:type:ReturnType>(); }
    }
    else if T:type:is_named {
        if T:type:module != "" {
            print(T:type:module);
            print(":");
        }
        print(T:type:name);
        if T:type:args:len > 0 {
            print("<");
            for auto a in T:type:args {
                if (a:index > 0) print(", ");
                if a:is_type { printType<a:Type>(); }
                else if a:is_value { print(a:value); }
            }
            print(">");
        }
    }
    if (T:type:is_mutable) print("!");
    if (T:type:is_nullable) print("?");
}
```