# Statements and control flow

This chapter defines declarations and blocks, and the statements that choose, repeat or leave code: `if`, `match`, loops, `break`, `continue`, `return` and unwrapping with `else`.

## Variable declarations

A variable is declared with `Type name = initialValue;`. The initial value is mandatory. Several variables of the same type can be declared together, as in `Type name1 = initialValue1, name2 = initialValue2;`. `Type` applies to every variable with all of its attributes, so in `u8* a = p, b = q;`, both `a` and `b` are `u8*`. The variables are declared one after another. Each name is visible from the end of its own initializer, so `u8 a = 1, b = a;` is valid and `u8 b = a, a = 1;` isn't, and the variables are destroyed in the reverse order, like those of separate declarations ([Destruction](ownership.md#destruction)). `Type!` declares mutable variables ([Mutability](ownership.md#mutability)), and a declaration initialized with a value construction can be shortened to `Type name {...};` or `Type name [...];` ([Value construction](expressions.md#value-construction)).

`Type` can be `auto`, which stands for the type of the initial value, as in `auto copy = count;`. It always stands for the complete type, so only the `!` of a mutable variable can follow it, as in `auto! total = count;`. A type made from `auto`, such as `auto*`, `auto?`, `auto[]` or `auto~>void`, is a compile error: write `auto` alone or the complete type. This holds everywhere that a type can be written `auto`, such as in the declaration of a loop variable ([Loops](#loops)), in an unwrapping declaration ([Unwrapping declarations](#unwrapping-declarations)) and as the target type of `as` ([`as`](expressions.md#as)). Where nothing gives the type, as for a parameter, a field, a return type or the original type of an alias, `auto` is a compile error. The `auto` in `u8[auto] name = other;` stands for a length, not for a type, and is allowed ([Arrays](types.md#arrays)).

A variable can also be declared with a transfer, as in `Type name := *p;`, which moves the value out of a pointee and leaves the pointee holding no value ([Transfers](ownership.md#transfers)). The initializer must be a place reached through a dereference.

A variable declared at the top level of a file is a global variable ([Global variables](program.md#global-variables)).

## Destructuring

A destructuring declaration unpacks a value of a compound type, or an array, into separate variables.

Positional destructuring is written `auto [name1, name2, ...] = expr;`, where `expr` evaluates to a compound type with as many fields as there are names. The names correspond to the fields in their declaration order ([Compound types](types.md#compound-types)), where each element of a field pack is a field of its own, so `auto [a, b] = pair;` destructures a `Tuple<u8, u16>` ([Field packs](types.md#field-packs)). `expr` can also be an array `T[N]` with `N` names, which correspond to its elements in index order, as in `auto [x, y, z] = position;` for a `f32[3]` ([Arrays](types.md#arrays)). Trivia before the `[` is optional, so `auto[x, y, z] = position;` is the same declaration. A slice can't be destructured, because its length isn't part of its type ([Slices](types.md#slices)).

In positional destructuring, `void` can be written in place of a name, as in `auto [name, void] = pair;`, to skip the field or element at that position. It binds nothing, and the field isn't moved out or duplicated: a named place keeps it, and in a prvalue it's destroyed with the rest of the value at the end of the statement. `void` can be written at several positions, because it declares no name. Writing `void` at every position is a compile error, because nothing would be unpacked.

Named destructuring is written `auto {field1, field2, ...} = expr;`, where each name is the name of a field of the type of `expr`, and declares a variable with the name of that field. A field is bound to another name with `name = field`, as in `auto {o = owner, count} = account;`, which declares `o` from the field `owner` and `count` from the field `count`. The right-hand side of `=` is always a field name, not an expression, and the left-hand side is the new variable, as in `auto name = expr.field;`. A field can be named only once in a destructuring, because it would otherwise be moved out twice. `void` can't be written in named destructuring, because a field that isn't wanted is simply left out. A field pack can't be named either, because a pack isn't a single value ([Field packs](types.md#field-packs)).

Destructuring reads fields like `expr.field`, so it follows their visibility ([Visibility](types.md#visibility)). Named destructuring can only name fields that are visible where it's written. Positional destructuring depends on every field and its position, so outside the type body, it's a compile error for a type with a private field, even if `void` skips that field, because adding or reordering private fields would otherwise change what the code outside the type binds.

Each variable is initialized from its field as by `auto name = expr.field;`, or from its element as by `auto name = expr[i];` ([Moving and voiding](ownership.md#moving-and-voiding)). So when `expr` is a named place, a field is moved out of it and voided in it, unless the type of the field has implicit `dup`, in which case it's duplicated ([`dup`](ownership.md#dup)), and no `~` is written, as for any other initialization with `=`. Named destructuring that leaves out some fields voids only the fields it names, so `expr` becomes partially voided. A prvalue is voided as a whole, and the fields that aren't named are destroyed at the end of the statement ([Destruction](ownership.md#destruction)).

The fields of a type that has a destructor can't be moved out by other code ([Taking apart a type with a destructor](ownership.md#taking-apart-a-type-with-a-destructor)), so destructuring a value of such a type is a compile error, unless every field it names has implicit `dup`. The type's own functions with a `~self` receiver can destructure `self`.

The variables are mutable if the declaration is written with `auto!`, as in `auto! [x, y] = point;`, and immutable otherwise. A variable that needs a different mutability is declared as another variable with the one it needs, as in `u64! total = count;`, because a name can't be declared again where it's visible ([Mutability](ownership.md#mutability), [Scopes](program.md#scopes)).

```aoo
type Pair {
public:
    String name;
    u64 count;
}

void positional(~Pair pair) {
    auto [name, count] = pair; // OK: `pair.name` is moved out, and `pair.count` is duplicated.
    u64 again = pair.count; // OK
    String other = pair.name; // Error: `pair.name` is voided.
}

void named(~Pair pair) {
    auto! {count} = pair; // OK: `count` is duplicated, so `pair` isn't voided.
    count += 1; // OK
    auto {name} = pair; // OK: `pair` is now partially voided.
    String other = pair.name; // Error: `pair.name` is voided.
}
```

## Blocks

A `;` alone isn't a statement, so `if (ready);` and `f();;` are compile errors.

An expression followed by `;` is a statement, and its value is discarded. If the expression is only a place ([Places and prvalues](expressions.md#places-and-prvalues)), like `text;`, `p->count;` or `(items[i]);`, it's a compile error, because the statement would do nothing. The error suggests `~text;`, in case the value was meant to be destroyed ([Moving and voiding](ownership.md#moving-and-voiding)). The same applies wherever else the value of an expression is discarded: after `=>` in an arm of a statement match ([Arm bodies](#arm-bodies)), and in `init` and `post` of a C-style loop ([Loops](#loops)).

A pattern written after `...` and followed by `;`, as in `...log(args);`, is an expansion statement, which runs the pattern once for each element of a parameter pack ([Expansion statements](compile-time.md#expansion-statements)). A fold such as `...&&(check(args))` is an expression instead, so `...&&(check(args));` is an ordinary expression statement ([Folds](compile-time.md#folds)).

A block `{ statements }` is a sequence of statements in a scope of its own, which can access the variables of the enclosing scopes. A block can be written as the body of a function, a lambda, a loop or a `match` arm, as a branch of an `if`, as the handler of `expr else` ([Unwrapping with `else`](#unwrapping-with-else)), and as a statement. A block isn't an expression and has no value, so a `{` where only an expression can be written begins an initializer list ([Initializer lists without a type name](expressions.md#initializer-lists-without-a-type-name)).

## `if`

An `if` runs its first branch if its condition is true, and its `else` branch otherwise, if there is one. The condition is a condition ([Conditions](expressions.md#conditions)), or a declaration ([Unwrapping declarations](#unwrapping-declarations)). An `if` is written in one of these forms:

1. `if condition { statements }`, with the condition written without parentheses and a block as the branch.
2. `if (condition) { statements }`, with the condition written in parentheses and a block as the branch.
3. `if (condition) statement`, with the condition written in parentheses and a single statement without braces as the branch.

`if condition statement`, with neither parentheses nor braces, isn't allowed. When `if` is immediately followed by `(`, the matching `)` ends the condition. So a condition that begins with a parenthesized expression and continues after it, like `(a + b) * c > d`, has to be wrapped in another pair of parentheses: `if ((a + b) * c > d) { ... }`.

The `else` branch is written either as a block, `else { statements }`, or as a single statement without braces, `else statement`. `else if ...` is the second form, whose statement is another `if`. An `else` belongs to the nearest preceding `if` that doesn't have one yet, so in `if (a) if (b) f(); else g();` it belongs to `if (b)`. A statement with an `expr else handler` outside of all brackets can't be a branch without braces ([Unwrapping with `else`](#unwrapping-with-else)).

A single statement without braces, as a branch of an `if` or as the body of a loop, is in a scope of its own, as it would be in a block. It can't be a declaration, which includes a destructuring and a type or trait alias, because the declared name could never be used: the scope ends right after it. So `if (ready) u8 x = 1;` is a compile error.

An `if` that stands alone as a statement is a statement `if`. An `if` directly after the `=` of a type alias selects a type and follows its own rules ([Selecting the type of an alias](types.md#selecting-the-type-of-an-alias)). Every other `if` is a value `if`, whose result is used, for example, as an initializer, an argument, an operand or a function's expression body, like a value match ([`match`](#match)). A value `if` must have an `else` branch, and each of its branches produces a value:

1. A branch without braces is an expression, and its value is the result, as in `if (a > b) a else b`. `return`, `break` and `continue` are statements, so they can't be such a branch; write `else { return; }` instead.
2. A branch with braces is a block that produces its value with `break value;` ([`break` and `continue`](#break-and-continue)). Every path through it must produce a value or leave the `if`.

Whether a branch is a block, or a single statement or expression, is decided only by whether it's written with braces. Both kinds can be mixed in one `if`, as in `if (ready) cached else { refresh(); break load(); }`.

Only the chosen branch is evaluated. If the `if` has an expected type ([Expected type](expressions.md#expected-type)), the value of each branch must have that type or be implicitly convertible to it ([Implicit conversions](expressions.md#implicit-conversions)). Otherwise, the type of the `if` is the type of one of its branches, to which the values of all the other branches must be implicitly convertible. The compiler never chooses a type that no branch has. So for a `u8!*? a` and a `u8* b`, `auto p = if (ready) a else b;` is a compile error, although both would convert to `u8*?`, and `u8*? p = if (ready) a else b;` is valid. A branch that leaves the `if` on every path, with `return`, with a `break` or `continue` targeting something outside of the `if`, or with a call returning `^`, has type `^` ([NoReturn type](types.md#noreturn-type)) and doesn't take part in this choice. Value matches use the same rules for their arms ([`match`](#match)).

A value `if` has the lowest precedence of the value expressions except unwrapping with `else` and assignment ([Operator precedence](expressions.md#operator-precedence)). Its `else` branch extends as far to the right as possible, so `if (c) a else b + 1` is `if (c) a else (b + 1)`, and `if (c) a else if (d) b else e` is a chain. An `else` inside a branch of a value `if` always belongs to an `if`, because `expr else handler` has a lower precedence and needs parentheses there, as in `if (c) (lookup(1) else 0) else 1` ([Unwrapping with `else`](#unwrapping-with-else)).

An `if` can be labeled like a loop, as in `'name: if (c) { ... }`, so that `break 'name value;` targets a labeled value `if`, and `break 'name;` ends a branch of a labeled statement `if` early ([`break` and `continue`](#break-and-continue)).

An `if` whose condition is compile-time known is resolved at compile time ([Compile-time `if`](compile-time.md#compile-time-if)).

```aoo
u8 larger(u8 a, u8 b) => if (a > b) a else b;

u8 parse(u8[] text) {
    u8 digit = if (text.len() == 0) 0 else {
        u8 c = text[0];
        break c - '0';
    };
    if (digit > 9) return 0;
    if digit == 0 {
        return 1;
    }
    else return digit;
}
```

### Unwrapping declarations

The head of an `if` can be a declaration `Type name = expr` instead of a condition, written in any of the forms of an `if`, as in `if (auto node = parent) { ... }` or `if auto node = parent { ... }`. It unwraps `expr` like `expr else handler` ([Unwrapping with `else`](#unwrapping-with-else)), so `expr` must be a nullable pointer, a nullable closure value ([Nullable closure types](types.md#nullable-closure-types)) or a value of an enum with an `else:` section ([Failure variants](types.md#failure-variants)):

1. If `expr` isn't null, or holds the success variant, `name` is bound to the non-nullable pointer or closure value, or to the payload of the success variant, and the first branch runs. `name` is visible only in the first branch.
2. Otherwise the `else` branch runs, if there is one.

The declaration follows the rules of variable declarations ([Variable declarations](#variable-declarations)). `Type` is the type of the success payload, a type that it converts to implicitly ([Conversions](expressions.md#conversions)), or `auto`, which stands for the type of the success payload, and `Type!` declares a mutable binding. If the success variant has no payload, there's nothing to bind, so the declaration is a compile error; use `match` ([`match`](#match)) or `expr else handler` instead.

The declaration consumes `expr` like `expr else handler`. The success payload is moved into `name`, the other prvalues created while evaluating `expr` are destroyed before the branch runs ([Evaluation order](expressions.md#evaluation-order)), and the failed value is destroyed before the `else` branch runs, or before the `if` ends if it has no `else` branch. A named place is written without `~` and is voided whichever branch runs ([Moving and voiding](ownership.md#moving-and-voiding)), unless its type has implicit `dup`, as every nullable pointer type does, in which case it's duplicated ([`dup`](ownership.md#dup)). To use the payload of a failure variant, use `match` instead.

A declaration head is neither a condition ([Conditions](expressions.md#conditions)) nor an expression. It has no value and can only be the whole head of an `if` or of a condition loop ([Loops](#loops)), so `if (!(auto node = parent))`, `if ((auto node = parent) && ready)` and a declaration as the condition of a C-style `for` loop are compile errors. Its initializer can't be `expr else handler`. A head is a declaration if it begins with a complete type expression followed by a declaration name, and a condition otherwise ([Grouping and disambiguation](types.md#grouping-and-disambiguation)).

A declaration head whose initializer is neither a nullable pointer, a nullable closure value nor a value of an enum with an `else:` section, such as `if (u8 count = next())`, is a compile error. This includes types that declare `op if` ([Condition operator](expressions.md#condition-operator)): a condition only tests a value, while a declaration head unwraps one.

```aoo
enum Lookup<type T> {
    Found(T),
else:
    Missing,
    Expired(u64),
}

u64 countOf(Node*? node) => if (auto found = node) found->count else 0;

void refresh(Cache! cache, u8[] key) {
    if (auto entry = cache.find(key)) {
        use(entry); // `entry` owns the payload of `Found`.
    }
    else {
        reload(key); // The failed `Lookup` has already been destroyed.
    }
}
```

## `match`

A `match` runs the first of its arms whose pattern matches the value of an expression:

```aoo
match expr {
    Pattern1 => expression;
    Pattern2(payload) {
        // Arm 2 body
    }
    else {
        // Arm 3 body
    }
};
```

`expr` is the matched expression, which must evaluate to an enum value or an integer. An enum without a tag can't be matched, because its value doesn't record its variant ([Enums without a tag](types.md#enums-without-a-tag)). Its value doesn't have to be known at compile time. If it is, the `match` is resolved at compile time, and only the body of the arm that runs is type-checked ([Compile-time `match`](compile-time.md#compile-time-match)). A `match` is always an expression, so a `match` written as a statement ends with `;` after its closing `}`.

### Patterns

If `expr` is an enum value, its tag is matched, and every pattern must be a variant of its enum. Plain integers and variants of other enums can't be patterns. A variant name written without its enum is only looked up among the variants of that enum, so unlike in an expression ([Enum variant construction](expressions.md#enum-variant-construction)), it can be the same as a visible name: `Integer(n)` matches the variant `Integer` even if the file imports a trait `Integer`.

If `expr` is an integer, every pattern must be a plain integer, a range `start..end` or a range `start..=end` ([Ranges](expressions.md#ranges)). Every pattern must be a compile-time known expression ([Compile-time known expressions](compile-time.md#compile-time-known-expressions)), so a plain integer must be compile-time known, and both ends of a range must be. Exhaustiveness is checked from these values at compile time. For example, `0..limit` is a valid pattern if `limit` is an immutable binding initialized with a literal, and a compile error if `limit` is a runtime parameter. A pattern `start..end` matches the values in the range, including its start and excluding its end, so `0..10` matches the values from `0` to `9`. A pattern `start..=end` also matches its end, so `0..=9` matches the same values.

An `else` arm matches every value not matched by the previous arms. It must be the last arm and can't have a payload. Every `match` must be exhaustive: its arms must cover every possible value of `expr`. Use `else {}` to ignore the remaining values explicitly.

A `match` whose only arm is `else` is a compile error, because that arm always runs and the `match` adds nothing to its body. Write the body without the `match`, after the matched expression as a statement of its own if it has effects, and after the body write `~value;` for a consuming `match ~value` ([Moving and voiding](ownership.md#moving-and-voiding)). The `match` handler of `expr else` follows the same rule and is written as a block handler instead ([Unwrapping with `else`](#unwrapping-with-else)).

The arms are tried in order, and the first arm that matches runs, so patterns of different arms can overlap, as in `0..10` followed by `5..=20`. An arm, or an alternative of an arm combined with `|`, that can never match because the previous arms already match all of its values is a compile error, because it's dead code that the compiler detects from the patterns alone. This includes a variant that an earlier arm already names, an integer or a range that earlier patterns cover completely, and an `else` arm after arms that are already exhaustive. A pattern that depends on comptime parameters, such as a variant handle `(v)` or a range whose ends are comptime parameters, is exempt, because generic code can't avoid such an overlap in some instantiations, and so are the patterns that an exempt pattern covers.

An integer pattern has the type of `expr` as its expected type ([Expected type](expressions.md#expected-type)), so a numeric literal without a type suffix in it takes that type, and a value outside the range of that type is a compile error.

A single arm can match several variants by combining them with `|`. The token is the bitwise-or `|`, not the logical `||`. Integer patterns are combined in the same way, as in `0 | 5..=9 => ...;`, so a `|` at the top level of a pattern always separates alternatives, and a bitwise or in an integer pattern is written in parentheses, as in `(FLAG_A | FLAG_B) => ...;`. All the alternatives route to the same arm body, and there's no implicit fall-through. If one alternative binds a payload, every alternative must bind the same names, a name must bind payloads of the same type in every alternative, and the arm body uses these bindings whichever alternative matched.

A variant can be written with the path of its enum, as in `Shape:Circle(r)`, which must be a variant of the type of the matched expression.

In generic code, a variant handle `v` can be written as the pattern `(v)` or `(v)(name)`, which matches the variant that `v` stands for ([Variant handles](reflection.md#variant-handles)).

### Arm bodies

An arm body is either a block `{ ... }` or `=> expression;`, which is a block containing only that expression. An arm body is a scope of its own that can access all the local variables in the scope of the `match` ([Blocks](#blocks)).

A `match` that stands alone as an expression statement, like `match expr { ... };`, is a statement match. A `match` directly after the `=` of a type alias selects a type and follows its own rules ([Selecting the type of an alias](types.md#selecting-the-type-of-an-alias)). Every other `match` is a value match, whose result is used, for example, as an initializer, an argument, or a function's expression body. The two kinds differ only in how an arm produces a value:

1. In a value match, an arm produces its value with `break value;`, and `=> expression;` is short for `{ break expression; }`. Every path through an arm must produce a value or leave the `match`. The type of the match and the conversions of the arm values follow the same rules as for the branches of a value `if` ([`if`](#if)).
2. In a statement match, arms don't produce values. An arm ends at the end of its block, and the value of `=> expression;` is discarded.

`return` always returns from the enclosing function ([`return`](#return)), including inside a value match. `break;` and `continue;` without a value always target the nearest enclosing loop, and `break value;` always targets the nearest enclosing value match or value `if` ([`break` and `continue`](#break-and-continue)). A `match` can be labeled like a loop, as in `'name: match expr { ... }`, so that `break 'name;` or `break 'name value;` targets it. For example, `break 'name;` ends an arm of a labeled statement match early.

An arm that leaves the `match` on every path, with `return` or with a `break` or `continue` targeting something outside of the `match`, has type `^` ([NoReturn type](types.md#noreturn-type)). When control leaves a value match this way, the rest of the enclosing expression isn't evaluated. Prvalues that were already created are destroyed ([Evaluation order](expressions.md#evaluation-order)), and so are the initialized fields of a value construction that isn't complete ([Value construction](expressions.md#value-construction)). Calls that weren't made don't apply their void contracts ([Void contracts](functions.md#void-contracts)). `=> expression;` can't be used for `return`, `break` or `continue`, because they're statements. Write `Pattern { break; }` instead.

### Payload bindings

If a pattern has a payload, it's bound with the syntax `Pattern(name)`. A binding has no written type; its type is the payload type of the variant. How the bindings bind their payloads is decided only by how the matched expression is written, and it applies to every binding of the `match`:

1. `match value { ... }`: each binding is an immutable view of the payload, like a view parameter ([View parameters](functions.md#view-parameters)).
2. `match value! { ... }`: each binding is a mutable view of the payload. `value!` grants mutable access like an argument for a mutable view parameter, so `value` must be a mutable place ([Mutability](ownership.md#mutability)).

In both cases, a binding can be used in its arm only until the arm changes `value`, as defined in [Access overlap](ownership.md#access-overlap). Its address can be taken, as in `&name` or `&name!`, which gives the address of the payload inside `value` ([Methods and receivers](functions.md#methods-and-receivers)).

3. `match ~value { ... }`: each binding owns the payload, like a void contract parameter ([Void contracts](functions.md#void-contracts)). `value` must be a named place that can be voided, written with the void marker ([Moving and voiding](ownership.md#moving-and-voiding)). This is a consuming `match`.
4. `match readFile(path) { ... }`: a prvalue is owned by the `match` and can't be written with the void marker, so each binding owns the payload as in rule 3 ([Places and prvalues](expressions.md#places-and-prvalues)). This is also a consuming `match`.

A consuming `match ~value` voids the whole of `value` whichever arm runs: an arm with a binding moves the payload into it, and in the other arms the payload is destroyed at the end of the `match`. The tag has nothing to destroy and can't be voided on its own, so binding the payload voids the whole enum value, and an enum value is never partially voided. If the enum declares a destructor, a consuming `match` on a value of it can't bind a payload, except for `match ~self` in the enum's own functions ([Taking apart a type with a destructor](ownership.md#taking-apart-a-type-with-a-destructor)). Without a binding, the value is destroyed as a whole at the end of the `match`, which runs the destructor, unless the `match` is in the destructor block itself.

The bindings of a consuming `match` are immutable. `!` can't be written after the matched expression of a consuming `match`, as in `match ~value! { ... }` or `match readFile(path)! { ... }`, because nothing is left to grant mutable access to. To modify an owned payload, move it into a mutable binding, as in `Text(text) { String! edited = text; ... }` ([Mutability](ownership.md#mutability)).

If a variant has no payload, its pattern must not be followed by parentheses. A pattern with a payload can be written without parentheses when the arm doesn't use the payload, and then no binding is created. `void` can be written in place of the name with the same meaning, as in `Ok(void)`, like in destructuring ([Destructuring](#destructuring)). Writing `!` after the matched expression when no arm creates a binding is a compile error.

```aoo
enum Token { Number(u8), Skip, End }

u8 sum(Token[] tokens) {
    u8! total = 0;
    for auto token in tokens {
        u8 n = match token {
            Number(value) => value; // `value` is an immutable view of the payload.
            Skip { continue; } // Targets the `for` loop.
            End { break; } // Targets the `for` loop.
        };
        total += n;
    }
    return total;
}
```

## Loops

A loop is written with `for` in one of these forms:

1. A C-style loop, `for init; condition; post { body }`. `init` is a variable declaration ([Variable declarations](#variable-declarations)) or an expression, which runs once before the loop. `condition` is a condition ([Conditions](expressions.md#conditions)) that is evaluated before every iteration, and the loop ends when it's false. `post` is an expression, which runs after every iteration. `init` and `post` can be left out, as in `for ; i < n; { body }`.
2. An iterator-based loop, `for Type item in iterable { body }`, which runs the body once for each item produced by the iterator that `in iterable` gives ([Iteration](#iteration)). `in iterable` is the same `in` expression as anywhere else. The loop also holds `iterable` while it runs, keeps the prvalues created while evaluating it until it ends ([Places and prvalues](expressions.md#places-and-prvalues)), and binds each item to `item`. Written `for void in iterable { body }`, it runs the body once for each item without binding it.
3. A condition loop, `for condition { body }`, which evaluates the condition before every iteration and ends when it's false. It's the same as the C-style loop `for ; condition; { body }`. Its head can instead be a declaration, as in `for auto job = queue.pop() { body }`, which is evaluated before every iteration like the declaration head of an `if` ([Unwrapping declarations](#unwrapping-declarations)): if it unwraps a value, the value is bound for that iteration, and otherwise the loop ends.
4. An anonymous range loop, `for start..end { body }`, or `for start..=end { body }` for a range that includes its end, in which `start` and `end` are integer expressions ([Ranges](expressions.md#ranges)). To access the loop counter, use `for Type i in start..end { body }` instead. The counter of an anonymous range loop can't be observed, so if neither bound has a type, as in `for 0..10 { body }`, the implementation chooses an integer type that can hold every value of the range.
5. An infinite loop, `for { body }`. It's a condition loop without a condition, the same as `for true { body }`, and is useful when the condition to end the loop isn't known at the start of an iteration.

A pair of parentheses can be written around the head of every form except the infinite loop, as in `for (u8! i = 0; i < n; i++)`, `for (auto item in items)`, `for (ready)` and `for (0..n)`, and then the body can be a single statement without braces. Otherwise the body must be a block. As for an `if`, when `for` is immediately followed by `(`, the matching `)` ends the head ([`if`](#if)), so a head that begins with a parenthesized expression and continues after it is wrapped in another pair of parentheses. A head without parentheses ends at the first `{` that can begin the body, so a value construction in it, as in `for Point! p = Point {x = 0}; p.x < 10; p.x++`, needs the parenthesized form ([Value construction](expressions.md#value-construction)).

The form is decided by the shape of the head, never by types:

1. A head whose first part, which can be empty, is followed by `;` is a C-style loop.
2. A head that begins with a complete type expression followed by a declaration name and `in`, or with `void in`, is an iterator-based loop. A head that begins with a complete type expression followed by a declaration name and `=` is the declaration head of a condition loop ([Grouping and disambiguation](types.md#grouping-and-disambiguation)).
3. A range expression with both bounds is an anonymous range loop ([Ranges](expressions.md#ranges)).
4. Any other expression is the condition of a condition loop.

A binary `in` at the top level of a head always separates the loop variable from the iterable, and never forms a trait query ([Trait queries](traits.md#trait-queries)). So `for item in items { body }` is an iterator-based loop that leaves out the type of its loop variable, which is a compile error, and a trait query in the condition of a condition loop is written in grouping parentheses, as in `for ready && (Clone in T) { body }`.

In a condition loop with a declaration head, the declaration consumes its initializer anew for each iteration ([Unwrapping declarations](#unwrapping-declarations)). The bound name is visible only in the body and is destroyed at the end of each iteration unless the body has moved it. A named place used as the initializer is voided by each evaluation, unless its type has implicit `dup`, so the body must give it a new value before the next iteration. `continue` evaluates the declaration again, and `break` leaves the loop.

In an iterator-based loop, `item` is the loop variable, and `Type` is its type. It can be `auto`, but it can't be omitted. What the loop variable is depends only on whether `iterable` is an iterator ([Iteration](#iteration)):

1. If `iterable` is an iterator, the loop variable is a variable that owns the value that the iterator produced, like one declared in the body with that value as its initial value ([Variable declarations](#variable-declarations)). `auto! item` declares a mutable variable, which needs no mutable access to anything else. The value is destroyed at the end of the iteration unless the body has moved it.
2. Otherwise, the loop variable is a view of an item of `iterable`, never its owner ([View parameters](functions.md#view-parameters)). `for auto item in iterable` declares an immutable view, and `for auto! item in iterable! { body }` declares a mutable view, which needs an iteration operator that produces pointers with a mutable pointee. For most iterables, that means granting mutable access to the iterable: a place must be mutable and written with `!` ([Mutability](ownership.md#mutability)), and a prvalue grants it implicitly ([Places and prvalues](expressions.md#places-and-prvalues)). The address of the loop variable can be taken, as in `&item`, which gives the pointer that the iterator produced ([Methods and receivers](functions.md#methods-and-receivers)). To keep an item beyond its iteration, copy it with `dup`, because the loop never takes items out of such an iterable.

The loop variable can't be declared with `~` ([Void contracts](functions.md#void-contracts)), and the iterable can't be written with `~` ([Moving and voiding](ownership.md#moving-and-voiding)).

`for void in iterable { body }` has no loop variable, like `void` in place of a name in destructuring ([Destructuring](#destructuring)). If `iterable` is an iterator, each value it produces is destroyed at the end of its iteration, and an iterator whose yield type is `void` can be iterated this way. Otherwise the loop calls the iteration operator as it would for an immutable loop variable ([Iteration](#iteration)). `void` is written without `!` or `~` here, because nothing is bound.

While the loop runs, the iterable is held by the loop like an argument of a call, so the body can't access it in a conflicting way ([Access overlap](ownership.md#access-overlap)). The iterator itself isn't accessible in the loop body. A value pack of runtime parameters can also be iterated this way, which is unrolled at compile time ([Iterating a pack](compile-time.md#iterating-a-pack)).

If `iterable` is a range expression and the loop variable is declared with an explicit type, that type is the expected type of the bounds of the range ([Expected type](expressions.md#expected-type)), so `for usize i in 0..10 { body }` is valid, while `for auto i in 0..10 { body }` is a compile error, because nothing gives `0` and `10` a type ([Types of numeric literals](lexical.md#types-of-numeric-literals)).

### Iteration

`in iterable` is a prefix expression that gives an iterator ([Iterator types](types.md#iterator-types)) for `iterable`, and an iterator-based loop resumes the iterator that it gives. Outside of a loop, it's an ordinary value expression, as in `auto it = in bag;`, so an iterator can be taken from an iterable and resumed by hand ([Iterator values](types.md#iterator-values)). A prefix `in` has no left operand, which tells it apart from the `in` of a trait query, such as `Clone in T` ([Trait queries](traits.md#trait-queries)), as with prefix and binary `-`. Its operand is a whole range expression ([Operator precedence](expressions.md#operator-precedence)), as in `auto it = in 0..n;`.

If `iterable` is an iterator, `in iterable` gives that iterator itself. In a loop, a prvalue is used directly, and a place is used through a view of it, so an iterator can be consumed in several parts, each continuing where the previous one stopped. Outside of a loop, `in iterable` on an iterator is the same as `iterable`, so a named place is moved. Otherwise, the type of `iterable` must declare an iteration operator, and `in iterable` gives the iterator that the operator returns:

```aoo
T*~>R op in(self)
T!*~>R op in!(self!)
```

The yield type of `op in` must be a non-nullable pointer, and the yield type of `op in!` must be a non-nullable pointer with a mutable pointee, because a loop binds its variable as a view of what the pointer points to. If a type declares both, their pointee types must be the same apart from that `!`. Their return types can be any types. A type declares them with exactly these receivers, so `op in(~self)` is a compile error. Making a type iterable is a language feature, so it's done with these operators rather than with member functions of special names ([Design principles](introduction.md#design-principles)).

`op in!` is called if `iterable` is a place written with `!`, as in `in items!`. A use that calls an operator the type doesn't declare this way is a compile error. If `iterable` is a prvalue and mutable access is needed, which is the case for a loop with a mutable loop variable over it and for an `in` expression whose expected type is the return type of `op in!` ([Expected type](expressions.md#expected-type)), `op in!` is called if the type declares it, and `op in` otherwise. `op in` is called in every other case. So whether the items can be changed depends on the yield type of the operator that is called: `for auto! x in s { body }` and `for auto! x in getSlice() { body }` are both valid for slices of type `u32![]`, while a mutable loop variable over a prvalue whose type declares only an `op in` that yields `u32*` is a compile error. `op in!` has a `self!` receiver, so the call grants mutable access to `iterable` ([Access overlap](ownership.md#access-overlap)).

An array `T[N]` has built-in iteration operators: `op in` returns a `T*~>void`, and `op in!` returns a `T!*~>void`. A slice `T[]` has a built-in `op in` that returns a `T*~>void`, and a slice `T![]` has one that returns a `T!*~>void`, because the mutability of its elements doesn't depend on the slice ([Slices](types.md#slices)). Range types have both built-in operators, and for bounds of type `T`, they return the same types as those of an array ([Range types](types.md#range-types)). So the iterator of every built-in operator finishes with `void`. The built-in operators of arrays have `self` and `self!` receivers, while those of slices and ranges take their receiver as `~self`. Slices and ranges have implicit `dup` ([`dup`](ownership.md#dup)), so the iterator owns a copy of the slice or the range, and nothing is voided. A value pack of runtime parameters isn't iterated through an iterator, but unrolled at compile time ([Iterating a pack](compile-time.md#iterating-a-pack)), and it can't be the operand of an `in` expression outside of a loop.

If `iterable` is an iterator, the loop `for Type item in iterable { body }` runs like this loop, in which a prvalue `iterable` is evaluated only once, before the loop:

```aoo
for {
    if (Type item = iterable()) {
        body
    }
    else break;
}
```

So the loop variable is exactly what the iterator produces: a `u32` for a `u32~>void`, an owned `String` for a `String~>void`, and the pointer itself for a `u32*~>void`, whose pointee is written `*item`. As in any unwrapping declaration, `Type` is the yield type, a type that it converts to implicitly, or `auto`. An iterator whose yield type is always `void` ([`void` through comptime parameters](types.md#void-through-comptime-parameters)) has nothing to bind, so a loop variable over it is a compile error, and the loop is written `for void in iterable` instead ([Loops](#loops)). This doesn't apply when the yield type only becomes `void` through a comptime parameter of the code that contains the loop, as `T` in a `T~>void`: the loop variable is then a variable of type `void` that holds nothing. The rule is the same for pointers and other yield types, so generic code can loop over a `T~>void` without knowing what `T` is.

If `iterable` isn't an iterator, the loop runs like this block, in which `items` stands for a binding that the body can't name:

```aoo
{
    auto items = in iterable;
    for {
        if (auto p = items()) {
            // `item` is bound as a view of `*p`.
            body
        }
        else break;
    }
}
```

The iteration operator produces the address of each item rather than the item itself, and the loop variable is bound as a view of the pointee, so it's checked like any other view even though the iterator works with unchecked pointers ([Pointer safety](ownership.md#pointer-safety)). Only this one pointer is dereferenced, so the items of a `u32*[4]` are `u32*`. `Type` must be the pointee type, apart from mutability, or `auto`, and a mutable loop variable needs a yield type with a mutable pointee.

The two forms differ for an iterator taken from an iterable: in `for auto n in bag`, `n` is a view of an item, while in `for auto p in it` after `auto it = in bag;`, `p` is the pointer that `it` produces.

In both cases, the loop resumes the iterator directly, without producing the `std:iterator:Step` that the calls above give, so it doesn't depend on the standard library ([Standard library](program.md#standard-library)). The loop ends when the iterator finishes, and the value it finishes with is discarded. If the iterator has already finished before the loop, the body runs zero times, although the calls above would panic ([Iterator values](types.md#iterator-values)): a loop only needs to know that there's no next item. So after a loop that ends with `break` or by reaching the end, another loop over the same iterator runs for whatever is left. An iterator whose return type is `^` never finishes, so only `break`, `return` or a diverging expression leaves the loop. `break` leaves the loop and `continue` resumes the iterator, and an iterator owned by the loop is destroyed when the loop ends ([Destroying an iterator](functions.md#destroying-an-iterator)).

An iteration operator that computes its items instead of reading them from storage, such as that of a range ([Ranges](expressions.md#ranges)), returns an iterator that stores the current item in its frame and produces its address. Changing that stored item through a mutable loop variable doesn't change which items come next. For example, a range like `0..n` is a prvalue, so `for auto! i in 0..n` is valid ([Places and prvalues](expressions.md#places-and-prvalues)), and the iterator computes each next item from its own counter, so `for auto! i in 0..n { i += 2; }` still runs `n` times. An iteration operator that yields the address of its counter itself doesn't keep this, which isn't checked. A generator function that isn't an iteration operator can yield computed values themselves, as in `yield i;`.

```aoo
type Bag<type T> {
    T!* data;
    usize count;

    T*~>void op in(self) {
        for usize i in 0..self.count {
            yield self.data + i;
        }
    }

    T!*~>void op in!(self!) {
        for usize i in 0..self.count {
            yield self.data + i;
        }
    }

    public void clear(self!) {...}
}

void use(Bag<u32>! bag, u32*~>void numbers) {
    for auto n in bag {} // OK: Calls `op in`.
    for auto! n in bag! { n += 1; } // OK: Calls `op in!`.
    for auto! n in bag {} // Error: `op in` yields `u32*`, so the loop variable can't be mutable. Use `in bag!`.
    for auto p in numbers { break; } // OK: Resumes `numbers` itself. `p` is a `u32*`.
    for auto p in numbers {} // OK: Continues where the previous loop stopped.
}

u32~>void squares(~u32 count) {
    for u32 i in 0..count {
        yield i * i;
    }
}

String~>void lines(~String text) {...}

void collect(~String text, Array<String>! kept) {
    u32! total = 0;
    for auto n in squares(4) { total += n; } // OK: `n` is a `u32`.
    for auto line in lines(~text) { kept.push(~line); } // OK: `line` owns the `String`, so it can be moved.
}

void parts(~u32~>void numbers) {
    for auto n in numbers { if n == 0 { break; } }
    for auto n in numbers {} // OK: Runs zero times if the first loop reached the end.
}
```

`in iterable` calls the iteration operator like any other member function, so the iterator holds the pointer `&iterable`, unless the operator takes its receiver as `~self` ([Parameters of generator functions](functions.md#parameters-of-generator-functions)). Among iteration operators, only the built-in ones of slices and ranges do. Their iterators hold a copy, so `auto r = in 0u32..10;` and `auto s = in getSlice();` are valid, and changing a range or a slice after `in` has copied it doesn't change what the iterator produces. The elements of a slice still belong to whatever stores them. Outside of a loop, nothing holds `iterable` after the expression, so mutating `bag` after `auto it = in bag;` isn't checked. Keeping the iterator where it outlives `iterable` is checked like keeping `&iterable` ([Pointer safety](ownership.md#pointer-safety)), so `auto it = in makeBag();` is a compile error, because the temporary is destroyed at the end of the statement.

```aoo
bool sameItems(Bag<u32> left, Bag<u32> right) {
    auto a = in left; // OK: `a` is the iterator returned by `op in`.
    auto b = in right;
    for {
        if (auto x = a()) {
            if (auto y = b()) {
                if (*x != *y) return false;
            }
            else return false;
        }
        else {
            if (auto y = b()) return false;
            return true;
        }
    }
}

void byHand(Bag<u32>! bag) {
    u32*~>void it = in bag; // OK
    u32 wrong = in bag; // Error: `in bag` gives `u32*~>void`, not `u32`.
    u32!*~>void m = in bag!; // OK: Calls `op in!`.
    bag.clear(); // OK: `it` and `m` hold pointers to `bag`, which aren't checked.
}

void copies(u32![] slots) {
    (u32..u32)! range = 0..10;
    auto numbers = in range; // OK: The iterator owns a copy of `range`.
    range.end = 20; // OK: `numbers` still produces `0` to `9`.
    auto items = in slots; // OK: The iterator owns a copy of the slice.
    for auto! x in slots[0..2] { x += 1; } // OK: The slice `u32![]` declares only `op in`, which yields `u32!*`.
}
```

## `break` and `continue`

`break` exits a loop, a value match or a value `if`, and `continue` skips to the next iteration of a loop. They target:

1. `break;` and `continue;`: the nearest enclosing loop. Using them outside of a loop is a compile error.
2. `break value;`: the nearest enclosing value match, value `if` or block handler of `else`, which finishes with `value` as its result ([`match`](#match), [`if`](#if), [Unwrapping with `else`](#unwrapping-with-else)). Using it outside of all of them is a compile error.
3. `break 'label;` and `continue 'label;`: the loop, `match` or `if` with that label. `continue` can only target a loop.
4. `break 'label value;`: the value match or value `if` with that label.

A label can't be declared on a loop, a `match` or an `if` inside one that has the same label, as in `'a: for { 'a: for {} }`, because a name can't be declared where it's already visible ([Scopes](program.md#scopes)). The same rule covers [expansion labels](compile-time.md#binding-pack-elements). No statement or expansion can redeclare a visible label. Labels on siblings can be the same. Only statements can be targeted by `break` or `continue`, and only expansions can be targeted by a pack selection.

The target is decided by the form of the statement alone: a `break` without a value never targets a `match` or an `if` unless it names its label, and a `break` with a value never targets a loop.

A statement label is introduced with `'name:` before a loop, a `match` or an `if`, and `break` and `continue` name it with the `'` as well ([Labels](lexical.md#labels)). An identifier after `continue` is a compile error, which tells the user that it isn't a label and suggests adding `'` before it. After `break`, an identifier begins the value of `break value;`, as in `break c - '0';`, so the same suggestion is given when such a `break` has no value match or value `if` to target.

`break` and `continue` never leave a function. The body of a lambda can run after the statements around the lambda have ended, so nothing outside the lambda can be targeted from its body, and the statement labels outside aren't visible there ([Lambdas and captures](functions.md#lambdas-and-captures)). The lambda can use the same label for a statement of its own. The labels of expansions stay visible in the body, because they're resolved at compile time ([Binding pack elements](compile-time.md#binding-pack-elements)). The initial values of the captures are evaluated outside the body, so they aren't affected.

```aoo
void lambdaTargets() {
    'outer: for {
        auto f = [] void () {
            break 'outer; // Error: `'outer` isn't visible in the body of the lambda.
        };
        auto g = [] void () {
            'outer: for { break 'outer; } // OK: Targets the loop in the lambda.
        };
        break; // OK
    }
}
```

## `return`

`return expr;` exits the enclosing function with the value of `expr`, and `return;` exits it without a value. It always targets the function, even inside a `match` arm ([`match`](#match)) or a loop.

`return expr;` moves `expr` out of the function, so it voids a named place, which the current scope must own ([Moving and voiding](ownership.md#moving-and-voiding)). If the type of `expr` has implicit `dup`, `expr` is duplicated instead and isn't voided, so it doesn't need to be owned ([`dup`](ownership.md#dup)).

In a function returning `void`, `expr` can be a `void` expression, such as a call of a function returning `void`, a field of type `void` ([`void` through comptime parameters](types.md#void-through-comptime-parameters)) or `void` itself, and `return expr;` evaluates it and returns. Reaching the end of the body of a function returning `void` returns from it as `return;` does. The same holds for `return expr;` in a generator function whose iterator returns `void` ([Generator functions](functions.md#generator-functions)).

In a function with any other return type, reaching the end of the body is a compile error. Every path through the body must leave it with `return` or end with an expression of type `^`, such as a call of `abort()`, which never reaches the end ([NoReturn type](types.md#noreturn-type)). A function returning `^` can't return at all, and a generator function finishes as defined in [Generator functions](functions.md#generator-functions).

## Unwrapping with `else`

For an expression `expr` of an enum with failure variants ([Failure variants](types.md#failure-variants)), `expr else handler` unwraps it. If `expr` holds the success variant, the result is its payload, or nothing if it has no payload. Otherwise `handler` runs. `expr else handler` is an expression like any other, whatever its handler does, so it can be an argument, a returned value or an operand, as in `print(name() else "unknown")`. Its type is the type of the success payload.

`expr else handler` has the lowest precedence of the value expressions except assignment and groups from right to left ([Operator precedence](expressions.md#operator-precedence)):

1. As an operand, it's written in parentheses, as in `1 + (lookup(1) else 0)`. Without them, `lookup(1) + 1 else 0` is `(lookup(1) + 1) else 0`.
2. `lookup(1) else lookup(2) else 0` is `lookup(1) else (lookup(2) else 0)`, which tries `lookup(2)` if `lookup(1)` fails.
3. `if (c) lookup(1) else lookup(2) else 0` is `(if (c) lookup(1) else lookup(2)) else 0`, because the first `else` belongs to the value `if` ([`if`](#if)).

In two places, `expr else handler` has to be inside brackets, such as parentheses or an argument list, so that its `else` isn't taken for a part of something else:

1. In the body of an `if`, `else` or loop without braces, because `if (cond) f() else return;` would read like an `if` with an `else` branch. Write `if (cond) { f() else return; }` instead. `if (cond) print(name() else "unknown");` is valid.
2. In a head that is directly followed by a block, as in `if (ready() else false) { ... }` or `match (find() else return) { ... }`. In `if ready() else false { ... }`, the `{` could begin a handler.

If the handler leaves while a larger expression is evaluated, as in `send(open(), lookup(1) else return, close())`, the parts after it aren't evaluated, and the values created so far are destroyed ([Evaluation order](expressions.md#evaluation-order)).

`handler` is a block `{ ... }`, `match { ... }` or an expression of the success payload type, or of `void` if the success variant has no payload. The value of the expression becomes the result. A handler that leaves, which is `return`, `break` or `continue` ([`break` and `continue`](#break-and-continue)) written as the handler, or a call to a function returning `^` like `abort()`, has type `^` ([NoReturn type](types.md#noreturn-type)), so it can be used whatever the success payload type is. For example, `u16 port = getInt(table, key) else 8080;` falls back to `8080`, `u8 value = lookup(i) else continue;` goes on with the next iteration, and `u8 value = lookup(i) else print("missing");` is a compile error, because `print` returns `void`, not `u8`. A `{` after `else` always begins a block handler, never an initializer list without a type name ([Initializer lists without a type name](expressions.md#initializer-lists-without-a-type-name)), so `Config c = load() else {};` is a compile error, because the empty block produces no value. A fallback value is written with its type name, as in `Config c = load() else Config {};`.

The handlers `return;` and `return expr;` are short for the block handlers `{ return; }` and `{ return expr; }`. They return from the enclosing function as anywhere else ([`return`](#return)), and the failed value is destroyed. So in a function returning `u8`, the handler `return;` is a compile error, because the value to return is missing.

The handler `return auto;` forwards the failure to the caller. Let `R` be the return type of the enclosing function, or the return type of its iterator in a generator function ([Generator functions](functions.md#generator-functions)):

1. If `expr` is an enum value, `R` must be a type of the same enum declaration, but its comptime arguments can be different. The handler is then short for a `match` handler with one arm for each failure variant: `V(e) { return R:V(~e); }` for a variant `V` with a payload, and `V { return R:V; }` for one without. The payload follows the rules of [enum variant construction](expressions.md#enum-variant-construction), so it must have the payload type of `V` in `R` or convert to it implicitly ([Implicit conversions](expressions.md#implicit-conversions)).
2. If `expr` is a nullable pointer or a nullable closure value, `R` must be a nullable pointer type or a nullable closure type, and doesn't have to be the type of `expr`. The handler is then short for `{ return void; }`, which returns null.

For any other `R`, such as `void` or a type of another enum declaration, `return auto;` is a compile error, even if the other enum has variants of the same names. For example, these two declarations of `text` mean the same:

```aoo
Result<Table, Error> parse(String path) {
    String text = readFile(path) else return auto; // `readFile` returns a `Result<String, Error>`.
    ...
}

Result<Table, Error> parseWritten(String path) {
    String text = readFile(path) else match {
        Err(e) { return Result<Table, Error>:Err(~e); }
    };
    ...
}
```

`auto` can only be written here as the whole value of a `return` that is itself the handler. `return auto;` in a block, in a `match` arm or anywhere else is a compile error, and so is `return Err(auto);`. To do something before forwarding a failure, or to convert its payload explicitly, write a `match` handler, as in `else match { Err(e) { return Err(e as AppError); } }`.

`match { ... }` matches the failed value with the rules of `match` ([`match`](#match)). It's a consuming `match`, so its bindings own the payloads and are immutable. It only covers the failure variants, and listing the success variant is a compile error. It's a value match whose result type is the success payload type, so each arm either leaves with `return`, `break`, `continue` or a call returning `^`, or produces a fallback value with `break value;` or `=> value;`.

A block handler `{ ... }` runs statements when the failed value doesn't need to be matched, such as `u8 value = lookup(i) else { print("missing"); break 0; };`. It behaves like a `match` handler whose only arm is `else { ... }`, and it's the only way to write one, because a `match` whose only arm is `else` is a compile error ([`match`](#match)). The failed value is destroyed at the end of the block. If the success variant has a payload, every path through the block either leaves or produces a fallback value with `break value;`. Otherwise the block produces no value, and execution goes on after it, as in `save(path) else { print("save failed"); };`.

`expr else handler` consumes `expr` like a consuming `match`: the success payload is moved into the result, and the failed value is moved into the handler. A named place is written directly, like `result else return;`, because `else` itself voids it, as `=` does. Afterwards the place is voided whichever path was taken. If its type has implicit `dup`, the place is duplicated and the copy is unwrapped instead, so the place isn't voided ([`dup`](ownership.md#dup)). An enum that declares a destructor can't be unwrapped, except for `self` in the enum's own functions ([Taking apart a type with a destructor](ownership.md#taking-apart-a-type-with-a-destructor)). Writing `~result else return;` is a compile error ([Moving and voiding](ownership.md#moving-and-voiding)).

A nullable pointer can also be unwrapped with `expr else handler`, as if its type were an enum whose success variant holds the non-nullable pointer and whose only failure variant is null, with no payload. If `expr` isn't null, the result is `expr??` ([Nullable pointers](types.md#nullable-pointers)), for example, `T*` for an `expr` of type `T*?`. Otherwise `handler` runs, and a fallback is written as an expression, like `T* p = q else &fallback;`. The `match` handler is a compile error for a nullable pointer, because null carries nothing to match, and a block handler is written instead, as in `T* p = q else { log(); abort(); };`. Pointers have implicit `dup`, so a named place isn't voided by `else`. A nullable closure value is unwrapped in the same way, and the result is the closure value ([Nullable closure types](types.md#nullable-closure-types)).

An `if` can also unwrap a value with a declaration as its head, which runs one of two branches instead of a handler ([Unwrapping declarations](#unwrapping-declarations)).

```aoo
enum Option<type T> {
    Some(T),
else:
    None,
}

Option<u8> lookup(u8 key) {...}

void handlers() {
    'scan: for u8 i in 0..10 {
        u8 a = lookup(i) else continue; // OK
        u8 b = lookup(i) else break 'scan; // OK
        u8 c = lookup(i) else 0; // OK: Falls back to `0`.
        u8 d = lookup(i) else print("missing"); // Error: The handler has type `void`, but `u8` is expected.
        u8 e = 1 + (lookup(i) else return); // OK: Returns before the addition.
        u8 f = lookup(i) else {
            print("missing");
            break 0;
        }; // OK: Falls back to `0` after printing.
    }
}

u8 first(u8 key) => lookup(key) else lookup(key + 1) else 0; // OK: Tries the next key before falling back to `0`.

void report(bool verbose) {
    print(lookup(1) else 0); // OK
    if (verbose) print(lookup(2) else return); // OK: The `else` is inside the argument list.
    if (verbose) lookup(3) else return; // Error: Write `{ lookup(3) else return; }`.
}
```