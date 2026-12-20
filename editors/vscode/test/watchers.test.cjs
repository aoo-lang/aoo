const assert = require("node:assert/strict");
const { readFileSync } = require("node:fs");
const { join } = require("node:path");
const { test } = require("node:test");
const { runInNewContext } = require("node:vm");
const ts = require("typescript");

async function activate() {
    const source = readFileSync(join(__dirname, "../src/extension.ts"), "utf8");
    const { outputText } = ts.transpileModule(source, {
        compilerOptions: { module: ts.ModuleKind.CommonJS, target: ts.ScriptTarget.ES2022 }
    });
    const watches = [];
    const clients = [];
    const commands = new Map();
    const State = { Running: 2, Stopped: 1 };
    const FoldingRangeRequest = { method: "textDocument/foldingRange" };
    const disposable = () => ({ dispose() {} });
    const vscode = {
        StatusBarAlignment: { Left: 0 },
        window: {
            visibleTextEditors: [],
            createStatusBarItem: () => ({ hide() {}, ...disposable() }),
            createOutputChannel: disposable,
            onDidChangeActiveTextEditor: disposable
        },
        workspace: {
            isTrusted: true,
            getConfiguration: () => ({ get: (_, defaultValue) => defaultValue }),
            onDidGrantWorkspaceTrust: disposable,
            onDidChangeWorkspaceFolders: disposable,
            onDidChangeConfiguration: disposable,
            createFileSystemWatcher(...flags) {
                const watcher = { onDidCreate: disposable, onDidDelete: disposable, ...disposable() };
                watches.push({ flags, watcher });
                return watcher;
            }
        },
        commands: { registerCommand(name, action) {
            commands.set(name, action);
            return disposable();
        } }
    };
    class AooLanguageClient {
        constructor(_, __, options) {
            this.synchronization = options.synchronize.fileEvents;
            clients.push(this);
        }
        onDidChangeState(listener) { this.listener = listener; }
        start() { return this.ready ?? Promise.resolve(); }
        running() {
            this.ready = new Promise(resolve => { this.finish = resolve; });
            this.state = State.Running;
            this.listener({ newState: this.state });
        }
        async stopServer() {}
    }
    const runtime = { exports: {}, process, require(name) {
        if (name === "vscode") return vscode;
        if (name === "./languageServer") return { AooLanguageClient };
        if (name === "vscode-languageclient/node") return { State, FoldingRangeRequest };
        if (name === "./run") return {};
        return require(name);
    } };
    runInNewContext(outputText, runtime);
    const subscriptions = [];
    await runtime.exports.activate({ subscriptions });
    return { watches, clients, commands, window: vscode.window, subscriptions, deactivate: runtime.exports.deactivate };
}

test("the language client receives directory create/delete events and only AOO and header content events", async () => {
    const { watches, clients, subscriptions, deactivate } = await activate();
    const { synchronization } = clients[0];
    assert.deepEqual(watches.map(({ flags }) => flags), [
        ["**/*.{aoo,h}", true, false, true],
        ["**", false, true, false]
    ]);
    assert.equal(synchronization.length, 2);
    for (const [index, { watcher }] of watches.entries()) {
        assert.equal(synchronization[index], watcher);
        assert.ok(subscriptions.includes(watcher));
    }
    await deactivate();
});

test("sticky scroll refreshes once after folding registration for visible AOO editors", async () => {
    const { clients: [server], window, deactivate } = await activate();
    const editor = { document: { languageId: "aoo" } };
    window.activeTextEditor = { document: { languageId: "plaintext" } };
    window.visibleTextEditors = [window.activeTextEditor, editor, editor];
    const refreshes = [];
    server.getFeature = method => ({
        getProvider: document => ({
            onDidChangeFoldingRange: { fire: () => refreshes.push([method, document]) }
        })
    });
    server.running();
    await Promise.resolve();
    assert.equal(refreshes.length, 0);
    server.finish();
    await server.ready;
    assert.deepEqual(refreshes, [["textDocument/foldingRange", editor.document]]);

    server.running();
    server.finish();
    await server.ready;
    assert.equal(refreshes.length, 2);

    window.visibleTextEditors = [window.activeTextEditor];
    server.running();
    server.finish();
    await server.ready;
    assert.equal(refreshes.length, 2);
    await deactivate();
});

test("a replaced client cannot refresh folding when its startup finishes", async () => {
    const { clients, commands, window, deactivate } = await activate();
    window.visibleTextEditors = [{ document: { languageId: "aoo" } }];
    const previous = clients[0];
    let requested = false;
    previous.getFeature = () => {
        requested = true;
        return { getProvider: () => undefined };
    };
    previous.running();
    await commands.get("aoo.restartLanguageServer")();
    previous.finish();
    await previous.ready;
    assert.equal(clients.length, 2);
    assert.equal(requested, false);
    await deactivate();
});