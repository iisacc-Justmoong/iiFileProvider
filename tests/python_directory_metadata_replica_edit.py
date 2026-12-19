"""Verify staged replica edits through the public Python and C boundaries."""
from pathlib import Path
import hashlib
import json
import os
import tempfile

from ii_file_provider import DirectoryMetadataIndex


def rejected(action):
    try:
        action()
    except RuntimeError:
        return
    raise AssertionError("operation unexpectedly succeeded")


def main():
    with tempfile.TemporaryDirectory(dir=Path(os.environ["IIFILEPROVIDER_TEST_DIRECTORY"])) as workspace:
        host, client = Path(workspace) / "host", Path(workspace) / "client"
        payload = b"authenticated original"
        for root in (host, client):
            (root / "Files").mkdir(parents=True)
            (root / "Files" / "report.txt").write_bytes(payload)
        asset = "Files/report.txt"
        with DirectoryMetadataIndex(host, mode="create") as source:
            original = source.observe_asset(asset)
        sidecar = client / (asset + ".iisacc.json")
        sidecar.write_text(original, encoding="utf-8")
        proof = {"accountScope": "a" * 64, "hostPeer": "host", "container": "container",
                 "authority": "authority", "assetRevision": "1" * 64, "documentRevision": "2" * 64,
                 "assetHash": hashlib.sha256(payload).hexdigest(),
                 "documentHash": hashlib.sha256(original.encode()).hexdigest(),
                 "assetSize": len(payload), "documentSize": len(original.encode())}
        edited = json.loads(original)
        edited["metadata"]["title"] = "Pending"
        edited["revision"] += 1
        draft = json.dumps(edited, separators=(",", ":"), ensure_ascii=False)
        with DirectoryMetadataIndex(client, mode="create") as receiver:
            assert receiver.accept_replica_binding(asset, proof)
            result = receiver.replica_edit("stage", asset=asset, document=draft, expected=original)
            assert result["found"] and result["applicable"] and result["base"] == proof and result["confirmedDocument"] == original
            assert receiver.read(asset) == original and sidecar.read_text(encoding="utf-8") == original
            assert receiver.replica_edit("page")["assets"] == [asset]
            rejected(lambda: receiver.put(asset, draft, expected=original))
        with DirectoryMetadataIndex(client) as reopened:
            result = reopened.replica_edit("inspect", asset=asset)
            assert result["found"] and result["applicable"] and result["document"] == draft
            sidecar.write_text(original + " ", encoding="utf-8")
            result = reopened.replica_edit("inspect", asset=asset)
            assert result["found"] and not result["applicable"] and result["base"] is None
            assert result["document"] == draft and result["confirmedDocument"] == original and (client / asset).read_bytes() == payload
        sidecar.write_text(draft, encoding="utf-8")
        accepted = {**proof, "documentRevision": "3" * 64,
                    "documentHash": hashlib.sha256(draft.encode("utf-8")).hexdigest(),
                    "documentSize": len(draft.encode("utf-8"))}
        with DirectoryMetadataIndex(client, mode="read_write") as reopened:
            rejected(lambda: reopened.advance_replica_binding(asset, proof, original + " ", accepted))
            assert reopened.advance_replica_binding(asset, proof, original, accepted)
            assert reopened.advance_replica_binding(asset, proof, original, accepted)
            assert reopened.read(asset) == draft
            pending = reopened.replica_edit("inspect", asset=asset)
            assert pending["found"] and not pending["applicable"] and pending["confirmedDocument"] == original
            assert reopened.replica_edit("acknowledge", asset=asset, document=draft)["acknowledged"]
            assert reopened.replica_edit("acknowledge", asset=asset, document=draft)["acknowledged"]
            assert not reopened.replica_edit("inspect", asset=asset)["found"]
            later = json.loads(draft)
            later["revision"] += 1
            later["metadata"]["title"] = "Another edit"
            later_text = json.dumps(later, separators=(",", ":"), ensure_ascii=False)
            assert reopened.replica_edit("stage", asset=asset, expected=draft, document=later_text)["applicable"]
            assert reopened.replica_edit("acknowledge", asset=asset, document=draft)["acknowledged"]
            assert reopened.replica_edit("inspect", asset=asset)["document"] == later_text


if __name__ == "__main__":
    main()
