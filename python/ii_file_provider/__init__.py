"""File creation owned by iiFileProvider; existing Python codecs borrow streams.

The adapter loads the native library. Missing native support is an error, never
a fallback to an independent final-file writer. No model or GUI dependency.
"""
from __future__ import annotations

import builtins
import contextlib
import ctypes
import errno
import io
import json
import os
from pathlib import Path
import shutil
import sys
import tempfile as _tempfile
import threading
import uuid

_library = None


def _native():
    global _library
    if _library is not None:
        return _library
    name = "iiFileProviderNative.dll" if os.name == "nt" else (
        "libiiFileProviderNative.dylib" if sys.platform == "darwin" else "libiiFileProviderNative.so")
    candidates = []
    if os.environ.get("IIFILEPROVIDER_NATIVE_LIBRARY"):
        candidates.append(Path(os.environ["IIFILEPROVIDER_NATIVE_LIBRARY"]))
    # Installed share/iiFileProvider/python and source python layouts.
    for parent in Path(__file__).resolve().parents:
        candidates.extend((parent / "lib" / name, parent / "bin" / name, parent / name))
        if sys.platform == "darwin":
            candidates.extend(sorted((parent / "lib").glob("libiiFileProviderNative*.dylib")))
            candidates.extend(sorted((parent / "Frameworks").glob("libiiFileProviderNative*.dylib")))
        elif os.name != "nt":
            candidates.extend(sorted((parent / "lib").glob("libiiFileProviderNative.so.*")))
    prefix = Path.home() / ".local" / "SDK" / "iiFileProvider"
    candidates.extend((prefix / "lib" / name, prefix / "bin" / name))
    for candidate in candidates:
        if candidate.is_file():
            library = ctypes.CDLL(str(candidate), use_errno=True)
            if not hasattr(library, "iifp_present_later"):
                continue
            library.iifp_last_error.restype = ctypes.c_char_p
            library.iifp_last_errno.restype = ctypes.c_int
            library.iifp_open.argtypes = [ctypes.c_char_p, ctypes.c_int, ctypes.c_int]
            library.iifp_mkdir.argtypes = [ctypes.c_char_p, ctypes.c_int]
            library.iifp_copy.argtypes = [ctypes.c_char_p, ctypes.c_char_p, ctypes.c_int]
            library.iifp_publish.argtypes = [ctypes.c_char_p, ctypes.c_char_p, ctypes.c_int]
            library.iifp_stage.argtypes = [ctypes.c_char_p]
            library.iifp_stage.restype = ctypes.c_void_p
            library.iifp_stage_path.argtypes = [ctypes.c_void_p]
            library.iifp_stage_path.restype = ctypes.c_char_p
            library.iifp_stage_publish.argtypes = [ctypes.c_void_p, ctypes.c_int]
            library.iifp_stage_discard.argtypes = [ctypes.c_void_p]
            library.iifp_present_later.argtypes = [ctypes.c_char_p]
            library.iifp_present_later.restype = None
            library.iifp_present.argtypes = [ctypes.c_char_p]
            library.iifp_presentation.argtypes = [ctypes.c_char_p]
            library.iifp_presentation.restype = ctypes.c_char_p
            library.iifp_presentation_wait.argtypes = [ctypes.c_int]
            library.iifp_presentation_cancel.argtypes = [ctypes.c_char_p]
            library.iifp_presentation_cancel.restype = None
            if hasattr(library, "iifp_cache_change_token"):
                library.iifp_cache_change_token.argtypes = [ctypes.c_char_p]
                library.iifp_cache_change_token.restype = ctypes.c_char_p
            if hasattr(library, "iifp_normalize_change_time"):
                library.iifp_normalize_change_time.argtypes = [ctypes.c_uint64, ctypes.c_uint64, ctypes.c_int64, ctypes.c_int64]
                library.iifp_normalize_change_time.restype = ctypes.c_char_p
            _library = library
            return library
    raise RuntimeError("iiFileProvider native library >= 0.7 is required; set IIFILEPROVIDER_NATIVE_LIBRARY")


def _path(path):
    value = os.fsencode(path)
    if b"\0" in value:
        raise ValueError("File paths must not contain NUL")
    return value


def _check(result):
    if result < 0:
        library = _native()
        raise OSError(library.iifp_last_errno() or errno.EIO, library.iifp_last_error().decode("utf-8", "replace"))


class _PresentationFileIO(io.FileIO):
    def __init__(self, descriptor, mode, path, library):
        self._presentation_path = _path(Path(path).absolute())
        self._presentation_library = library
        super().__init__(descriptor, mode, closefd=True)

    def close(self):
        completed = not self.closed and self.writable()
        super().close()
        if completed:
            self._presentation_library.iifp_present_later(self._presentation_path)


def presentation(path, *, prepare=False):
    """Verified native details and embedded preview, or None while missing/stale."""
    import json
    library = _native()
    if prepare:
        _check(library.iifp_present(_path(path)))
    document = library.iifp_presentation(_path(path))
    return json.loads(document) if document else None


def wait_for_presentations(timeout=15.0):
    return bool(_native().iifp_presentation_wait(max(0, int(timeout * 1000))))


def normalize_change_time(device, index, seconds, nanoseconds):
    """Normalize our own preview attribute writes over a pinned native stat."""
    library = _native()
    if not hasattr(library, "iifp_normalize_change_time"):
        raise RuntimeError("Native iiFileProvider >= 0.8.1 is required for change-time normalization")
    value = library.iifp_normalize_change_time(device, index, seconds, nanoseconds)
    if value is None:
        _check(-1)
    return value.decode("utf-8")


