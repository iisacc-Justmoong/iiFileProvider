"""Exercise the Python/native object-store boundary with isolated resources."""

import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

import ii_file_provider as provider


class PythonObjectReplacementTest(unittest.TestCase):
    def test_guarded_replacement_round_trip(self):
        resource_root = Path(os.environ["IIFILEPROVIDER_TEST_DIRECTORY"])
        with tempfile.TemporaryDirectory(prefix="python-replacement-", dir=resource_root) as temporary:
            root = Path(temporary)
            package, first, second = root / "package", root / "old.txt", root / "new.txt"
            first.write_text("original bytes", encoding="utf-8")
            second.write_text("replacement bytes", encoding="utf-8")
            with provider.ObjectStore(package, "python-fixture", mode="create") as store:
                with self.assertRaises(ValueError):
                    store.inspect_source("")
                with self.assertRaises(RuntimeError):
                    store.begin_session(origin="local:test", subject="writer", display_name="Writer",
                                        device="fixture", description="Invalid context",
                                        context={"attributes": {"token": "do-not-store"}})
                work = store.begin_session(origin="local:test", subject="writer", display_name="Writer",
                                           device="fixture", description="Python replacement")
                original = store.import_document(first, "files/note.txt", work["key"],
                                                 original_name="old.txt", annotations={"title": "Old"})
                guard = {name: original["file"][name] for name in ("key", "version", "validationKey")}
                source = store.inspect_source(second)
                self.assertEqual(store.lookup_path("files/note.txt")["key"], guard["key"])
                self.assertEqual(store.replacements(), [])
                for request in (
                    b'{"schemaVersion":1,"operation":"lookupPath","operation":"endSession","arguments":{"path":"files/note.txt"}}',
                    b'{"schemaVersion":1,"operation":"lookupPath","arguments":{"path":"files/note.txt","path":"other"}}',
                ):
                    result = store._library.iifp_objects_call(store._handle, request)
                    if result:
                        store._library.iifp_objects_free(result)
                        self.fail("duplicate native request fields must be rejected")
                    self.assertIn(b"duplicate", store._library.iifp_objects_last_error())
                with self.assertRaises(RuntimeError):
                    store._call("lookupPath", path="files/note.txt", unexpected=True)
                with self.assertRaises(ValueError):
                    store.replacements(limit=0)
                with self.assertRaises(RuntimeError):
                    store.replace_document(second, "files/note.txt", {**guard, "version": 99}, source,
                                           work["key"], original_name="new.txt")
                self.assertEqual(store.lookup_path("files/note.txt")["key"], guard["key"])
                changed = store.replace_document(second, "files/note.txt", guard, source, work["key"],
                                                 original_name="new.txt", annotations={"title": "New"})
                self.assertTrue(changed["previous"]["deleted"])
                self.assertNotEqual(changed["replacement"]["file"]["key"], guard["key"])
                self.assertEqual(store.lookup_path("files/note.txt")["key"], changed["replacement"]["file"]["key"])
                event = store.replacements(limit=1)[0]
                self.assertEqual(event["previousKey"], guard["key"])
                self.assertEqual(event["replacementKey"], changed["replacement"]["file"]["key"])
                self.assertEqual(store.replacement_for(event["replacementKey"])["sequence"], event["sequence"])
                self.assertIsNone(store.replacement_for(guard["key"]))
                self.assertTrue(store.validate_replacement(event["sequence"], payload=True))
                self.assertFalse(store.validate_replacement(event["sequence"] + 100, payload=True))
                self.assertEqual(store.replacements(after=event["sequence"]), [])
                store.extract(guard["key"], guard["version"], root / "restored.txt")
                self.assertEqual((root / "restored.txt").read_text(encoding="utf-8"), "original bytes")
                self.assertEqual(first.read_text(encoding="utf-8"), "original bytes")
                self.assertEqual(second.read_text(encoding="utf-8"), "replacement bytes")
                store.end_session(work["key"])
            with self.assertRaises(RuntimeError):
                store.lookup_path("files/note.txt")
            with provider.ObjectStore(package, "python-fixture", mode="read_only") as reader:
                self.assertEqual(reader.replacements()[0]["validationKey"], event["validationKey"])
                with self.assertRaises(RuntimeError):
                    reader.replace_document(second, "files/note.txt", guard, source, work["key"],
                                            original_name="new.txt")
            with self.assertRaises(ValueError):
                provider.ObjectStore(package, "python-fixture", mode="invalid")

    def test_missing_native_objects_library_does_not_fallback(self):
        resource_root = Path(os.environ["IIFILEPROVIDER_TEST_DIRECTORY"])
        with tempfile.TemporaryDirectory(prefix="python-missing-", dir=resource_root) as temporary:
            root = Path(temporary)
            env = dict(os.environ, IIFILEPROVIDER_OBJECTS_LIBRARY=str(root / "missing-library"))
            script = ("import sys; from ii_file_provider import ObjectStore; "
                      "ObjectStore(sys.argv[1], 'fixture', mode='create')")
            result = subprocess.run([sys.executable, "-B", "-c", script, str(root / "package")],
                                    env=env, capture_output=True, text=True, check=False)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("IIFILEPROVIDER_OBJECTS_LIBRARY", result.stderr)
            self.assertFalse((root / "package").exists())


if __name__ == "__main__":
    unittest.main()
