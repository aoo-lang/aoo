const assert = require("node:assert/strict");
const { readFileSync } = require("node:fs");
const { join } = require("node:path");
const { test } = require("node:test");
const { runInNewContext } = require("node:vm");
const ts = require("typescript");

const DiagnosticSeverity = { Error: 0, Warning: 1, Hint: 3 };
const DiagnosticTag = { Unnecessary: 1 };

function createClient(output = {}, level = "off", runtime = {}) {
    const changes = new Set(), closes = new Set();
    const subscribe = (listeners, callback) => {
        listeners.add(callback);
        return { dispose() { listeners.delete(callback); } };
    };
    const workspace = {
        textDocuments: runtime.documents ?? [],
        onDidChangeTextDocument: callback => subscribe(changes, callback),
        onDidCloseTextDocument: callback => subscribe(closes, callback)
    };
    class CancellationTokenSource {
        constructor() {
            this.listeners = new Set();
            this.token = {
                isCancellationRequested: false,
                onCancellationRequested: callback => subscribe(this.listeners, callback)
            };
        }
        cancel() {
            this.token.isCancellationRequested = true;
            for (const callback of this.listeners) callback();
        }
        dispose() {
            this.listeners.clear();
        }
    }
    class FoldingRange {
        constructor(start, end, kind) {
            Object.assign(this, { start, end, kind });
        }
    }
    class Position {
        constructor(line, character) {
            Object.assign(this, { line, character });
        }
    }
    class InlayHint {
        constructor(position, label) {
            Object.assign(this, { position, label });
        }
    }
    class CancellationError extends Error {}
    class LanguageClient {
        constructor(id, name, launch, options) {
            this.middleware = options.middleware;
        }
        createDefaultErrorHandler() { return {}; }
    }
    function load(module) {
        const source = readFileSync(join(__dirname, "../src", module + ".ts"), "utf8");
        const { outputText } = ts.transpileModule(source, {
            compilerOptions: { module: ts.ModuleKind.CommonJS, target: ts.ScriptTarget.ES2022 }
        });
        const exports = {};
        runInNewContext(outputText, {
            exports, performance, setTimeout, clearTimeout, ...runtime,
            require(name) {
                if (name === "vscode") return { DiagnosticSeverity, DiagnosticTag, CancellationTokenSource, CancellationError,
                    FoldingRange, Position, InlayHint, workspace, extensions: runtime.extensions ?? { getExtension() {} } };
                if (name === "vscode-languageclient/node") return { LanguageClient };
                if (name === "./editRequests") return load("editRequests");
                if (name === "./inlayCache") return load("inlayCache");
                return require(name);
            }
        });
        return exports;
    }
    const { AooLanguageClient } = load("languageServer");
    return Object.assign(new AooLanguageClient("aoo", output, {}, level), {
        change(document, contentChanges = [{}]) {
            ++document.version;
            for (const callback of changes) callback({ document, contentChanges });
        },
        close(document) {
            document.isClosed = true;
            for (const callback of closes) callback(document);
        },
        CancellationTokenSource, CancellationError
    });
}

test("AOO warnings tagged unnecessary are shown as hints", () => {
    const client = createClient();
    const warning = {
        source: "aoo", code: "flow.unreachable", severity: DiagnosticSeverity.Warning, tags: [1],
        message: "Unreachable code.", range: { start: 1, end: 20 }, relatedInformation: [{ message: "note" }]
    };
    const linked = { ...warning, code: { value: warning.code, target: "file:///docs" } };
    const modifier = { ...warning, code: "parse.ignored-compiler-identifier", message: "Ignored modifier.", range: { start: 5, end: 16 } };
    const unused = { ...warning, code: "unused.variable", message: "The variable is never used." };
    const unchanged = [
        { ...warning, source: "other" },
        { ...warning, severity: DiagnosticSeverity.Error },
        { ...warning, code: "flow.never-returns", tags: [] },
        { ...warning, code: "own.self-assignment", tags: [] }
    ];
    const expected = [warning, linked, modifier, unused].map(item => ({ ...item, severity: DiagnosticSeverity.Hint }));
    const input = structuredClone([warning, linked, modifier, unused, ...unchanged]);
    const forwarded = [];
    client.middleware.handleDiagnostics("file:///a.aoo", input, (uri, items) => forwarded.push([uri, items]));
    assert.deepEqual(forwarded, [["file:///a.aoo", [...expected, ...unchanged]]]);
});

