# AOO Language Specification

This directory is the specification of AOO. It defines the syntax and the meaning of AOO programs. The language is in the design stage, so every chapter can still change.

## Contents

1. [Introduction](introduction.md)
2. [Lexical structure](lexical.md)
3. [Program structure](program.md)
4. [Types](types.md)
5. [Traits](traits.md)
6. [Functions](functions.md)
7. [Expressions](expressions.md)
8. [Statements and control flow](statements.md)
9. [Ownership and access](ownership.md)
10. [Compile-time evaluation and parametric declarations](compile-time.md)
11. [Reflection](reflection.md)
12. [C interoperability](c-interop.md)
13. [Compiler identifiers](compiler-identifiers.md)

Appendix: [Grammar](grammar.md), a summary of the syntax that isn't normative.

## Conventions

### Structure

Each chapter is a file. Its title is a level 1 heading, its sections are level 2 headings and their subsections are level 3 headings. Neither chapters nor sections are numbered, so that a new one can be added without renumbering the others. The order of the chapters is the order of the contents above.

A rule refers to a rule in another section with a link to the heading of that section, as in `([Void contracts](functions.md#void-contracts))`, or `([Void contracts](#void-contracts))` within the same chapter. A heading that is linked to is renamed only together with every link to it.

### Wording

Rules are written in the present tense and describe AOO in its own terms. A program that breaks a rule "is a compile error" or "panics", and an operation whose result isn't defined "is undefined behavior". The compiler "emits a warning" for code that is valid but probably wrong. These terms are defined in [Terminology](introduction.md#terminology).

Advice for implementers that doesn't change the meaning of a program is written as a note:

> Note: The parser tells a re-export from an exported global variable by the token after the path.

Examples are written in `aoo` code blocks. When an example marks what is expected of a line, a line that compiles ends with `// OK`, and a line that is a compile error ends with `// Error`, both optionally followed by `: ` and a reason.

### Not yet specified

A chapter can end with a section named "Not yet specified", which lists what the chapter still has to define. It only names the open topics and doesn't define anything.

### Tests

The design tests for a section are in `tests/<chapter>/<section>.aoo`, where `<chapter>` is the name of the chapter file without `.md`, and `<section>` is the title of the section in snake case, as in `tests/lexical/string_and_character_literals.aoo`. A section whose rules depend on what a whole file contains, such as where a module declaration can be written, can need several files, which are named `<section>-1.aoo`, `<section>-2.aoo` and so on. The expectation comments follow the same style as the examples, placed on the line where the tested behavior ends. Longer programs that use many features are in `examples/` at the root of the repository.