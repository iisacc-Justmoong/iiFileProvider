"""Check recovery and evidence through the public Python rebind interface."""
import hashlib
import json
import os
from pathlib import Path
import tempfile

from ii_file_provider import DirectoryMetadataIndex


def rejected(action):
    """Conflicting operations must remain visible to the caller."""
    try:
        action()
    except RuntimeError:
        return
    raise AssertionError("unverified replica rebind unexpectedly succeeded")


def main():
    base = Path(os.environ["IIFILEPROVIDER_TEST_DIRECTORY"])
    with tempfile.TemporaryDirectory(dir=base) as workspace:
        host, client = Path(workspace) / "host", Path(workspace) / "client"
        asset, payload = "Files/report.txt", b"resident original"
        for root in (host, client):
            (root / "Files").mkdir(parents=True)
            (root / asset).write_bytes(payload)
        with DirectoryMetadataIndex(host, mode="create") as source:
            previous = source.observe_asset(asset)
        companion = client / (asset + ".iisacc.json")
        companion.write_text(previous, encoding="utf-8")
        proof = {"accountScope": "a" * 64, "hostPeer": "host", "container": "container", "authority": "authority",
                 "assetRevision": "1" * 64, "documentRevision": "2" * 64,
                 "assetHash": hashlib.sha256(payload).hexdigest(), "assetSize": len(payload),
                 "documentHash": hashlib.sha256(previous.encode()).hexdigest(), "documentSize": len(previous.encode())}
        new = json.loads(previous)
        new["metadata"]["title"] = "Host update"
        new["revision"] += 1
        document = json.dumps(new, separators=(",", ":"), ensure_ascii=False)
        accepted = {**proof, "documentRevision": "3" * 64,
                    "documentHash": hashlib.sha256(document.encode()).hexdigest(), "documentSize": len(document.encode())}
        common = {"asset": asset, "operation": "4" * 64, "document": document, "accepted": accepted}
        with DirectoryMetadataIndex(client, mode="create") as receiver:
            assert not DirectoryMetadataIndex.replica_binding_present_at(client, asset)
            receiver.accept_replica_binding(asset, proof)
            assert DirectoryMetadataIndex.replica_binding_present_at(client, asset)
            rejected(lambda: receiver.replica_rebind("prepare", **{**common, "accepted": {**accepted, "hostPeer": "other"}}))
            assert receiver.replica_rebind("prepare", **common)["phase"] == "prepared"
            rejected(lambda: receiver.read(asset))
            inspected = receiver.replica_rebind("inspect", asset=asset, operation=common["operation"])
            assert inspected["previousDocument"] == previous and inspected["previous"] == proof
            if os.name == "nt":
                rejected(lambda: receiver.replica_rebind("publish", **common))
                assert receiver.replica_rebind("abort", **common)["phase"] == "aborted"
                assert receiver.read(asset) == previous
            else:
                published = receiver.replica_rebind("publish", **common)
                assert published["phase"] == "published" and published["documentIdentity"]
                rejected(lambda: receiver.read(asset))
                completed = receiver.replica_rebind("complete", **common)
                assert completed["phase"] == "completed" and completed["documentIdentity"] == published["documentIdentity"]
                assert receiver.replica_rebind("complete", **common)["phase"] == "completed"
                assert receiver.read(asset) == document
                new["metadata"]["title"] = "Second host update"
                new["revision"] += 1
                second = json.dumps(new, separators=(",", ":"), ensure_ascii=False)
                next_proof = {**accepted, "documentRevision": "5" * 64,
                              "documentHash": hashlib.sha256(second.encode()).hexdigest(), "documentSize": len(second.encode())}
                later = {"asset": asset, "operation": "6" * 64, "document": second, "accepted": next_proof}
                assert receiver.replica_rebind("prepare", **later)["phase"] == "prepared"
                assert receiver.replica_rebind("publish", **later)["phase"] == "published"
                assert receiver.replica_rebind("bind", **later)["phase"] == "bound"
                rejected(lambda: receiver.read(asset))
                assert receiver.replica_rebind("finalize", **later)["phase"] == "completed"
                assert receiver.read(asset) == second
            assert (client / asset).read_bytes() == payload


if __name__ == "__main__":
    main()