test("quick fixes are only returned for the document version that requested them", async () => {
    const provide = createClient().middleware.provideCodeActions;
    const doc = { version: 1, isClosed: false };
    const token = { isCancellationRequested: false };
    const actions = [{ title: "Replace separator" }];
    const request = () => provide(doc, {}, {}, token, async () => actions);
    assert.equal(await request(), actions);
    const pending = request();
    doc.version++;
    assert.equal(await pending, undefined);
    assert.equal(await request(), actions);
    const closed = request();
    doc.isClosed = true;
    assert.equal(await closed, undefined);
    doc.isClosed = false;
    const cancelled = request();
    token.isCancellationRequested = true;
    assert.equal(await cancelled, undefined);
});

test("clangd owns raw header diagnostics while AOO keeps import errors", () => {
    const header = { scheme: "file", fsPath: "E:/test/api.h" };
    const source = { scheme: "file", fsPath: "E:/test/main.aoo" };
    const fromClang = { source: "clang", code: "pp_hash_error" };
    const raw = { source: "aoo", code: { value: "c.1353" } };
    const imported = { source: "aoo", code: "resolve.c-declaration" };
    const original = [raw, imported, fromClang];
    const collect = (client, uri) => {
        let result;
        client.middleware.handleDiagnostics(uri, original, (_, diagnostics) => { result = diagnostics; });
        return Array.from(result);
    };
    const clangd = createClient({}, "off", { extensions: { getExtension: name =>
        name === "llvm-vs-code-extensions.vscode-clangd" ? {} : undefined } });
    assert.deepEqual(collect(clangd, header), [imported, fromClang]);
    assert.deepEqual(collect(clangd, source), original);
    assert.deepEqual(collect(createClient(), header), original);
});

test("rename discards edits when another affected document changes or reopens", async () => {
    const main = { uri: "file:///main.aoo", version: 2 };
    const lib = { uri: "file:///lib.aoo", version: 1 };
    const documents = [main, lib];
    const client = createClient({}, "off", { documents });
    const edit = { entries: () => [[main.uri, []], [lib.uri, []]] };
    const token = { isCancellationRequested: false };
    const request = () => client.middleware.provideRenameEdits(main, {}, "name", token, async () => edit);
    assert.equal(await request(), edit);
    const changed = request();
    lib.version++;
    await assert.rejects(changed, client.CancellationError);
    const reopened = request();
    documents[1] = { ...lib };
    await assert.rejects(reopened, client.CancellationError);
});

test("verbose document highlights log the caret and outcome without changing results", async () => {
    const lines = [];
    const client = createClient({ appendLine: line => lines.push(line) }, "info");
    const document = { uri: "file:///x.aoo", version: 4 };
    const position = { line: 1, character: 12 };
    const provide = client.middleware.provideDocumentHighlights;
    const matches = [{}, {}];
    assert.equal(await provide(document, position, {}, () => matches), matches);
    assert.equal(lines.length, 0);
    client.setLogLevel("verbose");
    assert.equal(await provide(document, position, {}, () => matches), matches);
    assert.match(lines[0], /x\.aoo:2:13 version=4 current=4 matches=2$/);
    await provide(document, position, {}, () => []);
    assert.match(lines[1], /matches=0$/);
    const token = { isCancellationRequested: false };
    assert.equal(await provide(document, position, token, () => {
        document.version++;
        token.isCancellationRequested = true;
        return null;
    }), undefined);
    assert.match(lines[2], /version=4 current=5 cancelled$/);
});

function fakeTimers() {
    let now = 0, next = 0;
    const deadlines = new Map();
    return {
        performance: { now: () => now },
        setTimeout(callback, delay) {
            deadlines.set(++next, { due: now + delay, callback });
            return next;
        },
        clearTimeout(id) {
            deadlines.delete(id);
        },
        advance(time) {
            now += time;
            for (const [id, timer] of deadlines) {
                if (timer.due > now) continue;
                deadlines.delete(id);
                void timer.callback();
            }
        }
    };
}

test("background providers coalesce duplicate requests and keep different viewports", async () => {
    const timers = fakeTimers();
    const client = createClient({}, "off", timers);
    const document = { uri: "file:///test.aoo", languageId: "aoo", version: 1, offsetAt: p => p.line };
    const first = new client.CancellationTokenSource(), second = new client.CancellationTokenSource();
    const calls = [];
    const range = line => ({ start: { line, character: 0 }, end: { line: line + 10, character: 0 } });
    const { provideInlayHints, provideDocumentSemanticTokens, provideFoldingRanges } = client.middleware;
    const hints = (line, token) => provideInlayHints(document, range(line), token, (_, viewport) => {
        calls.push(viewport.start.line);
        return [viewport.start.line];
    });
    client.change(document);
    const cancelled = hints(0, first.token);
    const retained = hints(0, second.token);
    const different = hints(40, second.token);
    const tokens = provideDocumentSemanticTokens(document, second.token, () => {
        calls.push("tokens");
        return {};
    });
    const folding = provideFoldingRanges(document, {}, second.token, () => {
        calls.push("folding");
        return [];
    });
    first.cancel();
    assert.equal(await cancelled, undefined);
    timers.advance(149);
    assert.deepEqual(calls, []);
    timers.advance(1);
    assert.deepEqual(await retained, [0]);
    assert.deepEqual(await different, [40]);
    await Promise.all([tokens, folding]);
    assert.deepEqual(calls, [0, 40, "tokens", "folding"]);
});

