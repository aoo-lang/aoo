# Traits

This chapter defines how types meet traits, how trait members are reached, and how a trait is used through a pointer.

## Trait declarations

A trait is declared with `trait Name { ... }`, optionally with comptime parameters, as in `trait Into<type T> { ... }`. Its body can contain field requirements ([Field requirements](#field-requirements)), member functions, operator functions other than `op if` ([Condition operator](expressions.md#condition-operator)) and visibility specifiers ([Visibility](types.md#visibility)), and nothing else. Its members are public by default.

The receiver of a member function of a trait follows [Methods and receivers](functions.md#methods-and-receivers), and its type is the type that implements the trait, `type(self)`. A member function written with `;` instead of a body is required: every implementation of the trait must define it, unless its condition is `false` for the implementation ([Signatures of implementations](#signatures-of-implementations)). A member function written with a body is a default implementation, which every implementation of the trait gets unless it defines the function itself. A default implementation can only use what the trait declares, such as its field requirements and its other member functions, because it doesn't know the type that implements the trait.

```aoo
trait HasBuffer {
    u8!* buffer;
    usize length;

    u8[] bytes(self) => self.buffer[..self.length]; // A default implementation.
    void clear(self!); // Required.
}
```

A default implementation can still ask which other traits the type implements, with a trait query ([Trait queries](#trait-queries)). A query about `self` or `type(self)` is answered for the type that implements the trait, separately for each implementation, and the members of the other trait are reached through the trait implementation object, as in `(Named in self).name()`. If a type doesn't implement `Named`, using the object this way is a compile error for that type, unless it's in a branch or an arm that a compile-time `if` or `match` discards ([Compile-time `if`](compile-time.md#compile-time-if), [Compile-time `match`](compile-time.md#compile-time-match)). The query doesn't add any members to `self`: `self.name()` is a compile error even in a branch where `Named in self` is `true`.

```aoo
trait Named {
    u8[] name(self);
}

trait Described {
    u8[] describe(self) {
        if Named in self {
            return (Named in self).name(); // OK: Only compiled for the types that implement `Named`.
        }

        return "unnamed";
    }
}
```

Two other uses that name a trait explicitly are also checked for the type that implements the trait, like a query: `type(self)` as the argument for a comptime parameter that requires the other trait, whether it's written or deduced, as in `show(self)` for a function `void show<Named T>(T value)` ([Comptime parameters](compile-time.md#comptime-parameters)), and the conversion of `&self` to a pointer to the other trait, as in `&self as Named*` ([Trait pointers](#trait-pointers)). They're compile errors for a type that doesn't implement `Named`, unless they're in a discarded branch.

The comptime parameters of the trait and of the function aren't restricted this way. Their arguments are known in each instantiation, as in any other parametric declaration.

## Trait implementations

A type meets a trait through an implementation, which is written in one of two ways:

1. In the body of the type, as `trait Trait { ... }`, which implements the trait for the type being declared.
2. Out of line, at the top level of a file, as `trait Trait in Type { ... }`.

The body of an implementation defines the member functions of the trait for the type: every required function, and any function with a default implementation that the type replaces, which a forwarding implementation of the trait can rule out ([Forwarding implementations](#forwarding-implementations)). A field requirement is met by the field of the type with the same name, so it isn't written in the implementation, and an implementation with nothing to define is written `trait Trait {}`. Defining a function that the trait doesn't declare is a compile error. Each function must have the signature that the trait declares ([Signatures of implementations](#signatures-of-implementations)). A type has at most one implementation of a trait. Each instantiation of a parametric trait is a trait of its own ([Type identity](types.md#type-identity)), so a type can implement both `Into<u8>` and `Into<u16>`, with at most one implementation of each.

A function defined by an implementation can name its parameters differently from the trait, but these names are only used in its own body. A call of the function uses the parameter names and the default values of the trait's declaration ([Named arguments](functions.md#named-arguments), [Default values](functions.md#default-values)), however the call is written: on an instance, through a trait implementation object ([Trait queries](#trait-queries)) or through a trait pointer ([Trait pointers](#trait-pointers)). So the meaning of a call that only relies on the trait doesn't depend on the type that implements it. A parameter in an implementation can't have a default value, and writing one is a compile error. These rules apply to runtime and comptime parameters.

```aoo
trait Scale {
    i32 scaled(self, i32 factor := 1);
}

type Square {
    public i32 side;

    trait Scale {
        i32 scaled(self, i32 k) => self.side * k; // OK: `k` is only used in this body.
    }
}

i32 triple<Scale T>(T x) => x.scaled(factor := 3); // OK: The name comes from `Scale`.
i32 same(Square square) => square.scaled(); // OK: `factor` is `1`.
```

Either form can have a condition, as in `trait Clone if Clone in T { ... }`, and then it exists only if the condition is `true` ([Conditional declarations](compile-time.md#conditional-declarations)).

An out-of-line implementation for a parametric type declares the comptime parameters of the type where the type is named, as in `trait Clone in Vec<type T> if Clone in T { ... }`, which implements `Clone` for every `Vec<T>` that meets the condition. An implementation for the types that a type construct builds declares its parameters inside the construct in the same way ([Implementations for constructed types](#implementations-for-constructed-types)). The parameters can be used in the condition and in the body. A comptime parameter written as the whole type, as in `trait Show in type T if Display in T { ... }`, would implement the trait for every type that meets the condition, and is a compile error. In the same way, the comptime arguments of the trait can't be comptime parameters declared by the implementation, as in `trait Into<type U> in Celsius { ... }`, which would implement every instantiation of `Into` at once and is a compile error. They can use the parameters declared for the type, as in `trait Into<T> in Wrapper<type T> { ... }`, which implements one instantiation of `Into` for each `Wrapper<T>`.

An out-of-line implementation must be written in the module that declares the trait or in the module that declares the type. Writing it in any other module is a compile error. A primitive type and a type built by a type construct, such as `u8[]` or `Point*`, aren't declared by any module, so an implementation for one of them is written in the module of the trait.

A type has at most one implementation of a trait in the whole program, whether the implementations are inline or out of line and whichever files they're in. This is checked for concrete types: if two implementations of a trait cover the same concrete type and the conditions of both are `true` for it, checking the type against the trait is a compile error that reports both. So `trait Show in Box<type T> if Number in T` and `trait Show in Box<type T> if !(Number in T)` can both exist. Two implementations without a condition are always a compile error if their implemented types are the same apart from the names of the parameters.

An implementation has no visibility, and `private`, `public` and `export` can't be written before it. It holds in the whole program, also in code where the trait or the type can't be named. The visibility of the trait and of the type only limits which code can name them ([Visibility of top-level declarations](program.md#visibility-of-top-level-declarations)). So generic code in another module uses the implementations of a private type that it's instantiated with, and `Trait in T` has the same value wherever it's written. An implementation that only a part of the program should use is written for a trait or a type that only this part can name.

The comptime arguments of the trait can't be less visible than both the declaration of the trait and the type that implements it are. A public declaration exported by `export module:` counts as exported here too, even when the module exports it only under another name ([Re-exports](program.md#re-exports)). If the trait `Into` and the type `Line` are exported, `trait Into<Node> in Line { ... }` with a private type `Node` is a compile error, because `line.into()` in another file would give a value of `Node` ([Types in the interface of a declaration](program.md#types-in-the-interface-of-a-declaration)). If `Line` is private too, the implementation is valid. A conversion that only one file needs is written as a private function instead.

```aoo
module app;

import std:format:Display;

type Point {...} // Private to this file.
trait Display in Point {...} // OK: `print` in `std:io` uses it for a `Point`, although `std:io` can't name `Point`.

trait Debug {...} // Private to this file.
export type Line {...}
trait Debug in Line {...} // OK: Other files can't name `Debug`, so they can't call its methods.

export trait Into<type T> {...}
trait Into<Point> in Line {...} // Error: `Point` is private, but `Into` and `Line` are exported.
trait Into<Line> in Point {...} // OK: `Point` is private, so only this file can name the implementing type.
```

A `!` at the outermost level of a type doesn't affect which traits the type implements, because it only says whether a value can be modified ([Postfix type constructs](types.md#postfix-type-constructs)). `u8!` implements exactly the traits that `u8` implements, through the same implementations, and `type(self)` in them is `u8`. An implementation is therefore written for the type without this `!`, and `trait Show in u8! { ... }` is a compile error.

This applies wherever a type is checked against a trait: the requirement of a comptime parameter ([Comptime parameters](compile-time.md#comptime-parameters)), a trait query ([Trait queries](#trait-queries)) and the payload types of an enum that forwards a trait. It also applies to a type in a requirement ([Requirements](#requirements)), so a `!` at the outermost level of either side is ignored, and `(u8 | u16) in u8!` is `true`. Every other type attribute counts: `(u8[] | u16[]) in u8![]` and `(u8* | u16*) in u8*?` are `false`. A type comparison doesn't ignore the `!`, so `u8! == u8` is `false` ([Type identity](types.md#type-identity)).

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

### Signatures of implementations

A function in an implementation must have the signature that the trait declares, after `type(self)` is replaced with the implementing type and the comptime parameters of the trait with their arguments. The callers of the function only know the trait, so these parts must be the same:

1. The receiver, or that there is none.
2. The number, the kinds and the requirements of the comptime parameters.
3. The number, the order and the types of the runtime parameters, and whether each one is an immutable view, a mutable view or a void contract parameter ([View parameters](functions.md#view-parameters), [Void contracts](functions.md#void-contracts)).
4. The fields listed by a partial void contract.
5. The return type.

Only what a caller can't observe can differ: the names of the parameters, and whether the function can modify a parameter or a receiver that it owns, so `~Text! text` implements `~Text text` and `~self!` implements `~self`. A function in an implementation can't have a condition of its own ([Conditional declarations](compile-time.md#conditional-declarations)). If the trait declares one for the function, it applies without being repeated.

A value pack in the runtime parameter list ([Parameter packs](compile-time.md#parameter-packs)) stands for one parameter per element. If the replaced comptime parameters decide the number of its elements, an implementation can declare these parameters separately, as a pack or partly as both, because the signature is the same. So for `trait Sink<type... Ts>` with `void put(self, Ts... values);`, an implementation of `Sink<u8, u16>` can declare `void put(self, u8 small, u16 large)`, and one of `Sink<u8, ...Us>` for a type with the parameter `type... Us` can declare `void put(self, u8 first, Us... rest)`. Each separate parameter needs the marker of the pack, so `~Ts... values` becomes `~u8 small, ~u16 large`. If the caller decides the number of elements, as for `bool... flags` or for `Vs... values` with a comptime parameter `type... Vs` of the function itself, the implementation has to declare a pack too. A call isn't affected by this choice, because it uses the parameters of the trait's declaration, such as `values`.

A required function whose condition is `false` for the comptime arguments of the trait and the implementing type doesn't exist for that type, so an implementation doesn't have to define it. An implementation can still define it, for example because it covers other types for which the condition is `true`, and the body then isn't type-checked for the types for which it's `false`. A condition that uses comptime parameters of the function itself doesn't make the function optional, because its value isn't known until the function is called.

```aoo
trait Store {
    void put(self!, ~Text text);
    void show(self, Text text);
}

type Log {
    trait Store {
        void put(self!, ~Text! line) {} // OK: Only the name and the mutability of an owned parameter differ.
        void show(self, ~Text text) {} // Error: `Store` declares `text` as an immutable view.
    }
}

trait Gate<type T> {
    void open(self) if T == u8;
}

type Door {
    trait Gate<u8> { void open(self) {} } // `open` is required.
    trait Gate<u16> {} // OK: `open` doesn't exist for `Gate<u16>`.
}

trait Sink<type... Ts> {
    void put(self, Ts... values);
}

type Printer {
    trait Sink<u8, u16> { void put(self, u8 small, u16 large) {} } // OK: `Ts... values` stands for a `u8` and a `u16`.
    trait Sink<u8> { void put(self, u8... values) {} } // Error: `Sink<u8>` declares exactly one parameter.
}
```

### Implementations for constructed types

An out-of-line implementation can cover all types that a type construct builds, by declaring comptime parameters inside the implemented type. A parameter can be declared in these positions, at any depth:

1. As the pointee of a pointer type or the element type of a slice or an array, as in `trait Show in type T[] if Show in T { ... }` and `trait Same in type T* { ... }`.
2. As the length of an array type, as in `trait Hash in u8[usize N] { ... }`. Its type must be `usize`.
3. As the yield type or the return type of an iterator type, as in `trait Adapters in type Y~>type R { ... }` ([Iterator types](types.md#iterator-types)).
4. As a comptime argument of a named type, as in `trait Clone in Vec<type T> { ... }`, or of the trait that a trait pointer points to, as in `trait Show in Source<type T>* { ... }`.

A parameter in the first or the third position is declared with `type`, and any requirement on it is written in the condition. A parameter can't be used in another position of the implemented type, so types whose parts must be equal are selected with a condition too, as in `trait Pipe in type Y~>type R if Y == R { ... }`. A parameter can't be declared inside a closure type, a function type or a range type, so `trait Run in type R(type A) { ... }` is a compile error.

An implementation for a function type, such as `trait Show in u8(u8) { ... }`, also covers every closure type with the same signature, because a function type leaves the captures open ([Open arguments](#open-arguments)). Its body is checked separately for each type that it's used for, like the body of a parametric declaration ([Checking parametric declarations](compile-time.md#checking-parametric-declarations)), and `type(self)` in it is that type. An implementation for a closure type covers only that closure type, so `trait Show in u8(u8) { ... }` and `trait Show in []u8(u8) { ... }` both cover `[]u8(u8)` and can't both exist ([Trait implementations](#trait-implementations)).

A type is covered if it matches the implemented type part by part, as in deduction ([Comptime argument deduction](compile-time.md#comptime-argument-deduction)). In particular, a pointee or an element declared without `!` gets the `!` of the type, so `type T[]` covers `u8![]` with `T` as `u8!`, and `type T*` doesn't cover a `u8*?`. A trait isn't a type, so `type T*` doesn't cover trait pointers either. `type(self)` is the whole covered type.

```aoo
trait Hash {
    u64 hash(self);
}

trait Hash in u8 {...}
trait Hash in type T[] if Hash in T {...} // OK: For `u8[]`, `u8![]`, `u8[][]` and so on.
trait Hash in u8[usize N] {
    u64 hash(self) => self[..].hash(); // OK: `N` is part of the type, and `self` is a `u8[N]`.
}

trait Counted {
    u64 count(~self);
}

trait Counted in type Y~>type R {
    u64 count(~self) {
        u64! n = 0;
        for auto item in self { n++; }
        return n;
    }
}

void hashes(u8[] text, u8[2] key, ~u32~>void numbers) {
    u64 a = "ab".hash(); // OK: `"ab"` is a `u8[]`, so `T` is `u8`.
    u64 b = text.hash(); // OK
    u64 c = key.hash(); // OK: `N` is `2`.
    u64 d = numbers.count(); // OK: `Y` is `u32` and `R` is `void`.
}
```

An enum can meet traits by forwarding to its payloads with the `for` syntax, written after `as` if both are present, as in `enum Person as u8 for Greets & Ages { ... }` ([Tag type](types.md#tag-type)). `for` takes one concrete trait ([Comptime parameters](compile-time.md#comptime-parameters)) or several joined with `&`, and meets each of them. A union, or a type written in place of a trait, can't be met this way, and writing one after `for` is a compile error ([Unions and intersections](#unions-and-intersections)).

`enum E for Trait` is a shorthand for an implementation `trait Trait in E { ... }` that the compiler writes. For each member function `f` of the trait, the implementation matches the receiver and calls `f` on the payload of the active variant, passing the other arguments unchanged: a `self` receiver is matched as `match self` and passes a view of the payload, a `self!` receiver as `match self!` and passes a mutable view, and a `~self` receiver as `match ~self` and moves the payload ([`match`](statements.md#match)). For a variant whose payload type is `P`, the call is `(Trait in P):f`, so a function with a default implementation runs whatever `P` runs, whether `P` replaces the default or not. The comptime arguments of `f` are passed on as they are. A variant without a payload has nothing to forward to, so the call does nothing for it, which is only possible for a function that returns `void`.

The compiler checks that the implementation can be written this way. Otherwise, `for Trait` is a compile error that names the variant or the function that breaks one of these rules:

1. The payload type of every variant with a payload implements the trait.
2. Every member function of the trait has a receiver ([Methods and receivers](functions.md#methods-and-receivers)), because a function without one has no value whose variant it could follow.
3. No member function of the trait mentions `type(self)` outside of its receiver, because the function of a payload takes and returns the type of the payload rather than `E`.
4. If a variant has no payload, every member function of the trait returns `void`.

For a parametric enum, such as `enum Maybe<type T> for Show`, these rules are checked for each instantiation, and an instantiation that breaks them is a compile error.

An enum that writes `for Trait` can't also have an implementation of `Trait`, inline or out of line, because a type has at most one implementation of a trait. To choose what each variant does, the enum leaves out `for Trait`, and its implementation matches the receiver itself.

```aoo
trait Area {
    f64 area(self);
}

trait Grow {
    void grow(self!, f64 factor);
}

type Circle {...} // Implements `Area` and `Grow`.
type Square {...} // Implements `Area` and `Grow`.

enum Shape for Area & Grow {
    Round(Circle),
    Box(Square),
}

enum Figure for Area {
    Round(Circle),
    Nothing, // Error: `Nothing` has no payload, but `area` doesn't return `void`.
}

enum Resizable for Grow {
    Round(Circle),
    Nothing, // OK: `grow` returns `void`, so it does nothing for `Nothing`.
}

enum Plain for Area {
    Round(Circle),

    trait Area { // Error: `Plain` already meets `Area` through `for Area`.
        f64 area(self) => 0.0;
    }
}
```

In `Shape`, `for Area` stands for an implementation whose `area` is `match self { Round(p) => (Area in Circle):area(p); Box(p) => (Area in Square):area(p); }`, and `for Grow` for one whose `grow` is `match self! { Round(p) => (Grow in Circle):grow(p!, factor); Box(p) => (Grow in Square):grow(p!, factor); }`.

An enum can't meet a trait that has field requirements ([Field requirements](#field-requirements)), neither with `for Trait` nor with a trait implementation, because an enum has no fields: a payload's fields are reached only through a `match` ([`match`](statements.md#match)). Writing either is a compile error.

## Field requirements

Field requirements in traits are a view of the type's field of the same name. They don't introduce a new field and are not independent from the type's field.

Field requirements' visibility is public by default (same as methods) and is independent from the visibility of the type's field ([Visibility](types.md#visibility)). When accessing the field from a type instance like `instance.field`, it's subject to the visibility rules in the type declaration; when accessing the field from a trait like `(Trait in instance).field`, it's subject to the visibility rules in the trait declaration.

Field requirements must have exact type of the field they require, including mutability, nullability and pointer type. For example, if a trait has a field requirement `Type* fieldName`, the type implementing the trait must have a field named `fieldName` with the exact type `Type*`, not `Type`, `Type*!` or `Type!*?`.

The type of a field requirement can mention `type(self)`, which is the type that implements the trait, as in `type(self)*? next;`. A type `Task` meets this requirement with a field `next` of the type `Task*?`. The field can't be accessed through a pointer to the trait ([Trait pointers](#trait-pointers)).

Field requirements cannot have default values.

A field requirement can be met by a private field of the type, also by an implementation written in another module than the type, such as an out-of-line implementation in the module of the trait ([Trait implementations](#trait-implementations)). The field is then reached through the trait with the visibility of the trait. This is intended: a programmer who deliberately reaches a private field of a type from another module can do it through a trait, instead of computing an address with pointer arithmetic ([Design principles](introduction.md#design-principles)).

## Method resolution

Methods in traits are independent from methods in types, even if they have the same name and signature. They don't override each other and can coexist without conflict. This includes operator overloads.

If there is a conflict between a trait method and a type method, using `Type:method()` syntax will always try to call the type method, while `(Trait in Type):method()` and `Trait:method(instance)` syntax will always try to call the trait method.

A path keeps the two kinds of methods apart. `Type:method` only names a method that the type declares itself. A method of a trait is named from a trait implementation object, `(Trait in Type):method` or `(Trait in instance).method` ([Trait queries](#trait-queries)), or called through the path of the trait, as in `Trait:method(instance)`.

A call `Trait:method(instance, args)` is the same as `(Trait in T):method(instance, args)`, where `T` is the static type of `instance`. It never calls a method that `T` declares itself. In a function with a comptime parameter `<Trait T>`, it therefore always calls the method of `Trait`, while `instance.method(args)` calls the method of `T` itself if there is one. The call follows these rules:

1. `Trait` must be one concrete trait ([Comptime parameters](compile-time.md#comptime-parameters)), so a union or an intersection can't be used, nor an alias for one. The comptime arguments of a parametric trait are written, as in `Into<u32>:into(x)`. They aren't deduced from the call, because a type can implement several instantiations of the trait.
2. The method must have a receiver. No argument gives the type for a static member function, which is called as `(Trait in Type):create()`.
3. The argument for the receiver is the first one, or the second one for an operator function whose form puts `self` second. If the trait declares several forms of the operator, the form is chosen as in any call through a path ([Operator overloading](expressions.md#operator-overloading)). It has no expected type, and its static type must implement `Trait`. A pointer isn't followed, so for a pointer `p` to a type that implements `Trait`, the call is `Trait:method(*p)`. A trait pointer can't be dereferenced, so its methods are only called with `->` ([Trait pointers](#trait-pointers)).
4. `Trait:method` must be called. Without a call, nothing gives the type, so a function value is made from `(Trait in Type):method`.

```aoo
trait Show {
    u8 show(self);
    type(self) blank();
}

type Page {
    public u8 show(self) => 1;

    trait Show {
        u8 show(self) => 2;
        Page blank() => {};
    }
}

u8 own<Show T>(T value) => value.show(); // OK: `1` for `Page`, whose own method comes first.
u8 shown<Show T>(T value) => Show:show(value); // OK: `2` for `Page`.

void pages(Page page, Page* pointer) {
    u8 a = Show:show(page); // OK: `2`
    u8 b = Show:show(*pointer); // OK: `2`
    u8 c = Show:show(pointer); // Error: `Page*` doesn't implement `Show`.
    Page d = Show:blank(); // Error: `blank` has no receiver. Write `(Show in Page):blank()`.
    auto e = Show:show; // Error: Without a call, nothing gives the type. Write `(Show in Page):show`.
}
```

Calling the method from an instance like `instance.method()` will try to call the type's method if it exists. Otherwise, it looks for the method among the traits implemented for the type that are names in scope where the call is written ([Scopes](program.md#scopes)): the traits declared in the file, the traits imported by name, and the trait aliases in scope, which stand for their traits ([Trait aliases](#trait-aliases)). A trait that can only be reached through a path, such as `m:Trait` after `import module m;` or `module:Trait` for a trait in another file of the module, isn't one of them ([Imports](program.md#imports), [Paths](program.md#paths)), so an implementation added elsewhere never changes what such a call means in a file where that trait isn't a name in scope. The traits are found by the name of the method alone, not by its parameters, because there's no overloading ([Function declarations](functions.md#function-declarations)). If exactly one of them has a method with that name, the call will try to call that method. If more than one has, it's an ambiguity error, which is resolved by naming the trait, as in `Trait:method(instance)` or `(Trait in instance).method()`. If none has, it's a compile error.

These rules also apply to operator overloads, which are just special methods with symbolic names ([Operator overloading](expressions.md#operator-overloading)). When an operator is written in an expression, a built-in operator that can take the operands counts as the type's own, so a trait never changes what a built-in operator does, and each form of a binary operator is looked up separately. For [comparisons](expressions.md#comparison-operators), lookup on the right operand uses the same operator for equality and the opposite operator for ordering. For example, `a < b` looks for `op<` on the type of `a` and `op>` on the type of `b`. The condition operator `op if` can't be declared in a trait ([Condition operator](expressions.md#condition-operator)).

"Try to call" means the compiler checks whether the method exists and is callable with the given arguments, and:

1. tries the subsequent options if it doesn't exist,
2. reports an error about incorrect arguments if it exists but isn't callable with the given arguments, or
3. calls the method if it exists and is callable with the given arguments.

## Requirements

A type or a trait can be used as a requirement. It's written as the kind of a comptime parameter, as in `<Hash K>` ([Comptime parameters](compile-time.md#comptime-parameters)), or on the left of a trait query, as in `Hash in K` ([Trait queries](#trait-queries)). As the kind of a comptime parameter, a single type declares a value parameter instead, as in `<u8 N>`.

A type meets a requirement in these cases:

| Requirement | A type meets it if |
|---|---|
| A concrete trait, such as `Hash` or `Into<u8>` | it implements the trait ([Trait implementations](#trait-implementations)) |
| A concrete type other than a function type, such as `User` or `u8[]` | it's this type |
| A function type, such as `u8(u8)` | it's this function type or a closure type with the same signature, whatever it captures ([Callable types](types.md#callable-types)) |
| A parametric type or trait without its comptime arguments, such as `Map` or `Into` | it meets one of its instantiations |
| A union, such as `A \| B` | it meets at least one of its members ([Unions and intersections](#unions-and-intersections)) |
| An intersection, such as `A & B` | it meets all of its members |

A `!` at the outermost level of a type is ignored, both in the requirement and in the type that is checked ([Trait implementations](#trait-implementations)).

`X in Y` is `true` if `X` is one of the requirements that `Y` meets, and `false` otherwise. So the `in` of a query has the same direction as the one of an implementation: `trait Hash in User { ... }` gives `Hash` to `User`, `Hash in User` asks whether `User` has it, and `(Hash in User):hash(user)` uses it. For example, a `type User` that implements `Hash` and `Into<u8>` meets `User`, `Hash`, `Into<u8>`, `Into`, `Hash & Into<u8>` and every union with one of them as a member, such as `User | u8`.

A trait, a union or an intersection on the right meets the requirements that follow from it, as `Draw & Click` meets `Draw` ([Traits on the right](#traits-on-the-right)). It always meets itself, like a type does, so `X in X` is `true`. If `X in Y` and `Y in Z` are `true`, so is `X in Z`, because `Z` meets everything that follows from `Y`.

### Open arguments

A parametric type or trait written without its comptime arguments leaves them open, so a type meets it whatever they are: `Map in T` asks whether `T` is a `Map<K, V>` for any `K` and `V`, and `Into in T` whether `T` implements any instantiation of `Into`. An alias that gives only some of the arguments leaves the others open, as `type NumTo<type V> = Map<u16, V>;` does ([Type aliases](types.md#type-aliases)). Giving an argument makes the requirement stricter, so `Map in NumTo<u8>` is `true`, while `NumTo in Map<u8, u8>` is `false`.

A function type leaves the captures open in the same way. `[]u8(u8)` gives an empty capture list, so only the closure type without captures meets it, while `u8(u8)` is met by closure types with any captures. A nullable closure type doesn't meet a function type, because a nullable closure value can't be called ([Nullable closure types](types.md#nullable-closure-types)), and neither does an iterator type.

The following rules apply to a parametric type or trait on the left of a query:

1. Every comptime parameter is open, even one with a default value and a parameter pack. So for `type Bytes<usize N := 2> = u8[N];`, `Bytes in T` asks whether `T` is a `u8[N]` of any length, and `Bytes<auto> in T` whether it's a `u8[2]`. Adding a default value to a parameter therefore doesn't change the meaning of a query.
2. The type is matched against the declaration, or against the original type of an alias, part by part, as in deduction ([Comptime argument deduction](compile-time.md#comptime-argument-deduction)). For a trait, the comptime arguments of the trait are matched in the same way with those of each instantiation that the type implements.
3. If the match would give a parameter two different arguments, or an argument doesn't meet the requirement of its parameter or the condition of the declaration ([Conditional declarations](compile-time.md#conditional-declarations)), there's no such instantiation, and the query is `false`.
4. Matching must be able to decide every parameter. An alias with a parameter that can't be deduced from its original type is a compile error here, like `type Even<usize N> = u8[N * 2];` or an alias that selects its type depending on `N` ([Selecting the type of an alias](types.md#selecting-the-type-of-an-alias)), and so is a parametric alias for a union or an intersection.

A parametric type or trait can't be written on the right of a query without its comptime arguments, unless all of them have default values, which are then used as in any other position. It also can't be the kind of a comptime parameter, where `Map M` would look like a value of the type `Map`. The requirement is written as a condition instead, as in `void save<type T>(T value) if Map in T`.

```aoo
type Map<type K, type V> {...}
type NumTo<type V> = Map<u16, V>;
type Twin<type T> = Map<T, T>;
type Even<usize N> = u8[N * 2];

trait Into<type T> {...}

type User {
    trait Into<u8> {...}
}

void open<type T>(T value) if Map in T {...} // OK: Accepts every `Map<K, V>`.
void kind<Map T>(T value) {...} // Error: `Map` needs its comptime arguments here. Write `if Map in T`.

void queries() {
    bool a = Map in Map<u16, u8>; // OK: `true`.
    bool b = NumTo in Map<u8, u8>; // OK: `false`. The first argument isn't `u16`.
    bool c = Twin in Map<u8, u16>; // OK: `false`. `T` can't be both `u8` and `u16`.
    bool d = Into in User; // OK: `true`. `User` implements `Into<u8>`.
    bool e = Into<u16> in User; // OK: `false`.
    bool f = u8(u8) in [u64]u8(u8); // OK: `true`. The captures are open.
    bool g = []u8(u8) in [u64]u8(u8); // OK: `false`.
    bool h = Even in u8[6]; // Error: `N` can't be deduced from `N * 2`.
    bool i = Into in Map; // Error: `Map` needs its comptime arguments on the right.
}
```

### Traits on the right

A trait, a union or an intersection can also be written on the right of a query, directly or as a `trait` parameter. Such a query is decided from what is written, by the rules below, and never from which types implement a trait, because a type that is declared later must not change it:

1. `X in Tr` for a concrete trait `Tr` is `true` if `X` is the same trait as `Tr` ([Type identity](types.md#type-identity)), or a parametric trait without its arguments that `Tr` is an instantiation of. It's `false` for any other single type or trait `X`, so `Hash in Ordered` is `false` even if every type that implements `Ordered` also implements `Hash`.
2. `X in (A | B)` is `true` if both `X in A` and `X in B` are, and `(A & B) in Y` is `true` if both `A in Y` and `B in Y` are.
3. `X in (A & B)` is `true` if `X in A` or `X in B` is, and `(A | B) in Y` is `true` if `A in Y` or `B in Y` is.

Before the rules are applied, `&` is distributed over `|` on the right, so that it becomes a union of intersections, and `|` over `&` on the left, so that it becomes an intersection of unions. Rule 2 is applied before rule 3. The order in which the members are written therefore doesn't matter.

```aoo
void traits() {
    bool a = Draw in (Draw & Click); // OK: `true`.
    bool b = (Draw & Click) in Draw; // OK: `false`.
    bool c = (Draw | Click) in Draw; // OK: `true`.
    bool d = Into in Into<u8>; // OK: `true`.
    bool e = Into<u8> in Into<u16>; // OK: `false`. They're different traits.
    bool f = Draw in Click; // OK: `false`.
}

bool drawable<trait Tr> = Draw in Tr; // OK: `drawable<Draw & Click>` is `true`.
```

## Trait queries

A trait query is written with the binary `in`, which has the precedence of the relational operators ([Operator precedence](expressions.md#operator-precedence)). Whether it's `true` is defined in [Requirements](#requirements).

The syntax for getting a declaration space trait implementation is `Trait in Type`, which evaluates to a trait-like compile time object that doesn't need to have a visible type and should usually be enclosed in parentheses.

The syntax for getting a memory space trait implementation is `Trait in instance`, which evaluates to a compile time object that behaves like a view to the instance from the trait, doesn't need to have a visible type, and should usually be enclosed in parentheses. This syntax can be used for getting a field specification from a trait ([Field requirements](#field-requirements)), in addition to calling a trait method on the instance.

In both forms, only one concrete trait on the left gives an implementation whose members can be used. A query with any other requirement on the left, such as `Into in T`, `User in T` or `(Draw | Click) in T`, or with a trait on the right only says whether it's `true`, so the object that it gives has no members apart from its `op if`.

A path from a trait implementation object only uses the type of an instance, like any path that starts from a value ([Paths](program.md#paths)). `(Trait in instance):name` is the same as `(Trait in type(instance)):name`, so `instance` isn't evaluated and isn't passed as the receiver. Only `.` uses the instance as the receiver.

```aoo
trait Named {
    u8 name(self);
    u8 count();
}

type Cat {
    trait Named {
        u8 name(self) => 1;
        u8 count() => 2;
    }
}

void cats(Cat cat) {
    u8 a = (Named in cat).name(); // OK: `cat` is the receiver.
    u8 b = (Named in cat):name(cat); // OK: The same as `(Named in Cat):name(cat)`.
    u8 c = (Named in cat):name(); // Error: The argument for the receiver is missing.
    u8 d = (Named in cat):count(); // OK: The same as `(Named in Cat):count()`.
    u8 e = (Named in cat).count(); // Error: `count` has no receiver.
}
```

The trait implementation object has a built-in `op if` ([Condition operator](expressions.md#condition-operator)), which returns at compile time whether the query is `true`. This allows it to be used as a condition ([Conditions](expressions.md#conditions)), for conditional branching based on trait implementation.

Where the expected type is `bool` ([Expected type](expressions.md#expected-type)), a trait query evaluates to this `bool` itself instead of the object, as in `bool shown = Show in T;`, in `return Show in T;` for a function returning `bool`, or as the argument for a `bool` parameter. This doesn't apply to an operand of an operator. Where no type is expected, `!!(Show in T)` gives the `bool`.

A trait implementation object can't be the operand of an operator function, so `(Trait in x) + y` and `(Trait in x)[i]` are compile errors, and `!(Trait in x)` always inverts whether the type implements the trait, even if the trait declares `op!`. An operator function of the trait is called through a path instead, as in `Trait:op+(a, b)` or `(Trait in Type):op+(a, b)` ([Method resolution](#method-resolution)).

A query with a function type on the left, `(ReturnType(ParamType1, ParamType2, ...) in F)`, is `true` if `F` is a closure type or a function type with exactly that signature, because a function type leaves the captures open ([Open arguments](#open-arguments)). Combined with a declaration condition ([Conditional declarations](compile-time.md#conditional-declarations)), it lets generic code accept any closure value or function value without converting it to a function type, so no block is allocated. Values of `F` can be called in such a declaration. The query is only about the signature: a closure value with a mutable capture still has to be a mutable place or a prvalue to be called ([Lambdas and captures](functions.md#lambdas-and-captures)), so a function that accepts such values takes them as `F! f` or `~F! f`.

## Unions and intersections

Unions and intersections of types and traits are written with `|` and `&` respectively. Use `...|(Ts)` for the union of the elements of a pack and `...&(Rs)` for their intersection. Each [fold](compile-time.md#folds) is a single operand, so `T | ...|(Ts)` requires a nonempty `Ts`. A label can select a type before applying an array constructor, as in `...|'a(Ts'a[2])`.

A union or an intersection is identified by its members, whatever their order. Members that are themselves a union in a union, or an intersection in an intersection, written directly or through an alias, are replaced with their own members, and a member that occurs several times counts once. So `A & B`, `B & A` and `A & (B & A)` are the same intersection, and `A & A` is `A` itself. Nothing else is rewritten: `A & (B | C)` and `(A & B) | (A & C)` are met by the same types, so each of them is `in` the other ([Requirements](#requirements)), but they're different. This decides whether two traits are equal and whether two comptime arguments are the same ([Type identity](types.md#type-identity)).

## Trait aliases

A trait alias is declared with `trait Name = TraitExpression;`, optionally with comptime parameters, as in `trait OneOf<type... Ts> = ...|(Ts);`. A trait expression is made of traits and types combined with `|` and `&` ([Unions and intersections](#unions-and-intersections)), folds of packs ([Parameter packs](compile-time.md#parameter-packs)) and grouping parentheses, as in `trait PrimitiveNumbers = u8 | u16 | u32 | u64 | i8 | i16 | i32 | i64 | f32 | f64;`.

A trait alias is another name for the trait it stands for, like a type alias for a type, and it can't be defined with itself either ([Type aliases](types.md#type-aliases)). It can be declared at the top level of a file, where its visibility is that of any top-level declaration ([Visibility of top-level declarations](program.md#visibility-of-top-level-declarations)), or as a statement in a block, where it's visible from the end of its declaration statement to the end of the block, and it can use the comptime parameters of the enclosing declarations. It can't be declared in the body of a type or a trait.

## Trait pointers

A pointer to a trait, such as `Move*`, `Move!*` or `Move*?`, is a non-owning pointer to a value of a type that implements the trait, whose concrete type is only known at runtime. Calling a member function of the trait through it, for example `vehicle->move(hours)`, runs the concrete type's implementation.

A trait pointer is made of two parts, laid out in this order like fields ([Layout](types.md#layout)): the address of the value and the address of a dispatch table that holds the concrete type's implementation of the trait.

A pointer can also point to an intersection of concrete traits ([Unions and intersections](#unions-and-intersections)), written in parentheses, as in `(Draw & Click)*`, or through an alias, as in `Widget*` after `trait Widget = Draw & Click;`. It works like a pointer to a single trait that has the members of all of them, and its dispatch table belongs to the combination of the concrete type and the intersection, so it's still made of two parts. If several of the traits have a member with the same name, using this name through the pointer is an ambiguity error, and the pointer is converted to one of the traits first, as in `(w as Draw*)->name()`. A pointer to a union, or to an intersection that contains a type or a union, is a compile error, because only an intersection of traits says which members every value has.

A trait pointer is created with `as` from a pointer to a type that implements the trait ([Conversions](expressions.md#conversions)), for example `&car as Move*`. The pointee mutability and nullability of the result match the source, so `&car!` converts to `Move!*`. Like other pointers, `Trait!*` converts implicitly to `Trait*` ([Conversions](expressions.md#conversions)).

A pointer to an intersection is converted to a pointer to one of its traits with `as`, as in `w as Draw*`, which takes the dispatch table of that trait from the one of the intersection. The conversion isn't implicit, because it changes the dispatch table. A pointer to an intersection can't be converted to a pointer to a smaller intersection, and a trait pointer can't be converted to a pointer to a trait that isn't part of it.

Each implementation of a trait for a type has exactly one dispatch table in a program, and so has each combination of a type and an intersection, so the compiler can't emit copies of it with different addresses. Two trait pointers compare equal with `==` exactly when both parts are equal ([Built-in operators](expressions.md#built-in-operators)): the same value seen through the same implementation. Comparing the addresses alone would make a value and its first field equal when both implement the trait, as `&shape as Draw*` and `&shape.outline as Draw*` can be. To compare only the addresses, convert both to `void*` first ([`as`](expressions.md#as)).

A pointer can point to a concrete trait even if none of its members can be used through the pointer. Each member is checked separately. A member function can be called through the pointer if it meets all three requirements below.

1. It has `self` or `self!` as its receiver, and no partial void contract on it, as in `void drain(self) ~self.buffer`, because a call through a pointer can't void a part of the pointee ([Pointer safety](ownership.md#pointer-safety)). Partial void contracts on other parameters don't matter.
2. It has no comptime parameters of its own. The comptime arguments of the trait itself are known from the pointer type.
3. Its signature doesn't mention `type(self)` outside of its receiver, and neither does its condition, if it has one.

A method with a `self` receiver can be called through either `Trait*` or `Trait!*`. A method with a `self!` receiver needs a `Trait!*`. A field requirement can be accessed through the pointer only if its type doesn't mention `type(self)`, because the concrete type of the object is known only at runtime. Trying to call an unavailable method or access an unavailable field is a compile error at the use of that member.

A default implementation can call a member that isn't available through the pointer. The default implementation is checked for the concrete type, like any other implementation ([Trait declarations](#trait-declarations)).

```aoo
trait Converter {
    T convert<type T>(self);
    u32 asNumber(self) => self.convert<u32>();
}

void use(Converter* p) {
    u32 x = p->asNumber(); // OK
    u32 y = p->convert<u32>(); // Error: This method has a comptime parameter.
}
```

An available field requirement is reached through the pointer with `->`, as in `p->buffer`. The dispatch table holds the offset of the field in the concrete type, so `p->buffer` is the place at the address of the value plus that offset, and its type is the type of the requirement ([Field requirements](#field-requirements)). The place is mutable only through a `Trait!*`, and its visibility is the visibility of the requirement in the trait. It can be read and assigned like any other place, but it can't be destroyed with `~p->buffer` or moved out with a transfer, as in `u8!* taken := p->buffer;`, even though both are possible for other places reached through a pointer ([Voiding through a pointer](ownership.md#voiding-through-a-pointer)). The concrete type may have a destructor that needs the field, and nothing at the use can tell ([Taking apart a type with a destructor](ownership.md#taking-apart-a-type-with-a-destructor)). A field whose type has implicit `dup` is duplicated when it's read, as usual.

A trait pointer can't be dereferenced as a whole with `*`, because there is no value whose type is the trait itself. Only member function calls and field requirements with `->` are allowed.

Converting a trait pointer to `void*` or `usize` with `as` gives the address of the value and drops the dispatch table. A `void*` can't be converted back to a trait pointer, because nothing tells which dispatch table to use; it's converted to a pointer to the concrete type first, as in `raw as Square* as Shape*` ([`as`](expressions.md#as)).

### Forwarding implementations

A trait pointer doesn't implement its trait by itself, so a function `u32 total<Shape T>(T[] items)` doesn't accept a slice of `Shape*`. The value it points to can't be passed either, because a trait pointer can't be dereferenced. A forwarding implementation declares that the pointers to a trait implement the trait. It's written with `;` instead of a body, as in `trait Shape in Shape*;`, and the compiler writes the functions, which forward to the pointee. So using the pointer as a value that implements the trait means using the value it points to.

An implementation of a trait for a pointer to the same trait can't have any other meaning, so writing it with a body, as in `trait Shape in Shape* { ... }`, is a compile error. The `;` can't be used for any other implementation, so `trait Shape in Square;` is a compile error too. Like any implementation for a type built by a type construct, a forwarding implementation is written in the module of the trait ([Trait implementations](#trait-implementations)). It's never implied, because a trait can also describe the type itself, such as a trait without members for the types that can be shared between threads, and that doesn't have to be true for a pointer.

`trait Shape in Shape*;` covers `Shape*` and `Shape!*`, and `trait Shape in Shape!*;` covers only `Shape!*`. If a function of the trait has a `self!` receiver, `trait Shape in Shape*;` is a compile error and only the second form can be written, because the function can't be called through a `Shape*`. The receiver of such a function is the pointer, so calling it needs a mutable place that holds the pointer, or a prvalue, although only the pointee is modified. Nullable trait pointers and pointers to intersections aren't covered, and implementations of a trait for them or for a pointer to another trait are ordinary implementations with a body.

A forwarding implementation of a parametric trait can cover one instantiation, as in `trait Source<u8> in Source<u8>*;`, or declare the comptime parameters in the pointer type, as in `trait Source<T> in Source<type T>*;`, which covers the pointers to every instantiation. Each instantiation is a trait of its own, so `trait Source<u8> in Source<u16>*;` is a compile error, while the same implementation with a body is an ordinary one. If the comptime parameters decide whether both are the same trait, this is checked for each instantiation, so `trait Source<u8> in Source<type T>* { ... }` needs a condition that excludes `u8`, such as `if T != u8`.

Each member of the trait is treated by the first of these rules that applies:

1. A function whose condition is `false` for the pointer type doesn't exist for it ([Signatures of implementations](#signatures-of-implementations)). So a trait can leave a function out for its pointers with the condition `if !(type(self):type:is_trait_pointer)`.
2. A function that can be called through the pointer, as defined above, is forwarded: `area` is implemented as `self->area()`. This also holds for a function with a default implementation, so a type that replaces the default is respected.
3. A function that can't be called through the pointer only because it has comptime parameters of its own uses its default implementation, if it has one, with the pointer as `self`. The functions that the default implementation calls on `self` follow these rules in turn.
4. Any other member is a compile error at the forwarding implementation, which names the member. This includes a field requirement, because a pointer has no fields.

If a trait has a forwarding implementation, no implementation of the trait can replace the default implementation of a function that rule 3 applies to, and doing so is a compile error. Otherwise, the function could do something else for a value than for a pointer to it. Each instantiation of a parametric trait counts separately here too: if only `Source<u8>` has a forwarding implementation, `trait Source<T> in Box<type T> { ... }` can replace the default, but using it for `Box<u8>` is a compile error. A default implementation that asks about `type(self)`, for example about its size, still gets the answer for the pointer type.

```aoo
trait Shape {
    u32 area(self);
    u32 scaled<type N>(self, N factor) => self.area() * (factor as u32);
}

trait Shape in Shape*; // `area` is forwarded, and `scaled` uses its default implementation.

type Square {
    public u32 side;

    trait Shape {
        u32 area(self) => self.side * self.side;
        u32 scaled<type N>(self, N factor) => 0; // Error: `Shape` has a forwarding implementation, which relies on the default.
    }
}

u32 total<Shape T>(T[] items) {
    u32! sum = 0;
    for auto item in items { sum += item.area(); }
    return sum;
}

u32 mixed(Shape*[] shapes) => total(shapes); // OK: `Shape*` implements `Shape`.

trait Convert {
    T convert<type T>(self);
}

trait Convert in Convert*; // Error: `convert` has a comptime parameter and no default implementation.
```

### Converting back to a concrete type

A trait pointer is converted back to a pointer to a concrete type with `as` and a nullable target, as in `shape as Square*?`. The conversion is checked: the result is null if the value isn't a `Square`, which is found by comparing the dispatch table with the one of `Square`, or if the trait pointer is null. `Square` must implement the trait, or every trait of the intersection, and otherwise the conversion is a compile error, because it could never succeed. The pointee mutability must match, so a `Shape!*` is converted with `shape as Square!*?`. `shape as Square*` is a compile error, because the conversion can fail. A program that knows the concrete type for certain can write `(shape as Square*?)??` or go through `void*`, neither of which is checked.

```aoo
trait Draw { void draw(self); }
trait Click { void click(self!); u8 id(self); }
trait Named { u8 id(self); }
trait Widget = Draw & Click & Named;

type Button {...} // Implements `Draw`, `Click` and `Named`.
type Label {...} // Implements `Draw`.

void widgets(Button! button, Draw* drawn) {
    Widget!* w = &button! as Widget!*; // OK: `Button` implements all three traits.
    w->draw(); // OK
    w->click(); // OK
    w->id(); // Error: Both `Click` and `Named` have an `id`.
    (w as Named!*)->id(); // OK
    Draw!* d = w; // Error: The conversion changes the dispatch table. Write `w as Draw!*`.

    if (auto found = drawn as Button*?) { found->draw(); } // OK: Only if `drawn` points to a `Button`.
    Label* label = drawn as Label*? else return; // OK
    Button* sure = drawn as Button*; // Error: The conversion can fail. Write `drawn as Button*?`.
    u8*? byte = drawn as u8*?; // Error: `u8` doesn't implement `Draw`.
}
```