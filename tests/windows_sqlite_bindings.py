#!/usr/bin/env python3
"""Inspect an installed Windows provider and optional SDK consumer DLLs.

The caller selects the installation prefix and PE inspection tool. This reads
the images without loading or executing them. The result is evidence about the
named imports and visible embedded source identifiers, not a Windows runtime
test or proof about other processes or images.
"""

import argparse
import json
import re
import subprocess
import sys
from pathlib import Path


COMPONENTS = ("iiFileProvider", "iiFileProviderNative", "iiFileProviderCatalog", "iiFileProviderObjects")


def unique_dll(directory, stem):
    """Resolve one explicitly named installed SDK DLL or reject ambiguity."""
    matches = [item for item in directory.glob("*.dll")
               if item.name.casefold() in {f"{stem}.dll".casefold(), f"lib{stem}.dll".casefold()}]
    if len(matches) != 1:
        raise ValueError(f"Expected one {stem} DLL in {directory}; found {len(matches)}")
    return matches[0]


def pe_details(image, objdump):
    """Read a PE image's import/export headers without launching the image."""
    if not image.is_file() or image.read_bytes()[:2] != b"MZ":
        raise ValueError(f"Missing or invalid Windows image: {image}")
    result = subprocess.run([str(objdump), "-p", str(image)], check=True,
                            capture_output=True, text=True, timeout=90)
    imports = re.findall(r"^\s*DLL Name:\s*(\S+)\s*$", result.stdout, re.MULTILINE | re.IGNORECASE)
    return result.stdout, {name.casefold() for name in imports}


def verify(prefix, objdump, consumers):
    """Check provider version, exported C API and each selected DLL binding.

    A consumer's imported DLL name must be the one staged with the provider;
    a visible embedded SQLite-style source identifier is rejected. The caller
    remains responsible for bundling this exact DLL and testing on Windows.
    """
    prefix = prefix.resolve()
    header = prefix / "include/iiFileProvider/sqlite/sqlite3.h"
    text = header.read_text(encoding="utf-8")
    version = re.search(r"^#define SQLITE_VERSION_NUMBER\s+(\d+)\s*$", text, re.MULTILINE)
    source = re.search(r'^#define SQLITE_SOURCE_ID\s+"([^"\n]+)"\s*$', text, re.MULTILINE)
    if not version or int(version.group(1)) < 3051003 or not source:
        raise ValueError("The staged SQLite header is not a supported WAL-fixed release")
    source_id = source.group(1).encode("ascii")
    provider = unique_dll(prefix / "bin", "iiFileProviderSQLite3")
    pe_headers, _ = pe_details(provider, objdump)
    if "The Export Tables" not in pe_headers:
        raise ValueError("The staged SQLite DLL has no visible export table")
    exports = pe_headers.split("The Export Tables", 1)[1].split("The Function Table", 1)[0]
    if source_id not in provider.read_bytes():
        raise ValueError("The staged SQLite header and DLL source IDs differ")
    for name in ("sqlite3_open_v2", "sqlite3_libversion_number", "sqlite3_version"):
        if not re.search(r"\b" + name + r"\b", exports):
            raise ValueError(f"The SQLite DLL does not expose {name}")

    images = [unique_dll(prefix / "bin", name) for name in COMPONENTS]
    images.extend(path.resolve() for path in consumers)
    results = []
    for image in images:
        _, imports = pe_details(image, objdump)
        if provider.name.casefold() not in imports:
            raise ValueError(f"{image} does not import the staged SQLite DLL")
        # A named import of a second SQLite DLL is inconsistent even if this
        # image also imports the selected provider. This check cannot identify
        # a differently named or dynamically loaded SQLite implementation.
        other_sqlite = sorted(name for name in imports
                              if "sqlite" in name and name != provider.name.casefold())
        if other_sqlite:
            raise ValueError(f"{image} imports another SQLite DLL: {', '.join(other_sqlite)}")
        if re.search(rb"\d{4}-\d{2}-\d{2} \d{2}:\d{2}:\d{2} [0-9a-f]{64}", image.read_bytes()):
            raise ValueError(f"{image} also contains an embedded SQLite-style source identifier")
        results.append({"image": str(image), "sqlite_import": provider.name})
    return {"provider": str(provider), "sqlite_version_number": int(version.group(1)),
            "consumers": results, "verification": "static PE headers and embedded source ID"}


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--prefix", type=Path, required=True)
    parser.add_argument("--objdump", type=Path, required=True)
    parser.add_argument("--consumer", type=Path, action="append", default=[])
    args = parser.parse_args(argv)
    try:
        print(json.dumps(verify(args.prefix, args.objdump, args.consumer), indent=2))
    except (ValueError, OSError, subprocess.SubprocessError) as error:
        print(f"Windows SQLite binding check failed: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
