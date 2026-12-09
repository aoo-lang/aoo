# Traits

This chapter defines how types meet traits, how trait members are reached, and how a trait is used through a pointer.

## Trait declarations

A trait is declared with `trait Name { ... }`, optionally with comptime parameters, as in `trait Into<type T> { ... }`. Its body can contain field requirements ([Field requirements](#field-requirements)), member functions, operator functions and visibility specifiers ([Visibility](types.md#visibility)), and nothing else. Its members are public by default.

The receiver of a member function of a trait follows [Methods and receivers](functions.md#methods-and-receivers), and its type is the type that implements the trait, `type(self)`. A member function written with `;` instead of a body is required: every implementation of the trait must define it. A member function written with a body is a default implementation, which every implementation of the trait gets unless it defines the function itself. A default implementation can only use what the trait declares, such as its field requirements and its other member functions, because it doesn't know the type that implements the trait.

```aoo
trait HasBuffer {
    u8!* buffer;
    usize length;

    u8[] bytes(self) => self.buffer[..self.length]; // A default implementation.
    void clear(self!); // Required.
}
```

## Trait implementations

A type meets a trait through an implementation, which is written in one of two ways:

1. In the body of the type, as `trait Trait { ... }`, which implements the trait for the type being declared.
2. Out of line, at the top level of a file, as `trait Trait in Type { ... }`.

The body of an implementation defines the member functions of the trait for the type: every required function, and any function with a default implementation that the type replaces. A field requirement is met by the field of the type with the same name, so it isn't written in the implementation, and an implementation with nothing to define is written `trait Trait {}`. Defining a function that the trait doesn't declare is a compile error. A type has at most one implementation of a trait.

Either form can have a condition, as in `trait Clone if Clone in T { ... }`, and then it exists only if the condition is `true` ([Conditional declarations](compile-time.md#conditional-declarations)).

An out-of-line implementation for a parametric type declares the comptime parameters of the type where the type is named, as in `trait Clone in Vec<type T> if Clone in T { ... }`, which implements `Clone` for every `Vec<T>` that meets the condition. The parameters can be used in the condition and in the body. A comptime parameter written as the whole type, as in `trait Show in type T if Display in T { ... }`, would implement the trait for every type that meets the condition, and is a compile error.

An out-of-line implementation must be written in the module that declares the trait or in the module that declares the type. Writing it in any other module is a compile error, so that two modules can't both implement the same trait for the same type. An implementation isn't exported: it can be used wherever both the trait and the type are visible ([Exports](program.md#exports)).

```aoo
type Packet {
    u8!* buffer;
    usize length;

    trait HasBuffer {
        void clear(self!) => self.length = 0; // `bytes` comes from the default implementation.
    }
}

trait HasBuffer in Vec<type T> if T == u8 {...} // OK in the module of `HasBuffer` or of `Vec`.
trait Show in type T {...} // Error: A trait can't be implemented for every type at once.
```

An enum can declare that it meets traits with the `for Trait` syntax, written before `as` if both are present, as in `enum Person for Greets & Ages as u8 { ... }` ([Tag type](types.md#tag-type)). The trait must be a concrete trait ([Comptime parameters](compile-time.md#comptime-parameters)). The compiler checks that every variant in the enum satisfies the trait's requirements.

If not every variant satisfies the trait's requirements, a trait implementation, either inline or out of line, can be written for the enum with the conventional syntax `trait Trait in Enum {...}` to provide the missing cases. Otherwise it's a compile error. If such an implementation is present, the enum is always assumed to satisfy the trait's requirements, and calls dispatch to that implementation instead.

An enum can't meet a trait that has field requirements ([Field requirements](#field-requirements)), neither with `for Trait` nor with a trait implementation, because an enum has no fields: a payload's fields are reached only through a `match` ([`match`](statements.md#match)). Writing either is a compile error.

## Field requirements

Field requirements in traits are a view of the type's field of the same name. They don't introduce a new field and are not independent from the type's field.

Field requirements' visibility is public by default (same as methods) and is independent from the visibility of the type's field ([Visibility](types.md#visibility)). When accessing the field from a type instance like `instance.field`, it's subject to the visibility rules in the type declaration; when accessing the field from a trait like `(Trait in instance).field`, it's subject to the visibility rules in the trait declaration.

Field requirements must have exact type of the field they require, including mutability, nullability and pointer type. For example, if a trait has a field requirement `Type* fieldName`, the type implementing the trait must have a field named `fieldName` with the exact type `Type*`, not `Type`, `Type*!` or `Type!*?`.

Field requirements cannot have default values.

A field requirement can be met by a private field of the type, also by an implementation written in another module than the type, such as an out-of-line implementation in the module of the trait ([Trait implementations](#trait-implementations)). The field is then reached through the trait with the visibility of the trait. This is intended: a programmer who deliberately reaches a private field of a type from another module can do it through a trait, instead of computing an address with pointer arithmetic ([Design principles](introduction.md#design-principles)).

## Method resolution

Methods in traits are independent from methods in types, even if they have the same name and signature. They don't override each other and can coexist without conflict. This includes operator overloads.

If there is a conflict between a trait method and a type method, using `Type:method()` syntax will always try to call the type method, while `(Trait in Type):method()` syntax will always try to call the trait method.

Calling the method from an instance like `instance.method()` will try to call the type's method if it exists, otherwise, if exactly one of the visible traits implemented for the type has a method with the same name and signature, it will try to call that method. If there are multiple visible traits implemented for the type that have a method with the same name and signature, it's an ambiguity error.

These rules also apply to operator overloads, which are just special methods with symbolic names ([Operator overloading](expressions.md#operator-overloading)).

"Try to call" means the compiler checks whether the method exists and is callable with the given arguments, and:

1. tries the subsequent options if it doesn't exist,
2. reports an error about incorrect arguments if it exists but isn't callable with the given arguments, or
3. calls the method if it exists and is callable with the given arguments.

## Trait queries

A trait query is written with the binary `in`, which has the precedence of the relational operators ([Operator precedence](expressions.md#operator-precedence)).

The syntax for getting a declaration space trait implementation is `Trait in Type`, which evaluates to a trait-like compile time object that doesn't need to have a visible type and should usually be enclosed in parentheses.

The syntax for getting a memory space trait implementation is `Trait in instance`, which evaluates to a compile time object that behaves like a view to the instance from the trait, doesn't need to have a visible type, and should usually be enclosed in parentheses. This syntax can be used for getting a field specification from a trait ([Field requirements](#field-requirements)), in addition to calling a trait method on the instance.

The trait implementation object has a built-in condition block ([Condition blocks](expressions.md#condition-blocks)), which returns `true` if the type implements the trait and `false` otherwise at compile time. This allows it to be used as a condition ([Conditions](expressions.md#conditions)), for conditional branching based on trait implementation.

In a declaration space query `Trait in Type`, a function type can be written in place of the trait. `(ReturnType(ParamTypes...) in F)` is `true` if `F` is a closure type or a function type with exactly that signature ([Callable types](types.md#callable-types)), and `false` for an iterator type. Combined with a declaration condition ([Conditional declarations](compile-time.md#conditional-declarations)), it lets generic code accept any closure value or function value without converting it to a function type, so no block is allocated. Values of `F` can be called in such a declaration.

## Unions and intersections

Unions and intersections of types and traits are written with `|` and `&` respectively. A union or an intersection of the elements of a pack is written with a fold expansion, as in `Ts | ...` ([Parameter packs](compile-time.md#parameter-packs)).

## Trait aliases

A trait alias is declared with `trait Name = TraitExpression;`, optionally with comptime parameters, as in `trait OneOf<type... Ts> = Ts | ...;`. A trait expression is made of traits and types combined with `|` and `&` ([Unions and intersections](#unions-and-intersections)), folds of packs ([Parameter packs](compile-time.md#parameter-packs)) and grouping parentheses, as in `trait PrimitiveNumbers = u8 | u16 | u32 | u64 | i8 | i16 | i32 | i64 | f32 | f64;`.

A trait alias is another name for the trait it stands for, like a type alias for a type ([Type aliases](types.md#type-aliases)). It can be declared at the top level of a file, where it's visible in the whole module, or as a statement in a block, where it's visible from the end of its declaration statement to the end of the block, and it can use the comptime parameters of the enclosing declarations. It can't be declared in the body of a type or a trait.

## Trait pointers

A pointer to a trait, such as `Move*`, `Move!*` or `Move*?`, is a non-owning pointer to a value of a type that implements the trait, whose concrete type is only known at runtime. Calling a member function of the trait through it, for example `vehicle->move(hours)`, runs the concrete type's implementation.

A trait pointer is made of two parts, laid out in this order like fields ([Layout](types.md#layout)): the address of the value and the address of a dispatch table that holds the concrete type's implementation of the trait.

A trait pointer is created with `as` from a pointer to a type that implements the trait ([Conversions](expressions.md#conversions)), for example `&car as Move*`. The pointee mutability and nullability of the result match the source, so `&car!` converts to `Move!*`. Like other pointers, `Trait!*` converts implicitly to `Trait*` ([Conversions](expressions.md#conversions)).

A trait can be the pointee of a pointer only if every function it declares:

1. Has `self` or `self!` as its receiver. Functions without a receiver and functions consuming `~self` can't be called through a pointer.
2. Has no comptime parameters.
3. Doesn't mention `type(self)` outside of its receiver.

Using a trait that doesn't meet these requirements as a pointee is a compile error naming the offending function. Through a `Trait*`, only functions with a `self` receiver can be called; functions with a `self!` receiver need a `Trait!*`.

A field requirement of the trait can be reached through a trait pointer with `->`, as in `p->buffer`. The dispatch table holds the offset of the field in the concrete type, so `p->buffer` is the place at the address of the value plus that offset, and its type is the type of the requirement ([Field requirements](#field-requirements)). The place is mutable only through a `Trait!*`, its visibility is the visibility of the requirement in the trait, and like any place reached through a pointer, it can't be voided ([Pointer safety](ownership.md#pointer-safety)).

A trait pointer can't be dereferenced as a whole with `*`, because there is no value whose type is the trait itself. Only member function calls and field requirements with `->` are allowed.

Converting a trait pointer to `void*` or `usize` with `as` gives the address of the value and drops the dispatch table. A `void*` can't be converted back to a trait pointer, because nothing tells which dispatch table to use; it's converted to a pointer to the concrete type first, as in `raw as Square* as Shape*` ([`as`](expressions.md#as)).