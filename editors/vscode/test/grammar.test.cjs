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

function tokenize(text) {
    let state = textmate.INITIAL;
    const result = [];
    for (const line of text.split("\n")) {
        const { tokens, ruleStack } = grammar.tokenizeLine(line, state);
        state = ruleStack;
        for (const token of tokens) {
            result.push([line.slice(token.startIndex, token.endIndex), token.scopes.at(-1)]);
        }
    }
    return result;
}

function scan(text) {
    const result = tokenize(text);
    return (word, scope) => assert.ok(result.some(([value, name]) => value === word && name === scope + ".aoo"),
        JSON.stringify(result));
}

function scopesAt(text, pattern) {
    const tokens = tokenize(text);
    return Array.from(text.matchAll(pattern), match => {
        let offset = 0;
        for (const [word, scope] of tokens) {
            offset += word.length;
            if (offset > match.index) return scope;
        }
        throw new Error("Missing token at " + match.index + " in " + text);
    });
}

test("string prefixes have their own scope and preserve quote fences", () => {
    const prefix = "storage.type.string.aoo";
    const source = 'c"abc"; f"{x}"; r"abc"; cr##"a"#\nb"##; fr#"{{x}} {f\"{x}\"}"#; done';
    const tokens = tokenize(source);
    assert.deepEqual(tokens.filter(([, scope]) => scope === prefix).map(([word]) => word), ["c", "f", "r", "cr", "fr", "f"]);
    scan(source)("done", "variable.other");
    assert.ok(tokens.some(([word, scope]) => word.includes('"#') && scope === "string.quoted.double.raw.aoo"));
    assert.ok(tokens.some(([word, scope]) => word === '"##' && scope === "string.quoted.double.raw.aoo"));
    for (const spelling of ['"abc"', "'c'", "'outer:", 'rc"abc"', 'rf"abc"', 'ff"abc"', 'cfr"abc"', 'λfr"abc"', '// f"abc"']) {
        assert.ok(tokenize(spelling).every(([, scope]) => scope !== prefix), spelling);
    }
});

test("foreign extensions leave unmatched quotes local to their arguments", () => {
    for (const args of ['an "open quote', "';:", 'f"{ }', '"(" \')\' r#"["# /* } */', 'f"{nested(")")}"']) {
        const source = `#vendor:write(${args}) u8 kept = 1;\nif true { return; }`;
        const has = scan(source);
        has("#vendor", "support.function.builtin");
        has("kept", "variable.other.constant");
        has("if", "keyword.control");
    }
    const multiline = '#vendor:write(\n  { @data ["}"] }\n  "open\n) u8 kept = 1;';
    scan(multiline)("kept", "variable.other.constant");
    scan('#arith:wrapping(3); #v:type(u8);')("#arith", "support.function.builtin");
});

test("comments, identifiers, literals and labels", () => {
    const has = scan("/* block\nend */ 'outer: for u32 名前 in 1'000..0xAA'FF { f('中', '\\n'); } // line");
    has("end ", "comment.block");
    has("'outer", "entity.name.label");
    has("for", "keyword.control");
    has("u32", "entity.name.type");
    has("名前", "variable.other");
    has("1'000", "constant.numeric");
    has("..", "keyword.operator");
    has("0xAA'FF", "constant.numeric");
    has("中", "string.quoted.single");
    has("\\n", "constant.character.escape");
    has("// line", "comment.line.double-slash");
});

test("expansion labels, selections and spread", () => {
    const has = scan("send(...'row(f(xs'row)), ...>>'step(Ns'step), 'r'); Point {... /* copy */ = source}; 'loop: for x in xs {}");
    has("...", "keyword.operator");
    has(">>", "keyword.operator");
    has("'row", "entity.name.label.expansion");
    has("'row", "entity.name.label.selection");
    has("'step", "entity.name.label.expansion");
    has("'step", "entity.name.label.selection");
    has("'loop", "entity.name.label");
    has("r", "string.quoted.single");
    has("=", "keyword.operator");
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
    has("#arith", "support.function.builtin");
    has("wrapping", "entity.name.function");
    has("1.0e-3f64", "constant.numeric");
});

