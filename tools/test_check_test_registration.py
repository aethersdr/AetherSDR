"""Regression cases for CMake registration and placement scanning."""
import unittest

from check_test_registration import registration_gaps


class RegistrationTest(unittest.TestCase):
    def test_escape_outside_string(self):
        source = r'''target_compile_definitions(foo PRIVATE T=\"x\")
add_executable(hidden_test hidden.cpp)
message("done")
'''
        self.assertEqual(registration_gaps(source), [(2, "hidden_test")])

    def test_commands(self):
        source = 'ADD_EXECUTABLE(foo_test foo.cpp)\n'
        for declaration, missing in [
            ('ADD_TEST(NAME scenario COMMAND foo_test)', False),
            ('add_test(NAME foo_test WORKING_DIRECTORY "dir a" COMMAND script.sh)', True),
            ('add_test(NAME scenario WORKING_DIRECTORY d COMMAND foo_test)', False),
            ('add_test(scenario foo_test)', False),
            ('add_test(NAME scenario COMMAND wrapper $<TARGET_FILE:foo_test>)', False),
            ('# add_test(NAME scenario COMMAND foo_test)', True),
            ('#[[add_test(NAME scenario COMMAND foo_test)]]', True),
            ('message("text\nadd_test(NAME scenario COMMAND foo_test)\n")', True),
        ]:
            with self.subTest(declaration=declaration):
                self.assertEqual(registration_gaps(source + declaration),
                                 [(1, "foo_test")] if missing else [])

    def test_marker_scope(self):
        source = '''# not registered: manual
add_executable(manual_test a.cpp)
add_executable(orphan_test b.cpp)
# not registered: manual

add_executable(second_test c.cpp)
'''
        self.assertEqual(registration_gaps(source), [(3, "orphan_test"), (6, "second_test")])


if __name__ == "__main__":
    unittest.main()
