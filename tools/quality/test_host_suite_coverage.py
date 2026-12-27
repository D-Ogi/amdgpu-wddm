# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The coverage rule for the Python tests in quick.ps1 (host-suite-coverage), with planted faults.

The test takes the real scriptblock of the row out of quick.ps1 and runs it on changed copies of that file. Each copy
stops one test from running, or hides a command from the rule. The rule must refuse every one of them.
"""
import json
import os
import pathlib
import subprocess
import tempfile
import unittest

REPO = pathlib.Path(__file__).resolve().parents[2]
QUICK = REPO / 'tools' / 'quality' / 'quick.ps1'

LOOP = '& python -B -m unittest discover -s "$repo\\$suite"; if('
PATTERN = "-p 'test_write_umd_config.py'"
PATH = '& python -I -B "$repo\\tools\\trace\\test_inventory_pair.py"'
ENTRY = "'tools\\fwinfo',"

# Name, the text, the text in its place, and a part of the message that the rule must give.
FAULTS = [
    ('an entry of the list is removed', ENTRY, '', 'tools/fwinfo/test_fwinfo.py'),
    ('an entry of the list is a comment', ENTRY, '<#' + ENTRY + '#>', 'tools/fwinfo/test_fwinfo.py'),
    ('the loop runs nothing', LOOP, "Write-Output 'disabled'; if(", 'tools/fwinfo/test_fwinfo.py'),
    ('the command of the loop is a comment', LOOP, "Write-Output 'disabled' <#" + LOOP[:-5] + '#>; if(',
     'tools/fwinfo/test_fwinfo.py'),
    ('the loop has a pattern', LOOP, LOOP[:-5] + " -p 'test_missing*.py'; if(", 'a form that this rule does not read'),
    ('the loop does not look at the result', LOOP, LOOP[:-3] + '$null=(', 'a form that this rule does not read'),
    ('a pattern names no test', PATTERN, "-p 'test_missed.py'", 'tools/build/test_write_umd_config.py'),
    ('a pattern has no quotes', PATTERN, '-p test_missed.py', 'a form that this rule does not read'),
    ('a pattern has other options after it', PATTERN, PATTERN + ' -k nothing', 'a form that this rule does not read'),
    ('a test started by its path is a comment', PATH, '<# ' + PATH + ' #>', 'tools/trace/test_inventory_pair.py'),
    ('a path is only named', PATH, PATH.replace('& python -I -B', 'Write-Output'), 'tools/trace/test_inventory_pair.py'),
]

RUN = r'''
param($Repo,$Cases)
$ErrorActionPreference='Stop'
$repo=$Repo
$ast=[Management.Automation.Language.Parser]::ParseFile("$repo\tools\quality\quick.ps1",[ref]$null,[ref]$null)
$rows=@($ast.FindAll({param($n) $n -is [Management.Automation.Language.CommandAst] -and $n.GetCommandName() -eq 'Check' -and
 $n.CommandElements[1].Value -eq 'host-suite-coverage'},$true))
if($rows.Count -ne 1){throw "rows: $($rows.Count)"}
$body=$rows[0].CommandElements[2].ScriptBlock.Extent.Text
$action=[scriptblock]::Create($body.Substring(1,$body.Length-2).Replace('$PSCommandPath','$quickPath'))
$out=@(foreach($quickPath in @(Get-ChildItem -LiteralPath $Cases -Filter *.ps1 | Sort-Object Name | ForEach-Object FullName)) {
 try { @{case=[IO.Path]::GetFileNameWithoutExtension($quickPath);ok=$true;text="$(& $action)"} }
 catch { @{case=[IO.Path]::GetFileNameWithoutExtension($quickPath);ok=$false;text="$($_.Exception.Message)"} }
})
ConvertTo-Json -InputObject $out -Compress
'''


class CoverageRuleTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        text = QUICK.read_bytes().decode('utf-8')
        with tempfile.TemporaryDirectory(dir=os.environ.get('BC250_TEST_OUT')) as folder:
            cases = pathlib.Path(folder) / 'cases'
            cases.mkdir()
            (cases / '00.ps1').write_bytes(text.encode('utf-8'))
            for number, (name, old, new, _) in enumerate(FAULTS, 1):
                if text.count(old) != 1:
                    raise AssertionError(f'{name}: the text is there {text.count(old)} times')
                (cases / f'{number:02}.ps1').write_bytes(text.replace(old, new).encode('utf-8'))
            script = pathlib.Path(folder) / 'run.ps1'
            script.write_text(RUN, encoding='utf-8')
            done = subprocess.run(['pwsh', '-NoProfile', '-NonInteractive', '-File', str(script), str(REPO), str(cases)],
                                  capture_output=True, text=True, encoding='utf-8', timeout=300)
        if done.returncode:
            raise AssertionError(done.stdout + done.stderr)
        cls.results = {int(r['case']): r for r in json.loads(done.stdout)}

    def test_the_file_as_it_is_passes(self):
        self.assertTrue(self.results[0]['ok'], self.results[0]['text'])
        self.assertIn('unittest files, all run', self.results[0]['text'])

    def test_each_planted_fault_is_refused(self):
        self.assertEqual(len(self.results), len(FAULTS) + 1)
        for number, (name, _, _, message) in enumerate(FAULTS, 1):
            with self.subTest(name):
                self.assertFalse(self.results[number]['ok'], self.results[number]['text'])
                self.assertIn(message, self.results[number]['text'])


if __name__ == '__main__':
    unittest.main()