test("folding keeps earlier sections and adapts the final section and nested EOF ranges for sticky scroll", async () => {
    const { middleware: { provideFoldingRanges: provide } } = createClient();
    const rows = ["public:", "i32 first() => 1;", "", "private:", "void second() {",
        "    if (true) {", "        first();", "    }", "}"];
    const section = Object.freeze({ start: 0, end: 2, kind: "region" });
    const tail = Object.freeze({ start: 3, end: 8, kind: "region" });
    const body = Object.freeze({ start: 4, end: 8 });
    const inner = Object.freeze({ start: 6, end: 8, kind: "comment" });
    const oneLineAfterClipping = Object.freeze({ start: 7, end: 8 });
    const source = Object.freeze([section, tail, body, inner, oneLineAfterClipping]);
    const context = {};
    const token = { isCancellationRequested: false };
    const cases = [
        { eol: "\n", trailingNewline: false, finalVisibility: "private:" },
        { eol: "\r\n", trailingNewline: false, finalVisibility: "public:" },
        { eol: "\n", trailingNewline: true, finalVisibility: "public:" },
        { eol: "\r\n", trailingNewline: true, finalVisibility: "private:" }
    ];
    for (const { eol, trailingNewline, finalVisibility } of cases) {
        rows[0] = finalVisibility === "private:" ? "public:" : "private:";
        rows[3] = finalVisibility;
        const text = rows.join(eol) + (trailingNewline ? eol : "");
        const document = { version: 1, lineCount: text.split(/\r?\n/).length };
        const ranges = await provide(document, context, token, (requested, requestedContext, requestedToken) => {
            assert.equal(requested, document);
            assert.equal(requestedContext, context);
            assert.equal(requestedToken, token);
            return Promise.resolve(source);
        });
        if (trailingNewline) {
            assert.equal(ranges, source);
        } else {
            assert.equal(ranges[0], section);
            assert.deepEqual(Array.from(ranges, ({ start, end, kind }) => [start, end, kind]), [
                [0, 2, "region"], [3, 7, "region"], [4, 7, undefined], [6, 7, "comment"]
            ]);
        }
    }
});

test("folding preserves empty and cancelled results and drops folds that become single-line", async () => {
    const { middleware: { provideFoldingRanges: provide } } = createClient();
    const token = { isCancellationRequested: false };
    const document = { version: 1, lineCount: 2 };
    for (const result of [[], null, undefined]) {
        assert.equal(await provide(document, {}, token, () => result), result);
    }
    const fold = [{ start: 0, end: 1 }];
    assert.equal((await provide(document, {}, token, () => fold)).length, 0);
    const pending = provide(document, {}, token, () => fold);
    token.isCancellationRequested = true;
    assert.equal(await pending, undefined);
    assert.equal(await provide(document, {}, token, () => assert.fail("cancelled request reached the provider")), undefined);
});

test("highlights wait only for edits and resume by 500 ms under continuous input", async () => {
    const timers = fakeTimers();
    const client = createClient({}, "off", timers);
    const document = { uri: "file:///test.aoo", languageId: "aoo", version: 1 };
    const { token } = new client.CancellationTokenSource();
    const calls = [];
    const query = line => client.middleware.provideDocumentHighlights(document, { line, character: 0 }, token, (_, at) => {
        calls.push([document.version, at.line]);
        return [];
    });
    await query(0);
    assert.deepEqual(calls, [[1, 0]]);
    client.change(document);
    let pending = query(1);
    for (let i = 0; i < 6; i++) {
        timers.advance(80);
        client.change(document);
        assert.equal(await pending, undefined);
        pending = query(i + 2);
    }
    timers.advance(19);
    assert.equal(calls.length, 1);
    timers.advance(1);
    await pending;
    assert.deepEqual(calls.at(-1), [8, 7]);
    client.change(document);
    const closed = query(8);
    client.close(document);
    assert.equal(await closed, undefined);
    timers.advance(150);
    assert.equal(calls.length, 2);
});