def cache_change_token(path):
    """Snapshot native change identity atomically with preview metadata writes."""
    library = _native()
    if not hasattr(library, "iifp_cache_change_token"):
        raise RuntimeError("Native iiFileProvider >= 0.8.2 is required for atomic change tokens")
    value = library.iifp_cache_change_token(_path(path))
    if value is None:
        _check(-1)
    return value.decode("utf-8")


def open(file, mode="r", buffering=-1, encoding=None, errors=None, newline=None,
         closefd=True, opener=None):
    """Python stream semantics with all pathname opens performed by native SDK."""
    if isinstance(file, int):
        return builtins.open(file, mode, buffering, encoding, errors, newline, closefd, opener)
    if (not isinstance(mode, str) or not mode or any(c not in "rwaxbt+" for c in mode)
            or sum(mode.count(c) for c in "rwax") != 1 or len(set(mode)) != len(mode)
            or ("b" in mode and "t" in mode)
            or ("b" in mode and (encoding is not None or errors is not None or newline is not None))):
        raise ValueError("Invalid file stream mode or binary encoding options")
    if opener is not None or not closefd:
        raise ValueError("Pathname streams require provider-owned opening")
    if not any(flag in mode for flag in "wax+"):
        return builtins.open(file, mode, buffering, encoding, errors, newline)
    flags = os.O_RDWR if "+" in mode else os.O_WRONLY
    if "w" in mode: flags |= os.O_CREAT | os.O_TRUNC
    if "a" in mode: flags |= os.O_CREAT | os.O_APPEND
    if "x" in mode: flags |= os.O_CREAT | os.O_EXCL
    flags |= getattr(os, "O_BINARY", 0) | getattr(os, "O_CLOEXEC", 0)
    descriptor = _native().iifp_open(_path(file), flags, 0o666)
    if descriptor < 0:
        code = ctypes.get_errno() or errno.EIO
        raise OSError(code, os.strerror(code), os.fspath(file))
    os.set_inheritable(descriptor, False)
    raw = None
    try:
        raw = _PresentationFileIO(descriptor, mode.replace("t", "").replace("b", "") + "b", file, _native())
        if buffering == 0:
            if "b" not in mode:
                raise ValueError("can't have unbuffered text I/O")
            return raw
        if buffering < -1:
            raise ValueError("invalid buffering size")
        size = io.DEFAULT_BUFFER_SIZE if buffering in (-1, 1) else buffering
        buffered = io.BufferedRandom(raw, size) if "+" in mode else io.BufferedWriter(raw, size)
        if "b" in mode:
            return buffered
        stream = io.TextIOWrapper(buffered, encoding=encoding, errors=errors, newline=newline,
                                  line_buffering=buffering == 1)
        stream.mode = mode
        return stream
    except BaseException:
        if raw is not None:
            raw.close()
        else:
            os.close(descriptor)
        raise


@contextlib.contextmanager
def staged_path(destination, *, overwrite=True):
    """A leased, suffix-preserving temporary path for PIL, FFmpeg or checkpoints.

    Publication occurs only after a successful encoder; failure retains the old
    destination. Exclusive publication also checks races after preflight.
    """
    library = _native()
    stage = library.iifp_stage(_path(destination))
    if not stage:
        _check(-1)
    try:
        yield Path(os.fsdecode(library.iifp_stage_path(stage)))
        _check(library.iifp_stage_publish(stage, int(overwrite)))
    finally:
        library.iifp_stage_discard(stage)


def write_bytes(path, data):
    with staged_path(path) as temporary:
        with open(temporary, "wb") as stream:
            return stream.write(data)


def write_text(path, data, encoding="utf-8", errors=None, newline=None):
    with staged_path(path) as temporary:
        with open(temporary, "w", encoding=encoding, errors=errors, newline=newline) as stream:
            return stream.write(data)


def mkdir(path, mode=0o777, parents=False, exist_ok=False):
    value = Path(path)
    if exist_ok and value.is_dir():
        return
    _check(_native().iifp_mkdir(_path(value), int(parents)))
    if mode != 0o777:
        os.chmod(value, mode)


def copyfile(source, destination, *, overwrite=True):
    _check(_native().iifp_copy(_path(source), _path(destination), int(overwrite)))
    return os.fspath(destination)


def copy2(source, destination, *, follow_symlinks=True):
    if not follow_symlinks:
        raise ValueError("Provider copies require a regular file")
    if Path(destination).is_dir():
        destination = Path(destination) / Path(source).name
    result = copyfile(source, destination)
    shutil.copystat(source, destination)
    return result


def publish(source, destination, *, overwrite=True):
    _check(_native().iifp_publish(_path(source), _path(destination), int(overwrite)))


def replace(source, destination):
    publish(source, destination, overwrite=True)


def rename(source, destination):
    replace(source, destination)
    return Path(destination)


def link(source, destination):
    publish(source, destination, overwrite=False)


def copytree(source, destination, **kwargs):
    kwargs["copy_function"] = copy2
    return shutil.copytree(source, destination, **kwargs)


def move(source, destination, **kwargs):
    return shutil.move(source, destination, copy_function=copy2, **kwargs)


def sqlite_connect(path, *args, **kwargs):
    import sqlite3
    if os.fspath(path) != ":memory:" and not kwargs.get("uri", False) and not Path(path).exists():
        with open(path, "ab"):
            pass
    return sqlite3.connect(path, *args, **kwargs)


def encode_at(index, encoder, *args, **kwargs):
    arguments = list(args)
    with staged_path(arguments[index]) as temporary:
        arguments[index] = str(temporary)
        return encoder(*arguments, **kwargs)