test("compiler paths use the ordinary scopes after the compiler identifier", () => {
    for (const [source, parts] of [
        ["#target:c_library:enum:tag_of(a)", [["#target", "support.function.builtin"], ["c_library", "variable.other"],
            ["enum", "keyword.other"], ["tag_of", "entity.name.function"]]],
        ["#target:Arch arch", [["#target", "support.function.builtin"], ["Arch", "entity.name.type"], ["arch", "variable.other"]]],
        ["#target:Os:enum:variants:len", [["#target", "support.function.builtin"], ["Os", "entity.name.type"],
            ["enum", "keyword.other"], ["variants", "variable.other"], ["len", "variable.other"]]],
        ["#vendor:Block b", [["#vendor", "support.function.builtin"], ["Block", "entity.name.type"], ["b", "variable.other"]]],
        ["#vendor:count_bits(x)", [["#vendor", "support.function.builtin"], ["count_bits", "entity.name.function"]]],
        ['#build:flag("x")', [["#build", "support.function.builtin"], ["flag", "entity.name.function"]]],
    ]) {
        const has = scan(source);
        for (const [part, scope] of parts) has(part, scope);
        const ordinary = source.replace(/^#[^:]+/, "path");
        assert.deepEqual(tokenize(source).slice(1), tokenize(ordinary).slice(1), source);
    }
});

test("an enum's leading dup leaves its variant scopes unaltered", () => {
    const names = ["First", "Second", "lost"];
    const variants = "    First(u8), Second,\nelse:\n    lost\n";
    const policy = "    dup = auto if T:type:dup_auto;\n";
    const member = "    bool ready(self) => true;\n}";
    const scopes = body => tokenize("enum E<type T> {\n" + body + member).filter(([word]) => names.includes(word));
    const before = scopes(policy + variants);
    assert.deepEqual(before.map(([word]) => word), names);
    assert.deepEqual(before, scopes(variants + policy));
});

test("only interpolation delimiters use template expression punctuation", () => {
    const begin = "punctuation.definition.template-expression.begin.aoo";
    const end = "punctuation.definition.template-expression.end.aoo";
    const cases = [
        ['f"{{{x}}}"', [["{", begin], ["}", end]]],
        ['fr##"{T {x = \"}\"}} {send(f\"{y}\")}"##', [["{", begin], ["}", end], ["{", begin], ["{", begin], ["}", end], ["}", end]]],
        ['"{x}"; r"{x}"; c"{x}"; fr"{{x}}"; f"\\{x\\}"', []]
    ];
    for (const [source, expected] of cases) {
        const tokens = tokenize(source);
        assert.deepEqual(tokens.filter(([, scope]) => scope === begin || scope === end), expected, source);
    }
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

test("pack signatures and their hover results use AOO highlighting", () => {
    const signature = "void write<u8[auto]... Pieces, type... Ts>(Ts... values)";
    const has = scan(signature + '\nPieces = (pack "x=", "")\nTs = (pack u32, bool)');
    has("write", "entity.name.function");
    assert.deepEqual(tokenize(signature).filter(([value]) => /^\.{1,3}$/.test(value)),
        Array.from({ length: 3 }, () => ["...", "entity.name.type.aoo"]));
    has("x=", "string.quoted.double");
    has("u32", "entity.name.type");
    has("bool", "entity.name.type");
});

test("Ctrl+click can identify operator names and their uses as words", () => {
    const { wordPattern } = require("../language-configuration.json");
    const words = text => text.match(new RegExp(wordPattern, "g"));
    for (const name of ["op+", "op<<", "op==", "op[]!", "op[..]", "op if", "op in!"]) {
        assert.deepEqual(words("A:" + name + "(x)"), ["A", name, "x"]);
    }
    assert.deepEqual(words("A:op<<u8>"), ["A", "op<", "u8", ">"]);
    assert.deepEqual(words("A:op<<<u8>"), ["A", "op<<", "u8", ">"]);
    assert.deepEqual(words("a < b"), ["a", "<", "b"]);
    assert.deepEqual(words("xs[..n]"), ["xs", "[", "..", "n", "]"]);
    for (const op of ["+", "++", "!=", ">=", "<<", ">>=", "*=", "&&", "||"]) {
        assert.deepEqual(words("x" + op + "y"), ["x", op, "y"]);
    }
    assert.deepEqual(words("stop[数] + #size 'loop"), ["stop", "[", "数", "]", "+", "#size", "'loop"]);
});

test("completion triggers do not end a word", () => {
    const { wordPattern } = require("../language-configuration.json");
    const endsAtCaret = text => Array.from(text.matchAll(new RegExp(wordPattern, "g")))
        .some(match => match.index + match[0].length === text.length);
    for (const text of ["str.", "p->", "Map<", "Map<Map<", "i <", "std:", "#"]) {
        assert.equal(endsAtCaret(text), false, text);
    }
    for (const text of ["a..", "x -", "Option<u8>"]) {
        assert.equal(endsAtCaret(text), true, text);
    }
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

const { contributes } = require("../package.json");
const { scopes } = contributes.semanticTokenScopes.find(entry => entry.language === "aoo");

test("module path and import keywords share the semantic fallback scope", () => {
    assert.deepEqual(scopes.keyword, ["keyword.other"]);
    const [keyword] = scopes.keyword;
    scan("import std:Hash;")("import", keyword);
    scan("u32 call() => module:read();")("module", keyword);
});

test("type brackets and operator names opt out of bracket pair colors", () => {
    const { unbalancedBracketScopes } = contributes.grammars[0];
    const brackets = text => tokenize(text).filter(([value]) => value.includes("[") || value.includes("]"));
    for (const type of ["u32[]", "T![N]", "Box<T>[]", "u8[2][3]", "[]u32(~u32)", "[u8]u32()"]) {
        const tokens = brackets(type + " data");
        assert.equal(tokens.length, type.match(/[\[\]]/g).length, type);
        for (const [, key] of tokens) {
            assert.equal(key, scopes.type[0] + ".bracket.aoo");
            assert.ok(unbalancedBracketScopes.includes(key));
        }
    }
    for (const name of ["op[]", "op[]!", "op[..]", "op[..]!"]) {
        const [[value, key]] = brackets("A:" + name + "(self)");
        assert.equal(value, name);
        assert.equal(key, scopes.aooOperator[0] + ".bracket.aoo");
        assert.ok(unbalancedBracketScopes.includes(key));
    }
    for (const [, key] of brackets("items[i]; A[i]; a[0..n]; [1, 2];")) assert.ok(!unbalancedBracketScopes.includes(key));
});

test("callable and grouped type parentheses share the type bracket scope", () => {
    const bracket = scopes.type[0] + ".bracket.aoo";
    const { unbalancedBracketScopes } = contributes.grammars[0];
    assert.ok(unbalancedBracketScopes.includes(bracket));
    const placements = [
        ["", " value;"],
        ["void accept(", " callback) {}"],
        ["", " make() {}"],
        ["type Holder { public ", " field; }"],
        ["type Callback = ", ";"],
        ["auto value = input as ", ";"],
        ["use<", ">(input);"]
    ];
    for (const type of ["[]void()", "[u64!]u64(u64)", "u64(u64)", "[]int(~void*?)", "[](u64(u64))(u8)", "(u32~>void)*", "(Show & Both)*"]) {
        for (const [before, after] of placements) {
            const source = before + type + after;
            const expected = Array.from(source.matchAll(/[()]/g), ({ index }) =>
                index >= before.length && index < before.length + type.length ? bracket : "source.aoo");
            assert.deepEqual(scopesAt(source, /[()]/g), expected, source);
        }
        const reflection = "u64 size = (" + type + "):type:size;";
        assert.deepEqual(scopesAt(reflection, /[()]/g),
            Array.from(reflection.matchAll(/[()]/g), () => bracket), reflection);
    }
    assert.deepEqual(scopesAt("(u64) target;", /[()]/g), [bracket, bracket]);
    assert.deepEqual(scopesAt("(Show & Both)* target;", /&/g), ["entity.name.type.operator.aoo"]);
    assert.deepEqual(scopesAt("a & b;", /&/g), ["keyword.operator.aoo"]);
});

test("ordinary call, grouping, declaration and lambda parentheses stay structural", () => {
    for (const source of [
        "f(x);",
        "Value(item);",
        "(a + b) * c;",
        "u64 f(u64 x) => x;",
        "auto f = [] u64 (u64 x) => x;",
        "auto f = [] void () {};"
    ]) {
        assert.deepEqual(scopesAt(source, /[()]/g),
            Array.from(source.matchAll(/[()]/g), () => "source.aoo"), source);
    }
});

test("a quote after a string prefix closes automatically", () => {
    // VS Code doesn't close a lone quote after a word character, so each prefix needs its own pair.
    const { autoClosingPairs } = require("../language-configuration.json");
    for (const prefix of ["", "c", "f", "r", "cr", "fr"]) {
        const pair = autoClosingPairs.find(({ open }) =>
            open.endsWith("\"") && open.length === Math.min(prefix.length, 1) + 1 && `${prefix}"`.endsWith(open));
        assert.deepEqual([pair?.close, pair?.notIn], ["\"", ["string", "comment"]], prefix);
    }
});

test("only compile-time angle delimiters participate in native bracket matching", () => {
    const { brackets, colorizedBracketPairs, autoClosingPairs, surroundingPairs } = require("../language-configuration.json");
    const structuralPairs = [["{", "}"], ["[", "]"], ["(", ")"]];
    assert.deepEqual(brackets, [...structuralPairs, ["<", ">"]]);
    assert.deepEqual(colorizedBracketPairs, structuralPairs);
    assert.ok(autoClosingPairs.every(({ open, close }) => open !== "<" && close !== ">"));
    assert.ok(surroundingPairs.every(([open, close]) => open !== "<" && close !== ">"));

    const { unbalancedBracketScopes } = contributes.grammars[0];
    const cases = [
        ["void use<type T>(); use<T>();", "<><>"],
        ["use<>()", "<>"],
        ["use<\n    Box<Box<u8>>\n>();", "<<<>>>"],
        ["bool op<<type T>(self, T x); bool op<<<type T>(self, T x);", "<><>"],
        ["bool op==<type U>(self, U other) if U == String || is_bytes<U> {}", "<><>"],
        ["u8* op[]<type T>(self, T x) => void;", "<>"],
        ["use<u8~>void>(); use<...<<(Ts)>(); use<...<<'a(Ts'a)>();", "<><><>"],
        ["use<...&&(Bs)>(); use<...||(Bs)>(); use<(foo(T))>();", "<><><>"],
        ["void defaults<type... Ts := u8; u16>() {}", "<>"],
        ['use<"Hello; <world>">(); use</* <note> */ u8>();', "<><>"],
        ["if (x<y && y>z) { x << s; x >> s; }", ""],
        ["u32~>void f() => p->value; A:op<(x); A:op<<(x);", ""],
        ['"a < b > c"; // <T>\n/* <T> */', ""]
    ];
    for (const [source, expected] of cases) {
        const angles = tokenize(source).filter(([value, scope]) =>
            /[<>]/.test(value) && !unbalancedBracketScopes.includes(scope) && !/^(comment|string)\./.test(scope));
        assert.equal(angles.map(([value]) => value.replace(/[^<>]/g, "")).join(""), expected, source);
        for (const [, scope] of angles) assert.equal(scope, scopes.type[0] + ".aoo", source);
    }
});

test("visibility sections and declarations share the semantic modifier scope", () => {
    assert.deepEqual(scopes.aooVisibility, ["storage.modifier"]);
    for (const word of ["public", "private"]) {
        for (const line of [word, word + ":", word + " type Box {}", word + " i32 get(self)"]) {
            scan(line)(word, scopes.aooVisibility[0]);
        }
    }
});

test("module paths in hovers use the namespace scope of source declarations", () => {
    const has = scan("module std:json");
    has("module", "keyword.other");
    for (const name of ["std", "json"]) has(name, "entity.name.namespace");
    const nested = scan("module a:b:名前;");
    for (const name of ["a", "b", "名前"]) nested(name, "entity.name.namespace");
    assert.deepEqual(scopes.namespace, ["entity.name.namespace"]);
});

test("hover names and signatures use the semantic fallback scopes", () => {
    const cases = [
        ["(view) T![] items", "items", "aooConstant"],
        ["(view) i32! counter", "counter", "aooMutable"],
        ["(parameter) i64 fe", "fe", "aooConstant"],
        ["(parameter) ~i64 fe", "fe", "aooConstant"],
        ["(parameter) i64! fe", "fe", "aooMutable"],
        ["(parameter) ~i64! fe", "fe", "aooMutable"],
        ["(local) ~u32!* ptr", "ptr", "aooConstant"],
        ["(capture) u64! count", "count", "aooMutable"],
        ["(capture) auto base", "base", "aooConstant"],
        ["(local) ~Box! self", "self", "aooSelf"],
        ["(global) u8! flags", "flags", "aooMutable"],
        ["(field) usize usize..usize:start", "start", "property"],
        ["(variant) Shape:Round(Circle)", "Round", "enumMember"],
        ["(comptime) u64 N", "N", "aooConstant"],
        ["(comptime) u64 total<u64 N>", "total", "aooConstant"],
        ["(literal) u8 = 127", "u8", "type"],
        ["usize T![]:len(self)", "len", "method"],
        ["bool Box:op==(self, Box other)", "op==", "aooOperator"],
        ["bool Box:op if(self)", "op if", "aooOperator"],
        ["Box:op i32(~self)", "op", "aooOperator"]
    ];
    for (const [line, name, kind] of cases) {
        const has = scan(line);
        if (line.startsWith("(")) has(line.split(" ")[0], "storage.modifier");
        has(name, scopes[kind][0]);
    }
    const has = scan("void take(T a, ~u32! copy, u32!* p, u8[]! data, ~Text label)");
    has("take", scopes.function[0]);
    for (const name of ["a", "p", "label"]) has(name, scopes.aooConstant[0]);
    for (const name of ["copy", "data"]) has(name, scopes.aooMutable[0]);
    const generic = scan("void f(Box<T> value, Array<u8>! target)");
    generic("value", scopes.aooConstant[0]);
    generic("target", scopes.aooMutable[0]);
    for (const name of ["op++", "op--", "op+", "op in!"]) scan("void " + name + "(self!)")(name, scopes.aooOperator[0]);
    for (const word of ["*", "!", "~", ".."]) scan("a * b; x!; ~x; 0..n")(word, "keyword.operator");
    assert.deepEqual(scopes.aooOperator, ["entity.name.operator", "entity.name.function"]);
});

test("label hover keeps the label scope separate from the category", () => {
    const has = scan("(label) 'outer");
    has("(label)", "storage.modifier");
    has("'outer", "entity.name.label");
});

test("type names, null literals and default placeholders in hover code", () => {
    const literal = scopes.aooLiteral[0];
    const pointer = scan("(literal) void*? = void");
    pointer("void", scopes.type[0]);
    pointer("void", literal);
    scan("(literal) []i32()? = void")("void", literal);
    scan("(parameter) i64*? ptr := void")("void", literal);
    scan("(default) auto")("auto", literal);
    const placeholder = scan('(default) auto = "aa"');
    placeholder("(default)", "storage.modifier");
    placeholder("auto", literal);
    placeholder("aa", "string.quoted.double");
    scan("f(auto, x)")("auto", literal);
    scan("u8[auto] bytes")("auto", literal);
    scan("(skip) void")("void", literal);
    for (const word of ["auto", "void"]) scan("dup = " + word)(word, literal);
});

test("auto and void only use type scopes in type positions", () => {
    const type = scopes.type[0] + ".aoo";
    const literal = scopes.aooLiteral[0] + ".aoo";
    const cases = [
        ["auto a = 1;", [type]],
        ["auto! changed = 2;", [type]],
        ["auto f() => 1;", [type]],
        ["value as auto;", [type]],
        ["void run() {}", [type]],
        ["type NoValue = void;", [type]],
        ["enum Untagged as void { yes(u32) }", [type]],
        ["f<void>();", [type]],
        ["[]void() callback;", [type]],
        ["u32~>void stream;", [type]],
        ["expr else return auto;", [literal]],
        ["u8[auto] bytes;", [literal]],
        ["for void in items {}", [literal]],
        ["import std:io:{write as void, *};", [literal]],
        ["export std:io:{write as void, *};", [literal]],
        ["auto [void, x] = p;", [type, literal]],
        ["auto {a = void, b} = item;", [type, literal]],
        ["type A { dup = auto; }", [literal]],
        ["type A { dup = void; }", [literal]],
        ["auto value = void;", [type, literal]],
        ["void*? p = void;", [type, literal]],
        ["p == void;", [literal]],
        ["take(auto, void);", [literal, literal]],
        ["take(x := auto, y := void);", [literal, literal]],
        ["take<x := auto, y := void>();", [literal, literal]]
    ];
    for (const [source, expected] of cases) {
        assert.deepEqual(scopesAt(source, /\b(?:auto|void)\b/g), expected, source);
    }
});

test("parameter pack suffixes use one type-colored token", () => {
    const type = scopes.type[0] + ".aoo";
    const cases = [
        ["void write<u8[auto]... Pieces, type... Ts>(Ts... values) {}", 3],
        ["void kinds<trait... Traits, enum... Enums, usize... Sizes>()", 3],
        ["void compound(lower... a, Box<Item>... b, u8*?... c, []u8()... d, (usize..usize)... e)", 5],
        ["void iterators(u32~>^... xs) {}", 1],
        ["void spaced(lower...name,\n    u8... /* comment */ bytes,\n    u16...\n    words)", 3]
    ];
    for (const [source, count] of cases) {
        const dots = tokenize(source).filter(([value]) => /^\.{1,3}$/.test(value) && value !== "..");
        assert.deepEqual(dots, Array.from({ length: count }, () => ["...", type]), source);
    }
});

test("other ellipses retain their syntax scopes", () => {
    const operator = "keyword.operator.aoo";
    const source = "f<...Pieces>(...args); ...+(xs); ...+'fold(xs); ...|(Ts); { ... } { ... = obj }";
    assert.deepEqual(tokenize(source).filter(([value]) => /^\.{1,3}$/.test(value)),
        Array.from({ length: 7 }, () => ["...", operator]));
    const has = scan('a.member; 0..n; 0..=n; "type... Ts"; /* u8... bytes */');
    has(".", "punctuation.separator");
    has("..", "keyword.operator");
    has("..=", "keyword.operator");
    has("type... Ts", "string.quoted.double");
    has(" u8... bytes ", "comment.block");
});

test("AOO style defaults only contribute the two font properties", () => {
    const defaults = contributes.configurationDefaults;
    assert.equal(defaults["[aoo]"]["editor.semanticHighlighting.enabled"], true);
    assert.deepEqual(defaults["editor.semanticTokenColorCustomizations"].rules, {
        "*.aooView:aoo": { italic: true },
        "*.aooModification:aoo": { underline: true }
    });
});

test("the word pattern preserves lexer symbols used as words", () => {
    const lexer = readFileSync(join(__dirname, "../../../src/frontend/syntax/lexer.hpp"), "utf8");
    const table = lexer.split("Symbol symbols[] = {")[1].split("};")[0];
    const symbols = [...table.matchAll(/\{"([^"]+)"/g)].map(([, spelling]) => spelling);
    const separators = new Set([..."(){},;:.", "->"]);
    const { wordPattern } = require("../language-configuration.json");
    const words = text => text.match(new RegExp(wordPattern, "g"));
    for (const symbol of symbols) {
        for (const [left, right] of [["one", "two"], ["左", "右"], ["alpha ", " beta"]]) {
            const separated = separators.has(symbol) || (symbol === "<" && !left.endsWith(" "));
            const expected = separated ? [left.trim(), right.trim()] : [left.trim(), symbol, right.trim()];
            assert.deepEqual(words(left + symbol + right), expected);
        }
    }
});

test("qualified type and binding hover lines retain their scopes", () => {
    let has = scan("trait std:Clone");
    has("trait", "storage.type");
    has("std", "entity.name.namespace");
    has("Clone", "entity.name.type");
    has = scan("(alias = io) module io2");
    has("(alias = io)", "storage.modifier");
    has("module", "keyword.other");
    has("io2", "entity.name.namespace");
    has = scan("export (global) u64 limit");
    has("export", "keyword.other");
    has("limit", "variable.other.constant");
    has = scan("import module io");
    has("import", "keyword.other");
    has("io", "entity.name.namespace");
    has = scan("(global) u64 std:memory:limit");
    has("(global)", "storage.modifier");
    has("memory", "entity.name.namespace");
    has("limit", "variable.other.constant");
    has = scan("void*? std:memory:allocRaw(usize size)");
    has("memory", "entity.name.namespace");
    has("allocRaw", "entity.name.function");
    has("size", "variable.other.constant");
    scan("(alias = free) void release(~void*? _Block)")("release", "entity.name.function");
});

test("hover grammar skips ordinary import statements and qualified calls", () => {
    scan("import module geo:flat as plane;")("as", "keyword.other");
    const has = scan("    Counter:add(c!, 3);");
    has("Counter", "entity.name.type");
    has("add", "entity.name.function");
});

test("styled import hovers include qualified paths and compile-time constraints", () => {
    let has = scan("import ^ std:panic(u8[] message)");
    has("std", "entity.name.namespace");
    has("panic", "entity.name.function");
    has("message", "variable.other.constant");
    has = scan("import void std:io:print<u8[auto]... Pieces, type... Ts>(Ts... args) if Pieces:len == 0");
    has("io", "entity.name.namespace");
    has("print", "entity.name.function");
    has("if", "keyword.control");
    has = scan("export type std:container:Array<type T>");
    has("container", "entity.name.namespace");
    has("Array", "entity.name.type");
    has = scan("(alias = std:container:Array) type Arr<type T>");
    has("(alias = std:container:Array)", "storage.modifier");
    has("Arr", "entity.name.type");
    has = scan("(alias = std:io) module io2");
    has("(alias = std:io)", "storage.modifier");
    has("io2", "entity.name.namespace");
});