"""Socket-free regression cases for the accessibility checker."""
import importlib.util
from pathlib import Path
import tempfile
import unittest

spec = importlib.util.spec_from_file_location("check_a11y", Path(__file__).resolve().parents[1] / "tools/check_a11y.py")
checker = importlib.util.module_from_spec(spec)
spec.loader.exec_module(checker)


class WidgetConstructionTest(unittest.TestCase):
    def findings(self, text):
        return checker.check_widget_constructor_names(
            text.splitlines(), "class Panel final : public QWidget {};")

    def test_named_panel_builder(self):
        source = '''Panel::Panel() { new QVBoxLayout(this); buildPhonePanel(); }
        void Panel::buildPhonePanel() { input->setAccessibleName("Pitch"); }'''
        self.assertEqual(self.findings(source), [])

    def test_project_bases_and_digit_separators(self):
        source = '''Panel::Panel() { timeout = 15'000; buildUI(); }
        void Panel::buildUI() { new QPushButton(this); delay = 30'000; }'''
        for base in ("PersistentDialog", "CanonWindow", "CanonApplet", "QWidget"):
            with self.subTest(base=base):
                self.assertEqual(len(checker.check_widget_constructor_names(
                    source.splitlines(), f"class Panel : public {base} {{}};")), 1)

    def test_same_class_builder_is_checked(self):
        source = '''Panel::Panel() : value{0} { this->buildUI(); }
        void Panel::buildUI() {
            label = new QLabel("display", this);
        }'''
        self.assertEqual(self.findings(source)[0][:2], (1, "constructor-missing-accessible-names"))
        named = source.replace('label = new QLabel("display", this);',
                               'label = new QLabel("display", this);\n'
                               'label->setAccessibleName("Display");')
        self.assertEqual(self.findings(named), [])

    def test_comments_and_other_objects_do_not_mask_missing_names(self):
        source = '''Panel::Panel() {
            Panel::setupUi();
            receiver -> buildUI();
        }
        void Panel::setupUi() {
            input = new QLineEdit(this);
            // input->setAccessibleName("Host");
        }
        void Panel::buildUI() { label->setAccessibleName("Label"); }'''
        self.assertEqual(len(self.findings(source)), 1)

    def test_source_uses_its_header_but_leaves_nonwidgets_alone(self):
        with tempfile.TemporaryDirectory() as directory:
            header = Path(directory) / "Panel.h"
            file = header.with_suffix(".cpp")
            file.write_text("namespace radio {\n"
                            "Panel::Panel() { buildUi(); }\n"
                            "void Panel::buildUi() { input = new QLineEdit(); }\n"
                            "}", encoding="utf-8")
            header.write_text("class Panel : public QObject {};", encoding="utf-8")
            self.assertEqual(checker.check_file(file), [])
            header.write_text("class Panel : public QFrame {};", encoding="utf-8")
            self.assertEqual(checker.check_file(file)[0][:2], (2, "constructor-missing-accessible-names"))


class DisabledReasonTest(unittest.TestCase):
    def findings(self, text):
        return checker.check_disabled_reason_is_accessible(text.splitlines())

    def test_menu_action_requires_status_tip(self):
        gate = '''void Window::gate() {
            menu->menuAction()->setEnabled(supported);
            menu->menuAction()->setToolTip(reason);
        }'''
        self.assertEqual(len(self.findings(gate)), 1)
        self.assertEqual(self.findings(gate.replace('setToolTip(reason);', 'setToolTip(reason); menu->menuAction()->setStatusTip(reason);')), [])

    def test_functions_do_not_share_receivers(self):
        self.assertEqual(self.findings('''void A::enable() { slider->setEnabled(on); }
            void A::help() { slider->setToolTip(reason); }'''), [])
        self.assertEqual(len(self.findings('''void A::gate() {
            slider->setEnabled(on); slider->setToolTip(reason);
        }
        void B::gate() { slider->setAccessibleDescription(reason); }''')), 1)

    def test_branches_do_not_suppress_each_other(self):
        self.assertEqual(len(self.findings('''void A::gate() {
            if (a) { button->setEnabled(on); button->setToolTip(reason); }
            else { button->setAccessibleDescription(reason); }
        }''')), 1)

    def test_literals_and_comments_do_not_change_scope(self):
        self.assertEqual(len(self.findings('''void A::gate() {
            const char *qss = R"style(QLabel { color: red; })style";
            // } button->setAccessibleDescription(reason);
            button->setEnabled(on);
            button->setToolTip("reason }");
        }''')), 1)

    def test_always_enabled_and_suppressed_calls(self):
        self.assertEqual(self.findings('''void A::gate() {
            button->setEnabled( true ); button->setToolTip(reason);
            other->setEnabled(false);
            other->setToolTip(reason); // a11y-check: skip-line
        }'''), [])

    def test_repeated_local_names_are_all_checked(self):
        self.assertEqual(len(self.findings('''void A::gate() {
            button->setEnabled(on); button->setToolTip(reason);
        }
        void B::gate() {
            button->setEnabled(on); button->setToolTip(reason);
        }''')), 2)


if __name__ == "__main__":
    unittest.main()
