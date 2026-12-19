"""Exercise host edit recovery through the public Python and C boundaries."""
from pathlib import Path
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
        root = Path(workspace)
        (root / "Files").mkdir()
        asset = "Files/report.txt"
        (root / asset).write_bytes(b"host original")
        assert not DirectoryMetadataIndex.host_metadata_edits_pending_at(root)
        with DirectoryMetadataIndex(root, mode="create") as host:
            original = host.observe_asset(asset)
            state = host.inspect_asset(asset)
            edited = json.loads(original)
            edited["metadata"]["title"] = "accepted"
            edited["revision"] += 1
            proposed = json.dumps(edited, separators=(",", ":"), ensure_ascii=False)
            assert host.validate_host_metadata_edit(asset, original, proposed)
            rejected(lambda: host.validate_host_metadata_edit(asset, original, original))
            assert not host.host_metadata_edit_pending(asset)
            common = {"asset": asset, "operation": "1" * 64, "context": "a" * 64}
            assert not host.host_metadata_edit_pending(asset)
            result = host.host_metadata_edit("prepare", **common, expected=original, document=proposed, original=state)
            assert result["phase"] == "prepared"
            assert host.host_metadata_edit_pending(asset)
            assert DirectoryMetadataIndex.host_metadata_edits_pending_at(root)
            rejected(lambda: host.read(asset))
            assert host.host_metadata_edit("inspect", **common)["document"] == proposed
            if os.name == "nt":
                rejected(lambda: host.host_metadata_edit("publish", **common))
                assert host.host_metadata_edit("abort", **common)["phase"] == "aborted"
                assert host.read(asset) == original
            else:
                assert host.host_metadata_edit("publish", **common)["phase"] == "published"
                rejected(lambda: host.read(asset))
                assert host.host_metadata_edit("complete", **common, receipt="c" * 64)["phase"] == "completed"
                assert host.host_metadata_edit("complete", **common, receipt="c" * 64)["phase"] == "completed"
                assert host.read(asset) == proposed
            assert not host.host_metadata_edit_pending(asset)
            assert not DirectoryMetadataIndex.host_metadata_edits_pending_at(root)
            assert (root / asset).read_bytes() == b"host original"


if __name__ == "__main__":
    main()
