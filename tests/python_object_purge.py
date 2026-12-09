"""Verify guarded object purge through the Python/native API boundary."""

import os
from pathlib import Path
import tempfile
import unittest

import ii_file_provider as provider


class PythonObjectPurgeTest(unittest.TestCase):
    def test_tombstone_and_guarded_purge(self):
        root = Path(os.environ["IIFILEPROVIDER_TEST_DIRECTORY"])
        with tempfile.TemporaryDirectory(prefix="python-purge-", dir=root) as temporary:
            work = Path(temporary)
            source = work / "source.txt"
            source.write_text("contents", encoding="utf-8")
            with provider.ObjectStore(work / "objects", "fixture", mode="create") as store:
                session = store.begin_session(origin="local:test", subject="owner", display_name="Owner",
                                              device="fixture", description="purge test")
                record = store.import_document(source, "deleted/source.txt", session["key"],
                                               original_name="source.txt")["file"]
                with self.assertRaises(RuntimeError):
                    store.purge_document(record["key"], record["version"])
                tombstone = store.erase(record["key"], record["version"], session["key"])
                with self.assertRaises(RuntimeError):
                    store.purge_document(record["key"], record["version"])
                self.assertTrue(store.purge_document(record["key"], tombstone["version"]))
                self.assertIsNone(store.lookup_path("deleted/source.txt"))
                self.assertEqual(source.read_text(encoding="utf-8"), "contents")
                store.end_session(session["key"])


if __name__ == "__main__":
    unittest.main()
