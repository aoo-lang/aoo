import { dirname, isAbsolute, resolve } from "node:path";

import * as vscode from "vscode";
import { LanguageClient, State } from "vscode-languageclient/node";

import { runProgram, type ProgramInfo, type RunInfo } from "./run";

function settings() {
    return vscode.workspace.getConfiguration("aoo");
}

function programs() {
    const entries = settings().get<Record<string, string[]>>("programs", {});
    return { programs: Object.entries(entries).map(([name, args]) => ({ name, arguments: args })) };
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

let client: LanguageClient | undefined;
let starting = Promise.resolve();

async function disposeClient() {
    const previous = client;
    client = undefined;
    if (!previous) return;
    try {
        // A failed start leaves a diagnostic collection but no connection to stop.
        if (previous.state === State.Stopped) previous.diagnostics?.dispose();
        else await previous.dispose();
    } catch (error) {
        console.warn("Could not stop the AOO language client.", error);
    }
}

export function activate(context: vscode.ExtensionContext) {
    const status = vscode.window.createStatusBarItem("aoo.program", vscode.StatusBarAlignment.Left);
    status.name = "AOO Program";
    const watcher = vscode.workspace.createFileSystemWatcher("**/*.{aoo,h}");
    const output = vscode.window.createOutputChannel("AOO");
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

    function start() {
        if (!vscode.workspace.isTrusted) return;
        starting = starting.then(async () => {
            ++revision;
            status.hide();
            await disposeClient();
            const server = new LanguageClient("aoo", "AOO", { command: compilerPath(), args: ["lsp"] }, {
                documentSelector: [
                    { language: "aoo", scheme: "file" },
                    { language: "aoo", scheme: "untitled" },
                    { pattern: "**/*.h", scheme: "file" }
                ],
                initializationOptions: programs,
                synchronize: { fileEvents: watcher },
                connectionOptions: { maxRestartCount: 4 },
                outputChannel: output
            });
            client = server;
            server.onDidChangeState(event => {
                if (client !== server) return;
                if (event.newState !== State.Running) status.hide();
                else void server.start().then(refresh, () => status.hide());
            });
            await server.start();
        }).catch(error => {
            status.hide();
            void vscode.window.showErrorMessage(`Could not start AOO. Check aoo.path. ${error}`);
        });
    }

    function command(name: string, action: (server: LanguageClient, doc: vscode.TextDocument) => Promise<void>) {
        return vscode.commands.registerCommand(name, async () => {
            const doc = activeDocument();
            if (!doc || !vscode.workspace.isTrusted) return;
            await starting;
            try {
                if (client?.state !== State.Running) throw new Error("The AOO language server is unavailable. Check aoo.path.");
                await action(client, doc);
            } catch (error) {
                void vscode.window.showErrorMessage(String(error));
            }
        });
    }

    context.subscriptions.push(
        watcher, output, status,
        vscode.workspace.onDidGrantWorkspaceTrust(start),
        vscode.workspace.onDidChangeWorkspaceFolders(start),
        vscode.workspace.onDidChangeConfiguration(event => {
            const programsChanged = event.affectsConfiguration("aoo.programs");
            if (event.affectsConfiguration("aoo.path") || (programsChanged && client?.state === State.Stopped)) start();
            else if (programsChanged && client?.state === State.Running) {
                void client.sendNotification("workspace/didChangeConfiguration", { settings: programs() }).then(refresh);
            }
        }),
        vscode.window.onDidChangeActiveTextEditor(refresh),
        watcher.onDidCreate(refresh),
        watcher.onDidDelete(refresh),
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