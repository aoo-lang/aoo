# Functions

This chapter defines how functions and lambdas are declared, how arguments are passed to their parameters, and how member functions are called on their receivers.

## Function declarations

Named functions can be declared with the syntax `<ReturnType> functionName[<<ComptimeParams>>](<RuntimeParams>)`, in which `<ComptimeParams>` is an optional list of compile-time parameters of `<Trait> <ParamName>` separated by `,` ([Comptime parameters](compile-time.md#comptime-parameters)), and `<RuntimeParams>` is a list of runtime parameters of `<Type> <ParamName>` separated by `,`. The declaration must be followed by a function body. The return type must be written: `auto` can't be the return type, so the signature of a function is known without reading its body.

Every compile time and runtime parameter must have a unique name in all of the parameters.

A function body can either be a block of statements enclosed in `{}` or an expression body starting with `=>` followed by a single expression and a semicolon `;`. In the latter case, the function returns the value of the expression.

The function type of a function that takes two `i32`s and returns a `bool` is written `bool(i32, i32)`. A function declaration used as a value has the closure type `[]bool(i32, i32)`, which can be converted to the function type with `as` ([Callable types](types.md#callable-types)).

Function overloading is not supported. Function overloading refers to the ability to declare multiple functions that all possible declaration paths to them are the same, with the same name, but with different comptime or runtime parameters, alongside with optional different return types. The forms of one operator, such as the unary and the binary `op-`, aren't overloads either, and which of them a path names is defined in [Operator overloading](expressions.md#operator-overloading).

Functions in trait implementations and in type bodies, as well as in different trait implementations for the same type, can have the same name and signature without conflict. They have at least one different declaration path to them, such as `Type:f` and `(Trait in Type):f` ([Method resolution](traits.md#method-resolution), [Trait queries](traits.md#trait-queries)), so they are not considered as overloads. Private functions with the same name in different files of a module aren't overloads either, because no file sees more than one of them ([Visibility of top-level declarations](program.md#visibility-of-top-level-declarations)).

## View parameters

A runtime parameter without a void contract is a view of the argument's original object for the duration of the call. `Type paramName` declares an immutable view and `Type! paramName` declares a mutable view. Changes made to the original object during the call, through a mutable view or through any other path, are observed through every view of it. Which other paths may change it is defined in [Modifying immutable objects](ownership.md#modifying-immutable-objects) and [Access overlap](ownership.md#access-overlap).

Runtime parameters' mutability cannot be changed in the function body. Doing so is a compile error.

The compiler may pass an immutable view by reference (which is a pointer at the concrete level) or by value, as long as the difference can't be observed. If the argument's storage may be reachable by the callee through another path, such as a global variable or an address-exposed place ([Pointer safety](ownership.md#pointer-safety)), the compiler must pass it by reference. A mutable view is always passed by reference, and so is a `self` or `self!` receiver, so that its address can be taken ([Methods and receivers](#methods-and-receivers)).

To pass an argument to a mutable view parameter, the argument must be a mutable place written with the postfix `!` ([Mutability](ownership.md#mutability)), for example, `increment(counter!)`, or a prvalue, which grants mutable access without `!` ([Places and prvalues](expressions.md#places-and-prvalues)). Writing `!` on an argument for an immutable view parameter is a compile error. The receiver of a method called with `.` or `->` isn't an argument in this sense and is never written with `!` ([Mutability](ownership.md#mutability)). In a call through a path, the receiver is an ordinary argument, as in `Counter:add(c!, 3)` ([Methods and receivers](#methods-and-receivers)).

The argument for a view parameter must have the type of the parameter. It's never converted implicitly, because a converted value would be another object than the original one ([Implicit conversions](expressions.md#implicit-conversions)). For example, a `u8!*` argument for a `u8*` parameter is written `p as u8*`, and a `u8` argument for a `u16` parameter is written `n as u16`.

## Void contracts

Void contract is a compile-time guarantee for runtime parameters and arguments. It has a voider scope and a voidee scope. The voider scope can only be function bodies. The voidee scope can be any temporary scopes like function bodies, if/else branches, match arms, loop bodies, and so on.

The contract is established in the parameter of the voider with the syntax `~Type paramName`, or `~Type! paramName` if the voider also needs to modify it. After the voidee passes the object to the voider function, it can no longer use the object from the bound variable. Using the object after it's voided is a compile error, and so is a discrepancy in merging control flow nodes ([Moving and voiding](ownership.md#moving-and-voiding)).

`~` before a type is written only in a parameter declaration, including a `~self` receiver and the destructor block `~self { ... }` ([Destruction](ownership.md#destruction)). It can't be written in the type of a variable, a field, a capture, a loop variable ([Loops](statements.md#loops)), a return type or a type argument. Like the void marker, it must be directly adjacent to the type, so `void eat(~ Text text)` is a compile error ([Moving and voiding](ownership.md#moving-and-voiding)).

The voidee may restore a voided variable by assigning a new value to it.

The voider can fulfill the contract by:

1. Passing the variable to another voider function that has a void contract.
2. Assigning it to another variable.
3. Returning it from the function.
4. Destroying it explicitly with `~paramName;` ([Moving and voiding](ownership.md#moving-and-voiding)).
5. Doing nothing and letting the variable go out of scope at the end of the function, in which case the compiler destroys it ([Destruction](ownership.md#destruction)).

A void contract on a parameter whose type has implicit `dup` ([`dup`](ownership.md#dup)) takes a copy of the argument. An argument for such a parameter may be written without `~`, in which case it's duplicated and the place isn't voided. Writing it with `~` voids the place ([Moving and voiding](ownership.md#moving-and-voiding)). Unlike a view, the copy belongs to the function: changes made to the original object during the call aren't observed through it, and a `~Type!` parameter can be modified without changing the original object.

For non-primitive types, there is a third state where it's partially voided. It happens when some of the fields of the type, or some of the elements of an array ([Moving and voiding](ownership.md#moving-and-voiding)), are completely or partially voided, but not all of them. In this state the variable behaves exactly like a fully voided variable, except that the not-voided fields and elements can still be accessed and used. An enum value is never partially voided: consuming its payload voids it as a whole ([`match`](statements.md#match)).

A partial void contract can be declared with the syntax `functionName(Type paramName) ~paramName.field1, ~paramName.field2.nested <functionBody>`. The function takes ownership of the listed fields, including fields whose type has implicit `dup`. The caller retains ownership of the remaining fields and the parameter is a view of them. Declare the parameter as `Type!` to mutate these fields through the view ([Mutability](ownership.md#mutability)). Only public fields can be included in the void contract for functions that are neither member functions of the type nor trait implementations for the type. The paths listed for one parameter can't overlap: listing the same path twice, or a path that begins with another one, as in `~box.item, ~box.item.name`, is a compile error, because each place is handed over once. Fields of a type that has a destructor can't be included, even in a function of that type ([Taking apart a type with a destructor](ownership.md#taking-apart-a-type-with-a-destructor)). A field pack and its elements can't be listed, because they have no names to list ([Field packs](types.md#field-packs)).

The parameter of a partial void contract must be a view parameter, `Type` or `Type!`, or a `self` or `self!` receiver. Naming a field of a `~Type` parameter or a `~self` receiver is a compile error, because the function already owns the whole object. For example, `i32 f(~Pair p) ~p.b { ... }` is a compile error, and `i32 f(Pair p) ~p.b { ... }` is valid. An operator declaration can't have a partial void contract ([Operator overloading](expressions.md#operator-overloading)), and neither can a generator function ([Parameters of generator functions](#parameters-of-generator-functions)).

To pass a named place to a mutable partial void contract parameter, write `take(~cell!)`. The place must be mutable and both markers are required, even if its type has implicit `dup`. For an immutable partial void contract parameter, write `take(~cell)`. The postfix `!` is a compile error. A prvalue passed to a partial contract needs neither marker. The prefix `~` in a full transfer to a `~Type!` parameter transfers ownership to a mutable parameter even if the caller's binding is immutable.

At the call site, an argument for a void contract parameter must be written with the void marker `~` ([Moving and voiding](ownership.md#moving-and-voiding)) when it is a named place, such as a variable or a field: `consume(~text)`, `getStr(~person)`. For a full contract or an immutable partial contract, an unmarked argument whose type has implicit `dup` is duplicated. A place reached through a dereference can't be marked; its value is moved out with a transfer first, as in `Text text := *p; consume(~text);` ([Transfers](ownership.md#transfers)). A prvalue argument, such as `consume(makeText())`, doesn't need the marker. The payload of an enum variant construction follows the same rules, as in `Err(~error)`, because it's written like a call ([Enum variant construction](expressions.md#enum-variant-construction)). The receiver of a method called with `.` is an exception: calling a method with a `~self` receiver, like `resource.close()`, voids `resource` without `~`, because the call is already written on the receiver. In a call through a path, the receiver is an ordinary argument that follows the rules above, as in `Resource:close(~resource)`: a named place needs the marker unless its type has implicit `dup`, and a prvalue doesn't need it ([Methods and receivers](#methods-and-receivers)).

A void contract takes effect when the function is called, which is after all the arguments have been evaluated ([Evaluation order](expressions.md#evaluation-order)). Until then, a place written with `~` keeps its value, although the later arguments can't use it any more ([Access overlap](ownership.md#access-overlap)). So if control leaves before the call is made, for example with `break` in an arm of a `match` in a later argument, the place isn't voided and can still be used. The values that the arguments have already produced are destroyed like any other prvalues. The same applies to the receiver of a method with a `~self` receiver.

```aoo
void send(~String text, u8 retries) {}

void sendUnlessZero(~String text, u8 mode) {
    for {
        send(~text, match mode {
            0 { break; }
            else => 3;
        });
        return;
    }
    ~text; // OK: This is only reached if `send` wasn't called, so `text` still holds its value.
}
```

## Default values

Functions can have default parameter values. The syntax is `Type paramName := defaultValue`. The default value must be a compile-time known expression ([Compile-time known expressions](compile-time.md#compile-time-known-expressions)), as in `u8[] name := "world"`, and it can also hold address constants, as in `Config* config := &defaults` for a global variable `defaults` ([Address constants](compile-time.md#address-constants)). Declaring it does not copy or void a runtime object. A call of a method of a trait uses the default values of the trait's declaration, and an implementation can't write any ([Trait implementations](traits.md#trait-implementations)).

Parameters with default values don't have to appear after parameters without default values. For example, `void func(Type1 param1 := defaultValue1, Type2 param2)` is valid.

When calling a function, an argument that should use the default value is written as `auto` in the argument list. For example, `func(auto, arg2)` uses the default value for `param1` and provides `arg2` for `param2`.

In a call with positional arguments, the arguments for a run of parameters with default values at the end of the parameter list can be left out, and those parameters use their default values. For example, for `void connect(u16 port := 80, u8 retries := 3)`, `connect(8080)` uses the default value for `retries`, and `connect()` uses both default values. Only that final run can be left out: an earlier parameter that should use its default value is written `auto`, because the arguments after it are matched by position. This way, adding a parameter with a default value at the end of a function keeps the existing calls valid.

## Named arguments

A call can pass arguments by position, by name or both. A named argument is written `paramName := argValue`. All positional arguments must precede all named arguments in the same list. The comptime and runtime argument lists follow this rule independently. For example, given `void request(u8[] host, u32 timeout)`, `request("localhost", timeout := 30)` is valid, but `request(timeout := 30, "localhost")` is a compile error.

Positional arguments start at the first parameter. They can't skip a parameter to leave it for a named argument. A parameter can't receive both a positional and a named argument, and naming the same parameter twice is a compile error. For example, given `void f(u8 a, u8 b)`, `f(1, b := 2)` is valid and `f(1, a := 2)` supplies `a` twice. For parameters that are packs, see [Distributing arguments](compile-time.md#distributing-arguments).

A named argument for a pack can give it several elements, separated by `;` as in the default values of a pack ([Parameter packs](compile-time.md#parameter-packs)). Given `void log<type... Ts>(Ts... values, bool newline := true)`, `log(values := "ready"; 1u8)` gives `values` two elements, and the comptime list works the same way, as in `Zip<Ks := u8; u16, Vs := u32>` for a type `Zip<type... Ks, type... Vs>`. Each element is received as if it were written positionally for that pack, so deduction, expected types and the rule against implicit conversions apply to it alone ([Distributing arguments](compile-time.md#distributing-arguments)). Several elements for a parameter that isn't a pack are a compile error, and `auto` must be the only element, so `values := 1; auto` is a compile error too. A pack that receives no argument at all is deduced, takes its default values, or is empty, so an empty pack needs no named argument: `Zip<Vs := u32>` leaves `Ks` empty.

A [list expansion](compile-time.md#list-expansion) is positional in both argument lists. It must precede any named arguments even if it supplies no items. `f(values := ...args)` is a compile error. A [fold](compile-time.md#folds) gives one argument, so `f(total := ...+(args))` can supply a named parameter.

The name before `:=` identifies a parameter of the called function. For a method of a trait, it's the name in the trait's declaration, even if an implementation names the parameter differently ([Trait implementations](traits.md#trait-implementations)). Naming an argument only changes parameter matching: `:=` itself neither copies nor voids the argument. Runtime mutability and void contracts follow [View parameters](#view-parameters) and [Void contracts](#void-contracts) exactly as for positional arguments. An explicit copy can be passed with `func(param := dup value)`. Use `func(param := ~value)` for a void contract, or `func(param := ~value!)` for a mutable partial contract. `=` does not introduce a named argument.

After the positional arguments, the remaining parameters can be named in any order. Those with default values can be omitted or given `auto`. For example, `func(Type1 param1 := defaultValue1, Type2 param2, Type3 param3)` can be called with `func(param3 := arg3, param2 := arg2)` or `func(param1 := auto, param2 := arg2, param3 := arg3)` to use the default value for `param1`.

Any side effects in the argument expressions are evaluated in the order they appear in the call argument list, which is the same as the order of parameters in the function declaration when using positional arguments, and may differ from it when using named arguments.

## Formatted string arguments

A formatted string ([Formatted strings](lexical.md#formatted-strings)) can only be written as a positional runtime argument of a call. It can be followed by named arguments. Before anything else is checked, the call is rewritten: the pieces of the formatted string are appended to the comptime argument list as positional arguments, after the comptime arguments written in the call, and the formatted string in the runtime argument list is replaced by its interpolations, in order.

```aoo
print(f"x = {x}, y = {y}");
// is
print<"x = ", ", y = ", "">(x, y);

out.write(f"{count} items");
// is
out.write<"", " items">(count);
```

Each interpolation supplies exactly one runtime argument. A list expansion directly inside the interpolation, as in `f"{...args}"`, is a compile error regardless of the length of `args`. A value fold such as `f"{...+(args)}"` and an individual call such as `f"{formatValues(...args)}"` each supply one argument. Rewriting the string doesn't introduce an expansion boundary.

After the rewrite, the call is an ordinary call. Each interpolation is checked as an ordinary argument, including deduction ([Comptime argument deduction](compile-time.md#comptime-argument-deduction)), the rules of [View parameters](#view-parameters) and [Void contracts](#void-contracts), and [Access overlap](ownership.md#access-overlap), and the interpolations are evaluated in the order they're written, like other arguments. Call-site markers are written in the interpolation: `f"{~name}"` passes `name` to a void contract parameter, and `f"{buf!}"` passes a mutable view.

The rewritten lists must still obey [Named arguments](#named-arguments). In particular, a formatted string would append positional pieces after any named comptime arguments, so that combination is a compile error.

A function receives the pieces through a comptime value pack, usually its first comptime parameter, and the interpolations through a value pack of runtime parameters:

```aoo
void print<u8[auto]... Pieces, type... Ts>(Ts... args) {...}
```

With `u8[auto]`, each piece keeps its own length ([Arrays](types.md#arrays)), and the element type of the pack chooses the encoding of the pieces ([Encoding](lexical.md#encoding)), so `u16[auto]... Pieces` receives them in UTF-16. The pieces are compile-time known, so the function can process them at compile time, for example to check them or to build a query with placeholders, and only the interpolations are passed at runtime. A call without a formatted string, such as `print(value)`, gives an empty `Pieces`.

There is no syntax for format specifiers, such as a width or a base. To format a value differently, the interpolation wraps it in a value of another type, which the receiving function formats in its own way, as in `print(f"{hex(address, width := 16)}")`, where `hex` is an ordinary function that returns a value holding `address` and the width. The interpolations are passed as a value pack, so the receiving function sees the type of the wrapper at compile time, and the wrapper costs nothing at run time beyond its fields. A `:` in an interpolation belongs to the expression ([Formatted strings](lexical.md#formatted-strings)).

A call can have at most one formatted string argument, because the rewrite keeps no boundary between the pieces of two formatted strings: they would run together in the comptime argument list, and a function would receive them as the pieces of one formatted string. To make a string value from a formatted string, pass it to a function that builds the string.

## Methods and receivers

A function declared in a type body is a member function. If its parameter list has a receiver, which is `self`, `self!`, `~self` or `~self!`, it's called on a value of the type. Otherwise it's a static member function, as in `SharedPtr<T> adopt(~T obj)`, and it's called through its path, as in `SharedPtr:adopt(5u32)`.

`~self!` is a `~self` receiver that the body can modify, like a `~Type!` parameter ([Void contracts](#void-contracts)). Callers see no difference between the two: they're called in the same way, and used as a value, both functions take a `~Type`. Rules for a `~self` receiver apply to both.

The receiver must be the first parameter, and a function has at most one receiver. Writing the receiver anywhere else is a compile error, except in an operator function whose form puts it second, such as `T op-(U, self)` ([Operator overloading](expressions.md#operator-overloading)).

`instance.method(args)` passes `instance` as the receiver. A member function can also be called through its path, as in `Type:method(instance, args)`, `(Trait in Type):method(instance, args)` or `Trait:method(instance, args)`, which passes the first argument as the receiver ([Method resolution](traits.md#method-resolution)). For the right form of an operator function, the receiver is the second argument, as it's declared ([Operator overloading](expressions.md#operator-overloading)). There the receiver is written like any other argument: `instance!` for a `self!` receiver and `~instance` for a `~self` receiver, with the exceptions that any argument has ([View parameters](#view-parameters), [Void contracts](#void-contracts)), as in a call through a function value ([Parameter lists of callable types](types.md#parameter-lists-of-callable-types)). Calling a static member function with `instance.method()` is a compile error; `instance:method()` calls it through the type of `instance` without evaluating `instance` ([Paths](program.md#paths)).

A method reached through `.` or `->` must be the target of a call, possibly inside [grouping parentheses](expressions.md#grouping-parentheses). In `(instance.method)(args)`, the call still supplies `instance` as the receiver. Neither `instance.method` nor `(instance.method)` creates a closure that captures `instance`. To use the method as a value, name it through its path and pass the receiver as an argument ([Parameter lists of callable types](types.md#parameter-lists-of-callable-types)). A field of a callable type already holds a value and can be read like any other field. Only grouping parentheses keep the use as a call target: in `(if (ready) c.add else c.reset)(1)`, the branches of the value `if` must be values, so it's a compile error. A receiver can be `self`, `self!` or `~self`, and copying the object, pointing to it or moving it would each suit only some methods, so a method is never given an implicit capture. A lambda states the capture instead, as in `[Counter!* p = &c!] void (u64 n) => p->add(n)` ([Lambdas and captures](#lambdas-and-captures)).

A member is never named by its name alone, not even in a member function of its own type, because fields and member functions aren't names in any scope ([Scopes](program.md#scopes)). A field and a member function with a receiver are reached through a value, as in `self.value` and `self.add(1)`, and a static member function through the path of its type, as in `Counter:zero()`, or through a value of the type, as in `self:zero()`, which names the member function of `type(self)` without evaluating `self` ([Paths](program.md#paths)). In a parametric type, `self:zero()` names the member function of the current instantiation without writing the comptime arguments again.

```aoo
type Counter {
    u64 value;

    public Counter zero() => {value = 0}; // OK: A static member function.
    public u64 get(self) => self.value; // OK
    public void add(self!, u64 amount) => self.value += amount; // OK
    public u64 scaled(u64 factor, self) => self.value * factor; // Error: The receiver must be the first parameter.
    public Counter fresh() => Counter:zero(); // OK
    public Counter cleared(self) => self:zero(); // OK: `self:zero` is `Counter:zero`.
    public Counter again() => zero(); // Error: A member isn't a name in scope. Write `Counter:zero()`.
    public u64 peek(self) => value; // Error: A member isn't a name in scope. Write `self.value`.
    public void bump(self!) => add(1); // Error: A member isn't a name in scope. Write `self.add(1)`.
}

void count() {
    Counter! c = Counter:zero(); // OK
    c.add(2); // OK
    ((c.add))(2); // OK: The receiver is still `c`.
    auto a = c.add; // Error: The method isn't called.
    auto b = (c.add); // Error: Grouping doesn't bind the receiver.
    auto add = Counter:add; // OK: The type is `[]void(Counter!, u64)`.
    add(c!, 3); // OK: The caller supplies the receiver.
    auto bump = [Counter!* p = &c!] void (u64 n) => p->add(n); // OK: The capture is written out.
    Counter:add(c!, 3); // OK: `c` is the receiver.
    Counter:add(c, 3); // Error: The receiver is an ordinary argument here. Write `c!`.
    c.zero(); // Error: `zero` has no receiver.
    Counter d = c:zero(); // OK: `c` isn't evaluated.
}
```

The address of `self` and of a mutable view parameter can be taken. A `self` or `self!` receiver and a mutable view are always passed by reference ([View parameters](#view-parameters)), so `&self` is the address of the object the method was called on, and for a parameter `T! param`, `&param!` is the address of the argument. In a method with a `self` receiver, `&self` gives a `T*`; in a method with a `self!` receiver, `&self!` gives a `T!*`, and so does `&param!` ([Mutability](ownership.md#mutability)). The same applies to their fields, as in `&self.field`, `&self.field!` and `&param.field!`. For example, a function with the parameters `Tree! left` and `Tree! right` can pass their addresses to a function that takes pointers, as in `exchange(&left!, &right!)`. Taking the address of an immutable view parameter is a compile error telling the user to take a pointer parameter instead, because an immutable view may be passed by value ([View parameters](#view-parameters)).

The object that a `self` or `self!` receiver or a mutable view parameter refers to belongs to the caller, so returning `&self`, `&param!` or a pointer into the object, or storing such a pointer into a place that outlives the call, isn't restricted by [Pointer safety](ownership.md#pointer-safety). Whether the pointer stays valid after the call isn't checked, for example when the pointer outlives the object, or when the receiver or the argument is a temporary, as in `makeNode().address()`, whose object is destroyed at the end of the statement. Taking `&self` or `&param!` doesn't make the caller's place address-exposed.

A loop variable that views an item ([Loops](statements.md#loops)) and a binding of a `match` that isn't consuming ([Payload bindings](statements.md#payload-bindings)) are views like `self`, and they're always bound by reference: a loop variable to the item whose address the iteration operator produced, and a binding to the payload inside the matched value. So their address can be taken in the same way: `&item` is the pointer that the iterator produced, and `&value` is the address of the payload. `&item!` and `&value!` need a mutable view. Like `&self`, such a pointer isn't restricted by [Pointer safety](ownership.md#pointer-safety), and taking it doesn't make the viewed place address-exposed. Whether it stays valid isn't checked: the item of an iterator that computes its items lives in the iterator's frame, so a pointer to the loop variable of `for auto i in 0..n` points to storage that holds the next item after the iteration and is destroyed with the iterator ([Iteration](statements.md#iteration)). The bindings of a consuming `match` own their payloads, and the loop variable of a loop over an iterator owns the value that the iterator produced, so taking their address follows the rules for a local variable.

A void contract parameter is owned by the function ([Void contracts](#void-contracts)), and so is `self` in a method with a `~self` receiver and in a destructor block ([Destruction](ownership.md#destruction)). Their addresses can be taken too, and doing so follows the rules for a local variable in [Pointer safety](ownership.md#pointer-safety): after `&param`, `param` can't be voided any more, and the pointer can't be returned. `&param!` needs a mutable parameter, declared as `~T! param`. If the argument was duplicated, the pointer points to the function's copy, not to the caller's object. The same rules apply to a field that the function owns through a partial void contract, even if the rest of the parameter is a view.

Typical uses are converting the receiver to a trait pointer, as in `&self as Draw*` ([Trait pointers](traits.md#trait-pointers)), registering the receiver in another object, as in `child.parent = &self!;`, and comparing identities, as in `&self == &other`.

## Lambdas and captures

Anonymous functions (lambdas) can be declared with the syntax `[<CaptureList>] <ReturnType> (<RuntimeParams>) <FunctionBody>`. The `<CaptureList>` is an optional list of captures separated by `,`, each of which is a variable declaration `<Type> <VarName> = <InitialValue>` or a bare `<VarName>`. A lambda expression evaluates to a closure value ([Closure and function values](types.md#closure-and-function-values)).

The parameter list of a lambda is the first `(` after its return type, as in a closure type ([Closure type construct](types.md#closure-type-construct)), and trivia before it doesn't matter, so `[x] u64(u64 v) {...}` and `[x] u64 (u64 v) {...}` are the same lambda. A return type that is a function type is written in grouping parentheses, as in `[a] (u64(u64)) (u64 b) {...}` ([Grouping and disambiguation](types.md#grouping-and-disambiguation)).

The captures of a closure value are called its capture group. Each item of a capture list is a variable declaration `Type name = initialValue` that follows the rules of variable declarations ([Variable declarations](statements.md#variable-declarations)) and of initialization: a named place used as the initial value is moved into the capture, unless its type has implicit `dup`, in which case it's duplicated ([`dup`](ownership.md#dup)). `dup x` copies explicitly, and a capture declared with `Type!` is mutable. A closure value never holds a view. A view, such as a view parameter, a loop variable or a `match` binding that views a payload, doesn't own its object, so it can't be moved ([Moving and voiding](ownership.md#moving-and-voiding)). Capturing a view, as in `[x]`, initializes the capture from it like any other variable, so it only succeeds when the type has implicit `dup`, and the capture is then a copy, exactly as `auto y = x;` would be. That a view can be captured exactly when its type has implicit `dup` is a coincidence of these two rules: views themselves are never tied to implicit `dup`, and whether a view is passed by value or by reference is never observable ([View parameters](#view-parameters)). The initial values are evaluated in the scope where the lambda is written, before the body can run, so a capture may have the same name as the place it's initialized from. Because the body doesn't see the local variables, receivers and runtime parameters of the enclosing scopes, the captures, parameters and local variables of a lambda can have their names, but they can't have the same name as each other ([Scopes](program.md#scopes)). An item written only as a name, as in `[x]`, is short for `auto x = x`. The body of a lambda can use its captures, its own parameters and local variables, the comptime parameters of the enclosing declarations ([Comptime parameters](compile-time.md#comptime-parameters)), and global variables ([Global variables](program.md#global-variables)). A comptime parameter has a fixed argument in each instantiation, so it's used without capturing it, as `T` in `[] usize (usize n) => n + T:type:size`, and a lambda that uses one can still have an empty capture list. Using a local variable of an enclosing scope that isn't captured is a compile error. To refer to such a local variable from the body, capture a pointer to it, as in `[u64!* sum = &total!]`; the pointer follows [Pointer safety](ownership.md#pointer-safety).

A capture belongs to the capture group, not to a single call, so a change to a mutable capture persists between calls. A capture can't be voided ([Moving and voiding](ownership.md#moving-and-voiding)). Calling a closure value whose closure type has a mutable capture requires the closure value to be a mutable place or a prvalue ([Places and prvalues](expressions.md#places-and-prvalues)), like calling a member function with a `self!` receiver, and nothing is written at the call site ([Mutability](ownership.md#mutability)). A function value refers to its shared capture group the way a pointer refers to its pointee, and immutability is shallow over it as over pointers ([Mutability](ownership.md#mutability)): calling an immutable function value can change its mutable captures, and every copy of the function value sees the change.

## Generator functions

A function or a lambda whose return type is an iterator type `Y~>R` ([Iterator types](types.md#iterator-types)) and whose body contains a `yield` statement is a generator function. A generator function written as a lambda is a generator lambda ([Lambdas and captures](#lambdas-and-captures)). A function with an iterator return type and no `yield` is an ordinary function that returns an iterator, as in `u32*~>void firstTen() => countdown(10);`.

Whether a body contains a `yield` is decided by its source, so it doesn't depend on the comptime arguments. A `yield` counts even if it's in a branch or an arm that a compile-time `if` or `match` discards ([Compile-time `if`](compile-time.md#compile-time-if), [Compile-time `match`](compile-time.md#compile-time-match)) or in a loop over an empty pack ([Iterating a pack](compile-time.md#iterating-a-pack)), and the iterator then finishes without producing a value there. A `yield` in a nested lambda belongs to that lambda and doesn't count.

```aoo
u32~>void maybe<bool enabled>() {
    if enabled { yield 1; }
}

void example() {
    auto none = maybe<false>(); // OK: A generator function whose iterator finishes when it's first resumed.
}
```

In a generator function, the rules about the return type of a function apply to `R`, the type that the iterator finishes with, rather than to the declared type `Y~>R`. This covers the value of `return`, handlers such as `else return auto;` ([Unwrapping with `else`](statements.md#unwrapping-with-else)) and reaching the end of the body.

`yield expr;` produces the value of `expr`, which must be of type `Y` or convert to it implicitly, and suspends the iterator. `Y` is the expected type of `expr` ([Expected type](expressions.md#expected-type)), so `yield Ready;` can name a variant of an enum `Y` without its enum. Like `return expr;`, it moves `expr`, so it voids a named place, which the current scope must own, unless the type of `expr` has implicit `dup` ([`return`](statements.md#return)). `yield` is a statement and has no value ([Design principles](introduction.md#design-principles)). If `Y` is `void`, a value isn't produced, and the iterator is suspended with `yield;`, or with `yield expr;` for a `void` expression `expr`, such as a call of a function returning `void`, which is evaluated first, as for `return expr;` ([`return`](statements.md#return)). So `T~>void once<type T>(~T value) { yield value; }` works whatever `T` is. Before the iterator is suspended, the prvalues created while evaluating the statement that no construct takes ownership of are destroyed, as at the end of any statement ([Evaluation order](expressions.md#evaluation-order)), so a temporary is never kept in the frame: in `yield makeName().length;`, the result of `makeName()` is destroyed before the caller receives the length. A `yield` belongs to the innermost function or lambda that contains it, which must be a generator function: a `yield` in a lambda whose return type isn't an iterator type is a compile error, even when the lambda is written inside a generator function ([Lambdas and captures](#lambdas-and-captures)).

An iterator never runs in a compile-time known expression, because a call of a generator function is never compile-time known ([Compile-time known expressions](compile-time.md#compile-time-known-expressions)).

`return expr;` finishes the iterator with the value of `expr`, which must be of type `R` or convert to it implicitly, and `R` is the expected type of `expr`. If `R` is `void`, the iterator finishes with `return;`, with `return expr;` for a `void` expression `expr`, or by reaching the end of its body. If `R` is `^`, the iterator never finishes: like the body of a function returning `^`, the body can't reach its end or execute a `return`, so it ends in an infinite loop or a call that diverges ([NoReturn type](types.md#noreturn-type)). A `return expr;` whose `expr` has the type `^` is still allowed, because it never gets to return ([`^` through comptime parameters](types.md#-through-comptime-parameters)). A loop over such an iterator ends only with `break` or `return` ([Loops](statements.md#loops)).

Calling a generator function evaluates the arguments and binds the parameters as for any other call, and returns a new iterator without running the body. Each time the iterator is resumed ([Iterator values](types.md#iterator-values)), the body runs from where it stopped until the next `yield`, which produces a value, or until it finishes. When it finishes, its parameters and local variables are destroyed as at the end of any function body ([Destruction](ownership.md#destruction)).

### Parameters of generator functions

The parameters of a generator function are stored in the frame, so they last as long as the iterator, not only during the call that creates it. An iterator never holds a view, so it can be stored, returned and moved like any other value ([Design principles](introduction.md#design-principles)). Each parameter is stored as follows:

1. A void contract parameter is owned by the frame ([Void contracts](#void-contracts)).
2. A view parameter, immutable or mutable, is a compile error, whatever its type ([View parameters](#view-parameters)). A value the iterator needs is taken with a void contract, as in `~u32 start`, and an object it only refers to is taken as a pointer, as in `~Name* name`.
3. A `self` or `self!` receiver is stored as the pointer `&self` or `&self!` ([Methods and receivers](#methods-and-receivers)), and a `~self` receiver is owned by the frame. At the call site, keeping the iterator is checked like keeping `&receiver`, when the compiler can see where the receiver comes from ([Pointer safety](ownership.md#pointer-safety)), so `auto it = makeBag().items();` is a compile error. Other uses, such as voiding the object while the iterator exists, aren't checked. A partial void contract on the receiver, as in `u8~>void read(self) ~self.name`, is a compile error, because the frame would hold only a pointer to the receiver and have nowhere to keep the field that it owns ([Void contracts](#void-contracts)).
4. A generator lambda with captures keeps the pointer to the capture group that the call passes to its code ([Representation](types.md#representation)), because the captures belong to the capture group rather than to one call, so a change to a mutable capture made by one iterator is seen by the next call ([Lambdas and captures](#lambdas-and-captures)). Called through a closure value, the pointer points into that closure value; called through a function value, it points into its shared block. At the call site, keeping the iterator is checked like keeping a pointer to the closure value or the function value that was called ([Pointer safety](ownership.md#pointer-safety)), so returning `local()` for a local closure value `local` is a compile error. Other uses, such as destroying the last copy of a function value while the iterator exists, aren't checked.

A parameter pack follows the same rules, so it's declared with a void contract, as in `~Ts... values` ([Parameter packs](compile-time.md#parameter-packs)).

A loop over an iterator holds only the iterator ([Access overlap](ownership.md#access-overlap)), so in `for auto x in bag.items() { ... }`, the body isn't checked for accesses to `bag` that overlap the iterator's. A loop over `bag` itself, as in `for auto x in bag { ... }`, holds `bag`, and the check applies ([Iteration](statements.md#iteration)).

### Pointers into a frame

`yield` doesn't leave any scope, so a pointer to a local variable or an owned parameter of a generator function can be yielded, as in `yield &item;`, without breaking [Pointer safety](ownership.md#pointer-safety). The pointer is valid only until the storage of the variable or parameter is released, which can happen as soon as the iterator is resumed or destroyed. This isn't checked, like other pointers obtained from calls.

### Destroying an iterator

Destroying an iterator ([Iterator values](types.md#iterator-values)) destroys:

1. its owned parameters, if its body hasn't started,
2. everything that leaving its body with a `return` at the `yield` where it's suspended would destroy, in the same order ([Destruction](ownership.md#destruction)), if it's suspended, or
3. nothing more, if it has finished.

In the second case, that includes the local variables that are alive at the `yield`, what the loops and `match` statements around the `yield` hold, such as the iterator and the temporaries of a `for ... in` loop ([Places and prvalues](expressions.md#places-and-prvalues)), and then the owned parameters. So destroying an iterator that is suspended in `for auto x in makeBag() { yield x; }` destroys the iterator of the loop and then the result of `makeBag()`.

Then its frame is released, if it was allocated. Destroying an iterator while its body is running, which can only happen through a pointer to it, panics, like resuming it ([Iterator values](types.md#iterator-values)).

```aoo
type Bag<type T> {
    T!* data;
    usize count;

    public T*~>void items(self) {
        for usize i in 0..self.count {
            yield self.data + i;
        }
    }
}

u64 total(u32*~>void numbers) {
    u64! sum = 0;
    for auto n in numbers {
        sum += *n; // `n` is the `u32*` that the iterator produced.
    }
    return sum;
}

u32*~>void countdown(~u32 from) {
    for (u32! current = from; current > 0; current--) {
        u32 item = current;
        yield &item;
    }
}

u32*~>void lengths(String text) {...} // Error: A generator function can't have a view parameter. Declare it `~String text`.

void use(Bag<u32>! bag) {
    for auto n in bag.items() {} // OK
    total(bag.items()); // OK: Passed to a view parameter.
    auto it = bag.items(); // OK: The iterator holds the pointer `&bag`, and `it` doesn't outlive `bag`.
    auto numbers = countdown(3); // OK: The frame owns its copy of `3`.
}
```

## Not yet specified

- Generator functions: how a resumption passes a value into the iterator, as asynchronous code needs.