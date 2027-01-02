# Ownership and access

This chapter defines how bindings are made mutable, how values are moved, voided, duplicated and destroyed, and what the compiler checks about places and pointers.

## Mutability

Adding `!` after a type makes it mutable. For example, `Type!` is a mutable version of `Type`. `!` can only be added directly after the existing type with no trivia in between.

As a mutability marker, `!` is always postfix: after a type, it declares mutability, and after a place, it grants mutable access. The prefix `!` is the negation operator ([Built-in operators](expressions.md#built-in-operators)) and is unrelated to mutability.

In a declaration, the mutability of the declared binding is written only after its type, as in `u8! count = 0;`, `void bump(u8! value)` or `for auto! item in items! { ... }` ([Loops](statements.md#loops)). `!` is never written after a declared name, so `u8 count! = 0;` is a compile error: `!` after a name grants mutable access to an existing place, and the declared binding doesn't exist yet.

Only a `!` written in the declaration makes the binding mutable. A `!` at the outermost level of a comptime type argument doesn't, so in `void show<type T>(T value, T* pointer)` called with `T` as `u8!`, `value` is still an immutable view, while `pointer` is a `u8!*` ([Comptime argument deduction](compile-time.md#comptime-argument-deduction)).

Mutability belongs to a binding and is fixed when the binding is created. A value held by an immutable binding is never modified. Moving or duplicating a value into a new binding may choose either mutability, because the new binding owns new storage. For example, `u8! k = j;` and `Array<u64>! b = a;` are valid even if `j` and `a` are immutable.

Voiding requires owning the binding, not mutability. An owned immutable binding can be voided, partially voided, or passed to a void contract parameter, and a voided immutable binding or field can be initialized again by assignment ([Void contracts](functions.md#void-contracts), [Assignment](expressions.md#assignment)). Passing an owned value to a void contract parameter such as `~self!` moves it, so the mutability of the receiving parameter is chosen by the callee.

Adding `!` after a place with no trivia in between grants mutable access to it. It's written where mutable access is handed to someone else: an argument for a mutable view parameter, the operand of `&` to create a pointer with a mutable pointee, as in `&place!`, the matched expression of a `match` whose bindings are mutable views, as in `match place! { ... }` ([`match`](statements.md#match)), and the iterable of a `for` loop whose loop variable is a mutable view, as in `for auto! item in place! { ... }` ([Loops](statements.md#loops)), and the operand of an `in` expression that calls `op in!`, as in `auto items = in place!;` ([Iteration](statements.md#iteration)). The receiver of a method called with `.` or `->` is never written with `!`: calling a method with a `self!` receiver, like `v.push(x)`, grants mutable access to `v` implicitly, because the call is already written on the receiver and its name shows the effect. The receiver must still be mutable, and writing `v!.push(x)` is a compile error. The place must already be mutable. Applying `!` to a prvalue ([Places and prvalues](expressions.md#places-and-prvalues)), to an immutable binding, to a place reached through an immutable view, or to a place reached through a pointer with an immutable pointee is a compile error. Mutating a place directly with assignment, compound assignment, `++` or `--` doesn't need `!`, because the operator itself shows the mutation.

There is no postfix value operator for removing mutability. Mutable to immutable conversions follow [Conversions](expressions.md#conversions).

### Modifying immutable objects

A value held by an immutable binding is never modified, and the compiler relies on it. Modifying an immutable object through a pointer is undefined behavior. An object is immutable if it's:

1. The storage of an immutable binding, including its fields and elements, but not what its pointers point to, because immutability is shallow over pointers. This includes immutable global variables ([Global variables](program.md#global-variables)).
2. The object seen through an immutable view, such as an immutable view parameter or a binding of `match value`, for a pointer taken from the view, while the view exists, because the view may be a copy of the original object ([View parameters](functions.md#view-parameters)). So modifying it through such a pointer is undefined behavior even if the original object is mutable. Other paths to the original object aren't restricted: if it's mutable, writing to it through a pointer taken from its own binding is valid while the view exists, and the view observes the change.
3. The data of a literal, such as a string literal ([String and character literals](lexical.md#string-and-character-literals)).

A modification is an assignment, a compound assignment, `++` or `--`, granting mutable access with `!`, calling a method with a `self!` receiver, or a transfer into a place reached through a dereference ([Transfers](#transfers)). Voiding isn't a modification, because it requires ownership rather than mutability ([Voiding through a pointer](#voiding-through-a-pointer)). Storage returned by an allocator isn't the storage of a binding, so it isn't immutable. A pointer with an immutable pointee can be converted to one with a mutable pointee with `as`, and writing through it is valid exactly when the object isn't immutable ([Changing type attributes](expressions.md#changing-type-attributes)).

Immutability is shallow and doesn't propagate through pointers. Whether a pointee can be mutated is decided only by the pointer type. For example, a `T!*` field of an immutable instance still points to a mutable `T`. Function values and iterators refer to their shared block and their frame the same way, so an immutable function value can change its mutable captures when called, and an immutable iterator can be resumed ([Lambdas and captures](functions.md#lambdas-and-captures), [Iterator values](types.md#iterator-values)).

## Moving and voiding

The prefix `~` marks voiding. It never yields the value of the place it voids, so no expression both voids a place and produces its value. It's written in two forms:

1. The void expression `~place`, which destroys the value of `place` immediately ([Destruction](#destruction)) and produces `void`. For example, `~file;` destroys `file` before the end of its scope. Like assignment, `++` and `--`, it changes a place and produces `void` ([Assignment](expressions.md#assignment), [Built-in operators](expressions.md#built-in-operators)), so it can be written wherever a `void` expression can, such as the expression body of a function that returns `void`, as in `void close(~File file) => ~file;`.
2. The void marker is written before a named place passed to a void contract parameter ([Void contracts](functions.md#void-contracts)), matched by a consuming `match` ([`match`](statements.md#match)), or used as the payload of a variant construction ([Enum variant construction](expressions.md#enum-variant-construction)). The marker makes the voiding visible at the consuming operation. As an argument for a partial void contract, `~person` voids only the fields listed in the contract. Write `~person!` to also grant mutable access to the remaining fields.

As a voiding marker, `~` is always prefix: before a type in a parameter declaration, it declares a void contract ([Void contracts](functions.md#void-contracts)), and before a place, it voids the place. No trivia is allowed between `~` and the token after it, so `~ file;` and `consume(~ text)` are compile errors.

`place` must be a place expression: a variable, a field or element of a place, or, in the void expression, a place reached through a dereference. Applying `~` to anything else, such as a literal or the result of a call, is a compile error ([Places and prvalues](expressions.md#places-and-prvalues)). `~` has the precedence of the other prefix operators ([Operator precedence](expressions.md#operator-precedence)), so `~*p;` destroys `*p` and `~p->field;` destroys `p->field`.

A [list expansion](compile-time.md#list-expansion) preserves the position of each resulting argument. For example, `take(...(~xs))` marks each argument for a void contract. In `take(...(~xs!))` each argument also grants mutable access. Selecting an element with a label changes neither the place nor its permissions. Check moves and overlapping accesses across all expanded arguments, including repeated selections of one element.

Outside of the marker positions, `~place` is a void expression, so writing it where a value of another type is expected is a compile error. This includes the right-hand side of an initialization or assignment, a returned value, an expression body of a function that doesn't return `void`, the value of a `match` arm, a field initializer, the operand of `as`, and the expression of `expr else handler` ([Unwrapping with `else`](statements.md#unwrapping-with-else)). These positions already void a place used as their value ([Assignment](expressions.md#assignment), [`return`](statements.md#return)), so `Text b = a;` moves `a`, and `Text b = ~a;` is an error, because `~a` produces `void`. The iterable of a `for ... in` loop can't be written with `~` either, because a loop never voids what it iterates ([Loops](statements.md#loops), [Parameter packs](compile-time.md#parameter-packs)).

A place whose type has implicit `dup` is duplicated instead in those positions ([`dup`](#dup)). It's voided only by the void expression, as in `u8 b = a; ~a;`, or by the void marker of a consuming argument, as in `takeByte(~a)` ([Void contracts](functions.md#void-contracts)).

For a place that can be reached without a dereference, voiding follows the ordinary rules. The current scope must own the place, so views, captured variables and global variables ([Global variables](program.md#global-variables)) can't be voided. Address-exposed places can't be voided ([Pointer safety](#pointer-safety)), and fields of a type with a destructor can be voided only in the destructor and in the type's own consuming functions ([Taking apart a type with a destructor](#taking-apart-a-type-with-a-destructor)). Afterwards the place is voided and can be initialized again by assignment.

An element of an array is reached without a dereference, so it's checked like a field. When the index is a compile-time known expression ([Compile-time known expressions](compile-time.md#compile-time-known-expressions)), the element is tracked on its own: `~a[2];` voids only that element and leaves `a` partially voided ([Void contracts](functions.md#void-contracts)), so `a[0]` can still be used, and `a[2]` can't until it's initialized again by assignment. While `a` is partially voided, an element reached with an index that isn't compile-time known can't be used, because it might be the voided one. When the index isn't compile-time known, the compiler can't tell which element is meant, so the element can't be voided or moved out: `~a[i];`, the void marker `~a[i]`, and an initialization, assignment or `return` that would move `a[i]` out are compile errors. Assigning to the element, as in `a[i] = value;`, is valid, because it destroys the previous value and leaves the element holding a value, and an element whose type has implicit `dup` is duplicated rather than moved, so it can be read. Tracking which element was voided at run time would cost a flag for every element, so an element chosen at run time is voided through a slice of the array instead, as in `T![] s = a[..]; ~s[i];` or `T value := s[i];`, which aren't checked ([Voiding through a pointer](#voiding-through-a-pointer), [Transfers](#transfers)). The array still destroys every element when it's destroyed, so the program must give such an element a value again, as by `s[i] := value;`, before the element is used or the array is destroyed.

Voiding is the only meaning of the prefix `~`. The bitwise complement of an integer is written with the prefix `!` ([Built-in operators](expressions.md#built-in-operators)), and its overload is `op!` ([Operator overloading](expressions.md#operator-overloading)).

### Voiding through a pointer

A place reached through a dereference, such as `*p`, `p->field`, `(*p).a.b` or an element `s[i]` of a slice or a pointer `s`, is destroyed with the void expression, as in `~*p;`, and moved out with a transfer, as in `T value := *p;`, which leaves the pointee holding no value ([Transfers](#transfers)). Neither is checked. The program asserts that the pointee currently holds a value and that no one else will destroy it. The pointee doesn't need to be mutable, because voiding requires ownership rather than mutability ([Mutability](#mutability)). The rule that fields of a type with a destructor can't be voided still applies, because it only depends on the type, and its exceptions are only for `self` ([Taking apart a type with a destructor](#taking-apart-a-type-with-a-destructor)). The void marker can't be applied to a place reached through a dereference; the value is moved out with a transfer first, as in `Text text := *p; consume(~text);`. A field reached through a trait pointer can be neither destroyed nor moved out ([Trait pointers](traits.md#trait-pointers)).

Afterwards the pointee holds no value. The compiler doesn't track this, so avoiding a later use or a second destruction of the pointee, for example by the local variable that owns its storage, is the programmer's responsibility. Neither `~*p;` nor a transfer releases the pointee's storage; releasing memory is up to whoever allocated it.

Assigning to a place reached through a dereference, such as `*p = value;` or `p->field = value;`, destroys the previous value before it writes the new one, like assigning to a variable that holds a value. The right-hand side is evaluated before that, so it can still read the previous value ([Assignment](expressions.md#assignment)). To put a value into a pointee that holds no value, such as one destroyed with `~*p;`, one moved out with a transfer or storage just returned by an allocator, write it with a transfer, as in `*p := value;`, which doesn't destroy anything.

### Merging control flow

When control flow paths merge, such as after the branches of an `if`, a variable that has been voided on one path but not on the other is a compile error about a discrepancy in merging control flow. This prevents accidentally using a voided value after a merge without realizing it. Only the paths that reach the merge count, so a branch that leaves with `return`, `break` or `continue`, or that never finishes, can void a variable that the other branch keeps.

The same rule applies where paths merge inside an expression or a loop:

1. At the end of `a && b` or `a || b`, the path that evaluated `b` merges with the path that skipped it. So `ready && take(~text)` is a compile error, wherever its result is used. If `a` is compile-time known ([Compile-time known expressions](compile-time.md#compile-time-known-expressions)), only one of the two paths exists: `false && take(~text)` never voids `text`, and `true && take(~text)` always does. The compiler never infers the value of any other `a`.
2. At the start of each iteration of a loop, the path that comes back from the previous iteration merges with the path that enters the loop. `continue` comes back like reaching the end of the body, and in a C-style loop both run `post` first ([Loops](statements.md#loops)). So a variable from outside the loop that the body voids must hold a value again when the next iteration starts, and `post` can give it one.
3. After a loop, the paths that leave it with `break` merge with the path on which its condition is false or its iterator has finished. A path that leaves the loop doesn't take part in rule 2, so a body can void a variable and then `break`.

```aoo
void merges(bool ready, ~Text a, ~Text b, ~Text c, ~Text d) {
    bool first = ready && take(~a); // Error: `a` is voided only if `ready` is `true`.
    bool second = false && take(~b); // OK: `take(~b)` is never evaluated, so `b` still holds its value.
    for (; ready; c = makeText()) {
        ~c;
        continue; // OK: `post` gives `c` a value again before the next iteration.
    }
    for ready {
        ~d; // Error: `d` is voided when the next iteration starts.
    }
}
```

### Transfers

A transfer `left := right` moves a value like an assignment, but without the two things that an assignment does implicitly ([Assignment](expressions.md#assignment)): it doesn't destroy a value that `left` holds, and it moves `right` out of a place reached through a dereference, which the compiler doesn't track. At least one of `left` and `right` must be a place reached through a dereference, such as `*p`, `p->field`, `p[i]` or `(*p).a.b`. A transfer between places that can be reached without a dereference is a compile error asking for `=`, because the compiler already tracks them.

1. If `left` is a place reached through a dereference, `right` is written into it without destroying anything. The pointee must be mutable, so `p` must be a pointer with a mutable pointee ([Mutability](#mutability)). The program asserts that `left` holds no value; a value it holds is overwritten without being destroyed.
2. If `right` is a place reached through a dereference, its value is moved out, and the place holds no value afterwards, as described in [Voiding through a pointer](#voiding-through-a-pointer). `left` is then a place reached through a dereference, a place that is voided as a whole, which the transfer initializes again, or a variable declaration, as in `T value := *p;` ([Variable declarations](statements.md#variable-declarations)).
3. Otherwise `right` is moved like the right-hand side of an assignment: a named place is voided, unless its type has implicit `dup`, in which case it's duplicated ([`dup`](#dup)), and a prvalue is moved.

So `*q := *p;` moves the value of the pointee of `p` into the pointee of `q`, leaving the first holding no value and not destroying anything in the second. This is how a container moves its elements, for example when its storage grows.

A transfer produces `void` and has the precedence of assignment ([Operator precedence](expressions.md#operator-precedence)), so it can't be chained or used as a value. The `:=` of a parameter default or a named argument isn't a transfer ([Default values](functions.md#default-values), [Named arguments](functions.md#named-arguments)): a named argument always has a parameter name before `:=`, while the left-hand side of a transfer is a place or a declaration.

```aoo
type Stack<type T> {
    T!* items;
    usize count;

    public void push(self!, ~T value) {
        self.items[self.count] := value; // OK: The slot holds no value, so nothing is destroyed.
        self.count++;
    }

    public T pop(self!) {
        self.count--;
        T last := self.items[self.count]; // OK: The slot holds no value afterwards.
        return last;
    }

    public void moveTo(self, T!* target, usize i) {
        target[i] := self.items[i]; // OK: Moves between two pointees.
    }
}

void transfers(~Text a, Text* p) {
    Text b := a; // Error: Neither side is reached through a dereference. Write `=`.
    *p := a; // Error: The pointee of `p` isn't mutable.
    Text c := *p; // OK: The pointee of `p` doesn't need to be mutable.
}
```

## `dup`

The `dup` keyword is used to create a copy of a value. The syntax is `dup expr`, where `expr` is the expression to be duplicated. The result of `dup expr` is a new value of the same type that is a bitwise copy of the original value, except for the function values it holds by value, as a field, an array element, an enum payload or a capture, at any depth. Each of them is duplicated as `dup` of a function value is, which increments the count of its shared block ([`dup` of closure and function values](types.md#dup-of-closure-and-function-values)). So `dup` of a type with a function type field, as in `type Task { public void() run; }`, gives two values that each own a counted share of the block, and destroying both releases it once.

`dup` of a prvalue is valid but redundant, because nothing else can use the original value ([Places and prvalues](expressions.md#places-and-prvalues)), and the compiler emits a warning for it. For example, `dup makeText()` means the same as `makeText()`, and in `dup dup text`, the first `dup` is redundant. There's no warning if the prvalue is a field or an element that can't be moved out, because then `dup` is needed to take a copy of it. This is the case for a field of a type with a destructor, as in `dup openFile().name` ([Taking apart a type with a destructor](#taking-apart-a-type-with-a-destructor)), and for an element whose index isn't compile-time known, as in `dup makeNames()[i]` ([Moving and voiding](#moving-and-voiding)). There's no warning for `dup` of a place either, even if its type has implicit `dup`.

### `dup` modes

Every type has one of three `dup` modes: disabled, explicit or implicit. A value of a type with `dup` disabled can't be duplicated. A value of a type with explicit `dup` is duplicated only by `dup expr`. A value of a type with implicit `dup` is also duplicated wherever it would otherwise be moved, and `dup expr` can still be written for it.

Primitive number types, `bool`, pointers, slices and closure types without captures, such as `[]u64(u64)`, have implicit `dup`. Other closure types and function types have the fixed `dup` modes defined in [`dup` of closure and function values](types.md#dup-of-closure-and-function-values). Iterator types have `dup` disabled ([Iterator values](types.md#iterator-values)). An array type has the same `dup` mode as its element type. Every other type has explicit `dup` unless its author changes it.

Type authors can disable `dup` for their types by writing `dup = void;`, or make it implicit by writing `dup = auto;`, once anywhere in the type body, except between two variants of an enum ([Enum declarations](types.md#enum-declarations)). Writing either of them more than once, or both, is a compile error. Using `dup` on a type that has disabled it is a compile error.

A type that declares a destructor ([Destruction](#destruction)), or that holds by value a field, array element or enum payload whose type has `dup` disabled, has `dup` disabled automatically, and it can't be enabled again. The only exception is function types, whose explicit `dup` also increments a shared count ([`dup` of closure and function values](types.md#dup-of-closure-and-function-values)). Writing `dup = void;` in such a type is allowed but redundant, and writing `dup = auto;` in it is a compile error. Pointers and slices to such types can still be duplicated, because duplicating them doesn't duplicate what they point to.

A type can declare `dup = auto;` only if every field, array element and enum payload it holds by value has implicit `dup`. Otherwise, it's a compile error. For a parametric type, this is checked for each concrete instantiation.

A `dup` declaration can be conditional with the `if` syntax `dup = auto if condition;` or `dup = void if condition;`, like conditional trait impls ([Conditional declarations](compile-time.md#conditional-declarations)). The `condition` is a compile-time known condition ([Compile-time known expressions](compile-time.md#compile-time-known-expressions)), such as `Clone in T`, and can use the comptime parameters of the type. If it evaluates to `true`, the declaration takes effect as if it were written without the condition, including the requirement above. If it evaluates to `false`, the declaration is ignored. A type still has at most one `dup` declaration, conditional or not. For example, `type Pair<type T, type U> { dup = auto if T:type:dup_auto && U:type:dup_auto; ... }` has implicit `dup` exactly when both of its parameters do.

For every concrete type `T`, the reflection items `T:type:dup_auto` and `T:type:dup_void` are compile time `bool`s that are `true` if `T` has implicit `dup` and disabled `dup` respectively, including modes that are given by default or applied automatically. Both are `false` if `T` has explicit `dup`. A condition of a `dup` declaration that depends on the `dup` mode of the type being declared, directly or through other types, is a compile error.

### Implicit `dup`

When a place whose type has implicit `dup` is used where it would be moved, such as the right-hand side of an initialization or assignment ([Assignment](expressions.md#assignment)), a returned value ([`return`](statements.md#return)), the operand of `as` ([Conversions](expressions.md#conversions)), an expression body or the value of a `match` arm ([`match`](statements.md#match)), it's duplicated instead and isn't voided. Moving such a value and duplicating it produce the same bits, so `=` still means moving; only the source stays usable. Because nothing is voided, this also works for places that can't be voided, such as views, captured variables, global variables and places reached through a dereference ([Pointer safety](#pointer-safety)). Such a place is voided only explicitly, with the void expression `~place` or the void marker of a consuming argument ([Moving and voiding](#moving-and-voiding)). Passing it as an argument to a view parameter still passes a view, not a copy ([View parameters](functions.md#view-parameters)).

For a type with explicit `dup`, copying during initialization or assignment is written explicitly with `= dup`, for example, `Type copy = dup source;` or `target = dup source;`. There is no copy-assignment shorthand. `:=` doesn't copy either: besides parameter defaults and named arguments ([Default values](functions.md#default-values), [Named arguments](functions.md#named-arguments)), it only transfers a value into or out of a place reached through a dereference ([Transfers](#transfers)), and it can't initialize a field.

## Destruction

Every value can be destroyed. When an owned value that hasn't been voided goes out of scope, the compiler destroys it at that exit point, including early returns, breaks and continues. Local variables of the same scope are destroyed in the reverse order of their declarations. When a function returns, its local variables are destroyed first, and then the parameters it owns that haven't been voided, which are its void contract parameters ([Void contracts](functions.md#void-contracts)), in the reverse order of the parameter list. A generator function destroys them in the same order when it finishes ([Generator functions](functions.md#generator-functions)). The prvalues of a statement are destroyed at its end, and those of a condition as soon as it's evaluated, in the reverse order of their creation ([Evaluation order](expressions.md#evaluation-order)). If control leaves a value construction halfway, the fields initialized so far are destroyed ([Value construction](expressions.md#value-construction)). A voided value isn't destroyed, and only the remaining fields of a partially voided value are destroyed.

A panic aborts the program immediately. The stack isn't unwound, and no value is destroyed.

### Destructors

A type can declare custom destruction code with a destructor block in its type body: `~self { ... }`, or `~self! { ... }` if the code mutates the instance. `self` owns the instance being destroyed. After the block finishes, the fields that haven't been voided in it are destroyed. A type has at most one destructor across all of its declaration blocks ([Declaration blocks](types.md#declaration-blocks)). Enums can declare a destructor in their body as well.

A destructor isn't a member function. It has no name, can't be called, has no reflection item, and can't be turned into a callable value ([Closure and function values](types.md#closure-and-function-values)). It only runs when a value of its type is destroyed, either at the end of the value's scope or by the void expression `~place` ([Moving and voiding](#moving-and-voiding)).

Destroying a value runs its type's destructor first, if there is one, then destroys its remaining fields in the reverse order of their declarations. Destroying an enum value destroys the payload of its active variant. Destroying an array destroys its elements from the last to the first. Destroying a primitive value, a pointer or a slice does nothing to other storage, because pointers and slices don't own what they point to ([Pointer safety](#pointer-safety)). Destroying a closure value destroys its captures in the reverse order of its capture list, like fields. Destroying a function value releases its shared block, and destroying its last copy destroys the captures in the block in the same order ([Callable types](types.md#callable-types)).

There's no trait for destruction, and generic code doesn't need to check whether a type has a destructor before destroying a value of it, because every value can be destroyed with `~place;`.

### Taking apart a type with a destructor

A destructor relies on a complete value, so other code can't take apart a value whose type declares one. Each of these is a compile error for such a value:

1. Voiding one of its fields: moving it out, passing it to a void contract parameter ([Void contracts](functions.md#void-contracts)) or destroying it with `~place;`.
2. Binding its payload in a consuming `match` ([Payload bindings](statements.md#payload-bindings)).
3. Unwrapping it with `expr else handler` or a declaration head ([Unwrapping with `else`](statements.md#unwrapping-with-else), [Unwrapping declarations](statements.md#unwrapping-declarations)).

The value as a whole can still be moved or voided, and a field whose type has implicit `dup` can still be read, because it's duplicated ([`dup`](#dup)). Only a type that declares a destructor itself is protected this way. An `Option<String>` can be unwrapped, although its payload needs to be destroyed, because `Option` has no destructor that could see it without the payload.

The type's own code knows what the destructor relies on, so it can take `self` apart, and only `self`, in these places:

1. In the destructor block.
2. In a function with a `~self` or `~self!` receiver that is a member function of the type, one of its conversion operators, or a function of a trait implementation for the type. These are the functions that can also access the private members of the type ([Visibility](types.md#visibility)).

This lets a type hand over what it holds, as `into` does below. In such a function, the destructor runs for `self` only if `self` is whole where it's destroyed. If a field is voided there, the destructor doesn't run, and only the remaining fields are destroyed, in the reverse order of their declarations. If every voided field has been initialized again, `self` is whole and is destroyed as usual. Control flow paths that merge must agree on what is voided ([Merging control flow](#merging-control-flow)), so whether the destructor runs is known at compile time for each exit of the function. For an enum, a `match ~self` whose arm binds the payload and a `self else handler` move the payload out of `self`, so the destructor doesn't run on that path. Where no payload is bound or moved into a result, the value is still whole, so it's destroyed with its destructor.

In the destructor block, the destructor is already running, so it never runs again for the same value. `~self;`, a `match ~self` and a `self else handler` there destroy only what is left of `self`, whether or not a payload is moved out. Handing over `self` as a whole, by moving it into another place, passing it to a void contract parameter or calling a method with a `~self` receiver on it, is a compile error there, because the new owner would run the destructor a second time.

```aoo
type Box<type T> {
    public T!* pointer;

    public T into(~self) {
        T value := *self.pointer;
        free(self.pointer);
        ~self.pointer; // OK: `self` isn't whole any more, so the destructor doesn't run.
        return value;
    }

    public void discard(~self) {} // OK: The destructor runs, because `self` is whole.

    ~self {
        ~*self.pointer;
        free(self.pointer);
    }
}

void outside(~Box<u8> box) {
    u8!* pointer = box.pointer; // OK: Pointers have implicit `dup`, so `box` stays whole.
    ~box.pointer; // Error: `Box` has a destructor, so other code can't void its field `pointer`.
}
```

## Pointer safety

The compiler checks the use of places that can be reached without dereferencing a pointer: local variables, parameters, global variables, and their fields and elements. A place reached through `*`, `->`, or indexing a slice or a pointer ([Pointer arithmetic](types.md#pointer-arithmetic)) isn't checked for whether its storage is still alive. Keeping the pointee valid while a pointer or slice is used is the programmer's responsibility.

Pointers don't own their pointees. A place reached through a dereference, such as `*p`, `p->field` or `(*p).a.b`, can be read, and modified if the pointee is mutable, but it can't be completely or partially voided. Moving it out implicitly, passing it to a void contract parameter or calling a voiding member function on it is a compile error; use `dup` to copy it explicitly. A pointee whose type has implicit `dup` is duplicated instead of moved, so it can be read out without `dup` ([`dup`](#dup)). Destroying a pointee is written with the void expression `~*p`, and moving it out is written `T value := *p;` ([Voiding through a pointer](#voiding-through-a-pointer), [Transfers](#transfers)).

After the address of a place is taken with `&`, the place is address-exposed until the end of the scope it's declared in. An address-exposed place, and any place containing it, can't be completely or partially voided, except by the normal destruction at the end of its scope. Fields that don't overlap the address-exposed place can still be voided. Mutating an address-exposed place is allowed.

A pointer to a place in a temporary scope, such as a local variable or a parameter that the function owns, can't be returned from that scope, or stored into a place that outlives the scope, such as a global variable, a field of a returned value or a capture of a returned closure value or function value ([Lambdas and captures](functions.md#lambdas-and-captures)), when the compiler can see where the pointer comes from within the current function. This doesn't apply to a pointer taken from a `self` or `self!` receiver or from a mutable view parameter, whose object belongs to the caller, unless it points into a field that the function owns through a partial void contract ([Methods and receivers](functions.md#methods-and-receivers)).

A call that returns an iterator is treated as taking the address of what its frame may keep a pointer to, because the frame keeps such a pointer without `&` being written ([Parameters of generator functions](functions.md#parameters-of-generator-functions)):

1. Calling a member function with a `self` or `self!` receiver whose return type is an iterator type takes the address of the receiver, as `&receiver` would. This includes `in iterable`, which calls `op in` or `op in!`, unless the operator is a built-in one of a slice or a range, which takes its receiver as `~self` ([Iteration](statements.md#iteration)).
2. Calling a closure value or a function value whose return type is an iterator type takes the address of that value.

The returned iterator is then checked by the rule above like a pointer to that place: it can't be returned from the scope of the place, or stored into a place that outlives it. So `auto it = makeBag().items();` and `return local();`, where `local` is a local closure value, are compile errors, while `for auto x in makeBag().items() {}` is valid, because the loop keeps the temporary until it ends ([Places and prvalues](expressions.md#places-and-prvalues)). A receiver that is a view parameter refers to the caller's object, like a `self` receiver, so returning `bag.items()` from a function with a `Bag<u32> bag` parameter is valid. The check depends only on the signature, not on whether the called function is a generator function, so it also applies to a function whose iterator doesn't point to its receiver, as in `u32~>void ticks(self) => countdown(self.count);`; such a function can be written as a static member function instead. Unlike `&`, such a call doesn't make the place address-exposed.

These rules don't guarantee that pointers stored in other objects, pointers obtained from function calls, pointers into storage that a container may reallocate, or pointers created by integer-to-pointer casts are valid. APIs that hand out such pointers should document when they become invalid.

## Access overlap

During a call, the accesses kept alive by its arguments must not overlap a mutable access granted by another argument of the same call, or a place voided by another argument of the same call.

An argument grants mutable access if it's a place written with `!` for a mutable view parameter, the receiver of a method with a `self!` receiver, or a pointer with a mutable pointee. An argument voids a place if it's a named place written with the void marker for a void contract parameter ([Void contracts](functions.md#void-contracts)), or the receiver of a method with a `~self` receiver. A partial void contract voids only the fields the contract lists and keeps a view of the remaining fields alive. An argument keeps an access alive if it's a view of a place ([View parameters](functions.md#view-parameters)), a pointer, or a value containing a pointer, such as a slice. An argument whose evaluation produces an independent value, such as the result of `v.len()` or `dup x`, keeps no access alive. It can still void a place while it's evaluated, for example through the void marker of an argument of a nested call, as the receiver of a nested call to a method with a `~self` receiver, or as the place that `expr else handler` unwraps ([Unwrapping with `else`](statements.md#unwrapping-with-else)). Such an argument voids that place like an argument written with the void marker, even though the value it passes is independent. Because arguments are evaluated in order ([Named arguments](functions.md#named-arguments)), this conflicts with the accesses kept alive by earlier arguments; a later argument that uses the place already uses a voided place.

A closure value or a function value that is called takes part in the check like a receiver: the call keeps a view of it alive, or grants mutable access to it if its closure type has a mutable capture ([Lambdas and captures](functions.md#lambdas-and-captures)). So `fn(consume(~fn))` is a compile error, because evaluating the argument would destroy the captures that the call is about to use. For the same reason, the arguments can't assign to the called value, or to a place that contains it, or grant mutable access to either with `!`. An argument or a receiver that is a view isn't restricted this way: its storage stays valid when a later argument assigns to the place, and the function sees the new value.

A voided place can't overlap an access kept alive by another argument, because the callee owns the value and may destroy it while the other argument still refers to it. An unmarked argument whose type has implicit `dup` is duplicated for a full or immutable partial void contract, so no part of the original object is voided ([Void contracts](functions.md#void-contracts)).

Two accesses overlap if they refer to the same place, or one of the places is a field or element of the other. Distinct fields of the same object don't overlap. Distinct elements of an array or a slice don't overlap either, and [Overlapping elements](#overlapping-elements) defines how elements are compared.

The compiler checks an overlap only when the relation is evident within the current function: the arguments name the same place, or a pointer or slice argument was produced from that place by `&` or built-in slicing, directly or through local variables that haven't been reassigned since. Other overlaps through pointers aren't checked ([Pointer safety](#pointer-safety)).

For example, `f(x, x!)`, `copyFrom(v!, v[0..2])`, `both(p, p)` with a `u8!* p` and `inspectAndDrop(x, ~x)` with a `~T` second parameter and `observe(x, release(~x))`, where `observe` views its first argument and `release` consumes its argument and returns a `u8`, are compile errors, while `f(dup x, x!)` and `v.push(v.len())` are valid.

A mutable view parameter can be granted again to a nested call, for example, `bump(p!)` inside a function with a `Pair! p` parameter. The nested call borrows the same access, which is returned when it ends.

A `for ... in` loop ([Loops](statements.md#loops)) holds its iterable like an argument of a call that lasts until the loop ends: `in items` keeps an immutable view of `items` alive, and `in items!` grants mutable access to it. During the loop, the body can't access `items` in a way that overlaps that access. Under `in items`, the body can't mutate `items` directly, grant mutable access to it, call a method with a `self!` or `~self` receiver on it, or void it, so `for auto x in v { v.push(x); }` is a compile error. Under `in items!`, the body can't use `items` at all except through the loop variable. A prvalue iterable, like `0..n`, is owned by the loop and isn't checked. The check follows the rules above, so it applies only when the relation is evident within the current function.

The bindings of a `match value` or `match value!` are views of the payload stored in `value` ([Payload bindings](statements.md#payload-bindings)), so in an arm they can be used only until the arm changes `value`. Under `match value`, once the arm assigns to `value` or to a place that contains it, voids it, grants mutable access to it, or calls a method with a `self!` or `~self` receiver on it, the bindings of the arm end, and using them afterwards is a compile error. Under `match value!`, any use of `value` other than through the bindings, including reading it, ends them, like the rule for `in items!` above. Ending a binding destroys nothing, because a view owns nothing. If a binding has ended on some of the paths that merge, it can't be used after the merge. So `Text(s) { m = Message:Quit; print(s); }` is a compile error, while `Running(job) { if job.done() { state = State:Idle; } }` is valid, because `job` isn't used after the assignment. Unlike a loop, which keeps iterating over `items` after its body, an arm never returns to `value`, so only the uses after such a change are rejected. A consuming `match` owns its bindings, so changing `value` doesn't affect them. The check follows the rules above, so it applies only when the relation is evident within the current function.

An iterator doesn't hold the arguments of the call that created it, because it never holds a view ([Parameters of generator functions](functions.md#parameters-of-generator-functions)). Resuming an iterator is a mutable access to it, even though an immutable iterator can be resumed ([Iterator values](types.md#iterator-values)). So while a loop holds an iterator place, the iterator can only be resumed by the loop, and `for auto x in numbers { numbers(); }` is a compile error, because the loop holds `numbers`, and resuming it could release storage in its frame that `x` points to.

### Overlapping elements

Two arguments of a call can access elements of the same array or slice, as in `swap(xs[i]!, xs[j]!)`. If they would conflict by the rules above when the two elements are the same one, their indices are compared. This applies to the built-in indexing of arrays and slices ([Indexing and slicing](expressions.md#indexing-and-slicing)), and two indices are compared by the first of these rules that applies:

1. If both are compile-time known ([Compile-time known expressions](compile-time.md#compile-time-known-expressions)), their values are compared at compile time.
2. If both are the same local variable or parameter, and no argument of the call assigns to it or grants mutable access to it, they're equal.
3. Otherwise, they're compared at run time.

Two accesses can go through several indices and fields, as `xs[i][k]` and `xs[j][l]` do. Then their paths are compared step by step, as far as the shorter one goes:

1. If the paths name different fields at some step, or two indices are known to be different at compile time, the accesses don't overlap, and nothing is checked at run time.
2. If every pair of indices is known to be equal at compile time, the accesses overlap, which is a compile error.
3. Otherwise, the pairs that aren't known at compile time are compared after all the arguments have been evaluated and before the function is called. If all of them are equal, the call panics.

An argument can also void an element while it's evaluated, as `release(~xs[0])` does in `observe(xs[i], release(~xs[0]))`. The element is then destroyed before the function is called, so a comparison at that point would come too late. If an earlier argument refers to an element of the same array and the indices aren't known to be different at compile time, it's a compile error, just as `xs[i]` can't be used after `~xs[0];` ([Moving and voiding](#moving-and-voiding)).

So no argument ever refers to an element that another argument of the same call can modify or voids. The comparison costs about as much as checking an index against the length, which is always done too.

Run-time indices are compared only for the arguments and the receiver of a call that are such places themselves. They aren't compared, so an overlap is found only if it's known at compile time, in these cases:

1. An argument whose value is a pointer or a slice that leads to the element, as in `swapAt(&xs[i]!, &xs[j]!)`, because overlaps through pointers are the programmer's responsibility ([Pointer safety](#pointer-safety)). An element that itself holds a pointer or a slice is compared like any other element, so `swap(ps[i]!, ps[j]!)` for a `u8*[4]! ps` is checked.
2. An element that is held by a `for ... in` loop or viewed by the bindings of a `match`.

An element reached by indexing a pointer, or through an index operator that a type declares, which returns a pointer ([Index operators](expressions.md#index-operators)), is never compared by its index.

```aoo
void swap<type T>(T! a, T! b) {...}

void elements(u8[4]! xs, u8[4][4]! grid, usize i, usize j) {
    swap(xs[0]!, xs[1]!); // OK: The indices are known to be different.
    swap(xs[i]!, xs[i]!); // Error: Both arguments are the same element.
    swap(xs[i]!, xs[j]!); // OK: Panics if `i == j`.
    swap(grid[i][0]!, grid[j][1]!); // OK: The second indices are known to be different, so nothing is checked.
    swap(grid[i][j]!, grid[j][i]!); // OK: Panics if `i == j`, because then both indices are equal.
}
```