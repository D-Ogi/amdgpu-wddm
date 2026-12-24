# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Self-test of the delegate-scope gate (tools/quality/check-delegate-scope.ps1).

    python -m unittest discover -s tools/quality      # the 'quality-controls' gate of quick.ps1

The first negative control is the defect this gate exists for, in the shape it had in the installer: the stage
signature verifier that New-LiveStageSignatureVerifier returned read the function's $fwProv, C# called it after the
function had returned, and the read found $null. The others are a name that differs only in case, a function inside a
function, a cast callback that a .NET method calls at once (a cast block is reported whenever C# calls it), and the
three places without a cast where a block is kept for a later call: a constructor argument, an assignment to a member
and an argument of New-Object. The positive controls are the forms that must not be reported: the block's own
parameters and variables, automatic and scoped variables, a block at the top level of a script, a closure, a block that
stays a ScriptBlock, and a block that a method call converts and runs before it returns.
"""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

REPO = Path(__file__).resolve().parents[2]
GATE = REPO / "tools" / "quality" / "check-delegate-scope.ps1"
PWSH = shutil.which("pwsh")

# Each file must give exactly one ERROR line that matches its pattern.
FAILS = {
    "stage-verifier": (
        "function New-LiveStageSignatureVerifier {\n"
        "    param($FirmwareProvider = $null)\n"
        "    $fwProv = $FirmwareProvider\n"
        "    $fn = [Func[string, string]]{\n"
        "        param([string]$stageFilePath)\n"
        "        $db = $fwProv.Read('db')\n"
        "        return $stageFilePath\n"
        "    }\n"
        "    return $fn\n"
        "}\n",
        r":6: ERROR delegate \[Func\[string,string\]\] block of function New-LiveStageSignatureVerifier reads \$fwProv"),
    "other-case": ("function New-Reader {\n    $Status = 'ok'\n    return [Func[string]]{ $status }\n}\n",
                   r":3: ERROR delegate \[Func\[string\]\] block of function New-Reader reads \$status"),
    "nested-function": ("function Outer {\n    function Inner {\n        $kept = 1\n        [Action]{ Write-Host $kept }\n    }\n}\n",
                        r":4: ERROR delegate \[Action\] block of function Inner reads \$kept"),
    "called-at-once": ("function New-Package {\n    $pinned = 'x'\n"
                       "    [regex]::Replace('a', 'a', [Text.RegularExpressions.MatchEvaluator] { param($m) $pinned })\n}\n",
                       r":3: ERROR delegate \[Text\.RegularExpressions\.MatchEvaluator\] block of function New-Package reads \$pinned"),
    "constructor": ("function New-Runner {\n    $exe = 'bcdedit.exe'\n"
                    "    return [Demo.Runner]::new({ param($a) & $exe $a })\n}\n",
                    r":3: ERROR delegate constructor argument of \[Demo\.Runner\]::new block of function New-Runner reads \$exe"),
    "member": ("function Set-Hook($Target) {\n    $limit = 3\n    $Target.Callback = { param($n) $n -lt $limit }\n}\n",
               r":3: ERROR delegate assigned to \$Target\.Callback block of function Set-Hook reads \$limit"),
    "new-object": ("function New-Worker {\n    $job = 'x'\n    New-Object Threading.Thread({ Write-Host $job })\n}\n",
                   r":3: ERROR delegate argument of New-Object block of function New-Worker reads \$job"),
}
# These must give no ERROR line.
PASSES = {
    "own-variables": ("function New-Runner {\n"
                      "    $fn = [Func[string, string]]{\n"
                      "        param([string]$arguments)\n"
                      "        $parts = @()\n"
                      "        foreach ($m in [regex]::Matches($arguments, '\\S+')) { $parts += $m.Value }\n"
                      "        [int]$count = $parts.Count\n"
                      "        $parts | ForEach-Object { $_ } | Out-Null\n"
                      "        return \"$count $($matches) $env:TEMP $script:Mode $global:Seen\"\n"
                      "    }\n"
                      "    return $fn\n"
                      "}\n"),
    "top-level": "$kept = 1\n$f = [Func[int]]{ $kept }\n$f.Invoke()\n",
    "closure": "function New-Captured {\n    $kept = 1\n    return [Func[int]]({ $kept }.GetNewClosure())\n}\n",
    "scriptblock-cast": "function New-Block {\n    $kept = 1\n    return [scriptblock]{ $kept }\n}\n",
    "method-argument": "function Set-Pin($Text) {\n    $pin = 'x'\n    return [regex]::Replace($Text, 'a', { param($m) $pin })\n}\n",
}


@unittest.skipUnless(PWSH, "pwsh is not on PATH")
class DelegateScopeGate(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="delegate-scope-"))

    def tearDown(self):
        shutil.rmtree(self.tmp, ignore_errors=True)

    def run_gate(self, files, *extra):
        r = subprocess.run([PWSH, "-NoProfile", "-File", str(GATE), *map(str, files), *extra],
                           capture_output=True, text=True, timeout=300)
        return r.returncode, r.stdout + r.stderr

    def write(self, cases):
        paths = {}
        for name, text in cases.items():
            p = self.tmp / f"{name}.ps1"
            p.write_text(text, encoding="utf-8")
            paths[name] = p
        return paths

    def test_planted_blocks(self):
        fails, passes = self.write({k: v[0] for k, v in FAILS.items()}), self.write(PASSES)
        code, out = self.run_gate([*fails.values(), *passes.values()])
        self.assertEqual(code, 1, out)
        errors = [l for l in out.splitlines() if " ERROR " in l]
        self.assertEqual(len(errors), len(FAILS), out)
        for name, (_, pattern) in FAILS.items():
            hits = [l for l in errors if l.startswith(str(fails[name]))]
            self.assertEqual(len(hits), 1, f"{name}: {out}")
            self.assertRegex(hits[0], pattern)
        for name, path in passes.items():
            self.assertFalse([l for l in errors if l.startswith(str(path))], f"{name}: {out}")
        code, out = self.run_gate(passes.values())
        self.assertEqual(code, 0, out)
        self.assertRegex(out, r"check-delegate-scope: 5 file\(s\), 1 delegate block\(s\) inside functions, 0 error\(s\)")

    def test_a_file_that_does_not_parse_is_an_error(self):
        code, out = self.run_gate(self.write({"broken": "function Ok {\n"}).values())
        self.assertEqual(code, 1, out)
        self.assertRegex(out, r"ERROR parse ")

    def test_a_missing_file_is_exit_2(self):
        code, out = self.run_gate([self.tmp / "absent.ps1"])
        self.assertEqual(code, 2, out)
        self.assertIn("no file", out)


if __name__ == "__main__":
    unittest.main()
