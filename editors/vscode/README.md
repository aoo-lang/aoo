# AOO for VS Code

Open an `.aoo` file for syntax highlighting, comments, bracket matching and indentation. In a trusted window, the extension starts `aoo lsp` and sends unsaved edits to the compiler. Diagnostics appear in the editor and the Problems panel. After a server crash the client restarts it and sends the open documents again.

## Set up the compiler

Use a Windows x64 build of AOO that supports `aoo lsp`. The extension uses `aoo` on PATH by default. To use a specific executable, set `aoo.path` to its absolute path or to a path relative to the workspace folder. The VSIX contains the client. Install the compiler and its standard library separately.

Windows locks the executable while the language server is running. If you rebuild the compiler regularly, use the [F5 workflow](#develop-the-extension) below. It runs a copy so the linker can replace the original. In other windows, point `aoo.path` at a separate copy or close those windows before rebuilding.

## Choose program inputs

By default each file is checked on its own with the shipped standard library. For a program with several files, list the compiler arguments in the workspace settings. Each string is one argument. For example, these programs share the files in `common`.

```json
{
    "aoo.path": "bin/aoo.exe",
    "aoo.programs": {
        "app": ["app", "common", "include/api.h", "-I", "include", "-DDEBUG=1"],
        "tool": ["tool/main.aoo", "common"]
    }
}
```

Directories include their `.aoo` files recursively. Paths are relative to the workspace folder, or the first folder in a multi-root workspace. Modules come from source declarations. Editing the program list refreshes diagnostics.

For files in several programs, the first matching program is selected initially. Click its name in the status bar or run **AOO: Select Program** to change the selection for the current file. Files outside the list still work independently.

## Run a file

Click the play button in the editor or run **AOO: Run Current File**. The extension saves modified inputs of the selected program, compiles it and runs it in the integrated terminal if compilation succeeds. The program runs in the workspace folder, or the file's directory when no folder is open. The terminal accepts input and can stop a running process.

The command uses a temporary executable and removes it after the run. It ignores output options such as `-o`, `-c` and `--emit` in `aoo.programs`. Use the compiler directly to keep build outputs. Compilation and execution require the same Windows toolchain and libraries as command-line builds.

## Develop the extension

Start with Node.js 22 or later, npm and a Windows x64 Release build at `out/windows-x64-release/aoo.exe`. Run `npm ci` in `editors/vscode` to install the extension's dependencies.

1. Open the repository root in VS Code and press **F5** (**Run AOO Extension**). VS Code copies the compiler to `out/vscode/aoo.exe`, starts the TypeScript watcher and waits for its first compilation.
2. Open `tests/examples/helloworld.aoo` in the Extension Development Host. The development workspace uses the copy for both diagnostics and the play button. You can set breakpoints in `editors/vscode/src` in the original window.
3. Save a TypeScript change, wait for the watcher to finish, then press **Ctrl+R** in the development window to reload the extension.

You can rebuild `aoo` while the development window is open. To use the new compiler, close the development window and press **F5** again in the original window. This refreshes the copy if its contents changed and reuses the watcher. **Ctrl+R** alone keeps the existing copy.

Use **Tasks: Run Test Task** in the original window to run **AOO: Test extension**. It runs `npm test` followed by `test_lsp.py`, `test_edits.py` and `test_navigation.py` with Python and the Debug build at `out/windows-x64-debug/aoo.exe`. Wait for these tests to finish before rebuilding the compiler.

Run `npm run package` in `editors/vscode` to compile the extension and create a VSIX in that directory.