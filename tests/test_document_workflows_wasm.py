"""Check WebAssembly lease and publication failures in Node's test runtime."""
from pathlib import Path
import subprocess
import sys


def main():
    compiler, node, prefix, output = map(Path, sys.argv[1:])
    source = Path(__file__).resolve().parents[1] / "Native/tests/document_workflows_wasm.cpp"
    output.mkdir(parents=True, exist_ok=True)
    target = output / "document_workflows_wasm_test.js"
    subprocess.run([str(compiler), "-std=c++23", "-pthread", "-fexperimental-library",
                    "-DIIFILEPROVIDERNATIVE_STATIC_DEFINE", "-I", str(prefix / "include"),
                    str(source), str(prefix / "lib/libiiFileProviderNative.a"),
                    "-sSINGLE_FILE=1", "-sENVIRONMENT=node", "-sEXIT_RUNTIME=1",
                    "-o", str(target)], check=True)
    subprocess.run([str(node), str(target)], check=True)
    print("WebAssembly rejects unenforced locking and unsupported atomic publication.")


if __name__ == "__main__":
    main()
