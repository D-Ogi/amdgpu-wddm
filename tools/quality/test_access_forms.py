# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests of access_forms.py: each rule has a source that it accepts and one that it refuses."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import access_forms as af  # noqa: E402

HOOK = '#define READ_REGISTER_ULONG(Register) AccessReadUlong(Register)\n#define KeStallExecutionProcessor(Us) S(Us)\n'
KMD = '#include "bc250kmd.h"\n'


class Rules(unittest.TestCase):
    def found(self, **files):
        tree = {af.HOOK: HOOK, af.RECORDER: "(READ_REGISTER_USHORT)(p);"}
        tree.update({"driver/kmd/" + ".".join(name.rsplit("_", 1)): text for name, text in files.items()})
        return af.check(tree)

    def test_a_recorded_function_behind_the_hook_is_accepted(self):
        self.assertEqual(self.found(a_c=KMD + "x = READ_REGISTER_ULONG(&d->Mmio[4]);"), [])
        self.assertEqual(self.found(a_c='#include "access_hook.h"\nx = READ_REGISTER_ULONG(&d->Mmio[4]);'), [])

    def test_a_form_outside_of_the_list_is_refused(self):
        for form in ("READ_REGISTER_USHORT(p)", "WRITE_REGISTER_BUFFER_ULONG(p, q, 4)", "__outbyte(0x72, 1)",
                     "HalSetBusDataByOffset(a, b)", "MmMapIoSpace(p, 4, 0)", "Interface.DxgkCbMapMemory(h)",
                     "__readmsr(0x10)", "ZwMapViewOfSection(h)", "READ_PORT_ULONG(p)", "READ_REGISTER_NOFENCE_ULONG(p)"):
            self.assertTrue(self.found(a_c=KMD + f"x = {form};"), form)

    def test_a_recorded_function_without_its_arguments_is_refused(self):
        for text in ("x = (READ_REGISTER_ULONG)(p);", "stall = KeStallExecutionProcessor;", "use(&KeStallExecutionProcessor);",
                     "#undef READ_REGISTER_ULONG\n"):
            self.assertTrue(self.found(a_c=KMD + text), text)
        self.assertEqual(self.found(a_c=KMD + "x = READ_REGISTER_ULONG\n    (p); KeStallExecutionProcessor (1);"), [])

    def test_an_included_part_counts_like_a_header(self):
        self.assertTrue(self.found(part_inc="READ_REGISTER_USHORT(p);"))
        self.assertTrue(self.found(part_inc="KeStallExecutionProcessor(1);", a_c='#include "part.inc"\n'))
        self.assertEqual(self.found(part_inc="KeStallExecutionProcessor(1);", a_c=KMD + '#include "part.inc"\n'), [])

    def test_comments_and_strings_do_not_count(self):
        self.assertEqual(self.found(a_c=KMD + '// READ_REGISTER_USHORT\n/* __outbyte\n */ x("MmMapIoSpace");'), [])

    def test_a_source_without_the_hook_is_refused(self):
        self.assertTrue(self.found(a_c='#include "smu.h"\nKeStallExecutionProcessor(1);'))
        self.assertEqual(self.found(a_c='#include "smu.h"\n// KeStallExecutionProcessor\n'), [])

    def test_a_header_before_the_hook_is_refused(self):
        header = "static void w(void) { KeStallExecutionProcessor(10); }"
        self.assertEqual(self.found(tmds_h=header, a_c=KMD + '#include "tmds.h"\n'), [])
        self.assertTrue(self.found(tmds_h=header, a_c='#include "tmds.h"\n' + KMD))
        self.assertTrue(self.found(tmds_h=header, a_c='#include "tmds.h"\n'))

    def test_the_register_file_is_not_read_through_its_pointer(self):
        for text in ("x = d->Mmio[4];", "d->Mmio[4] = x;", "x = c->Device->Mmio [n];", "x = (d->Mmio[4]);"):
            self.assertTrue(self.found(a_c=KMD + text), text)
        self.assertEqual(self.found(a_c=KMD + "x = READ_REGISTER_ULONG((PULONG)&c->Device->Mmio[n]);"), [])
        self.assertEqual(self.found(a_c=KMD + "d->Mmio = NULL; if (d->Mmio == NULL) return;"), [])

    def test_a_line_number_is_the_one_of_the_file(self):
        self.assertIn("driver/kmd/a.c:4:", self.found(a_c=KMD + "/* two\nlines */\n__outbyte(1, 2);")[0])

    def test_a_hook_without_functions_is_an_error(self):
        with self.assertRaises(ValueError):
            af.check({af.HOOK: "/* empty */", af.RECORDER: ""})


class Tree(unittest.TestCase):
    def test_this_tree_passes(self):
        self.assertEqual(af.main([]), 0)

    def test_an_empty_tree_does_not_pass(self):
        self.assertEqual(af.main(["--root", str(Path(__file__).resolve().parent)]), 1)


if __name__ == "__main__":
    unittest.main()
