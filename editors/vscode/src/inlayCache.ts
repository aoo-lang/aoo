import * as vscode from "vscode";
import { type Range } from "vscode-languageclient/node";

type Span = {
    start: number;
    end: number;
};

type CachedHint = Span & {
    offset: number;
    label: string;
};

type DocumentHints = {
    hints: CachedHint[];
    pending: Set<Span>;
};

// Content changes use offsets in the old document. The offsets and JS string
// lengths both count UTF-16 code units, including both halves of CRLF.
function move(hint: CachedHint, changes: readonly vscode.TextDocumentContentChangeEvent[]) {
    let shift = 0;
    for (const { rangeOffset: start, rangeLength, text } of changes) {
        const end = start + rangeLength;
        if (start > hint.end) break;
        if (start < hint.end && end > hint.start) return false;
        // Typing into either end of an identifier also changes the expression.
        if (!rangeLength && (start === hint.start || start === hint.end) && text.trim()) return false;
        if (end <= hint.start) shift += text.length - rangeLength;
    }
    hint.start += shift;
    hint.end += shift;
    hint.offset += shift;
    return true;
}

function boundary(offset: number, changes: readonly vscode.TextDocumentContentChangeEvent[], right: boolean) {
    let shift = 0;
    for (const { rangeOffset: start, rangeLength, text } of changes) {
        if (start > offset || (!right && start === offset)) break;
        if (start + rangeLength > offset) return start + shift + (right ? text.length : 0);
        shift += text.length - rangeLength;
    }
    return offset + shift;
}

export class InlayCache {
    private readonly documents = new Map<vscode.TextDocument, DocumentHints>();

    change({ document, contentChanges }: vscode.TextDocumentChangeEvent) {
        const state = this.documents.get(document);
        if (!state) return;
        const changes = [...contentChanges].sort((a, b) => a.rangeOffset - b.rangeOffset);
        state.hints = state.hints.filter(hint => move(hint, changes));
        // Track the viewport too, or a new line can push the last hint out of it.
        for (const span of state.pending) {
            span.start = boundary(span.start, changes, false);
            span.end = boundary(span.end, changes, true);
        }
    }

    async request(document: vscode.TextDocument, range: vscode.Range, token: vscode.CancellationToken,
        provide: () => vscode.ProviderResult<vscode.InlayHint[]>) {
        if (document.isClosed || token.isCancellationRequested) return undefined;
        const version = document.version;
        let state = this.documents.get(document);
        if (!state) {
            state = { hints: [], pending: new Set() };
            this.documents.set(document, state);
        }
        const span = { start: document.offsetAt(range.start), end: document.offsetAt(range.end) };
        const contains = (hint: CachedHint) => span.start <= hint.offset && hint.offset < span.end;
        state.pending.add(span);
        try {
            const result = await provide();
            if (token.isCancellationRequested || document.isClosed || this.documents.get(document) !== state) return undefined;
            // A superseded request can still have a live editor consumer.
            if (version !== document.version)
                return state.hints.filter(contains).map(hint => new vscode.InlayHint(document.positionAt(hint.offset), hint.label));
            if (result) state.hints = this.replace(document, state.hints.filter(hint => !contains(hint)), result);
            return result;
        } finally {
            state.pending.delete(span);
        }
    }

    private replace(document: vscode.TextDocument, hints: CachedHint[], result: vscode.InlayHint[]) {
        for (const item of result) {
            // vscode-languageclient preserves LSP data on its InlayHint subclass.
            const { data } = item as vscode.InlayHint & { data?: { expression?: Range } };
            if (!data?.expression || typeof item.label !== "string") continue;
            const { start, end } = data.expression;
            hints.push({
                start: document.offsetAt(new vscode.Position(start.line, start.character)),
                end: document.offsetAt(new vscode.Position(end.line, end.character)),
                offset: document.offsetAt(item.position),
                label: item.label
            });
        }
        return hints.sort((a, b) => a.offset - b.offset);
    }

    close(document: vscode.TextDocument) {
        this.documents.delete(document);
    }

    clear() {
        this.documents.clear();
    }
}