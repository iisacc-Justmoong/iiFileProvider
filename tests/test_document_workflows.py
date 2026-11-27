"""Contract tests for the public Python wrappers over the native document API."""
import hashlib
import json
import os
from pathlib import Path
import sys
import unittest

from ii_file_provider.document_workflows import (
    AtomicOutputCommit, LinkedAssetFileProbe, NamedExportDestination,
    NamedSaveDestination, PresetFileStore, ScopedDocumentAccessLease,
    StreamedFilePublication,
)

ROOT = Path(os.environ["IIFILEPROVIDER_TEST_DIRECTORY"])
LIBRARY = os.environ["IIFILEPROVIDER_NATIVE_LIBRARY"]


class DocumentWorkflows(unittest.TestCase):
    def test_named_destinations_are_values_and_reject_traversal(self):
        for cls in (NamedSaveDestination, NamedExportDestination):
            operation = cls(LIBRARY)
            result = operation.execute(ROOT, "image.png", "image/png", False)
            self.assertTrue(result["ok"], result)
            self.assertEqual(result["path"], str(ROOT / "image.png"))
            self.assertFalse((ROOT / "image.png").exists())
            self.assertEqual(operation.execute(ROOT, "../escape", "x", False)["code"], "invalid_name")
            self.assertEqual(operation.execute(ROOT, "C:escape", "x", False)["code"], "invalid_name")
            self.assertEqual(operation.execute(ROOT, "NUL.txt", "x", False)["code"], "invalid_name")
            self.assertEqual(operation.execute(ROOT, "trailing.", "x", False)["code"], "invalid_name")
            self.assertEqual(operation.execute(Path("relative"), "x", "x", False)["code"], "invalid_path")

    def test_stream_and_atomic_commit_preserve_existing_on_conflict(self):
        stage, target = ROOT / "stream.stage", ROOT / "stream.bin"
        target.write_bytes(b"old")
        fd = os.open(stage, os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o600)
        try:
            stream = StreamedFilePublication(LIBRARY)
            for chunk in (b"hello", b"\0world"):
                result = stream.execute(fd, chunk)
                self.assertTrue(result["ok"], result)
                self.assertEqual(result["bytes_written"], len(chunk))
            os.fsync(fd)
        finally:
            os.close(fd)
        commit = AtomicOutputCommit(LIBRARY)
        conflict = commit.execute(stage, target, False)
        self.assertEqual(conflict["code"], "already_exists")
        self.assertEqual(target.read_bytes(), b"old")
        self.assertTrue(stage.exists())
        self.assertTrue(commit.execute(stage, target, True)["ok"])
        self.assertEqual(target.read_bytes(), b"hello\0world")
        self.assertFalse(stage.exists())

    def test_linked_asset_probe_hash_limit_and_symlink(self):
        path = ROOT / "asset.bin"
        path.write_bytes(b"linked data")
        probe = LinkedAssetFileProbe(LIBRARY)
        digest = hashlib.sha256(b"linked data").hexdigest()
        result = probe.execute(path, 100, digest)
        self.assertTrue(result["ok"], result)
        self.assertEqual(result["sha256"], digest)
        self.assertTrue(result["matches"])
        self.assertEqual(probe.execute(path, 4)["code"], "limit_exceeded")
        self.assertEqual(probe.execute(path, 100, "0" * 64)["code"], "hash_mismatch")
        self.assertEqual(probe.execute(ROOT / "missing", 100)["code"], "not_found")
        if hasattr(os, "symlink"):
            link = ROOT / "asset-link"
            try:
                os.symlink(path, link)
            except OSError:
                pass
            else:
                self.assertEqual(probe.execute(link, 100)["code"], "invalid_source")

    def test_raw_and_versioned_preset_roundtrip_and_corruption(self):
        store = PresetFileStore(LIBRARY)
        payload = b"\x00\x01custom\xff"
        for encoding in ("raw", "versioned"):
            path = ROOT / (encoding + ".preset")
            stage = ROOT / (encoding + ".stage")
            result = store.execute("write", path, encoding=encoding, stage=stage,
                                   name="Brush", format="application/x-brush",
                                   data=payload, limit=1024, overwrite=False)
            self.assertTrue(result["ok"], result)
            result = store.execute("read", path, encoding=encoding, name="Brush",
                                   format="application/x-brush", limit=1024)
            self.assertTrue(result["ok"], result)
            self.assertEqual(result["data"], payload)
            self.assertEqual(result["name"], "Brush")
            self.assertEqual(result["format"], "application/x-brush")
            if encoding == "versioned":
                damaged = path.read_bytes()[:-1] + b"?"
                path.write_bytes(damaged)
                self.assertEqual(store.execute("read", path, encoding=encoding, limit=1024)["code"], "hash_mismatch")

    def test_lease_lifetime_and_contention(self):
        document, lock_path = ROOT / "lease.txt", ROOT / "lease.lock"
        document.write_bytes(b"document")
        lock_path.write_bytes(b"")
        first = ScopedDocumentAccessLease(LIBRARY)
        second = ScopedDocumentAccessLease(LIBRARY)
        try:
            result = first.execute(document, lock_path, "exclusive")
            self.assertTrue(result["ok"], result)
            self.assertEqual(second.execute(document, lock_path, "exclusive")["code"], "lock_unavailable")
        finally:
            first.close()
        try:
            self.assertTrue(second.execute(document, lock_path, "exclusive")["ok"])
        finally:
            second.close()

    def test_lease_rejects_invalid_bookmark(self):
        document, lock_path = ROOT / "bookmark.txt", ROOT / "bookmark.lock"
        document.write_bytes(b"document")
        lock_path.write_bytes(b"")
        lease = ScopedDocumentAccessLease(LIBRARY)
        try:
            result = lease.execute(document, lock_path, "shared", bookmark=b"invalid")
            self.assertFalse(result["ok"])
            self.assertIn(result["code"], ("invalid_bookmark", "unsupported_scope"))
        finally:
            lease.close()

    def test_missing_document_fails_without_holding_lock(self):
        document, lock_path = ROOT / "lease-missing.txt", ROOT / "lease-missing.lock"
        lock_path.write_bytes(b"")
        first = ScopedDocumentAccessLease(LIBRARY)
        second = ScopedDocumentAccessLease(LIBRARY)
        try:
            self.assertEqual(first.execute(document, lock_path, "exclusive")["code"], "not_found")
            document.write_bytes(b"now present")
            self.assertTrue(second.execute(document, lock_path, "exclusive")["ok"])
        finally:
            first.close()
            second.close()

    def test_corrupt_preset_metadata_reports_invalid_preset(self):
        path = ROOT / "invalid-header.preset"
        path.write_bytes(b"iifp.preset/1\n1\n{")
        result = PresetFileStore(LIBRARY).execute("read", path, encoding="versioned", limit=100)
        self.assertEqual(result["code"], "invalid_preset")
        self.assertEqual(path.read_bytes(), b"iifp.preset/1\n1\n{")

    def test_preset_conflicts_never_replace_existing_stage_or_target(self):
        path, stage = ROOT / "preset-conflict", ROOT / "preset-conflict.stage"
        path.write_bytes(b"original")
        stage.write_bytes(b"another writer")
        store = PresetFileStore(LIBRARY)
        args = dict(encoding="raw", stage=stage, name="test", format="binary", data=b"new", limit=10)
        self.assertEqual(store.execute("write", path, **args)["code"], "stage_exists")
        self.assertEqual(stage.read_bytes(), b"another writer")
        stage.unlink()
        self.assertEqual(store.execute("write", path, **args)["code"], "already_exists")
        self.assertEqual(path.read_bytes(), b"original")
        self.assertFalse(stage.exists())

    def test_unknown_preset_metadata_is_not_silently_dropped(self):
        path, stage = ROOT / "future.preset", ROOT / "future.stage"
        store = PresetFileStore(LIBRARY)
        self.assertTrue(store.execute("write", path, encoding="versioned", stage=stage,
                                      name="test", format="binary", data=b"v", limit=10)["ok"])
        magic, length, remainder = path.read_bytes().split(b"\n", 2)
        length = int(length)
        header = json.loads(remainder[:length])
        header["future_property"] = "retain me"
        encoded = json.dumps(header).encode("utf-8")
        original = magic + b"\n" + str(len(encoded)).encode("ascii") + b"\n" + encoded + remainder[length:]
        path.write_bytes(original)
        self.assertEqual(store.execute("read", path, encoding="versioned", limit=10)["code"], "unsupported_preset")
        self.assertEqual(path.read_bytes(), original)

    def test_shared_lock_and_stream_errors(self):
        document, lock_path = ROOT / "shared.txt", ROOT / "shared.lock"
        document.write_bytes(b"document")
        lock_path.write_bytes(b"")
        with ScopedDocumentAccessLease(LIBRARY) as first, ScopedDocumentAccessLease(LIBRARY) as second:
            self.assertTrue(first.execute(document, lock_path, "shared")["ok"])
            self.assertTrue(second.execute(document, lock_path, "shared")["ok"])
        result = StreamedFilePublication(LIBRARY).execute(-1, b"x")
        self.assertEqual(result["code"], "invalid_descriptor")
        self.assertEqual(result["bytes_written"], 0)

    def test_large_probe_and_unicode_name(self):
        data = bytes(range(256)) * 1025
        path = ROOT / "긴 자산.bin"
        path.write_bytes(data)
        destination = NamedSaveDestination(LIBRARY).execute(ROOT, path.name, "application/octet-stream", True)
        self.assertEqual(destination["path"], str(path))
        result = LinkedAssetFileProbe(LIBRARY).execute(path, len(data), hashlib.sha256(data).hexdigest())
        self.assertTrue(result["ok"], result)
        self.assertEqual(result["size"], len(data))

    def test_borrowed_document_descriptor_is_duplicated_and_released(self):
        document, lock_path = ROOT / "granted-fd.txt", ROOT / "granted-fd.lock"
        document.write_bytes(b"portal grant")
        lock_path.write_bytes(b"")
        descriptor = os.open(document, os.O_RDONLY)
        with ScopedDocumentAccessLease(LIBRARY) as lease:
            result = lease.execute(None, lock_path, "shared", descriptor=descriptor)
            self.assertTrue(result["ok"], result)
            borrowed = result["descriptor"]
            self.assertNotEqual(borrowed, descriptor)
            os.close(descriptor)
            self.assertEqual(os.read(borrowed, 20), b"portal grant")
        with self.assertRaises(OSError):
            os.fstat(borrowed)

    @unittest.skipIf(os.name == "nt", "Windows descriptor access is checked by its native handle")
    def test_read_only_grant_cannot_claim_write_access(self):
        document, lock_path = ROOT / "read-only-grant.txt", ROOT / "read-only-grant.lock"
        document.write_bytes(b"read only")
        lock_path.write_bytes(b"")
        descriptor = os.open(document, os.O_RDONLY)
        try:
            with ScopedDocumentAccessLease(LIBRARY) as lease:
                result = lease.execute(None, lock_path, "shared", descriptor=descriptor, write_access=True)
                self.assertEqual(result["code"], "scope_denied")
        finally:
            os.close(descriptor)

    @unittest.skipIf(os.name == "nt", "This close-failure fixture uses POSIX descriptors")
    def test_lease_reports_close_failure_and_still_releases_lock(self):
        document, lock_path = ROOT / "failed-close.txt", ROOT / "failed-close.lock"
        document.write_bytes(b"bytes")
        lock_path.write_bytes(b"")
        lease = ScopedDocumentAccessLease(LIBRARY)
        result = lease.execute(document, lock_path, "exclusive")
        self.assertTrue(result["ok"])
        os.close(result["descriptor"])  # Simulate an invalidated borrowed handle.
        closed = lease.close()
        self.assertEqual(closed["code"], "close_failed")
        with ScopedDocumentAccessLease(LIBRARY) as next_lease:
            self.assertTrue(next_lease.execute(document, lock_path, "exclusive")["ok"])

    def test_unavailable_peer_error_check_is_not_reported_as_success(self):
        document, lock_path = ROOT / "no-peer.txt", ROOT / "no-peer.lock"
        document.write_bytes(b"bytes")
        lock_path.write_bytes(b"")
        lease = ScopedDocumentAccessLease(LIBRARY)
        self.assertTrue(lease.execute(document, lock_path, "exclusive")["ok"])
        result = lease.close(check_peer_error=True)
        self.assertEqual(result["code"], "peer_check_unavailable")
        with ScopedDocumentAccessLease(LIBRARY) as next_lease:
            self.assertTrue(next_lease.execute(document, lock_path, "exclusive")["ok"])

    @unittest.skipIf(os.name == "nt", "pipe descriptor semantics differ on Windows")
    def test_streamed_publication_supports_provider_pipes(self):
        reader, writer = os.pipe()
        try:
            stream = StreamedFilePublication(LIBRARY)
            self.assertTrue(stream.execute(writer, b"pipe")["ok"])
            self.assertEqual(os.read(reader, 4), b"pipe")
            os.close(reader)
            reader = -1
            self.assertEqual(stream.execute(writer, b"broken")["code"], "write_failed")
        finally:
            if reader >= 0:
                os.close(reader)
            os.close(writer)

    def test_platform_grants_fail_explicitly_when_not_supported(self):
        lock_path = ROOT / "foreign-platform.lock"
        lock_path.write_bytes(b"")
        with ScopedDocumentAccessLease(LIBRARY) as lease:
            if sys.platform != "win32":
                result = lease.execute(None, lock_path, "shared", windows_token="token")
                self.assertEqual(result["code"], "unsupported_scope")
            if "ANDROID_ROOT" not in os.environ:
                result = lease.execute(None, lock_path, "shared", android_uri="content://provider/item")
                self.assertEqual(result["code"], "unsupported_scope")


if __name__ == "__main__":
    unittest.main()
