const assert = require("node:assert/strict");
const { readFileSync } = require("node:fs");
const { join } = require("node:path");
const { test } = require("node:test");
const { runInNewContext } = require("node:vm");
const ts = require("typescript");

function fixture() {
    const source = readFileSync(join(__dirname, "../src/memoryLayout.ts"), "utf8");
    const { outputText } = ts.transpileModule(source, {
        compilerOptions: { module: ts.ModuleKind.CommonJS, target: ts.ScriptTarget.ES2022 }
    });
    const panels = [];
    const renders = [];
    const requests = [];
    let queued;
    const disposable = () => ({ dispose() {} });
    const vscode = {
        Uri: { joinPath: (...parts) => parts.join("/") },
        ViewColumn: { Beside: 2 },
        CancellationTokenSource: class { token = {}; cancel() {} dispose() {} },
        window: {
            createWebviewPanel(_type, _title, options, security) {
                const panel = {
                    options, security, reveal() {},
                    onDidDispose: listener => { panel.close = listener; return disposable(); },
                    dispose: () => panel.close(),
                    webview: {
                        cspSource: "https://vscode-resource.invalid",
                        asWebviewUri: uri => uri,
                        onDidReceiveMessage: listener => { panel.message = listener; return disposable(); },
                        postMessage: value => { renders.push(value); return Promise.resolve(true); }
                    }
                };
                panels.push(panel);
                return panel;
            }
        }
    };
    const runtime = {
        exports: {},
        setTimeout: action => { queued = action; return 1; },
        clearTimeout: () => { queued = undefined; },
        require(name) {
            if (name === "vscode") return vscode;
            if (name === "vscode-languageclient/node") return { State: { Running: 2 } };
            return require(name);
        }
    };
    runInNewContext(outputText, runtime);
    const client = {
        state: 2,
        sendRequest: (method, params) => new Promise(resolve => requests.push({ method, params, resolve }))
    };
    const view = new runtime.exports.MemoryLayoutPanel("/extension", () => client);
    const document = {
        languageId: "aoo",
        fileName: "example.aoo",
        uri: "file:///example.aoo",
        offsetAt: position => position.character,
        positionAt: offset => ({ line: 0, character: offset })
    };
    async function reply(result) {
        queued();
        requests.at(-1).resolve(result);
        await new Promise(resolve => setImmediate(resolve));
    }
    return { view, document, panels, renders, requests, reply };
}

test("layout view reuses the panel and tracks a changed source location", async () => {
    const { view, document, panels, requests, renders, reply } = fixture();
    view.show(document, { character: 10 });
    const panel = panels[0];
    assert.equal(panel.options.viewColumn, 2);
    assert.match(panel.webview.html, /default-src 'none'.*script-src 'nonce-[0-9a-f]+'/);
    assert.equal(panel.security.localResourceRoots[0], "/extension/media");
    await reply({ status: "ready", subject: "first", instances: ["One"], instance: "One", rows: [] });
    assert.equal(requests[0].method, "aoo/memoryLayout");
    view.change({ document, contentChanges: [{ rangeOffset: 0, rangeLength: 0, text: "  " }] });
    await reply({ status: "unavailable", message: "The body is incomplete." });
    assert.equal(requests[1].params.position.character, 12);
    assert.equal(requests[1].params.subject, "first");
    assert.equal(renders.at(-1).status, "ready");
    assert.equal(renders.at(-1).stale, "The body is incomplete.");
    view.refresh();
    await reply({ status: "missing", message: "The type could not be found." });
    assert.equal(renders.at(-1).status, "missing");
    view.show(document, { character: 5 });
    await reply({ status: "ready", subject: "second", instance: "Two", rows: [] });
    assert.equal(panels.length, 1);
    assert.equal(requests[3].params.subject, undefined);
    assert.equal(renders.at(-1).instance, "Two");
    view.dispose();
});

test("choosing an instance and expanding a row requests a new server layout", async () => {
    const { view, document, panels, renders, requests, reply } = fixture();
    view.show(document, { character: 0 });
    await reply({ status: "choose", subject: "family", instances: ["Box<u8>", "Box<u64>"] });
    panels[0].message({ action: "select", instance: "Box<u64>" });
    await reply({ status: "ready", subject: "family", instances: ["Box<u8>", "Box<u64>"], instance: "Box<u64>", rows: [] });
    assert.equal(requests[1].params.instance, "Box<u64>");
    panels[0].message({ action: "toggle", key: "0/1" });
    await reply({ status: "ready", instance: "Box<u64>", rows: [{ offset: "8" }] });
    assert.equal(JSON.stringify(requests[2].params.expanded), '["0/1"]');
    assert.equal(renders.at(-1).rows[0].offset, "8");
    view.dispose();
});