import { randomBytes } from "node:crypto";

import * as vscode from "vscode";
import { State } from "vscode-languageclient/node";

import { type AooLanguageClient } from "./languageServer";

type LayoutReply = {
    status: "ready" | "choose" | "unavailable" | "missing";
    subject?: string;
    instance?: string;
    instances?: string[];
    message?: string;
};

export class MemoryLayoutPanel implements vscode.Disposable {
    private panel?: vscode.WebviewPanel;
    private subscriptions: readonly vscode.Disposable[] = [];
    private source?: { document: vscode.TextDocument; offset: number };
    private subject?: string;
    private instance?: string;
    private expanded = new Set<string>();
    private result?: LayoutReply;
    private displayed: object = { status: "loading" };
    private timer?: NodeJS.Timeout;
    private cancellation?: vscode.CancellationTokenSource;
    private revision = 0;

    constructor(
        private readonly extension: vscode.Uri,
        private readonly server: () => AooLanguageClient | undefined
    ) {}

    show(document: vscode.TextDocument, position: vscode.Position) {
        this.source = { document, offset: document.offsetAt(position) };
        this.subject = this.instance = undefined;
        this.expanded.clear();
        this.result = undefined;
        if (!this.panel) this.open();
        else this.panel.reveal(undefined, true);
        this.render({ status: "loading" });
        this.refresh(0);
    }

    refresh(delay = 250) {
        if (!this.panel) return;
        clearTimeout(this.timer);
        this.cancellation?.cancel();
        const revision = ++this.revision;
        this.timer = setTimeout(() => void this.request(revision), delay);
    }

    change(event: vscode.TextDocumentChangeEvent) {
        if (!this.source || !event.contentChanges.length) return;
        const { document, contentChanges } = event;
        if (document === this.source.document) {
            const offset = this.source.offset;
            let shift = 0;
            for (const change of [...contentChanges].sort((a, b) => a.rangeOffset - b.rangeOffset)) {
                if (change.rangeOffset > offset) break;
                if (offset < change.rangeOffset + change.rangeLength) {
                    this.source.offset = change.rangeOffset + shift + Math.min(offset - change.rangeOffset, change.text.length);
                    this.refresh();
                    return;
                }
                shift += change.text.length - change.rangeLength;
            }
            this.source.offset = offset + shift;
        }
        if (document.languageId === "aoo" || /\.h$/i.test(document.fileName)) this.refresh();
    }

    dispose() {
        this.panel?.dispose();
    }

    private open() {
        const media = vscode.Uri.joinPath(this.extension, "media");
        const panel = vscode.window.createWebviewPanel("aoo.memoryLayout", "Memory Layout",
            { viewColumn: vscode.ViewColumn.Beside, preserveFocus: true },
            { enableScripts: true, localResourceRoots: [media] });
        this.panel = panel;
        const { webview } = panel;
        const nonce = randomBytes(16).toString("hex");
        const style = webview.asWebviewUri(vscode.Uri.joinPath(media, "memoryLayout.css"));
        const script = webview.asWebviewUri(vscode.Uri.joinPath(media, "memoryLayout.js"));
        webview.html = `<!doctype html>
<html lang="en">
<head>
    <meta charset="utf-8">
    <meta name="viewport" content="width=device-width, initial-scale=1">
    <meta http-equiv="Content-Security-Policy" content="default-src 'none'; style-src ${webview.cspSource}; script-src 'nonce-${nonce}';">
    <link rel="stylesheet" href="${style}">
    <title>Memory Layout</title>
</head>
<body>
    <main id="layout"></main>
    <script nonce="${nonce}" src="${script}"></script>
</body>
</html>`;
        this.subscriptions = [
            webview.onDidReceiveMessage((message: { action?: string; key?: string; instance?: string }) => {
                if (message.action === "ready") this.render(this.displayed);
                if (message.action === "select" && message.instance && this.result?.instances?.includes(message.instance)) {
                    this.instance = message.instance;
                    this.expanded.clear();
                    this.refresh(0);
                }
                if (message.action === "toggle" && typeof message.key === "string") {
                    if (this.expanded.has(message.key)) this.expanded.delete(message.key);
                    else this.expanded.add(message.key);
                    this.refresh(0);
                }
            }),
            panel.onDidDispose(() => {
                this.panel = undefined;
                this.source = undefined;
                ++this.revision;
                clearTimeout(this.timer);
                this.cancellation?.cancel();
                for (const subscription of this.subscriptions) subscription.dispose();
                this.subscriptions = [];
            })
        ];
    }

    private render(value: object) {
        this.displayed = value;
        void this.panel?.webview.postMessage(value);
    }

    private unavailable(message: string) {
        if (this.result?.status === "ready") this.render({ ...this.result, stale: message });
        else this.render({ status: "unavailable", message });
    }

    private async request(revision: number) {
        const source = this.source;
        const server = this.server();
        if (!source || revision !== this.revision) return;
        if (source.document.isClosed) {
            this.unavailable("Open the source document to refresh the layout.");
            return;
        }
        if (server?.state !== State.Running) {
            this.unavailable("The AOO language server is unavailable.");
            return;
        }
        const cancellation = new vscode.CancellationTokenSource();
        this.cancellation = cancellation;
        try {
            const { line, character } = source.document.positionAt(source.offset);
            const reply = await server.sendRequest<LayoutReply | null>("aoo/memoryLayout", {
                textDocument: { uri: source.document.uri.toString() },
                position: { line, character },
                subject: this.subject,
                instance: this.instance,
                expanded: [...this.expanded]
            }, cancellation.token);
            if (revision !== this.revision) return;
            if (!reply) {
                this.unavailable("The type layout is unavailable.");
                return;
            }
            this.subject ??= reply.subject;
            if (reply.status === "unavailable" && this.result?.status === "ready") {
                this.unavailable(reply.message ?? "The type layout is unavailable.");
                return;
            }
            this.result = reply;
            this.instance = reply.instance;
            this.render(reply);
        } catch {
            if (revision === this.revision) this.unavailable("The current source could not be checked.");
        } finally {
            if (this.cancellation === cancellation) this.cancellation = undefined;
            cancellation.dispose();
        }
    }
}