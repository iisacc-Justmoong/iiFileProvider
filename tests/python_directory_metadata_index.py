"""Exercise the directory metadata owner through the installed-style Python API."""
from pathlib import Path
import json
import hashlib
import os
import sqlite3
import tempfile

from ii_file_provider import DirectoryMetadataIndex

# On Windows ctypes uses the secure DLL search path, which does not consult
# PATH. The build keeps the native dependency in a sibling directory; an
# installed package instead places both DLLs in the same bin directory.
_native_library = os.environ.get("IIFILEPROVIDER_NATIVE_LIBRARY")
_native_dll_directory = (os.add_dll_directory(str(Path(_native_library).parent))
                         if os.name == "nt" and _native_library else None)


def main():
    base = Path(os.environ["IIFILEPROVIDER_TEST_DIRECTORY"])
    with tempfile.TemporaryDirectory(dir=base) as workspace:
        root = Path(workspace)
        (root / "files").mkdir()
        payload = root / "files" / "asset.txt"
        payload.write_text("original", encoding="utf-8")
        value = json.dumps({"format": "iiFileProvider.Metadata", "schema": 1,
                            "fileKey": "file-22222222222222222222222222222222",
                            "path": "files/asset.txt", "revision": 1,
                            "metadata": {"title": "catalog secret"}, "collections": []})
        with DirectoryMetadataIndex(root, mode="create") as index:
            index.put("files/asset.txt", value)
            assert index.read("files/asset.txt") == value
            assert index.history("files/asset.txt") == [{"revision": 1, "path": "files/asset.txt", "document": value}]
            assert index.contains("files/asset.txt") and not index.contains("files/unknown.txt")
            assert index.paths() == ["files/asset.txt.iisacc.json"]
            page = index.paths_page(limit=1)
            assert page == {"paths": ["files/asset.txt.iisacc.json"], "next": None}
            state = index.inspect_asset("files/asset.txt")
            assert state["size"] == 8 and state["identity"] and state["contentVersion"]
            chunk = index.read_asset("files/asset.txt", offset=1, maximum_bytes=3)
            assert chunk["bytes"] == b"rig" and chunk["size"] == 8 and not chunk["eof"] and chunk["identity"] == state["identity"]
            payload.write_text("new resident bytes", encoding="utf-8")
            try:
                index.read_asset("files/asset.txt", maximum_bytes=2, expected=chunk["contentVersion"])
            except RuntimeError:
                pass
            else:
                raise AssertionError("stale file content version was accepted")
            payload.write_text("original", encoding="utf-8")
            db = sqlite3.connect(root / ".iisacc-file-provider" / "metadata-paths.sqlite3")
            assert db.execute("SELECT * FROM metadata_paths").fetchall() == [("files/asset.txt.iisacc.json",)]
            db.close()
            try:
                index.erase("files/asset.txt", value + " ")
            except RuntimeError:
                pass
            else:
                raise AssertionError("stale expected metadata was accepted")
            assert index.erase("files/asset.txt", value)
            assert index.paths() == [] and payload.read_text(encoding="utf-8") == "original"
        with DirectoryMetadataIndex(root) as reader:
            assert reader.read("files/asset.txt") is None
        with DirectoryMetadataIndex(root, mode="read_write") as index:
            metadata = index.observe_asset("files/asset.txt")
            state = index.inspect_asset("files/asset.txt")
            assert json.loads(metadata)["nativeIdentity"] == state["identity"]
            assert index.observe_asset("files/asset.txt") == metadata
            payload.rename(root / "files" / "moved.txt")
            moved = index.relocate_asset("files/asset.txt", "files/moved.txt", metadata)
            assert json.loads(moved)["path"] == "files/moved.txt" and index.paths() == ["files/moved.txt.iisacc.json"]
            assert [entry["revision"] for entry in index.history("files/moved.txt")] == [1, 2]
            assert index.erase("files/moved.txt", moved)
            hashed = index.index_asset("files/moved.txt")
            document = json.loads(hashed)
            assert document["contentDigest"]["algorithm"] == "sha256"
            assert document["contentDigest"]["value"] == hashlib.sha256(b"original").hexdigest()
            assert index.current_hash("files/moved.txt") == hashlib.sha256(b"original").hexdigest()
            assert index.index_asset("files/moved.txt") == hashed
            (root / "files" / "moved.txt").write_text("changed", encoding="utf-8")
            assert index.current_hash("files/moved.txt") is None
            db = sqlite3.connect(root / ".iisacc-file-provider" / "metadata-paths.sqlite3")
            assert db.execute("SELECT * FROM metadata_paths").fetchall() == [("files/moved.txt.iisacc.json",)]
            db.close()
            replacement = root / "files" / "replacement.tmp"
            replacement.write_text("replacement", encoding="utf-8")
            os.replace(replacement, root / "files" / "moved.txt")
            candidate = index.inspect_replacement("files/moved.txt", hashed)
            updated = index.rebind_replacement("files/moved.txt", hashed, candidate)
            assert json.loads(updated)["nativeIdentity"] == candidate["identity"]
            assert "contentDigest" not in json.loads(updated)
            prior_history = index.history("files/moved.txt")
            assert index.prepare_erasure("files/moved.txt", updated)
            try:
                index.finalize_erasures([{"asset": "files/moved.txt", "expected": updated}])
            except RuntimeError:
                pass
            else:
                raise AssertionError("live native file permitted history finalization")
            index.put("files/moved.txt", updated)
            assert index.history("files/moved.txt") == prior_history
            assert index.erase("files/moved.txt", updated)
            missing = root / "files" / "missing.txt"
            missing.write_text("deleted", encoding="utf-8")
            index.observe_asset("files/missing.txt")
            missing.unlink()
            assert index.reconcile_missing(["files"]) == {"removed": 1, "relocated": 0}
            assert not index.contains("files/missing.txt")


if __name__ == "__main__":
    main()