def save_image(image, destination, *args, **kwargs):
    with staged_path(destination) as temporary:
        return image.save(temporary, *args, **kwargs)


def encode(destination, encoder, *args, **kwargs):
    """Invoke a path-only codec with a provider-owned output path."""
    with staged_path(destination) as temporary:
        return encoder(str(temporary), *args, **kwargs)


def mkstemp(suffix="", prefix="tmp", dir=None, text=False):
    parent = Path(dir if dir is not None else _tempfile.gettempdir())
    for _ in range(128):
        name = parent / (prefix + uuid.uuid4().hex + suffix)
        descriptor = _native().iifp_open(_path(name), os.O_RDWR | os.O_CREAT | os.O_EXCL
            | getattr(os, "O_BINARY", 0) | getattr(os, "O_CLOEXEC", 0) | getattr(os, "O_NOINHERIT", 0), 0o600)
        if descriptor >= 0:
            os.set_inheritable(descriptor, False)
            return descriptor, str(name)
        code = ctypes.get_errno()
        if code != errno.EEXIST:
            raise OSError(code, os.strerror(code), str(name))
    raise FileExistsError("Cannot reserve a temporary file")


def mkdtemp(suffix="", prefix="tmp", dir=None):
    parent = Path(dir if dir is not None else _tempfile.gettempdir())
    for _ in range(128):
        name = parent / (prefix + uuid.uuid4().hex + suffix)
        if name.exists():
            continue
        try:
            mkdir(name, mode=0o700)
            return str(name)
        except FileExistsError:
            continue
    raise FileExistsError("Cannot reserve a temporary directory")


class TemporaryDirectory:
    def __init__(self, suffix="", prefix="tmp", dir=None, ignore_cleanup_errors=False):
        self.name = mkdtemp(suffix, prefix, dir)
        self.ignore_cleanup_errors = ignore_cleanup_errors
        self._cleaned = False
    def __enter__(self):
        return self.name
    def cleanup(self):
        _native().iifp_presentation_cancel(_path(self.name))
        if self._cleaned:
            return
        try:
            shutil.rmtree(self.name, ignore_errors=self.ignore_cleanup_errors)
        except FileNotFoundError:
            pass
        self._cleaned = True
    def __exit__(self, *_):
        self.cleanup()


def is_control_path(path):
    name = Path(path).name.lower()
    return (name in {".iisacc-file-provider", ".iisacc-temporary.lock"}
            or name.startswith(".iifile-stage-") or name.endswith((".iisacc-preview", ".iisacc.json")))


def iterdir(path):
    return (entry for entry in Path(path).iterdir() if not is_control_path(entry))


def rglob(path, pattern):
    root = Path(path)
    return (entry for entry in root.rglob(pattern)
            if not any(is_control_path(part) for part in entry.relative_to(root).parts))


@contextlib.contextmanager
def NamedTemporaryFile(mode="w+b", buffering=-1, encoding=None, newline=None,
                       suffix="", prefix="tmp", dir=None, delete=True, errors=None):
    descriptor, name = mkstemp(suffix, prefix, dir)
    try:
        with os.fdopen(descriptor, mode, buffering, encoding, errors, newline) as stream:
            # Codec callers require a pathname rather than the descriptor name.
            class NamedStream:
                def __getattr__(self, key): return getattr(stream, key)
                @property
                def name(self): return name
            yield NamedStream()
    finally:
        if delete:
            Path(name).unlink(missing_ok=True)


_objects_library = None
_objects_library_lock = threading.Lock()


def _objects_native():
    """Load the native Objects component; never substitute a Python store."""
    global _objects_library
    with _objects_library_lock:
        if _objects_library is not None:
            return _objects_library
        name = "iiFileProviderObjects.dll" if os.name == "nt" else (
            "libiiFileProviderObjects.dylib" if sys.platform == "darwin" else "libiiFileProviderObjects.so")
        selected = os.environ.get("IIFILEPROVIDER_OBJECTS_LIBRARY")
        candidates = [Path(selected)] if selected else []
        if not selected:
            for parent in Path(__file__).resolve().parents:
                candidates.extend((parent / "lib" / name, parent / "bin" / name, parent / name))
                if sys.platform == "darwin":
                    candidates.extend(sorted((parent / "lib").glob("libiiFileProviderObjects*.dylib")))
                elif os.name != "nt":
                    candidates.extend(sorted((parent / "lib").glob("libiiFileProviderObjects.so.*")))
            prefix = Path.home() / ".local" / "SDK" / "iiFileProvider"
            candidates.extend((prefix / "lib" / name, prefix / "bin" / name))
        for candidate in candidates:
            if not candidate.is_file():
                continue
            try:
                library = ctypes.CDLL(str(candidate))
                version = library.iifp_objects_api_version
                version.restype = ctypes.c_int
                if version() != 1:
                    continue
                library.iifp_objects_open.argtypes = [ctypes.c_char_p, ctypes.c_char_p, ctypes.c_int]
                library.iifp_objects_open.restype = ctypes.c_void_p
                library.iifp_objects_call.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
                library.iifp_objects_call.restype = ctypes.c_void_p
                library.iifp_objects_close.argtypes = [ctypes.c_void_p]
                library.iifp_objects_close.restype = None
                library.iifp_objects_free.argtypes = [ctypes.c_void_p]
                library.iifp_objects_free.restype = None
                library.iifp_objects_last_error.argtypes = []
                library.iifp_objects_last_error.restype = ctypes.c_char_p
                if hasattr(library, "iifp_objects_project_legacy_metadata"):
                    library.iifp_objects_project_legacy_metadata.argtypes = [ctypes.c_char_p] * 4
                    library.iifp_objects_project_legacy_metadata.restype = ctypes.c_void_p
                snapshot_symbols = ("iifp_objects_snapshot", "iifp_objects_snapshot_directory",
                                    "iifp_objects_snapshot_bytes", "iifp_objects_snapshot_close")
                if all(hasattr(library, symbol) for symbol in snapshot_symbols):
                    library.iifp_objects_snapshot.argtypes = [ctypes.c_void_p, ctypes.c_char_p,
                                                              ctypes.c_uint64, ctypes.c_uint64]
                    library.iifp_objects_snapshot.restype = ctypes.c_void_p
                    library.iifp_objects_snapshot_directory.argtypes = [ctypes.c_void_p]
                    library.iifp_objects_snapshot_directory.restype = ctypes.c_char_p
                    library.iifp_objects_snapshot_bytes.argtypes = [ctypes.c_void_p]
                    library.iifp_objects_snapshot_bytes.restype = ctypes.c_uint64
                    library.iifp_objects_snapshot_close.argtypes = [ctypes.c_void_p]
                    library.iifp_objects_snapshot_close.restype = None
                    if hasattr(library, "iifp_objects_logical_snapshot"):
                        library.iifp_objects_logical_snapshot.argtypes = [ctypes.c_void_p, ctypes.c_char_p,
                                                                          ctypes.c_uint64, ctypes.c_uint64]
                        library.iifp_objects_logical_snapshot.restype = ctypes.c_void_p
                _objects_library = library
                return library
            except (OSError, AttributeError):
                if selected:
                    raise RuntimeError("The selected iiFileProvider Objects library cannot be loaded") from None
        raise RuntimeError("iiFileProvider Objects API 1 is required; set IIFILEPROVIDER_OBJECTS_LIBRARY")


