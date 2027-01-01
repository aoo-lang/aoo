import { spawn, type ChildProcessWithoutNullStreams } from "node:child_process";
import { once } from "node:events";
import { stat } from "node:fs/promises";

import * as vscode from "vscode";
import { CloseAction, ErrorAction, LanguageClient, Message, State, type LanguageClientOptions } from "vscode-languageclient/node";

import { EditRequests } from "./editRequests";
import { InlayCache } from "./inlayCache";

export type LogLevel = "off" | "error" | "info" | "verbose";

class RequestMonitor {
    private readonly pending = new Map<number | string, { method: string; sent: number }>();
    private timer: NodeJS.Timeout | undefined;

    constructor(private readonly output: vscode.OutputChannel) {}

    sent(message: Message) {
        if (Message.isNotification(message) && message.method === "$/cancelRequest") {
            const params = message.params as { id: number | string };
            this.complete(params.id);
        } else if (Message.isRequest(message) && message.id !== null) {
            this.pending.set(message.id, { method: message.method, sent: performance.now() });
            if (!this.timer) this.schedule(3000);
        }
    }

    received(message: Message) {
        if (Message.isResponse(message) && message.id !== null) this.complete(message.id);
    }

    complete(id: number | string) {
        this.pending.delete(id);
        if (!this.pending.size) this.clear();
    }

    clear() {
        this.pending.clear();
        clearTimeout(this.timer);
        this.timer = undefined;
    }

    private schedule(delay: number) {
        this.timer = setTimeout(() => {
            const oldest = this.pending.entries().next().value;
            if (!oldest) return;
            const [id, { method, sent }] = oldest;
            const elapsed = Math.round(performance.now() - sent);
            if (elapsed < 3000) {
                this.schedule(3000 - elapsed);
                return;
            }
            this.output.appendLine(`[${new Date().toISOString()}] [warning] Language server has not answered ${method} id=${id} after ${elapsed} ms (${this.pending.size} pending). Use AOO: Restart Language Server to restart it.`);
            this.schedule(5000);
        }, delay);
        this.timer.unref();
    }
}

export class AooLanguageClient extends LanguageClient {
    private child: ChildProcessWithoutNullStreams | undefined;
    private monitor: RequestMonitor;
    private stopping = false;
    private readonly edits = new EditRequests();
    private readonly hints = new InlayCache();
    private readonly documentEvents: vscode.Disposable[];

    constructor(command: string, output: vscode.OutputChannel, options: LanguageClientOptions, private level: LogLevel) {
        super("aoo", "AOO", () => this.launch(command), {
            ...options,
            middleware: {
                ...options.middleware,
                provideCodeActions: async (document, range, context, token, next) => {
                    // WorkspaceEdit loses the LSP document version during conversion.
                    const version = document.version;
                    const actions = await next(document, range, context, token);
                    return token.isCancellationRequested || document.isClosed || document.version !== version ? undefined : actions;
                },
                provideRenameEdits: async (document, position, newName, token, next) => {
                    const opened = new Map(vscode.workspace.textDocuments.map(doc => [doc.uri.toString(), { doc, version: doc.version }]));
                    const edit = await next(document, position, newName, token);
                    if (!edit || token.isCancellationRequested) return undefined;
                    const current = new Map(vscode.workspace.textDocuments.map(doc => [doc.uri.toString(), doc]));
                    for (const [uri] of edit.entries()) {
                        const key = uri.toString();
                        const before = opened.get(key);
                        const after = current.get(key);
                        if (before?.doc !== after || before?.version !== after?.version) throw new vscode.CancellationError();
                    }
                    return edit;
                },
                provideInlayHints: (document, range, token, next) => {
                    const key = `hints:${range.start.line}:${range.start.character}:${range.end.line}:${range.end.character}`;
                    return this.hints.request(document, range, token, () =>
                        this.edits.request(document, key, token, shared => next(document, range, shared)));
                },
                provideDocumentSemanticTokens: async (document, token, next) => {
                    const version = document.version;
                    const result = await this.edits.request(document, "tokens", token, shared => next(document, shared));
                    // An empty response would clear the editor's tracked tokens.
                    if (!token.isCancellationRequested && !document.isClosed && version !== document.version)
                        throw new vscode.CancellationError();
                    return result;
                },
                provideFoldingRanges: (document, context, token, next) =>
                    this.edits.request(document, "folding", token, async shared => {
                        const ranges = await next(document, context, shared);
                        const lastEnd = document.lineCount - 2;
                        if (!ranges || ranges.every(range => range.end <= lastEnd)) return ranges;
                        // VS Code's sticky scroll also validates the line after a fold.
                        return ranges.flatMap(range => {
                            if (range.end <= lastEnd) return [range];
                            return range.start < lastEnd ? [new vscode.FoldingRange(range.start, lastEnd, range.kind)] : [];
                        });
                    }),
                provideDocumentHighlights: async (document, position, token, next) => {
                    const version = document.version;
                    const result = await this.edits.request(document, `highlights:${position.line}:${position.character}`,
                        token, shared => next(document, position, shared));
                    if (this.level === "verbose" && !this.stopping) {
                        const status = token.isCancellationRequested ? "cancelled" : result ? `matches=${result.length}` : "no result";
                        const location = `${document.uri}:${position.line + 1}:${position.character + 1}`;
                        output.appendLine(`[${new Date().toISOString()}] [verbose] Document highlights ${location} version=${version} current=${document.version} ${status}`);
                    }
                    return result;
                },
                handleDiagnostics(uri, diagnostics, next) {
                    if (uri.scheme === "file" && uri.fsPath.toLowerCase().endsWith(".h")
                        && vscode.extensions.getExtension("llvm-vs-code-extensions.vscode-clangd")) {
                        diagnostics = diagnostics.filter(diagnostic => {
                            const code = typeof diagnostic.code === "object" ? diagnostic.code.value : diagnostic.code;
                            return diagnostic.source !== "aoo" || typeof code !== "string" || !code.startsWith("c.");
                        });
                    }
                    for (const diagnostic of diagnostics) {
                        if (diagnostic.source === "aoo" && diagnostic.tags?.includes(vscode.DiagnosticTag.Unnecessary)
                            && diagnostic.severity === vscode.DiagnosticSeverity.Warning) {
                            // Hint + Unnecessary fades the range without underlining it.
                            diagnostic.severity = vscode.DiagnosticSeverity.Hint;
                        }
                    }
                    next(uri, diagnostics);
                }
            },
            initializationFailedHandler: () => false,
            errorHandler: {
                error: (...args) => this.stopping ? { action: ErrorAction.Shutdown, handled: true } : errors.error(...args),
                closed: () => this.stopping ? { action: CloseAction.DoNotRestart, handled: true } : errors.closed()
            }
        });
        const errors = this.createDefaultErrorHandler(4);
        this.monitor = new RequestMonitor(output);
        this.documentEvents = [
            vscode.workspace.onDidChangeTextDocument(event => {
                if (!event.contentChanges.length || event.document.languageId !== "aoo") return;
                this.hints.change(event);
                this.edits.change(event.document);
            }),
            vscode.workspace.onDidCloseTextDocument(document => {
                this.hints.close(document);
                this.edits.close(document);
            })
        ];
    }

