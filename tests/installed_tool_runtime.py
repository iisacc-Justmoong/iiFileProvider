"""Confirm that both relocated tools use the libraries installed with them."""

import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def run(args, env):
    """A loader abort is a test failure even for a CLI validation request."""
    result = subprocess.run(args, env=env, text=True, capture_output=True, timeout=90)
    if result.returncode:
        raise RuntimeError(f"{args[0]} exited {result.returncode}\n{result.stdout}\n{result.stderr}")
    return result.stdout


def main():
    """Install into build/, run with isolated resource paths, and discard both."""
    build, cmake, config, bindir, libdir, catalog, objects = sys.argv[1:]
    work = Path(os.environ["IIFILEPROVIDER_TEST_DIRECTORY"]).resolve(strict=True)
    env = {k: v for k, v in os.environ.items()
           if not k.startswith(("DYLD_", "LD_", "IIFILEPROVIDER_NATIVE_LIBRARY"))}
    with tempfile.TemporaryDirectory(prefix="tools-installed-", dir=build) as stage:
        root = Path(stage).resolve(strict=True)
        prefix = root / "original"
        run([cmake, "--install", build, "--prefix", prefix, "--config", config or "Release"], env)
        moved = root / "relocated"
        prefix.rename(moved)
        tools = moved / bindir
        if sys.platform == "darwin":
            # Check the Mach-O contract before launch so a missing dependency
            # cannot itself create a system crash report on the test machine.
            relative = os.path.relpath(moved / libdir, tools)
            for tool in (catalog, objects):
                commands = run(["otool", "-l", tools / tool], env)
                if f"path @executable_path/{relative} (offset " not in commands:
                    raise AssertionError(f"{tool} has no relative search path to {libdir}")
        catalog_info = run([tools / catalog, work / "catalog", "init"], env)
        assert json.loads(catalog_info)["files"] == 0
        source = work / "source"
        source.mkdir()
        (source / "one.txt").write_bytes(b"local fixture")
        output = run([tools / objects, "--package", work / "package",
                      "--container", "installed-cli", "--map", f"Files={source}"], env)
        summary = json.loads(output.splitlines()[-1])
        assert summary["event"] == "summary" and summary["errors"] == 0 and summary["imported"] == 1


if __name__ == "__main__":
    main()
