const assert = require("node:assert/strict");
const { readFileSync } = require("node:fs");
const { join } = require("node:path");
const { before, test } = require("node:test");
const onig = require("vscode-oniguruma");
const textmate = require("vscode-textmate");

let grammar;
before(async () => {
    await onig.loadWASM(readFileSync(require.resolve("vscode-oniguruma/release/onig.wasm")));
    const registry = new textmate.Registry({
        onigLib: Promise.resolve({
            createOnigScanner: patterns => new onig.OnigScanner(patterns),
            createOnigString: text => new onig.OnigString(text)
        }),
        loadGrammar: async () => {
            const path = join(__dirname, "../syntaxes/aoo.tmLanguage.json");
            return textmate.parseRawGrammar(readFileSync(path, "utf8"), path);
        }
    });
    grammar = await registry.loadGrammar("source.aoo");
});

function scan(text) {
    let state = textmate.INITIAL;
    const result = [];
    for (const line of text.split("\n")) {
        const { tokens, ruleStack } = grammar.tokenizeLine(line, state);
        state = ruleStack;
        for (const token of tokens) {
            result.push([line.slice(token.startIndex, token.endIndex), token.scopes.at(-1)]);
        }
    }
    return (word, scope) => assert.ok(result.some(([value, name]) => value === word && name === scope + ".aoo"),
        JSON.stringify(result));
}

test("comments, identifiers, literals and labels", () => {
    const has = scan("/* block\nend */ 'outer: for u32 名前 in 1'000..0xAA'FF { f('中', '\\n'); } // line");
    has("end ", "comment.block");
    has("'outer", "entity.name.label");
    has("for", "keyword.control");
    has("u32", "storage.type.primitive");
    has("名前", "variable.other");
    has("1'000", "constant.numeric");
    has("..", "keyword.operator");
    has("0xAA'FF", "constant.numeric");
    has("中", "string.quoted.single");
    has("\\n", "constant.character.escape");
    has("// line", "comment.line.double-slash");
});

test("raw fences, nested interpolations and double braces", () => {
    const has = scan('cr##"a "# \n\\n"##; fr#"{{ {f(T {x = "}"}, f"{y}")} }}"#; return #arith:wrapping(1.0e-3f64);');
    has("\\n", "string.quoted.double.raw");
    has("{{", "constant.character.escape.brace");
    has("}}", "constant.character.escape.brace");
    has("x", "variable.other");
    has("}", "string.quoted.double");
    has("y", "variable.other");
    has("return", "keyword.control");
    has("#arith:wrapping", "support.function.builtin");
    has("1.0e-3f64", "constant.numeric");
});

test("type declarations and recovery at the end of a line", () => {
    const has = scan('trait Move { void move(self); }\n"broken\nif true { return; }');
    has("Move", "entity.name.type");
    has("move", "entity.name.function");
    has("self", "variable.language");
    has("if", "keyword.control");
    has("true", "constant.language.boolean");
});

test("generic functions and documentation comments in hover code", () => {
    const has = scan("/// Summary\n//// Ordinary\nT first<type T>(T a) => a;\nsecond<Box<i32>>(a);\nleft < right");
    has("/// Summary", "comment.line.documentation");
    has("//// Ordinary", "comment.line.double-slash");
    has("first", "entity.name.function");
    has("second", "entity.name.function");
    has("left", "variable.other");
});

test("continue documentation comments only at the end of the line", () => {
    const { onEnterRules } = require("../language-configuration.json");
    const rule = (before, after = "") => onEnterRules.find(item =>
        new RegExp(item.beforeText).test(before) && new RegExp(item.afterText).test(after));
    assert.deepEqual(rule("    /// Text").action, { indent: "none", appendText: "/// " });
    assert.ok(rule("///"));
    for (const line of ["//", "////", "x; ///", "/* ///"]) assert.equal(rule(line), undefined);
    assert.equal(rule("///", " More"), undefined);
});