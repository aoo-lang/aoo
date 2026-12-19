const assert = require("node:assert/strict");
const { readFileSync } = require("node:fs");
const { join } = require("node:path");
const { test } = require("node:test");
const { runInNewContext } = require("node:vm");
const ts = require("typescript");

const DiagnosticSeverity = { Error: 0, Warning: 1, Hint: 3 };

function createClient(output = {}, level = "off", runtime = {}) {
    const changes = new Set(), closes = new Set();
    const subscribe = (listeners, callback) => {
        listeners.add(callback);
        return { dispose() { listeners.delete(callback); } };
    };
    const workspace = {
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
                if (name === "vscode") return { DiagnosticSeverity, CancellationTokenSource, workspace };
                if (name === "vscode-languageclient/node") return { LanguageClient };
                if (name === "./editRequests") return load("editRequests");
                return require(name);
            }
        });
        return exports;
    }
    const { AooLanguageClient } = load("languageServer");
    return Object.assign(new AooLanguageClient("aoo", output, {}, level), {
        change(document) {
            ++document.version;
            for (const callback of changes) callback({ document, contentChanges: [{}] });
        },
        close(document) {
            document.isClosed = true;
            for (const callback of closes) callback(document);
        },
        CancellationTokenSource
    });
}

test("only unreachable AOO warnings are shown as hints", () => {
    const client = createClient();
    const warning = {
        source: "aoo", code: "flow.unreachable", severity: DiagnosticSeverity.Warning, tags: [1],
        message: "Unreachable code.", range: { start: 1, end: 20 }, relatedInformation: [{ message: "note" }]
    };
    const linked = { ...warning, code: { value: warning.code, target: "file:///docs" } };
    const unchanged = [
        { ...warning, source: "other" },
        { ...warning, severity: DiagnosticSeverity.Error },
        { ...warning, code: "flow.never-returns", tags: [] },
        { ...warning, code: "own.self-assignment", tags: [] }
    ];
    const expected = [warning, linked].map(item => ({ ...item, severity: DiagnosticSeverity.Hint }));
    const input = structuredClone([warning, linked, ...unchanged]);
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
    const document = { uri: "file:///test.aoo", languageId: "aoo", version: 1 };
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
    assert.equal(await stale, undefined);
    const current = provide(document, token, () => ({ data: "new version" }));
    timers.advance(150);
    assert.deepEqual(await current, { data: "new version" });
});