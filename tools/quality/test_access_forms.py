# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests of access_forms.py: each rule has a source that it accepts and one that it refuses."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import access_forms as af  # noqa: E402

HOOK = '#define READ_REGISTER_ULONG(Register) AccessReadUlong(Register)\n#define KeStallExecutionProcessor(Us) S(Us)\n'
RECORDER = "(READ_REGISTER_USHORT)(p);\ng_Access.Given.DxgkCbMapMemory = MemoryMap;\n"
KMD = '#include "bc250kmd.h"\n'
ENTRY = "NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT D, P R)\n{\n    NTSTATUS s;\n#ifdef LAB\n    AccessRecordInit();\n#endif\n    s = G(D);\n}\n"


class Rules(unittest.TestCase):
    def found(self, recorder=RECORDER, **files):
        return self.found_in({"driver/kmd/" + ".".join(name.rsplit("_", 1)): text for name, text in files.items()}, recorder)

    def found_in(self, files, recorder=RECORDER):
        return af.check({af.HOOK: HOOK, af.RECORDER: recorder, af.ENTRY: ENTRY,
                         "driver/kmd/bc250kmd.h": '#include "access_hook.h"\n', **files})

    def test_a_recorded_function_behind_the_hook_is_accepted(self):
        self.assertEqual(self.found(a_c=KMD + "x = READ_REGISTER_ULONG(&d->Mmio[4]);"), [])
        self.assertEqual(self.found(a_c='#include "access_hook.h"\nx = READ_REGISTER_ULONG(&d->Mmio[4]);'), [])

    def test_a_form_outside_of_the_list_is_refused(self):
        for form in ("READ_REGISTER_USHORT(p)", "WRITE_REGISTER_BUFFER_ULONG(p, q, 4)", "__outbyte(0x72, 1)",
                     "HalSetBusDataByOffset(a, b)", "MmMapIoSpace(p, 4, 0)", "d->Dxgk.DxgkCbUnmapMemory(h, p)",
                     "__readmsr(0x10)", "ZwMapViewOfSection(h)", "READ_PORT_ULONG(p)", "READ_REGISTER_NOFENCE_ULONG(p)"):
            self.assertTrue(self.found(a_c=KMD + f"x = {form};"), form)

    def test_a_function_of_the_interface_counts_only_when_the_recorder_replaces_it(self):
        use = KMD + "x = d->Dxgk.DxgkCbMapMemory(h);"
        self.assertEqual(self.found(a_c=use), [])
        for recorder in ("", "// g_Access.Given.DxgkCbMapMemory = MemoryMap;\n", "old = g_Access.Given.DxgkCbMapMemory;\n"):
            self.assertTrue(self.found(recorder=recorder, a_c=use), recorder)
        self.assertEqual(self.found(a_c=KMD + "if (d->Dxgk.DxgkCbMapMemory == NULL) return;"), [])
        # A copy of the pointer is the function of the recorder too: the driver gets the interface from it.
        self.assertEqual(self.found(a_c=KMD + "map = d->Dxgk.DxgkCbMapMemory; map(h);"), [])
        self.assertTrue(self.found(recorder="g_Access.Given.DxgkCbLogEtwEvent = Mine;\n", a_c=use))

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
        self.assertTrue(self.found(a_c="KeStallExecutionProcessor(1);\n" + KMD))
        self.assertTrue(self.found(a_c="/*\n" + KMD + "*/\nKeStallExecutionProcessor(1);"))

    def test_a_header_before_the_hook_is_refused(self):
        header = "static void w(void) { KeStallExecutionProcessor(10); }"
        self.assertEqual(self.found(tmds_h=header, a_c=KMD + '#include "tmds.h"\n'), [])
        self.assertTrue(self.found(tmds_h=header, a_c='#include "tmds.h"\n' + KMD))
        self.assertTrue(self.found(tmds_h=header, a_c='#include "tmds.h"\n'))
        self.assertTrue(self.found(tmds_h=header, a_c='#include <sub/tmds.h>\n' + KMD))

    def test_a_header_behind_other_headers_is_found(self):
        chain = {"tmds_h": "KeStallExecutionProcessor(10);", "timing_h": '#include "tmds.h"\n#include "mode.h"\n',
                 "mode_h": '#include "timing.h"\n'}                                 # the two include each other
        self.assertEqual(self.found(**chain, a_c=KMD + '#include "mode.h"\n'), [])
        found = self.found(**chain, a_c='#include "ntddk.h"\n#include "mode.h"\n' + KMD)
        self.assertEqual(len(found), 1)
        self.assertIn("driver/kmd/a.c:2: order, driver/kmd/tmds.h", found[0])
        self.assertTrue(self.found(**chain, bc250kmd_h='#include "mode.h"\n#include "access_hook.h"\n', a_c=KMD))

    def test_a_header_can_bring_the_hook(self):
        for timing in (KMD + "KeStallExecutionProcessor(10);", '#include "mode.h"\nKeStallExecutionProcessor(10);'):
            self.assertEqual(self.found(timing_h=timing, mode_h=KMD, a_c='#include "timing.h"\n'), [])

    def test_two_headers_with_one_name_count_both(self):
        use, plain = "KeStallExecutionProcessor(1);", "/* nothing */"
        for first, second, refused in ((KMD, plain, True), (KMD, KMD, False), (KMD, use, True), (plain, plain, True)):
            files = {"driver/kmd/part.h": first, "driver/shim/x/part.h": second, "driver/kmd/a.c": '#include "part.h"\n' + use}
            self.assertEqual(bool(self.found_in(files)), refused, (first, second))

    def test_the_register_file_is_not_read_through_its_pointer(self):
        for text in ("x = d->Mmio[4];", "d->Mmio[4] = x;", "x = c->Device->Mmio [n];", "x = (d->Mmio[4]);",
                     "*(volatile ULONG*)(d->Mmio + 4) = 1;", "x = *(d->Mmio + 4);", "*d->Mmio = 1;", "x = *(d->Mmio);",
                     "if (*d->Mmio == 3) return;", "x = ((volatile ULONG*)d->Mmio)[4];", "x = (d->Mmio)[4];",
                     "x = READ_REGISTER_ULONG(d->Mmio[4]);", "x = READ_REGISTER_ULONG(d->Mmio + d->Mmio[2]);",
                     "x = READ_REGISTER_ULONG((PULONG)*d->Mmio);"):
            self.assertTrue(self.found(a_c=KMD + text), text)

    def test_the_pointer_to_the_register_file_gets_no_other_name(self):
        for text in ("p = d->Mmio;", "p = d->Mmio + 4;", "f(&d->Mmio[4]);", "f(&d->Mmio);", "return d->Mmio;"):
            self.assertTrue(self.found(a_c=KMD + text), text)

    def test_another_spelling_of_the_pointer_is_refused(self):
        for text in ("(*d).Mmio[0] = 1;", "*(*d).Mmio = 1;", "x = (*d).Mmio[0];", "d-> Mmio[0] = 1;", "d ->Mmio[0] = 1;",
                     "d->\n    Mmio[0] = 1;", "d->\\\nMmio[0] = 1;", "d . Mmio[0] = 1;", "a[i].Mmio[0] = 1;", "a[i]->Mmio[0] = 1;",
                     "f(d)->Mmio[0] = 1;", "(d)->Mmio[0] = 1;", "d->/* the registers */Mmio[0] = 1;",
                     "p = *(ULONG**)((PUCHAR)d + FIELD_OFFSET(BC250_DEVICE, Mmio));", "#define REGS Mmio\n",
                     "static volatile ULONG* Mmio = 0;", "volatile ULONG* Mmio, *Other;"):
            self.assertTrue(self.found(a_c=KMD + text), text)

    def test_the_declaration_and_other_names_are_accepted(self):
        for text in ("volatile ULONG* Mmio;", "    volatile ULONG* Mmio;    // the register file\n", "EnableMmio = 1; MmioMap(d);",
                     "// d->Mmio[0]\n", 'GuardLog("(*d).Mmio");', "x = e.MmioBytes;"):
            self.assertEqual(self.found(a_c=KMD + text), [], text)

    def test_the_forms_of_the_driver_are_accepted(self):
        for text in ("x = READ_REGISTER_ULONG((PULONG)&c->Device->Mmio[n]);", "x = READ_REGISTER_ULONG(d->Mmio + n);",
                     "x = READ_REGISTER_ULONG((PULONG)(d->Mmio + n));", "x = READ_REGISTER_ULONG(&(d->Mmio[n]));",
                     "x = READ_REGISTER_ULONG(d->Mmio);", "d->Mmio = NULL; if (d->Mmio == NULL) return;",
                     "if (x) d->Mmio = NULL;", "if (!d->Mmio || d->Mmio != p) return;", "if (n && d->Mmio) return;",
                     "return d->Mmio != NULL;", "SmuOwnerStart(&d->Smu, d->Mmio);"):
            self.assertEqual(self.found(a_c=KMD + text), [], text)

    def test_the_recorder_is_ready_before_the_rest_of_the_driver(self):
        ready = "    AccessRecordInit();\n"
        for text in (ENTRY.replace(ready, ""), ENTRY.replace(ready, "    s = Map(D);\n" + ready),
                     ENTRY.replace(ready, "    // AccessRecordInit();\n"), ENTRY.replace("DriverEntry", "Entry")):
            self.assertIn("first", self.found_in({af.ENTRY: text})[0], text)
        self.assertEqual(self.found_in({af.ENTRY: "NTSTATUS Other(void)\n{\n    Map(0);\n}\n" + ENTRY}), [])

    def test_a_line_number_is_the_one_of_the_file(self):
        self.assertIn("driver/kmd/a.c:4:", self.found(a_c=KMD + "/* two\nlines */\n__outbyte(1, 2);")[0])

    def test_a_hook_without_functions_is_an_error(self):
        with self.assertRaises(ValueError):
            af.check({af.HOOK: "/* empty */", af.RECORDER: "", af.ENTRY: ENTRY})


class Tree(unittest.TestCase):
    def test_this_tree_passes(self):
        self.assertEqual(af.main([]), 0)

    def test_tree_sources_match_kmd_inputs_and_exclude_test_files(self):
        root = Path(__file__).resolve().parents[2]
        paths = [path for path, _ in af.sources(root)]
        self.assertGreaterEqual(len(paths), 50)
        self.assertIn("driver/state/state.c", paths)
        self.assertTrue(any(path.startswith("driver/contract/") for path in paths))
        self.assertNotIn("driver/common/volume.c", paths)
        self.assertFalse(any(path.lower().endswith("_test.c") for path in paths))

    def test_an_empty_tree_does_not_pass(self):
        self.assertEqual(af.main(["--root", str(Path(__file__).resolve().parent)]), 1)


if __name__ == "__main__":
    unittest.main()
