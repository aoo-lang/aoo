# Compile-time evaluation and parametric declarations

This chapter defines comptime parameters and parameter packs, which expressions are known at compile time, and the constructs that are resolved at compile time: parametric constants, compile-time `if` and `match`, and conditional declarations.

## Comptime parameters

A type, trait, enum or function declaration can have compile time parameters. If they have compile time parameters, they are called "parametric".

Providing an argument for a comptime parameter is called "instantiating" the parametric item. If the receiver no longer has any required comptime parameters after instantiation, it's called a "concrete" item. Else, it's still called a parametric item, because there are still some comptime parameters left. For example, for `type StaticArray<type T, usize N>`, `StaticArray` is a parametric type, while `StaticArray<u8, 42>` is a concrete type. How many arguments are already given makes no difference: `type Bytes<usize N> = StaticArray<u8, N>;` declares a parametric type like any other ([Type aliases](types.md#type-aliases)). The implementation may limit the depth of nested instantiations and their number, and exceeding a limit is a compile error.

A comptime argument list after a type or a trait must give every argument, apart from parameters with a default value and parameter packs, so `StaticArray<u8>` is a compile error. Some of the arguments are given with an alias that declares the others as its own parameters, as `Bytes` does. The arguments that are left out in a call of a function are deduced instead ([Comptime argument deduction](#comptime-argument-deduction)).

Comptime parameters are compile-time values that can be used to control code generation. They are declared in the angle brackets `<>` after the type/trait/function/enum name in the declaration, with the `<` directly after the name, as in a comptime argument list ([The `<` token](expressions.md#the--token-1)). The first closing `>` outside of nested brackets ends the list. Write an ordinary comparison, `&&` or `||` in a default value in parentheses, as in `bool Wide := (A > B)`. The operator of a [fold](#folds) is skipped when matching angle brackets, so `...>>(Ns)` and `...&&(Bs)` need no extra grouping.

The syntax is `paramKind paramName`, where `paramKind` can be `trait` (meta-trait), `enum`, a trait or a type.

If `paramKind` is `trait`, the parameter represents an arbitrary concrete trait.

If `paramKind` is `enum`, the parameter represents an arbitrary enum type. It's a type parameter like one declared with `type`, with the extra requirement that its argument is an enum type, where a `!` at the outermost level is ignored, so `void debug<enum E>(E value)` is the same as `void debug<type E>(E value) if E:type:is_enum` ([Conditional declarations](#conditional-declarations), [`type` items](reflection.md#type-items)).

If `paramKind` is a trait, the parameter represents a type that implements the trait, where a `!` at the outermost level of the argument is ignored ([Trait implementations](traits.md#trait-implementations)). In particular, if `paramKind` is `type`, the parameter represents an arbitrary concrete type. A union or an intersection works like a trait here, as in `<(u8 | u16) T>`. The types that meet each of them are defined in [Requirements](traits.md#requirements).

If `paramKind` is a type, the parameter represents a comptime value of that type. The length of an array type can be written `auto`, as in `u8[auto] Name`, and is then deduced from the argument ([Arrays](types.md#arrays)).

The type of a comptime value parameter must be one of the following, so that whether two arguments are the same value is always decided at compile time, which decides whether two instantiations are the same ([Type identity](types.md#type-identity)):

1. An integer type or `bool`. Two arguments are the same if their values are equal.
2. `f32` or `f64`. Two arguments are the same if they have the same bits. So a NaN is the same as itself, and `0.0` and `-0.0` are different arguments, although `0.0 == -0.0` is `true`, because they can give different results, as in `1.0 / x`.
3. A pointer type or a nullable pointer type. The argument is the address constant of a global variable or, for a nullable pointer type, `void` ([Address constants](#address-constants)). Two arguments are the same if they're the addresses of the same place of the same global variable, or both `void`.
4. A closure type without captures or its nullable type ([Nullable closure types](types.md#nullable-closure-types)). Two arguments are the same if `==` would give `true` for them, which needs the same declaration or lambda expression in the same instantiation, or if they're both `void` ([Comparing closure and function values](types.md#comparing-closure-and-function-values)).
5. An array type or a range type whose element or bound type is allowed, such as `u8[auto]` for a string or `usize..usize`. Two arguments are the same if their elements or bounds are.
6. A compound type, or an enum type with a tag, that has no destructor and whose field or payload types are all allowed ([Destructors](ownership.md#destructors)). Two arguments are the same if their fields are, or if they hold the same variant and their payloads, if any, are the same.

Any other type, such as a slice, a function type, an iterator type, a trait pointer, an enum without a tag or a type with a destructor, is a compile error as the type of a comptime value parameter.

Comptime parameters can also have default values and can be passed by name or by position in the same way as runtime parameters ([Default values](functions.md#default-values), [Named arguments](functions.md#named-arguments)). Both default declarations and named arguments use `:=`. For example, a declaration can use `functionName<type type1 := defaultType, trait param2 := defaultTrait>(...)`, and a call can specify `functionName<type1 := SomeType, param2 := SomeTrait>(...)`. A default value can use the comptime parameters declared before it, including those of the type that a member function belongs to, as in `U apply<type F, type T, type U := F:type:ReturnType>(F f, T x) if (U(T) in F)`, but not its own parameter or a later one.

### Checking parametric declarations

The body of a parametric declaration is checked separately for each instantiation, when its comptime arguments are known. A requirement such as the trait of `Hash K` only restricts which arguments are accepted. It doesn't restrict what the body can do with them, so the body can use everything that the argument supports, whether the trait declares it or not. The only exception is a default implementation in a trait, which knows only what the trait declares ([Trait declarations](traits.md#trait-declarations)).

An error that depends on the comptime arguments is reported for each instantiation that has it. The following errors don't depend on them and are reported even if the declaration is never instantiated:

1. A syntax error or a name that isn't declared.
2. Using a member that a compound type, an enum or a trait doesn't have for any comptime arguments, as in `map.missing()` for a `Map<K, V> map`. If only some arguments give it the member, through a condition or through an implementation such as `trait Show in Map<u8, u8> { ... }`, the error depends on the arguments. So does every use of a member on a value whose type is a comptime parameter.
3. A call of a known function that passes the wrong number of arguments, names a parameter that the function doesn't have, or passes an argument twice. This applies to runtime and comptime arguments. If a pack is expanded into the arguments, the number of its elements depends on the comptime arguments.
4. A mismatch between two types that don't mention a comptime parameter.
5. Modifying an immutable place, or using or voiding a place that has been voided.

Another error that every instantiation would have, such as an operator that `Map<K, V>` doesn't declare for any arguments or a `match` that leaves out a variant, can be reported in the same way. Otherwise, it's reported for each instantiation, so it's never missed in code that's used.

In a branch of an `if` whose condition depends on the comptime arguments, only syntax errors are reported until an instantiation takes the branch ([Compile-time `if`](#compile-time-if)). The same applies to the body of an arm if the comptime arguments decide which arm a compile-time `match` chooses ([Compile-time `match`](#compile-time-match)). The error that `#error` or `#error_if` reports in the body of a parametric declaration always counts as one that depends on the arguments ([`#error`](compiler-identifiers.md#error), [`#error_if`](compiler-identifiers.md#error_if)).

```aoo
type Map<Hash K, type V> {
    bool same(K a, K b) => a == b; // OK: Checked for each `K`, although `Hash` doesn't declare `op==`.

    void broken(self, K key) {
        missing(); // Error: `missing` isn't declared, whatever `K` and `V` are.
        self.same(key); // Error: `same` takes two arguments.
        key.missing(); // OK: Checked for each `K`.
    }
}
```

### Comptime argument deduction

A call doesn't have to give every comptime argument of a function. It can give the first ones by position, as in `max<u16>(a, b)`, or some of them by name, and the others are deduced. A comptime parameter gets its argument from the first of these that applies:

1. An argument written in the call.
2. Deduction from the runtime arguments and from the expected type of the call ([Deduction order](#deduction-order)).
3. Its default value.

If none of them applies, the call is a compile error asking for the argument. A pack that receives no argument written in the call ([Distributing arguments](#distributing-arguments)) is deduced or takes its default values in the same way, and if neither applies, it's empty instead of being a compile error. A pack that receives arguments written in the call holds exactly those arguments, and deduction doesn't add elements to it. Once every argument is known, the requirements of the parameters, such as the trait of `Addable T`, and the condition of the declaration ([Conditional declarations](#conditional-declarations)) are checked. If one of them isn't met, the call is a compile error that reports it, and nothing else is tried, because there's no overloading ([Function declarations](functions.md#function-declarations)).

Deduction matches the declared type of a runtime parameter against the type of its argument, part by part. A comptime parameter is deduced where it's written as:

1. The whole type of the parameter, as `T` in `T value`.
2. A comptime argument of a named type, as `T` in `ControlBlock<T>*` and `E` in `Result<T, E>`.
3. The pointee of a pointer or the element of a slice or an array, as in `T*`, `T[]` and `T[N]`. The length of an array type deduces a comptime value parameter, as `N` in `T[N]`.
4. The return type or a parameter type of a closure type or a function type, as in `[]U(T) f` ([Callable types](types.md#callable-types)). The argument must have a closure type or a function type of its own, such as a lambda or a function declaration used as a value. The yield type or the return type of an iterator type, as `Y` in `Y~>void`, is deduced the same way ([Iterator types](types.md#iterator-types)).
5. A comptime parameter pack in the element type of a value pack ([Packs in the element type](#packs-in-the-element-type)), as `Ts` in `Ts... args` and in `Maybe<Ts>... args`. The type of each argument that the value pack receives ([Distributing arguments](#distributing-arguments)) is matched against the element type, and each match gives the pack its next element. So two arguments of types `Maybe<u8>` and `Maybe<u16>` for `Maybe<Ts>... args` make `Ts` the pack `u8, u16`.

A comptime parameter isn't deduced from any other position, such as inside `type(expr)` or a reflection item, or through an alias that selects its type depending on the parameter ([Selecting the type of an alias](types.md#selecting-the-type-of-an-alias)). A `trait` parameter is never deduced.

Matching doesn't apply implicit conversions, because an argument is never converted implicitly ([Implicit conversions](expressions.md#implicit-conversions)). The type attributes are matched exactly:

1. A comptime parameter written as a pointee or an element without `!` gets the `!` of the argument, like the reflection item `ElementType` ([`type` items](reflection.md#type-items)): `T*` matches `u8!*` with `T` as `u8!` and `u8*` with `T` as `u8`, and `T[]` matches `u8![]` with `T` as `u8!`. So a parameter of type `T*` accepts a pointer with either pointee mutability, and writing through it is valid only in the instantiations where `T` has the `!`. A pointee or an element written with `!` matches only one with `!`, and the comptime parameter doesn't get it: `T!*` matches `u8!*` with `T` as `u8`, but doesn't match `u8*`. A `!` that `T` gets this way doesn't make a declaration of type `T` mutable ([Mutability](ownership.md#mutability)), and it's ignored when `T` is checked against a trait ([Trait implementations](traits.md#trait-implementations)), so `usize count<Show T>(T[] items)` accepts a `u8![]` if `u8` implements `Show`.
2. A nullable pointer type matches only a nullable pointer: `T*?` matches `u8*?` with `T` as `u8`, but doesn't match `u8*`, which is passed as `p as u8*?`. A non-nullable pointer type doesn't match a nullable pointer.
3. The mutability of a binding isn't part of its type ([Mutability](ownership.md#mutability)), so `T value` matches a `u8!` binding with `T` as `u8`.

An array doesn't match a slice, because an array doesn't convert to a slice implicitly: `T[]` doesn't match a `u8[4]`. The array is sliced instead, as in `first(bytes[..])` ([Range bounds](expressions.md#range-bounds)). A string literal is an array only for a parameter of an array type such as `T[N]`, and a slice for every other parameter ([Encoding](lexical.md#encoding)). So `first("abc")` is valid, with `T` as `u8`, and for `void show<type T>(T value)`, `show("abc")` makes `T` a `u8[]`, whatever the length of the literal is.

If two arguments deduce different arguments for the same comptime parameter, the call is a compile error. No common type is chosen, so `max(1u8, 2u16)` is a compile error, and so is `max<u16>(1u8, 2u16)`, because `1u8` isn't converted to `u16` implicitly, like any other argument. `max(1u16, 2u16)` is written instead.

### Deduction order

Deduction runs after the arguments are distributed to the parameters ([Distributing arguments](#distributing-arguments)), and it doesn't depend on the order of the arguments. It runs in these steps:

1. The parameters are matched against the arguments whose type doesn't depend on an expected type. These arguments are skipped: numeric literals without a type suffix and the expressions made only of them ([Types of numeric literals](lexical.md#types-of-numeric-literals)), string and character literals ([Encoding](lexical.md#encoding)), initializer lists without a type name ([Value construction](expressions.md#value-construction)), bare variant names ([Enum variant construction](expressions.md#enum-variant-construction)), `void` ([The value of `void`](types.md#the-value-of-void)), parametric functions used as values whose comptime arguments aren't all written ([Parametric functions as values](types.md#parametric-functions-as-values)), trait queries ([Trait queries](traits.md#trait-queries)), and expressions of type `^` ([NoReturn type](types.md#noreturn-type)).
2. The comptime parameters that are still unknown are deduced by matching the return type against the expected type of the call ([Expected type](expressions.md#expected-type)). The return type is matched in the direction of an implicit conversion from it to the expected type, so a return type `T!*` matches an expected type `Node*?` with `T` as `Node`. The expected type never changes what step 1 deduced: in `u64 total = max(a, b);` with two `u32` arguments, `T` is `u32`, and the result is converted to `u64`.
3. The declared type of each runtime parameter whose comptime parameters are now known is the expected type of its argument. A skipped argument gets its type this way, and a string literal is encoded for its parameter ([Encoding](lexical.md#encoding)).
4. The comptime parameters that are still unknown are matched against the skipped string and character literals, and step 3 is applied again. If the element type of the parameter is already known, as in `u16[N]`, a string literal is encoded for it, and only the length is deduced. Otherwise a string literal is a `u8[N]` for a parameter of an array type and a `u8[]` for any other parameter, and a character literal is a `u8`.
5. The comptime parameters that are still unknown are determined in the order of their declarations, and step 3 is applied again. A parameter with a default value takes it. A parameter without one is matched against the skipped arguments of type `^` and becomes `^`, as does an element of a pack that received such an argument, and if there's no such argument, it's a compile error asking for the argument. So an argument that never produces a value only decides a parameter that nothing else does.

```aoo
T max<type T>(T a, T b) {...}
T parse<type T := u64>(u8[] text) {...}
T* first<type T>(T[] items) {...}
bool same<type C, usize N>(C[N] a, C[N] b) {...}
usize units<usize N>(u16[N] text) => N;

void deduce(u16 small, u32 large, u8! count, u8![] bytes, u16[2] wide, u8[] text) {
    max(small, 1); // OK: `T` is `u16` from `small`, and `1` is a `u16`.
    max(1, small); // OK: The same, whatever the order of the arguments.
    max(small, large); // Error: `T` is `u16` from `small` and `u32` from `large`.
    max<u32>(small, large); // Error: `small` isn't converted to `u32` implicitly, because it's an argument. Write `small as u32`.
    max(1, 300); // Error: Nothing gives `T` a type. Write `max<u16>(1, 300)` or `max(1u16, 300)`.
    u64 total = max(large, large); // OK: `T` is `u32`, and the result is converted to `u64`.
    max(count, count); // OK: `T` is `u8`, not `u8!`.
    u8* head = first(bytes); // OK: `T` is `u8!`, and the returned `u8!*` converts to `u8*` in the initialization.
    same(wide, "ab"); // OK: `C` is `u16` and `N` is `2` from `wide`, so `"ab"` is encoded in UTF-16.
    units("ab"); // OK: The element type `u16` is known, so `"ab"` is encoded in UTF-16 and `N` is `2`.
    u32 port = parse(text); // OK: `T` is `u32` from the expected type.
    auto size = parse(text); // OK: `T` is the default `u64`.
}
```

### Deducing the parameters of a type

A member function without a receiver ([Methods and receivers](functions.md#methods-and-receivers)) can be called through a parametric type written without its comptime arguments, as in `SharedPtr:adopt(5u32)`. The comptime parameters of the type are then deduced together with those of the function, as if the function declared them before its own: `SharedPtr<T> adopt(~T obj)` declared in `type SharedPtr<type T>` is deduced like `SharedPtr<T> adopt<type T>(~T obj)`. An enum variant constructed through a parametric enum written without its comptime arguments is deduced the same way, with its payload as the argument ([Enum variant construction](expressions.md#enum-variant-construction)).

An alias of a parametric type or enum can be used here like the type itself ([Type aliases](types.md#type-aliases)). If the alias declares comptime parameters, these are deduced, after they replace the parameters of the original type in the signature of the member. So for `type NumTo<type V> = Map<u16, V>;` and `Map<K, V> of(~K key, ~V value)` declared in `Map`, `NumTo:of(1, 6u8)` only deduces `V`, and `1` is a `u16`.

Inside the body of a type, a member is still named through a value or the path of the type ([Methods and receivers](functions.md#methods-and-receivers)). The comptime parameters of the type are visible there, so `Box<T>:wrap` in the body of `type Box<type T>` is the member of the current instantiation, whose comptime arguments are already known, and so is `self:wrap` in a member function with a receiver ([Paths](program.md#paths)), while `Box:wrap` deduces them as anywhere else.

```aoo
type Box<type T> {
    T value;

    public Box<T> wrap(~T value) => {value};
    public Box<T> copy(self) if Clone in T => Box<T>:wrap(self.value.clone()); // OK: The member of the current instantiation.
    public Box<T> twin(self) if Clone in T => self:wrap(self.value.clone()); // OK: `self:wrap` is `Box<T>:wrap`.
    public Box<T> again(self) if Clone in T => wrap(self.value.clone()); // Error: A member isn't a name in scope. Write `Box<T>:wrap`.
}

void boxes() {
    auto a = Box:wrap(5u32); // OK: `Box<u32>`.
    Box<u64> b = Box:wrap(5); // OK: `T` is `u64` from the expected type, so `5` is a `u64`.
    auto c = Box:wrap(5); // Error: Nothing gives `T` a type.
    auto d = Box<u8>:wrap(5); // OK
}
```

## Parameter packs

Types, traits, enums, functions and parametric constants can receive an arbitrary number of comptime parameters. The syntax is `<"type"|"trait"|"enum"|ReturnType> DeclName<Kind... comptimeParams>`. Functions can also receive an arbitrary number of runtime parameters through parameter packs. The syntax for declaring a parameter pack is `<ReturnType> DeclName<Kind... comptimeParams>(Kind... runtimeParams)`.

There may be multiple parameter packs in a declaration. A positional type can also hold one value of each type in a type parameter pack in a field pack ([Field packs](types.md#field-packs)).

In a runtime parameter list, two directly adjacent value packs are a compile error if one type can match the element types of both, as in `(u16... a, u16... b)`. A comptime parameter declared with `type` matches every type, so `(Ts... a, Us... b)`, `(Ts... a, u32... b)` and `(Maybe<Ts>... a, Maybe<u8>... b)` are errors too, and `(Maybe<Ts>... a, u8... b)` isn't. No call could give both packs elements without an ambiguity ([Distributing arguments](#distributing-arguments)). A parameter that isn't a pack can directly follow a pack, as in `(Ts... a, u32 b)`, and adjacent packs in a comptime parameter list aren't restricted, because they are usually deduced; a call that writes their arguments is checked when its arguments are distributed. A list of positional arguments for two adjacent packs that both accept every type, as in `Zip<u8, u16, u32>` for a type `Zip<type... Ks, type... Vs>`, can be split in several ways and is a compile error, so the arguments of one of the packs are named, as in `Zip<u8, u16, Vs := u32>` ([Named arguments](functions.md#named-arguments)).

When a comptime parameter pack with a type kind is used as the type of a runtime parameter, it means matching each of the received type to a runtime parameter of the same position. For example, `void func<type... Ts>(Ts... args)` can be called with `func<Type1, Type2>(arg1, arg2)`, where `arg1` is of type `Type1` and `arg2` is of type `Type2`. It's a compile error if the number of types in the pack doesn't match the number of runtime parameters, or if the types of the runtime parameters don't match the types in the pack. The pack can also be a part of the type ([Packs in the element type](#packs-in-the-element-type)).

Parameter packs can also have default values with the same syntax `<Type|Kind>... paramName := defaultValue {; defaultValue2}`, for example: `type... Ts := SomeType; SomeType2; SomeType3, ...`. When the default value is used, the pack is filled with the default value(s).

A pack is never used as a single value, type or trait. It's used through `...` expansion, indexing, iteration with `for ... in`, its reflection items and the element type of a value pack in a runtime parameter list ([Packs in the element type](#packs-in-the-element-type)).

The elements of a pack all have the same kind, and the kinds are those of comptime parameters ([Comptime parameters](#comptime-parameters)): types, traits and values. A pack declared with `type...`, `enum...` or a trait, as in `Display... Ts`, holds types, and each element must meet the requirement like the argument of a single parameter, so every type in this `Ts` implements `Display`. Otherwise the pack is used like one declared with `type...`, for example as the type of runtime parameters in `Ts... args`. A pack declared with `trait...` holds traits, and a comptime value pack like `u64... Ns`, a pack of runtime parameters like `Ts... args`, the elements of a field pack reached as `value.items` ([Field packs](types.md#field-packs)) and a pack of reflection handles like `T:type:fields` ([Reflection handles](reflection.md#reflection-handles)) hold values. A pack that holds values is a value pack. The values of a pack may have different types. In a comptime value pack whose type has an `auto` length, as in `u8[auto]... Pieces`, each element has the length of its own argument, which is how a function receives the pieces of a formatted string ([Formatted string arguments](functions.md#formatted-string-arguments)).

### Packs in the element type

In a runtime parameter list, the element type of a value pack, which is the type before its `...`, can contain a comptime parameter pack, as in `Maybe<Ts>... values`. The element type is then a pattern as in a [list expansion](#list-expansion), and each parameter has the type that the pattern gives for the element at its position. If `Ts` is `u8, u16`, `Maybe<Ts>... values` declares two parameters of the types `Maybe<u8>` and `Maybe<u16>`. A marker applies to every parameter, as in `Maybe<Ts>!... values` and `~Maybe<Ts>... values`.

The pattern follows [Binding pack elements](#binding-pack-elements), but it can't have a label:

1. Several packs advance together and must have equal lengths, as in `Entry<Ks, Vs>... entries`. A pack of values can be used where a value is allowed, as in `u8[Ns]... blocks`.
2. A `[` or `:` directly after a pack applies to the whole pack. So `Ts[]... values` is a compile error, and `Ts[0]... values` declares parameters that all have the first type of `Ts`. A pack of slices uses an alias, as in `Slice<Ts>... values` with `type Slice<type T> = T[];`.
3. A pack selected by an expansion inside the pattern belongs to that expansion. If no pack is left for the pattern itself, all the parameters have the same type, as in `Tuple<...Ts>... rows`.

Inside the function, `values[0]`, the loop variable of `for auto value in values` and each element of an expansion have the type of their own parameter.

The element type of a comptime value pack can't contain a pack. A field pack has rules of its own ([Field packs](types.md#field-packs)).

```aoo
enum Maybe<type T> { Some(T), None }
type Slice<type T> = T[];

usize count<type... Ts>(Maybe<Ts>... values) => Ts:len;
void slices<type... Ts>(Slice<Ts>... values) {}
void bare<type... Ts>(Ts[]... values) {} // Error: The brackets apply to the pack itself. Write `Slice<Ts>... values`.

void calls(Maybe<u8> a, Maybe<u16> b, u8 c) {
    count(a, b); // OK: `Ts` is `u8, u16`.
    count<u8, u16>(a, None); // OK: The second parameter is a `Maybe<u16>`.
    count(a, None); // Error: Nothing gives `Ts` its second element.
    count(a, c); // Error: `c` isn't a `Maybe`.
}
```

### Distributing arguments

Distribute the comptime arguments first and the runtime arguments second. In each list, identify the parameters supplied by name ([Named arguments](functions.md#named-arguments)). Match positional arguments in order, starting with the first parameter and stopping before the earliest parameter supplied by name. If there are no named arguments, the whole list is available. Each ordinary parameter takes one argument when reached. A pack takes a run of consecutive arguments, which can be empty. Once a parameter that isn't a pack receives no positional argument, no later parameter receives one either.

A comptime parameter left without an argument follows [Comptime argument deduction](#comptime-argument-deduction). A runtime parameter that isn't a pack must receive an argument or use a default allowed by [Default values](functions.md#default-values) and [Named arguments](functions.md#named-arguments). A named argument supplies its parameter alone, and for a pack it can supply several elements separated by `;` ([Named arguments](functions.md#named-arguments)). For example, in `void log<type... Ts>(Ts... values, bool newline := true)`, the call `log("ready", newline := false)` gives `values` one element.

A parameter can receive an argument only in these cases:

1. In the comptime list, the argument has the kind of the parameter: a type for a parameter that represents a type, a trait for a `trait` parameter, and a value for a parameter that represents a value ([Comptime parameters](#comptime-parameters)).
2. An argument whose type depends on an expected type, such as a numeric literal without a type suffix, a string literal, a bare variant name, `void` or a parametric function used as a value ([Deduction order](#deduction-order)), can be received by any parameter for which it would be valid with the type of the parameter as its expected type.
3. Any other value, except for the one of rule 4, can be received by a parameter that isn't a pack if its type is the type of the parameter or matches it as in deduction. It can be received by a value pack only if its type is the element type or matches it as in deduction. An argument is never converted implicitly ([Implicit conversions](expressions.md#implicit-conversions)).
4. An expression of type `^` can be received by any runtime parameter, because the call never happens ([NoReturn type](types.md#noreturn-type)). If this leaves several ways to distribute the arguments, the call is ambiguous as described below.
5. `auto` can be received by a parameter with a default value ([Default values](functions.md#default-values)), and it's then the only argument that parameter receives. A pack that receives `auto` takes all of its default values.

A type that names a comptime parameter whose argument isn't known yet is checked as a pattern, as in deduction, so `Ts` in `Ts... args` accepts a value of any type and `Maybe<Ts>` in `Maybe<Ts>... args` a value of any `Maybe` type, and whether the deduced arguments agree is checked after the distribution. When the types of a value pack are already known, as in `sink<u8, u16>(a, b)`, the pack receives exactly that many arguments.

There must be exactly one way to distribute the arguments. If there is none, the call is a compile error that reports the argument that can't be received, and if there are several, the call is a compile error that reports the arguments that more than one parameter can receive, which can be resolved with a type suffix, `as` or a named argument. After the distribution, each argument is checked against the parameter that receives it as an ordinary argument, and the type of that parameter is its expected type.

```aoo
void tail<type... Ts>(Ts... values, u32 last) {...}
void split(u64... wide, u32... narrow) {...}
void sum(u64... values) {...}

void calls(u32 x, u32 y) {
    tail(1u8, 2u32); // OK: `last` receives `2u32`, and `values` receives `1u8`.
    split(1u64, x, y); // OK: `x` and `y` can't be received by `wide`.
    split(x as u64, y); // OK
    split(1, 2); // Error: Both packs can receive `1`. Write `1u64` or `1u32`.
    sum(1, 2, 3); // OK: The literals get the type `u64`.
    sum(x); // Error: Implicit conversions don't apply to the elements of a pack. Write `x as u64`.
}
```

Two adjacent value packs that both accept every value can't be told apart, so a parameter that isn't a pack is placed between them, often of a marker type:

```aoo
type Then {}

void lockstep<type... Ks, type... Vs>(Ks... keys, Then sep, Vs... values) {...}

void pairs() {
    lockstep(1u8, 2u16, Then {}, 3u32); // OK: Only `sep` can receive `Then {}`.
}
```

### Expansion

A pack declaration keeps the suffix on the complete kind or type, as in `type... Ts`, `u8[auto]... Pieces` and `Ts... args`. At a use, `...` starts an expansion. The part repeated for each element is its *pattern*. A list expansion supplies zero or more consecutive items to one list. An expansion statement runs the instances of the pattern as consecutive statements. A fold combines the instances into one result.

#### List expansion

A list expansion occupies one whole positional item in a comptime argument list, a runtime argument list, a positional initializer list or the parameter list of a closure type or a function type ([Parameter lists of callable types](types.md#parameter-lists-of-callable-types)). In a named initializer list, its pattern is a field initializer that names its field by a handle, as in `T {...'f(.(T:type:fields'f) = make(values'f))}`, whose parentheses are always written ([Value construction](expressions.md#value-construction)). Write `...args` to forward a pack, `...transform(args)` to call a function once per element, and `...(args + 1)` to expand a sum. For example, if `args` contains `a` and `b`, `f(head, ...args, tail)` means `f(head, a, b, tail)`. Likewise `g<...Ts*>()` supplies a pointer type for every type in `Ts`. An empty pack supplies no items. Two expansions in the same list are independent, so `f(...xs, ...ys)` concatenates the two sequences even when their lengths differ.

The full form is `...(pattern)` or `...'name(pattern)`. The label, if present, touches both `...` and `(`. The two parentheses are part of the expansion syntax. The parentheses delimit the entire pattern. They are required for a labeled expansion and for every expansion inside another expansion's pattern, including one in a nested call, type argument or initializer. Ordinary enclosing parentheses and a [spread](expressions.md#expanding-a-value) don't impose this requirement.

Only an outermost, unlabeled list expansion may omit its parentheses. In this form `...` touches a postfix expression or postfix type and includes its complete postfix chain. A leading unary operator, a binary operation, a conversion with `as` or another lower-precedence form requires parentheses. Write `...(-args)`, `...(dup args)` and `...(args as u64)`. A `(` immediately after `...` always opens the pattern. A list expansion has no result on which to perform a further operation, so `f(...args + 1)` and `f(...(args).field)` are errors. Write `f(...(args + 1))` and `f(...args.field)`.

Expand the items before [distributing arguments](#distributing-arguments) or assigning positional fields. Each resulting item has the same expected type, access checks and effects as if written there directly. In particular, `consume(...(~args))` supplies `~a, ~b`, `bump(...args!)` supplies `a!, b!`, and `Triple [...args]` initializes its fields in order with one item per element using the ordinary move and `dup` rules. The pattern delimiters preserve the argument position of `~` and `!` ([Void contracts](functions.md#void-contracts), [Access overlap](ownership.md#access-overlap)). A named argument or a single formatted string interpolation can't receive a list expansion directly.

#### Expansion statements

An expansion statement runs a pattern once per element, as consecutive statements. It's written like a list expansion followed by `;`, with the same rules for the parentheses and the label, as in `...log(args);`, `...(~args);` and `...'a(row(...(combine(xs'a, ys))));`. The pattern is an expression that can be written as an expression statement ([Blocks](statements.md#blocks)), including an assignment and `expr else handler` ([Unwrapping with `else`](statements.md#unwrapping-with-else)), which need the parentheses, as in `...(total += args);` and `...(check(args) else return);`.

Each instance is an expression statement of its own, and the instances run in order. The value of an instance is discarded, and the prvalues created in it are destroyed before the next instance runs ([Evaluation order](expressions.md#evaluation-order)). An empty pack runs nothing.

```aoo
void appendPieces<u8[auto]... Pieces, type... Ts>(String! out, Ts... args) {
    ...appendPiece<Pieces>(out!, args);
}

void assign<type... Ts>(Tuple<...Ts>! target, ~Tuple<...Ts> source) {
    ...(target.items = source.items);
}
```

If both packs of `appendPieces` have two elements, its body means `appendPiece<Pieces[0]>(out!, args[0]); appendPiece<Pieces[1]>(out!, args[1]);`. The body of `assign` assigns the elements of the field pack `items` one by one ([Field packs](types.md#field-packs)).

A pattern that is only a place is a compile error, like any other statement that consists only of a place, so `...args;` is an error. Write `...(~args);` to destroy the elements of a pack that the function owns.

An expansion statement is a single statement, whatever the number of elements. So it can be a branch of an `if` or the body of a loop without braces, and `if (ready) ...log(args);` runs either all of the instances or none. It isn't an expression and has no result, so it can't be an initializer, an operand, the expression after `=>`, or `init` or `post` of a C-style loop. A function whose body only expands a statement is written with a block, as in `void logAll<type... Ts>(Ts... args) { ...log(args); }`.

#### Binding pack elements

Each list expansion, each expansion statement and each fold introduces a boundary, and so does the element type of a value pack in a runtime parameter list if it selects an element of a pack ([Packs in the element type](#packs-in-the-element-type)). Resolve every occurrence of a pack independently, using the following rules:

1. An explicit suffix label, as in `xs'outer`, selects the element for that enclosing boundary. The label touches the pack. The selected element retains its kind and, for a runtime parameter or an element of a field pack, its access rights and whether it's a place or a prvalue. Selection never copies or moves it. Further operations apply to that element.
2. A pack immediately followed by a path step `:` or a directly attached `[` is the whole pack. This holds for every bracket form, including an index, a slice, `[]` and `[auto]`. Grouping the operand makes no difference. If the operation doesn't exist on the pack, the use is an error even if every element supports it. A positional initializer list separated by trivia is a different construct. A pack used as the sequence of a [pack loop](#iterating-a-pack) also denotes the whole pack.
3. Every other pack occurrence in a pattern selects the current element of the **nearest** enclosing boundary, even if that boundary has a label. A pack can be a path such as `T:type:fields`, or the field pack access `value.items` ([Field packs](types.md#field-packs)). Outside an expansion there is no current element.

For example, `f(...combine(xs, ys[0]))` pairs every element of `xs` with the first element of `ys`. In `f(...'a(combine(xs, ys'a[0])))` the two packs advance together and the index selects the first member of each array in `ys`. The expression `args:len` always counts the pack. In `f(...'a(args'a:type:len))` each length is that of one array in the pack. In `g<...'a(Ts'a[2])>()` each type becomes the element type of a two-element array.

An expansion label is visible throughout its pattern, including nested patterns. It follows the [label scope rules](statements.md#break-and-continue). A suffix label must identify a visible expansion. A statement label can't select an element, and `break` and `continue` can't target an expansion. An implicit selection and an explicit selection can target the same boundary.

#### Nested expansion

Each boundary must have at least one element selection bound to it. A reference to a pack uses its declaration, a reflection path or a field pack access to identify that pack, independently of the type expected for the resulting item. Count selections in nested patterns that explicitly refer to this boundary. Whole-pack operations and selections bound to other boundaries don't count. Never reassign a selection to fill an empty boundary. For example, `f(...(g(...(xs))))` is an error because only the inner expansion selects elements.

Determine the participating packs of each boundary before instantiating it. A pack being selected may depend only on elements of strictly enclosing boundaries. In `Ts't:type:fields'f` the boundary `'t` must enclose `'f`. Depending on the same boundary or a descendant would require an element before the pack that supplies it is known.

All packs selected at one boundary must have equal lengths. Instantiate the pattern in order from index zero, using the same index for every selection at that boundary, including repeated uses of the same pack. Instantiate inner expansions separately for each outer instance. One pack can participate at several levels with independent indices. Each list expansion contributes items only to its immediate list.

```aoo
sink(...'a(row(...(combine(xs'a, ys)))));
sink(...'t(row(...'f(Ts't:type:fields'f:name))));
```

For `xs` containing `x0, x1` and `ys` containing `y0, y1`, the first call becomes `sink(row(combine(x0, y0), combine(x0, y1)), row(combine(x1, y0), combine(x1, y1)))`. Empty `ys` gives `sink(row(), row())`, and empty `xs` gives `sink()`. In the second call each type can have a different field count. Each field handle supplies its name.

Check the syntax, name bindings and boundary rules even for an empty pack. Only existing instances require element-dependent checks or evaluation. Ordinary evaluation rules apply to the expanded code. For example, `sink(...combine(args, next()))` calls `next()` once per element and never for an empty pack.

#### Folds

Write `...op(pattern)` or `...op'name(pattern)`, with the actual binary operator in place of `op`. The `...`, operator, optional label and opening parenthesis must all touch. A fold is a primary expression or a trait atom. It can occur wherever its single result is accepted, including in another expansion. It follows the same element binding, nesting and equal-length rules as a list expansion.

- Value folds allow `+`, `-`, `*`, `/`, `%`, `<<`, `>>`, `&`, `|`, `^`, `&&` and `||`. Comparisons, trait queries, ranges, assignments and transfers can't be folded.
- In a trait expression, `...|(Ts)` forms a union and `...&(Rs)` forms an intersection of types or traits ([Unions and intersections](traits.md#unions-and-intersections)). For example, `trait OneOf<type... Ts> = ...|(Ts);` makes `OneOf<u8, u16>` equivalent to `u8 | u16`. In a comptime argument the kind of the operands distinguishes these forms from bitwise folds.

A fold is always a **left fold**. For instances `a, b, c`, `...-(args)` means `((a - b) - c)`. In contrast, `...(-args)` supplies three separate negated items. A singleton fold yields the sole instance without calling an operator. For example, `...+(xs)` over a single `bool` yields that `bool` even though two `bool` operands cannot be added. Each binary step uses ordinary type checking and overload resolution with the previous result as its left operand. Intermediate types may differ. Preserve the evaluation and short-circuit rules of the resulting operations. Reassociation must preserve observable behavior.

If the pack is empty, a fold with `&&` is `true` and a fold with `||` is `false`. Both are compile-time known and have the type `bool`. So `...&&(Clone in Ts)` asks whether every element of `Ts` implements `Clone`, which is true if there are none, and `...||(Clone in Ts)` asks whether any of them does. Every other empty fold is a compile error, even inside a larger expression, because nothing gives its type or its value.

```aoo
bool all(bool... xs) => ...&&(xs);
bool any(bool... xs) => ...||(xs);
i32 sum(i32... xs) => ...+(xs);

void emptyFolds() {
    bool a = all(); // OK: `true`
    bool b = any(); // OK: `false`
    i32 c = sum(); // Error: The fold is empty.
}
```

For compile-time evaluation, check the expanded expression under the ordinary [compile-time rules](#compile-time-known-expressions). A value fold over compile-time arguments can itself supply a comptime argument. Short-circuiting affects evaluation only. All participating packs must still agree in length.

For example, `...+(args) * 2` doubles the sum. In `...+'a(...*(combine(xs'a, ys)))` each element of `xs` contributes one product over `ys`, and the outer fold adds those products.

### Iterating a pack

Iterating a pack with `for ... in` is unrolled at compile time: the body is instantiated once per element, in order, and the loop variable binds that element. The loop variable is declared with the kind of the elements: `for type U in Ts { body }` for a pack of types, where `enum` can be written instead of `type` if the pack is declared with `enum...`, `for trait R in Rs { body }` for a pack of traits, and `for Type x in values { body }` for a pack of values, where `Type` is usually `auto`, because the elements may have different types. A type or trait loop variable names its element like a comptime parameter. The loop variable of a pack of compile-time values, such as a comptime value pack or a pack of reflection handles, is the element itself, and it's compile-time known ([Compile-time known expressions](#compile-time-known-expressions)), so `auto!` can't be written for it. `break` leaves the whole loop, and `continue` goes on with the next element.

Iterating a value pack of runtime parameters with `for Type arg in args { body }`, or the elements of a field pack with `for Type item in value.items { body }`, binds each element as a view, like a loop over an array ([Iteration](statements.md#iteration)): `auto arg` is an immutable view, and `auto! arg` is a mutable view and requires `in args!` or `in value.items!` ([Mutability](ownership.md#mutability)). A loop never voids the pack, so `~auto arg` and `in ~args` are compile errors ([Void contracts](functions.md#void-contracts), [Moving and voiding](ownership.md#moving-and-voiding)). To consume the elements, expand the pack into a consuming position instead, as in `consumeAll(...(~args))`, `...consume(~args);` or `Type [...args]`.

A loop goes through one pack, and its body can have any number of statements and use `break` and `continue`. To go through several packs together, or to run a single expression for each element, use an [expansion statement](#expansion-statements).

### Length and indexing

The reflection item `Ts:len` is the number of elements of the comptime pack `Ts`, and `args:len` is the number of elements of the value pack `args`, both as a compile-time `usize`. A pack has no namespaces, so its items are written directly after it ([Reflection items](reflection.md#reflection-items)). `Ts[i]` and `args[i]`, where `i` is a compile-time known unsigned integer expression ([Compile-time known expressions](#compile-time-known-expressions)), name the element at index `i`; an index out of range is a compile error. `Ts[N]` always names an element, including inside an expansion. Use `...'a(Ts'a[N])` for an array of each element type ([Binding pack elements](#binding-pack-elements)).

## Compile-time known expressions

A compile-time known expression is an expression whose value is determined at compile time by the following rules alone. The rules don't depend on what the compiler is able to optimize, so whether an expression is compile-time known never changes with the optimization level or with the implementation.

1. Literals, except a C string ([Address constants](#address-constants)), the empty slice `[]` ([Slices](types.md#slices)), `void` as a value ([The value of `void`](types.md#the-value-of-void)), comptime parameters whose argument holds no address constant ([Comptime parameters](#comptime-parameters), [Address constants](#address-constants)), type comparisons like `T == String`, trait checks like `Number in T` ([Trait queries](traits.md#trait-queries)), and reflection items like `T:type:is_array` or `Ts:len` ([Reflection items](reflection.md#reflection-items)) are compile-time known. A call of the reflection item `E:enum:tag_of` is compile-time known if its argument is ([`enum` items](reflection.md#enum-items)).
2. An operator applied to operands of primitive types is compile-time known if all of its operands are: arithmetic, comparison, logical, bitwise and shift operators, and `as` between primitive types. The built-in `==` and `!=` on arrays, on slices, on an array and a slice, and on enums with a tag are too ([Built-in operators](expressions.md#built-in-operators)), if the elements or the payloads of every variant have primitive types or are such arrays, slices and enums themselves. An enum that contains itself through a slice is such an enum if its other payloads are, as for [equality](expressions.md#equality-of-arrays-slices-and-enums). So comparing names, as in `T:type:module != ""`, and comparing variants, as in `#target:os == Windows`, are compile-time known. `&&`, `||` and prefix `!` are also compile-time known if all of their operands are compile-time known and each one is a `bool` or a value with a built-in `op if`, such as a trait check ([Conditions](expressions.md#conditions)), as in `Clone in T && !(Copy in T)`. In the same way, a condition ([Conditions](expressions.md#conditions)) is compile-time known if it's a compile-time known expression that is a `bool` or a value with a built-in `op if`. A value whose type declares its own `op if` is tested by calling it, so it's never a compile-time known condition, even if the value is compile-time known. A value `if` ([`if`](statements.md#if)) is compile-time known if its condition is and the chosen branch is a compile-time known expression written without braces. A chosen branch with braces never is, even if it's only `{ break 20; }`, because a block consists of statements, which don't run at compile time. The other branches can be written either way, so `if (1 > 3) { break 10; } else 20` is compile-time known. They're only checked for syntax and aren't instantiated, like the untaken branch of a compile-time `if` ([Compile-time `if`](#compile-time-if)). In the same way, a value match ([`match`](statements.md#match)) is compile-time known if its matched expression is and the body of the chosen arm is `=> expression;` with a compile-time known expression ([Compile-time `match`](#compile-time-match)).
3. A value construction ([Value construction](expressions.md#value-construction)) or an enum variant construction ([Enum variant construction](expressions.md#enum-variant-construction)) is compile-time known if all of its initializers, including the default values of the fields that it leaves out, or its payload are, and its type has no destructor ([Destruction](ownership.md#destruction)). In the initial value of a global variable, the type can have a destructor if the constructed value becomes the value of the variable or a part of it ([Global variables](program.md#global-variables)). A use of such a variable isn't compile-time known.
4. A use of an immutable binding is compile-time known if the binding is initialized with a compile-time known expression and isn't voided or address-exposed before the use ([Pointer safety](ownership.md#pointer-safety)). Only the code that can run before the use counts, so neither the code after it nor a branch or an arm that a compile-time `if` or `match` discards does ([Compile-time `if`](#compile-time-if), [Compile-time `match`](#compile-time-match)). If the use is in a loop and the binding is declared outside of it, everything written in the loop counts, wherever it is and even in a discarded branch or arm, so that whether the use is compile-time known never depends on itself. A use of a mutable binding never is. Taking the address of an immutable global variable doesn't affect its uses, because its value never changes ([Global variables](program.md#global-variables)).
5. A use of a parametric constant is compile-time known ([Parametric constants](#parametric-constants)). Its arguments can hold address constants like other comptime arguments ([Address constants](#address-constants)), as long as its initializer is compile-time known for them. So for `u8 id<Ref R> = R.id;`, `id<(Ref {target = &uart0, id = 4})>` is compile-time known, because `id` doesn't use the address.
6. A lambda with an empty capture list ([Lambdas and captures](functions.md#lambdas-and-captures)), such as `[] u64 (u64 n) { return n * 2; }`, and a function declaration used as a value, such as `twice` in `[]usize(usize) f = twice;`, are compile-time known, because each of them is one known code pointer ([Representation](types.md#representation)). Any other expression whose type is a closure type without captures follows the other rules, so the result of a call that chooses between two functions isn't compile-time known. A lambda with captures never is, even if every initial value of its captures is compile-time known.
7. A field access `value.field` ([Member access](expressions.md#member-access)) is compile-time known if `value` is compile-time known and `field` is a field of its type ([Fields](types.md#fields)), as in `gate.open` or `origin<1>.x`. `pointer->field` never is, because it reads the pointee through a pointer, and neither is `value.name` on an enum without a tag, which reads the payload storage as another type ([Enums without a tag](types.md#enums-without-a-tag)).
8. An indexing `value[index]` is compile-time known if `value` is a compile-time known array or slice and `index` is compile-time known ([Indexing and slicing](expressions.md#indexing-and-slicing)), as in `primes[2]` for an immutable binding `primes` initialized with an array, `Names[0]` for a comptime value parameter `Names`, or `T:type:name[0]`. A call of the built-in `len()` is compile-time known if its receiver is a compile-time known slice, as in `"oak".len()` ([Slices](types.md#slices)). Indexing a pointer never is, because it reads through the pointer, and neither is a call of an index operator, a call of the built-in `ptr()` or a slicing, as in `"oak"[1..]`.
9. The [floating-point constants](types.md#floating-point-constants-and-bit-conversions) `inf` and `nan` are compile-time known. A call of the built-in `fromBits` is compile-time known if its argument is, and a call of the built-in `toBits` is compile-time known if its receiver is.
10. A range with both bounds is compile-time known if its bounds are ([Ranges](expressions.md#ranges)), so `Window<1..3>` is valid for a parameter `u8..u8 R`.
11. A compiler identifier is compile-time known where its definition says so ([Compiler identifiers](compiler-identifiers.md)).

A slice is compile-time known only if these rules lead to a string literal, a name produced by reflection ([Reflection items](reflection.md#reflection-items)), the text of an option ([`#build:option`](compiler-identifiers.md#buildoption)) or `[]`, because no other slice is compile-time known by itself. What is known is its length and its elements, which never change. The address of its elements isn't, so a compile-time known slice can't be a comptime argument ([Comptime parameters](#comptime-parameters)). A parameter `u8[auto] Name` takes the text as an array instead, as in `Tagged<"a">`.

The only calls that can be compile-time known are those of `E:enum:tag_of`, the built-in `len()` of a slice and the built-in floating-point bit conversions above. A call of a user-defined function, including a method or an operator function, never is. As a result, changing the body of a function never changes whether code that calls it compiles.

If a checked operation ([Built-in operators](expressions.md#built-in-operators)) fails in a compile-time known expression, such as an overflow, a division by zero, an invalid shift amount or an out-of-range index, it's a compile error instead of a panic. The right operand of a `&&` or `||` can't fail if the left operand is compile-time known and already decides the result, because it's never evaluated. So for a compile-time known `u8[] name`, `name.len() > 2 && name[2] == 'a'` is valid and compile-time known for a name of any length. Code after an early `return` has no such exception: after `if (name.len() < 3) return false;`, a use of `name[2]` is still a compile error for a shorter name, and it's written in the `else` branch instead ([Compile-time `if`](#compile-time-if)).

## Address constants

An address constant is `&g` or `&g!`, where `g` is a global variable ([Global variables](program.md#global-variables)) or a field or an element of one, reached with compile-time known indexes, as in `&config.limit` or `&table[2]`. A global variable exists for the whole run of the program, so its address never changes, but it's only fixed when the program is linked. An address constant is therefore not compile-time known, but it can be used where the compiler only has to store the address and never needs its value:

1. In the initial value of a global variable, the default value of a runtime parameter ([Default values](functions.md#default-values)) or the default value of a field ([Fields](types.md#fields)), either as the whole value, as in `Node* head = &first;`, or in a value construction, an initializer list or an enum variant construction that is compile-time known apart from its address constants, as in `Entry[2] entries = Entry[2] [{name = &alpha}, {name = &beta}];`.
2. As the argument of a comptime value parameter ([Comptime parameters](#comptime-parameters)), either as the whole argument for a parameter of a pointer type, as in `Device<&uart0>`, or inside an argument that is compile-time known apart from its address constants, as in `Key<(Ref {target = &uart0})>` for a parameter of the type `Ref`. As everywhere in such an argument, two addresses are the same if they're the addresses of the same place of the same global variable.

A C string ([C strings](lexical.md#c-strings)) is the address of its code units, which are stored for the whole run of the program like a global variable. It's treated like an address constant in the first of these positions, as in `u8* path = c"data.txt";` for a global variable. It can't be a comptime argument, because whether two literals with the same text have the same address isn't defined, so `c"a"` as the argument for a comptime parameter `u8* Text` is a compile error. Text is passed as an array instead, as in `Tagged<"a">` for a parameter `u8[auto] Name` ([Comptime parameters](#comptime-parameters)). A string literal that is a slice needs none of these rules, because it's compile-time known ([Compile-time known expressions](#compile-time-known-expressions)).

The implicit conversions of pointers apply to an address constant, which is still an address constant afterwards ([Implicit conversions](expressions.md#implicit-conversions)). An operation whose result depends on the address itself is a compile error in these positions: pointer arithmetic, a comparison, a conversion with `as`, the condition of a compile-time `if` ([Compile-time `if`](#compile-time-if)), and any other position that needs a compile-time known expression. So `bool same = &a == &b;` and `usize where = &a as usize;` are invalid global variables, and invalid field declarations too.

A comptime argument that holds an address constant doesn't lose these restrictions when it's read back through its parameter or the reflection item `value` of an argument handle ([Handle items](reflection.md#handle-items)). Neither does the default value of a field that is read through the item `default_value` of a field handle ([Field handles](reflection.md#field-handles)). So for `type Device<Port* P>`, `P` can initialize a field or be passed on as another comptime argument, but it can't be compared in a compile-time `if`. A field or an element of the argument that holds no address, such as `K.id` for a parameter `Key K` whose field `target` is an address, is compile-time known as usual.

Anywhere else, `&g` is an ordinary pointer value.

## Parametric constants

An immutable binding can declare comptime parameters, written after its name like those of a function: `Type name<comptimeParams> = initializer;`. It's called a parametric constant. Its initializer must be a compile-time known expression and can use the comptime parameters. It's used as `name<comptimeArgs>`, and each distinct list of arguments instantiates it once. The angle brackets are required even when the argument list is empty. After [distributing arguments](#distributing-arguments), a parameter that received no arguments takes its default if it has one. Without a default, a pack is empty and a missing argument for an ordinary parameter is a compile error.

```aoo
usize count<type... Ts> = Ts:len;
usize empty = count<>; // 0
bool isSmall<type T> = T:type:size <= 16;
usize larger<usize A, usize B> = if (A > B) A else B;
u64 factorial<u64 N> = if (N == 0) 1 else N * factorial<N - 1>;

void store<type T>(T value) {
    if isSmall<T> { ... } // A compile-time `if`.
    u8[larger<T:type:size, 8>] buffer = [0; larger<T:type:size, 8>];
}
```

A parametric constant can't be declared mutable. It can also be a local binding, in which case its initializer can use the comptime parameters of the enclosing declarations and the compile-time known immutable bindings in scope, as well as its own comptime parameters. It can use itself with other arguments, like `factorial` above.

## Compile-time `if`

An `if` whose condition is a compile-time known condition ([Compile-time known expressions](#compile-time-known-expressions)) is resolved at compile time. A value whose type declares its own `op if` isn't one ([Condition operator](expressions.md#condition-operator)), so `if gate { ... }` with a compile-time known `gate` of such a type is resolved at runtime, and all of its branches are checked. Such expressions include literals, comptime parameters, type comparisons like `T == String`, trait checks like `Number in T`, reflection items like `T:type:is_array` ([Arrays](types.md#arrays)) and parametric constants ([Parametric constants](#parametric-constants)).

Only the taken branch is type-checked and compiled. The other branches only need to be syntactically valid, so they may contain code that is invalid for the current comptime arguments. They can also contain compiler identifiers that the compiler doesn't provide ([Identifiers in discarded branches](compiler-identifiers.md#identifiers-in-discarded-branches)). For example, in `if T:type:is_array { ... obj[i] ... } else { ... obj.field ... }`, `obj[i]` isn't checked when `T` isn't an array.

The branches that aren't taken have no type, so a value `if` that is resolved at compile time has the type of its taken branch, and the branches don't need a common type. So for `type Small<usize N> = type(if (N > 8) true else 0 as u8);`, `Small<9>` is `bool` and `Small<8>` is `u8`. An alias can also select a type directly, without a value of it ([Selecting the type of an alias](types.md#selecting-the-type-of-an-alias)).

In an `else if` chain, this applies to each condition in order until one of them can only be known at runtime. From that condition on, the rest of the chain is an ordinary `if` and every branch is type-checked.

## Compile-time `match`

A `match` ([`match`](statements.md#match)) whose matched expression is compile-time known ([Compile-time known expressions](#compile-time-known-expressions)) is resolved at compile time, whether it's a statement match or a value match. A void marker before the matched expression makes no difference, so `match ~mode { ... }` is resolved at compile time if `mode` is compile-time known.

The first arm whose pattern matches is chosen, as at runtime, and only its body is type-checked and compiled. The bodies of the other arms are discarded and only need to be syntactically valid, like the untaken branches of a compile-time `if` ([Compile-time `if`](#compile-time-if)).

The arms themselves are checked as in any other `match` ([Patterns](statements.md#patterns)), whatever the value is: every pattern must be valid, including its payload binding, the arms must be exhaustive, and no arm can be covered completely by the arms before it. So leaving out a variant is a compile error even if the value is another variant.

If the chosen arm binds a payload, the binding counts as an immutable binding initialized with that payload, so a use of it is compile-time known under the same rules ([Compile-time known expressions](#compile-time-known-expressions)).

The `match` handler of `expr else` is always resolved at runtime ([Unwrapping with `else`](statements.md#unwrapping-with-else)).

```aoo
enum Season { Q1, Q2, Q3, Q4 }
enum Limit { Some(usize), None }

Season seasonOf<u8 Month>() => match Month {
    1..=3 => Q1;
    4..=6 => Q2;
    7..=9 => Q3;
    10..=12 => Q4;
    else => #error("Invalid month: ", Month); // Error for `seasonOf<0>`. It does nothing for `seasonOf<11>`.
};

usize capacity<Limit L> = match L { Some(n) => n; None => 16; }; // `capacity<Some(4)>` is `4`.
```

## Conditional declarations

A function, type or enum declaration can have a condition, written as `if condition` directly before its body: `ReturnType name<comptimeParams>(runtimeParams) if condition { ... }` for a function, and `type Name<comptimeParams> if condition { ... }` or `enum Name<comptimeParams> if condition { ... }` for a type or an enum. For a function, the condition follows partial void contracts ([Void contracts](functions.md#void-contracts)) and precedes the body, including an expression body `=> expr;`. For an enum, it follows the tag type and the traits, as in `enum Name<type T> as u8 for Trait if condition { ... }` ([Enum declarations](types.md#enum-declarations)), because an `as` after the condition would be read as a conversion in it ([`as`](expressions.md#as)). The `condition` is a compile-time known condition ([Compile-time known expressions](#compile-time-known-expressions)), such as `(u64(u64) in F)`, and can use the comptime parameters of the declaration, but not its runtime parameters.

A member function of a trait can have a condition too, which every implementation of the trait inherits ([Signatures of implementations](traits.md#signatures-of-implementations)).

A trait implementation can have a condition in the same way, written as `trait Trait in Type if condition { ... }`. Its condition, such as `Clone in T`, can use the comptime parameters that the implementation declares where the type is named ([Trait implementations](traits.md#trait-implementations)). If the condition evaluates to `true`, the implementation is included in the program, otherwise it's excluded.

Whether a type implements a trait is decided when it's needed, by evaluating the conditions of the implementations that cover the type. If evaluating a condition needs the answer to the same query again, directly or through other conditions, it's a compile error that reports the cycle, because the query would depend on its own answer. Only the queries that are actually evaluated count, so the right operand of `&&` doesn't if the left one is `false`. A query about another type isn't the same query, so `trait Show in Box<type T> if Show in T` has no cycle for `Box<Box<u8>>`.

```aoo
trait Plain in Box<type T> if !(Plain in Box<T>) {} // Error for every `Box<T>` that is checked against `Plain`: The condition depends on its own answer.
```

A function, type or enum declaration only exists for comptime arguments for which the condition is `true`, like a conditional trait implementation. Using the declaration directly with other arguments, such as calling the function or naming the type, is a compile error that reports the condition. When a [comparison](expressions.md#comparison-operators) looks up an operator on each operand, a declaration whose condition is `false` doesn't apply. If the other operand supplies an applicable operator, the comparison uses it. The body of an instantiation whose condition is `false` isn't type-checked.

```aoo
type Ring<type T, usize N> if N > 0 { ... }
void fill<type T, type... Ts>(T! target, Ts... values) if Ts:len == 3 { ... }

Ring<u8, 0> empty = {}; // Error: The condition `N > 0` of `Ring` is `false`.
```

A declaration without comptime parameters can have a condition too. If it's `false`, the declaration itself is a compile error, so the condition works as an assertion about compile-time known values, like `void initPages() if pageSize > 0 { ... }`.

A type or an enum with several declaration blocks ([Declaration blocks](types.md#declaration-blocks)) can write a condition on any of them. The type exists only for comptime arguments for which every written condition is `true`.