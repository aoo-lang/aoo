# Stage output schemas

Each JSON Lines stream starts with a header such as `{"kind":"ast","schema":1}`. Validate the first line against `header.schema.json` and check that its kind and version match the requested output. Validate every following line against `<kind>.schema.json`. A stream with only a header has zero data records.

| Kind | One data record describes |
| --- | --- |
| `token` | One token, including its byte and trivia ranges |
| `cst` | One file's concrete syntax tree |
| `ast` | One file's abstract syntax tree, symbol table and node arenas |
| `names` | One file's name uses and bindings |
| `types` | One file's type information and generic instances |
| `mir` | One function body |

Each kind starts at version 1. An incompatible change increments that kind's version. Adding a field is compatible. Consumers ignore unfamiliar fields. The repository holds the current schemas and Git history retains earlier versions.

The schemas use JSON Schema draft 2020-12. The standard-library validator in `tools/stage_schema.py` accepts these keywords:

- `$schema` selects draft 2020-12. `$defs` and `$ref` refer to definitions in the same file using `#/$defs/NAME`.
- `type` takes one of `object`, `array`, `string`, `integer`, `boolean` or `null`.
- `properties` and `required` describe object fields. `items` describes each element of an array.
- `const` and `enum` constrain scalar values. `oneOf` requires exactly one matching alternative. `anyOf` allows overlapping alternatives, including untagged AST field structures.

IR and assembly use LLVM's text formats.

A MIR call with `op` equal to `direct` records the function in `target` and lists the arguments in parameter order. For an indirect `invoke`, the first input holds the callable. A function record with `cExport` set to true exposes its `function` name as a C symbol.