    setLogLevel(level: LogLevel) {
        this.level = level;
        if (!this.shouldMonitor()) this.monitor.clear();
    }

    private shouldMonitor() {
        return !this.stopping && (this.level === "info" || this.level === "verbose");
    }

    private async launch(command: string) {
        const root = vscode.workspace.workspaceFolders?.[0]?.uri;
        const cwd = root?.scheme === "file" && (await stat(root.fsPath).catch(() => undefined))?.isDirectory()
            ? root.fsPath : undefined;
        if (this.stopping) throw new Error("The language server was stopped during startup.");
        const child = spawn(command, ["lsp"], { cwd });
        this.child = child;
        child.once("close", () => {
            if (this.child === child) this.child = undefined;
        });
        await once(child, "spawn");
        return child;
    }

    protected override async createMessageTransports(encoding: string) {
        const transports = await super.createMessageTransports(encoding);
        const { reader, writer } = transports;
        const monitor = this.monitor;
        return {
            ...transports,
            reader: {
                onError: reader.onError,
                onClose: reader.onClose,
                onPartialMessage: reader.onPartialMessage,
                listen: (callback: Parameters<typeof reader.listen>[0]) => reader.listen(message => {
                    monitor.received(message);
                    callback(message);
                }),
                dispose: () => {
                    monitor.clear();
                    reader.dispose();
                }
            },
            writer: {
                onError: writer.onError,
                onClose: writer.onClose,
                write: async (message: Message) => {
                    if (this.shouldMonitor()) monitor.sent(message);
                    try {
                        await writer.write(message);
                    } catch (error) {
                        if (Message.isRequest(message) && message.id !== null) monitor.complete(message.id);
                        throw error;
                    }
                },
                end: () => writer.end(),
                dispose: () => writer.dispose()
            }
        };
    }

    protected override async handleConnectionClosed() {
        this.monitor.clear();
        this.edits.clear();
        this.hints.clear();
        await super.handleConnectionClosed();
    }

    override error(message: string, data?: unknown, showNotification?: boolean | "force") {
        if (!this.stopping) super.error(message, data, showNotification);
    }

    override stop(timeout?: number) {
        if (this.stopping && this.state === State.Starting) return Promise.resolve();
        return super.stop(timeout);
    }

    async stopServer() {
        this.stopping = true;
        this.edits.clear();
        this.hints.clear();
        for (const subscription of this.documentEvents) subscription.dispose();
        this.monitor.clear();
        const child = this.child;
        if (this.state !== State.Running) {
            child?.kill();
            this.diagnostics?.dispose();
            return;
        }
        // Close the transport before the client's shutdown deadline so pending
        // requests are rejected even if the server never answers shutdown.
        const terminate = setTimeout(() => child?.kill(), 1000);
        terminate.unref();
        try {
            await this.dispose();
        } finally {
            clearTimeout(terminate);
            if (child && child.exitCode === null && child.signalCode === null) {
                // The shutdown request has a timeout, and exit itself has no reply.
                // Give a responsive server time to handle exit before terminating it.
                await new Promise<void>(resolve => {
                    const finish = () => {
                        clearTimeout(timeout);
                        child.removeListener("close", finish);
                        resolve();
                    };
                    const timeout = setTimeout(() => {
                        child.kill();
                        finish();
                    }, 250);
                    child.once("close", finish);
                });
            }
        }
    }
}