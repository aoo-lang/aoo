# Compile-time evaluation and parametric declarations

This chapter defines comptime parameters and parameter packs, which expressions are known at compile time, and the constructs that are resolved at compile time: parametric constants, compile-time `if` and conditional declarations.

## Comptime parameters

A type, trait, enum or function declaration can have compile time parameters. If they have compile time parameters, they are called "parametric".

Providing an argument for a comptime parameter is called "instantiating" the parametric item. If the receiver no longer has any required comptime parameters after instantiation, it's called a "concrete" item. Else, it's still called a parametric item, because there are still some comptime parameters left. For example, if a trait `Trait` has a comptime parameter `type T, u64 N`, then `Trait<type T, 42>` is a parametric trait, while `Trait<SomeType, 42>` is a concrete trait.

Comptime parameters are compile-time values that can be used to control code generation. They are declared in the angle brackets `<>` after the type/trait/function/enum name in the declaration, with the `<` directly after the name, as in a comptime argument list ([The `<` token](expressions.md#the--token-1)). The first `>` outside of brackets closes the list, so a comparison, `&&` or `||` in a default value is written in parentheses, as in `bool Wide := (A > B)`.

The syntax is `paramKind paramName`, where `paramKind` can be `trait` (meta-trait), `enum`, a trait or a type.

If `paramKind` is `trait`, the parameter represents an arbitrary trait.

If `paramKind` is `enum`, the parameter represents an arbitrary enum type. It's a type parameter like one declared with `type`, with the extra requirement that its argument is an enum type, so `void debug<enum E>(E value)` is the same as `void debug<type E>(E value) if E:type:is_enum` ([Conditional declarations](#conditional-declarations), [`type` items](reflection.md#type-items)).

If `paramKind` is a trait, the parameter represents a type that implements the trait. In particular, if `paramKind` is `type`, the parameter represents an arbitrary type.

If `paramKind` is a type, the parameter represents a comptime value of that type. The length of an array type can be written `auto`, as in `u8[auto] Name`, and is then deduced from the argument ([Arrays](types.md#arrays)).

The type of a comptime value parameter must be one of the following, so that whether two arguments are the same value is always decided at compile time, which decides whether two instantiations are the same ([Type identity](types.md#type-identity)):

1. An integer type or `bool`. Two arguments are the same if their values are equal.
2. `f32` or `f64`. Two arguments are the same if they have the same bits. So a NaN is the same as itself, and `0.0` and `-0.0` are different arguments, although `0.0 == -0.0` is `true`, because they can give different results, as in `1.0 / x`.
3. A pointer type or a nullable pointer type. The argument is an address constant or, for a nullable pointer type, `void` ([Address constants](#address-constants)). Two arguments are the same if they're the addresses of the same place of the same global variable, or both `void`.
4. A closure type without captures or its nullable type ([Nullable closure types](types.md#nullable-closure-types)). Two arguments are the same if they come from the same declaration or lambda expression, or are both `void` ([Comparing closure and function values](types.md#comparing-closure-and-function-values)).
5. An array type or a range type whose element or bound type is allowed, such as `u8[auto]` for a string or `usize..usize`. Two arguments are the same if their elements or bounds are.
6. A compound type, or an enum type with a tag, that has no destructor and whose field or payload types are all allowed ([Destructors](ownership.md#destructors)). Two arguments are the same if their fields are, or if they hold the same variant and their payloads, if any, are the same.

Any other type, such as a slice, a function type, an iterator type, a trait pointer, an enum without a tag or a type with a destructor, is a compile error as the type of a comptime value parameter.

Comptime parameters can also have default values and can be passed by name or by position in the same way as runtime parameters ([Default values](functions.md#default-values), [Named arguments](functions.md#named-arguments)). Both default declarations and named arguments use `:=`. For example, a declaration can use `functionName<type type1 := defaultType, trait param2 := defaultTrait>(...)`, and a call can specify `functionName<type1 := SomeType, param2 := SomeTrait>(...)`.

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
5. A type parameter pack used as the element type of a value pack, as `Ts` in `Ts... args`, which is deduced from the arguments that the value pack receives, in order ([Distributing arguments](#distributing-arguments)).

A comptime parameter isn't deduced from any other position, such as inside `type(expr)` or a reflection item. A `trait` parameter is never deduced.

Matching doesn't apply implicit conversions, because an argument is never converted implicitly ([Implicit conversions](expressions.md#implicit-conversions)). The type attributes are matched exactly:

1. A comptime parameter written as a pointee or an element without `!` gets the `!` of the argument, like the reflection item `ElementType` ([`type` items](reflection.md#type-items)): `T*` matches `u8!*` with `T` as `u8!` and `u8*` with `T` as `u8`, and `T[]` matches `u8![]` with `T` as `u8!`. So a parameter of type `T*` accepts a pointer with either pointee mutability, and writing through it is valid only in the instantiations where `T` has the `!`. A pointee or an element written with `!` matches only one with `!`, and the comptime parameter doesn't get it: `T!*` matches `u8!*` with `T` as `u8`, but doesn't match `u8*`. A `!` that `T` gets this way doesn't make a declaration of type `T` mutable ([Mutability](ownership.md#mutability)).
2. A nullable pointer type matches only a nullable pointer: `T*?` matches `u8*?` with `T` as `u8`, but doesn't match `u8*`, which is passed as `p as u8*?`. A non-nullable pointer type doesn't match a nullable pointer.
3. The mutability of a binding isn't part of its type ([Mutability](ownership.md#mutability)), so `T value` matches a `u8!` binding with `T` as `u8`.

An array doesn't match a slice, because an array doesn't convert to a slice implicitly: `T[]` doesn't match a `u8[4]`. The array is sliced instead, as in `first(bytes[..])` ([Range bounds](expressions.md#range-bounds)). A string literal for `T[]` is also an array, because nothing but the literal decides `T`, so `first("abc")` is a compile error. A string literal becomes a slice only when the expected type is already a slice, as for a parameter `u8[]` ([Encoding](lexical.md#encoding)).

If two arguments deduce different arguments for the same comptime parameter, the call is a compile error. No common type is chosen, so `max(1u8, 2u16)` is a compile error, and so is `max<u16>(1u8, 2u16)`, because `1u8` isn't converted to `u16` implicitly, like any other argument. `max(1u16, 2u16)` is written instead.

### Deduction order

Deduction runs after the arguments are distributed to the parameters ([Distributing arguments](#distributing-arguments)), and it doesn't depend on the order of the arguments. It runs in these steps:

1. The parameters are matched against the arguments whose type doesn't depend on an expected type. These arguments are skipped: numeric literals without a type suffix and the expressions made only of them ([Types of numeric literals](lexical.md#types-of-numeric-literals)), string and character literals ([Encoding](lexical.md#encoding)), initializer lists without a type name ([Value construction](expressions.md#value-construction)) and bare variant names ([Enum variant construction](expressions.md#enum-variant-construction)).
2. The comptime parameters that are still unknown are deduced by matching the return type against the expected type of the call ([Expected type](expressions.md#expected-type)). The return type is matched in the direction of an implicit conversion from it to the expected type, so a return type `T!*` matches an expected type `Node*?` with `T` as `Node`. The expected type never changes what step 1 deduced: in `u64 total = max(a, b);` with two `u32` arguments, `T` is `u32`, and the result is converted to `u64`.
3. The declared type of each runtime parameter whose comptime parameters are now known is the expected type of its argument. A skipped argument gets its type this way, and a string literal is encoded for its parameter ([Encoding](lexical.md#encoding)).
4. The comptime parameters that are still unknown are matched against the skipped string and character literals, with the types they have without an expected type, such as `u8[N]`, and step 3 is applied again.
5. A comptime parameter that is still unknown takes its default value, and step 3 is applied again. A comptime parameter without a default value is a compile error asking for the argument.

```aoo
T max<type T>(T a, T b) {...}
T parse<type T := u64>(u8[] text) {...}
T* first<type T>(T[] items) {...}
bool same<type C, usize N>(C[N] a, C[N] b) {...}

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
    u32 port = parse(text); // OK: `T` is `u32` from the expected type.
    auto size = parse(text); // OK: `T` is the default `u64`.
}
```

### Deducing the parameters of a type

A member function without a receiver ([Methods and receivers](functions.md#methods-and-receivers)) can be called through a parametric type written without its comptime arguments, as in `SharedPtr:adopt(5u32)`. The comptime parameters of the type are then deduced together with those of the function, as if the function declared them before its own: `SharedPtr<T> adopt(~T obj)` declared in `type SharedPtr<type T>` is deduced like `SharedPtr<T> adopt<type T>(~T obj)`. An enum variant constructed through a parametric enum written without its comptime arguments is deduced the same way, with its payload as the argument ([Enum variant construction](expressions.md#enum-variant-construction)).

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

Types, traits, enums and functions can receive an arbitrary number of comptime parameters. The syntax is `<"type"|"trait"|"enum"|ReturnType> DeclName<Kind... comptimeParams>`. Functions can also receive an arbitrary number of runtime parameters through parameter packs. The syntax for declaring a parameter pack is `<ReturnType> DeclName<Kind... comptimeParams>(Kind... runtimeParams)`.

There may be multiple parameter packs in a declaration.

In a runtime parameter list, two directly adjacent value packs are a compile error if their elements have the same type, as in `(u16... a, u16... b)`, or if the element type of one of them is a type parameter declared with `type`, which accepts every type, as in `(Ts... a, Us... b)` and `(Ts... a, u32... b)`. No call could give both packs elements without an ambiguity ([Distributing arguments](#distributing-arguments)). A parameter that isn't a pack can directly follow a pack, as in `(Ts... a, u32 b)`, and adjacent packs in a comptime parameter list aren't restricted, because they are usually deduced; a call that writes their arguments is checked when its arguments are distributed.

When a comptime parameter pack with a type kind is used as the type of a runtime parameter, it means matching each of the received type to a runtime parameter of the same position. For example, `void func<type... Ts>(Ts... args)` can be called with `func<Type1, Type2>(arg1, arg2)`, where `arg1` is of type `Type1` and `arg2` is of type `Type2`. It's a compile error if the number of types in the pack doesn't match the number of runtime parameters, or if the types of the runtime parameters don't match the types in the pack.

Parameter packs can also have default values with the same syntax `<Type|Kind>... paramName := defaultValue {; defaultValue2}`, for example: `type... Ts := SomeType; SomeType2; SomeType3, ...`. When the default value is used, the pack is filled with the default value(s).

A pack is never used as a single value, type or trait. It's used through `...` expansion, indexing, iteration with `for ... in` and its reflection items.

The elements of a pack all have the same kind, and the kinds are those of comptime parameters ([Comptime parameters](#comptime-parameters)): types, traits and values. A pack declared with `type...` or `enum...` holds types, a pack declared with `trait...` holds traits, and a comptime value pack like `u64... Ns`, a pack of runtime parameters like `Ts... args` and a pack of reflection handles like `T:type:fields` ([Reflection handles](reflection.md#reflection-handles)) hold values. A pack that holds values is a value pack. The values of a pack may have different types. In a comptime value pack whose type has an `auto` length, as in `u8[auto]... Pieces`, each element has the length of its own argument, which is how a function receives the pieces of a formatted string ([Formatted string arguments](functions.md#formatted-string-arguments)).

### Distributing arguments

The positional arguments of a call are distributed to the parameters in order. A parameter that isn't a pack receives one argument, and a pack receives a run of consecutive arguments, which can be empty. The comptime argument list and the runtime argument list are distributed separately, the comptime one first. In the comptime list, the arguments written in the call are received from the first parameter on, and once a parameter that isn't a pack receives none, the later parameters receive none either; they are deduced or take their default values ([Comptime argument deduction](#comptime-argument-deduction)). In the runtime list, every parameter that isn't a pack receives an argument.

A parameter can receive an argument only in these cases:

1. In the comptime list, the argument has the kind of the parameter: a type for a parameter that represents a type, a trait for a `trait` parameter, and a value for a parameter that represents a value ([Comptime parameters](#comptime-parameters)).
2. An argument whose type depends on an expected type, such as a numeric literal without a type suffix, a string literal or a bare variant name ([Deduction order](#deduction-order)), can be received by any parameter for which it would be valid with the type of the parameter as its expected type.
3. Any other value can be received by a parameter that isn't a pack if its type is the type of the parameter or matches it as in deduction. It can be received by a value pack only if its type is the element type or matches it as in deduction. An argument is never converted implicitly ([Implicit conversions](expressions.md#implicit-conversions)).
4. `auto` can be received by a parameter with a default value ([Default values](functions.md#default-values)), and it's then the only argument that parameter receives. A pack that receives `auto` takes all of its default values.

A type that names a comptime parameter whose argument isn't known yet is checked as a pattern, as in deduction, so `Ts` in `Ts... args` accepts a value of any type, and whether the deduced arguments agree is checked after the distribution. When the types of a value pack are already known, as in `sink<u8, u16>(a, b)`, the pack receives exactly that many arguments.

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

`...` expands a pattern. A pattern is an expression or a type expression that names one or more packs, such as `args`, `dup args`, `Ts*` or `Wrapper<Ts>`. Expanding it instantiates the pattern once per element of the packs, in order, with each pack name replaced by that element. A pattern that names several packs expands them in lockstep, and the packs must have the same length. Naming a pack outside of a pattern that is expanded, iterated or reflected is a compile error.

There are two forms of expansion:

1. List expansion `pattern...`, written as an item of a comptime argument list, a runtime argument list or a positional initializer list ([Value construction](expressions.md#value-construction)). It expands to the instantiated patterns separated by commas: `f(args...)` becomes `f(a0, a1, a2)`, `g<Ts*...>()` becomes `g<T0*, T1*, T2*>()`, `Type [args...]` becomes `Type [a0, a1, a2]`, and an empty pack expands to no items. In an initializer list, each expanded item initializes a field like any other positional initializer, so it voids its element, and the field count and types are checked after the expansion. Call-site markers are part of the pattern: `f(~args...)` becomes `f(~a0, ~a1, ~a2)` ([Void contracts](functions.md#void-contracts)), and `f(args!...)` becomes `f(a0!, a1!, a2!)` ([Mutability](ownership.md#mutability)). Each expanded argument is checked as an ordinary argument, including the overlap rule of [Access overlap](ownership.md#access-overlap).
2. Fold expansion `pattern op ...`, in which `...` is the right operand of the binary operator `op`. It expands to the instantiated patterns joined by `op`: `Ts | ...` becomes `T0 | T1 | T2`. Currently `op` can only be the union `|` or the intersection `&` of type expressions ([Unions and intersections](traits.md#unions-and-intersections)). Both are commutative and associative, so the order of the operands doesn't matter, and there is only this one form. The fold is an ordinary operand of the surrounding expression, so `T | Ts | ...` is the union of `T` and every element of `Ts`. Folding an empty pack is a compile error, because there is no union or intersection of no types. For example, with `trait OneOf<type... Ts> = Ts | ...;`, `OneOf<u8, u16>` is `u8 | u16`, and `OneOf<>` is a compile error.

The `...` of a list expansion directly follows its pattern, as in `args...`, and so does the `...` of a pack declaration, as in `type... Ts` and `Ts... args`. The `...` of a spread directly precedes its operand, as in `...existingValue`. Trivia is allowed around the `...` of a fold expansion and of a hole ([Holes](program.md#holes)), so the trivia around a `...` shows which of these it is.

A `...` in the right operand position of a binary operator is always a fold expansion. It doesn't conflict with list expansion, whose `...` follows a complete item, or with the spread `...existingValue` of an initializer ([Value construction](expressions.md#value-construction)), whose `...` precedes its operand.

### Iterating a pack

Iterating a pack with `for ... in` is unrolled at compile time: the body is instantiated once per element, in order, and the loop variable binds that element. The loop variable is declared with the kind of the elements: `for type U in Ts { body }` for a pack of types, where `enum` can be written instead of `type` if the pack is declared with `enum...`, `for trait R in Rs { body }` for a pack of traits, and `for Type x in values { body }` for a pack of values, where `Type` is usually `auto`, because the elements may have different types. A type or trait loop variable names its element like a comptime parameter. The loop variable of a pack of compile-time values, such as a comptime value pack or a pack of reflection handles, is the element itself, and it's compile-time known ([Compile-time known expressions](#compile-time-known-expressions)), so `auto!` can't be written for it. `break` leaves the whole loop, and `continue` goes on with the next element.

Iterating a value pack of runtime parameters with `for Type arg in args { body }` binds each element as a view. Like any iterator-based loop, the loop variable is a view of the element ([Iteration](statements.md#iteration)): `auto arg` is an immutable view, and `auto! arg` is a mutable view and requires `in args!` ([Mutability](ownership.md#mutability)). A loop never voids the pack, so `~auto arg` and `in ~args` are compile errors ([Void contracts](functions.md#void-contracts), [Moving and voiding](ownership.md#moving-and-voiding)). To consume the elements, expand the pack into a consuming position instead, as in `consumeAll(~args...)` or `Type [args...]`.

### Length and indexing

The reflection item `Ts:len` is the number of elements of the comptime pack `Ts`, and `args:len` is the number of elements of the value pack `args`, both as a compile-time `usize`. A pack has no namespaces, so its items are written directly after it ([Reflection items](reflection.md#reflection-items)). `Ts[i]` and `args[i]`, where `i` is a compile-time known unsigned integer expression ([Compile-time known expressions](#compile-time-known-expressions)), name the element at index `i`; an index out of range is a compile error. Because a pack is never a single type, `Ts[N]` without `...` always names an element; `Ts[N]...` is a pattern that expands to array types.

## Compile-time known expressions

A compile-time known expression is an expression whose value is determined at compile time by the following rules alone. The rules don't depend on what the compiler is able to optimize, so whether an expression is compile-time known never changes with the optimization level or with the implementation.

1. Literals, except a string literal of a slice type ([Address constants](#address-constants)), `void` as the null value of a nullable pointer or a nullable closure type ([Expected type](expressions.md#expected-type)), comptime parameters ([Comptime parameters](#comptime-parameters)), type comparisons like `T == String`, trait checks like `T in Number` ([Trait queries](traits.md#trait-queries)), and reflection items like `T:type:is_array` or `Ts:len` ([Reflection items](reflection.md#reflection-items)) are compile-time known. A call of the reflection item `E:enum:tag_of` is compile-time known if its argument is ([`enum` items](reflection.md#enum-items)).
2. An operator applied to operands of primitive types is compile-time known if all of its operands are: arithmetic, comparison, logical, bitwise and shift operators, and `as` between primitive types. This includes `==` and `!=` on arrays of primitive elements ([Built-in operators](expressions.md#built-in-operators)), so comparing names like `T:type:module != ""` is compile-time known. `&&`, `||` and prefix `!` are also compile-time known if all of their operands are compile-time known and each one is a `bool` or a value with a built-in condition block, such as a trait check ([Conditions](expressions.md#conditions)), as in `Clone in T && !(Copy in T)`. In the same way, a condition ([Conditions](expressions.md#conditions)) is compile-time known if it's a compile-time known expression that is a `bool` or a value with a built-in condition block. A value whose type declares its own condition block is tested by running that block, which is like a function call, so it's never a compile-time known condition, even if the value is compile-time known. A value `if` whose branches are written without braces ([`if`](statements.md#if)) is compile-time known if its condition and the chosen branch are. The other branches are only checked for syntax and aren't instantiated, like the untaken branch of a compile-time `if` ([Compile-time `if`](#compile-time-if)).
3. A value construction ([Value construction](expressions.md#value-construction)) or an enum variant construction ([Enum variant construction](expressions.md#enum-variant-construction)) is compile-time known if all of its initializers or its payload are, and its type has no destructor ([Destruction](ownership.md#destruction)).
4. A use of an immutable binding is compile-time known if the binding is initialized with a compile-time known expression and is never voided or address-exposed ([Pointer safety](ownership.md#pointer-safety)). A use of a mutable binding never is.
5. A use of a parametric constant with compile-time known arguments is compile-time known ([Parametric constants](#parametric-constants)).
6. A closure value without captures is compile-time known, because it's only a code pointer ([Representation](types.md#representation)). This covers a lambda with an empty capture list ([Lambdas and captures](functions.md#lambdas-and-captures)), such as `[] u64 (u64 n) { return n * 2; }`, and a function declaration used as a value, such as `twice` in `[]usize(usize) f = twice;`. A lambda with captures never is, even if every initial value of its captures is compile-time known.
7. A field access `value.field` ([Member access](expressions.md#member-access)) is compile-time known if `value` is compile-time known and `field` is a field of its type ([Fields](types.md#fields)), as in `gate.open` or `origin<1>.x`. `pointer->field` never is, because it reads the pointee through a pointer, and neither is `value.name` on an enum without a tag, which reads the payload storage as another type ([Enums without a tag](types.md#enums-without-a-tag)).
8. An indexing `value[index]` is compile-time known if `value` is a compile-time known array and `index` is compile-time known ([Indexing and slicing](expressions.md#indexing-and-slicing)), as in `primes[2]` for an immutable binding `primes` initialized with an array, or `Names[0]` for a comptime value parameter `Names`. Indexing a slice or a pointer never is, because it reads through a pointer, and neither is a call of an index operator.

Other than a call of `E:enum:tag_of`, a function call is never compile-time known. This includes member functions and the operator functions of non-primitive types. As a result, changing the body of a function never changes whether code that calls it compiles.

If a checked operation ([Built-in operators](expressions.md#built-in-operators)) fails in a compile-time known expression, such as an overflow, a division by zero, an invalid shift amount or an out-of-range index, it's a compile error instead of a panic.

## Address constants

An address constant is `&g` or `&g!`, where `g` is a global variable ([Global variables](program.md#global-variables)) or a field or an element of one, reached with compile-time known indexes, as in `&config.limit` or `&table[2]`. A global variable exists for the whole run of the program, so its address never changes, but it's only fixed when the program is linked. An address constant is therefore not compile-time known, but it can be used where the compiler only has to store the address and never needs its value:

1. In the initial value of a global variable, either as the whole value, as in `Node* head = &first;`, or in a value construction, an initializer list or an enum variant construction that is compile-time known apart from its address constants, as in `Entry[2] entries = Entry[2] [{name = &alpha}, {name = &beta}];`.
2. As the argument of a comptime value parameter of a pointer type ([Comptime parameters](#comptime-parameters)), as in `Device<&uart0>`.

A string literal of a slice type ([Encoding](lexical.md#encoding)) holds the address of its code units, which are stored for the whole run of the program like a global variable, so it's treated like an address constant in the same positions, as in `u8[] banner = "AOO";` for a global variable.

The implicit conversions of pointers apply to an address constant, which is still an address constant afterwards ([Implicit conversions](expressions.md#implicit-conversions)). An operation whose result depends on the address itself is a compile error in these positions: pointer arithmetic, a comparison, a conversion with `as`, the condition of a compile-time `if` ([Compile-time `if`](#compile-time-if)), and any other position that needs a compile-time known expression. So `bool same = &a == &b;` and `usize where = &a as usize;` are invalid global variables. Anywhere else, `&g` is an ordinary pointer value.

## Parametric constants

An immutable binding can declare comptime parameters, written after its name like those of a function: `Type name<comptimeParams> = initializer;`. It's called a parametric constant. Its initializer must be a compile-time known expression and can use the comptime parameters. It's used as `name<comptimeArgs>`, and each distinct list of arguments instantiates it once. All required comptime parameters must be given, and a parametric constant can't be used without its arguments.

```aoo
bool isSmall<type T> = T:type:size <= 16;
usize larger<usize A, usize B> = if (A > B) A else B;
u64 factorial<u64 N> = if (N == 0) 1 else N * factorial<N - 1>;

void store<type T>(T value) {
    if isSmall<T> { ... } // A compile-time `if`.
    u8[larger<T:type:size, 8>] buffer = [0; larger<T:type:size, 8>];
}
```

A parametric constant can't be declared mutable. It can also be a local binding, in which case its initializer can use the comptime parameters of the enclosing declarations and the compile-time known immutable bindings in scope, as well as its own comptime parameters. It can use itself with other arguments, like `factorial` above. The implementation may limit the depth of nested instantiations, and exceeding the limit is a compile error.

## Compile-time `if`

An `if` whose condition is a compile-time known condition ([Compile-time known expressions](#compile-time-known-expressions)) is resolved at compile time. A value whose type declares its own condition block isn't one, so `if gate { ... }` with a compile-time known `gate` of such a type is resolved at runtime, and all of its branches are checked. Such expressions include literals, comptime parameters, type comparisons like `T == String`, trait checks like `T in Number`, reflection items like `T:type:is_array` ([Arrays](types.md#arrays)) and parametric constants ([Parametric constants](#parametric-constants)).

Only the taken branch is type-checked and compiled. The other branches only need to be syntactically valid, so they may contain code that is invalid for the current comptime arguments. For example, in `if T:type:is_array { ... obj[i] ... } else { ... obj.field ... }`, `obj[i]` isn't checked when `T` isn't an array.

In an `else if` chain, this applies to each condition in order until one of them can only be known at runtime. From that condition on, the rest of the chain is an ordinary `if` and every branch is type-checked.

## Conditional declarations

A function, type or enum declaration can have a condition, written as `if condition` directly before its body: `ReturnType name<comptimeParams>(runtimeParams) if condition { ... }` for a function, and `type Name<comptimeParams> if condition { ... }` or `enum Name<comptimeParams> if condition { ... }` for a type or an enum. For a function, the condition follows partial void contracts ([Void contracts](functions.md#void-contracts)) and precedes the body, including an expression body `=> expr;`. For an enum, it follows the traits and the tag type, as in `enum Name<type T> for Trait as u8 if condition { ... }` ([Enum declarations](types.md#enum-declarations)), because an `as` after the condition would be read as a conversion in it ([`as`](expressions.md#as)). The `condition` is a compile-time known condition ([Compile-time known expressions](#compile-time-known-expressions)), such as `(u64(u64) in F)`, and can use the comptime parameters of the declaration, but not its runtime parameters.

A trait implementation can have a condition in the same way, written as `trait Trait in Type if condition { ... }`. Its condition, such as `Clone in T`, can use the comptime parameters that the implementation declares where the type is named ([Trait implementations](traits.md#trait-implementations)). If the condition evaluates to `true`, the implementation is included in the program, otherwise it's excluded.

A function, type or enum declaration only exists for comptime arguments for which the condition is `true`, like a conditional trait implementation. Because there's no overloading ([Function declarations](functions.md#function-declarations)), nothing else can be chosen instead, so using the declaration with other arguments, such as calling the function or naming the type, is a compile error that reports the condition. The body of an instantiation whose condition is `false` isn't type-checked.

```aoo
type Ring<type T, usize N> if N > 0 { ... }
void fill<type T, type... Ts>(T! target, Ts... values) if Ts:len == 3 { ... }

Ring<u8, 0> empty = {}; // Error: The condition `N > 0` of `Ring` is `false`.
```

A declaration without comptime parameters can have a condition too. If it's `false`, the declaration itself is a compile error, so the condition works as an assertion about compile-time known values, like `void initPages() if pageSize > 0 { ... }`.

A type or an enum with several declaration blocks ([Declaration blocks](types.md#declaration-blocks)) can write a condition on any of them. The type exists only for comptime arguments for which every written condition is `true`.