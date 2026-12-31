from pathlib import Path
import re

root = Path(__file__).resolve().parents[1]
project = (root / "CMakeLists.txt").read_text()
assert not re.search(r"add_subdirectory\s*\(\s*(?:CoreIO|example/CoreIO)", project, re.I), \
    "The standalone adapter build must not be reintroduced"
assert not (root / "CoreIO").exists(), "legacy adapter still sits in the module build"
adapter = root / "example/CoreIO"
assert (adapter / "CMakeLists.txt").is_file(), "consumer adapter is missing"
consumer = (adapter / "CMakeLists.txt").read_text()
assert "find_package(iiFileProvider " in consumer and "COMPONENTS CoreIO" in consumer
assert "iiFileProvider::CoreIO" in consumer and "find_package(iiSDKCore" not in consumer
definition = (root / "cmake/CoreIO.cmake").read_text()
assert "find_package(iiSDKCore" in definition and "iiFileProvider::iiFileProvider" in definition
assert "iiSDKCore::" not in (root / "cmake/Provider.cmake").read_text()
config = (root / "cmake/iiFileProviderConfig.cmake.in").read_text()
assert 'if("CoreIO" IN_LIST iiFileProvider_FIND_COMPONENTS' in config
assert config.index('if("CoreIO" IN_LIST') < config.index("find_dependency(iiSDKCore")
for base in (root / "src",):
    for path in base.rglob("*"):
        if path.is_relative_to(base / "CoreIO"):
            continue
        if path.suffix in {".h", ".cpp", ".mm"}:
            assert not re.search(r"#\s*(?:include|import)\s*[<\"]iiSDKCore/", path.read_text()), path
print("Core I/O is an isolated component of the provider package")
