import * as vscode from "vscode";

const quietPeriod = 150;
const maxWait = 500;

type Batch = {
    result: Promise<unknown>;
    users: number;
    cancel: () => void;
};

type Edit = {
    first: number;
    due: number;
    batches: Map<string, Batch>;
};

export class EditRequests {
    private readonly edits = new Map<vscode.TextDocument, Edit>();

    change(document: vscode.TextDocument) {
        const previous = this.edits.get(document);
        const now = performance.now();
        const first = previous && now < previous.due ? previous.first : now;
        this.close(document);
        this.edits.set(document, { first, due: Math.min(now + quietPeriod, first + maxWait), batches: new Map() });
    }

    close(document: vscode.TextDocument) {
        const edit = this.edits.get(document);
        if (!edit) return;
        this.edits.delete(document);
        for (const batch of edit.batches.values()) batch.cancel();
    }

    clear() {
        for (const document of this.edits.keys()) this.close(document);
    }

    async request<T>(document: vscode.TextDocument, key: string, token: vscode.CancellationToken,
        provide: (token: vscode.CancellationToken) => vscode.ProviderResult<T>): Promise<T | null | undefined> {
        if (document.isClosed || token.isCancellationRequested) return undefined;
        const version = document.version;
        const edit = this.edits.get(document);
        const current = () => !document.isClosed && document.version === version && !token.isCancellationRequested;
        let batch = edit?.batches.get(key);
        if (!edit || (!batch && edit.due <= performance.now())) {
            const result = await provide(token);
            return current() ? result : undefined;
        }

        if (!batch) {
            const cancellation = new vscode.CancellationTokenSource();
            let finish: () => void;
            let timer: ReturnType<typeof setTimeout>;
            const result = new Promise<T | null | undefined>((resolve, reject) => {
                finish = () => resolve(undefined);
                timer = setTimeout(async () => {
                    // The first consumer may have cancelled. The shared request
                    // lives until the last remaining consumer cancels.
                    if (cancellation.token.isCancellationRequested || document.isClosed || document.version !== version)
                        return resolve(undefined);
                    try {
                        resolve(await provide(cancellation.token));
                    } catch (error) {
                        reject(error);
                    }
                }, Math.ceil(edit.due - performance.now()));
            });
            const created: Batch = batch = { result, users: 0, cancel: () => {
                clearTimeout(timer);
                cancellation.cancel();
                finish();
            } };
            edit.batches.set(key, created);
            const dispose = () => {
                if (edit.batches.get(key) === created) edit.batches.delete(key);
                cancellation.dispose();
            };
            void result.then(dispose, dispose);
        }
        const shared = batch;
        shared.users++;
        return new Promise((resolve, reject) => {
            let settled = false;
            const settle = () => {
                if (settled) return false;
                settled = true;
                subscription.dispose();
                if (!--shared.users && edit.batches.get(key) === shared) {
                    edit.batches.delete(key);
                    shared.cancel();
                }
                return true;
            };
            const subscription = token.onCancellationRequested(() => {
                if (settle()) resolve(undefined);
            });
            void shared.result.then(result => {
                if (settle()) resolve(current() ? result as T | null | undefined : undefined);
            }, error => {
                if (settle()) {
                    if (current()) reject(error);
                    else resolve(undefined);
                }
            });
        });
    }
}