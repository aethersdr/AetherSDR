from pathlib import Path
import subprocess
import tempfile
import unittest

from check_tx_wire import changed_sources, diff_sources, revision, violations, wire_operations


class TxWireTest(unittest.TestCase):
    def test_recognizes_wire_commands_and_backend_calls(self):
        for command in ('"xmit 1"', '"transmit tune %1"', '"atu start"',
                        '"cw key immediate %1"', '"cw ptt 0"', r'"cwx send \"%1\" %2"',
                        '"cwx macro send %1"'):
            with self.subTest(command=command):
                self.assertEqual(len(wire_operations(f"sendWire(QStringLiteral({command}));")), 1)
        self.assertEqual(len(wire_operations("Metis::withMox(config, true);\nsetCwMox(true);"
                                             "\nCivCodec::cmdSetPtt(true);")), 3)

    def test_comments_diagnostics_and_unrelated_rigctl_handler(self):
        source = '''/* "xmit 1" */
        // CivCodec::cmdSetPtt(true);
        return err(QStringLiteral("cwx send requires text"));
        qCInfo(lcAutomation).noquote() << "cwx send" << length;
        void RigctlProtocol::cmdSetPtt(bool requested) {}
        cmdSetPtt(requested);
        const char* example = "Documentation says xmit 1";
        const char* tag = "xmit";
        const auto title = tr("ATU Start");
        '''
        self.assertEqual(wire_operations(source), [])

    def test_recognizes_an_imported_icom_wire_writer(self):
        self.assertEqual(len(wire_operations("using namespace AetherSDR::icom;\ncmdSetPtt(0x94, true);")), 1)
        self.assertEqual(len(wire_operations("using icom::cmdSetPtt;\ncmdSetPtt(0x94, false);")), 1)
        self.assertEqual(len(wire_operations("namespace AetherSDR::icom { void f() { cmdSetPtt(0x94, true); } }")), 1)

    def test_cpp_literals_and_line_locations(self):
        source = '/* leading block\n   comment */\nwire(R"cfg(atu start)cfg");\nwire("transmit " /* gap */ "tune %1");'
        self.assertEqual([(hit.line, hit.operation) for hit in wire_operations(source)],
                         [(3, "atu start"), (4, "transmit tune %1")])

    def test_only_backend_and_the_coordinator_seam_are_exempt(self):
        source = 'wire("xmit 1");'
        self.assertEqual(violations("src/core/backends/flex/FlexPttWireSession.cpp", source), [])
        self.assertEqual(violations("src/models/RadioModel_TxCoordinator.cpp", source), [])
        self.assertTrue(violations("src/gui/FlexPttWireSession.cpp", source))

    def test_headers_inside_hunks_cannot_change_destination(self):
        diff = (b'diff --git a/src/ui.cpp b/src/ui.cpp\n--- a/src/ui.cpp\n+++ b/src/ui.cpp\n'
                b'@@ -1 +1,2 @@\n+++ b/src/core/backends/flex/misleading.cpp\n+wire("xmit 1");\n'
                b'diff --git a/src/removal.cpp b/src/removal.cpp\n--- a/src/removal.cpp\n+++ /dev/null\n')
        self.assertEqual(changed_sources(diff), ["src/ui.cpp"])

    def test_quoted_git_paths(self):
        diff = (b'diff --git a/src/ui.cpp b/src/ui.cpp\n'
                b'+++ "b/src/name\\twith\\040space.cpp"\n@@ -0,0 +1 @@\n+wire("xmit 1");\n')
        self.assertEqual(changed_sources(diff), ["src/name\twith space.cpp"])

    def test_real_git_detects_a_rename_out_of_the_backend_tree(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)

            def repo_git(*args):
                subprocess.run(["git", *args], cwd=root, check=True, capture_output=True)

            repo_git("init")
            repo_git("config", "user.email", "fixture@example.invalid")
            repo_git("config", "user.name", "Test fixture")
            repo_git("config", "commit.gpgsign", "false")
            repo_git("config", "diff.renames", "true")
            source = root / "src/core/backends/flex/control.cpp"
            source.parent.mkdir(parents=True)
            source.write_text('wire("xmit 1");\n', encoding="utf-8")
            repo_git("add", "src")
            repo_git("commit", "-m", "Allowed backend location")
            ui = root / "src/gui"
            ui.mkdir()
            destination = ui / "tést panel.cpp"
            repo_git("mv", str(source), str(destination))
            repo_git("commit", "-m", "Move the wire write outside the boundary")
            edits = list(diff_sources(root, revision(root, "HEAD^"), revision(root, "HEAD")))
            self.assertEqual([path for path, _ in edits], ["src/gui/tést panel.cpp"])
            self.assertEqual(len(violations(*edits[0])), 1)


if __name__ == "__main__":
    unittest.main()
