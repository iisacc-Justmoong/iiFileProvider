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
    build, cmake, compiler = (Path(sys.argv[1]).resolve(strict=True), sys.argv[2], sys.argv[3])
    config = sys.argv[4] if len(sys.argv) > 4 and sys.argv[4] else "Release"
    toolchain = sys.argv[5] if len(sys.argv) > 5 else ""
    source = Path(__file__).resolve().parents[1]
    work = Path(os.environ["IIFILEPROVIDER_TEST_DIRECTORY"]).resolve()
    with tempfile.TemporaryDirectory(prefix="objects-installed-consumer-", dir=build) as staging:
        stage = Path(staging).resolve(strict=True)
        if not stage.is_relative_to(build) or stage == build:
            raise RuntimeError("Installed consumer workspace escaped the build directory")
        prefix = stage / "installed"
        run([cmake, "--install", str(build), "--prefix", str(prefix), "--config", config])
        library = prefix / "lib"
        env = dict(os.environ)
        if os.name == "nt":
            consumer = stage / "consumer" / "build"
            configure = [cmake, "-S", str(source / "tests" / "objects_consumer"), "-B", str(consumer),
                         f"-DCMAKE_PREFIX_PATH={prefix}", f"-DCMAKE_CXX_COMPILER={compiler}",
                         f"-DCMAKE_BUILD_TYPE={config}", "-DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF",
                         "-DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF"]
            if toolchain:
                configure.append(f"-DCMAKE_TOOLCHAIN_FILE={toolchain}")
            run(configure)
            run([cmake, "--build", str(consumer), "--target", "objects_installed", "--config", config, "--parallel", "2"])
            candidates = [consumer / "objects_installed.exe", consumer / config / "objects_installed.exe"]
            executable, = [path for path in candidates if path.is_file()]
            env["PATH"] = str(prefix / "bin") + os.pathsep + env.get("PATH", "")
        else:
            executable = stage / "objects_installed"
            run([compiler, "-std=c++23", "-DIISDK_IMPORT_IIFILEPROVIDER_OBJECTS=1",
                 "-I", str(prefix / "include"), "-I", str(prefix / "include" / "iisdk"),
                 str(source / "tests" / "objects_consumer" / "main.cpp"), "-L", str(library),
                 "-liiFileProviderObjects", f"-Wl,-rpath,{library}", "-o", str(executable)])
        run([str(executable)], cwd=work, env=env)
        env = dict(os.environ, PYTHONPATH=str(prefix / "share" / "iiFileProvider" / "python"),
                   IIFILEPROVIDER_TEST_DIRECTORY=str(work), PYTHONDONTWRITEBYTECODE="1")
        if os.name == "nt":
            env["PATH"] = str(prefix / "bin") + os.pathsep + env.get("PATH", "")
        env.pop("IIFILEPROVIDER_OBJECTS_LIBRARY", None)
        env.pop("IIFILEPROVIDER_NATIVE_LIBRARY", None)
        run([sys.executable, "-B", str(source / "tests" / "python_object_replacement.py")], cwd=work, env=env)
    print("Installed C++ and Python object replacement APIs verified")
    return 0


if __name__ == "__main__":
    sys.exit(main())