test("an edit cancels the shared transport and discards results for the earlier text", async () => {
    const timers = fakeTimers();
    const client = createClient({}, "off", timers);
    const document = { uri: "file:///test.aoo", languageId: "aoo", version: 1 };
    const { token } = new client.CancellationTokenSource();
    const provide = client.middleware.provideDocumentSemanticTokens;
    let finish, transport;
    const response = new Promise(resolve => finish = resolve);
    client.change(document);
    const stale = provide(document, token, (_, shared) => {
        transport = shared;
        return response;
    });
    timers.advance(150);
    assert.equal(transport.isCancellationRequested, false);
    client.change(document);
    assert.equal(transport.isCancellationRequested, true);
    finish({ data: "old version" });
    await assert.rejects(stale, client.CancellationError);
    const current = provide(document, token, () => ({ data: "new version" }));
    timers.advance(150);
    assert.deepEqual(await current, { data: "new version" });
});

function hintEditor(source) {
    const timers = fakeTimers();
    const client = createClient({}, "off", timers);
    const { token } = new client.CancellationTokenSource();
    const document = {
        version: 1, languageId: "aoo",
        positionAt(offset) {
            const lines = source.slice(0, offset).split("\n");
            return { line: lines.length - 1, character: lines.at(-1).length };
        },
        offsetAt({ line, character }) {
            const lines = source.split("\n");
            if (line >= lines.length) return source.length;
            return lines.slice(0, line).reduce((sum, text) => sum + text.length + 1, 0) + character;
        }
    };
    const range = (start, end) => ({ start: document.positionAt(start), end: document.positionAt(end) });
    const request = (next, viewport = range(0, source.length), consumer = token) =>
        client.middleware.provideInlayHints(document, viewport, consumer, next);
    return {
        client, document, range, request,
        hint(start, end, label, prefix = false) {
            const expression = range(start, end);
            return { label, position: prefix ? expression.start : expression.end, data: { expression } };
        },
        edit(...edits) {
            const changes = edits.map(([rangeOffset, rangeLength, text]) => ({ rangeOffset, rangeLength, text }));
            for (const [offset, length, text] of edits.sort((a, b) => b[0] - a[0]))
                source = source.slice(0, offset) + text + source.slice(offset + length);
            client.change(document, changes);
        },
        async refresh(hints, viewport) {
            const result = request(() => hints, viewport);
            timers.advance(150);
            assert.equal(await result, hints);
        }
    };
}

test("an interrupted hint request keeps shifted conversions but drops edited expressions", async () => {
    const editor = hintEditor("return obj;\r\n");
    const original = editor.hint(7, 10, " as T!*?");
    await editor.refresh([original]);
    editor.edit([0, 0, "    \r\n"]);
    const pending = editor.request(() => assert.fail("obsolete request sent"));
    editor.edit([6, 0, "/*😺*/ "], [0, 6, ""]);
    const moved = await pending;
    assert.deepEqual(Array.from(moved, hint => [hint.label, hint.position]), [
        [" as T!*?", { line: 0, character: 17 }]
    ]);
    assert.deepEqual(original.position, { line: 0, character: 10 });

    const changed = editor.request(() => assert.fail("obsolete request sent"));
    editor.edit([14, 3, "other"]);
    assert.equal((await changed).length, 0);
    await editor.refresh([editor.hint(14, 19, " as u64")]);
    editor.edit([0, 0, " "]);
    const extended = editor.request(() => assert.fail("obsolete request sent"));
    editor.edit([20, 0, "2"]);
    assert.equal((await extended).length, 0);
});

test("partial hint refresh, explicit cancellation and multiline expression invalidation", async () => {
    const e = hintEditor("a +\nb;\nx;\ny;\n");
    const pair = [e.hint(0, 5, "(", true), e.hint(0, 5, ") as u64")];
    await e.refresh([...pair, e.hint(7, 8, " as u32"), e.hint(10, 11, " as u8")]);
    await e.refresh([], e.range(7, 11));
    e.edit([0, 0, "\n"]);
    const cancel = new e.client.CancellationTokenSource();
    const cancelled = e.request(() => assert.fail(), undefined, cancel.token);
    cancel.cancel();
    assert.equal(await cancelled, undefined);
    const moved = e.request(() => assert.fail());
    e.edit([0, 0, "\n"]);
    assert.deepEqual(Array.from(await moved, h => [h.label, h.position.line]), [
        ["(", 2], [") as u64", 3], [" as u8", 5]
    ]);
    const edited = e.request(() => assert.fail());
    e.edit([4, 1, "-"]);
    assert.deepEqual(Array.from(await edited, h => h.label), [" as u8"]);
    const closed = e.request(() => assert.fail());
    e.client.close(e.document);
    assert.equal(await closed, undefined);
});