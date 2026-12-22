from pathlib import Path
import importlib.util
import sys
import tempfile
import unittest
from unittest import mock

spec = importlib.util.spec_from_file_location("creation_audit", Path(__file__).resolve().parents[1] / "tools/audit_file_creation.py")
audit = importlib.util.module_from_spec(spec)
spec.loader.exec_module(audit)
WORK = Path(sys.argv.pop(1))


class CreationAuditTest(unittest.TestCase):
    def test_only_helper_staged_dependencies_and_toolchain_are_excluded(self):
        with tempfile.TemporaryDirectory(dir=WORK) as folder:
            root=Path(folder);prefix="SDK/iiSocietyHelper/resources/"
            external=(prefix+"dependencies/society-metadata-diffusion-stage/include/writer.h",
                      prefix+"t/windows-target-qt-20261214/toolchain/include/writer.h")
            owned=(prefix+"dependencies/project/writer.cpp",prefix+"t/windows-target-qt-20261214/probe.cpp")
            for relative in (*external,*owned):
                path=root/relative;path.parent.mkdir(parents=True,exist_ok=True)
                path.write_text("QSaveFile output(path);\n")
            report=audit.audit(root)
            self.assertEqual({item["path"] for item in report["violations"]},set(owned))
            self.assertEqual(report["unreadable"],[])

    def test_only_packaged_browser_engines_are_excluded(self):
        with tempfile.TemporaryDirectory(dir=WORK) as folder:
            root=Path(folder)
            prefix="Product/Codependence/Apps/Browser Tools/resources/runtime/"
            external=prefix+"browsers/webkit/include/writer.cpp"
            owned=(prefix+"driver/writer.cpp","Product/Another/resources/runtime/browsers/writer.cpp")
            for relative in (external,*owned):
                path=root/relative;path.parent.mkdir(parents=True,exist_ok=True)
                path.write_text("QSaveFile output(path);\n")
            report=audit.audit(root)
            self.assertEqual({item["path"] for item in report["violations"]},set(owned))
            self.assertEqual(report["unreadable"],[])

    def test_only_virtual_device_frozen_guest_outputs_are_excluded(self):
        with tempfile.TemporaryDirectory(dir=WORK) as folder:
            root=Path(folder)
            prefix="Product/Codependence/Apps/Virtual Devices/resources/"
            frozen=(prefix+"payloads/job/source/SDK/copied.cpp",prefix+"guest-build/job/source/copied.cpp",
                    prefix+"dependencies/openssl/include/writer.h")
            owned=(prefix+"app/current.cpp","Product/Another/resources/payloads/current.cpp")
            for relative in (*frozen,*owned):
                path=root/relative;path.parent.mkdir(parents=True,exist_ok=True)
                path.write_text("QSaveFile output(path);\n")
            report=audit.audit(root)
            self.assertEqual({item["path"] for item in report["violations"]},set(owned))
            self.assertEqual(report["unreadable"],[])

    def test_only_visualcodec_extracted_dependencies_are_excluded(self):
        with tempfile.TemporaryDirectory(dir=WORK) as folder:
            root=Path(folder)
            external="SDK/iiVisualCodec/resources/dependencies/sources/OCCT-8_0_1/src/writer.cpp"
            owned=("SDK/iiVisualCodec/resources/dependencies/codex-image-codec-sources/writer.cpp",
                   "SDK/Other/resources/dependencies/sources/local/writer.cpp",
                   "Product/App/src/writer.cpp")
            for relative in (external,*owned):
                path=root/relative;path.parent.mkdir(parents=True,exist_ok=True)
                path.write_text("QSaveFile output(path);\n")
            report=audit.audit(root)
            self.assertEqual({item["path"] for item in report["violations"]},set(owned))
            self.assertEqual(report["unreadable"],[])

    def test_batched_native_reader_preserves_unicode_newlines_and_errors(self):
        if not audit.shutil.which("rg"): self.skipTest("Native rg is optional")
        with tempfile.TemporaryDirectory(dir=WORK) as folder:
            root=Path(folder)
            first=root/"한글.cpp";first.write_bytes('const char* s="한글";\nQSaveFile out(path);'.encode())
            empty=root/"empty.cpp";empty.write_bytes(b"")
            invalid=root/"invalid.cpp";invalid.write_bytes(b"QSaveFile out(path);\xff")
            results={path.name:(value,error) for path,value,error in audit.rg_sources([first,empty,invalid])}
            self.assertEqual(results[first.name],(first.read_text(),None))
            self.assertEqual(results[empty.name],("",None))
            self.assertIsNotNone(results[invalid.name][1])
    def test_native_qt_python_swift_and_android_factories(self):
        self.assertEqual(audit.category(Path("SDK/iiWebServer/tools/ftp_server.py")), "runtime")
        self.assertEqual(audit.category(Path("SDK/Example/src/runtimes/worker.py")), "runtime")
        self.assertTrue(audit.inspect(Path("writer.cpp"), 'std::ofstream output(path);'))
        self.assertTrue(audit.inspect(Path("writer.cpp"), 'QSaveFile output(path);'))
        self.assertTrue(audit.inspect(Path("writer.cpp"), 'std::filesystem::copy_file(source, target);'))
        self.assertTrue(audit.inspect(Path("writer.cpp"), '::open(path,\n O_CREAT | O_EXCL, 0600);'))
        self.assertTrue(audit.inspect(Path("writer.cpp"), 'sqlite3_open_v2(path, &db, flags, nullptr);'))
        self.assertFalse(audit.inspect(Path("writer.cpp"), 'iiFileProvider::native::OutputFile output(path);'))
        self.assertFalse(audit.inspect(Path("writer.cpp"), 'iiFileProvider::native::openFile(path, O_CREAT | O_EXCL, 0600);'))
        self.assertFalse(audit.inspect(Path("writer.cpp"), 'ConfinedMount::self().open(path, O_CREAT, 0600);'))
        self.assertTrue(audit.inspect(Path("writer.py"), 'path.write_bytes(b"output")'))
        self.assertFalse(audit.inspect(Path("writer.py"), 'provider.write_bytes(path, b"output")'))
        self.assertTrue(audit.inspect(Path("writer.java"), 'new FileOutputStream(path);'))
        self.assertTrue(audit.inspect(Path("writer.swift"), 'FileManager.default.createFile(atPath: path, contents: data)'))
        borrowed = '''with provider.staged_path(target) as temporary:
    image.save(temporary, format="PNG")
    with provider.open(temporary, "wb") as device, wave.open(device, "wb") as stream:
        stream.writeframes(samples)
'''
        self.assertFalse(audit.inspect(Path("writer.py"), borrowed))

    def test_nested_model_sources_and_archived_products_are_inspected(self):
        with tempfile.TemporaryDirectory(dir=WORK) as folder:
            root = Path(folder)
            for relative in ("SDK/Example/src/io.cpp", "Product/App/src/models/writer.cpp", "Product/.Deprecated/Old/src/save.cpp"):
                path = root / relative
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text("QSaveFile output(path);\n")
            fixture = root / "Product/App/tests/writer.cpp"
            fixture.parent.mkdir(parents=True)
            fixture.write_text("QSaveFile fixture(path);\n")
            report = audit.audit(root)
            self.assertEqual(len(report["violations"]), 3)
            self.assertEqual(report["unreadable"], [])
            self.assertEqual(report["counts"]["fixture"], 1)

    def test_candidate_search_only_opens_enumerated_runtime_files(self):
        if not audit.shutil.which("rg"): self.skipTest("Native rg is optional")
        with tempfile.TemporaryDirectory(dir=WORK) as folder:
            root=Path(folder)
            paths=("SDK/Example/src/writer.cpp", "Product/.Deprecated/Old/src/save.cpp",
                   "Product/App/tests/fixture.cpp", "Product/App/.recovery/old.cpp")
            for relative in paths:
                path=root/relative;path.parent.mkdir(parents=True,exist_ok=True)
                path.write_text("QSaveFile output(path);\n")
            real_run=audit.subprocess.run
            with mock.patch.object(audit.subprocess,"run",wraps=real_run) as calls:
                report=audit.audit(root)
            searches=[call.args[0] for call in calls.call_args_list
                      if "--files-with-matches" in call.args[0]]
            self.assertTrue(searches)
            searched=[Path(value) for command in searches for value in command[command.index("--")+1:]]
            self.assertEqual(set(searched),{root/paths[0],root/paths[1]})
            self.assertEqual(len(report["violations"]),2)
            self.assertEqual(report["unreadable"],[])

    def test_candidate_search_failure_is_not_a_clean_audit(self):
        if not audit.shutil.which("rg"): self.skipTest("Native rg is optional")
        with tempfile.TemporaryDirectory(dir=WORK) as folder:
            root=Path(folder);path=root/"SDK/Example/src/writer.cpp"
            path.parent.mkdir(parents=True);path.write_text("QSaveFile output(path);\n")
            with mock.patch.object(audit.subprocess,"run",side_effect=audit.subprocess.TimeoutExpired("rg",30)):
                report=audit.audit(root)
            self.assertTrue(report["unreadable"])


if __name__ == "__main__":
    unittest.main()
