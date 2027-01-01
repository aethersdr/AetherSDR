"""Socket-free probes of the family-gating scanner."""
import re
import unittest

import check_family_gating as gate


class FamilyGatingTest(unittest.TestCase):
    def test_family_tag(self):
        text = '// family == "aetherd"\nradio.family() == QLatin1String("aetherd")'
        self.assertEqual(list(gate.findings(text, re.compile('(?!)'))),
                         [(2, 'radio.family()==QLatin1String("aetherd")')])

    def test_retired_predicate(self):
        code = ('bool usesFlexCommandPlane() const;\n'
                'model.usesFlexCommandPlane();\n'
                'auto p = &RadioModel::usesFlexCommandPlane;\n'
                '// usesFlexCommandPlane()\n"usesFlexCommandPlane()"')
        self.assertEqual([n for n, _ in gate.findings(code, re.compile("(?!)"))], [1, 2, 3])

    def test_unused_slots(self):
        baseline = {"a.cpp": ("x", "x"), "gone.cpp": ("y",)}
        self.assertEqual(list(gate.unused_slots(baseline, {"a.cpp": ["x", "z"]})),
                         [("a.cpp", "x"), ("gone.cpp", "y")])

    def test_cast_and_comments(self):
        casts = gate.concrete_backend_casts(gate.BACKENDS.rglob("*.h"))
        text = '/* static_cast<FlexBackend*>(p) */\ndynamic_cast<FlexBackend*>(p)'
        self.assertEqual(list(gate.findings(text, casts)), [(2, "dynamic_cast<FlexBackend*>")])


if __name__ == "__main__":
    unittest.main()
