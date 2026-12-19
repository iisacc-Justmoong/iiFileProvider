"""Verify the Python logical snapshot through its native storage owner."""

import os
from pathlib import Path
import tempfile
import unittest

import ii_file_provider as provider


class PythonLogicalObjectSnapshotTest(unittest.TestCase):
    def test_logical_snapshot_lifetime_and_bounds(self):
        resource_root = Path(os.environ["IIFILEPROVIDER_TEST_DIRECTORY"])
        with tempfile.TemporaryDirectory(prefix="python-object-logical-", dir=resource_root) as temporary:
            root = Path(temporary)
            staging = root / "staging"
            staging.mkdir()
            (staging / "unrelated").write_text("preserved", encoding="utf-8")
            source = root / "source"
            source.write_bytes(b"logical snapshot payload")
            with provider.ObjectStore(root / "store", "fixture", mode="create") as store:
                session = store.begin_session(origin="local:test", subject="owner", display_name="Owner",
                                              device="fixture", description="logical snapshot")
                record = store.import_document(source, "files/source", session["key"], original_name="source")["file"]
                with self.assertRaises(ValueError):
                    store.logical_snapshot(staging, maximum_bytes=0, timeout_ms=1000)
                with self.assertRaises(ValueError):
                    store.logical_snapshot(staging, maximum_bytes=1024, timeout_ms=True)
                with self.assertRaises(RuntimeError):
                    store.logical_snapshot(staging, maximum_bytes=1, timeout_ms=1000)
                snapshot = store.logical_snapshot(staging, maximum_bytes=8 * 1024 * 1024, timeout_ms=10000)
                path = snapshot.directory
                self.assertGreater(snapshot.database_bytes, 0)
                store.erase(record["key"], record["version"], session["key"])
            with snapshot:
                with provider.ObjectStore(path, "fixture", mode="read_only") as captured:
                    self.assertEqual(captured.lookup_path("files/source")["key"], record["key"])
                    captured.extract(record["key"], record["version"], root / "restored")
                self.assertEqual((root / "restored").read_bytes(), b"logical snapshot payload")
            self.assertFalse(path.exists())
            self.assertEqual((staging / "unrelated").read_text(encoding="utf-8"), "preserved")
            with self.assertRaises(RuntimeError):
                _ = snapshot.directory


if __name__ == "__main__":
    unittest.main()