def _object_error(library):
    """Copy the native thread-local error before another FFI call can replace it."""
    value = library.iifp_objects_last_error()
    return value.decode("utf-8", "replace") if value else "Native object-store operation failed"


def _object_path(value):
    """Pass an absolute UTF-8 path to the native owner's confinement checks."""
    value = os.fspath(value)
    if not isinstance(value, str) or not value or "\0" in value:
        raise ValueError("object filesystem paths must be nonempty text without NUL")
    return str(Path(value).absolute())


def _raw_envelope(original_name, media_type, annotations):
    """Supply explicit RAW metadata with the native SDK's empty defaults."""
    if not isinstance(original_name, str) or not isinstance(media_type, str):
        raise TypeError("original_name and media_type must be strings")
    if annotations is not None and not isinstance(annotations, dict):
        raise TypeError("annotations must be a mapping")
    values = {"title": "", "description": "", "keywords": [], "rating": 0,
              "color": 0, "collections": [], "fields": {}}
    if annotations:
        if set(annotations) - set(values):
            raise ValueError("unknown RAW annotation field")
        values.update(annotations)
    return {"schemaVersion": 1, "originalName": original_name, "mediaType": media_type, "metadata": values}


class ObjectSnapshot:
    """Own one temporary consistent object package; close its readers first."""

    def __init__(self, library, handle):
        """Keep the native handle and its library alive until explicit close."""
        self._library = library
        self._handle = handle
        self._lock = threading.RLock()

    def __enter__(self):
        """Retain the temporary package for a with block."""
        with self._lock:
            if not self._handle:
                raise RuntimeError("ObjectSnapshot is closed")
            return self

    def __exit__(self, *_):
        """Release only the snapshot-owned temporary files."""
        self.close()

    def __del__(self):
        """Best-effort cleanup when an explicit close is omitted."""
        try:
            if hasattr(self, "_lock"):
                self.close()
        except Exception:
            pass

    def close(self):
        """Release the snapshot after all readers of its directory have closed."""
        with self._lock:
            handle = self._handle
            if handle:
                self._handle = None
                self._library.iifp_objects_snapshot_close(handle)

    @property
    def directory(self):
        """Return the borrowed package directory while this handle is alive."""
        with self._lock:
            if not self._handle:
                raise RuntimeError("ObjectSnapshot is closed")
            value = self._library.iifp_objects_snapshot_directory(self._handle)
            if not value:
                raise RuntimeError(_object_error(self._library))
            return Path(value.decode("utf-8"))

    @property
    def database_bytes(self):
        """Return the captured database size in bytes."""
        with self._lock:
            if not self._handle:
                raise RuntimeError("ObjectSnapshot is closed")
            value = self._library.iifp_objects_snapshot_bytes(self._handle)
            if not value:
                raise RuntimeError(_object_error(self._library))
            return value


class LegacyMetadataArchive:
    """Project a quiescent native ObjectStore into a metadata-only archive."""

    @staticmethod
    def create(source_database, destination_database, container, source_label):
        """Create a new verified archive; callers stop legacy writers first."""
        if (not isinstance(container, str) or not container or "\0" in container or
                not isinstance(source_label, str) or not source_label or "\0" in source_label):
            raise ValueError("container and source_label must be nonempty strings")
        library = _objects_native()
        if not hasattr(library, "iifp_objects_project_legacy_metadata"):
            raise RuntimeError("The selected Objects library does not support legacy metadata projection")
        result = library.iifp_objects_project_legacy_metadata(
            _object_path(source_database).encode("utf-8"), _object_path(destination_database).encode("utf-8"),
            container.encode("utf-8"), source_label.encode("utf-8"))
        if not result:
            raise RuntimeError(_object_error(library))
        try:
            return json.loads(ctypes.string_at(result).decode("utf-8"))
        finally:
            library.iifp_objects_free(result)


