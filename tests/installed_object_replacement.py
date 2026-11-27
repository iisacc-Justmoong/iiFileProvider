"""Verify installed C++ and Python object APIs in a disposable resource tree."""

from pathlib import Path
import os
import subprocess
import sys
import tempfile


def run(arguments, *, cwd=None, env=None):
    """Execute one test step and preserve its diagnostics on failure."""
    result = subprocess.run(arguments, cwd=cwd, env=env, capture_output=True, text=True, check=False)
    if result.returncode:
        raise RuntimeError(f"Test step failed: {arguments[0]}\n{result.stdout}\n{result.stderr}")
    return result.stdout


def main():
    """Install privately, compile an installed consumer, then test Python."""
    if os.name == "nt":
        print("The direct installed-consumer compiler invocation is not yet implemented for Windows.")
        return 77
    build, cmake, compiler = (Path(sys.argv[1]), sys.argv[2], sys.argv[3])
    source = Path(__file__).resolve().parents[1]
    work = Path(os.environ["IIFILEPROVIDER_TEST_DIRECTORY"]).resolve()
    prefix = work / "installed"
    run([cmake, "--install", str(build), "--prefix", str(prefix)])
    descriptor, name = tempfile.mkstemp(prefix="objects-installed-consumer-", dir=build)
    os.close(descriptor)
    executable = Path(name)
    try:
        library = prefix / "lib"
        run([compiler, "-std=c++23", "-DIISDK_IMPORT_IIFILEPROVIDER_OBJECTS=1",
             "-I", str(prefix / "include"), "-I", str(prefix / "include" / "iisdk"),
             str(source / "tests" / "objects_consumer" / "main.cpp"), "-L", str(library),
             "-liiFileProviderObjects", f"-Wl,-rpath,{library}", "-o", str(executable)])
        run([str(executable)], cwd=work)
        env = dict(os.environ, PYTHONPATH=str(prefix / "share" / "iiFileProvider" / "python"),
                   IIFILEPROVIDER_TEST_DIRECTORY=str(work), PYTHONDONTWRITEBYTECODE="1")
        env.pop("IIFILEPROVIDER_OBJECTS_LIBRARY", None)
        env.pop("IIFILEPROVIDER_NATIVE_LIBRARY", None)
        run([sys.executable, "-B", str(source / "tests" / "python_object_replacement.py")], cwd=work, env=env)
    finally:
        if executable.is_file() and not executable.is_symlink():
            executable.unlink()
    print("Installed C++ and Python object replacement APIs verified")
    return 0


if __name__ == "__main__":
    sys.exit(main())
