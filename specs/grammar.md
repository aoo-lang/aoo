# Grammar

This appendix collects the syntax of AOO into one grammar. It isn't normative: the chapters define the language, and where this grammar and a chapter disagree, the chapter is right and the grammar is to be fixed. Each part links to the sections that define what its constructs mean.

The grammar describes which sequences of tokens form a program. A program that it accepts can still be a compile error, for example because it uses a keyword as a name, writes `~` on a prvalue or puts a field into an enum body. Such rules restrict a construct without changing how it's parsed, so they're left to the chapters. The implementation may limit how deeply the code is nested, and exceeding the limit is a compile error.

## Notation

```
Rule = Definition ;     defines Rule
"if"  "+="  "("         a token with this spelling
IDENT                   a token of a class defined in Tokens
A B                     A followed by B, with or without trivia between them
A · B                   A directly followed by B, with no trivia between them
A ␣ B                   A followed by B, with trivia between them
A | B                   A or B
A?   A*   A+            A optional, repeated zero or more times, repeated one or more times
( A )                   grouping
(* text *)              a comment
```

`List(A)` stands for `A ( "," A )* ","?`, a non-empty list of `A` separated by commas, which can end with a comma ([Operators and punctuation](lexical.md#operators-and-punctuation)). It's only used between brackets. Trivia is defined in [Trivia](lexical.md#trivia), and whether two tokens are directly adjacent depends only on the trivia between them.

## Tokens

### Token classes

The lexer divides the source text into tokens by reading the longest token at each position ([Operators and punctuation](lexical.md#operators-and-punctuation)). The grammar uses these classes of tokens:

| Class | Tokens | Defined in |
|---|---|---|
| `IDENT` | An identifier that isn't a keyword. Built-in names such as `u8` and `true` are identifiers. | [Identifiers](lexical.md#identifiers) |
| `HASH_IDENT` | A compiler identifier, a `#` directly followed by an identifier, as in `#arith`. | [Compiler identifiers](compiler-identifiers.md) |
| `INT` | An integer literal, with an optional integer suffix. | [Numeric literals](lexical.md#numeric-literals) |
| `FLOAT` | A floating-point literal with an optional floating-point suffix, or a decimal integer literal with a floating-point suffix, as in `1f32`. | [Numeric literals](lexical.md#numeric-literals) |
| `STRING` | A string literal without the prefix `f`: `"..."`, `c"..."`, `r"..."` and `cr"..."`. | [String and character literals](lexical.md#string-and-character-literals) |
| `C_ROOT` | The `STRING` `"C"`, without prefixes, as the first part of a path. | [Importing C declarations](c-interop.md#importing-c-declarations) |
| `FSTRING` | A formatted string, `f"..."` or `fr"..."`. | [Formatted strings](lexical.md#formatted-strings) |
| `CHAR` | A character literal. | [Character literals](lexical.md#character-literals) |
| `LABEL` | A label name, a `'` directly followed by an identifier, as in `'outer`. | [Labels](lexical.md#labels) |

Keywords, operators and punctuation are written as their spellings. The keywords are listed in [Keywords](lexical.md#keywords), and the operators and punctuation in [Operators and punctuation](lexical.md#operators-and-punctuation). `**` isn't a token, and neither are `#` and `'` on their own.

### Lexical grammar

In this part, juxtaposed items are characters of one token, so nothing can be written between them.

```
Identifier   = ( "_" | XID_Start ) XID_Continue* ;
HASH_IDENT   = "#" Identifier ;
LABEL        = "'" Identifier ;                     (* not directly followed by "'" *)

INT          = IntBody IntSuffix? ;
FLOAT        = FloatBody FloatSuffix?
             | DecInt FloatSuffix ;
IntBody      = DecInt
             | "0x" HexDigits
             | "0b" BinDigits
             | "0o" OctDigits ;
FloatBody    = DecInt "." DecDigits DecExponent?
             | DecInt DecExponent
             | "0x" HexDigits ( "." HexDigits )? HexExponent ;
DecInt       = "0" | NonZeroDigit ( "'"? DecDigit )* ;
DecDigits    = DecDigit ( "'"? DecDigit )* ;
HexDigits    = HexDigit ( "'"? HexDigit )* ;
BinDigits    = BinDigit ( "'"? BinDigit )* ;
OctDigits    = OctDigit ( "'"? OctDigit )* ;
DecExponent  = "e" ( "+" | "-" )? DecDigits ;
HexExponent  = "p" ( "+" | "-" )? DecDigits ;
IntSuffix    = "u8" | "u16" | "u32" | "u64" | "usize"
             | "i8" | "i16" | "i32" | "i64" | "isize" ;
FloatSuffix  = "f32" | "f64" ;

STRING       = ( "c" )? '"' StringChar* '"'
             | ( "c" )? "r" RawString ;
FSTRING      = "f" '"' ( FormatChar | Interpolation )* '"'
             | "fr" RawFormatString ;
CHAR         = "'" ( CharChar | Escape ) "'" ;
Escape       = "\n" | "\r" | "\t" | "\\" | '\"' | "\'" | "\0"
             | "\x" HexDigit HexDigit
             | "\u{" HexDigit HexDigit? HexDigit? HexDigit? HexDigit? HexDigit? "}" ;
RawString    = "#"^N '"' RawChar* '"' "#"^N ;       (* the same N on both sides, N >= 0 *)
Interpolation = "{" Expr "}" ;                      (* tokens up to the matching "}" *)
```

A `StringChar` is any character other than `"`, `\` and a line break, or an `Escape`. A `FormatChar` is a `StringChar` other than `{` and `}`, or one of `{{` and `}}`. A raw formatted string follows `RawString` with the interpolations of `FSTRING`. A `CharChar` is one Unicode scalar value other than `'`, `\` and a line break.

The chapters report some text that the lexical grammar reads as two tokens as a compile error, such as `1_000` ([Digit separators](lexical.md#digit-separators)), `1E5`, `0x1.8` and `1.5u8` ([Numeric literals](lexical.md#numeric-literals)). These diagnostics don't change which tokens are read.

## Disambiguation

The productions below are context-free, but some tokens can only be classified, and some productions only chosen, with the rules of the chapters. The grammar relies on these rules:

1. A `*` directly after `...` is a fold operator. Otherwise a `*` token is classified as `PTR_STAR`, the pointer type constructor, `DEREF_STAR`, the prefix dereference operator, or `MUL_STAR`, binary multiplication, by the procedure of [The `*` token](expressions.md#the--token). In a type expression, a `*` used to construct a pointer is `PTR_STAR`. After `op`, every operator is the name of an operator function ([Operator overloading](expressions.md#operator-overloading)).
2. Skip the fold operator directly after `...` when matching angle brackets. A `<` directly after a name is classified as `ARGS_LT`, which begins a comptime argument list, or as the relational `<`, by the procedure of [The `<` token](expressions.md#the--token-1). In a type expression that isn't part of a value expression, a `<` after a name is always `ARGS_LT`. The `>` that matches an `ARGS_LT` is `ARGS_GT`, and a `>>` or `>>=` token is split where its first `>` is an `ARGS_GT` ([Operators and punctuation](lexical.md#operators-and-punctuation)). The name of an operator function counts as a name here, and a `<<` after `op` is split into the name `<` and an `ARGS_LT` unless the next token is `(` or `<`.
3. Where both a declaration and an expression can begin, such as at the start of a statement or in the head of an `if` or a `for`, the tokens are a declaration if they begin with a complete type expression followed by a declaration name, and an expression otherwise ([Grouping and disambiguation](types.md#grouping-and-disambiguation), [Unwrapping declarations](statements.md#unwrapping-declarations)).
4. A `{` where a block can be written always begins a block, and a `{` where only an expression can be written always begins an initializer list ([Initializer lists without a type name](expressions.md#initializer-lists-without-a-type-name)). A head that is directly followed by a block, such as the head of `if ready {`, ends at the `{` of the block, so a `{` at its top level never begins the initializer list of a value construction.
5. The `(` of a call and the `[` of indexing directly follow their operand, and a `[` after trivia that follows a type begins a positional initializer list ([Postfix operators](expressions.md#postfix-operators)).
6. In an expression, a `[` whose matching `]` is followed by a token that can begin a type begins a lambda, and any other `[` begins an initializer list ([Initializer lists without a type name](expressions.md#initializer-lists-without-a-type-name)).
7. The parameter list of a closure type and of a lambda is the first `(` after the return type, so a return type that is a function type is written in grouping parentheses ([Closure type construct](types.md#closure-type-construct), [Lambdas and captures](functions.md#lambdas-and-captures)). Of a conversion operator, as in `op T(~self)`, the last parenthesized list before the body is the parameter list.
8. When `if` or `for` is directly followed by `(`, the matching `)` ends the condition or the head ([`if`](statements.md#if), [Loops](statements.md#loops)). After `op`, `if` is the name of the condition operator, and the `(` after it begins its parameter list ([Condition operator](expressions.md#condition-operator)).
9. The `else` branch of a value `if` and the expression body of a lambda extend as far to the right as possible ([`if`](statements.md#if), [Converting closure values to function values](types.md#converting-closure-values-to-function-values)).
10. A `...` alone in a body is a [hole](program.md#holes). In parameter declarations it follows the complete kind or type. In an initializer list, `...` followed by `=` introduces a spread, with or without trivia between them. A binary operator touching a leading `...` introduces a fold, even if the operator also has a unary form. A leading `...` followed immediately by `(` or a label starts a delimited list expansion or expansion statement. The short form of both is available only outside all other expansion patterns, and its first token cannot be `(`, a label or a prefix operator. See [Expansion](compile-time.md#expansion).
11. A prefix `in` has no left operand, and a trait query `Trait in Type` has one ([Iteration](statements.md#iteration), [Operator precedence](expressions.md#operator-precedence)).
12. `:=` in a parameter declaration or after the parameter name of a named argument is a delimiter, and elsewhere it's the transfer operator ([Operator precedence](expressions.md#operator-precedence)).
13. A `module` directly followed by `:` begins a path to a declaration of the file's own module ([Paths](program.md#paths)), and any other `module` begins a module declaration or belongs to an import.
14. Some token sequences are both a type expression and a value expression, such as `a:b`, `a<b>`, `a[n]`, `a(b)` and `(a)`. Where both can be written, which is an operand of `==`, `!=` and a trait query and a comptime argument ([Type expressions](types.md#type-expressions)), the parser reads them once, and the declarations that the names refer to decide which one they are ([Type expressions](types.md#type-expressions)).

## Program structure

```
File            = ModuleDecl? TopLevelItem* ;
ModuleDecl      = "module" ModulePath ";" ;
ModulePath      = IDENT ( · ":" · IDENT )* ;

TopLevelItem    = ImportDecl
                | ReExport
                | Visibility ":"                         (* a visibility section *)
                | ( "export" | Visibility )? Declaration
                | "export" C_ROOT FunctionDecl
                | TraitImpl
                | TopLevelIf
                | HASH_IDENT · "(" List(Argument)? ")" ";" ;  (* only #error and #error_if *)
TopLevelIf      = "if" Expr TopLevelBlock ( "else" ( TopLevelIf | TopLevelBlock ) )? ;
TopLevelBlock   = "{" TopLevelItem* "}" ;
Declaration     = TypeDecl
                | EnumDecl
                | TraitDecl
                | TraitAlias
                | TypeAlias
                | FunctionDecl
                | VariableDecl ;                        (* global variables and parametric constants *)
```

See [Modules](program.md#modules), [Top-level declarations](program.md#top-level-declarations), [Top-level `if`](program.md#top-level-if), [Visibility of top-level declarations](program.md#visibility-of-top-level-declarations), [Exports](program.md#exports) and [Exporting functions to C](c-interop.md#exporting-functions-to-c).

### Imports and re-exports

```
ImportDecl      = "import" "module" IDENT ( "as" IDENT )? ";"
                | "import" "module"? ImportPath ";" ;
ReExport        = "export" ( ImportPath | OwnExport ) ";" ;
OwnExport       = "module" · ":" · ( ExportName | "{" List(ExportName) "}" ) ;
ExportName      = IDENT ( "as" IDENT )? ;
ImportPath      = ImportRoot · ":" · ( IDENT · ":" · )* ImportTail ;
ImportRoot      = IDENT | C_ROOT ;
ImportTail      = IDENT ( "as" IDENT )?
                | "*"
                | "{" List(ImportBranch) "}" ;
ImportBranch    = IDENT ( "as" ( IDENT | "void" ) )?
                | "*"                                   (* only last, and names before it need `as` *)
                | IDENT · ":" · ( IDENT · ":" · )* ImportTail ;
```

See [Imports](program.md#imports) and [Re-exports](program.md#re-exports). With `module`, every name that an import binds is a module, and without it every name is an item. A re-export whose full path leads into the current module, an alias that repeats the name it re-exports, an item `*` in braces unless it's the last one and every item before it is a different single name with `as`, `as void` outside such braces and `import module` with a `"C"` path are compile errors. A re-export and an exported global variable whose type is a path can start alike, as `export module:Point;` and `export module:Point origin = {};`: the token after the path tells them apart.

## Declarations

### Modifiers

```
Modifier        = HASH_IDENT ( · ":" · IDENT )* ( · "(" List(Argument)? ")" )? ;
```

Any number of `Modifier`s can be written before a `TopLevelItem`, a `TypeMember`, a `TraitMember`, a `Variant`, a `Param`, a `Capture` and a `Statement`. The productions don't repeat this. A `Modifier` that is an extension of another compiler can have any text whose brackets match as its arguments. See [Forms and positions](compiler-identifiers.md#forms-and-positions) and [Modifiers of other compilers](compiler-identifiers.md#modifiers-of-other-compilers).

### Types

```
TypeDecl        = "type" IDENT ComptimeParams? DeclCondition? TypeBody ;
TypeBody        = "{" ( "..." | TypeMember* ) "}"
                | "[" ( "..." | TypeMember* ) "]" ;     (* a positional type *)
TypeMember      = Visibility ":"
                | Visibility? FieldDecl
                | Visibility? FunctionDecl
                | OperatorDecl
                | InlineTraitImpl
                | DupDecl
                | Destructor ;
Visibility      = "public" | "private" ;
FieldDecl       = Type FieldName ( "," FieldName )* ";"
                | Type · "..." IDENT ";" ;              (* a field pack *)
FieldName       = IDENT ( "=" Expr )? ;
DupDecl         = "dup" "=" ( "auto" | "void" ) DeclCondition? ";" ;
Destructor      = "~" · "self" ( · "!" )? Block ;
TypeAlias       = "type" IDENT ComptimeParams? "=" ( Type | TypeSelection ) ";" ;
TypeSelection   = "if" "(" Expr ")" SelectedType "else" SelectedType
                | "match" Expr "{" TypeArm* "}" ;
TypeArm         = ( Pattern ( "|" Pattern )* | "else" ) "=>" SelectedType ";" ;
SelectedType    = Type | TypeSelection
                | HASH_IDENT · "(" List(Argument)? ")" ;  (* only #error *)
```

See [Compound types](types.md#compound-types), [Visibility](types.md#visibility), [`dup`](ownership.md#dup), [Destructors](ownership.md#destructors), [Type aliases](types.md#type-aliases) and [Selecting the type of an alias](types.md#selecting-the-type-of-an-alias).

### Enums

```
EnumDecl        = "enum" IDENT ComptimeParams?
                  ( "as" Type )? ( "for" TraitExpr )? DeclCondition? EnumBody ;
EnumBody        = "{" "..." "}"
                | "{" DupDecl? EnumVariants? TypeMember* "}" ;
EnumVariants    = Variant ( "," ( "else" ":" )? Variant )* ","? ;
Variant         = IDENT ( "(" Type ")" )? ( "=" Expr )? ;
```

If a complete member declaration can be read starting at a candidate variant, the variants end there and the tokens are read as that member ([Enum declarations](types.md#enum-declarations)). See also [Failure variants](types.md#failure-variants) and [Tag type](types.md#tag-type).

### Traits

```
TraitDecl       = "trait" IDENT ComptimeParams? "{" ( "..." | TraitMember* ) "}" ;
TraitMember     = Visibility ":"
                | Visibility? FieldRequirement
                | Visibility? FunctionDecl              (* a body of ";" makes it required *)
                | OperatorDecl ;
FieldRequirement = Type IDENT ";" ;
TraitAlias      = "trait" IDENT ComptimeParams? "=" TraitExpr ";" ;

TraitImpl       = "trait" TraitRef "in" Type DeclCondition? ( ImplBody | ";" ) ;  (* ";" only for a pointer to the trait itself *)
InlineTraitImpl = "trait" TraitRef DeclCondition? ImplBody ;
TraitRef        = ( IDENT | ModuleItem ) ( · ComptimeArgs )? ( · ":" · IDENT ( · ComptimeArgs )? )* ;
ImplBody        = "{" ( "..." | ( FunctionDecl | OperatorDecl )* ) "}" ;
```

In the `Type` of a `TraitImpl`, a comptime argument can be a `ComptimeParam`, as in `trait Clone in Vec<type T> { ... }`. `"type" IDENT` can also be written as the `TypeAtom` of a pointee, an element type, a yield type or a return type of an iterator type, as in `type T[]` and `type Y~>type R`, and `"usize" IDENT` as the length of an array type, as in `u8[usize N]` ([Implementations for constructed types](traits.md#implementations-for-constructed-types)). See [Trait declarations](traits.md#trait-declarations), [Trait implementations](traits.md#trait-implementations), [Forwarding implementations](traits.md#forwarding-implementations) and [Trait aliases](traits.md#trait-aliases).

### Functions

```
FunctionDecl    = ReturnType IDENT ComptimeParams? "(" List(Param)? ")"
                  VoidContracts? DeclCondition? FunctionBody ;
OperatorDecl    = ReturnType? "op" OperatorName ComptimeParams? "(" List(Param)? ")"
                  DeclCondition? FunctionBody ;         (* no return type only for a conversion operator *)
ReturnType      = Type ;                                (* includes "^" *)
FunctionBody    = Block
                | "=>" Expr ";"
                | ";" ;                                 (* only in a trait *)
OperatorName    = "+" | "-" | "*" | "/" | "%" | "++" | "--" | "<<" | ">>"
                | "|" | "&" | "^" | "!" | "==" | "<" | ">"
                | "[" "]" "!"?
                | "[" ".." "]" "!"?
                | ".."
                | "in" "!"?
                | "if"
                | Type ;                                (* a conversion operator, which has no ComptimeParams *)
VoidContracts   = PartialVoid ( "," PartialVoid )* ;
PartialVoid     = "~" · ( IDENT | "self" ) ( "." IDENT )+ ;   (* names a view parameter or a self/self! receiver *)
DeclCondition   = "if" Expr ;

Param           = Receiver
                | ( "~" · )? Type ( · "..." )? IDENT ( ":=" RuntimeDefault )? ;
RuntimeDefault  = Expr ( ";" Expr )* ;                    (* several values only for a pack *)
Receiver        = ( "~" · )? "self" ( · "!" )? ;
```

See [Function declarations](functions.md#function-declarations), [View parameters](functions.md#view-parameters), [Void contracts](functions.md#void-contracts), [Default values](functions.md#default-values), [Methods and receivers](functions.md#methods-and-receivers), [Operator overloading](expressions.md#operator-overloading), [Index operators](expressions.md#index-operators), [Slice operators](expressions.md#slice-operators), [Iteration](statements.md#iteration), [Condition operator](expressions.md#condition-operator) and [Conditional declarations](compile-time.md#conditional-declarations).

### Comptime parameters and arguments

```
ComptimeParams  = · "<" List(ComptimeParam)? ">" ;
ComptimeParam   = ParamKind ( · "..." )? IDENT ( ":=" ComptimeDefault )? ;
ParamKind       = "type" | "trait" | "enum" | TraitExpr ;  (* a trait, or the type of a value *)
ComptimeDefault = ComptimeArg ( ";" ComptimeArg )* ;     (* several values only for a pack *)

ComptimeArgs    = ARGS_LT List(ComptimeArgItem)? ARGS_GT ;
ComptimeArgItem = ( IDENT ":=" )? ( ComptimeArg | "auto" )
                | IDENT ":=" ComptimeArg ( ";" ComptimeArg )+  (* several elements only for a pack *)
                | ComptimeExpansion ;
ComptimeArg     = TraitExpr | Expr ;
```

An ordinary comparison, `&&` or `||` in a comptime argument or in the default value of a comptime parameter requires parentheses. A fold operator such as the `&&` in `...&&(Bs)` needs no extra grouping ([The `<` token](expressions.md#the--token-1)). See [Comptime parameters](compile-time.md#comptime-parameters), [Parameter packs](compile-time.md#parameter-packs) and [Distributing arguments](compile-time.md#distributing-arguments).

## Type expressions

```
Type            = PostfixType
                | PostfixType "~>" PostfixType
                | PostfixType ( ".." | "..=" ) PostfixType ;
PostfixType     = TypeAtom TypeConstruct* ;
TypeConstruct   = · LABEL
                | · PTR_STAR
                | · "?"
                | · "!"
                | · "[" ( Expr | "auto" )? "]"
                | · "(" List(CallableParam)? ")"
                | · ":" · PathPart ( · ComptimeArgs )? ; (* reflection items, as in T:type:ElementType *)
TypeAtom        = TypePathRoot ( · ComptimeArgs )?
                | "void"
                | "auto"                                (* only as the whole type, or before the "!" of a declared variable *)
                | "^"                                   (* only as a direct return type, a comptime argument or an operand of == and != *)
                | "type" "(" Expr ")"
                | "(" Type ")"
                | "(" TraitExpr ")"                     (* an intersection of traits as the pointee of a trait pointer *)
                | ClosureType ;
TypePathRoot    = IDENT | ModuleItem | C_ROOT | HASH_IDENT ;
ModuleItem      = "module" · ":" · IDENT ;           (* a declaration of the file's own module *)
PathPart        = IDENT | "type" | "enum" | "trait"
                | "module" ;                            (* only the reflection item, as in T:type:module *)
ClosureType     = "[" List(Type)? "]" ClosureReturn · "(" List(CallableParam)? ")" ;
ClosureReturn   = TypeAtom ReturnConstruct* ;           (* every TypeConstruct except · "(" ... ")" *)
CallableParam   = ( "~" · )? Type
                | "..." · PostfixType
                | "..." · PatternOpen ( "~" · )? Type ")" ;

TraitExpr       = TraitTerm ( "|" TraitTerm )* ;
TraitTerm       = TraitAtom ( "&" TraitAtom )* ;
TraitAtom       = Type | "(" TraitExpr ")" | TraitFold ;
```

`~>` and the range type constructs don't chain or combine, so their operands that are themselves such types are written in grouping parentheses. See [Postfix type constructs](types.md#postfix-type-constructs), [Closure type construct](types.md#closure-type-construct), [Grouping and disambiguation](types.md#grouping-and-disambiguation), [Iterator type construct](types.md#iterator-type-construct), [Range types](types.md#range-types), [NoReturn type](types.md#noreturn-type), [Unions and intersections](traits.md#unions-and-intersections) and [Expansion](compile-time.md#expansion).

## Statements

```
Block           = "{" ( "..." | Statement* ) "}" ;
Statement       = Block
                | VariableDecl
                | Destructuring
                | TypeAlias
                | TraitAlias
                | IfStatement
                | ForStatement
                | "return" Expr? ";"
                | "yield" Expr? ";"
                | "break" LABEL? Expr? ";"
                | "continue" LABEL? ";"
                | ExpansionStatement
                | Expr ";" ;
```

An expression statement can't consist only of a place, and neither can the pattern of an expansion statement. See [Blocks](statements.md#blocks), [Expansion statements](compile-time.md#expansion-statements), [`return`](statements.md#return), [Generator functions](functions.md#generator-functions) and [`break` and `continue`](statements.md#break-and-continue).

### Declarations in blocks

```
VariableDecl    = Type Declarator ( "," Declarator )* ";" ;
Declarator      = IDENT ComptimeParams? "=" UnwrapLevel
                | IDENT ":=" Expr
                | IDENT "{" ( "..." | List(FieldInit) )? "}"
                | IDENT "[" ( "..." | List(PositionalInit) )? "]" ;
Destructuring   = "auto" ( · "!" )? "[" List(IDENT | "void") "]" "=" Expr ";"
                | "auto" ( · "!" )? "{" List(NamedBinding) "}" "=" Expr ";" ;
NamedBinding    = ( IDENT "=" )? IDENT ;                (* a new name, then the field it's initialized from *)
```

A `[` after `auto` or `auto!` begins positional destructuring if its matching `]` is followed by `=`, whether or not trivia precedes the `[`. See [Variable declarations](statements.md#variable-declarations), [Destructuring](statements.md#destructuring), [Parametric constants](compile-time.md#parametric-constants) and [Transfers](ownership.md#transfers).

### `if`

```
IfStatement     = ( LABEL · ":" )? "if" IfRest ( "else" Statement )? ;
IfRest          = "(" IfHead ")" Statement
                | IfHead Block ;                        (* the head doesn't begin with "(" *)
IfHead          = DeclHead | Expr ;
DeclHead        = Type IDENT "=" Expr ;
```

An `else` belongs to the nearest `if` without one. A declaration, an alias and a statement with an `expr else handler` outside of all brackets can't be a branch written without braces, or the body of a loop written without braces. See [`if`](statements.md#if) and [Unwrapping declarations](statements.md#unwrapping-declarations).

### Loops

```
ForStatement    = ( LABEL · ":" )? "for" ForRest ;
ForRest         = "(" ForHead ")" Statement
                | ForHead Block                         (* the head doesn't begin with "(" *)
                | Block ;
ForHead         = ForInit? ";" Expr ";" Expr?
                | ForInHead
                | AnonymousRange
                | IfHead ;
ForInit         = Type Declarator ( "," Declarator )*
                | Expr ;
ForInHead       = ( Type | "type" | "trait" | "enum" ) IDENT "in" InLevel
                | "void" "in" InLevel ;
AnonymousRange  = OrExpr ( ".." | "..=" ) OrExpr ;
```

The forms of a head are told apart by its shape, in this order: a first part followed by `;` is the C-style form, a declaration name or `void` followed by `in` is the iterator-based form, a range expression with both bounds is an anonymous range, and anything else is the head of a condition loop, which is a declaration head or a condition, as in an `if`. A binary `in` at the top level of a head is never a trait query. See [Loops](statements.md#loops), [Iteration](statements.md#iteration) and [Iterating a pack](compile-time.md#iterating-a-pack).

### Unwrapping with `else`

```
UnwrapLevel     = IfLevel ( "else" Handler )? ;
Handler         = Block
                | "match" MatchBody
                | "return" ( UnwrapLevel | "auto" )?
                | "break" LABEL? UnwrapLevel?
                | "continue" LABEL?
                | UnwrapLevel ;
```

An `UnwrapLevel` with a handler has to be inside brackets in a statement that is a branch or a loop body written without braces, and in an `IfHead`, a `ForHead` or the expression of a `match` that is directly followed by a block. See [Unwrapping with `else`](statements.md#unwrapping-with-else).

## Expressions

The productions follow [Operator precedence](expressions.md#operator-precedence), from the lowest precedence to the highest.

```
Expr            = ( IfLevel AssignOp )? UnwrapLevel ;
AssignOp        = "=" | "+=" | "-=" | "*=" | "/=" | "%=" | "<<=" | ">>="
                | "&=" | "^=" | "|=" | ":=" ;

IfLevel         = ValueIf
                | LambdaHead "=>" Expr
                | InLevel ;
ValueIf         = ( LABEL · ":" )? "if"
                  ( "(" IfHead ")" IfBranch | IfHead Block )
                  "else" IfBranch ;
IfBranch        = Block | IfLevel ;

InLevel         = "in" InLevel | RangeExpr ;
RangeExpr       = OrExpr ( ( ".." | "..=" ) OrExpr )?
                | OrExpr ".."
                | ( ".." | "..=" ) OrExpr ;
OrExpr          = AndExpr ( "||" AndExpr )* ;
AndExpr         = BitOrExpr ( "&&" BitOrExpr )* ;
BitOrExpr       = BitXorExpr ( "|" BitXorExpr )* ;
BitXorExpr      = BitAndExpr ( "^" BitAndExpr )* ;
BitAndExpr      = EqExpr ( "&" EqExpr )* ;
EqExpr          = EqOperand ( ( "==" | "!=" ) EqOperand )? ;
EqOperand       = RelExpr | Type ;
RelExpr         = ShiftExpr ( ( "<" | "<=" | ">" | ">=" ) ShiftExpr )?
                | QueryOperand "in" QueryOperand ;      (* a trait query *)
QueryOperand    = ShiftExpr | Type ;
ShiftExpr       = AddExpr ( ( "<<" | ">>" ) AddExpr )* ;
AddExpr         = MulExpr ( ( "+" | "-" ) MulExpr )* ;
MulExpr         = AsExpr ( ( MUL_STAR | "/" | "%" ) AsExpr )* ;
AsExpr          = PrefixExpr ( "as" Type )* ;
PrefixExpr      = ( "+" | "-" | "!" | DEREF_STAR | "&" | "dup" ) PrefixExpr
                | "~" · PrefixExpr
                | PostfixExpr ;
```

A value `if`, a prefix `in` and a lambda with an expression body are written in parentheses when they're an operand of an operator with a higher precedence. See [`if`](statements.md#if), [Iteration](statements.md#iteration), [Ranges](expressions.md#ranges), [Range bounds](expressions.md#range-bounds), [Built-in operators](expressions.md#built-in-operators), [Trait queries](traits.md#trait-queries), [`as`](expressions.md#as), [Moving and voiding](ownership.md#moving-and-voiding) and [`dup`](ownership.md#dup).

### Postfix and primary expressions

```
PostfixExpr     = PrimaryExpr PostfixOp* ;
PostfixOp       = · LABEL
                | · "(" List(Argument)? ")"
                | · "[" ( Expr | ".." ) "]"
                | "." Member
                | "->" Member
                | · ":" · PathPart ( · ComptimeArgs )?
                | · ":" · "op" OperatorName ( · ComptimeArgs )? (* not a conversion operator *)
                | · "!"
                | · "??"
                | · "++" | · "--"
                | · PTR_STAR | · "?"                    (* only in a type read as an expression *)
                | "{" ( "..." | List(FieldInit) )? "}"  (* a value construction *)
                | ␣ "[" ( "..." | List(PositionalInit) )? "]" ; (* a value construction *)
Member          = IDENT ( · ComptimeArgs )?
                | "(" Expr ")" ;                        (* a field handle *)

PrimaryExpr     = INT | FLOAT | STRING | CHAR | ValueFold
                | PathRoot ( · ComptimeArgs )?
                | "self"
                | "void"
                | "type" "(" Expr ")"
                | "(" Expr ")"
                | InitList
                | LambdaHead Block
                | MatchExpr ;
PathRoot        = IDENT | ModuleItem | C_ROOT | HASH_IDENT ;

Argument        = ( IDENT ":=" )? ( UnwrapLevel | "auto" )
                | IDENT ":=" UnwrapLevel ( ";" UnwrapLevel )+   (* several elements only for a pack *)
                | ValueExpansion
                | FSTRING
                | Type ;                                (* only for a compiler identifier that takes types *)
```

See [Member access](expressions.md#member-access), [Indexing and slicing](expressions.md#indexing-and-slicing), [Paths](program.md#paths), [Operator overloading](expressions.md#operator-overloading), [Reflection items](reflection.md#reflection-items), [Field handles](reflection.md#field-handles), [Mutability](ownership.md#mutability), [Nullable pointers](types.md#nullable-pointers), [Named arguments](functions.md#named-arguments), [Formatted string arguments](functions.md#formatted-string-arguments) and [Expansion](compile-time.md#expansion).

### Expansions

```
ValueExpansion  = "..." · PostfixExpr
                | "..." · PatternOpen UnwrapLevel ")" ;
ComptimeExpansion
                = "..." · ( PostfixType | PostfixExpr )
                | "..." · PatternOpen ComptimeArg ")" ;
ExpansionStatement
                = "..." · PostfixExpr ";"
                | "..." · PatternOpen Expr ")" ";" ;
PatternOpen     = "(" | LABEL · "(" ;
ValueFold       = "..." · FoldOp · PatternOpen UnwrapLevel ")" ;
TraitFold       = "..." · ( "|" | "&" ) · PatternOpen TraitExpr ")" ;
FoldOp          = "+" | "-" | "*" | "/" | "%" | "<<" | ">>"
                | "&" | "|" | "^" | "&&" | "||" ;
```

The short alternatives of `ValueExpansion`, `ComptimeExpansion`, `ExpansionStatement` and `CallableParam` are subject to rule 10 above. A value pattern is used in a runtime argument or positional initializer and a comptime pattern in a comptime argument. The `...` of a fold starts a single operand even at the beginning of a list item. A delimited expansion ends at its matching `)`. Only a fold can be an operand. A postfix `LABEL` selects an element of a pack at an enclosing expansion. Parentheses around a pattern preserve the argument position of a call-site marker. See [Expansion](compile-time.md#expansion).

### Initializer lists and lambdas

```
InitList        = "{" ( "..." | List(FieldInit) )? "}"
                | "[" ( "..." | List(PositionalInit) )? "]" ;
FieldInit       = IDENT "=" UnwrapLevel
                | IDENT
                | HandleInit
                | "..." · PatternOpen HandleInit ")"
                | Spread ;
HandleInit      = "." "(" Expr ")" "=" UnwrapLevel ;   (* a field named by a handle *)
PositionalInit  = ( UnwrapLevel | "auto" ) ( ";" UnwrapLevel )?
                | Spread
                | ValueExpansion ;
Spread          = "..." "=" UnwrapLevel ;

LambdaHead      = "[" List(Capture)? "]" ClosureReturn "(" List(Param)? ")" ;
Capture         = Type IDENT "=" UnwrapLevel
                | IDENT ;
```

See [Value construction](expressions.md#value-construction), [Initializer lists without a type name](expressions.md#initializer-lists-without-a-type-name), [Expanding a value](expressions.md#expanding-a-value) and [Lambdas and captures](functions.md#lambdas-and-captures).

### `match`

```
MatchExpr       = ( LABEL · ":" )? "match" Expr MatchBody ;
MatchBody       = "{" MatchArm* "}" ;
MatchArm        = Pattern ( "|" Pattern )* ArmBody
                | "else" ArmBody ;
Pattern         = BitXorExpr ( ( ".." | "..=" ) BitXorExpr )? ;
ArmBody         = "=>" Expr ";" | Block ;
```

A pattern is read as an expression and must have one of the forms of [Patterns](statements.md#patterns): a variant name with an optional binding, as in `Number(value)`, or with `void` in place of the binding, a variant handle, as in `(v)(name)`, or a compile-time known integer or range. See [`match`](statements.md#match), [Payload bindings](statements.md#payload-bindings) and [Variant handles](reflection.md#variant-handles).