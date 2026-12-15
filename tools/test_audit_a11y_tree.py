import contextlib
import io
import json
from pathlib import Path
import tempfile
import unittest
from unittest import mock

from audit_a11y_tree import audit_tree, run_audit


def sample_tree():
    return {
        "ok": True,
        "accessibilityAudit": True,
        "roots": [{
            "class": "AetherSDR::MainWindow",
            "visible": True,
            "children": [
                {"class": "QPushButton", "objectName": "apply", "accessibilityNamed": True,
                 "visible": True, "enabled": True, "value": "Apply"},
                {"class": "QLabel", "visible": True, "enabled": True},
                {"class": "QPushButton", "objectName": "newAntenna", "accessibilityNamed": False,
                 "visible": True, "enabled": True, "value": "private fixture value"},
                {"class": "QLineEdit", "objectName": "hiddenInput", "accessibilityNamed": False,
                 "visible": False, "enabled": True},
                {"class": "QCheckBox", "accessibilityNamed": False, "visible": True, "enabled": False},
            ],
        }],
    }


class AccessibilityAuditTest(unittest.TestCase):
    def test_reports_missing_runtime_widget_names_and_keeps_state(self):
        report = audit_tree(sample_tree())
        self.assertEqual(report, {
            "audited": 3,
            "missing": [
                {"path": "MainWindow[0]/QPushButton#newAntenna", "enabled": True},
                {"path": "MainWindow[0]/QCheckBox[4]", "enabled": False},
            ],
        })

    def test_old_bridge_cannot_be_mistaken_for_a_clean_report(self):
        with self.assertRaisesRegex(ValueError, "lacks the accessibility audit option"):
            audit_tree({"ok": True, "roots": []})

    def test_closes_connection_and_writes_findings_without_widget_values(self):
        with tempfile.TemporaryDirectory() as temp, mock.patch("audit_a11y_tree.Bridge") as bridge:
            endpoint = bridge.return_value
            endpoint.request.return_value = sample_tree()
            destination = Path(temp) / "a11y.json"
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(run_audit("fixture.sock", destination), 0)
            endpoint.request.assert_called_once_with({"cmd": "dumpTree", "action": "accessibility"},
                                                     timeout_seconds=15)
            endpoint.close.assert_called_once_with()
            content = destination.read_text(encoding="utf-8")
            self.assertEqual(json.loads(content)["audited"], 3)
            self.assertNotIn("private fixture value", content)

    def test_bridge_failure_returns_an_error(self):
        with mock.patch("audit_a11y_tree.Bridge") as bridge:
            bridge.return_value.request.return_value = {"ok": False, "error": "token required"}
            with contextlib.redirect_stderr(io.StringIO()) as errors:
                self.assertEqual(run_audit("fixture.sock"), 2)
            self.assertIn("token required", errors.getvalue())
            bridge.return_value.close.assert_called_once_with()


if __name__ == "__main__":
    unittest.main()
