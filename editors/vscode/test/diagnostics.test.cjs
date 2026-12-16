const assert = require("node:assert/strict");
const { readFileSync } = require("node:fs");
const { join } = require("node:path");
const { test } = require("node:test");
const { runInNewContext } = require("node:vm");
const ts = require("typescript");

const DiagnosticSeverity = { Error: 0, Warning: 1, Hint: 3 };

function createClient(output = {}, level = "off") {
    const source = readFileSync(join(__dirname, "../src/languageServer.ts"), "utf8");
    const { outputText } = ts.transpileModule(source, {
        compilerOptions: { module: ts.ModuleKind.CommonJS, target: ts.ScriptTarget.ES2022 }
    });
    class LanguageClient {
        constructor(id, name, launch, options) {
            this.middleware = options.middleware;
        }
        createDefaultErrorHandler() { return {}; }
    }
    const exports = {};
    runInNewContext(outputText, {
        exports,
        require(name) {
            if (name === "vscode") return { DiagnosticSeverity };
            if (name === "vscode-languageclient/node") return { LanguageClient };
            return require(name);
        }
    });
    return new exports.AooLanguageClient("aoo", output, {}, level);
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
    }), null);
    assert.match(lines[2], /version=4 current=5 cancelled$/);
});