class ObjectStore:
    """Native object-store session and guarded path-occupant replacement API.

    This layer does not coordinate Society's separate classification catalog or
    authorize an agent action. Use an application policy engine for that work.
    """

    def __init__(self, directory, container, *, mode="read_only"):
        """Open an existing reader/writer or explicitly create a native package."""
        modes = {"read_only": 0, "read_write": 1, "create": 2}
        if mode not in modes:
            raise ValueError("mode must be read_only, read_write or create")
        if not isinstance(container, str) or not container:
            raise ValueError("container must be a nonempty string")
        self._lock = threading.RLock()
        self._library = _objects_native()
        self._handle = self._library.iifp_objects_open(_object_path(directory).encode("utf-8"),
                                                       container.encode("utf-8"), modes[mode])
        if not self._handle:
            raise RuntimeError(_object_error(self._library))

    def __enter__(self):
        """Retain the open native handle for a with block."""
        with self._lock:
            if not self._handle:
                raise RuntimeError("ObjectStore is closed")
            return self

    def __exit__(self, *_):
        """Release the handle without suppressing the caller's exception."""
        self.close()

    def __del__(self):
        """Best-effort release for callers that omit explicit close."""
        try:
            if hasattr(self, "_lock"):
                self.close()
        except Exception:
            pass

    def close(self):
        """Close this handle after any in-flight Python call has finished."""
        with self._lock:
            handle = getattr(self, "_handle", None)
            if handle:
                self._handle = None
                self._library.iifp_objects_close(handle)

    def _call(self, operation, **arguments):
        """Send a bounded versioned request and free the native JSON result."""
        payload = json.dumps({"schemaVersion": 1, "operation": operation, "arguments": arguments},
                             ensure_ascii=False, separators=(",", ":"), allow_nan=False).encode("utf-8")
        with self._lock:
            if not self._handle:
                raise RuntimeError("ObjectStore is closed")
            result = self._library.iifp_objects_call(self._handle, payload)
            if not result:
                raise RuntimeError(_object_error(self._library))
            try:
                return json.loads(ctypes.string_at(result).decode("utf-8"))
            finally:
                self._library.iifp_objects_free(result)

    def begin_session(self, *, origin, subject, display_name, device, description, context=None, profile=None):
        """Begin an auditable work session; the actor is not an authorship claim."""
        arguments = {"origin": origin, "subject": subject, "displayName": display_name,
                     "device": device, "description": description}
        if context is not None:
            arguments["context"] = context
        if profile is not None:
            arguments["profile"] = profile
        return self._call("beginSession", **arguments)

    def end_session(self, session_key):
        """Close a known work session without deleting its recorded history."""
        return self._call("endSession", session=session_key)

    def inspect_source(self, source):
        """Read a native source identity and size to pin a later replacement."""
        return self._call("inspectSource", source=_object_path(source))

    def snapshot(self, staging_directory, *, maximum_bytes, timeout_ms):
        """Capture one bounded committed view; the caller owns its lifetime.

        This makes a temporary local package; it does not authenticate,
        transfer, merge, or validate individual historical payloads.
        """
        return self._capture_snapshot(staging_directory, maximum_bytes, timeout_ms, logical=False)

    def logical_snapshot(self, staging_directory, *, maximum_bytes, timeout_ms):
        """Rebuild a committed view without deleted SQLite free-page bytes.

        Retained histories and other live database records remain. A changed
        or unverifiable extension table or referenced provider row identity
        raises RuntimeError. The result is not an authenticated transfer or a
        merge into another device.
        """
        return self._capture_snapshot(staging_directory, maximum_bytes, timeout_ms, logical=True)

    def _capture_snapshot(self, staging_directory, maximum_bytes, timeout_ms, *, logical):
        """Share bounds, native handle ownership and failure handling."""
        if isinstance(maximum_bytes, bool) or not isinstance(maximum_bytes, int) or not 0 < maximum_bytes < 2**64:
            raise ValueError("maximum_bytes must be a positive unsigned 64-bit integer")
        if isinstance(timeout_ms, bool) or not isinstance(timeout_ms, int) or not 0 < timeout_ms < 2**63:
            raise ValueError("timeout_ms must be a positive signed 64-bit integer")
        with self._lock:
            if not self._handle:
                raise RuntimeError("ObjectStore is closed")
            if not all(hasattr(self._library, name) for name in ("iifp_objects_snapshot", "iifp_objects_snapshot_directory",
                                                                "iifp_objects_snapshot_bytes", "iifp_objects_snapshot_close")):
                raise RuntimeError("The loaded iiFileProvider Objects library lacks snapshot support")
            if logical and not hasattr(self._library, "iifp_objects_logical_snapshot"):
                raise RuntimeError("The loaded iiFileProvider Objects library lacks logical snapshot support")
            capture = self._library.iifp_objects_logical_snapshot if logical else self._library.iifp_objects_snapshot
            handle = capture(self._handle, _object_path(staging_directory).encode("utf-8"), maximum_bytes, timeout_ms)
            if not handle:
                raise RuntimeError(_object_error(self._library))
            try:
                return ObjectSnapshot(self._library, handle)
            except BaseException:
                self._library.iifp_objects_snapshot_close(handle)
                raise

    def lookup_path(self, logical_path):
        """Return the current object record, or None when no live occupant exists."""
        return self._call("lookupPath", path=logical_path)

    def import_document(self, source, logical_path, session_key, *, original_name,
                        media_type="application/octet-stream", annotations=None, authorship=None):
        """Capture one source and its independent immutable original."""
        arguments = {"source": _object_path(source), "path": logical_path, "session": session_key,
                     "raw": _raw_envelope(original_name, media_type, annotations)}
        if authorship is not None:
            arguments["authorship"] = authorship
        return self._call("importDocument", **arguments)

    def erase(self, key, version, session_key):
        """Mark one guarded live object deleted while retaining its history."""
        if isinstance(version, bool) or not isinstance(version, int) or version <= 0:
            raise ValueError("version must be a positive integer")
        return self._call("erase", key=key, version=version, session=session_key)

    def purge_document(self, key, version):
        """Permanently purge a guarded tombstone and its unshared stored data."""
        if isinstance(version, bool) or not isinstance(version, int) or version <= 0:
            raise ValueError("version must be a positive integer")
        return self._call("purgeDocument", key=key, version=version)["purged"]

    def replace_document(self, source, logical_path, expected_previous, source_identity, session_key, *,
                         original_name, media_type="application/octet-stream", annotations=None, authorship=None):
        """Replace a guarded path occupant with a distinct native object atomically."""
        arguments = {"source": _object_path(source), "path": logical_path, "guard": expected_previous,
                     "sourceIdentity": source_identity, "session": session_key,
                     "raw": _raw_envelope(original_name, media_type, annotations)}
        if authorship is not None:
            arguments["authorship"] = authorship
        return self._call("replaceDocument", **arguments)

    def replacements(self, *, after=0, limit=64):
        """Read one verified page of explicit path-occupant events."""
        if isinstance(after, bool) or not isinstance(after, int) or after < 0:
            raise ValueError("after must be a nonnegative integer")
        if isinstance(limit, bool) or not isinstance(limit, int) or not 1 <= limit <= 256:
            raise ValueError("limit must be from 1 to 256")
        return self._call("replacements", after=after, limit=limit)

    def replacement_for(self, key):
        """Find a verified path-occupant event by its new object ID, if any."""
        return self._call("replacementFor", key=key)

    def validate_replacement(self, sequence, *, payload=False):
        """Validate event linkage and optionally both preserved payloads."""
        if isinstance(sequence, bool) or not isinstance(sequence, int) or sequence < 0 or not isinstance(payload, bool):
            raise ValueError("sequence must be nonnegative and payload must be boolean")
        return self._call("validateReplacement", sequence=sequence, payload=payload)["valid"]

    def extract(self, key, version, destination):
        """Validate and extract one historical version to a new destination."""
        return self._call("extract", key=key, version=version, destination=_object_path(destination))

