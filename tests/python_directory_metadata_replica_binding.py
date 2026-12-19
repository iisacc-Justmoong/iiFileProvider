"""Exercise replica-owner validation through the public Python boundary."""
from pathlib import Path
import hashlib
import os
import subprocess
import sys
import tempfile

from ii_file_provider import DirectoryMetadataIndex, presentation

_native_library = os.environ.get("IIFILEPROVIDER_NATIVE_LIBRARY")
_native_dll_directory = (os.add_dll_directory(str(Path(_native_library).parent))
                         if os.name == "nt" and _native_library else None)


def rejected(action):
    """Require a conflict or invalid proof to remain visible to the caller."""
    try:
        action()
    except RuntimeError:
        return
    raise AssertionError("operation unexpectedly succeeded")


def main():
    base = Path(os.environ["IIFILEPROVIDER_TEST_DIRECTORY"])
    with tempfile.TemporaryDirectory(dir=base) as workspace:
        host, client = Path(workspace) / "host", Path(workspace) / "client"
        for root in (host, client):
            (root / "Files").mkdir(parents=True)
            (root / "Files" / "report.txt").write_bytes(b"classified bytes")
        asset = "Files/report.txt"
        with DirectoryMetadataIndex(host, mode="create") as source:
            document = source.observe_asset(asset)
        companion = client / "Files" / "report.txt.iisacc.json"
        companion.write_text(document, encoding="utf-8")
        proof = {"accountScope": "a" * 64, "hostPeer": "host-peer", "container": "container-id",
                 "authority": "authority-id", "assetRevision": "1" * 64, "documentRevision": "2" * 64,
                 "assetHash": hashlib.sha256(b"classified bytes").hexdigest(),
                 "documentHash": hashlib.sha256(document.encode("utf-8")).hexdigest(),
                 "assetSize": len(b"classified bytes"), "documentSize": len(document.encode("utf-8"))}
        with DirectoryMetadataIndex(client, mode="create") as receiver:
            rejected(lambda: receiver.read(asset))
            rejected(lambda: receiver.accept_replica_binding(asset, {**proof, "documentHash": "0" * 64}))
            assert receiver.accept_replica_binding(asset, proof)
            assert receiver.read(asset) == document
            assert receiver.current_hash(asset) == proof["assetHash"]
            presentation(client / asset, prepare=True)
            assert receiver.read(asset) == document
            # A new process has no in-memory preview-normalization history.
            # It must still recognize the same original and exact document.
            code = ("from pathlib import Path\nimport sys\nfrom ii_file_provider import DirectoryMetadataIndex\n"
                    "with DirectoryMetadataIndex(Path(sys.argv[1])) as index:\n"
                    "    assert index.read('Files/report.txt') == sys.stdin.read()\n"
                    "    assert index.current_hash('Files/report.txt') == sys.argv[2]\n")
            child = subprocess.run([sys.executable, "-B", "-c", code, str(client), proof["assetHash"]], input=document,
                                   text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=False)
            assert child.returncode == 0, child.stderr
            rejected(lambda: receiver.put(asset, document + " ", expected=document))
            rejected(lambda: receiver.erase(asset, document))
            assert companion.read_text(encoding="utf-8") == document
            (client / "Files" / "report.txt").rename(client / "Files" / "retained.txt")
            (client / "Files" / "report.txt").write_bytes(b"replacement")
            rejected(lambda: receiver.read(asset))
            assert (client / "Files" / "retained.txt").read_bytes() == b"classified bytes"


if __name__ == "__main__":
    main()
