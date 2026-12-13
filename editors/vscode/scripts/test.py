"""Run the extension and compiler tests from the repository root."""

from importlib import import_module
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory


def main() -> None:
    result = subprocess.run(["npm.cmd", "test"], cwd="editors/vscode")
    if result.returncode:
        sys.exit(result.returncode)

    scratch = Path("out/vscode").resolve()
    scratch.mkdir(parents=True, exist_ok=True)
    sys.path.insert(0, str(Path("tools").resolve()))
    for name in ("test_lsp", "test_edits", "test_navigation"):
        print(f"Running tools/{name}.py {sys.argv[1]}", flush=True)
        driver = import_module(name)
        # The drivers normally create temporary inputs beside the compiler.
        # Keep the user's build directory read-only while testing that exact binary.
        driver.TemporaryDirectory = lambda *, dir: TemporaryDirectory(dir=scratch)
        driver.main()


if __name__ == "__main__":
    main()