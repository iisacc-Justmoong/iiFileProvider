#!/usr/bin/env python3
"""Exercise the Windows SQLite binding guard with synthetic PE observations.

The fixtures are temporary files under resources and are never loaded as
executables. PE header parsing is supplied by a stub so the checks run on a
host without a Windows runtime or cross-binutils.
"""

import importlib.util
import os
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location("windows_sqlite_bindings", ROOT / "tests/windows_sqlite_bindings.py")
bindings = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(bindings)


class BindingGuardTests(unittest.TestCase):
    """A consumer must not combine the selected DLL with a second named one."""

    def setUp(self):
        """Create disposable files and a consistent staged-provider observation."""
        fixture_root = Path(os.environ.get("IIFILEPROVIDER_TEST_DIRECTORY", ROOT / "resources"))
        self.directory = tempfile.TemporaryDirectory(prefix="sqlite-binding-", dir=fixture_root)
        self.addCleanup(self.directory.cleanup)
        self.prefix = Path(self.directory.name)
        self.bin = self.prefix / "bin"
        self.bin.mkdir()
        header = self.prefix / "include/iiFileProvider/sqlite/sqlite3.h"
        header.parent.mkdir(parents=True)
        source_id = "2026-01-01 00:00:00 " + "a" * 64
        header.write_text(f'#define SQLITE_VERSION_NUMBER 3055000\n#define SQLITE_SOURCE_ID "{source_id}"\n')
        self.provider = self.bin / "libiiFileProviderSQLite3.dll"
        self.provider.write_bytes(b"MZ" + source_id.encode("ascii"))
        for name in bindings.COMPONENTS:
            (self.bin / f"lib{name}.dll").write_bytes(b"MZ")
        self.consumer = self.bin / "qsqlite.dll"
        self.consumer.write_bytes(b"MZ")
        self.imports = {self.provider.name.casefold()}

    def pe_details(self, image, _objdump):
        """Return controlled imports and exports without executing a PE image."""
        if image == self.provider:
            return ("The Export Tables\nsqlite3_open_v2\nsqlite3_libversion_number\nsqlite3_version\nThe Function Table", set())
        return "", self.imports if image == self.consumer else {self.provider.name.casefold()}

    def verify(self):
        """Run the real guard against the fixture with the controlled inspector."""
        with patch.object(bindings, "pe_details", side_effect=self.pe_details):
            return bindings.verify(self.prefix, Path("unused-objdump"), [self.consumer])

    def test_accepts_one_selected_sqlite_import(self):
        """Accept all component and driver imports when they select one DLL."""
        result = self.verify()
        self.assertEqual(len(result["consumers"]), 5)
        self.assertEqual(result["consumers"][-1]["sqlite_import"], self.provider.name)

    def test_rejects_missing_selected_sqlite_import(self):
        """Reject a driver that selects a different DLL instead of the provider."""
        self.imports = {"sqlite3.dll"}
        with self.assertRaisesRegex(ValueError, "does not import the staged SQLite DLL"):
            self.verify()

    def test_rejects_a_second_named_sqlite_import(self):
        """Reject a driver that names both the provider and another SQLite DLL."""
        self.imports.add("sqlite3.dll")
        with self.assertRaisesRegex(ValueError, "imports another SQLite DLL"):
            self.verify()


if __name__ == "__main__":
    unittest.main()
