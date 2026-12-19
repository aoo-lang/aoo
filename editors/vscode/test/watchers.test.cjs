const assert = require("node:assert/strict");
const { readFileSync } = require("node:fs");
const { join } = require("node:path");
const { test } = require("node:test");
const { runInNewContext } = require("node:vm");
const ts = require("typescript");

test("the language client receives directory create/delete events and only AOO and header content events", async () => {
    const source = readFileSync(join(__dirname, "../src/extension.ts"), "utf8");
    const { outputText } = ts.transpileModule(source, {
        compilerOptions: { module: ts.ModuleKind.CommonJS, target: ts.ScriptTarget.ES2022 }
    });
    const watches = [];
    const disposable = () => ({ dispose() {} });
    const vscode = {
        StatusBarAlignment: { Left: 0 },
        window: {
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
        commands: { registerCommand: disposable }
    };
    let synchronization;
    class AooLanguageClient {
        constructor(_, __, options) {
            synchronization = options.synchronize.fileEvents;
        }
        onDidChangeState() {}
        async start() {}
        async stopServer() {}
    }
    const runtime = { exports: {}, process, require(name) {
        if (name === "vscode") return vscode;
        if (name === "./languageServer") return { AooLanguageClient };
        if (name === "vscode-languageclient/node" || name === "./run") return {};
        return require(name);
    } };
    runInNewContext(outputText, runtime);
    const subscriptions = [];
    await runtime.exports.activate({ subscriptions });
    assert.deepEqual(watches.map(({ flags }) => flags), [
        ["**/*.{aoo,h}", true, false, true],
        ["**", false, true, false]
    ]);
    assert.equal(synchronization.length, 2);
    for (const [index, { watcher }] of watches.entries()) {
        assert.equal(synchronization[index], watcher);
        assert.ok(subscriptions.includes(watcher));
    }
    await runtime.exports.deactivate();
});