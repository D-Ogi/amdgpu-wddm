# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Self-test of the inf-gates gate (tools/quality/inf_gates.py).

    python -m unittest discover -s tools/quality      # the 'quality-controls' gate of quick.ps1

Every case starts from a synthetic pair that agrees - one INF, one defaults table, built from the
gate's own three tables so that none of their lines is stale - and then breaks it in one way: a gate
written without NOCLOBBER, a value that is not the released one, a gate the table does not name, a
release default the INF does not write, a setting written twice, and a line of the gate's own tables
that no longer applies. The real pair the repository holds is checked as well.
"""
import json
import os
from pathlib import Path
import tempfile
import unittest

import inf_gates as g

OUT = os.environ.get("BC250_TEST_OUT") or None
REPO = Path(__file__).resolve().parents[2]

HEADER = "; a test INF\r\n[Bc250_Parameters]\r\n"


def line(name, flags, value):
    return "HKR, Parameters, %s, 0x%08X, %s" % (name, flags, value)


class InfGates(unittest.TestCase):
    def base(self):
        """A pair that agrees: every line of the gate's three tables applies, plus one plain gate."""
        lines = [line(name, g.PLAIN_DWORD, 0) for name in sorted(g.UNCONDITIONAL)]
        lines += [line(name, g.NOCLOBBER, 0) for name in sorted(g.NOT_IN_TABLE)]
        lines += [line("EnableMmio", g.NOCLOBBER, 1)]
        parameters = {name: 1 for name in g.NOT_IN_INF}
        parameters["EnableMmio"] = 1
        return lines, parameters

    def failures(self, lines, parameters, groups=None):
        directory = tempfile.TemporaryDirectory(dir=OUT)
        self.addCleanup(directory.cleanup)
        root = Path(directory.name)
        inf = root / "bc250kmd.inf"
        inf.write_text(HEADER + "".join(text + "\r\n" for text in lines), encoding="ascii", newline="")
        defaults = root / "registry-defaults.json"
        document = {"defaults": {"parameters": parameters}}
        document["defaults"].update(groups or {})
        defaults.write_text(json.dumps(document), encoding="utf-8")
        return g.check(inf, defaults)

    # ---- the agreed case ------------------------------------------------------------------------
    def test_agreed_pair_passes(self):
        lines, parameters = self.base()
        lines.append(line("EnableFullWddm", g.NOCLOBBER, 2))
        parameters["EnableFullWddm"] = 2
        self.assertEqual([], self.failures(lines, parameters))

    def test_a_commented_out_line_is_not_an_addreg_line(self):
        lines, parameters = self.base()
        lines.insert(0, "; " + line("EnableMmio", g.PLAIN_DWORD, 0))
        self.assertEqual([], self.failures(lines, parameters))

    # ---- the drift the gate exists for ---------------------------------------------------------
    def test_plain_dword_on_a_gate_fails(self):
        lines, parameters = self.base()
        lines[-1] = line("EnableMmio", g.PLAIN_DWORD, 1)
        failures = self.failures(lines, parameters)
        self.assertEqual(1, len(failures))
        self.assertIn("NOCLOBBER", failures[0])

    def test_value_other_than_the_release_default_fails(self):
        lines, parameters = self.base()
        lines[-1] = line("EnableMmio", g.NOCLOBBER, 0)
        failures = self.failures(lines, parameters)
        self.assertEqual(1, len(failures))
        self.assertIn("the INF writes 0, the release default is 1", failures[0])

    def test_a_gate_the_table_does_not_name_fails(self):
        lines, parameters = self.base()
        lines.append(line("EnableSomethingNew", g.NOCLOBBER, 1))
        failures = self.failures(lines, parameters)
        self.assertEqual(1, len(failures))
        self.assertIn("EnableSomethingNew", failures[0])
        self.assertIn("NOT_IN_TABLE", failures[0])

    def test_a_release_default_the_inf_does_not_write_fails(self):
        lines, parameters = self.base()
        parameters["EnableIh"] = 1
        failures = self.failures(lines, parameters)
        self.assertEqual(1, len(failures))
        self.assertIn("NOT_IN_INF", failures[0])

    def test_the_same_setting_written_twice_fails(self):
        lines, parameters = self.base()
        lines.append(line("EnableMmio", g.NOCLOBBER, 1))
        failures = self.failures(lines, parameters)
        self.assertEqual(1, len(failures))
        self.assertIn("written twice", failures[0])

    def test_an_inf_without_a_parameters_line_fails(self):
        failures = self.failures([], {"EnableMmio": 1})
        self.assertEqual(1, len(failures))
        self.assertIn("no HKR,Parameters line", failures[0])

    # ---- the gate's own three tables cannot rot ------------------------------------------------
    def test_an_unconditional_setting_must_keep_the_plain_write(self):
        name = sorted(g.UNCONDITIONAL)[0]
        lines, parameters = self.base()
        lines[0] = line(name, g.NOCLOBBER, 0)
        failures = self.failures(lines, parameters)
        self.assertEqual(1, len(failures))
        self.assertIn("UNCONDITIONAL", failures[0])

    def test_an_unconditional_setting_must_not_be_a_release_default(self):
        name = sorted(g.UNCONDITIONAL)[0]
        lines, parameters = self.base()
        parameters[name] = 0
        failures = self.failures(lines, parameters)
        self.assertEqual(1, len(failures))
        self.assertIn("in UNCONDITIONAL and a release default as well", failures[0])

    def test_a_not_in_table_setting_that_the_table_does_name_fails(self):
        name = sorted(g.NOT_IN_TABLE)[0]
        lines, parameters = self.base()
        parameters[name] = 0
        failures = self.failures(lines, parameters)
        self.assertEqual(1, len(failures))
        self.assertIn("Remove the NOT_IN_TABLE line", failures[0])

    def test_a_table_line_for_a_setting_the_inf_no_longer_writes_fails(self):
        lines, parameters = self.base()
        dropped = lines.pop(0)                       # the first UNCONDITIONAL setting
        failures = self.failures(lines, parameters)
        self.assertEqual(1, len(failures))
        self.assertIn("Remove the line", failures[0])
        self.assertIn(dropped.split(",")[2].strip(), failures[0])

    def test_a_not_in_inf_line_for_a_setting_the_inf_writes_fails(self):
        name = sorted(g.NOT_IN_INF)[0]
        lines, parameters = self.base()
        lines.append(line(name, g.NOCLOBBER, parameters[name]))
        failures = self.failures(lines, parameters)
        self.assertEqual(1, len(failures))
        self.assertIn("the INF does write it now", failures[0])

    def test_a_not_in_inf_line_for_a_setting_that_is_no_default_fails(self):
        name = sorted(g.NOT_IN_INF)[0]
        lines, parameters = self.base()
        del parameters[name]
        failures = self.failures(lines, parameters)
        self.assertEqual(1, len(failures))
        self.assertIn("not a release default any more", failures[0])

    # ---- the installation state of the device (finding K1) --------------------------------------
    def test_an_addreg_line_that_writes_a_software_key_property_fails(self):
        lines, parameters = self.base()
        lines.append("HKR,, DriverVersion, 0x00000000, \"40.7.216.100\"")
        failures = self.failures(lines, parameters)
        self.assertEqual(1, len(failures))
        self.assertIn("installation state", failures[0])
        self.assertIn(g.SOFTWARE_KEY_PAGE, failures[0])

    def test_every_software_key_property_is_refused(self):
        for name in g.INSTALLATION_OWNED:
            lines, parameters = self.base()
            lines.append("HKLM, SOFTWARE\\somewhere, %s, 0x00000000, \"x\"" % name)
            failures = self.failures(lines, parameters)
            self.assertEqual(1, len(failures), name)
            self.assertIn(name, failures[0])

    def test_the_inf_may_not_turn_the_runtime_version_write_on(self):
        lines, parameters = self.base()
        lines.append(line(g.RUNTIME_VERSION_SETTING, g.NOCLOBBER, 1))
        failures = self.failures(lines, parameters)
        self.assertTrue(any("turns the runtime DriverVersion write on" in text for text in failures),
                        failures)

    def test_the_release_table_may_not_name_the_runtime_version_setting(self):
        lines, parameters = self.base()
        failures = self.failures(lines, parameters,
                                 groups={"graphics": {g.RUNTIME_VERSION_SETTING: 1}})
        self.assertEqual(1, len(failures))
        self.assertIn("belongs to the control application alone", failures[0])

    def test_the_release_table_may_not_name_a_software_key_property(self):
        lines, parameters = self.base()
        failures = self.failures(lines, parameters, groups={"graphics": {"DriverDesc": 1}})
        self.assertEqual(1, len(failures))
        self.assertIn("DriverDesc", failures[0])

    def test_a_commented_out_property_line_is_not_a_write(self):
        lines, parameters = self.base()
        lines.append("; HKR,, DriverVersion, 0x00000000, \"40.7.216.100\"")
        self.assertEqual([], self.failures(lines, parameters))

    def test_the_repository_names_neither_the_properties_nor_the_setting(self):
        defaults = REPO / "tools" / "release" / "installer" / "registry-defaults.json"
        infs = g.release_infs(REPO)
        self.assertGreaterEqual(len(infs), 2)
        for inf in infs:
            with self.subTest(inf=inf.name):
                self.assertEqual([], g.check_installation_state(inf, defaults))

    # ---- the repository itself -----------------------------------------------------------------
    def test_schema2_report_counts_defaults_and_does_not_claim_runtime_overwrite(self):
        inf = REPO / 'driver/kmd/bc250kmd.inf'
        defaults_path = REPO / 'tools/release/installer/registry-defaults.json'
        rows, duplicates = g.read_inf(inf)
        defaults = g.read_defaults(defaults_path)
        self.assertEqual([], duplicates)
        self.assertEqual(set(defaults), set(rows))
        report = g.report(inf, defaults_path, rows, defaults)
        self.assertIn('Schema 2: immutable', report)
        self.assertNotIn('the INF does not write it', report)
        self.assertNotIn('every install writes it', report)

    def test_schema2_rejects_extra_writes_and_changed_defaults(self):
        source = (REPO / 'driver/kmd/bc250kmd.inf').read_text(encoding='ascii')
        defaults = REPO / 'tools/release/installer/registry-defaults.json'
        with tempfile.TemporaryDirectory(dir=OUT) as directory:
            inf = Path(directory) / 'bad.inf'
            for change in (
                source + '\nHKR,Parameters,CuMode,0x00010001,40\n',
                source + '\nHKR,Parameters\\DefaultsV2,CuMode,0x00010001,40\n',
                source.replace('HKR,Parameters\\DefaultsV2,CuMode,0x00010001,24',
                               'HKR,Parameters\\DefaultsV2,CuMode,0x00010001,40'),
            ):
                self.assertNotEqual(source, change)
                inf.write_text(change, encoding='ascii')
                self.assertTrue(g.check(inf, defaults))

    def test_release_refuses_lab_recording(self):
        source = (REPO / 'driver/kmd/bc250kmd.inf').read_text(encoding='ascii')
        defaults = REPO / 'tools/release/installer/registry-defaults.json'
        with tempfile.TemporaryDirectory(dir=OUT) as directory:
            inf = Path(directory) / 'candidate.inf'
            for root, name, tokens in (
                ('HKR', 'LabAccessRecord', ''),
                ('HKR', '"LabAccess"\\\n "Record"', ''),
                ('HKR', '"Lab"\\\n "Access"\\\n "Record"', ''),
                ('HKR', '"LabAccess"\\\n ""Record', ''),
                ('HKR', '%Switch%', '"Switch"=LabAccessRecord'),
                ('HKR', '%Switch%', 'S"wit"ch=LabAccessRecord'),
                ('HKR', '%Switch%', 'Switch="LabAccess"\\\n "Record"'),
                ('HKR', '%A=B%', '"A=B"=LabAccessRecord'),
                ('HKR', 'LabAccess' + '\\' * 2 + '\n Record', ''),
                ('HKR', 'LabAccess' + '\\ \t\\' + ' ; comment\n Record', ''),
                ('HKR', 'LabAccess' + '\\' * 6 + '\n Record', ''),
                ('HKR', 'Lab"Access"Record', ''),
                ('HKR', 'Lab""AccessRecord', ''),
                ('HKR', 'LabAccess"Record"', ''),
                ('HKR', '%Selector%', 'Selector=LabAccess' + '\\' * 2 + '\n Record'),
                ('HKR', '%Selector%', 'Selector=LabAccess"Record"'),
                ('hkr', '\t"labaccessrecord"  ', ''),
                ('HKR', 'LabAccess\\\n  Record', ''),
                ('HKR', '%First%Record', 'First="LabAccess"'),
                ('HKR', '"%Selector%"', 'Selector="LabAccessRecord"'),
                ('HKLM', 'Lab%Middle%Record', 'Middle=Access'),
                ('%Root%', '%Selector%', 'Root=HKR\nSelector=LabAccessRecord'),
            ):
                with self.subTest(root=root, name=name):
                    line = root + r',Parameters\DefaultsV2,' + name + ',0x00010001,1'
                    inf.write_text(source + '\n[Test]\n' + line + '\n[Strings]\n' + tokens + '\n', encoding='ascii')
                    self.assertTrue(any('lab recording only' in msg for msg in g.check(inf, defaults)))

    def test_lab_registry_comment_characters(self):
        row = r'HKR,Parameters\DefaultsV2,"LabAccessRecord",0x00010001,1'
        other = row.replace("LabAccessRecord", "LabAccessOther")
        for end in ("\r\n", "\n", "\r"):
            for char in ("\v", "\f", "\x1c", "\x1d", "\x1e", " "):
                with self.subTest(end=end, char=char):
                    comment = "[Probe]" + end + "; comment" + char
                    active = comment + "Path\\" + end + row + end
                    inactive = comment + row + end + other + end
                    self.assertEqual(list(g.lab_record_lines(active)), [3])
                    self.assertEqual(list(g.lab_record_lines(inactive)), [])

    def test_lab_registry_strings_sections(self):
        # A service section can have a Strings. prefix and an unrelated DisplayName.
        row = r'HKR,Parameters\DefaultsV2,%DisplayName%,0x00010001,1'
        for section in ('Strings.Settings', 'Strings.1', 'Strings.0x09', 'Strings.04091',
                        'Strings.0409.Settings', 'Strings.0409', 'sTrInGs.0c0A'):
            with self.subTest(section=section):
                text = ('[Strings]\nDisplayName=Allowed\n[' + section + ']\n'
                        'DisplayName="LabAccessRecord"\n[Probe]\n' + row + '\n')
                expected = [6] if section in ('Strings.0409', 'sTrInGs.0c0A') else []
                self.assertEqual(list(g.lab_record_lines(text)), expected)
                literal = text.replace('%DisplayName%', 'LabAccessRecord')
                self.assertEqual(list(g.lab_record_lines(literal)), [6])

    def test_lab_registry_section_names(self):
        source = (REPO / 'driver/kmd/bc250kmd.inf').read_text(encoding='ascii')
        defaults = REPO / 'tools/release/installer/registry-defaults.json'
        with tempfile.TemporaryDirectory(dir=OUT) as directory:
            inf = Path(directory) / 'candidate.inf'
            for section in ("Strings.Settings", "Strings.0789", r"Capture\;X", r"Strings.Capture\;X"):
                with self.subTest(section=section):
                    text = source + '\n[Service]\nAddReg="' + section + '"\n[' + section + ']\n'
                    row = r'HKR,Parameters\DefaultsV2,"LabAccessRecord",0x00010001,1'
                    inf.write_text(text + row + "\n", encoding="ascii")
                    self.assertTrue(any("lab recording only" in msg for msg in g.check(inf, defaults)))
                    other = row.replace("LabAccessRecord", "LabAccessOther")
                    self.assertEqual(list(g.lab_record_lines(text + other)), [])

    def test_lab_switch_name_is_an_exact_field(self):
        for text in (
            '; HKR,Parameters,LabAccessRecord,0x00010001,1',
            'HKR,Parameters,"LabAccessRecord ",0x00010001,1',
            'HKR,Parameters,"LabAccess,Record",0x00010001,1',
            'HKR,Parameters,Lab"Access "Record,0x00010001,1',
            'HKR,Parameters,Lab"Access,Name"Record,0x00010001,1',
            'HKR,Parameters,Lab"Access;Name"Record,0x00010001,1',
            'HKR,Parameters,"LabAccess\\Record",0x00010001,1',
            'HKR,Parameters,"LabAccess""Record",0x00010001,1',
            'HKR,Parameters,%%Switch%%,0,1\n[Strings]\nSwitch=LabAccessRecord',
            'HKR,Parameters,XLabAccessRecord,0x00010001,1',
            'HKR,Parameters,Note,0,"LabAccessRecord"',
            'HKR,Parameters,Note,0,"data; HKR,Parameters,LabAccessRecord"',
            'HKR,Parameters,%Tag%,0,1\n[Strings]\nTag="""LabAccessRecord"""',
        ):
            with self.subTest(text=text):
                self.assertEqual(list(g.lab_record_lines(text)), [])

    def test_the_repository_agrees(self):
        defaults = REPO / "tools" / "release" / "installer" / "registry-defaults.json"
        infs = g.release_infs(REPO)
        self.assertGreaterEqual(len(infs), 2)
        for inf in infs:
            with self.subTest(inf=inf.name):
                self.assertEqual([], g.check(inf, defaults))

    def test_the_repository_inf_keeps_crlf(self):
        # The gate reads the INF as text; the file itself must stay CRLF, or the release's Reboot
        # directive and Inf2Cat work on a file Windows does not accept as an INF.
        for inf in g.release_infs(REPO):
            with self.subTest(inf=inf.name):
                data = inf.read_bytes()
                self.assertEqual(data.count(b"\n"), data.count(b"\r\n"))


if __name__ == "__main__":
    unittest.main()