_directory_metadata_library = None
_directory_metadata_library_lock = threading.Lock()


def _directory_metadata_native():
    """Load the native path-only metadata owner without a Python storage fallback."""
    global _directory_metadata_library
    with _directory_metadata_library_lock:
        if _directory_metadata_library is not None:
            return _directory_metadata_library
        name = "iiFileProviderCatalog.dll" if os.name == "nt" else (
            "libiiFileProviderCatalog.dylib" if sys.platform == "darwin" else "libiiFileProviderCatalog.so")
        selected = os.environ.get("IIFILEPROVIDER_CATALOG_LIBRARY")
        candidates = [Path(selected)] if selected else []
        if not selected:
            for parent in Path(__file__).resolve().parents:
                candidates.extend((parent / "lib" / name, parent / "bin" / name, parent / name))
            prefix = Path.home() / ".local" / "SDK" / "iiFileProvider"
            candidates.extend((prefix / "lib" / name, prefix / "bin" / name))
        for candidate in candidates:
            if not candidate.is_file():
                continue
            try:
                # Windows does not search PATH for ctypes dependencies. A
                # separately selected native build may be in another folder.
                if os.name == "nt" and os.environ.get("IIFILEPROVIDER_NATIVE_LIBRARY"):
                    _native()
                library = ctypes.CDLL(str(candidate))
                library.iifp_directory_metadata_api_version.restype = ctypes.c_int
                if library.iifp_directory_metadata_api_version() != 1:
                    continue
                library.iifp_directory_metadata_open.argtypes = [ctypes.c_char_p, ctypes.c_int]
                library.iifp_directory_metadata_open.restype = ctypes.c_void_p
                library.iifp_directory_metadata_close.argtypes = [ctypes.c_void_p]
                library.iifp_directory_metadata_close.restype = None
                library.iifp_directory_metadata_call.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
                library.iifp_directory_metadata_call.restype = ctypes.c_void_p
                library.iifp_directory_metadata_free.argtypes = [ctypes.c_void_p]
                library.iifp_directory_metadata_free.restype = None
                library.iifp_directory_metadata_last_error.restype = ctypes.c_char_p
                _directory_metadata_library = library
                return library
            except (OSError, AttributeError):
                if selected:
                    raise RuntimeError("The selected directory metadata library cannot be loaded") from None
        raise RuntimeError("iiFileProvider directory metadata API 1 is required; set IIFILEPROVIDER_CATALOG_LIBRARY")


