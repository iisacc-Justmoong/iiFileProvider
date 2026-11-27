"""Explicit native document workflow objects; each requires a library path.

All execute methods return owned dictionaries containing ``ok``, ``code`` and
``message``. Filesystem authority, descriptors, staging names and orchestration
are supplied by the caller. The lease is a context manager and must be closed.
"""
from __future__ import annotations

import ctypes
import json
import os


class _Response(ctypes.Structure):
    _fields_ = [("json", ctypes.c_void_p), ("payload", ctypes.c_void_p),
                ("payload_size", ctypes.c_size_t)]


class _Native:
    """Own one explicit ctypes binding; does not discover libraries or paths."""
    def __init__(self, library):
        self.library = ctypes.CDLL(os.fspath(library))
        self.library.iifp_document_execute.argtypes = [ctypes.c_char_p, ctypes.c_void_p,
                                                        ctypes.c_size_t, ctypes.POINTER(_Response)]
        self.library.iifp_document_execute.restype = ctypes.c_int
        self.library.iifp_document_lease_create.argtypes = []
        self.library.iifp_document_lease_create.restype = ctypes.c_void_p
        self.library.iifp_document_lease_execute.argtypes = [ctypes.c_void_p, ctypes.c_char_p,
            ctypes.c_void_p, ctypes.c_size_t, ctypes.POINTER(_Response)]
        self.library.iifp_document_lease_execute.restype = ctypes.c_int
        self.library.iifp_document_lease_destroy.argtypes = [ctypes.c_void_p]
        self.library.iifp_document_lease_destroy.restype = None
        self.library.iifp_document_lease_release.argtypes = [ctypes.c_void_p, ctypes.c_void_p,
                                                             ctypes.c_size_t, ctypes.c_int, ctypes.POINTER(_Response)]
        self.library.iifp_document_lease_release.restype = ctypes.c_int
        self.library.iifp_document_response_free.argtypes = [ctypes.POINTER(_Response)]
        self.library.iifp_document_response_free.restype = None

    def call(self, request, payload=b"", lease=None):
        data = bytes(payload)
        buffer = ctypes.create_string_buffer(data, len(data)) if data else None
        encoded = json.dumps(request, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
        result = _Response()
        if lease is None:
            status = self.library.iifp_document_execute(encoded, buffer, len(data), ctypes.byref(result))
        else:
            status = self.library.iifp_document_lease_execute(lease, encoded, buffer, len(data), ctypes.byref(result))
        if status:
            raise MemoryError("Could not allocate a native document response")
        try:
            body = json.loads(ctypes.string_at(result.json).decode("utf-8"))
            data = ctypes.string_at(result.payload, result.payload_size) if result.payload_size else b""
            return body, data
        finally:
            self.library.iifp_document_response_free(ctypes.byref(result))

    def release(self, lease, failure="", check_peer=False):
        result = _Response()
        data = failure.encode("utf-8")
        buffer = ctypes.create_string_buffer(data, len(data)) if data else None
        if self.library.iifp_document_lease_release(lease, buffer, len(data), check_peer, ctypes.byref(result)):
            raise MemoryError("Could not allocate a native lease response")
        try:
            return json.loads(ctypes.string_at(result.json).decode("utf-8"))
        finally:
            self.library.iifp_document_response_free(ctypes.byref(result))


def _path(value):
    return os.fsdecode(os.fspath(value))


def _limit(value):
    if not isinstance(value, int) or isinstance(value, bool) or not 0 <= value <= (1 << 64) - 1:
        raise ValueError("limit must be a nonnegative 64-bit integer")
    return value


class NamedSaveDestination:
    """Validate a user-selected save name without accessing the filesystem."""
    def __init__(self, library):
        self._native = _Native(library)

    def execute(self, directory, name, format, overwrite):
        """Return validated naming values without inspecting or creating a file."""
        return self._native.call({"operation": "save_destination", "directory": _path(directory),
                                  "name": name, "format": format, "overwrite": overwrite})[0]


class NamedExportDestination:
    """Validate an export destination independently of save intent."""
    def __init__(self, library):
        self._native = _Native(library)

    def execute(self, directory, name, format, overwrite):
        """Return export naming values without inspecting or creating a file."""
        return self._native.call({"operation": "export_destination", "directory": _path(directory),
                                  "name": name, "format": format, "overwrite": overwrite})[0]


class ScopedDocumentAccessLease:
    """Hold a nonblocking shared/exclusive lock and a document authority.

    The caller supplies an existing lock file and must close the lease or use a
    context manager. The document authority can be a path, Apple bookmark,
    borrowed descriptor, Android content URI, or Windows access-list token as
    supported by the host. A failed acquisition releases partial resources.
    Instances are not thread-safe and must not be used after close.
    """
    def __init__(self, library):
        self._native = _Native(library)
        self._handle = self._native.library.iifp_document_lease_create()
        self._acquired = False
        self._android = False
        if not self._handle:
            raise MemoryError("Could not allocate a document access lease")

    def execute(self, document, lock_file, lock, *, bookmark=b"", descriptor=None,
                android_uri="", android_mode="", android_environment=0, android_resolver=0,
                windows_token="", windows_access_list=0, write_access=False):
        """Acquire caller-supplied authority and a nonblocking cooperative lock.

        Pass exactly one authority; platform pointers remain owned by the host.
        The returned descriptor is borrowed until close, and the host serializes
        calls. A failed acquisition releases any partially acquired resources.
        """
        if not self._handle:
            raise ValueError("Lease is closed")
        result = self._native.call({"document": None if document is None else _path(document),
                                    "lock_file": _path(lock_file), "lock": lock,
                                    "descriptor": -1 if descriptor is None else descriptor,
                                    "android_uri": android_uri, "android_mode": android_mode,
                                    "android_environment": android_environment,
                                    "android_resolver": android_resolver, "windows_token": windows_token,
                                    "windows_access_list": windows_access_list,
                                    "write_access": write_access}, bookmark, lease=self._handle)[0]
        if result["ok"]:
            self._acquired = True
            self._android = bool(android_uri)
        return result

    def close(self, *, error="", check_peer_error=False):
        """Release resources and return close diagnostics; repeated closes succeed."""
        if getattr(self, "_handle", None):
            try:
                result = self._native.release(self._handle, error, check_peer_error) if self._acquired else {"ok": True, "code": "", "message": ""}
            finally:
                self._native.library.iifp_document_lease_destroy(self._handle)
                self._handle = None
                self._acquired = False
                self._android = False
            return result
        return {"ok": True, "code": "", "message": ""}

    def __enter__(self):
        return self

    def __exit__(self, _type, exception, _traceback):
        failure = (str(exception) or type(exception).__name__) if exception is not None and self._android else ""
        result = self.close(error=failure)
        if not result["ok"]:
            if exception is not None:
                exception.add_note("Document lease release failed: " + result["message"])
            else:
                raise OSError(result["message"])

    def __del__(self):
        self.close()


class StreamedFilePublication:
    """Write one chunk to a borrowed file or pipe without closing or committing."""
    def __init__(self, library):
        self._native = _Native(library)

    def execute(self, descriptor, data):
        """Write a chunk, reporting partial progress without closing the descriptor."""
        return self._native.call({"operation": "stream", "descriptor": descriptor}, data)[0]


class AtomicOutputCommit:
    """Publish an already closed and flushed stage; retain it on failure."""
    def __init__(self, library):
        self._native = _Native(library)

    def execute(self, stage, destination, overwrite):
        """Commit a closed stage or return a failure while preserving the stage."""
        return self._native.call({"operation": "commit", "stage": _path(stage),
                                  "destination": _path(destination), "overwrite": overwrite})[0]


class LinkedAssetFileProbe:
    """Hash an explicitly selected regular file with bounded native memory."""
    def __init__(self, library):
        self._native = _Native(library)

    def execute(self, path, limit, expected_sha256=None):
        """Return a bounded SHA-256 observation and optional comparison result."""
        return self._native.call({"operation": "probe", "path": _path(path),
                                  "limit": _limit(limit), "expected_sha256": expected_sha256})[0]


class PresetFileStore:
    """Read or atomically write opaque raw bytes or the versioned envelope."""
    def __init__(self, library):
        self._native = _Native(library)

    def execute(self, action, path, *, encoding, limit, stage=None, name="", format="",
                data=b"", overwrite=False):
        """Read or write a bounded preset using caller-selected paths and encoding.

        A write owns only the newly created stage until atomic publication;
        versioned reads validate metadata, length, and the payload hash.
        """
        request = {"operation": "preset", "action": action, "path": _path(path),
                   "encoding": encoding, "limit": _limit(limit), "name": name,
                   "format": format, "overwrite": overwrite,
                   "stage": None if stage is None else _path(stage)}
        result, payload = self._native.call(request, data)
        result["data"] = payload
        return result
