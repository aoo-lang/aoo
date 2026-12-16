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

A type instance lists its arguments in a flat `arguments` array. Each entry in `argumentPacks` gives the zero-based parameter `slot`, the `start` in `arguments` and the `length` of that pack. `runtimePacks` uses the same fields to locate runtime packs in the concrete signature's parameter list, in which a receiver is also a parameter. An empty pack has length zero. The instance's `expansions` list records the declarations, statements and expressions checked for each expanded element. Each expansion has a `path` from the outermost expansion to the innermost. A path step gives the source byte offset `site` and zero-based `element` at that site. A typed expression that selects a pack element can record its zero-based index as `packElement`.

A comparison can set `comparisonReversed` when its `target` receives the right operand as `self`. An inclusive comparison with overloaded equality also records its `equalityTarget` and, when applicable, `equalityInstance` and `equalityReversed`. Each reversal field applies only to its own call.

A MIR symbol assignment can include an `instance` identifying the selected generic specialization. A MIR call with `op` equal to `direct` records the function in `target` and lists the arguments in parameter order. For an indirect `invoke`, the first input holds the callable and the call omits `target` and `instance`. A function record with `cExport` set to true exposes its `function` name as a C symbol.

Expansion boundaries appear as `PackExpansion`, `FoldExpansion`, and `TraitFoldExpansion` in the CST. A `PackSelection` preserves the suffix label token. The AST records the selection separately from the selected name or path, and folds record `operationAt` and their optional `label`. Name uses that select a pack element carry an `expansion` range identifying the boundary. An instantiated value fold lists `foldPatterns` in left-fold order. Each path points to the expression records for its pattern and, after the first element, the actual binary step.