class DirectoryMetadataIndex:
    """Native path-only index for JSON metadata held beside resident files."""

    def __init__(self, root, *, mode="read_only"):
        """Open an existing index, or explicitly create a new index at root."""
        modes = {"read_only": 0, "read_write": 1, "create": 2}
        if mode not in modes:
            raise ValueError("mode must be read_only, read_write or create")
        self._lock = threading.RLock()
        self._library = _directory_metadata_native()
        self._handle = self._library.iifp_directory_metadata_open(_object_path(root).encode("utf-8"), modes[mode])
        if not self._handle:
            raise RuntimeError(self._error())

    def _error(self):
        """Copy the calling thread's native error before another call clears it."""
        value = self._library.iifp_directory_metadata_last_error()
        return value.decode("utf-8", "replace") if value else "Native metadata operation failed"

    def __enter__(self):
        """Retain the native index throughout a context-manager block."""
        with self._lock:
            if not self._handle:
                raise RuntimeError("DirectoryMetadataIndex is closed")
            return self

    def __exit__(self, *_):
        """Close the native owner without suppressing the caller's exception."""
        self.close()

    def __del__(self):
        """Best-effort cleanup for an owner that was not explicitly closed."""
        try:
            if hasattr(self, "_lock"):
                self.close()
        except Exception:
            pass

    def close(self):
        """Release the native handle after its current Python operation ends."""
        with self._lock:
            handle = getattr(self, "_handle", None)
            if handle:
                self._handle = None
                self._library.iifp_directory_metadata_close(handle)

    def _call(self, operation, **arguments):
        """Send one versioned request and free its independently owned result."""
        request = json.dumps({"schemaVersion": 1, "operation": operation, **arguments},
                             ensure_ascii=False, separators=(",", ":"), allow_nan=False).encode("utf-8")
        with self._lock:
            if not self._handle:
                raise RuntimeError("DirectoryMetadataIndex is closed")
            result = self._library.iifp_directory_metadata_call(self._handle, request)
            if not result:
                raise RuntimeError(self._error())
            try:
                return json.loads(ctypes.string_at(result).decode("utf-8"))
            finally:
                self._library.iifp_directory_metadata_free(result)

    def put(self, asset, document, *, expected=None):
        """Create or compare-and-replace one local metadata JSON document."""
        if not isinstance(asset, str) or not isinstance(document, str):
            raise TypeError("asset and document must be strings")
        arguments = {"asset": asset, "document": document}
        if expected is not None:
            if not isinstance(expected, str):
                raise TypeError("expected must be a string")
            arguments["expected"] = expected
        self._call("put", **arguments)

    def read(self, asset):
        """Return the exact indexed JSON text, or None when no path is indexed."""
        return self._call("read", asset=asset)["document"]

    def contains(self, asset):
        """Check only whether an asset's metadata address is indexed."""
        return self._call("contains", asset=asset)["indexed"]

    def paths(self):
        """List root-relative metadata document addresses in deterministic order."""
        return self._call("paths")["paths"]

    def paths_page(self, after="", limit=256):
        """Read one bounded page; restart after a directory or index event."""
        return self._call("pathsPage", after=after, limit=limit)

    def history(self, asset, *, after=0, limit=256):
        """Return committed metadata documents without storing native file bytes."""
        return self._call("history", asset=asset, after=after, limit=limit)["revisions"]

    def reconcile_missing(self, roots):
        """Reconcile absent indexed assets within explicitly authorized roots.

        The caller must own those roots and coordinate any replicated storage.
        Redirects, unavailable scans, active edits and ambiguous moves fail.
        """
        return self._call("reconcileMissing", roots=list(roots))

    def inspect_asset(self, asset):
        """Inspect the selected file's native identity without reading its content."""
        return self._call("inspectAsset", asset=asset)

    def inspect_replacement(self, asset, expected):
        """Inspect a caller-published replacement without accepting ownership."""
        return self._call("inspectReplacement", asset=asset, expected=expected)

    def rebind_replacement(self, asset, expected, candidate):
        """Rebind an explicitly replaced file guarded by its observed state."""
        return self._call("rebindReplacement", asset=asset, expected=expected, candidate=candidate)["document"]

    def observe_asset(self, asset):
        """Register one requested file using an identity-bound adjacent document."""
        return self._call("observeAsset", asset=asset)["document"]

    def accept_replica_binding(self, asset, proof):
        """Bind verified replica bytes; the caller must authenticate their authority.

        This read-only registration does not authenticate a host, accept pending
        changes, or rewrite the shared metadata document. The caller must first
        verify the account, host, committed revisions, and absence of local edits.
        """
        return self._call("acceptReplicaBinding", asset=asset, proof=proof)["bound"]

    def replica_edit(self, action, *, asset="", document="", expected="", cursor="", limit=128):
        """Stage, inspect, page, or acknowledge unconfirmed replica edits.

        A found draft remains recoverable when its base changes. Applicable
        only certifies the local evidence; callers authenticate and coordinate
        with the host before presenting an edit as committed.
        """
        if action not in ("stage", "inspect", "page", "acknowledge"):
            raise ValueError("action must be stage, inspect, page or acknowledge")
        if not all(isinstance(value, str) for value in (asset, document, expected, cursor)):
            raise TypeError("asset, document, expected and cursor must be strings")
        if isinstance(limit, bool) or not isinstance(limit, int):
            raise TypeError("limit must be an integer")
        return self._call("replicaEdit", action=action, asset=asset, document=document,
                          expected=expected, cursor=cursor, limit=limit)

    def advance_replica_binding(self, asset, previous, previous_document, accepted):
        """Bind a host-confirmed document to the same verified local original.

        The caller authenticates both proofs and their host journal relationship.
        Existing pending edits remain preserved for explicit reconciliation.
        """
        if not isinstance(asset, str) or not isinstance(previous_document, str):
            raise TypeError("asset and previous_document must be strings")
        return self._call("advanceReplicaBinding", asset=asset, previous=previous,
                          previousDocument=previous_document, accepted=accepted)["bound"]

    def replica_rebind(self, action, *, asset, operation, document="", accepted=None):
        """Retain and install a host-confirmed successor to an existing binding.

        The caller authenticates the host, its journal, and the accepted proof.
        Pending transitions block ordinary reads and preserve both documents;
        bind rehashes the original while retaining the barrier; finalize
        releases it only if the verified state remains unchanged. Complete
        combines both steps for callers without a separate operation lock.
        """
        if action not in ("prepare", "inspect", "publish", "bind", "finalize", "complete", "abort"):
            raise ValueError("invalid replica rebind action")
        if not all(isinstance(value, str) for value in (asset, operation, document)):
            raise TypeError("replica rebind identifiers and document must be strings")
        if accepted is not None and not isinstance(accepted, dict):
            raise TypeError("accepted must be a host journal proof")
        return self._call("replicaRebind", action=action, asset=asset, rebindOperation=operation,
                          document=document, accepted=accepted)

    def host_metadata_edit(self, action, *, asset, operation, context, expected="", document="", original=None, receipt=""):
        """Manage one recoverable host proposal under caller-verified authority.

        The caller authenticates the account and host journal, gates independent
        file scanners, and supplies a durable receipt before completion. An
        interrupted or conflicting operation retains its prior and new bytes.
        """
        if action not in ("prepare", "inspect", "publish", "complete", "abort"):
            raise ValueError("invalid host metadata edit action")
        if not all(isinstance(value, str) for value in (asset, operation, context, expected, document, receipt)):
            raise TypeError("host metadata edit identifiers and documents must be strings")
        if original is not None and not isinstance(original, dict):
            raise TypeError("original must be an asset observation")
        return self._call("hostMetadataEdit", action=action, asset=asset, editOperation=operation,
                          context=context, expected=expected, document=document, original=original, receipt=receipt)

    def validate_host_metadata_edit(self, asset, expected, document):
        """Validate an owner-preserving candidate without authenticating or publishing it."""
        if not all(isinstance(value, str) for value in (asset, expected, document)):
            raise TypeError("asset and documents must be strings")
        return self._call("validateHostMetadataEdit", asset=asset, expected=expected, document=document)["valid"]

    def host_metadata_edit_pending(self, asset):
        """Report an active host intent, including conflicts and interruptions."""
        if not isinstance(asset, str):
            raise TypeError("asset must be a string")
        return self._call("hostMetadataEditPending", asset=asset)["pending"]

    @staticmethod
    def host_metadata_edits_pending_at(root):
        """Inspect all host intents without opening or creating a metadata index."""
        library = _directory_metadata_native()
        try:
            pending = library.iifp_directory_metadata_host_pending
        except AttributeError:
            raise RuntimeError("The metadata library does not support host intent inspection") from None
        pending.argtypes = [ctypes.c_char_p]
        pending.restype = ctypes.c_int
        result = pending(_object_path(root).encode("utf-8"))
        if result < 0:
            message = library.iifp_directory_metadata_last_error()
            raise RuntimeError(message.decode("utf-8", "replace") if message else "Native metadata inspection failed")
        return bool(result)

    @staticmethod
    def replica_binding_present_at(root, asset):
        """Inspect an exact local record address without authenticating its contents."""
        if not isinstance(asset, str):
            raise TypeError("asset must be a string")
        library = _directory_metadata_native()
        try:
            present = library.iifp_directory_metadata_replica_binding_present
        except AttributeError:
            raise RuntimeError("The metadata library does not support replica record inspection") from None
        present.argtypes = [ctypes.c_char_p, ctypes.c_char_p]
        present.restype = ctypes.c_int
        result = present(_object_path(root).encode("utf-8"), asset.encode("utf-8"))
        if result < 0:
            message = library.iifp_directory_metadata_last_error()
            raise RuntimeError(message.decode("utf-8", "replace") if message else "Native replica inspection failed")
        return bool(result)

    def index_asset(self, asset):
        """Stream a file's SHA-256 into its adjacent metadata without copying it."""
        return self._call("indexAsset", asset=asset)["document"]

    def current_hash(self, asset):
        """Return a still-current stored SHA-256, or None when it needs updating."""
        return self._call("currentHash", asset=asset)["sha256"]

    def relocate_asset(self, asset, destination, expected):
        """Rebind a verified native move without transferring file contents."""
        return self._call("relocateAsset", asset=asset, destination=destination, expected=expected)["document"]

    def read_asset(self, asset, *, offset=0, maximum_bytes=256 * 1024, expected=""):
        """Read a guarded byte range from the current resident file on demand."""
        result = self._call("readAsset", asset=asset, offset=offset,
                            maximumBytes=maximum_bytes, expected=expected)
        result["bytes"] = bytes.fromhex(result.pop("bytesHex"))
        return result

    def erase(self, asset, expected):
        """Remove matching metadata and its index entry while preserving the file."""
        return self._call("erase", asset=asset, expected=expected)["removed"]

    def prepare_erasure(self, asset, expected):
        """Detach a document while preserving history for native-operation rollback."""
        return self._call("prepareErasure", asset=asset, expected=expected)["removed"]

    def finalize_erasures(self, entries):
        """Atomically remove retained histories after verified native deletion."""
        return self._call("finalizeErasures", entries=list(entries))["finalized"]

# Explicit-library workflow APIs; importing them does not discover or open files.
from .document_workflows import (
    AtomicOutputCommit, LinkedAssetFileProbe, NamedExportDestination,
    NamedSaveDestination, PresetFileStore, ScopedDocumentAccessLease,
    StreamedFilePublication,
)
