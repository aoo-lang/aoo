# Introduction

This chapter says what the specification covers, which principles its rules follow, what its terms for errors mean, and how much freedom an implementation has.

## Scope

The specification defines the syntax of AOO programs and their meaning: which programs compile, and what a program that compiles does when it runs.

It covers the standard library only where a rule of the language depends on it, which is the enum `std:iterator:Step`, the result of resuming an iterator ([Standard library](program.md#standard-library)). The rest of the standard library, the build process and the tools are outside of it.

How a program is compiled is outside of it too, except where it can be observed by a program, such as the layout of values ([Layout](types.md#layout)), the representation of closure values and function values ([Representation](types.md#representation)) and the calling convention of C-compatible closure types ([C-compatible closure types](c-interop.md#c-compatible-closure-types)).

## Design principles

The rules of the specification follow these principles:

1. No references. Values and pointers are the only ways to hold data. A parameter is a view of its argument ([View parameters](functions.md#view-parameters)), and views only flow downward, into the functions, loop bodies and `match` arms that use them. A view is never returned, stored or bound to a variable, and closures and iterators never hold views: captures are moved or copied ([Lambdas and captures](functions.md#lambdas-and-captures)), and the frame of an iterator owns its parameters and keeps only a pointer to its receiver ([Parameters of generator functions](functions.md#parameters-of-generator-functions)).
2. Visible at the call site. Granting mutable access is written with the postfix `!`, and handing over a value to be voided is written with the prefix `~`, on the place where it happens ([Mutability](ownership.md#mutability), [Moving and voiding](ownership.md#moving-and-voiding)).
3. Effects aren't values. The built-in operations that exist only for their effect, which are assignment, `++`, `--` and voiding a place with `~place`, produce `void` ([Assignment](expressions.md#assignment), [Built-in operators](expressions.md#built-in-operators), [Moving and voiding](ownership.md#moving-and-voiding)). They can be written wherever a `void` expression can, such as `=> self.value++;`, but their result can't be used as a value, as in `x = y = z` or `if (x = y)`.
4. No overloading. Each declaration path names one declaration ([Function declarations](functions.md#function-declarations)).
5. Language features can't be imitated by library names. Behavior that the compiler gives a type, such as running code when a value is destroyed, is declared with syntax of its own rather than by implementing a trait with a special name ([Destructors](ownership.md#destructors)).
6. Unchecked operations are allowed. Pointers are unchecked addresses, and the program is responsible for what it does through them ([Pointer safety](ownership.md#pointer-safety)).
7. Whether a program compiles doesn't depend on the implementation. For example, whether an expression is compile-time known is decided by fixed rules, not by what the compiler can optimize ([Compile-time known expressions](compile-time.md#compile-time-known-expressions)).
8. The programmer has the last word. Visibility guards against accidental use, not against a programmer who deliberately reaches into the code of another module, so a private field of another module's type can be exposed through a trait ([Field requirements](traits.md#field-requirements)).

## Terminology

A program that "is a compile error" is rejected by the compiler, which reports why. Nothing of it is run.

The compiler "emits a warning" for code that is valid but probably wrong. The program still compiles, unless the build asks the compiler to reject programs with warnings. The build can also turn warnings off.

A program that "panics" stops at runtime because an operation can't be completed, for example when a checked operation fails ([Built-in operators](expressions.md#built-in-operators)). A panic aborts the program immediately ([Destruction](ownership.md#destruction)). If the operation is in a compile-time known expression, it's a compile error instead ([Compile-time known expressions](compile-time.md#compile-time-known-expressions)).

An operation whose result "is undefined behavior" has no defined result, and the specification places no requirement on what the program does after it. The compiler doesn't have to detect it. Undefined behavior comes from unchecked operations, such as dereferencing an invalid pointer.

## Implementation freedom

An implementation can compile a program in any way that gives it the behavior this specification defines. It doesn't need to give values any consistent internal structure unless the specification defines one.

> Note: Compilers should eliminate copying and moving values as much as possible while keeping the same behavior, and should inline functions where that improves the program.