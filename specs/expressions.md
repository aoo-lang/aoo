# Expressions

This chapter defines what expressions produce and how they're parsed: places and prvalues, expected types, operators, conversions, and the construction of values, enum variants and ranges.

## Places and prvalues

A place is an expression that refers to storage: a variable, a field or element of a place, or a place reached through a dereference, such as `*p` or `p->field`. A prvalue is a value that isn't a place, such as a literal, the result of a call or an operator, an initializer list, a lambda or a range like `0..n`. Nothing else can refer to a prvalue, so the language fixes how it's used:

1. Every construct that can take ownership of a prvalue takes it: an initialization or assignment ([Assignment](#assignment)), a returned value ([`return`](statements.md#return)), an argument for a void contract parameter ([Void contracts](functions.md#void-contracts)), a `~self` receiver ([Methods and receivers](functions.md#methods-and-receivers)), a variant payload ([Enum variant construction](#enum-variant-construction)), the matched expression of a `match`, which makes it a consuming `match` whose bindings own the payload ([`match`](statements.md#match)), and the expression of `expr else handler` ([Unwrapping with `else`](statements.md#unwrapping-with-else)). A construct that only views its operand, such as an argument for a view parameter, a `self` receiver or the iterable of a `for ... in` loop, views the prvalue, which is destroyed when the construct ends: at the end of the statement, in a condition, when the condition has been evaluated ([Evaluation order](#evaluation-order)), and for the iterable of a loop, when the loop ends ([Loops](statements.md#loops)). The other prvalues created while evaluating the iterable of a loop, such as the result of `makeBag()` in `for auto x in makeBag().items()`, are destroyed at the same time, after the iterable, so the iterator can keep a pointer to them ([Parameters of generator functions](functions.md#parameters-of-generator-functions)).
2. A prvalue is mutable, and it grants mutable access implicitly wherever it's needed, because no one else can observe the change. It can be an argument for a mutable view parameter, as in `bump(makeCounter())` ([View parameters](functions.md#view-parameters)), the receiver of a method with a `self!` receiver, as in `makeCounter().add(1)`, the iterable of a `for ... in` loop with a mutable view, as in `for auto! item in makeItems()` ([Loops](statements.md#loops)), and a called closure value whose closure type has a mutable capture ([Lambdas and captures](functions.md#lambdas-and-captures)). The bindings of a `match` over a prvalue still own the payload and are immutable, because the `match` is consuming ([`match`](statements.md#match)).
3. A prvalue can't be written with the void marker `~` or the postfix `!`. Neither is needed: rule 1 already voids a prvalue wherever it can be voided, and rule 2 already grants mutable access wherever it's needed. For example, `consume(~makeText())`, `bump(makeCounter()!)` and `match readFile(path)! { ... }` are compile errors.
4. A field of a prvalue and an element of a prvalue array are prvalues too, as `makePair().first` and `makeNames()[0]` are, unless they're reached through a dereference. A construct that takes ownership of one moves only that field or element out, or duplicates it if its type has implicit `dup`, and the rest of the original prvalue is destroyed at its usual time, like in a destructuring ([Destructuring](statements.md#destructuring)). The rules for moving a field or an element out of a place apply here as well: the index of the element must be compile-time known ([Moving and voiding](ownership.md#moving-and-voiding)), and a field can't be moved out of a value whose type has a destructor ([Taking apart a type with a destructor](ownership.md#taking-apart-a-type-with-a-destructor)).

```aoo
Counter makeCounter() => Counter {value = 1};
void inspect(Counter c) {}
void bump(Counter! c) {}
void keep(~Counter c) {}

void prvalues() {
    inspect(makeCounter()); // OK: The prvalue is viewed and destroyed at the end of the statement.
    keep(makeCounter()); // OK: The prvalue is moved into `c`.
    keep(~makeCounter()); // Error: `~` can't be written on a prvalue.
    bump(makeCounter()); // OK: A prvalue grants mutable access without `!`.
    bump(makeCounter()!); // Error: `!` can't be written on a prvalue.
}

type Pair { public Text first; public Text second; }
type Logger { public Text name; ~self {} }

Text firstOf() => makePair().first; // OK: `first` is moved out, and `second` is destroyed.
Text nameOf() => makeLogger().name; // Error: `Logger` has a destructor, so its field can't be moved out.
```

## Expected type

An expression has an expected type when its context decides the type it must have. The expected type is known in these places:

1. The value of `return` in a function with a declared return type ([`return`](statements.md#return)). In a generator function that returns a `Y~>R`, the expected type is `R` for the value of `return` and `Y` for the value of `yield` ([Generator functions](functions.md#generator-functions)).
2. The initializer of a declaration with an explicit type ([Variable declarations](statements.md#variable-declarations)).
3. The right-hand side of an assignment ([Assignment](#assignment)).
4. An argument for a parameter whose type is known after deduction ([Deduction order](compile-time.md#deduction-order)), including every parameter whose type has no comptime parameters to deduce.
5. A field initializer of a value construction, whose expected type is the type of the field, and an element of an initializer list ([Value construction](#value-construction)).
6. The payload of an enum variant construction, whose expected type is the payload type of the variant once the comptime arguments of the enum are known, which may be after deduction ([Enum variant construction](#enum-variant-construction), [Deducing the parameters of a type](compile-time.md#deducing-the-parameters-of-a-type)).
7. The index of an array or a slice, and a bound of a range written directly in a slicing of an array, a slice or a value of a type that declares slice operators, whose expected type is `usize`. The index of a value of a type that declares index operators, whose expected type is the type of their index parameter, as for an argument ([Indexing and slicing](#indexing-and-slicing), [Range bounds](#range-bounds)). The index and the bounds of a pointer have no expected type, because they can be `usize` or `isize` ([Pointer arithmetic](types.md#pointer-arithmetic)). A bound of a range written directly as the iterable of a `for ... in` loop whose loop variable has an explicit type, whose expected type is that type ([Loops](statements.md#loops)).
8. A `break value;` or `=> value;` of a value match ([`match`](statements.md#match)), or a branch of a value `if` ([`if`](statements.md#if)), whose result type is already known from one of the places above.
9. An integer pattern of a `match`, whose expected type is the type of the matched expression ([Patterns](statements.md#patterns)).
10. An operand of a comparison, which gets its expected type from the other operand or from the parameter of an operator function, as defined in [Comparison operators](#comparison-operators).

The expected type decides these constructs:

1. A variant name written without its enum ([Enum variant construction](#enum-variant-construction)).
2. An initializer list without a type name ([Value construction](#value-construction)).
3. The type of a numeric literal without a type suffix ([Types of numeric literals](lexical.md#types-of-numeric-literals)).
4. The encoding of a string or character literal, for which knowing the element type is enough ([Encoding](lexical.md#encoding)).
5. `void` as the null value of a nullable pointer or a nullable closure type ([Nullable pointers](types.md#nullable-pointers), [Nullable closure types](types.md#nullable-closure-types)), or as the value of `void` ([The value of `void`](types.md#the-value-of-void)).
6. The slice operator that is called ([Slice operators](#slice-operators)).
7. The comptime arguments that are deduced from the return type of a call ([Deduction order](compile-time.md#deduction-order)).
8. The comptime arguments of a parametric function used as a value ([Parametric functions as values](types.md#parametric-functions-as-values)).

## Operator precedence

Value operators use the following precedence and associativity, from highest precedence to lowest. Parentheses can be used to group a value expression and override this order.

| Category | Operators or syntax | Associativity |
| --- | --- | --- |
| Postfix | function call `()`, indexing `[]`, `.`, `->`, `!`, `??`, `++`, `--` | Left |
| Prefix | `+`, `-`, `!`, `~`, `*`, `&`, `dup` | Right |
| Explicit conversion | `as` | Left |
| Multiplicative | `*`, `/`, `%` | Left |
| Additive | `+`, `-` | Left |
| Shift | `<<`, `>>` | Left |
| Relational | `<`, `<=`, `>`, `>=`, trait query `in` ([Trait queries](traits.md#trait-queries)) | None |
| Equality | `==`, `!=` | None |
| Bitwise AND | `&` | Left |
| Bitwise XOR | `^` | Left |
| Bitwise OR | `\|` | Left |
| Logical AND | `&&` | Left |
| Logical OR | `\|\|` | Left |
| Range | `..`, `..=` | None |
| Iteration | prefix `in` ([Iteration](statements.md#iteration)) | Right |
| Value `if` | `if (condition) then-expression else else-expression` ([`if`](statements.md#if)) | Right |
| Unwrapping | `expr else handler` ([Unwrapping with `else`](statements.md#unwrapping-with-else)) | Right |
| Assignment | `=`, `+=`, `-=`, `*=`, `/=`, `%=`, `<<=`, `>>=`, `&=`, `^=`, `\|=`, transfer `:=` ([Transfers](ownership.md#transfers)) | None |

A [value fold](compile-time.md#folds) such as `...+(args)` is a primary expression. Its closing parenthesis ends the pattern, so `...+(args) * 2` multiplies the result. A list expansion occupies a whole list item, an [expansion statement](compile-time.md#expansion-statements) is a whole statement, and neither has a precedence as an expression. A postfix label selects a pack element before any subsequent postfix operation, as in `xs'a[0]` ([Binding pack elements](compile-time.md#binding-pack-elements)).

Prefix `in` has lower precedence than every binary operator except assignment, so its operand is a whole range expression: `in 0..n` is `in (0..n)`, and `in a + b` is `in (a + b)`. An `in` expression used as an operand of a higher-precedence operator is written in parentheses, as in `(in bag)()`.

A trait query has a left operand, which tells it apart from a prefix `in`. It has the precedence of the relational operators, so `Clone in T && !(Copy in T)` needs no other parentheses, while a union or an intersection written as its trait is written in parentheses, as in `(Clone | Copy) in T` ([Unions and intersections](traits.md#unions-and-intersections)).

In parameter declarations and named argument lists, `:=` is a delimiter ([Default values](functions.md#default-values), [Named arguments](functions.md#named-arguments)), which isn't a value operator and has no precedence. Elsewhere it's the transfer operator ([Transfers](ownership.md#transfers)).

### Grouping parentheses

Grouping parentheses make `(expr)` a single operand. Once the grouping of the operations is fixed, any number of grouping parentheses around an expression preserve its meaning. The enclosed expression has the same expected type and the same use in the surrounding construct. A place remains a place, and a prvalue remains a prvalue. Grouping alone never copies or moves a value.

In particular, `(f)(x)` calls `f` just as `f(x)` does. Grouping the target of a call preserves its receiver, comptime arguments and any named or default arguments the call allows. For example, `(p.id<i32>)(3)` and `p.id<i32>(3)` call the same method on `p` ([Methods and receivers](functions.md#methods-and-receivers)), and `(max)(a, b)` deduces the comptime arguments of `max` from its arguments just as `max(a, b)` does ([Comptime parameters](compile-time.md#comptime-parameters)). The opening `(` of the call must still touch its operand, so `(f) (x)` is a compile error.

Parentheses that enclose exactly a variant handle aren't grouping parentheses. `(v)` is the form that uses the variant handle `v`, as `.(f)` is the form that uses a field handle ([Variant handles](reflection.md#variant-handles)). A handle exists only at compile time. The variant it selects can be used to construct a runtime value.

### Postfix operators

The `(` of a call and the `[` of indexing or slicing directly follow the end of their operand, with no trivia between them, like the postfix `!` and `??`. So `f (x)` isn't a call and is a compile error, and a `[` that follows trivia after a type begins a positional initializer list, as in `u8[4] [1, 2, 3, 4]` ([Value construction](#value-construction)), so `items [0]` is a compile error unless `items` is a type. The postfix `++` and `--` directly follow their operand as well. Trivia is allowed before `.` and `->`, so a chain of member accesses can be split across lines.

### The `*` token

A `*` token is a pointer type constructor, the prefix dereference operator or binary multiplication. It's parsed by the following procedure.

After lexing, let the left token be the token immediately preceding `*` in the token stream, and let the right token be the token immediately following `*`. The left boundary contains trivia if the left token's trailing trivia or `*`'s leading trivia is nonempty, and the right boundary likewise ([Trivia](lexical.md#trivia)). A boundary is adjacent if it contains no trivia. The rules are applied in order, and the first matching rule determines how `*` is parsed:

1. Directly after `...`, `*` is the multiplication fold operator, as in `...*(xs)`. Use `...(*xs)` for a list of dereferenced elements. If the left token is the keyword `op`, `*` is the name of the operator function `op*` ([Operator overloading](#operator-overloading)).
2. If an operand begins at `*`, which is the case after a prefix or binary operator, including an assignment operator and `:=`, after an opening bracket, `,`, `;` or `=>`, after one of the keywords `return`, `yield`, `break`, `if`, `else`, `match` and `in`, and at the start of a statement, `*` is the prefix dereference operator, as in `f(*p)`, `(*p).x`, `!*flag`, `*p = 5;` and `yield *p;`.
3. Otherwise, if the left boundary is adjacent, `*` is a pointer type constructor. Its operand is the type expression candidate that begins at the start of the current syntactic position in which a type expression is permitted and ends at the left token. Parsing continues with the resulting type expression and its enclosing type-bearing construct. If the right token occurs at a declaration name position, it's the identifier naming the value initialized with that pointer type; this covers both `T*name` and `T* name`. If there's no valid type expression candidate, or the remaining tokens don't form a valid type-bearing construct, it's a compile error.
4. Otherwise, if the right boundary is adjacent, `*` is the prefix dereference operator. Its operand is the prefix expression beginning at the right token. The token sequence ending at the left token must complete an independent construct accepted by the preceding grammar. If the enclosing grammar doesn't permit that construct followed by the dereference expression in their respective positions, it's a compile error, and `*` isn't reinterpreted as multiplication.
5. Otherwise, both boundaries contain trivia, and `*` is binary multiplication. Its left operand is the value expression already parsed by the multiplicative expression grammar and ending at the left token. Its right operand is the next higher precedence expression beginning at the right token.

### The `<` token

A comptime argument list begins with a `<` directly after a name, with no trivia between them. In a type expression, `<` after a name always begins a comptime argument list, and trivia before it is a compile error, as in `Vec <u8>`. A type expression that is part of a value expression, such as the target type of `as` or an operand of `==`, follows the rule for value expressions instead, so `count as u64 < limit` is a comparison. A `<` after the keyword `op` is the name of the operator function `op<` ([Operator overloading](#operator-overloading)). In a value expression, a `<` after trivia is always the relational operator, and a `<` directly after a name either begins a comptime argument list, as in `max<u16>(a, b)` or `obj.method<u64>(x)`, or is the relational operator. The parser decides this from the tokens alone, without knowing what the names refer to:

1. When scanning for the closing angle bracket, skip the operator token touching a fold prefix `...`. In particular, `...<<` and `...>>` never change the nesting depth, and `...&&` and `...||` never stop the scan in step 2. From the `<`, it reads ahead to the matching `>`, counting the nested `<` and `>` and skipping everything inside `()`, `[]` and `{}`. At depth 1, a `>` directly followed by another `>` with no trivia between them is the shift operator `>>`, not the matching `>`, so `a < b >> c` is `a < (b >> c)`, while `f<Vec<u8>>()` closes both lists.
2. If it reaches `;`, `=`, `:=` or a compound assignment operator, `=>`, `&&`, `||`, a closing bracket without its opening bracket, or the end of the file before the matching `>`, the `<` is the relational operator. A named argument is an exception, separately at each depth: if an argument, directly after the `<` that begins the depth or after a `,` at that depth, starts with a name followed by `:=`, then neither this `:=` nor a `;` at the same depth ends the scan until the next `,` at that depth or the `>` that ends it. So `f<Ts := u8; u16>()` gives the pack `Ts` two elements, and the `<` after `f` also begins an argument list in `f<Zip<Ks := u8; u16, Vs := u32>>()` ([Named arguments](functions.md#named-arguments)).
3. Otherwise, the `<` begins a comptime argument list if the matching `>` is directly followed by one of `(`, `)`, `[`, `]`, `{`, `}`, `.`, `:`, `->`, `;`, `,`, `=>`, `!`, `?`, `??`, a binary operator, or one of the keywords `as`, `else` and `in`, and it's the relational operator if it's followed by anything else. The binary operators are the operators of the multiplicative to range categories in [Operator precedence](#operator-precedence): `*`, `/`, `%`, `+`, `-`, `<<`, `>>`, `<`, `<=`, `>`, `>=`, `==`, `!=`, `&`, `^`, `|`, `&&`, `||`, `..` and `..=`. So `factorial<3> + 1`, `factorial<3> == 6` and `factorial<3> as u8` all use the parametric constant `factorial<3>`, and `Into<u8> in T` is a trait query ([Trait queries](traits.md#trait-queries)). The `=>` lets an expression body directly follow a declaration condition, as in `u8 f<type T>(T value) if small<T> => 1;`, and a `match` arm follow a pattern, as in `factorial<3> => 1;`.

Relational operators don't associate, so `a < b > c` is never two comparisons, and neither is `a < b > - c` or `a < b > * c`. The only remaining case that looks like both is two comparisons separated by a comma and written without trivia before `<`, as in `f(a<b, c>(d))` or `f(a<b, c>-d)`, which are read as a call with the comptime arguments `b, c`, and that call minus `d`. Written with trivia, as in `f(a < b, c > (d))` or `f(a < b, c > -d)`, they're two comparisons. An ordinary comparison, `&&` or `||` inside a comptime argument list must be parenthesized, as in `f<(N < 3)>()`.

The name of an operator function can be followed directly by a comptime parameter or argument list like any other name, as in `op+<type V>(self, V v)` and `Vec2:op+<u8>(a, 1)`. If the operator is `<`, the lexer reads the two characters as one `<<` token, so a `<<` after `op` is the name of the operator function `op<<` only if the next token is `(` or `<`. Otherwise, it's the name of `op<` followed by the `<` that begins the list. So `op<<(self, u8 n)` and `op<<<type V>(self, V v)` declare `op<<`, while `op<<type V>(self, V v)` declares `op<`.

## Built-in operators

After the implicit conversions ([Implicit conversions](#implicit-conversions)), built-in operators have the following operand and result types. For a binary primitive numeric operator other than a shift, the operands must already have the same type, or exactly one operand type must be implicitly convertible to the other; the converted type is the common type. No other arithmetic promotion is performed.

| Built-in operator | Required operands | Result and effect |
| --- | --- | --- |
| Prefix `+` | A primitive numeric value | The same value and type |
| Prefix `-` | A primitive signed integer or floating-point value | The negated value of the same type. For a signed integer literal with a suffix, see [Type suffixes](lexical.md#type-suffixes). Floating-point negation flips just the sign bit, including for zero and NaN. |
| Prefix `!` | A `bool` value | A `bool` with the logical value inverted |
| Prefix `!` | A primitive integer value | The bitwise complement of the same type |
| Prefix `!` | A value whose type has `op if` ([Conditions](#conditions)), such as a nullable pointer or a trait check | A `bool` with the logical value of the condition inverted |
| Prefix `~` | A place that can be voided | Destroys the value of the place and returns `void`. In a consuming position, it's the void marker instead ([Moving and voiding](ownership.md#moving-and-voiding)) |
| Prefix `*` | A non-nullable pointer other than a trait pointer ([Trait pointers](traits.md#trait-pointers)) and a `void*`, unless it's a `void*` only through a comptime parameter ([Pointer types](types.md#pointer-types)) | A place of the pointee type |
| Prefix `in` | An iterator, or a value whose type declares an iteration operator | The iterator for the operand ([Iteration](statements.md#iteration)) |
| Prefix `&` | An addressable place | A non-nullable pointer to that place with an immutable pointee; `&place!` yields a pointer with a mutable pointee ([Mutability](ownership.md#mutability)). Taking an address makes the place address-exposed ([Pointer safety](ownership.md#pointer-safety)) |
| Postfix `++`, `--` | A mutable primitive numeric place | Adds or subtracts one in place and returns `void` |
| Binary `+`, `-`, `*`, `/` | Primitive numeric values of a common type | A value of the common type |
| Binary `%` | Primitive integer values of a common type | A value of the common type |
| `<<`, `>>` | A primitive integer left operand and a primitive unsigned integer right operand, which don't need a common type | A value of the left operand's type |
| Binary `&`, `^`, `\|` | Primitive integer values of a common type | A value of the common type |
| `<`, `<=`, `>`, `>=` | Primitive numeric values of a common type | A `bool` |
| `==`, `!=` | Primitive numeric values of a common type | A `bool` |
| `==`, `!=` | Two `bool` values | `==` is `true` exactly when both operands have the same logical value; `!=` is its inverse |
| `==`, `!=` | Two arrays, two slices, or an array and a slice, with any lengths, whose element types are the same type and support equality ([Equality of arrays, slices and enums](#equality-of-arrays-slices-and-enums)) | `==` is `true` exactly when both operands have the same length and equal elements at every index; `!=` is its inverse |
| `==`, `!=` | Two values of type `void` ([The value of `void`](types.md#the-value-of-void)) | `==` is `true`, because `void` has only one value; `!=` is `false`. Both operands are still evaluated |
| `==`, `!=` | Pointer values of a common pointer type | `==` is `true` exactly when both operands contain the same address; `!=` is its inverse; comparison between a nullable pointer and `void` follows [Nullable pointers](types.md#nullable-pointers) |
| `==`, `!=` | Trait pointer values of a common trait pointer type | `==` is `true` exactly when both operands hold the same address of the value and the same dispatch table ([Trait pointers](traits.md#trait-pointers)); `!=` is its inverse; comparison between a nullable trait pointer and `void` follows [Nullable pointers](types.md#nullable-pointers) |
| `==`, `!=` | Two closure values of a common closure type without captures, or of its nullable type | `==` is `true` exactly when both operands come from the same declaration or lambda expression in the same instantiation ([Comparing closure and function values](types.md#comparing-closure-and-function-values)); `!=` is its inverse; comparison between a nullable closure value and `void` follows [Nullable closure types](types.md#nullable-closure-types) |
| `==`, `!=` | Two function values of the same function type | `==` is `true` exactly when both operands are copies of the same function value ([Comparing closure and function values](types.md#comparing-closure-and-function-values)); `!=` is its inverse |
| `==`, `!=` | Two values of the same enum type that has a tag ([Enums without a tag](types.md#enums-without-a-tag)), provided that the payload type of every payload-bearing variant supports equality ([Equality of arrays, slices and enums](#equality-of-arrays-slices-and-enums)) | `==` is `true` exactly when both operands hold the same variant and either that variant has no payload or their payload values compare equal; `!=` is its inverse |
| `&&`, `\|\|` | Two conditions ([Conditions](#conditions)): `bool` values or values whose types have `op if` | A `bool` |

Enums have no built-in relational operators. Applying `<`, `<=`, `>` or `>=` to enum values requires the applicable overloaded operators ([Operator overloading](#operator-overloading)).

The operands of a built-in operator are evaluated exactly once from left to right. `&&` evaluates its right operand only if its left operand is true as a condition; `||` evaluates its right operand only if its left operand is false as a condition. Mutation and assignment operators follow their own voiding rules ([Assignment](#assignment), [Moving and voiding](ownership.md#moving-and-voiding)).

Primitive integer addition, subtraction, multiplication, negation, increment, decrement, division and remainder are checked operations. A checked operation fails if its mathematical result is outside the result type's range. Integer division and remainder also fail if the mathematical quotient is outside the result type's range. A failure determined while the operation is evaluated at compile time is a compile error, and an operation evaluated at runtime panics before producing a result. Built-in integer arithmetic never wraps while it's checked ([Wrappable operations](#wrappable-operations)).

Integer division truncates toward zero. Integer remainder satisfies `a == (a / b) * b + a % b`, and a nonzero remainder has the same sign as `a`. Integer division or remainder by zero is a compile error when evaluated at compile time and panics when evaluated at runtime.

A shift amount must be smaller than the bit width of the left operand. An invalid shift amount is a compile error when evaluated at compile time and panics when evaluated at runtime. Left shift fills low bits with zero and discards bits shifted out of the high end. Right shift of an unsigned integer fills high bits with zero; right shift of a signed integer preserves the sign bit.

Primitive floating-point arithmetic and comparisons follow IEEE 754 semantics for the corresponding floating-point type, including its rules for infinities, signed zero and NaN.

Pointer arithmetic follows [Pointer arithmetic](types.md#pointer-arithmetic). Operations on non-primitive types and operations without applicable built-in semantics are resolved with overloaded operators ([Operator overloading](#operator-overloading)). If neither a built-in operation nor a valid overloaded operator applies, the expression is a compile error.

### Wrappable operations

Primitive integer addition, subtraction, multiplication, negation, increment and decrement, and the shifts `<<` and `>>`, are wrappable operations. A wrappable operation is checked like any other checked operation, unless its check is turned off in one of the two ways below. Then it wraps instead of failing:

1. Addition, subtraction, multiplication, negation, increment and decrement produce the mathematical result modulo 2 to the power of the bit width of the result type, read as two's complement for a signed type.
2. A shift uses its amount modulo the bit width of the left operand.

A wrapped result is defined, so it's never undefined behavior. Division and remainder aren't wrappable operations, including dividing the minimum value of a signed type by `-1`, and neither are indexing and slicing ([Indexing and slicing](#indexing-and-slicing)), so they're always checked.

The check of a wrappable operation is turned off:

1. Inside `#arith:wrapping(expr)`, an optional compiler identifier ([`#arith:wrapping`](compiler-identifiers.md#arithwrapping)). It has the type and the value of `expr`, and every wrappable operation written in `expr` wraps, also when it's evaluated at compile time. An operation in the body of a function that `expr` calls, including an overloaded operator ([Operator overloading](#operator-overloading)) or a lambda written in `expr`, keeps its check. `#arith:wrapping(expr)` is compile-time known if `expr` is ([Compile-time known expressions](compile-time.md#compile-time-known-expressions)).
2. When the program is compiled without the checks of wrappable operations. A compiler doesn't have to offer this, and it decides how it's chosen. Then every wrappable operation evaluated at runtime wraps. An operation evaluated at compile time outside of `#arith:wrapping` is still checked, so its failure is still a compile error.

```aoo
u32 hash(u8[] bytes) {
    u32! h = 2166136261;
    for u8 b in bytes {
        h = #arith:wrapping((h ^ b as u32) * 16777619); // OK: Wraps instead of panicking.
    }
    return h;
}
```

## Conditions

A condition is the condition of an `if` ([`if`](statements.md#if)), the condition of a C-style `for` loop or of a condition loop ([Loops](statements.md#loops)), the condition of a declaration, such as a conditional `dup` declaration or a conditional trait implementation ([Conditional declarations](compile-time.md#conditional-declarations)), an operand of `&&` or `||`, or the operand of a logical prefix `!`, which is a prefix `!` that isn't a bitwise complement or an `op!` ([Built-in operators](#built-in-operators)).

A condition is a value whose type has the condition operator `op if`. `bool` has a built-in `op if` that returns the value itself, and nullable pointers ([Nullable pointers](types.md#nullable-pointers)), nullable closure values ([Nullable closure types](types.md#nullable-closure-types)) and trait implementation objects ([Trait queries](traits.md#trait-queries)) have built-in ones too.

### Condition operator

A type declares how its values are tested as conditions with the condition operator `bool op if(self)`, as in `bool op if(self) { ... }` or `bool op if(self) => expr;`. It must return `bool`, and its only parameter is the receiver `self`.

`self` is an immutable view of the value being tested ([Methods and receivers](functions.md#methods-and-receivers)). Like the receivers of most operator functions, it can't be written `self!` or `~self` ([Operator overloading](#operator-overloading)), so testing a value never modifies or voids it. Using a value as a condition passes it to `op if` as a view, so the value isn't duplicated or voided, whatever its `dup` mode ([`dup`](ownership.md#dup)). A prvalue used as a condition, like every other prvalue created while a condition is evaluated, is destroyed right after that ([Evaluation order](#evaluation-order)).

Like every operator function, `op if` is a member function and has no visibility ([Visibility](types.md#visibility)). Unlike the other operator functions, it can only be declared in a type body or an enum body: declaring it in a trait or in a trait implementation is a compile error ([Trait implementations](traits.md#trait-implementations)). So whether a value can be used as a condition, and what the condition means, is decided by its type alone, never by the traits in scope where the condition is written ([Method resolution](traits.md#method-resolution)).

`op if` is unrelated to the conversion operator `op bool(~self)`, which is called only by `as bool` and consumes its operand like every conversion operator ([Operator overloading](#operator-overloading)). `op if` tests a value, and `op bool` converts it. A type can declare either of them, or both, and neither one implies the other.

A type can't declare both `op!` and `op if`, because `!x` would then have two meanings with opposite results: the condition of `op!(x)`, or the inverted condition of `x`. Declaring both is a compile error. For a type that has `op if`, the logical `!` counts as the type's own `!`, so an `op!` declared by a trait is never used for `!x` ([Operator overloading](#operator-overloading)). A type that needs a bitwise complement can express its truth value with a member function, such as `isEmpty()`.

```aoo
type Handle {
    u8!*? target;

    bool op if(self) => self.target != void;
}

void use(Handle handle, bool ready) {
    if handle {} // OK: Calls `op if` with a view of `handle`.
    if (handle && ready) {} // OK
    if !handle {} // OK: The inverted condition.
    bool open = handle as bool; // Error: `Handle` doesn't declare `op bool`.
}
```

## Operator overloading

A type can overload some operators by declaring operator functions in its type body. Only the operators in the following table can be overloaded, and each operator function must have one of the forms shown. In the second column, `T` and `U` stand for any types: the return type and the type of the other operand can differ from each other and from the type that declares the operator.

The operator after the keyword `op` is the name of the operator function, not an operator, so it's never read as one of the operators of an expression, as in `op*` and `op<` ([The `*` token](#the--token), [The `<` token](#the--token-1)).

The comparison operators `==`, `<` and `>` take `self` first, even when the receiver is the right operand of a comparison. The other binary operators in the table have two forms. In the left form, such as `T op+(self, U)`, the declaring type is the left operand, and in the right form, such as `T op+(U, self)`, it's the right operand. A type can declare either form or both.

| Operator | Forms of the operator function | Example |
| --- | --- | --- |
| `+` | `T op+(self, U)`, `T op+(U, self)` | `Vec2 op+(self, Vec2 other) => Vec2 {x = self.x + other.x, y = self.y + other.y};` |
| `-` (binary) | `T op-(self, U)`, `T op-(U, self)` | `Vec2 op-(Vec2 other, self) => Vec2 {x = other.x - self.x, y = other.y - self.y};` |
| `*` | `T op*(self, U)`, `T op*(U, self)` | `Vec2 op*(f32 scalar, self) => Vec2 {x = scalar * self.x, y = scalar * self.y};` |
| `/` | `T op/(self, U)`, `T op/(U, self)` | `Vec2 op/(self, f32 scalar) => Vec2 {x = self.x / scalar, y = self.y / scalar};` |
| `%` | `T op%(self, U)`, `T op%(U, self)` | `CustomInt op%(CustomInt other, self) => CustomInt {value = other.value % self.value};` |
| `-` (unary) | `T op-(self)` | `Vec2 op-(self) => Vec2 {x = -self.x, y = -self.y};` |
| `++` | `void op++(self!)` | `void op++(self!) { self.x += 1; self.y += 1; }` |
| `--` | `void op--(self!)` | `void op--(self!) { self.x -= 1; self.y -= 1; }` |
| `<<` | `T op<<(self, U)`, `T op<<(U, self)` | `CustomInt op<<(self, u8 amount) => CustomInt {value = self.value << amount};` |
| `>>` | `T op>>(self, U)`, `T op>>(U, self)` | `CustomInt op>>(u8 value, self) => CustomInt {value = value >> self.value};` |
| `\|` | `T op\|(self, U)`, `T op\|(U, self)` | `Vec2 op\|(self, Vec2 other) => Vec2 {x = self.x \| other.x, y = self.y \| other.y};` |
| `&` | `T op&(self, U)`, `T op&(U, self)` | `Vec2 op&(self, Vec2 other) => Vec2 {x = self.x & other.x, y = self.y & other.y};` |
| `^` | `T op^(self, U)`, `T op^(U, self)` | `Vec2 op^(self, Vec2 other) => Vec2 {x = self.x ^ other.x, y = self.y ^ other.y};` |
| `!` (prefix) | `T op!(self)` | `Vec2 op!(self) => Vec2 {x = !self.x, y = !self.y};` |
| `==` | `bool op==(self, U)` | `bool op==(self, Vec2 other) => self.x == other.x && self.y == other.y;` |
| `<` | `bool op<(self, U)` | `bool op<(self, Vec2 other) => self.x < other.x && self.y < other.y;` |
| `>` | `bool op>(self, U)` | `bool op>(self, i32 n) => self.value > n;` |
| (condition) | `bool op if(self)` | `bool op if(self) => self.x != 0 \|\| self.y != 0;` |
| (explicit conversion) | `op T(~self)` | `op TypeB(~self) => ...;` |

The index and slice operators and the end operator `op..` are defined in [Indexing and slicing](#indexing-and-slicing), the iteration operators `op in` and `op in!` in [Iteration](statements.md#iteration), and the condition operator `op if`, which makes a value usable as a condition, in [Condition operator](#condition-operator).

1. `op++` and `op--` must return `void` and take a mutable `self!` receiver, so that their result can't be used for chaining or other purposes.
2. The comparisons `!=`, `<=` and `>=` can't be overloaded directly. They use the [comparison operators](#comparison-operators) below.
3. Assignment operators aren't overloadable. A compound assignment is generated from the corresponding operator and assignment: `a += b` calls `op+` with the value of `a` and `b`, and then assigns the result to `a`, evaluating the place `a` only once ([Assignment](#assignment)).
4. An explicit conversion operator `op T(~self)` is called only by `as` ([Conversions](#conversions)), so a path such as `Number:op i32` is a compile error.
5. Apart from the `self!` receiver of `op++` and `op--` and the `~self` receiver of an explicit conversion operator, the receiver and the other parameter of an operator function in the table above are immutable view parameters ([View parameters](functions.md#view-parameters)), so writing them with `!` or `~`, as in `T op+(~self, U other)` or `T op+(self, ~U other)`, is a compile error. An operand of an operator is never a position that consumes a place ([Moving and voiding](ownership.md#moving-and-voiding)), so `a + b` can't void `a` without a visible marker, and `~a + b` stays a void expression. An operation that consumes or modifies an operand is declared as a member function, as in `String concat(~self, String* tail)`. The type of the parameter can still be a pointer with a mutable pointee, as in `T op+(self, u8!* out)`, because that's a type rather than a parameter marker.
6. An operator function other than a conversion operator can have comptime parameters, as in `T op+<type V>(self, V other)`. An operator in an expression has no place to write their arguments, so they're deduced from the operands like in a call of a member function ([Comptime argument deduction](compile-time.md#comptime-argument-deduction)). They can be written when the operator function is called through a path, as in `Vec2:op+<u8>(a, 1)` ([The `<` token](#the--token-1)).
7. The index operators `op[]` and `op[]!`, the slice operators, the end operator and the iteration operators aren't in the table and take the receivers and parameters that their own sections define.

The forms of one operator, which are the left form, the right form and for `-` also the unary form, are separate declarations, although they share one name, as in `Vec2:op-`. A type or a trait can declare each form once. A call through the path, such as `Vec2:op-(a, b)`, passes the arguments in the order of the declaration, and chooses the form like this: with one argument, it calls the unary form, and with two, it calls the left form if the arguments can be passed to it, and the right form otherwise. The path can only be used as a value, as in `auto negate = Vec2:op-;`, if there's a single form. Otherwise it's a compile error, and a lambda calls the form that is meant, as in `[] Vec2 (Vec2 v) => -v`.

An operator written in an expression uses the operator of the type of its operand that the type has itself, declared or built-in ([Built-in operators](#built-in-operators)). Only if the type has no such operator is one taken from the traits implemented for the type that are in scope where the expression is written, like a method ([Method resolution](traits.md#method-resolution)), and finding it in more than one of them is an ambiguity error. The condition operator `op if` is never taken from a trait ([Condition operator](#condition-operator)).

A built-in operator counts as an operator of the type only if it can take both operands. For an `i32` value `count` and a value `price` of a compound type, the built-in `-` can't take `price`, so `count - price` can use a left form from a trait implemented for `i32`, and `price - count` can use a right form. `count - 1` always uses the built-in `-`, even if a trait declares an `op-` that receives an `i32`.

For a binary operator with two forms, `a op b` considers only the left form on the type of `a` and the right form on the type of `b`. Each form is looked up separately. A form applies if its parameter `U` can receive the other operand like an argument in a call. If both apply, the left form wins. The operands are never swapped for these operators. For example, `Vec2` needs both `Vec2 op*(self, f32 scalar)` for `v * 2.0` and `Vec2 op*(f32 scalar, self)` for `2.0 * v`. Declaring only one form of `+` for concatenation never allows the other order.

If a type declares a right form whose `U` is the type itself and has a left form that accepts that type, the right form is never used in an expression. The compiler emits a warning for that right form, as in `Vec2 op+(Vec2 other, self)` next to `Vec2 op+(self, Vec2 other)`.

### Comparison operators

A comparison that has a [built-in meaning](#built-in-operators) keeps that meaning. If the type of one operand depends on an expected type, the other operand gives it in these cases:

1. If the other operand is an enum value, its type is the expected type of a variant of that enum written without the enum name ([Enum variant construction](#enum-variant-construction)), as in `color == Red` or `Red != color`.
2. If the other operand is a primitive numeric value, it gives its type to a numeric literal without a type suffix ([Types of numeric literals](lexical.md#types-of-numeric-literals)), and if that type is `u8`, `u16` or `u32`, also to a character literal ([Character literals](lexical.md#character-literals)).
3. If the other operand is an array or a slice of `u8`, `u16` or `u32` elements, it gives its element type to a string literal, which is a slice of such elements ([Encoding](lexical.md#encoding)).

These cases also apply to the branches of a value `if` or a value `match`, as in `color == (if (flag) Red else Blue)`, or `word == (if (flag) "a" else "abc")` for a `u16[] word`, where both literals are `u16[]`. If the types of both operands depend on an expected type, neither gives one to the other, so `Red == Blue` is a compile error, and in `"a" == "b"` both literals are `u8[]`.

If the comparison has no built-in meaning, the compiler looks for an operator function on each operand's type. Each lookup follows the usual rule for operators of the type itself and of traits in scope.

| Expression | On the type of `a`, with `a` as `self` | On the type of `b`, with `b` as `self` |
|---|---|---|
| `a == b` | `op==(self, U)` receiving `b` | `op==(self, U)` receiving `a` |
| `a < b` | `op<(self, U)` receiving `b` | `op>(self, U)` receiving `a` |
| `a > b` | `op>(self, U)` receiving `b` | `op<(self, U)` receiving `a` |

A function applies if its comptime arguments can be deduced, their constraints hold, its [declaration condition](compile-time.md#conditional-declarations) holds and its parameter `U` can receive the other operand. The other operand gets its [expected type](#expected-type) from that parameter in either position. For example, with `bool op>(self, i32 n)` on `Count`, the literal in `3 < count` has type `i32`. A failed match on one side leaves the other side available. A lookup ambiguity or an error in the selected function's body is still an error.

If exactly one function applies, the comparison calls it. If both lookups find the same function with the same receiver type and comptime arguments, it's counted once and `a` is the receiver. If two distinct functions or instantiations apply, the comparison is ambiguous. A function on one operand's type has no priority over a trait function on the other. An ambiguous comparison or one with no applicable function is a compile error. A call through a path uses the named function and the argument order of its declaration. For example, declaring `op<` alone on `Number` gives no `Number:op>` path.

For example, these two declarations give `Number` all six comparisons with itself:

```aoo
type Number {
    i32 value;

    bool op==(self, Number other) => self.value == other.value;
    bool op<(self, Number other) => self.value < other.value;
}
```

For two `Number` values, `a > b` uses `b` as the receiver of `op<`. Adding `bool op>(self, Number other)` would make both `a < b` and `a > b` ambiguous. For distinct types `A` and `B`, an `op<(self, B)` on `A` gives both `a < b` and `b > a`. The other pair, `a > b` and `b < a`, can use a separate `op>(self, B)` on `A`.

The compiler resolves `a != b` as `!(a == b)`, `a <= b` as `a < b || a == b` and `a >= b` as `a > b || a == b`. Both parts of an inclusive comparison must resolve for the same pair of operand types. Each selects its own function and receiver. The operands are [evaluated](#evaluation-order) once each, left to right, whichever operand becomes the receiver. The strict comparison runs first and equality runs on those same operands only if the strict comparison returns `false`.

### Equality of arrays, slices and enums

A type supports equality if two values of it can be compared with `==`, which can have a built-in meaning ([Built-in operators](#built-in-operators)) or call an operator function ([Comparison operators](#comparison-operators)). A compound type never gets an `==` automatically, so it supports equality only through an operator function. `void` supports equality, so a generic type such as `Result<T, E>` can also be compared when `T` is `void`.

The built-in `==` of arrays and slices takes an array or a slice on either side, as in `name == "main"` for a `u8[] name`. Their element types must be the same type, apart from a `!` at the outermost level, and support equality. Otherwise the built-in `==` can't take these operands, and the comparison looks for an operator function like any other ([Comparison operators](#comparison-operators)), which can come from a trait implemented for the array or slice type. If there's none, it's a compile error that names the element types. The lengths are compared first. If they're equal, the elements are compared with `==` in order, starting at index `0`, and the comparison stops at the first pair that isn't equal.

This compares the elements and not where they're stored, so two slices of different arrays can be equal. An element that is a pointer is compared like any pointer, by its address, and an element that is a slice is compared by its own elements. To check whether two slices start at the same place, compare `a.ptr()` with `b.ptr()` ([Slices](types.md#slices)).

An enum can contain itself through a slice, as `Json` does below. When checking whether a type supports equality reaches that same type again, it's assumed to support equality there, so only the other parts decide. `Json` therefore supports equality, and comparing two values of it compares their nested values recursively at runtime.

```aoo
enum Json {
    Null,
    Number(f64),
    List(Json[]),
}

type Plain {
    public u8 value;
}

void equality(String[] names, String[] others, u8[] word, Json a, Json b, Plain[] plains) {
    bool sameNames = names == others; // OK: Compares the elements with the `op==` of `String`.
    bool isIf = word == "if"; // OK: Two slices.
    bool sameJson = a == b; // OK
    bool samePlains = plains == plains; // Error: `Plain` declares no `op==`, and no trait gives `Plain[]` one.
}
```

## Member access

`.` accesses a member of a value, as in `point.x` or `text.len()`. `:` never accesses a member of a value; it separates the parts of a path ([Paths](program.md#paths)).

`pointer->member` accesses a member of the pointee of a pointer. For a pointer to a type, it's always the same as `(*pointer).member`. A trait pointer can't be dereferenced, so `->` reaches the member through its dispatch table instead ([Trait pointers](traits.md#trait-pointers)). It's a compile error if the left-hand side of `->` isn't a pointer, or if the pointee type has no such member.

`value.name`, where `value` is a value of an enum without a tag and `name` is one of its variants, is the place of the payload of `name` ([Enums without a tag](types.md#enums-without-a-tag)).

## Indexing and slicing

`x[i]` indexes `x`. If the index is a range, written as a range expression like `a..b` ([Ranges](#ranges)) or given as a value of a range type, `x[i]` slices `x` instead. Pointers are indexed and sliced as defined in [Pointer arithmetic](types.md#pointer-arithmetic). Arrays and slices have built-in index and slice operators ([Arrays](types.md#arrays), [Slices](types.md#slices)), and other types can declare them.

Indexing and slicing an array or a slice are checked operations ([Built-in operators](#built-in-operators)). Indexing `x[i]` fails if `i` isn't smaller than the length of `x`. Slicing fails unless `start` isn't greater than `end` and `end` isn't greater than the length of `x`, where `start` and `end` are given by [Range bounds](#range-bounds). So for an array `a` of length 4, `a[4..4]` is an empty slice, while `a[4]`, `a[3..5]` and `a[3..1]` fail. The length of an array is part of its type, and the length of a compile-time known slice, such as a string literal or `[]`, is known too ([Compile-time known expressions](compile-time.md#compile-time-known-expressions)). So for these, a failure is a compile error when the index or the bounds are compile-time known, as in `"ab"[2]` and `"ab"[..3]`. The length of any other slice is only known when the program runs, even if the slice is written with compile-time known bounds, as in `bytes[..2][3]`. Otherwise the check is made when the operation is evaluated, and a failure panics before any element is accessed. Indexing and slicing a pointer aren't checked ([Pointer arithmetic](types.md#pointer-arithmetic)), and index and slice operators declared by other types make their own checks.

### Index operators

A type can declare these index operators:

```aoo
T* op[](self, I index)
T!* op[]!(self!, I index)
```

`op[]` gives read access to an element, and `op[]!` gives mutable access to it. The index parameter is an immutable view parameter ([View parameters](functions.md#view-parameters)). Its type `I` can be any type except a range type, because a range always slices. It's `usize` for a type whose elements have positions, while a map can use the type of its keys. Like other operator functions, both can have comptime parameters, as in `V* op[]<type Q>(self, Q key)`, which are deduced from the index ([Comptime argument deduction](compile-time.md#comptime-argument-deduction)). The return type of `op[]` must be a non-nullable pointer that can be dereferenced with `*` ([Built-in operators](#built-in-operators)), so not a `void*` or a trait pointer, and the return type of `op[]!` must be such a pointer with a mutable pointee. If a type declares both, their index parameters must have the same type, their comptime parameters must be the same, and their pointee types must be the same apart from that `!`. What happens when `x` has no element for the index is up to the operator, which can panic, for example.

`x[i]` is the place `*x.op[](i)` or `*x.op[]!(i)`, so it's a place reached through a dereference and follows the rules for such places ([Pointer safety](ownership.md#pointer-safety)), and `i` is an argument, which isn't converted implicitly ([Implicit conversions](#implicit-conversions)). Which operator is called depends only on how `x[i]` is used. `op[]!` is called when the place `x[i]`, or a field or an element of it, is used in a way that needs a mutable place ([Mutability](ownership.md#mutability)), for example:

1. As the left-hand side of an assignment or a compound assignment, or as the operand of `++` or `--`, as in `x[i] = v` or `x[i].count += 1`.
2. Written with `!`, as in `f(x[i]!)` or `&x[i]!`.
3. As the receiver of a member function with a `self!` receiver, as in `x[i].push(v)`, including the index operator `op[]!` of the type of `x[i]`, as in `x[i][j] = v`.

Every other use calls `op[]`. A use that calls an operator the type doesn't declare is a compile error. `op[]!` has a `self!` receiver, so `x` must be a mutable place or a prvalue ([Places and prvalues](#places-and-prvalues)), and the call grants mutable access to `x` ([Access overlap](ownership.md#access-overlap)).

A member function has only one form. A type that gives both read and mutable access through member functions declares two functions with different names, such as `get` and `getMut`, because there's no overloading ([Function declarations](functions.md#function-declarations)). Only the index and slice operators have a second, mutable form, chosen by how the expression is used, because an operator has no name that could be changed.

### Slice operators

A type can declare these slice operators:

```aoo
T[] op[..](self, usize..usize range)
T![] op[..]!(self!, usize..usize range)
```

The range parameter must be a `usize..usize` ([Range types](types.md#range-types)). The return type of `op[..]` must be a slice, and the return type of `op[..]!` must be a slice with mutable elements. If a type declares both, their element types must be the same apart from that `!`.

The result of slicing is a prvalue, not a place, so the operator is chosen by the expected type ([Expected type](#expected-type)) instead: `x[r]` calls `op[..]!` if its expected type is a slice with mutable elements, as in `u8![] part = x[0..2];` or an argument for a `u8![]` parameter, and `op[..]` otherwise. A use that calls an operator the type doesn't declare is a compile error. Like `op[]!`, `op[..]!` needs `x` to be a mutable place or a prvalue, and the call grants mutable access to `x`.

### Range bounds

A bound of a range written directly as the index of a slicing can be left out, and the value being sliced supplies it. A left bound is `0`, the first index of every value that can be sliced. A right bound is the end of the value, which is the length of an array or a slice and the result of the end operator of another type ([End operator](#end-operator)). It can only be left out when the value has an end, and `..` without either bound needs the same. This gives each kind of value that can be sliced these forms:

| Sliced value | `x[a..b]`, `x[a..=b]` | `x[..b]`, `x[..=b]` | `x[a..]`, `x[..]` |
|---|---|---|---|
| An array `T[N]` | Valid | Valid | Valid: the end is `N` |
| A slice | Valid | Valid | Valid: the end is `x.len()` |
| A value of a type that declares slice operators | Valid | Valid | Valid only if the type has the end operator |
| A pointer | Valid | Valid | A compile error, because a pointer has no end ([Pointer arithmetic](types.md#pointer-arithmetic)) |

Before an array, a slice or a value of a type that declares slice operators is sliced, the range is converted to a `usize..usize` from `start` to `end`:

| Range | `start` | `end` |
|---|---|---|
| `a..b` | `a` | `b` |
| `a..=b` | `a` | `b + 1` |
| `..b` | `0` | `b` |
| `..=b` | `0` | `b + 1` |
| `a..` | `a` | the end of `x` |
| `..` | `0` | the end of `x` |

A range with a bound left out can only be written as the whole index of a slicing, as in `x[2..]` or `x[..]`, which slices all of `x`. It isn't a value and has no range type ([Ranges](#ranges)), so `auto r = ..;`, `auto r = 2..;` and `for i in .. {}` are compile errors.

The bounds of the range must be implicitly convertible to `usize` ([Conversions](#conversions)). In a range written directly in a slicing, `usize` is the expected type of each bound ([Expected type](#expected-type)), so `x[0..2]` is valid. The index of an array or a slice has the expected type `usize` in the same way, so `x[0]` is valid. `b + 1` is a checked addition ([Built-in operators](#built-in-operators)), so it fails if `b` is the maximum value of `usize`.

Pointers aren't sliced through this conversion, because a pointer has no end ([Pointer arithmetic](types.md#pointer-arithmetic)).

### End operator

A type that declares slice operators gives the right bound that a slicing leaves out with the end operator:

```aoo
usize op..(self)
```

It has exactly this form: it returns `usize`, and its only parameter is the receiver `self`. `x[a..]` slices `x` with `a..x.op..()`, and `x[..]` slices it with `0..x.op..()`, whether the slicing calls `op[..]` or `op[..]!`. The end operator is called once, after `a` is evaluated and before the slice operator is called. A slicing that writes its right bound, as in `x[a..b]` or `x[..b]`, doesn't call it. If there's no end operator for the type of `x`, `x[a..]` and `x[..]` are compile errors.

The end operator counts in the unit of the slice operators, and no other member takes its place: a member function such as `len()` has no special meaning for slicing. In this example the two differ:

```aoo
type Text {
    String bytes;

    u8[] op[..](self, usize..usize range) => self.bytes[range];
    usize op..(self) => self.bytes.len(); // In bytes, like the range of `op[..]`.
    public usize len(self) {...} // The number of characters.
}

void show(Text text) {
    u8[] rest = text[3..]; // OK: The end is the number of bytes.
}
```

Arrays and slices always end at their length, and an end operator that a trait declares for them never changes that.

## Conversions

### Implicit conversions

A value is converted implicitly only in the following cases:

1. From a smaller integer type to a larger integer type of the same signedness, for example, from `i32` to `i64`, or from `u8` to `usize`. Between integer types of the same size there's no implicit conversion, except in pointer arithmetic ([Pointer arithmetic](types.md#pointer-arithmetic)).
2. From a smaller floating-point type to a larger floating-point type, for example, from `f32` to `f64`.
3. From a non-nullable pointer type to the nullable pointer type with the same pointee type, for example, from `T*` to `T*?`, and from a closure type without captures to its nullable type, for example, from `[]u64(u64)` to `[]u64(u64)?` ([Nullable closure types](types.md#nullable-closure-types)).
4. From a pointer with a mutable pointee to a pointer with an immutable pointee whose type is otherwise the same, for example, from `T!*` to `T*`, or from `T!*?` to `T*?`. Only the `!` of the pointee itself is removed, not one inside the pointee type: `u8!*!*` converts to `u8!**`, but not to `u8*!*`, because writing a `u8*` through the result would store a pointer to an immutable value into a `u8!*`.
5. From a slice with mutable elements to a slice with immutable elements whose type is otherwise the same, for example, from `T![]` to `T[]`. As in rule 4, only the `!` of the elements themselves is removed, so `u8!*![]` doesn't convert to `u8*![]`.

One implicit conversion can combine the changes of rules 3 and 4, as from `T!*` to `T*?`. No other type converts implicitly, including arrays, compound types, callable types and iterator types that hold pointers or slices, so `u8!*[4]` doesn't convert to `u8*[4]`, and an array doesn't convert to a slice. A string literal isn't converted either: it's an array or a slice from the start, as its expected type asks ([Encoding](lexical.md#encoding)). Other changes of type attributes are written with `as` ([Changing type attributes](#changing-type-attributes)).

Implicit conversions apply wherever a value is given a type by its context, except as an argument of a call. This includes an initializer, the right-hand side of an assignment, a returned or yielded value, a field initializer and an element of an initializer list ([Value construction](#value-construction)), the payload of an enum variant construction ([Enum variant construction](#enum-variant-construction)), the branches of a value `if` or a value `match` ([`if`](statements.md#if), [`match`](statements.md#match)), and the operands of built-in operators ([Built-in operators](#built-in-operators)).

An argument of a call is never converted implicitly: its type must be the type of its parameter ([Distributing arguments](compile-time.md#distributing-arguments)). This applies to runtime and comptime arguments, to the other operand of an overloaded operator ([Operator overloading](#operator-overloading)) and to calls through closure values and function values ([Callable types](types.md#callable-types)). A view parameter always sees the argument's original object ([View parameters](functions.md#view-parameters)), and a converted value would be another object, so one rule covers every parameter instead of making the conversion depend on the kind of the parameter. The conversion is written with `as` instead, as in `show(count as u64)` or `measure(editor as Shape*)`. An argument of a C function is matched without its type attributes, which isn't a conversion either ([Calling C functions](c-interop.md#calling-c-functions)). An argument whose type depends on its expected type, such as a numeric literal without a type suffix, a string literal or a bare variant name, takes the type of the parameter, which isn't a conversion ([Expected type](#expected-type)).

A type alias is the same type as its original type, so using one in place of the other isn't a conversion ([Type aliases](types.md#type-aliases)). Binding mutability isn't a conversion either. Moving or duplicating a value into a new binding may choose either mutability, for example, both `u8 j = i;` and `u8! k = j;` are valid regardless of the mutability of `i` and `j` ([Mutability](ownership.md#mutability)).

### `as`

`value-expr as type-expr` converts a value explicitly. The type expression must evaluate to a concrete type. If it's `auto`, the target type is deduced from the context of the `as` expression, following the same rules as the deduction of `auto` in a declaration, before the conversion is performed. `auto` can only be the whole target type, so `p as auto*` is a compile error ([Variable declarations](statements.md#variable-declarations)).

`as` never chooses the mutability of a binding, which is chosen by the declaration of the binding that receives the value ([Mutability](ownership.md#mutability)). So `B` can't be written with `!` at its outermost level: `small as u16!` is a compile error directing the user to write `u16! copy = small;`. The type attributes inside a type, the `!` of a pointee or of the elements of a slice and the `?` of a pointer, are changed by rule 2 below ([Changing type attributes](#changing-type-attributes)).

`A as B` performs the first applicable conversion from the following list:

1. If `type(A)` and `B` are the same type, which includes a type alias and its original type, nothing is done. The compiler emits a warning about a redundant conversion when it can establish this equality independently of the actual compile-time arguments. For example, with `type T`, `T value` and `u16 n`, `value as T` and `n as u16` are redundant. `value as u16` and `n as T` do not receive this warning when `T` happens to be `u16`. A numeric literal without a type suffix takes `B` as its type instead ([Types of numeric literals](lexical.md#types-of-numeric-literals)), and no warning is emitted.
2. If `type(A)` and `B` are the same type apart from the type attributes `!` and `?` inside their pointer, slice and array type constructors, at any level, and the `?` of a closure type without captures ([Nullable closure types](types.md#nullable-closure-types)), the value is given the type `B` without changing its bits ([Changing type attributes](#changing-type-attributes)). This doesn't apply inside callable types and iterator types, or between instantiations of a parametric type, such as `Vec<u8!*>` and `Vec<u8*>`, which are different types.
3. If the conversion operator `type(A):op B()` exists, `A as B` calls it with `A` ([Operator overloading](#operator-overloading)).
4. If both `type(A)` and `B` are primitive numeric types, a primitive numeric conversion is performed.
5. If `type(A)` is a pointer type and `B` is `usize`, the result is the address held by the pointer. For a trait pointer, it's the address of the value, and the address of the dispatch table is dropped ([Trait pointers](traits.md#trait-pointers)).
6. If `type(A)` is `usize` and `B` is `void*?`, the result is a pointer holding that address.
7. If both `type(A)` and `B` are pointer types with matching nullability:
   1. If `type(A)` is `void*` or `void*?`, and `B` isn't a trait pointer, the pointer is converted to `B`, which the user asserts to be the type of its pointee, including its mutability. A `void*` can't be converted to a trait pointer, because it has no dispatch table to take; convert it to a pointer to the concrete type first, which the user asserts, as in `raw as Circle* as Draw*` (rule 8).
   2. If `B` is `void*` or `void*?`, the type of the pointee is erased, including its mutability ([Pointer types](types.md#pointer-types)). For a trait pointer, the result is the address of the value, and the address of the dispatch table is dropped, so `&c as Draw* as void*` is the same pointer as `&c as void*`.

   Pointers whose nullability differs are converted in two steps, changing the nullability with rule 2, as in `maybe as u16* as void*`.
8. If `type(A)` is a pointer to a type implementing the trait `Tr`, and `B` is a pointer to `Tr` with the same pointee mutability and nullability, a trait pointer is created ([Trait pointers](traits.md#trait-pointers)). A different pointee mutability or nullability is changed with rule 2 in a separate step. `Tr` can also be an intersection of traits, and `A` can also be a pointer to an intersection that `Tr` is one of the traits of.
9. If `type(A)` is a trait pointer, nullable or not, and `B` is a nullable pointer with the same pointee mutability to a type that implements the trait or the intersection, the conversion is checked, and the result is null if the value has another type or the pointer is null ([Converting back to a concrete type](traits.md#converting-back-to-a-concrete-type)).
10. If `type(A)` is a closure type that isn't nullable and `B` is the function type with the same signature, the closure value is converted to a function value ([Converting closure values to function values](types.md#converting-closure-values-to-function-values)).
11. If one of `type(A)` and `B` is a C-compatible closure type and the other one is `void*`, or one is a nullable C-compatible closure type and the other one is `void*?`, the address of the code is kept. Converting to `void*` erases the type of the function, and the user asserts it when converting back ([Converting to `void*`](c-interop.md#converting-to-void)). If the nullability differs, it's changed with rule 2 in a separate step, as in `callback as []i32(~i32) as void*` for a nullable `callback`.

Any other `as` is a compile error. The result has exactly the type `B`, including every `!` and `?` inside it. It's a new value without a binding, so it has no binding mutability of its own: the declaration that receives it chooses that, as for any other value ([Mutability](ownership.md#mutability)).

A successful conversion voids `A`, unless `type(A)` has implicit `dup`, in which case `A` is duplicated instead ([`dup`](ownership.md#dup)).

A primitive numeric conversion (rule 4) converts between the primitive numeric types ([Primitive types](types.md#primitive-types)) as follows:

1. From an integer type to an integer type, the result is the value modulo 2 to the power of the width of the target. A narrower target keeps the low bits, a wider target extends the value with zeros for an unsigned source and with the sign bit for a signed source, and a target of the same width keeps the bits.
2. From an integer type to a floating-point type, the result is the nearest value of the target type, with ties to the value whose last bit of the significand is even.
3. From `f64` to `f32`, the result is the nearest value in the same way. A value beyond the range of `f32` becomes the infinity of the same sign, and NaN stays NaN. From `f32` to `f64`, the value is kept exactly.
4. From a floating-point type to an integer type, the value is rounded toward zero. A value below the range of the target becomes its minimum, a value above it becomes its maximum, which includes the infinities, and NaN becomes `0`.

None of these conversions is undefined behavior, and the result is the same when the operand is compile-time known and the conversion is evaluated at compile time ([Compile-time known expressions](compile-time.md#compile-time-known-expressions)). A numeric literal without a type suffix isn't converted, because it takes the target type (rule 1), so `300 as u8` is a compile error ([Types of numeric literals](lexical.md#types-of-numeric-literals)).

`bool` isn't a primitive numeric type, so `as` between `bool` and a numeric type is a compile error. A condition such as `count != 0`, or a value `if` such as `if (flag) 1u8 else 0u8`, is written instead ([`if`](statements.md#if)).

```aoo
void conversions(u16 small, usize address, u16* pointer, u16*? maybe) {
    u32 wide = small; // OK: An implicit widening.
    u8 narrow = small; // Error: An implicit narrowing isn't allowed. Write `small as u8`.
    u8 cast = small as u8; // OK
    u16 same = small as u16; // OK: The compiler emits a warning about a redundant conversion.
    usize raw = pointer as usize; // OK: The address held by `pointer`.
    void*? back = address as void*?; // OK
    void* erased = pointer as void*; // OK
    void* lost = maybe as void*; // Error: The nullability differs. Write `maybe as u16* as void*`.
    u16* sure = maybe as u16*; // OK: Not checked, like `maybe??`. Undefined behavior if `maybe` is null.
    u16!* writable = pointer as u16!*; // OK: Not checked. Modifying an immutable object through `writable` is undefined behavior.
    u16! copy = small as u16!; // Error: `as` doesn't choose the mutability of a binding. Write `u16! copy = small;`.
}

void numeric(u16 big, i8 negative, f64 huge, f64 fraction, bool flag) {
    u8 low = big as u8; // OK: Keeps the low 8 bits, so `0x1234` becomes `0x34`.
    u16 extended = negative as u16; // OK: Extends the sign bit, so `-1` becomes `0xFFFF`.
    i32 saturated = huge as i32; // OK: A value above the range of `i32` becomes its maximum.
    i32 truncated = fraction as i32; // OK: `-2.7` becomes `-2`.
    u8 literal = 300 as u8; // Error: `300` is out of the range of `u8`.
    u8 number = flag as u8; // Error: `bool` isn't a numeric type. Write `if (flag) 1u8 else 0u8`.
}
```

#### Changing type attributes

A conversion by rule 2 of `as` keeps the bits of the value and only changes the operations allowed on it. It can change several attributes at once, as in `maybe as u8!*` from a `u8*?`. It doesn't void a pointer, a slice or an array of them, because they have implicit `dup`. An array can also have elements without implicit `dup`, as when a `Text![2]` is converted with `texts as Text[2]`. Then the array is moved into the result and voided, like the operand of any other `as`, so every element still has one owner.

The levels of a type are counted from the outside. The outermost level is the converted value itself, including the elements of an array, because the result of `as` is an array of its own. The pointee of a pointer and the elements of a slice are one level deeper than the pointer or the slice.

A change is safe if it can't lead to undefined behavior by itself:

1. Adding `?` to a pointer at the outermost level, as in `u8* as u8*?`.
2. Removing the `!` of the pointee of a pointer or of the elements of a slice at the outermost level, as in `u8!* as u8*` or `u8![] as u8[]`.
3. Removing a `!` or adding a `?` at a deeper level when every pointee and every slice element between it and the outermost level is immutable in `B`, as in `u8!*!* as u8**` or `u8** as u8*?*`. Nothing can be written through such a level, so no value that breaks the type of `A` can be stored into it.

Every other change is an assertion by the programmer, which isn't checked. The conversion itself is valid, and the program has undefined behavior only when the assertion turns out to be false:

| Change | Example | Undefined behavior when |
| --- | --- | --- |
| Removing `?` at the outermost level | `u8*? as u8*` | The pointer is null at the conversion, as with `??` ([Nullable pointers](types.md#nullable-pointers)). |
| Removing `?` at a deeper level | `u8*?* as u8**` | A pointer read through the result is null when it's read. |
| Adding `!` at any level | `u8* as u8!*` | An immutable object is modified through the result. |
| Removing `!` at a deeper level under a mutable level | `u8!*!* as u8*!*` | A pointer to an immutable object is written through the result, and the object is later modified through a pointer of the type of `A`. |
| Adding `?` at a deeper level under a mutable level | `u8*!* as u8*?!*` | A null is written through the result and later read through a pointer of the type of `A`. |

All of these come from two rules: modifying an immutable object is undefined behavior ([Modifying immutable objects](ownership.md#modifying-immutable-objects)), and so is producing a null value of a non-nullable pointer type ([Nullable pointers](types.md#nullable-pointers)). For example, a `T*` that a container returns for storage the program knows to be mutable, such as storage from an allocator, can be converted with `as T!*` and written through.

## Value construction

A value of a compound type ([Compound types](types.md#compound-types)) is constructed with an initializer list. The named syntax is `Type {fieldName1 = value1, fieldName2 = value2}`, which produces a prvalue of `Type` ([Places and prvalues](#places-and-prvalues)). A declaration that is initialized with it can be shortened to `Type name {fieldName1 = value1, fieldName2 = value2};`.

Each field initializer moves its value into the field like an assignment, so it voids a named place, or duplicates it if its type has implicit `dup` ([Assignment](#assignment), [`dup`](ownership.md#dup)).

Control can leave a value construction before it's complete, for example with `return` in an arm of a `match` that gives one of its values. Then the fields that are already initialized are destroyed, in the reverse order of their initialization, and the destructor of the type doesn't run, because there's no complete value that it could be run for. A named place that was moved into such a field stays voided. This differs from an argument of a call that isn't made ([Void contracts](functions.md#void-contracts)), because each field takes over its value as soon as it's initialized. The elements of an array are treated in the same way.

```aoo
type Session {
    public Text user;
    public u8 level;

    ~self {}
}

void open(~Text user, u8 mode) {
    Session session = {user, level = match mode {
        0 { return; } // Destroys the field `user`. The destructor of `Session` doesn't run.
        else => 1;
    }};
}
```

In the named syntax, a field initializer consisting of a single identifier `name` is a shorthand for `name = name`: the field `name` is initialized from the variable `name` resolved in the enclosing scope, not from the type's fields. For example, `Config {port, host = h}` is the same as `Config {port = port, host = h}`, and it voids `port` or duplicates it in the same way. Only a bare identifier can be shortened; an initializer like `{self.port}` or `{other.port}` is a compile error, and an explicit copy is written in full as `{port = dup port}`. The shorthand can be mixed with full field initializers and with spreads ([Expanding a value](#expanding-a-value)), and it's also allowed in the reassigning form `instance = {port};`. Function calls have no such shorthand: `func(port)` is always a positional argument, and a named argument is always written in full as `func(port := port)` ([Named arguments](functions.md#named-arguments)).

A field can also be named by a field handle, written `.(f) = value`, where `f` stands for a field of the type ([Field handles](reflection.md#field-handles)). It initializes this field like `name = value`, follows the visibility of the field in the same way and has no shorthand. A list expansion whose pattern has this form supplies one field initializer per instance, so generic code can construct a value of a type whose fields it doesn't know ([List expansion](compile-time.md#list-expansion)). Which fields are initialized is then checked for each instantiation.

```aoo
T zeroed<type T>() => T {...'f(.(T:type:fields'f) = zero<T:type:fields'f:Type>())};
```

Each field can be initialized explicitly only once, whether it's written with its name, with the shorthand or with a handle, so `Point {x, x = 2}` is a compile error. Only a spread can give a value for a field that is also initialized otherwise ([Expanding a value](#expanding-a-value)).

A positional type can also be initialized with the positional syntax `Type [value1, value2]`, which is a shorthand for `Type {field1 = value1, field2 = value2}` with the fields in declaration order. Each element of a field pack is a field of its own in this order, so `Tuple<u8, u16> [1, 2]` initializes both elements ([Field packs](types.md#field-packs)). The named syntax has no name for an element, so it can give the elements only through handles or a spread ([Expanding a value](#expanding-a-value)). Without a spread, the values are assigned to the fields from the first one on, the fields after the last value take their default values, and more values than fields are a compile error. Trivia separates the type from the `[`, because a `[` directly after a type is an array or slice type construct ([Postfix type constructs](types.md#postfix-type-constructs)) or indexing ([Postfix operators](#postfix-operators)). Its values are moved into the fields in the same way.

If a positional type has several consecutive fields of exactly the same type in declaration order, and the type of these fields doesn't disable `dup`, they can be filled with the same value with the syntax `Type [value; count]`. `value` is evaluated once. Each of the fields except the last one is then initialized with a `dup` of the result, in declaration order, and the last one with the result itself, so `Pair [next(); 2]` calls `next()` once and gives both fields the same value. `count` must be a compile-time known unsigned integer expression ([Compile-time known expressions](compile-time.md#compile-time-known-expressions)), with a range not larger than `usize`, and must be greater than `0`. `value` can be `auto`, and then each field takes its own default value.

A declaration that is initialized with the positional syntax can be shortened as well: `Type name [value1, value2];` is the same as `Type name = [value1, value2];`, and `Type name [value; count];` is the same as `Type name = [value; count];`. This includes declarations of arrays, as in `u8[auto] bytes [1, 2, 3];` ([Arrays](types.md#arrays)). Trivia between the name and the `[` is optional, because a declared name isn't an operand that could be indexed. So `Point points[10];` declares one `Point` whose first field is `10`, while an array of ten points has the type `Point[10]`.

A value of a positional type can be reassigned with the positional syntax, as in `instance = Type [newValue1, newValue2];`.

Only public fields can be initialized outside of the type body ([Visibility](types.md#visibility)). An initialization must provide a value for every required field. A field with a default value can be omitted, and then it takes its default value. In the positional syntax, `auto` can be written for a field with a default value, so that it takes its default value and the following fields can still be initialized.

It follows that a type with a private required field can only be constructed inside its type body. Code outside of the type then has to use a static member function that returns a value of the type, which acts as a constructor.

### Initializer lists without a type name

An initializer list can be written without its type name where the expression has an expected type ([Expected type](#expected-type)), as `{fieldName1 = value1, fieldName2 = value2}`, `[value1, value2]` or `[value; count]`. It's a shorthand for the same initializer list with the expected type as its type name, so `instance = {fieldName1 = newValue1};` is `instance = Type {fieldName1 = newValue1};`, and `return {};`, `Point origin = {x = 0, y = 0};` and `draw({x = 1, y = 2})` for a parameter of type `Point` are valid. If the expression has no expected type, or the expected type can't be initialized with that syntax, such as an enum or a pointer type, it's a compile error asking for the type name. For a slice type, only the empty list `[]` is valid, which is an empty slice ([Slices](types.md#slices)).

A `{` where a block can be written always begins a block, never an initializer list. A block can be written as the body of a function, a lambda, a loop or a `match` arm, as a branch of an `if` ([`if`](statements.md#if)), as the handler of `expr else` ([Unwrapping with `else`](statements.md#unwrapping-with-else)), and at the start of a statement. So an initializer list without a type name can only be written where only an expression can be: the value of `return`, the initializer of a declaration, the right-hand side of an assignment, an argument, a field initializer, an element of an initializer list, and the expression after `=>` of a function or a `match` arm. For example, the branch `else {}` of a value `if` is an empty block, not an empty initializer list; it's written `else Type {}`. A `{` where only an expression can be written is never a block, because there are no block expressions. In an expression, a `[` whose matching `]` is followed by a type begins a lambda ([Lambdas and captures](functions.md#lambdas-and-captures)), and any other `[` begins an initializer list.

A head that is directly followed by a block ends at the `{` of the block. This applies to the head of an `if` written without parentheses and a declaration head ([`if`](statements.md#if), [Unwrapping declarations](statements.md#unwrapping-declarations)), the matched expression of a `match` ([`match`](statements.md#match)), the iterable of a `for ... in` loop and the range of an anonymous range loop ([Loops](statements.md#loops)), a pattern followed by a block arm body, and the condition of a declaration ([Conditional declarations](compile-time.md#conditional-declarations)). A `{` at the top level of such a head, outside of any brackets, never begins the initializer list of a value construction `Type {...}`, because the parser can't tell from the tokens whether `ready` in `if ready {` names a type. A value construction is written in parentheses there, as in `for auto x in (Bag {}) { ... }`. The matched expression of a `match`, a pattern and the condition of a declaration can never be a value construction anyway, because a value construction makes neither an integer nor a value of an enum with a tag ([Enums without a tag](types.md#enums-without-a-tag)), and a value whose type declares `op if` isn't a compile-time known condition ([Compile-time known expressions](compile-time.md#compile-time-known-expressions)).

```aoo
type Point { public i32 x; public i32 y; }

Point origin() => {x = 0, y = 0}; // OK
Point pick(bool left) => if (left) Point {x = -1, y = 0} else {}; // Error: `{}` is an empty block, which produces no value.
Point line(i32 n) {
    Point! p = {x = n, y = n}; // OK
    p = {x = 0, ... = p}; // OK
    return {}; // Error: The fields `x` and `y` have no default values.
}
```

### Expanding a value

`... = existingValue` in an initializer list or in a reassignment expands an existing value of the same type into the fields that aren't initialized otherwise.

A spread uses each field that it gives as the field access `existingValue.field` does, so moving and voiding apply field by field ([Moving and voiding](ownership.md#moving-and-voiding)): a field that is moved out is voided in `existingValue`, a field whose type has implicit `dup` is duplicated ([`dup`](ownership.md#dup)), and the fields that the spread doesn't give stay in `existingValue`. So a partially voided value can be expanded if none of the fields that it gives is voided.

In an initializer list, `...` followed by `=` always begins a spread, because `=` isn't a fold operator. Trivia between `...`, `=` and the source is optional, so `{...=p}` is the same as `{... = p}`. A spread introduces no expansion boundary. In `sink(...Point [0, ... = points])` each element of `points` supplies the remaining fields of one new point. In contrast, `Point [...coords]` uses a [list expansion](compile-time.md#list-expansion) to supply positional fields. Expand all such items before determining which fields the spread supplies. There is no fallback from a failed list expansion to a spread.

In the named syntax, as in `Type {field1 = value1, ... = existingValue, field2 = value2}`, `... = existingValue` can appear more than once and in any position among the field initializers. Each field is assigned by the first of these rules that applies:

1. If the field is initialized explicitly, without a spread, it's assigned the value provided.
2. Otherwise, if there's exactly one spread, the field is assigned the value of that field in the expanded value.
3. Otherwise, if there are several spreads, the field is assigned the value of that field in the last spread.
4. Otherwise, if the field has a default value, it's assigned the default value.
5. Otherwise, it's a compile error.

In the positional syntax, as in `Type [value1, ... = existingValue, value2]`, `... = existingValue` can appear at most once, in any position among the field initializers. The fields are assigned by these rules, where a repeat `value; count` counts as `count` initializers and `auto` as one:

1. The initializers before the spread are assigned to the first fields, in declaration order.
2. The initializers after the spread are assigned to the last fields, in declaration order. So in `Type [... = existingValue, 1, 2]`, `1` is for the second to last field and `2` for the last one.
3. Each field between them is assigned the value of that field in the expanded value.

If there are more initializers than fields, it's a compile error.

## Enum variant construction

An enum value is constructed with `EnumName:Variant(payload)`, or `EnumName:Variant` for a variant without a payload, for example `Result<Config, Error>:Ok(config)`. The payload is moved into the new value, so a named place must be written with the void marker, like `Result<Config, Error>:Err(~error)` ([Moving and voiding](ownership.md#moving-and-voiding)). As for an argument for a void contract parameter ([Void contracts](functions.md#void-contracts)), a named place whose type has implicit `dup` can be written without the marker, in which case it's duplicated, and a prvalue doesn't need the marker ([Places and prvalues](#places-and-prvalues)).

The payload has the payload type of the variant as its expected type ([Expected type](#expected-type)), so an initializer list in it can leave out its type name, and a numeric literal in it takes the payload type: `Person:Alice({age = 30})` is `Person:Alice(AliceData {age = 30})`, and in `Result<u8, Error>:Ok(1)`, `1` is a `u8`. This also holds for a variant name resolved through the expected type, as in `Person! a = Alice({age = 30});`, and for a variant handle, as in `(v)({age = 30})`.

A variant of a parametric enum can be constructed without the comptime arguments of the enum, as in `Maybe:Some(5u8)`. It's then deduced like a call of a member function without a receiver, with the payload as the argument ([Deducing the parameters of a type](compile-time.md#deducing-the-parameters-of-a-type)): the comptime arguments come from the payload and from the expected type, so `Maybe:Some(5u8)` is a `Maybe<u8>`, and `Maybe<u8> m = Maybe:None;` gets `T` from the declaration. Until they are known, the payload has no expected type, so `auto m = Maybe:Some(5);` is a compile error, because nothing gives `T` a type.

In generic code, a variant handle `v` constructs the variant it stands for with `(v)(payload)` or `(v)`, without an expected type ([Variant handles](reflection.md#variant-handles)).

When the expected type of the expression is an enum ([Expected type](#expected-type)), the enum name can be omitted: `Variant(payload)` or `Variant` resolves to the variant of the expected enum, including its comptime arguments. For example, in a function returning `Result<Config, Error>`, `return Ok(config);` is the same as `return Result<Config, Error>:Ok(config);`.

A bare name is resolved this way only if it names a variant of the expected enum. If the same name can also be resolved in the current scope, such as a local binding, a function or an imported name, it's a compile error asking for the full path. If the expected type isn't an enum, or the name isn't one of its variants, the name is resolved as usual.

In the body of a parametric declaration, the expected enum must be known without the comptime arguments of that declaration. If it depends on a comptime parameter which enum is expected, as where a `T` declared with `type T` is expected, a bare name is resolved as usual in every instantiation, even if `T` is an enum that has a variant with that name. So `value` in `T keep<type T>(~T value) => value;` is always the parameter. Only the enum itself must be known, not its comptime arguments: where a `Maybe<T>` is expected, `None` is `Maybe<T>:None`. Where `T` is known to be a certain enum, as in `if T == Light { T light = Light:Red; }`, the variant is written with its full path.

```aoo
enum Light { Red, Green }

void paint(Light light) {}
T pick<type T>(T a, T b) {...}
u8 Green() => 0;

void variants(Light current) {
    Light next = Light:Red; // OK
    paint(Red); // OK: The parameter's type is the expected type.
    pick(current, Red); // OK: `T` is `Light` from `current`, so `Red` is `Light:Red`.
    pick(Red, Red); // Error: Nothing gives `T` a type, so `Red` isn't declared.
    auto unknown = Red; // Error: There's no expected type. Write `Light:Red`.
    Light clash = Green; // Error: `Green` is both a variant of `Light` and a function. Write `Light:Green`.
}
```

## Ranges

A range is a value of a range type ([Range types](types.md#range-types)). It's created with these syntaxes, where `T` is the type of the bounds:

| Syntax | Type | Values |
|---|---|---|
| `start..end` | `T..T` | From `start` up to but not including `end` |
| `start..=end` | `T..=T` | From `start` to `end`, including `end` |

The forms `start..`, `..end`, `..=end` and `..` leave out a bound. They can only be written as the whole index of a slicing, where the value being sliced supplies the missing bound: a missing `start` is `0`, and a missing `end` is the end of the value ([Range bounds](#range-bounds)). Everywhere else, such as in a loop, a pattern or an initial value, nothing supplies it: the maximum value of a type isn't the end of anything that's counted, and `0` isn't the natural start of a signed type. So a range there has both bounds, and `for u8 i in 250u8.. {}` and `auto r = ..10;` are compile errors that suggest writing the bound, as in `250u8..=255` or `0..10`. A count without an end is written as a C-style loop ([Loops](statements.md#loops)). There's no `start..=` form, because a range without an end has nothing to include; writing it is a compile error suggesting `start..`.

The bounds must be primitive integers. If both bounds are present, they must have a common type, as for a binary built-in operator ([Built-in operators](#built-in-operators)). If `start` is greater than `end`, the range is empty.

When a range is used to slice a value, its bounds are converted as defined in [Range bounds](#range-bounds) and [Pointer arithmetic](types.md#pointer-arithmetic).

Inclusive ranges are accepted wherever `start..end` is: as an integer pattern in a `match` ([`match`](statements.md#match)), as in `0..=9 => ...;`, as the index of a slicing ([Indexing and slicing](#indexing-and-slicing)), as in `slice[1..=3]` or `slice[..=3]`, and in anonymous range loops and iterator-based loops ([Loops](statements.md#loops)), as in `for 0..=255 { ... }` or `for usize i in 0..=n { ... }`.

An inclusive range can reach the maximum value of its type, which `start..end` can't express. Iterating such a range ends after the maximum value without overflowing, so `for u8 i in 0..=255` runs 256 times.

Every range type has the built-in iteration operators `op in` and `op in!`, which produce the values of the range in increasing order ([Iteration](statements.md#iteration)).

## Assignment

An assignment is a simple assignment like `a = b` or a compound assignment like `a += b`. Its left-hand side must be a mutable place ([Mutability](ownership.md#mutability)), unless it's a simple assignment to a place that is voided as a whole. Such an assignment doesn't overwrite a value but initializes the place again, so it's valid for an immutable binding or field, as in `u8 n = 1; ~n; n = 2;` ([Mutability](ownership.md#mutability)). A partially voided place still holds values in its other fields, so assigning to it as a whole needs a mutable place.

A simple assignment moves the right-hand side into the left-hand side, which voids it if it's a named place ([Moving and voiding](ownership.md#moving-and-voiding)). If the type of the right-hand side has implicit `dup`, it's duplicated instead and isn't voided ([`dup`](ownership.md#dup)). Using a voided place afterwards is a compile error, and so is a discrepancy when control flow merges ([Merging control flow](ownership.md#merging-control-flow)). The left-hand side can be a voided place, which the assignment makes usable again.

A simple assignment `a = b` runs in these steps:

1. The place `a` is evaluated, including the indices and pointers in it.
2. `b` is evaluated.
3. The value that `a` holds at this point is destroyed ([Destruction](ownership.md#destruction)). If `a` is partially voided, its remaining fields are destroyed, and if it's voided, nothing is.
4. The value of `b` is written into `a`.

So `b` can still use the previous value, as in `counter = Counter {value = counter.value + 1};`, and in `file = open("b");`, the previous file is closed only after the new one has been opened. `b` can also move the previous value, as in `tree = Tree:join(~tree, other)`. Then nothing is destroyed in step 3, and the assignment initializes `a` again, so `a` doesn't need to be mutable. Whether `a` is voided is therefore decided after step 2.

A compound assignment `a op= b` evaluates the place `a` once, then evaluates `b`, computes `a op b` with the value held by that place ([Operator overloading](#operator-overloading)), and assigns the result to the same place, destroying the previous value like steps 3 and 4 above. It's like `a = a op b`, except that `a` isn't evaluated a second time: `x[next()] += 1` calls `next()` once, and when `x` has index operators, it calls only `op[]!`, once ([Index operators](#index-operators)). The assignment voids `a op b`, which is a prvalue, not `b`. Using a voided `a` in a compound assignment is a compile error, because `a op b` uses it.

If the left-hand side and the right-hand side of a simple assignment are the same variable, as in `x = x;`, the assignment does nothing, and the compiler emits a warning. This doesn't apply to a compound assignment, so `x += x;` doubles `x`.

An assignment produces `void`, so assignments can't be chained, as in `x = y = z`, and an assignment can't be used as a condition by mistake for a comparison.

The `=` in other syntax isn't an assignment, such as in a field declaration with a default value like `type T { Type field = defaultValue; }` ([Fields](types.md#fields)) or in an explicit discriminant like `Variant = value` ([Discriminants](types.md#discriminants)). The `:=` of a parameter default like `void func(Type param := defaultValue)` and of a named argument like `func(param := value)` isn't an assignment either, and doesn't itself copy or void its value ([Default values](functions.md#default-values), [Named arguments](functions.md#named-arguments)). A transfer `left := right` is a separate operation, which moves a value into or out of a place reached through a dereference without destroying anything ([Transfers](ownership.md#transfers)).

## Evaluation order

An expression evaluates its parts from left to right in the order they're written, and each part exactly once. This holds for every construct, including these:

1. The operands of a built-in operator ([Built-in operators](#built-in-operators)) and of an overloaded operator, whose left operand is evaluated before its right operand even when the right operand is the receiver ([Operator overloading](#operator-overloading)). `&&` and `||` keep their own rules for whether the right operand is evaluated at all.
2. A call evaluates the called closure value or function value if there is one, then the receiver of a member function that is called with `.` or `->`, then the arguments in the order they're written in the call, which differs from the order of the parameters when named arguments are used ([Named arguments](functions.md#named-arguments)), and then calls the function. In a call through a path, the receiver is one of the arguments and has no order of its own, so `Vec2:op-(left(), right())` evaluates `left()` first, even if it calls a right form, whose receiver is the second argument.
3. Indexing and slicing evaluate the indexed value before the index, and a range evaluates its start before its end ([Indexing and slicing](#indexing-and-slicing), [Ranges](#ranges)).
4. A value construction and an initializer list evaluate their values in the order they're written, not in the order of the fields, and the default values of the fields left out afterwards, in the order of the field declarations ([Value construction](#value-construction)).
5. A simple assignment `a = b` evaluates the place `a` before `b`, like a compound assignment ([Assignment](#assignment)). So in `x[next()] = make();`, `next()` is called before `make()`. A transfer `a := b` evaluates its sides in the same order ([Transfers](ownership.md#transfers)).

The prvalues created while a statement is evaluated that no construct takes ownership of are destroyed at the end of the statement, in the reverse order of their creation ([Places and prvalues](#places-and-prvalues), [Destruction](ownership.md#destruction)). If control leaves the statement before its end, the ones created so far are destroyed at that point.

Conditions and the heads of `if` and of loops are evaluated on their own, so the prvalues created in them don't live until the end of the whole statement:

1. The prvalues created while evaluating a condition ([Conditions](#conditions)) are destroyed as soon as the condition has been evaluated: for the condition of an `if` or of a loop, before a branch or the body runs, and each time a loop evaluates its condition. Each operand of `&&` and `||` and the operand of a logical `!` is a condition of its own, wherever the operator is written. So in `openFile() && isReady()`, the result of `openFile()` is destroyed before `isReady` is called. Nothing can refer to these prvalues afterwards, because a condition only produces a `bool`.
2. The prvalues created while evaluating a declaration head are destroyed after its name is bound, before the branch or the body runs ([Unwrapping declarations](statements.md#unwrapping-declarations)).
3. `init` and each evaluation of `post` of a C-style loop end like a statement ([Loops](statements.md#loops)).
4. The iterable of a loop is kept until the loop ends ([Places and prvalues](#places-and-prvalues)).

So in `if (isReady(makeBag())) { ... }`, the `Bag` is destroyed before the branch runs. In `if (auto first = makeBag().firstItem()) { ... }`, where `firstItem` returns a nullable pointer into the `Bag`, `first` dangles in the branch, which isn't checked ([Pointer safety](ownership.md#pointer-safety)). To keep the `Bag`, declare a variable for it before the `if`.