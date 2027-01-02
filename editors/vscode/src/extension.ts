import { dirname, isAbsolute, relative, resolve } from "node:path";

import * as vscode from "vscode";
import { FoldingRangeRequest, State } from "vscode-languageclient/node";

import { AooLanguageClient, type LogLevel } from "./languageServer";
import { MemoryLayoutPanel } from "./memoryLayout";

import { runProgram, type ProgramInfo, type RunInfo } from "./run";

function settings() {
    return vscode.workspace.getConfiguration("aoo");
}

function programs() {
    const entries = settings().get<Record<string, string[]>>("programs", {});
    return { programs: Object.entries(entries).map(([name, args]) => ({ name, arguments: args })) };
}

function logLevel() {
    return settings().get<LogLevel>("logLevel", "info");
}

function compilerPath() {
    const path = settings().get<string>("path", "aoo");
    if (isAbsolute(path) || !/[\\/]/.test(path)) return path;
    const root = vscode.workspace.workspaceFolders?.[0]?.uri.fsPath;
    return resolve(root ?? process.cwd(), path);
}

function activeDocument() {
    const document = vscode.window.activeTextEditor?.document;
    return document?.languageId === "aoo" ? document : undefined;
}

let client: AooLanguageClient | undefined;
let starting = Promise.resolve();

async function disposeClient() {
    const previous = client;
    client = undefined;
    if (!previous) return;
    try {
        await previous.stopServer();
    } catch (error) {
        console.warn("Could not stop the AOO language client.", error);
    }
}

