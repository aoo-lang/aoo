# Lexical structure

This chapter defines the source text of a program and how it's divided into tokens.

## Source text

A source file is encoded in UTF-8. A byte sequence that isn't valid UTF-8 is a compile error that names its byte offset in the file. A byte order mark at the start of the file is skipped, and one anywhere else is a compile error. Its line breaks are written either as `\n` or as `\r\n`. A `\r` that isn't directly followed by `\n` isn't a line break. A raw string records the line breaks of the file as they are written ([Raw strings](#raw-strings)).

## Trivia

Trivia is source text stored in tokens' trivia attributes. Trivia is never itself a token. It consists of:

1. Whitespace: space, horizontal tab, carriage return and line feed.
2. A line comment, which starts with `//` outside of a literal and continues up to but not including the next line break, or to the end of the file if there is no following line break. One that starts with `///` can document a declaration ([Documentation comments](#documentation-comments)).
3. A block comment, which starts with `/*` outside of a literal and ends at the first following `*/`. Block comments may span line breaks and don't nest. An unterminated block comment is a compile error.

Every token has leading-trivia and trailing-trivia attributes. Source trivia before a token is stored in its leading-trivia attribute or the preceding token's trailing-trivia attribute. Source trivia after a token is stored in its trailing-trivia attribute or the following token's leading-trivia attribute. The trivia attributes preserve all trivia in source order without treating it as part of the token's spelling.

A boundary between two consecutive tokens contains trivia if the left token's trailing-trivia attribute or the right token's leading-trivia attribute is nonempty. The tokens are directly adjacent if both attributes are empty. Any positive amount of trivia forms a trivia boundary, regardless of the number or kinds of trivia included. Trivia can occur at a token boundary unless a syntax rule requires direct adjacency or requires trivia there; trivia cannot occur within a token.

## Documentation comments

A documentation comment is a line comment that starts with exactly three slashes, as in `/// Returns the length.`. A line comment that starts with four or more slashes and a block comment are never documentation comments. A documentation comment is trivia like any other comment ([Trivia](#trivia)), so it never changes the meaning of a program.

The documentation comments directly before a declaration document it. They're the documentation comments between the last token before the declaration and its first token, each on a line without a token. Together they form one text, with one line for each of them, without the `///` and without one space directly after it. Other comments and blank lines between them aren't part of the text. The following can be documented:

1. The module of a file, by its module declaration ([Modules](program.md#modules)).
2. A top-level declaration ([Top-level declarations](program.md#top-level-declarations)) other than an import or a re-export. A re-exported declaration keeps the documentation written where it's declared.
3. A field, a field requirement, a member function, an operator function, a destructor or a trait implementation in the body of a type, an enum or a trait.
4. A variant of an enum ([Enums](types.md#enums)).

A declaration that declares several names, as in `u64 x, y;`, gives each of them the same documentation. If a module is declared by several files, or a type or an enum is declared in several declaration blocks ([Declaration blocks](types.md#declaration-blocks)), its documentation is made of the texts written at each of them, as separate paragraphs.

A documentation comment anywhere else documents nothing, such as one in a function body, before an import or after a token on the same line, and the compiler emits a warning.

The text is Markdown, as defined by CommonMark. A code block without a language name contains AOO code. A path in a code span in square brackets, as in ``[`Array:push`]``, is a link to the declaration that the path reaches ([Paths](program.md#paths)). The path is resolved as if it were written in the documented declaration. If its first name isn't in scope there, the path is read as a full module path like in an import ([Imports](program.md#imports)), as in ``[`std:mem:free`]``, so a declaration doesn't have to be imported only to be linked to. The compiler emits a warning for a path that reaches nothing.

```aoo
/// Shapes and their measurements.
module geometry;

/// A circle around the origin.
///
/// ```
/// auto circle = Circle {radius = 2.0};
/// ```
export type Circle {
    /// The radius, which is never negative.
    public f64 radius;

    /// The area. See [`Circle:radius`].
    public f64 area(self) {
        /// This comment documents nothing.
        return 3.14159 * self.radius * self.radius; // OK: The compiler emits a warning about the comment.
    }
}
```

## Identifiers

An identifier starts with `_` or a character with the Unicode property `XID_Start`, followed by any number of characters with the property `XID_Continue`, as defined by Unicode Standard Annex #31. `_` alone is an identifier. Identifiers are case-sensitive, and two identifiers are the same only if they're made of the same code points.

An identifier must be in Unicode Normalization Form C (NFC). An identifier that isn't in NFC is a compile error, and the compiler doesn't normalize it, so two identifiers that look the same are always written with the same code points. The compiler may emit a warning for identifiers that are easily confused with each other, such as one written with the Latin `a` and one written with the Cyrillic `а`.

Outside of comments and literals, a character that isn't trivia and doesn't belong to a token is a compile error ([Operators and punctuation](#operators-and-punctuation)).

### Keywords

The following identifiers are keywords. A keyword can't be used as the name of a declaration, a parameter or a label.

```
as        auto      break     continue  dup       else      enum
export    for       if        import    in        match     module
op        private   public    return    self      trait     type
void      yield
```

Keywords are case-sensitive, so `If` is an ordinary identifier.

### Built-in names

The names of the primitive types ([Primitive types](types.md#primitive-types)) and the values `true` and `false` aren't keywords, and the lexer reads them as identifiers:

```
bool      true      false
u8        u16       u32       u64       usize
i8        i16       i32       i64       isize
f32       f64
```

They name built-in declarations that are visible everywhere. Declaring anything with one of these names is a compile error, whether it's a type, a function, a global variable, a local variable, a parameter, a field, a capture or an import alias.

```aoo
u32 名前 = 1; // OK
type u8 {...} // Error: `u8` is a built-in name.
void f(bool true) {...} // Error: `true` is a built-in name.
import std:io:print as i32; // Error: `i32` is a built-in name.
u32 If = 2; // OK: Keywords are case-sensitive.
u32 if = 3; // Error: `if` is a keyword.
```

## Compiler identifiers

An identifier that starts with `#` is a compiler identifier. It names something that the compiler itself provides, not a declaration of a module.

The compiler identifiers that this specification defines are written as paths whose first part starts with `#`, as in `#arith:wrapping` ([Paths](program.md#paths)). The first part names a compiler module, which groups related compiler identifiers, and the part after it names a member of that module. Each of them is either required or optional. A compiler must provide every required compiler identifier and may leave out an optional one, and a compiler that provides one of them must give it exactly the meaning that this specification defines.

Every other compiler identifier is an extension of a compiler. A compiler doesn't have to provide any extension, and it decides what an extension means. Using a compiler identifier that the compiler doesn't provide is a compile error.

| Compiler identifier | Kind | Definition |
|---|---|---|
| `#arith:wrapping` | Optional | [Wrappable operations](expressions.md#wrappable-operations) |

## Numeric literals

A numeric literal is an integer literal or a floating-point literal, optionally followed by a type suffix ([Type suffixes](#type-suffixes)).

### Bases

An integer literal is written in one of four bases:

| Base | Prefix | Digits |
|---|---|---|
| Decimal | none | `0` to `9` |
| Hexadecimal | `0x` | `0` to `9`, `a` to `f` and `A` to `F` |
| Binary | `0b` | `0` and `1` |
| Octal | `0o` | `0` to `7` |

The prefixes are lowercase, so `0X`, `0B` and `0O` are compile errors. A prefix must be followed by at least one digit.

A decimal literal can't start with `0` unless the `0` is its only digit before a fractional part, an exponent or a type suffix, so `007` is a compile error that suggests `0o7`, because C reads it as an octal literal. `0`, `0.5` and `0u8` are valid.

### Digit separators

The digit separator of a numeric literal is the single quote `'`. It can only be written between two digits of the literal. It can't follow a base prefix, be next to a `.`, an exponent or a type suffix, or be next to another `'`. A `'` directly after a digit always belongs to the numeric literal, so a separator in a wrong place is a compile error rather than the start of a character literal or a label.

An underscore isn't a digit separator, and it can start an identifier, so the lexer reads `1_000_000` as the literal `1` followed by the identifier `_000_000`.

```aoo
u32 a = 1'000'000; // OK
u32 b = 1_000_000; // Error: Underscore isn't a digit separator, so this is `1` followed by the identifier `_000_000`. Use `'`.
u32 c = 0xFFFF'FFFF; // OK
u32 d = 0x'FF; // Error: A digit separator can't follow a base prefix.
u32 e = 1''000; // Error: Two digit separators can't be next to each other.
u32 f = 1'000'u32; // Error: A digit separator can't be next to a type suffix.
```

### Floating-point literals

A literal is a floating-point literal if it has a fractional part, an exponent or both:

1. A decimal floating-point literal is written with decimal digits, an optional fractional part `.` followed by decimal digits, and an optional exponent `e` followed by an optional `+` or `-` and decimal digits, as in `1.5`, `2.5e-3` or `1e10`. Its value is the significand multiplied by 10 to the power of the exponent.
2. A hexadecimal floating-point literal is written with `0x` and hexadecimal digits, an optional fractional part `.` followed by hexadecimal digits, and an exponent `p` followed by an optional `+` or `-` and decimal digits, as in `0x1.8p4` or `0x1p-3`. Its value is the significand multiplied by 2 to the power of the exponent, so `0x1.8p4` is `24.0`. The exponent is required, so a hexadecimal literal with a fractional part and no exponent, as in `0x1.8`, is a compile error that suggests adding `p0`. A hexadecimal floating-point literal can describe every finite floating-point value exactly, which a decimal literal can't.

Binary and octal floating-point literals don't exist. The exponent markers are lowercase, so `1E5` and `0x1P4` are compile errors. A `.` in a numeric literal needs a digit on each side, so `1.` and `.5` aren't floating-point literals, and `1..5` is a range of the integer literals `1` and `5` ([Ranges](expressions.md#ranges)).

A floating-point literal is converted to the nearest value of its type, with ties to the value whose last bit of the significand is even. A literal whose value is beyond the range of its type, so that it would become an infinity, is a compile error. So is a literal whose value isn't zero but becomes zero, because it's nearer to zero than every nonzero value of its type, as in `1e-400` as an `f64`. A value that becomes a subnormal value of the type isn't an error.

### Type suffixes

A type suffix is the name of a primitive numeric type ([Primitive types](types.md#primitive-types)) written directly after the literal, with no trivia between them, as in `0u8`, `42i32`, `0xFFu64`, `2.5f32`, `1e10f64` or `0x1.8p4f32`. A literal with a type suffix has that type, and its value must be in the range of that type. For a signed integer suffix, apply a prefix `-` directly on the literal before checking this range. Grouping parentheses around the literal and trivia between the operator and its operand make no difference. The sign is still a separate token.

This rule lets the smallest value of each signed type be written with its suffix. For example, `-128i8`, `- 128i8`, `-(128i8)` and `-0x80i8` all have the same value. The rule applies only to that one negation. In `0i8 - 128i8` the minus is binary, so `128i8` is out of range. In `-(-128i8)` the outer negation is a checked operation ([Built-in operators](expressions.md#built-in-operators)).

1. An integer suffix, which is `u8`, `u16`, `u32`, `u64`, `usize`, `i8`, `i16`, `i32`, `i64` or `isize`, can follow any integer literal. A floating-point literal with an integer suffix, as in `1.5u8`, is a compile error.
2. A floating-point suffix, which is `f32` or `f64`, can follow a floating-point literal or a decimal integer literal, so `1f32` is the same as `1.0f32`. After a hexadecimal integer literal, `f` is a hexadecimal digit, so `0x10f32` is the integer `0x10F32`. A hexadecimal floating-point literal ends with its decimal exponent, so a suffix can follow it directly, as in `0x10p0f32`. A floating-point suffix after a binary or octal literal is a compile error.

```aoo
u8 a = 255u8; // OK
u8 b = 256u8; // Error: `256` is out of the range of `u8`.
f32 c = 0x1.8p4f32; // OK: `24.0`.
f64 d = 1e10f64; // OK
u32 e = 0x10f32; // OK: The hexadecimal integer `0x10F32`.
f32 f = 0x1.8; // Error: A hexadecimal floating-point literal needs an exponent. Add `p0`.
u8 g = 1.5u8; // Error: A floating-point literal can't have an integer suffix.
u32 h = 007; // Error: A decimal literal can't start with `0`. Use `0o7` for an octal literal.
u32 i = 0X1F; // Error: Base prefixes are lowercase. Use `0x`.
```

### Types of numeric literals

An integer or floating-point literal without a type suffix has no type of its own. It gets its type from the first of these that applies:

1. Its expected type ([Expected type](expressions.md#expected-type)), as in `u64 size = 4096;`, or an argument for a `u16` parameter.
2. The other operand of a binary operator, as `1` in `count + 1` gets the type of `count`. The right operand of `<<` or `>>` gets the unsigned integer type with the width of the left operand instead, because a shift amount is unsigned ([Built-in operators](expressions.md#built-in-operators)).
3. The target type of `as` ([Conversions](expressions.md#conversions)), as in `5 as u64`.

An expression made only of such literals and built-in operators, such as `1 << 40` or `-128`, is evaluated exactly at compile time, and its result is again a literal without a type, so `u64 big = 1 << 40;` and `i8 low = -128;` are valid. A comparison of such literals is a `bool`, so `if 1 < 2` is valid. The value must be in the range of the type it gets, so `u8 x = 300;` is a compile error.

Evaluating exactly means evaluating with rational numbers, without rounding and without a range: the value of a decimal floating-point literal is the exact decimal number it's written as, so `0.1` is exactly one tenth, and `/` gives the exact quotient, so `7 / 2` is `3.5`. Only the result is converted to the type it gets, rounded once if that type is a floating-point type ([Floating-point literals](#floating-point-literals)). This differs from evaluating the same operations in that type step by step: `f64 x = 0.1 + 0.2;` gives the `f64` nearest to `0.3`, which isn't the result of adding the `f64` values of `0.1` and `0.2` at runtime. The result is an integer literal if every literal in the expression is an integer literal, and a floating-point literal otherwise, so `1 + 0.5` is a floating-point literal, and so is `0.5 * 2`. An integer literal whose value isn't an integer can only get a floating-point type, so `f32 half = 7 / 2;` gives `3.5`, while `u8 half = 7 / 2;` is a compile error, because `3.5` isn't an integer. `%`, `<<`, `>>`, `&`, `^` and `|` need operands whose values are integers, so `7 / 2 % 2` and `0.5 << 1` are compile errors. `<<`, `>>`, `&`, `^` and `|` treat an integer as a two's complement number whose sign bit is repeated without end, so `-3 >> 1` is `-2`, rounded down, and `-1 & 0xFF` is `255`. A negative shift amount is a compile error, as in `8 >> -1`. The bitwise complement `!` depends on the width of the type, so applying it to such an expression is a compile error that asks for a type suffix, as in `!0u8`. Division by zero is a compile error, so such an expression never produces an infinity or NaN.

If the value of a floating-point literal expression is zero, the zero has a sign, which follows the rules of IEEE 754, so `f64 z = -0.0;` gives a negative zero, and so does `0.0 * -1.5`, while `1.5 - 1.5` is a positive zero. An integer has no negative zero, so `-0` is `0`, and `f64 z = -0;` gives a positive zero.

An integer literal without a type suffix can get a floating-point type in the same way, so `f32 x = 1;` is valid. A floating-point literal can't get an integer type, so `u8 y = 1.5;` is a compile error.

If nothing gives an integer literal a type, it takes the smallest integer type that can hold its value: `u8`, `u16`, `u32` or `u64` if the value isn't negative, and `i8`, `i16`, `i32` or `i64` if it is. The value is that of the whole expression made only of such literals, evaluated exactly, so `0 - 1` is `-1` and takes `i8`. The two bounds of a range that are both such expressions take one type that can hold both values, so `-1..1` is an `i8..i8` ([Ranges](expressions.md#ranges)). A value outside the ranges of `u64` and `i64` is a compile error. This serves the positions where the value is used once and then converted implicitly ([Implicit conversions](expressions.md#implicit-conversions)), such as the offset of pointer arithmetic: in `p + 1`, `1` is a `u8` that converts to `usize`, and in `p[-1..1]`, the bounds are `i8` values that convert to `isize` ([Pointer arithmetic](types.md#pointer-arithmetic)).

A floating-point literal that nothing gives a type is a compile error asking for a type suffix or an explicit type. The same holds for an integer literal whose type would be kept: a declaration with `auto` doesn't take its type from such a literal, and a comptime parameter isn't deduced from one ([Deduction order](compile-time.md#deduction-order)), because nothing in the literal says how wide the kept type should be. So `auto count = 0;` and `auto ratio = 0.5;` are compile errors, while `auto count = 0u64;` and `u64 count = 0;` are valid. String and character literals have types of their own without an expected type ([Encoding](#encoding), [Character literals](#character-literals)), so `auto` can take its type from them.

```aoo
void literals(u16 count) {
    u64 size = 4096; // OK
    auto next = count + 1; // OK: `1` is a `u16`, and so is `next`.
    u64 big = 1 << 40; // OK: Evaluated exactly, then converted to `u64`.
    u8 small = 300; // Error: `300` is out of the range of `u8`.
    auto zero = 0; // Error: `0` has no type. Write `0u64` or an explicit type.
    auto half = 0.5; // Error: `0.5` has no type. Write `0.5f64` or an explicit type.
    auto name = "aoo"; // OK: `u8[3]`.
}
```

## String and character literals

### Prefixes

A string literal is written between double quotes `"`, optionally preceded by prefixes. There are three prefixes: `c` makes a C string ([C strings](#c-strings)), `f` makes a formatted string, and `r` makes a raw string ([Raw strings](#raw-strings)). Each prefix can be written at most once, `c` and `f` can't be combined, and `r` must be the last prefix, so that the `#` fences of a raw string directly follow it. The valid prefixes are therefore `c`, `f`, `r`, `cr` and `fr`, and `rc"..."`, `rf"..."`, `cc"..."` and `cf"..."` are compile errors.

### Encoding

The text of a literal is UTF-8 in the source ([Source text](#source-text)). Without an expected type, a literal is encoded in UTF-8: `"..."` and `r"..."` have the type `u8[N]`, where `N` is the number of bytes, and `c"..."` and `cr"..."` have the type `u8*` and end with one `u8` of value `0` ([C strings](#c-strings)).

When the literal has an expected type, the element type of the expected type chooses the encoding. The expected type is known in the same places as for a bare variant name ([Expected type](expressions.md#expected-type)), such as the initializer of a declaration with an explicit type and an argument for a parameter whose type is known after deduction ([Deduction order](compile-time.md#deduction-order)):

| Expected type | Encoding | Terminator of `c"..."` |
|---|---|---|
| `u8[N]` or `u8[]`, or `u8*` for `c"..."` | UTF-8 | one `u8` of value `0` |
| `u16[N]` or `u16[]`, or `u16*` for `c"..."` | UTF-16 | one `u16` of value `0` |
| `u32[N]` or `u32[]`, or `u32*` for `c"..."` | UTF-32 | one `u32` of value `0` |

The elements can carry type attributes, as in `u16![N]`, and the expected pointer type of `c"..."` can be nullable, as in `u8*?` for a parameter of a C function ([Calling C functions](c-interop.md#calling-c-functions)), in which case the literal has that type. Any other expected element type, such as `i16` or `u64`, is a compile error. `N` is the number of code units, that is the number of elements, and it must be equal to the length of the expected type. A character outside the Basic Multilingual Plane takes two code units in UTF-16, a surrogate pair, so `u16[2] smile = "😀";` is valid and `u16[1] smile = "😀";` is a compile error. The length can be left to the literal with `auto`, as in `u16[auto] smile = "😀";` ([Arrays](types.md#arrays)). The code units are ordinary integers in the byte order of the target platform, and no byte order mark is added.

When the expected type is a slice, as for a parameter `u8[] path` in `open("a.txt")`, the literal has that slice type, and its length is the number of code units. Its code units are stored once for the whole run of the program, like a global variable ([Global variables](program.md#global-variables)), so the slice stays valid wherever it's passed or stored. Every use of the literal sees the same code units, so they can't be changed: an expected slice with mutable elements, as in `u8![] buffer = "abc";`, is a compile error. This applies only to a literal: an array value never converts to a slice ([Implicit conversions](expressions.md#implicit-conversions)), so `u8[] s = bytes;` for a `u8[5] bytes` is a compile error, and `bytes[..]` is written instead.

Only the element type has to be known to choose the encoding. The length always comes from the literal, and is then checked against the expected type or used to deduce a length that isn't known yet:

1. An argument is encoded for the type of its parameter, also when that type is deduced from other arguments or from the expected type of the call ([Deduction order](compile-time.md#deduction-order)). If only the length is still unknown, the literal gives it, so `wide("中")` for `void wide<usize N>(u16[N] text)` passes a `u16[1]`.
2. In a comparison, a string literal is encoded for the element type of the other operand if that is an array or a slice of `u8`, `u16` or `u32` elements, as in `word == "if"` for a `u16[] word`. The lengths can be different ([Comparison operators](expressions.md#comparison-operators)).

If nothing gives the element type, the literal is a `u8[N]`. This includes the initializer of a declaration with `auto`, a comparison of two literals, and an argument whose parameter type can only be deduced from the literal itself, even if the parameter type is a slice such as `T[]` ([Comptime argument deduction](compile-time.md#comptime-argument-deduction)).

The names produced by reflection follow the same rules as string literals ([Reflection items](reflection.md#reflection-items)). The pieces of a formatted string are encoded for the comptime parameter that receives them ([Formatted strings](#formatted-strings)).

### Escapes

Outside of a raw string, a backslash starts one of these escapes. A backslash followed by anything else is a compile error.

| Escape | Meaning |
|---|---|
| `\n`, `\r`, `\t` | Line feed, carriage return and horizontal tab. |
| `\\`, `\"`, `\'` | A backslash, a double quote and a single quote. |
| `\0` | The character `U+0000`. |
| `\xHH` | One byte, written with exactly two hexadecimal digits, from `\x00` to `\xFF`. |
| `\u{H...}` | One Unicode scalar value, written with one to six hexadecimal digits between the braces. |

There are no octal escapes, so `"\012"` is the character `U+0000` followed by the digits `1` and `2`. The compiler may emit a warning for a `\0` followed by a digit, because C reads it as an octal escape. `\u{...}` must be a Unicode scalar value: a value above `10FFFF` or a surrogate from `D800` to `DFFF` is a compile error. It's encoded in the encoding of the literal like any other character, so a UTF-16 literal never contains an unpaired surrogate. `\xHH` writes a byte as it is, so it can only be used in a literal encoded in UTF-8; in a UTF-16 or UTF-32 literal it's a compile error. A literal encoded in UTF-8 is a sequence of bytes, and it isn't checked to be valid UTF-8.

Outside of a raw string, a line break can't be written in a literal directly and must be written as an escape.

### Raw strings

A raw string has no escapes: a backslash is an ordinary character.

The fence of a raw string can be widened with `#`. A raw string opens with `r`, N `#` characters and `"`, and it closes only at a `"` followed by exactly N `#` characters. The lexer counts the `#` characters of the opening fence and doesn't end the string at a narrower closing fence.

```aoo
r"plain raw"
r#"contains "quotes""#
r##"contains "# fragment"##
```

A raw string can span several lines. Its data holds the line breaks exactly as the file writes them, `\r\n` in a file with CRLF line breaks and `\n` in a file with LF line breaks, and the lexer doesn't normalize them. The difference can be observed in the length of the resulting `u8[N]`, or in the number of code units of the literal's encoding ([Encoding](#encoding)).

### C strings

A C string `c"..."` ends with one code unit of value `0`, which the compiler appends. Without an expected type, it has the type `u8*`. With an expected type of `u16*` or `u32*`, or of one of these made nullable, as in `u16*?`, it's encoded in UTF-16 or UTF-32 and ends with a code unit of value `0` of that width ([Encoding](#encoding)).

Its code units, including the terminator, are stored once for the whole run of the program, like those of a literal of a slice type ([Encoding](#encoding)), so the pointer stays valid wherever it's passed or stored. They can't be changed, so an expected pointer type with a mutable pointee, as in `u8!* p = c"abc";`, is a compile error. A C function that takes such a pointer without modifying the string is given `c"abc" as u8!*` ([Calling C functions](c-interop.md#calling-c-functions)). Writing through that pointer is undefined behavior ([Modifying immutable objects](ownership.md#modifying-immutable-objects)).

A C string can't contain the character `U+0000` in any form, whether it's written as `\0`, `\x00` or `\u{0}`, because the terminator marks its end.

### Formatted strings

A formatted string `f"..."` or `fr"..."` is made of literal text and interpolations. An interpolation is an expression written between `{` and `}`. Outside the interpolations, `{{` and `}}` write a single `{` and a single `}` into the text. A `}` that doesn't close an interpolation and isn't part of `}}` is a compile error, and so is an empty interpolation `{}`.

The interpolations split the text into the pieces of the formatted string: the text before the first interpolation, between each two interpolations and after the last one. There is always one more piece than interpolations, and a piece can be empty. `f"x={x}, y={y}"` has the pieces `"x="`, `", y="` and `""`, and the interpolations `x` and `y`. A formatted string without interpolations has one piece.

Each piece is a string literal of its own. Escapes are processed in the pieces of `f"..."` and not in those of `fr"..."` ([Escapes](#escapes), [Raw strings](#raw-strings)), and `{{` and `}}` are recognized in both, because they aren't escapes. A raw formatted string can be widened with `#` fences like any raw string. Each piece is encoded as its expected type chooses ([Encoding](#encoding)).

In an interpolation, the lexer reads ordinary tokens up to the `}` that matches the opening `{`, counting the braces of the expression itself, such as those of an initializer list. String literals, formatted strings included, can be written in an interpolation, and their quotes don't end the enclosing formatted string. Comments can't be written in an interpolation, and a line break can be written in an interpolation only in a raw formatted string. A `:` in an interpolation belongs to the expression, as in `{T:type:len}`, because there are no format specifiers.

A formatted string isn't an expression and has no type. It can only be written as an argument of a call ([Formatted string arguments](functions.md#formatted-string-arguments)).

```aoo
print(f"x={x}, y={y}"); // The pieces "x=", ", y=" and "", and the interpolations `x` and `y`.
print(f"{{literal}} {value}"); // The pieces "{literal} " and "".
print(fr"C:\{name}.txt"); // The pieces `C:\` and `.txt`: a raw string has no escapes.
auto text = f"x={x}"; // Error: A formatted string isn't a value.
```

### Character literals

A character literal is written between single quotes `'`, as in `'a'` or `'\n'`, and holds exactly one Unicode scalar value or one escape. It can't have prefixes, and `''` is a compile error. It's one code unit, and its type is chosen by its expected type in the same way as for a string literal ([Encoding](#encoding)): `u8`, `u16` or `u32`, and `u8` without an expected type. In a comparison, a character literal takes the type of the other operand if that is one of these types, as in `c == '中'` for a `u32 c` ([Comparison operators](expressions.md#comparison-operators)). The character must be exactly one code unit in that encoding, so `u32 middle = '中';` and `u16 middle = '中';` are valid, while `u8 middle = '中';` and `u16 smile = '😀';` are compile errors. `\xHH` can only be used in a character literal of type `u8`.

```aoo
u8[5] bytes = "hello"; // UTF-8
u16[5] wide = "hello"; // UTF-16
u32[auto] chinese = "中文"; // u32[2]
auto plain = "hello"; // u8[5]
u32 middle = '中';

void openWide(u16* path) {...}

void open() {
    openWide(c"C:\\data.txt"); // A UTF-16 string ending with a `u16` of value `0`.
}
```

## Labels

A label name is a `'` directly followed by an identifier, as in `'outer`, and it's one token. A `'` begins either a label name or a character literal ([Character literals](#character-literals)), except in a numeric literal ([Digit separators](#digit-separators)), and the lexer decides which one as follows:

1. If the `'` is followed by an identifier and the character directly after the identifier is `'`, it's a character literal, as in `'a'`, `'_'` or `'中'`. An identifier of more than one character between the quotes, as in `'ab'`, makes a character literal of more than one character, which is a compile error.
2. If the `'` is followed by an identifier and the character after the identifier is anything else, it's a label name.
3. Otherwise, such as when the `'` is followed by an escape, trivia, a digit or punctuation, it's a character literal, as in `'\n'`, `' '`, `'1'` or `':'`.

A statement label directly precedes `:`, as in `'outer: for ...` ([`break` and `continue`](statements.md#break-and-continue)). An expansion label occurs immediately between `...` or its fold operator and `(`, as in `...'a(xs'a)` and `...+'a(xs'a)`. A pack selection uses the same `LABEL` token directly after its operand, so `Ts'a:type:fields` starts with `IDENT LABEL :`. The colon here begins a path step. Control-flow references allow trivia after a label, as in `break 'outer ;`. See [Binding pack elements](compile-time.md#binding-pack-elements).

> Note: When a label name is followed by another `'` on the same line, as in `'a '`, the compiler can report a character literal of more than one character, which is the likely mistake.

```aoo
u8 a = 'a'; // OK
u8 colon = ':'; // OK: A `'` followed by punctuation begins a character literal.
u8 two = 'ab'; // Error: A character literal holds one character.

void scan() {
    'outer: for u8 i in 0..10 { // OK
        'inner : for u8 j in 0..10 { // Error: A label is declared with `:` directly after its name.
            break 'outer ; // OK
        }
    }
}
```

## Operators and punctuation

The following are tokens:

| Kind | Tokens |
|---|---|
| Operators | `+` `-` `*` `/` `%` `++` `--` `<<` `>>` `<` `<=` `>` `>=` `==` `!=` `&` `\|` `^` `&&` `\|\|` `!` `~` `~>` `=` `+=` `-=` `*=` `/=` `%=` `<<=` `>>=` `&=` `^=` `\|=` `??` `?` `->` `.` `..` `..=` `...` |
| Punctuation | `(` `)` `[` `]` `{` `}` `,` `;` `:` `:=` `=>` |

The lexer reads the longest token that the remaining text starts with, so `a+++b` is `a ++ + b`. The parser can split a `>>` or `>>=` token into its characters where `>` closes a comptime parameter or argument list, and a `<<` token after `op` where its second `<` begins one ([The `<` token](expressions.md#the--token-1)).

A fold keeps `...` and the operator as separate, adjacent tokens. For example, `...*(args)` starts with `...` and `*`. A [spread](expressions.md#expanding-a-value) requires trivia between `...` and `=`. Both `... = source` and `.../*rest*/=source` satisfy this rule. `...=source` doesn't, and `=` isn't a fold operator. See [Expansion](compile-time.md#expansion).

`#` and `'` aren't tokens on their own. `#` begins a compiler identifier ([Compiler identifiers](#compiler-identifiers)) or the fence of a raw string ([Raw strings](#raw-strings)), and `'` begins a label name ([Labels](#labels)) or a character literal, or separates digits ([Digit separators](#digit-separators)).

A list of items separated by `,` between brackets can end with a `,` after its last item, as in `f(a, b,)`. This applies to argument lists, parameter lists, comptime parameter and argument lists, initializer lists, capture lists, the capture and parameter lists of callable types, the braces of an import, the names of a destructuring declaration and the variants of an enum. The extra `,` isn't an item, so `import path:{item1,};` still has one item ([Imports](program.md#imports)). A list that isn't between brackets, such as the variables of a declaration or a partial void contract, can't end with `,`.

`@`, `$` and `` ` `` are reserved for macros. Until macros are specified, using them outside of comments and literals is a compile error. A `\` outside of a literal is a compile error.