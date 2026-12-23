# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Offline host tests of the lab game runner: the game profiles, and the session rules the runner carries.

    python -m unittest discover -s tools/win/lab-runner

Nothing here starts a process, reads a game file or reaches the lab. The profile loader of the trial kit lives in
the workspace scratch directory, so these tests read the profiles directly and check the fields the runner uses.
"""
import importlib.util
import json
import re
import shutil
import subprocess
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
PROFILES = sorted((HERE / 'profiles').glob('*.json'))
RUNTIME = (HERE / 'game-runtime.ps1').read_text(encoding='utf-8', errors='replace')
STREAM = (HERE / 'kmdlog-stream.ps1').read_text(encoding='utf-8', errors='replace')
WORLD_RULE = (HERE / 'etw/world-rule.ps1').read_text(encoding='utf-8', errors='replace')
# Where the stream's polling loop begins. Everything after it runs every interval of a game session.
STREAM_LOOP = 'while($timer.Elapsed.TotalSeconds -lt $streamLimit'

# What a profile may ask of the M14.1 application router, and how a session treats the game's own settings.
ROUTERS = {'allow', 'not-allow', 'unchecked'}
POLICIES = {'untouched', 'record', 'backup-restore'}
# An interactive game session runs at most 1200 s (2026-10-01).
SESSION_BOUND = 1200
# No FSR and no dynamic resolution in a measured session (2026-10-01).
UPSCALER = re.compile(r'\b(fsr|dlss|xess|fidelityfx|dynamicres|resolutionscale|upscal)', re.I)
# Before readiness the channel takes only these keys (scan codes Space, Esc, Enter), and an intro skip presses one.
INTRO_KEYS = {'39', '01', '1C'}


class Profiles(unittest.TestCase):
    def test_profiles_exist(self):
        self.assertTrue(PROFILES, 'no game profile in profiles/')

    def test_every_profile_names_what_a_session_needs(self):
        for path in PROFILES:
            with self.subTest(profile=path.name):
                p = json.loads(path.read_text(encoding='utf-8'))
                self.assertEqual(p['schema'], 1)
                self.assertEqual(p['id'], path.stem, 'the id is the file name')
                self.assertIsInstance(p['app_id'], int)
                self.assertIn(p['api'], p['apis'], 'the default API must be one of the profile APIs')
                for name, api in p['apis'].items():
                    self.assertIn(api['router'], ROUTERS, name)
                    self.assertTrue(api['witness']['module'], name + ': the module a session must witness')
                    self.assertTrue(api['witness']['sha256'], name + ': staged, release or an exact hash')
                self.assertTrue(p['steam']['library'] and p['steam']['install_dir'])
                self.assertTrue(p['executable']['image'].lower().endswith('.exe'))
                self.assertTrue(p['processes']['main'])
                self.assertTrue(p['processes']['renderers'])
                self.assertIn(p['readiness']['mode'], {'generic', 'witcher3-menu'})
                self.assertTrue(p['modules'], 'the modules the runner reads from the running game')
                self.assertIn(p['settings']['policy'], POLICIES)
                self.assertTrue(p['events_filter'])

    def test_an_intro_skip_presses_an_intro_key_within_its_bounds(self):
        for path in PROFILES:
            skip = json.loads(path.read_text(encoding='utf-8'))['readiness'].get('intro_skip')
            if skip is None:
                continue
            with self.subTest(profile=path.name):
                self.assertIn(skip['key'], INTRO_KEYS, 'the channel takes no other key before readiness')
                self.assertTrue(2 <= skip['every_seconds'] <= 30)
                self.assertTrue(0 <= skip['after_window_seconds'] <= 120)
                self.assertTrue(1 <= skip['max_presses'] <= 100)

    def test_the_witcher3_profile_skips_its_intro_with_space(self):
        # b29 native-caps549: the intro video waited for Space from about 78 s to 183 s after the launch.
        profile = json.loads((HERE / 'profiles/witcher3.json').read_text(encoding='utf-8'))
        self.assertEqual(profile['readiness']['intro_skip']['key'], '39')

    def test_no_session_exceeds_the_owners_bound(self):
        for path in PROFILES:
            with self.subTest(profile=path.name):
                seconds = json.loads(path.read_text(encoding='utf-8'))['session']['default_seconds']
                self.assertIsInstance(seconds, int)
                self.assertGreaterEqual(seconds, 60)
                self.assertLessEqual(seconds, SESSION_BOUND)


class SessionRules(unittest.TestCase):
    """The two rules a measured session must keep. Both are project decisions, not tuning."""

    def test_the_thermal_stop_reads_the_levels_of_the_one_definition(self):
        # BD-376: the levels come from thermal-levels.json beside the script (tools/win/lab-thermal), never from
        # a number in the script. The hold starts at stop_held_c, the stop is stop_held_s of it or stop_at_once_c.
        self.assertIn("Join-Path $d 'thermal-levels.json'", RUNTIME)
        self.assertIn("'bc250.lab-thermal-levels.v1'", RUNTIME)
        self.assertRegex(RUNTIME, r'if\(\$temp\s+-ge\s+\$thermal\.stop_held_c\)\{if\(!\$hotSince\)')
        self.assertRegex(RUNTIME, r'\$temp\s+-ge\s+\$thermal\.stop_at_once_c\s+-or\s+'
                                  r'\$hotSeconds\s+-ge\s+\$thermal\.stop_held_s')
        self.assertRegex(RUNTIME, r"stop_reason\s*=\s*'thermal'")

    def test_a_session_starts_only_below_the_measured_start_line(self):
        self.assertRegex(RUNTIME, r'temperature_before\s+-ge\s+\$thermal\.measured_start_below_c\)\{throw')
        self.assertRegex(RUNTIME, r"Gate 'temperature' \(\$tempNow -ge 0 -and \$tempNow -lt "
                                  r"\$thermal\.measured_start_below_c\)")

    def test_an_unreadable_temperature_does_not_clear_the_hot_run(self):
        # A failed read is -1, never a temperature: only a readable sample below stop_held_c ends the hot stretch.
        self.assertRegex(RUNTIME, r'elseif\(\$temp\s+-ge\s+0\)\{\$hotSince=\$null\}')

    def test_every_temperature_note_says_which_source_answered(self):
        # BD-062: the runner reads the temperature through the KMD client and falls back to the overlay. The
        # driver reports the same version with and without the fix, so only the session's own evidence can say
        # which path produced a number. Both branches set the source, and no note credits the client blindly.
        self.assertIn("$script:TempSource='clock-read'", RUNTIME, 'the client branch names no source')
        self.assertIn("$script:TempSource='overlay'", RUNTIME, 'the overlay branch names no source')
        self.assertIn('$result.temperature_source=$script:TempSource', RUNTIME,
                      'the result record carries no temperature source')
        self.assertIn(" tsrc='+$script:TempSource", RUNTIME, 'a sample note without its temperature source')
        self.assertNotRegex(RUNTIME, r"temperature_before '\+\$result\.temperature_before\+' through '\+\$script:ClockCli",
                            'a note that credits the client whichever source answered')
        for note in re.findall(r"'(?:tctl|temperature_before|temperature_after) .*?through '\+([^+\n]+)", RUNTIME):
            self.assertIn('Temp-Where', note, 'a temperature note must name the source that answered')

    def test_the_walk_marker_says_whether_anything_verified_the_world(self):
        # BD-107, and H1 of the 2026-10-10 audit: the marker that opens ETW measurement window B must say what
        # verified the world. This copy of the runner has no telemetry rule, so only the operator's explicit mark
        # may write the verified form; the automatic walk and an input command write the unverified one. The
        # grammar itself lives in etw/world-rule.ps1, and the two files must agree on its words.
        verified = re.search(r"\$script:Bc250WorldMarkerVerified = '(.+)'", WORLD_RULE)
        unverified = re.search(r"\$script:Bc250WorldMarkerUnverified = '(.+)'", WORLD_RULE)
        self.assertTrue(verified and unverified, 'etw/world-rule.ps1 no longer names the two marker forms')
        states = {'world verified: ': verified.group(1), 'world unverified: ': unverified.group(1)}
        for state, pattern in states.items():
            self.assertIn(state, pattern, 'the rule and the runner must spell the same state')
        # Every marker the runner writes, as the note's own string literal.
        markers = re.findall(r"'walk '\+\$t\+'s: start([^']*)'", RUNTIME)
        self.assertTrue(markers, 'the runner writes no walk marker any more')
        for marker in markers:
            if marker == ' (':
                continue    # built from a reason variable, checked below
            self.assertRegex(marker, r' \((world verified|world unverified): ',
                             'a walk marker without a world state')
        self.assertIn("'walk '+$t+'s: start (world unverified: no telemetry rule in this runner", RUNTIME,
                      'the automatic walk must mark its world unverified')
        self.assertIn("'world verified: operator mark'", RUNTIME, 'the operator mark is the one verified world here')
        self.assertNotRegex(RUNTIME, r"'walk '\+\$t\+'s: start'",
                            'a bare marker: the ETW capture must not read this as a verified world')

    def test_the_world_rule_resets_its_band_across_a_sampler_gap(self):
        # H2: the held band was counted in samples only, so two ends of a five-minute hole became a 300 s band.
        self.assertRegex(WORLD_RULE, r'\[double\]\$MaxGapSeconds = 5')
        self.assertIn('if ($step -gt $MaxGapSeconds) { $gap = [Math]::Round($step, 1); break }', WORLD_RULE)
        self.assertIn('-MaxGapSeconds $MaxGapSeconds', WORLD_RULE, 'the file reader must pass the gap bound on')

    def test_no_profile_asks_for_an_upscaler_or_dynamic_resolution(self):
        for path in PROFILES:
            with self.subTest(profile=path.name):
                p = json.loads(path.read_text(encoding='utf-8'))
                arguments = [p['steam'].get('arguments', ''), p['executable'].get('direct_arguments', '')]
                arguments += [api.get('arguments', '') for api in p['apis'].values()]
                for value in arguments:
                    self.assertNotRegex(value or '', UPSCALER, 'no FSR or dynamic resolution in a measured session')

    def test_the_input_server_keeps_the_game_session_bound(self):
        for name in ('input/input-server.ps1', 'input/start-input.ps1'):
            with self.subTest(script=name):
                text = (HERE / name).read_text(encoding='utf-8', errors='replace')
                self.assertIn('[Math]::Min([Math]::Max($Seconds, 10), 1200)', text)


class BeforeReadiness(unittest.TestCase):
    """The channel before readiness. intro-skip-check.ps1 runs the functions themselves under Windows PowerShell
    5.1; these tests hold the key list and the world-mark refusal in the text of the script."""

    def test_the_channel_takes_only_space_esc_and_enter_before_readiness(self):
        keys = re.search(r"\$script:PreReadyKeys=@\(([^)]*)\)", RUNTIME)
        self.assertTrue(keys, 'the list of the keys before readiness is gone')
        self.assertEqual({key.strip().strip("'") for key in keys.group(1).split(',')}, INTRO_KEYS)
        self.assertIn('$bad=PreReady-Refusal $actions', RUNTIME, 'Control-Step no longer checks before readiness')

    def test_a_world_mark_is_refused_before_readiness(self):
        self.assertIn("if($a -match '^(world|note:world)$'){return $a}", RUNTIME)


class LogStream(unittest.TestCase):
    """How kmdlog-stream.ps1 reads the KMD log ring during a session. `log summary` is BC250_ESCAPE_LOG_SUMMARY,
    which the driver answers only with HardwareAccess: a Level Two escape, so dxgkrnl suspends the GPU scheduler
    for up to one VSync around it (measured cost of such a poll: a 300 ms stall every 5.4 s). It carries the WDDM,
    DPM, interop and OTG tables, which are worth having once at the start of a session and never on a schedule."""

    def test_the_loop_asks_for_no_summary(self):
        at = STREAM.find(STREAM_LOOP)
        self.assertGreater(at, 0, 'the polling loop of kmdlog-stream.ps1 was not found')
        self.assertNotIn('log summary', STREAM[at:],
                         'no LOG_SUMMARY escape from the stream loop: it runs every 500 ms of a game session')
        self.assertIn("Read-KmdLog -From 0", STREAM[at:])

    def test_the_loop_starts_no_process(self):
        # BD-051: the clock and the log ring come from the in-process reader; the CLI runs once, before the loop.
        at = STREAM.find(STREAM_LOOP)
        self.assertNotIn('Run-Bounded', STREAM[at:], 'a process start in the stream loop (BD-051)')
        self.assertIn("Read-KmdLog -From ([uint32]$next)", STREAM[at:])
        self.assertIn('Read-KmdClock', STREAM[at:])
        self.assertIn(". (Join-Path $d 'kmd-reader.ps1')", STREAM[:at])

    def test_one_summary_before_the_loop(self):
        at = STREAM.find(STREAM_LOOP)
        self.assertEqual(STREAM[:at].count("'log summary'"), 1,
                         'exactly one LOG_SUMMARY escape per session, before the loop')


class Environment(unittest.TestCase):
    """Per-trial variables and the Steam route (GitHub #42 / BD-158).

    The runner sets its variables in its own process. A Steam-started game inherits the Steam client's environment,
    not the runner's, so trials 586-588 recorded pso_log true and produced no PSO log at all. The runner must now
    resolve delivery before the launch and record it per variable.
    """

    def test_every_per_trial_variable_is_in_the_delivery_plan(self):
        # A variable added later must join the plan, or its trials silently measure nothing again.
        for name in ('AMDGPU_WDDM_D3D12_EXPERIMENT', 'AMDGPU_WDDM_VKD3D_PSO_LOG', 'RADV_PERFTEST',
                     'MESA_SPIRV_FAIL_DUMP_PATH', 'VKD3D_SHADER_DUMP_PATH'):
            with self.subTest(variable=name):
                self.assertIn(f"$envPlan['{name}']", RUNTIME, f'{name} is set but never enters $envPlan')

    def test_the_result_records_delivery_per_variable(self):
        for field in ('$result.env_requested', '$result.env_armed', '$result.env_delivery'):
            self.assertIn(field, RUNTIME, f'{field} must be in the result record')

    def test_an_undeliverable_armed_variable_stops_the_trial(self):
        self.assertIn('Steam environment not delivered', RUNTIME,
                      'a foreign Steam client with an armed variable must throw a named reason')

    def test_the_runner_never_stops_a_steam_client_it_did_not_start(self):
        # The client may belong to a person at the lab or another session: the runner starts one, never stops one.
        for forbidden in ('-shutdown', 'Stop-Process -Name steam', "Stop-Process -Name 'steam'"):
            with self.subTest(call=forbidden):
                self.assertNotIn(forbidden, RUNTIME)


class Sources(unittest.TestCase):
    def test_every_script_compiles(self):
        # A syntax error in a host tool must fail the gate, not the next session that calls it.
        for path in sorted(HERE.rglob('*.py')):
            with self.subTest(script=path.name):
                compile(path.read_text(encoding='utf-8'), str(path), 'exec')

    def test_every_powershell_script_parses(self):
        # The same rule for the scripts that actually run the session: a syntax error must fail here, not on the lab.
        # Skipped where no PowerShell is installed (the gate still runs on the lab host and on this workstation).
        shell = shutil.which('pwsh') or shutil.which('powershell')
        if not shell:
            self.skipTest('no PowerShell on this host')
        for path in sorted(HERE.rglob('*.ps1')):
            with self.subTest(script=path.name):
                probe = (
                    "$e=$null;"
                    f"$null=[System.Management.Automation.Language.Parser]::ParseFile('{path}',[ref]$null,[ref]$e);"
                    "if($e){$e|ForEach-Object{$_.Extent.StartLineNumber.ToString()+': '+$_.Message};exit 1}"
                )
                done = subprocess.run([shell, '-NoProfile', '-NonInteractive', '-Command', probe],
                                      capture_output=True, text=True, timeout=120)
                self.assertEqual(done.returncode, 0, f'{path.name} does not parse:\n{done.stdout}{done.stderr}')


class Screenshots(unittest.TestCase):
    def test_lab_screenshots_land_outside_this_repository(self):
        # The lab screen also shows game content; its images never enter the repository (2026-10-01).
        spec = importlib.util.spec_from_file_location('lab_runner_inp', HERE / 'input/inp.py')
        inp = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(inp)
        self.assertFalse(str(inp.SHOTS).startswith(str(HERE.parents[2])),
                         'BC250_SHOTS_DIR must stay outside the repository')


if __name__ == '__main__':
    unittest.main()