export function activate(context: vscode.ExtensionContext) {
    const status = vscode.window.createStatusBarItem("aoo.program", vscode.StatusBarAlignment.Left);
    status.name = "AOO Program";
    const contents = vscode.workspace.createFileSystemWatcher("**/*.{aoo,h}", true, false, true);
    // VS Code can report only the parent event for directory operations.
    const structure = vscode.workspace.createFileSystemWatcher("**", false, true, false);
    const output = vscode.window.createOutputChannel("AOO");
    const memoryLayout = new MemoryLayoutPanel(context.extensionUri, () => client);
    let revision = 0;

    async function refresh() {
        const current = ++revision;
        const document = activeDocument();
        status.hide();
        if (!document || client?.state !== State.Running) return;
        try {
            const info = await client.sendRequest<ProgramInfo>("aoo/programs", { uri: document.uri.toString() });
            if (revision !== current || !info.selected) return;
            status.text = "$(project) " + info.selected;
            status.command = info.programs.length > 1 ? "aoo.selectProgram" : undefined;
            status.show();
        } catch (error) {
            if (revision === current) output.appendLine(String(error));
        }
    }

    function refreshActiveFile(uri: vscode.Uri) {
        // The server tracks dependencies. Only re-query the status bar when
        // the file whose program we display was itself created or deleted.
        const active = activeDocument()?.uri;
        if (active?.scheme === "file" && uri.scheme === "file" && relative(active.fsPath, uri.fsPath) === "") {
            return refresh();
        }
        return undefined;
    }

    function start() {
        if (!vscode.workspace.isTrusted) return;
        starting = starting.then(async () => {
            ++revision;
            status.hide();
            await disposeClient();
            const server = new AooLanguageClient(compilerPath(), output, {
                documentSelector: [
                    { language: "aoo", scheme: "file" },
                    { language: "aoo", scheme: "untitled" },
                    { pattern: "**/*.h", scheme: "file" }
                ],
                initializationOptions: () => ({ ...programs(), logLevel: logLevel() }),
                synchronize: { fileEvents: [contents, structure] },
                outputChannel: output
            }, logLevel());
            client = server;
            server.onDidChangeState(event => {
                if (client !== server) return;
                if (event.newState !== State.Running) status.hide();
                else void server.start().then(() => {
                    if (client !== server || server.state !== State.Running) return;
                    memoryLayout.refresh();
                    // Running precedes provider registration. Once ready, invalidate
                    // sticky scroll's initial indentation model for all visible editors.
                    for (const { document } of vscode.window.visibleTextEditors) {
                        if (document.languageId !== "aoo") continue;
                        const provider = server.getFeature(FoldingRangeRequest.method).getProvider(document);
                        if (!provider) continue;
                        provider.onDidChangeFoldingRange.fire();
                        break;
                    }
                    return refresh();
                }, () => {
                    if (client === server) status.hide();
                });
            });
            void server.start().catch(error => {
                if (client !== server) return;
                status.hide();
                void vscode.window.showErrorMessage(`Could not start AOO. Check aoo.path. ${error}`);
            });
        });
        return starting;
    }

    function command(name: string, action: (server: AooLanguageClient, doc: vscode.TextDocument) => Promise<void>) {
        return vscode.commands.registerCommand(name, async () => {
            const doc = activeDocument();
            if (!doc || !vscode.workspace.isTrusted) return;
            await starting;
            const server = client;
            try {
                await server?.start();
                if (client !== server) return;
                if (server?.state !== State.Running) throw new Error("The AOO language server is unavailable. Check aoo.path.");
                await action(server, doc);
            } catch (error) {
                if (client === server) void vscode.window.showErrorMessage(String(error));
            }
        });
    }

    context.subscriptions.push(
        contents, structure, output, status, memoryLayout,
        contents.onDidChange(() => memoryLayout.refresh()),
        structure.onDidCreate(() => memoryLayout.refresh()),
        structure.onDidDelete(() => memoryLayout.refresh()),
        vscode.workspace.onDidChangeTextDocument(event => memoryLayout.change(event)),
        vscode.workspace.onDidCloseTextDocument(() => memoryLayout.refresh()),
        vscode.workspace.onDidGrantWorkspaceTrust(start),
        vscode.workspace.onDidChangeWorkspaceFolders(start),
        vscode.workspace.onDidChangeConfiguration(event => {
            const programsChanged = event.affectsConfiguration("aoo.programs");
            const logChanged = event.affectsConfiguration("aoo.logLevel");
            if (event.affectsConfiguration("aoo.path") || (programsChanged && client?.state === State.Stopped)) {
                start();
            } else if (client && (programsChanged || logChanged)) {
                const server = client;
                const configuration = { ...(programsChanged ? programs() : {}), ...(logChanged ? { logLevel: logLevel() } : {}) };
                if (logChanged) server.setLogLevel(logLevel());
                void server.start().then(async () => {
                    if (client !== server) return;
                    await server.sendNotification("workspace/didChangeConfiguration", { settings: configuration });
                    if (programsChanged) {
                        memoryLayout.refresh();
                        await refresh();
                    }
                }).catch(error => {
                    if (client === server) output.appendLine(String(error));
                });
            }
        }),
        vscode.commands.registerCommand("aoo.showLanguageServerLog", () => output.show()),
        vscode.commands.registerCommand("aoo.restartLanguageServer", start),
        vscode.window.onDidChangeActiveTextEditor(refresh),
        vscode.window.onDidChangeTextEditorSelection(event => {
            const { document } = event.textEditor;
            const position = event.selections[0]?.active;
            const server = client;
            if (!position || document.languageId !== "aoo" || server?.state !== State.Running) return;
            void server.sendNotification("aoo/cursorMoved", {
                uri: document.uri.toString(),
                position: { line: position.line, character: position.character },
            }).catch(error => {
                if (client === server) output.appendLine(String(error));
            });
        }),
        structure.onDidCreate(refreshActiveFile),
        structure.onDidDelete(refreshActiveFile),
        command("aoo.showMemoryLayout", (_server, doc) => {
            const editor = vscode.window.activeTextEditor;
            if (editor?.document === doc) memoryLayout.show(doc, editor.selection.active);
            return Promise.resolve();
        }),
        command("aoo.selectProgram", async (server, doc) => {
            const uri = doc.uri.toString();
            const info = await server.sendRequest<ProgramInfo>("aoo/programs", { uri });
            if (info.programs.length < 2) {
                void vscode.window.showInformationMessage(info.selected
                    ? `This file belongs only to ${info.selected}.`
                    : "This file is checked on its own. Configure aoo.programs to group files.");
                return;
            }
            const choice = await vscode.window.showQuickPick(
                info.programs.map(label => ({ label, description: label === info.selected ? "Current" : undefined })),
                { title: "Select AOO Program" }
            );
            if (!choice || choice.label === info.selected) return;
            await server.sendRequest("aoo/selectProgram", { uri, name: choice.label });
            memoryLayout.refresh();
            await refresh();
        }),
        command("aoo.run", async (server, doc) => {
            if (doc.isUntitled) {
                if (!await doc.save()) return;
                const saved = activeDocument();
                if (!saved || saved.isUntitled) return;
                doc = saved;
            }
            const info = await server.sendRequest<RunInfo>("aoo/programs", { uri: doc.uri.toString(), forRun: true });
            const root = vscode.workspace.workspaceFolders?.[0]?.uri.fsPath;
            await runProgram(compilerPath(), info, root ?? dirname(doc.uri.fsPath));
        })
    );
    start();
    return starting;
}

export async function deactivate() {
    await starting;
    await disposeClient();
}