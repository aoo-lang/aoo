import { mkdtemp, rm, rmdir } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";

import * as vscode from "vscode";

export interface ProgramInfo {
    programs: string[];
    selected: string;
}

export interface RunInfo extends ProgramInfo {
    arguments: string[];
    files: string[];
}

async function execute(name: string, command: string, args: string[], cwd: string, directory: string) {
    const task = new vscode.Task(
        { type: "aoo", name, directory },
        vscode.TaskScope.Workspace,
        name,
        "AOO",
        new vscode.ProcessExecution(command, args, { cwd })
    );
    task.presentationOptions = {
        reveal: vscode.TaskRevealKind.Always,
        panel: vscode.TaskPanelKind.Shared,
        focus: name === "Run",
        showReuseMessage: false
    };
    function matches(execution: vscode.TaskExecution) {
        const definition = execution.task.definition;
        return definition.directory === directory && definition.name === name;
    }

    let complete: () => void;
    const done = new Promise<void>(resolve => { complete = resolve; });
    let missingProcess = false;
    let code: number | undefined;
    const started = vscode.tasks.onDidStartTaskProcess(event => {
        if (matches(event.execution)) missingProcess = event.processId === undefined;
    });
    const ended = vscode.tasks.onDidEndTaskProcess(event => {
        if (matches(event.execution)) code = event.exitCode;
    });
    const stopped = vscode.tasks.onDidEndTask(event => {
        if (matches(event.execution)) complete();
    });
    try {
        await vscode.tasks.executeTask(task);
        await done;
        return { code, missingProcess };
    } finally {
        started.dispose();
        ended.dispose();
        stopped.dispose();
    }
}

export async function runProgram(compiler: string, program: RunInfo, cwd: string) {
    const inputs = new Set(program.files.map(file => vscode.Uri.parse(file).toString()));
    for (const doc of vscode.workspace.textDocuments) {
        if (doc.isDirty && inputs.has(doc.uri.toString()) && !await doc.save()) return;
    }

    const directory = await mkdtemp(join(tmpdir(), "aoo-run-"));
    const image = join(directory, "program.exe");
    try {
        const compile = () => execute("Compile", compiler, ["-o", image, ...program.arguments], cwd, directory);
        let result = await compile();
        // In a window without a folder, VS Code can create the first task
        // terminal without starting its process. Only retry that launch.
        if (!vscode.workspace.workspaceFolders?.length && result.missingProcess && result.code === undefined) {
            result = await compile();
        }
        if (result.missingProcess && result.code === undefined) throw new Error("VS Code could not start the AOO compiler.");
        if (result.code === 0) await execute("Run", image, [], cwd, directory);
    } finally {
        await rm(image, { force: true });
        await rmdir(directory);
    }
}