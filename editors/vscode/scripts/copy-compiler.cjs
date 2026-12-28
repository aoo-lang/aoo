const { createHash } = require("node:crypto");
const { createReadStream } = require("node:fs");
const { copyFile, mkdir } = require("node:fs/promises");
const { dirname, resolve } = require("node:path");

const source = resolve(__dirname, "../../../out/windows-x64-release/aoo.exe");
const target = resolve(__dirname, "../../../out/vscode/aoo.exe");

async function digest(path) {
    const hash = createHash("sha256");
    for await (const chunk of createReadStream(path)) hash.update(chunk);
    return hash.digest("hex");
}

async function main() {
    const original = await digest(source);
    try {
        if (await digest(target) === original) {
            console.log(`Compiler is up to date: ${target}`);
            return;
        }
    } catch (error) {
        if (error.code !== "ENOENT") throw error;
    }
    await mkdir(dirname(target), { recursive: true });
    await copyFile(source, target);
    console.log(`Copied ${source} to ${target}`);
}

main().catch(error => {
    if (error.code === "ENOENT" && error.path === source) {
        console.error(`Compiler not found: ${source}. Build the aoo target in Release first.`);
    } else {
        console.error(`Could not update ${target}. Close any Extension Development Host using it and retry.`);
        console.error(error.message);
    }
    process.exitCode = 1;
});