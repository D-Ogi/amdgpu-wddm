# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""From KMD 0.7.184.1 the driver answers two escapes with NoAdapterSynchronization alone, so that a lab sampler's
reads no longer take the adapter lock a running game waits on: BC250_ESCAPE_GET_LOG and
BC250_ESCAPE_GET_PAGING_JOURNAL. The driver lists them in display.c (SoftwareReadEscape), and bc250kmd_cli lists the
commands it sends that way in SoftwareRead(). This test parses both lists and fails if they drift apart, if
LOG_SUMMARY (which walks state a stop frees and reads display registers) joins either, if the driver stops
insisting on HardwareAccess for the summary, or if a log or journal read in the CLI bypasses the read path.

From 0.7.185.1 it also holds BC250_ESCAPE_RUN_DPM_TUNE (the DPM governor's runtime thresholds and floor) to the same
rule as RUN_DPM: display.c hands on the exact size and the flag word, ahead of its NoAdapterSynchronization refusal,
and the CLI builds the request in one place and sends it that way. What the driver then does with every flag word, size,
operation and caller is in driver/kmd/test/dpm_request_test.c, which builds the actual handlers.

From 0.7.213.1 the four escapes that had no gate here get one, as a table of what every operation admits and what it
refuses (FlagContractTest): BC250_ESCAPE_RUN_HWMON (27), BC250_ESCAPE_RUN_DPM_CURVE (28), BC250_ESCAPE_RUN_CPU (29)
and BC250_ESCAPE_RUN_START_HEALTH (21). BC250_ESCAPE_RUN_FAN (30), the case fan control, has the plain software
gate for every operation: its writes leave a request for the governor thread and touch no port. The product rule behind the table: no shipped component sends HardwareAccess
on a repeating schedule, and no HardwareAccess escape holds the GPU scheduler across a registry flush. So
RUN_START_HEALTH's CONFIRM and RUN_CPU's KEEP, which write the registry and touch no register, moved to
NoAdapterSynchronization and keep their old word admitted for one release; RUN_CPU's other writes send mailbox
messages and stay HardwareAccess. The schedule rule has no exception left: the last one was the overlay's graphics
panel, which polled `log summary only` every 5 s and now reads the ring with `log 0` and asks for a summary only
when an operator does (tools/win/bc250mon/src/GraphicsPipelineProvider.cs). The client
half of that move is pinned here as well (LEGACY_RETRIES): a driver up to 0.7.212 refuses the new word, so every
sender of those two operations sends the request once more with the old word and remembers it for the process, which
is what keeps a start confirmed and a CPU trial kept while a release defers the device restart (C57). The behavioural
half of the RUN_START_HEALTH contract, every operation against
every flag word, is in driver/kmd/test/start_health_test.c, which builds the actual handler.

    python -m unittest discover -s tools/win/bc250kmd_cli
"""

import os
import re
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
DISPLAY = os.path.join(HERE, "..", "..", "..", "driver", "kmd", "display.c")
DPM = os.path.join(HERE, "..", "..", "..", "driver", "kmd", "dpm.c")
CLI = os.path.join(HERE, "bc250kmd_cli.c")

SOFTWARE_READS = {"BC250_ESCAPE_GET_LOG", "BC250_ESCAPE_GET_PAGING_JOURNAL"}


def read(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


def switch_cases(source, function):
    """The case labels of the one switch in `function`, a static predicate that returns true for them."""
    body = re.search(r"static\s+\w+\s+" + function + r"\s*\([^)]*\)\s*\{(.*?)\n\}", source, re.S)
    assert body, f"{function} not found"
    switch = re.search(r"switch\s*\([^)]*\)\s*\{(.*?)default\s*:", body.group(1), re.S)
    assert switch, f"{function} has no switch with a default"
    return set(re.findall(r"case\s+(\w+)\s*:", switch.group(1)))


def driver_reads(display_source):
    return switch_cases(display_source, "SoftwareReadEscape")


def cli_reads(cli_source):
    return switch_cases(cli_source, "SoftwareRead")


def problems(display_source, cli_source):
    """Everything wrong with the pair of sources, as a list of sentences (empty when they agree)."""
    found = []
    try:
        driver = driver_reads(display_source)
    except AssertionError as e:
        driver = set()
        found.append(f"display.c: {e}")
    try:
        cli = cli_reads(cli_source)
    except AssertionError as e:
        cli = set()
        found.append(f"bc250kmd_cli.c: {e}")
    if driver != SOFTWARE_READS:
        found.append(f"display.c SoftwareReadEscape admits {sorted(driver)}, expected {sorted(SOFTWARE_READS)}")
    if cli != driver:
        found.append(f"bc250kmd_cli.c SoftwareRead {sorted(cli)} differs from display.c {sorted(driver)}")
    if "BC250_ESCAPE_LOG_SUMMARY" in driver | cli:
        found.append("LOG_SUMMARY must stay a HardwareAccess (Level Two) escape")
    # The software dispatch takes exactly NoAdapterSynchronization, nothing more.
    if not re.search(r"softwareRead\.NoAdapterSynchronization\s*=\s*1\s*;", display_source) or \
       not re.search(r"SoftwareReadEscape\(command\)\s*&&\s*Escape->Flags\.Value\s*==\s*softwareRead\.Value",
                     display_source):
        found.append("display.c: the software read is not tied to Flags.Value == {NoAdapterSynchronization}")
    # The summary keeps its own guard.
    if not re.search(r"summary\s*&&\s*\(\s*!Escape->Flags\.HardwareAccess\s*\|\|\s*"
                     r"Escape->Flags\.NoAdapterSynchronization\s*\)", display_source):
        found.append("display.c: LOG_SUMMARY is no longer refused without HardwareAccess")
    # Every log and journal read of the CLI goes through the read path, which picks the flags by command.
    for call in re.findall(r"SendEscape\w*\(BC250_DEFAULT_HWID,[^;]*;", cli_source):
        if re.search(r"\b(log|journal)\b", call) and not re.match(r"SendReadEscape|SendEscapeHeld", call):
            found.append(f"bc250kmd_cli.c: a log or journal read bypasses the read path: {call}")
    for name in ("SendReadEscape", "SendEscapeHeld"):
        if not re.search(r"\b" + name + r"\(BC250_DEFAULT_HWID,\s*\w+(->|\.)Command,", cli_source):
            found.append(f"bc250kmd_cli.c: {name} is not called with the request's own Command")
    return found


def function_body(source, name):
    """The body of a top-level C function definition (up to the first closing brace at column 0)."""
    match = re.search(r"^\w[^\n;]*\b" + name + r"\s*\([^)]*\)\s*\{(.*?)^\}", source, re.S | re.M)
    return match.group(1) if match else None


def dpm_tune_problems(display_source, cli_source):
    """KMD 0.7.185.1 BC250_ESCAPE_RUN_DPM_TUNE: display.c must reach the request ahead of its NoAdapterSynchronization
    refusal and hand on the exact size and the flag word; the CLI must send every tune request with that flag alone.
    Returns a list of sentences, empty when all of that holds."""
    found = []
    dispatch = re.search(r"if\s*\(\s*command\s*==\s*BC250_ESCAPE_RUN_DPM_TUNE\s*\)\s*\{(.*?)\}", display_source, re.S)
    refusal = display_source.find("data->Command!=BC250_ESCAPE_RUN_CLOCK")
    if not dispatch:
        found.append("display.c: no RUN_DPM_TUNE dispatch")
    else:
        if refusal < 0 or dispatch.start() > refusal:
            found.append("display.c: RUN_DPM_TUNE is dispatched after the NoAdapterSynchronization refusal")
        # Four exact sizes: ABI 4, ABI 3, ABI 2, and ABI 1 prefixes, and the size handed on to DpmTuneRequest.
        if not re.search(r"PrivateDriverDataSize\s*!=\s*sizeof\(BC250_ESCAPE_DPM_TUNE\)\s*&&\s*"
                         r"Escape->PrivateDriverDataSize\s*!=\s*BC250_DPM_TUNE_ABI3_SIZE\s*&&\s*"
                         r"Escape->PrivateDriverDataSize\s*!=\s*BC250_DPM_TUNE_ABI2_SIZE\s*&&\s*"
                         r"Escape->PrivateDriverDataSize\s*!=\s*BC250_DPM_TUNE_ABI1_SIZE\)", dispatch.group(1)) or \
           "Escape->Flags.Value" not in dispatch.group(1) or \
           not re.search(r"DpmTuneRequest\(device,[^;]*Escape->PrivateDriverDataSize,", dispatch.group(1)):
            found.append("display.c: RUN_DPM_TUNE dispatch without the exact size check or the flag word")
    query = function_body(cli_source, "TuneQuery")
    if query is None:
        found.append("bc250kmd_cli.c: TuneQuery not found")
    elif not re.search(r"SendEscapeFlags\(BC250_DEFAULT_HWID,\s*t,\s*size,\s*1,", query):
        found.append("bc250kmd_cli.c: TuneQuery does not send with NoAdapterSynchronization alone (softwareOnly 1)")
    export = function_body(cli_source, "Bc250DpmTune") or ""
    calls = re.findall(r"\b(TelemetryEscape\w*)\s*\(", export)
    if calls != ["TelemetryEscape"] or not re.search(r"TelemetryEscape\(data,\s*TuneAbiSize\(abi\)\)", export):
        found.append("bc250kmd_cli.c: Bc250DpmTune must use the software escape with the negotiated size")
    # One builder in the CLI and one in the DLL. No third path can choose its own flags.
    builder = r"Command\s*=\s*BC250_ESCAPE_RUN_DPM_TUNE\s*;"
    if [len(re.findall(builder, body)) for body in (cli_source, query or "", export)] != [2, 1, 1]:
        found.append("bc250kmd_cli.c: expected one RUN_DPM_TUNE request each in TuneQuery and Bc250DpmTune")
    return found


def dpm_request_problems(display_source, cli_source):
    """BC250_ESCAPE_RUN_DPM has four layouts, each with its own size: ABI 1 (160 bytes), ABI 2 (192, KMD 0.7.207.1),
    ABI 3 (248, KMD 0.7.215.1) and ABI 4 (264). display.c admits exactly those sizes and hands the size on. The CLI asks
    with the newest one, falls back to the older ones, and prints the fields of an ABI only when the answer carries them;
    the export takes all four lengths. Returns a list of sentences, empty when all of that holds."""
    found = []
    dispatch = re.search(r"if\s*\(\s*data->Command\s*==\s*BC250_ESCAPE_RUN_DPM\s*\)\s*\{(.*?)\n    \}",
                         display_source, re.S)
    if not dispatch:
        found.append("display.c: no RUN_DPM dispatch")
    elif not re.search(r"PrivateDriverDataSize\s*!=\s*BC250_DPM_ABI4_SIZE\s*&&\s*"
                       r"Escape->PrivateDriverDataSize\s*!=\s*BC250_DPM_ABI3_SIZE\s*&&\s*"
                       r"Escape->PrivateDriverDataSize\s*!=\s*sizeof\(BC250_ESCAPE_DPM\)\s*&&\s*"
                       r"Escape->PrivateDriverDataSize\s*!=\s*BC250_DPM_ABI1_SIZE\)", dispatch.group(1)) or \
            not re.search(r"DpmRequest\(device,[^;]*Escape->PrivateDriverDataSize,", dispatch.group(1)):
        found.append("display.c: RUN_DPM dispatch without the exact size check or without handing the size on")
    # The CLI: one request builder, the ABI it asks with, the retry, and the guard before it reads ABI 2 fields.
    query = function_body(cli_source, "DpmQuery")
    if query is None:
        found.append("bc250kmd_cli.c: DpmQuery not found")
    else:
        if not re.search(r"size\s*=\s*g_DpmAbi\s*==\s*BC250_DPM_ABI_4\s*\?\s*\(unsigned\)sizeof\(\*v\)\s*:\s*"
                         r"g_DpmAbi\s*==\s*BC250_DPM_ABI_3\s*\?\s*\(unsigned\)sizeof\(\*x\)\s*:\s*"
                         r"g_DpmAbi\s*==\s*BC250_DPM_ABI\s*\?\s*\(unsigned\)sizeof\(\*d\)\s*:\s*"
                         r"BC250_DPM_ABI1_SIZE\s*;", query) or \
           not re.search(r"g_DpmAbi\s*=\s*g_DpmAbi\s*==\s*BC250_DPM_ABI_4\s*\?\s*BC250_DPM_ABI_3\s*:\s*"
                         r"g_DpmAbi\s*==\s*BC250_DPM_ABI_3\s*\?\s*BC250_DPM_ABI\s*:\s*"
                         r"BC250_DPM_ABI_1\s*;", query):
            found.append("bc250kmd_cli.c: DpmQuery does not send each ABI with its own size, or never falls back")
        if not re.search(r"SendEscapeFlags\(BC250_DEFAULT_HWID,\s*d,\s*size,\s*1,", query):
            found.append("bc250kmd_cli.c: DpmQuery does not send with NoAdapterSynchronization alone")
    idle = function_body(cli_source, "DpmPrintIdle")
    if idle is None:
        found.append("bc250kmd_cli.c: DpmPrintIdle not found")
    elif not re.search(r"if\s*\(d->AbiVersion\s*!=\s*BC250_DPM_ABI\s*&&\s*d->AbiVersion\s*!=\s*BC250_DPM_ABI_3\s*&&\s*"
                       r"d->AbiVersion\s*!=\s*BC250_DPM_ABI_4\)\s*\{", idle):
        found.append("bc250kmd_cli.c: DpmPrintIdle reads the ABI 2 fields without checking the answer's AbiVersion")
    # Bc250Dpm, the export bc250mon and the control application call through bc250control.dll. Its callers were
    # built against the ABI 1 layout and pass 160 bytes, so the ABI it asks with is the one its caller's length
    # names, and it must zero and send that length and no more. A check against sizeof(BC250_ESCAPE_DPM) alone
    # would refuse every deployed caller and stop the DLL compiling.
    export = function_body(cli_source, "Bc250Dpm")
    if export is None:
        found.append("bc250kmd_cli.c: Bc250Dpm not found")
    else:
        if not re.search(r"bytes\s*!=\s*BC250_DPM_ABI1_SIZE\s*&&\s*bytes\s*!=\s*sizeof\(\*data\)\s*&&\s*"
                         r"bytes\s*!=\s*BC250_DPM_ABI3_SIZE\s*&&\s*bytes\s*!=\s*BC250_DPM_ABI4_SIZE\)+\s*return", export):
            found.append("bc250kmd_cli.c: Bc250Dpm does not admit exactly ABI 1, ABI 2, ABI 3 and ABI 4")
        if not re.search(r"abi\s*=\s*bytes\s*==\s*BC250_DPM_ABI1_SIZE\s*\?\s*BC250_DPM_ABI_1\s*:\s*"
                         r"bytes\s*==\s*BC250_DPM_ABI4_SIZE\s*\?\s*BC250_DPM_ABI_4\s*:\s*"
                         r"bytes\s*==\s*BC250_DPM_ABI3_SIZE\s*\?\s*BC250_DPM_ABI_3\s*:\s*BC250_DPM_ABI\s*;", export):
            found.append("bc250kmd_cli.c: Bc250Dpm does not pair the caller's length with its AbiVersion")
        if not re.search(r"memset\(data,\s*0,\s*bytes\)\s*;", export) or \
           not re.search(r"TelemetryEscape\(data,\s*bytes\)\s*;", export):
            found.append("bc250kmd_cli.c: Bc250Dpm writes or sends more than the caller's length")
        if not re.search(r"data->AbiVersion\s*!=\s*abi\s*\|\|", export):
            found.append("bc250kmd_cli.c: Bc250Dpm does not check the answer's AbiVersion against the one it asked with")
    # Exactly two request builders, and each in its own function: the CLI command and the DLL export.
    builders = re.findall(r"Command\s*=\s*BC250_ESCAPE_RUN_DPM\s*;", cli_source)
    in_both = query is not None and export is not None and \
        re.search(r"Command\s*=\s*BC250_ESCAPE_RUN_DPM\s*;", query) and \
        re.search(r"Command\s*=\s*BC250_ESCAPE_RUN_DPM\s*;", export)
    if len(builders) != 2 or not in_both:
        found.append(f"bc250kmd_cli.c: {len(builders)} RUN_DPM requests built, expected two, in DpmQuery and Bc250Dpm")
    return found


class DpmRequestAbiTest(unittest.TestCase):
    def test_driver_and_cli(self):
        self.assertEqual(dpm_request_problems(read(DISPLAY), read(CLI)), [])

    def test_negative_controls(self):
        display, cli = read(DISPLAY), read(CLI)
        mutations = [
            # The dispatch admitting any size at or above the ABI 1 prefix.
            (display.replace("Escape->PrivateDriverDataSize != BC250_DPM_ABI1_SIZE) return STATUS_INVALID_PARAMETER;",
                             "Escape->PrivateDriverDataSize < BC250_DPM_ABI1_SIZE) return STATUS_INVALID_PARAMETER;",
                             1), cli),
            # The CLI asking with ABI 2's size for an ABI 1 request.
            (display, cli.replace("g_DpmAbi == BC250_DPM_ABI ? (unsigned)sizeof(*d) : BC250_DPM_ABI1_SIZE;",
                                  "(unsigned)sizeof(*d);", 1)),
            # The CLI printing the ABI 2 fields whatever the driver answered.
            (display, cli.replace("    if (d->AbiVersion != BC250_DPM_ABI && d->AbiVersion != BC250_DPM_ABI_3 && d->AbiVersion != BC250_DPM_ABI_4) {",
                                  "    if (0) {", 1)),
            # The export asking with ABI 2 for a 160-byte caller, which reads 32 bytes of its stack.
            (display, cli.replace("    abi = bytes == BC250_DPM_ABI1_SIZE ? BC250_DPM_ABI_1 :\n"
                                  "          bytes == BC250_DPM_ABI4_SIZE ? BC250_DPM_ABI_4 :\n"
                                  "          bytes == BC250_DPM_ABI3_SIZE ? BC250_DPM_ABI_3 : BC250_DPM_ABI;",
                                  "    abi = BC250_DPM_ABI;", 1)),
            # The dispatch without the ABI 3 size: every ABI 3 caller refused.
            (display.replace("Escape->PrivateDriverDataSize != BC250_DPM_ABI3_SIZE &&\n", "", 1), cli),
            # The dispatch without the ABI 4 size: every ABI 4 caller refused.
            (display.replace("Escape->PrivateDriverDataSize != BC250_DPM_ABI4_SIZE &&\n", "", 1), cli),
            # The CLI never falling back from ABI 4/3.
            (display, cli.replace("g_DpmAbi = g_DpmAbi == BC250_DPM_ABI_4 ? BC250_DPM_ABI_3 :\n"
                                  "                   g_DpmAbi == BC250_DPM_ABI_3 ? BC250_DPM_ABI : BC250_DPM_ABI_1;",
                                  "g_DpmAbi = BC250_DPM_ABI_1;", 1)),
            # The export zeroing the whole structure in a 160-byte caller's buffer.
            (display, cli.replace("    memset(data, 0, bytes);", "    memset(data, 0, sizeof(*data));", 1)),
            # The export back to one size, which refuses every deployed caller.
            (display, cli.replace("if (!data || (bytes != BC250_DPM_ABI1_SIZE && bytes != sizeof(*data) &&\n"
                                  "                  bytes != BC250_DPM_ABI3_SIZE && bytes != BC250_DPM_ABI4_SIZE))",
                                  "if (!data || bytes != sizeof(*data))", 1)),
            # A third request builder, outside both functions.
            (display, cli.replace("static void DpmPrint(const BC250_ESCAPE_DPM *d)",
                                  "static void DpmStray(BC250_ESCAPE_DPM *d)\n"
                                  "{\n    d->Command = BC250_ESCAPE_RUN_DPM;\n}\n"
                                  "static void DpmPrint(const BC250_ESCAPE_DPM *d)", 1)),
        ]
        for i, (d, c) in enumerate(mutations):
            with self.subTest(mutation=i):
                self.assertTrue((d, c) != (display, cli), "mutation did not apply")
                self.assertTrue(dpm_request_problems(d, c))


class DpmTuneFlagsTest(unittest.TestCase):
    def test_driver_and_cli(self):
        self.assertEqual(dpm_tune_problems(read(DISPLAY), read(CLI)), [])

    def test_negative_controls(self):
        display, cli = read(DISPLAY), read(CLI)
        mutations = [
            # The dispatch moved behind the refusal: drop it, as a stand-in.
            (display.replace("command == BC250_ESCAPE_RUN_DPM_TUNE", "command == 0xFFFFFFFFu", 1), cli),
            # The CLI sends with HardwareAccess.
            (display, cli.replace("SendEscapeFlags(BC250_DEFAULT_HWID, t, size, 1,",
                                  "SendEscapeFlags(BC250_DEFAULT_HWID, t, size, 0,", 1)),
            (display, cli.replace("TelemetryEscape(data, TuneAbiSize(abi))",
                                  "TelemetryEscapeFlags(data, TuneAbiSize(abi), 1)", 1)),
            (display, cli.replace("TelemetryEscape(data, TuneAbiSize(abi))",
                                  "TelemetryEscape(data, sizeof(*data))", 1)),
            (display, cli + "\nother.Command = BC250_ESCAPE_RUN_DPM_TUNE;\n"),
            # The dispatch admitting any size.
            (display.replace("Escape->PrivateDriverDataSize != BC250_DPM_TUNE_ABI1_SIZE)",
                             "Escape->PrivateDriverDataSize < BC250_DPM_TUNE_ABI1_SIZE)", 1), cli),
            # 0.7.213: the dispatch dropping the ABI 2 size, which refuses every tool built before this ABI.
            (display.replace("            Escape->PrivateDriverDataSize != BC250_DPM_TUNE_ABI2_SIZE &&\n", "", 1), cli),
            # ABI 4: the dispatch dropping the ABI 3 size.
            (display.replace("            Escape->PrivateDriverDataSize != BC250_DPM_TUNE_ABI3_SIZE &&\n", "", 1), cli),
        ]
        for i, (d, c) in enumerate(mutations):
            with self.subTest(mutation=i):
                self.assertTrue((d, c) != (display, cli), "mutation did not apply")
                self.assertTrue(dpm_tune_problems(d, c))


class EscapeFlagsTest(unittest.TestCase):
    def test_driver_and_cli_agree(self):
        self.assertEqual(problems(read(DISPLAY), read(CLI)), [])

    def test_lists_are_the_two_reads(self):
        self.assertEqual(driver_reads(read(DISPLAY)), SOFTWARE_READS)
        self.assertEqual(cli_reads(read(CLI)), SOFTWARE_READS)

    def test_negative_controls(self):
        display, cli = read(DISPLAY), read(CLI)
        # The summary added to the CLI's list.
        bad_cli = cli.replace("    case BC250_ESCAPE_GET_LOG:\n",
                              "    case BC250_ESCAPE_GET_LOG:\n    case BC250_ESCAPE_LOG_SUMMARY:\n", 1)
        bad_cli = bad_cli.replace("    case BC250_ESCAPE_GET_LOG:\r\n",
                                  "    case BC250_ESCAPE_GET_LOG:\r\n    case BC250_ESCAPE_LOG_SUMMARY:\r\n", 1)
        self.assertNotEqual(bad_cli, cli)
        self.assertTrue(problems(display, bad_cli))
        # The driver's summary guard removed.
        bad_display = display.replace("!Escape->Flags.HardwareAccess", "FALSE", 1)
        self.assertNotEqual(bad_display, display)
        self.assertTrue(problems(bad_display, cli))
        # The flags check loosened to "NoAdapterSynchronization set".
        bad_display = display.replace("Escape->Flags.Value == softwareRead.Value",
                                      "Escape->Flags.NoAdapterSynchronization", 1)
        self.assertNotEqual(bad_display, display)
        self.assertTrue(problems(bad_display, cli))
        # A journal read sent the old way.
        bad_cli = cli.replace("SendReadEscape(BC250_DEFAULT_HWID, journal.Command, &journal,",
                              "SendEscape(BC250_DEFAULT_HWID, &journal,", 1)
        self.assertNotEqual(bad_cli, cli)
        self.assertTrue(problems(display, bad_cli))


# ---- the flag contract of commands 21, 27, 28 and 29 (0.7.213.1) ------------------------------------------------
#
# One table of what every operation of these four escapes admits, and therefore of what it refuses. The driver's
# gate is read out of its own source: each shape below is matched exactly, so the admitted set follows from the
# text and not from a second copy of the rule. A gate this test does not recognise is a failure, not a pass.

START_HEALTH = os.path.join(HERE, "..", "..", "..", "driver", "kmd", "start_health.c")
CPU = os.path.join(HERE, "..", "..", "..", "driver", "kmd", "cpu.c")
HWMON = os.path.join(HERE, "..", "..", "..", "driver", "kmd", "hwmon.c")
FAN = os.path.join(HERE, "..", "..", "..", "driver", "kmd", "fan.c")
TELEMETRY = os.path.join(HERE, "..", "..", "..", "driver", "kmd", "telemetry.c")

HARDWARE = 1        # D3DDDI_ESCAPEFLAGS.HardwareAccess
NO_SYNC = 8         # D3DDDI_ESCAPEFLAGS.NoAdapterSynchronization
# Every flag word worth asking about: the two the driver uses, their union, the bits in between, and none at all.
FLAG_WORDS = (0, 1, 2, 3, 4, 8, 9, 10, 12, 16, 24)

# command -> operation -> the flag words admitted. Everything else in FLAG_WORDS is refused at the gate.
# CONFIRM of RUN_START_HEALTH and KEEP of RUN_CPU write the registry and touch no register, so they take
# NoAdapterSynchronization; both keep the HardwareAccess word of 0.7.212 admitted for one release, so that an
# older CLI, DLL or overlay still works against this driver.
FAN_OPS = ("READ", "BOARD", "CURVE", "FIXED", "RENEW")
CPU_MAILBOX_OPS = ("READBACK", "SET", "CANCEL", "RESET", "CORES", "SEARCH_BEGIN", "SEARCH_STEP")
FLAG_CONTRACT = {
    "BC250_ESCAPE_RUN_START_HEALTH": {"READ": {NO_SYNC}, "CONFIRM": {NO_SYNC, HARDWARE}},
    "BC250_ESCAPE_RUN_HWMON": {"READ": {NO_SYNC}},
    "BC250_ESCAPE_RUN_DPM_CURVE": dict.fromkeys(("READ", "SET", "KEEP", "CANCEL", "RESET"), {NO_SYNC}),
    "BC250_ESCAPE_RUN_CPU": dict({"READ": {NO_SYNC}, "KEEP": {NO_SYNC, HARDWARE}},
                                 **dict.fromkeys(CPU_MAILBOX_OPS, {HARDWARE})),
    "BC250_ESCAPE_RUN_FAN": dict.fromkeys(FAN_OPS, {NO_SYNC}),
}


def one_flag_word_gate(body, operations):
    """The admitted sets of a handler whose gate is the plain one: expectedFlags with NoAdapterSynchronization its
    only field, and any other flag word refused before anything is touched. None when that is not the shape."""
    if set(re.findall(r"expected\w*\.(\w+)\s*=\s*1\s*;", body)) != {"NoAdapterSynchronization"}:
        return None
    if not re.search(r"EscapeFlags\s*!=\s*expectedFlags\.Value\)\s*return\s*;", body):
        return None
    if len(re.findall(r"\bEscapeFlags\b", body)) != 1:      # no second, looser comparison
        return None
    return dict.fromkeys(operations, {NO_SYNC})


def start_health_gate(body):
    """RUN_START_HEALTH: NoAdapterSynchronization for both operations, and the HardwareAccess word of 0.7.212 for
    CONFIRM alone, for one release."""
    if not re.search(r"BOOLEAN\s+confirm\s*=\s*Data->Op\s*==\s*BC250_START_HEALTH_CONFIRM\s*;", body):
        return None
    if not re.search(r"expectedFlags\.NoAdapterSynchronization\s*=\s*1\s*;", body) or \
       not re.search(r"legacyFlags\.HardwareAccess\s*=\s*1\s*;", body) or \
       re.search(r"expectedFlags\.HardwareAccess\s*=", body):
        return None
    if not re.search(r"\(EscapeFlags!=expectedFlags\.Value\s*&&\s*"
                     r"!\(confirm\s*&&\s*EscapeFlags==legacyFlags\.Value\)\)\)\s*return\s*;", body):
        return None
    if len(re.findall(r"\bEscapeFlags\b", body)) != 2:
        return None
    return {"READ": {NO_SYNC}, "CONFIRM": {NO_SYNC, HARDWARE}}


# What CpuRequest does before it touches the CPU, in this order. Everything but READ needs an administrator.
CPU_REQUEST_ORDER = (
    r"^    write = in\.Op != BC250_CPU_OP_READ \? TRUE : FALSE;$",
    r"^    if \(!CpuRequestAdmitted\(&in, EscapeFlags\)\) return;$",
    r"^    if \(write && !Admin\) \{\n        Data->Status = BC250_ESCAPE_STATUS_NOT_ADMIN;\n"
    r"        Data->NtStatus = \(ULONG\)STATUS_ACCESS_DENIED;\n        return;\n    \}$",
    r"^    if \(!ExAcquireRundownProtection\(")


def cpu_gate(body, request):
    """RUN_CPU: READ software only, KEEP software (with the old word for one release), every mailbox operation
    HardwareAccess alone. The rule is CpuRequestAdmitted, and the request must ask it for each command."""
    if request is None or len(re.findall(r"\bEscapeFlags\b", request)) != 1:
        return None
    found = [[m.start() for m in re.finditer(step, request, re.M)] for step in CPU_REQUEST_ORDER]
    if any(len(places) != 1 for places in found) or found != sorted(found):
        return None
    if not re.search(r"expectedRead\.NoAdapterSynchronization\s*=\s*1\s*;", body) or \
       not re.search(r"expectedWrite\.HardwareAccess\s*=\s*1\s*;", body):
        return None
    if not re.search(r"if \(In->Op == BC250_CPU_OP_READ\) return EscapeFlags == expectedRead\.Value \? TRUE : FALSE;\s*"
                     r"if \(In->Op == BC250_CPU_OP_KEEP\)\s*"
                     r"return \(EscapeFlags == expectedRead\.Value \|\| EscapeFlags == expectedWrite\.Value\) "
                     r"\? TRUE : FALSE;\s*"
                     r"return EscapeFlags == expectedWrite\.Value \? TRUE : FALSE;\s*$", body):
        return None
    if len(re.findall(r"\bEscapeFlags\b", body)) != 4:
        return None
    return dict({"READ": {NO_SYNC}, "KEEP": {NO_SYNC, HARDWARE}},
                **dict.fromkeys(CPU_MAILBOX_OPS, {HARDWARE}))


def driver_flag_contract(start_health_source, cpu_source, hwmon_source, dpm_source, fan_source=None):
    """What the five handlers admit, read out of their own gates: command -> operation -> flag words."""
    curve_ops = FLAG_CONTRACT["BC250_ESCAPE_RUN_DPM_CURVE"].keys()
    if fan_source is None:
        fan_source = read(FAN)
    gates = {
        "BC250_ESCAPE_RUN_START_HEALTH": (start_health_source, "StartHealthRequest", start_health_gate),
        "BC250_ESCAPE_RUN_HWMON": (hwmon_source, "HwmonRequest",
                                   lambda body: one_flag_word_gate(body, ("READ",))),
        "BC250_ESCAPE_RUN_DPM_CURVE": (dpm_source, "DpmCurveRequest",
                                       lambda body: one_flag_word_gate(body, curve_ops)),
        "BC250_ESCAPE_RUN_CPU": (cpu_source, "CpuRequestAdmitted",
                                 lambda body: cpu_gate(body, function_body(cpu_source, "CpuRequest"))),
        "BC250_ESCAPE_RUN_FAN": (fan_source, "FanRequest", lambda body: one_flag_word_gate(body, FAN_OPS)),
    }
    contract = {}
    for command, (source, name, gate) in gates.items():
        body = function_body(source, name)
        contract[command] = None if body is None else gate(body)
    return contract


def flag_matrix(contract):
    """The contract as the thing it decides: (command, operation, flag word) -> admitted. A command whose gate was
    not recognised answers None for every cell, which no expectation matches."""
    matrix = {}
    for command, operations in contract.items():
        for operation in FLAG_CONTRACT[command]:
            for word in FLAG_WORDS:
                matrix[(command, operation, word)] = \
                    None if operations is None else word in operations.get(operation, set())
    return matrix


# The two operations that moved to NoAdapterSynchronization in 0.7.213 are the two a client must still get through
# against the loaded 0.7.212 driver, because the installer defers the device restart: start health CONFIRM (the logon
# task, the overlay, the control application's Recovery action) and CPU KEEP (a trial that would otherwise be lost).
# A driver up to 0.7.212 answers the new word with Status REFUSED and NtStatus STATUS_INVALID_PARAMETER, which a
# well-formed request of this release gets from nothing else, so each of the three senders of those two operations
# must send the request once more with the old HardwareAccess word and must remember the answer for the process.
# Without this the start-confirm.ps1 fallback writes the boot-loop guard alone and the next start comes up at 24 CU
# and the floor clock (C57). The first attempt's flag argument is pinned by `senders` above; these patterns pin the
# fallback, so that deleting it is a test failure and not a silent regression.
LEGACY_RETRIES = {
    "Bc250StartHealth": (
        ("sticky old-word CONFIRM", r"if\(confirm && confirmLegacy\)\s*\{\s*"
                                    r"if\(SendEscapeFlags\(BC250_DEFAULT_HWID,data,sizeof\(\*data\),0,&status\)\)"),
        ("refused-CONFIRM resend", r"if\(confirm && NT_SUCCESS\(status\) &&\s*"
                                   r"data->Status==BC250_ESCAPE_STATUS_REFUSED && data->NtStatus==0xC000000Dul\)\s*\{\s*"
                                   r"confirmLegacy=1;\s*\*data=request;\s*"
                                   r"if\(SendEscapeFlags\(BC250_DEFAULT_HWID,data,sizeof\(\*data\),0,&status\)\)"),
    ),
    "Bc250Cpu": (
        ("sticky old-word KEEP", r"if \(op == BC250_CPU_OP_KEEP && keepLegacy\)\s*\{\s*"
                                 r"status = TelemetryEscapeFlags\(data, sizeof\(\*data\), 1\);"),
        ("refused-KEEP resend", r"if \(op == BC250_CPU_OP_KEEP && NT_SUCCESS\(status\) &&\s*"
                                r"data->Status == BC250_ESCAPE_STATUS_REFUSED && "
                                r"data->NtStatus == 0xC000000Dul\)\s*\{\s*"
                                r"keepLegacy = 1;\s*\*data = sent;\s*"
                                r"status = TelemetryEscapeFlags\(data, sizeof\(\*data\), 1\);"),
    ),
    "CpuQuery": (
        ("sticky old-word KEEP", r"if \(op == BC250_CPU_OP_KEEP && keepLegacy\)\s*\{\s*"
                                 r"if \(SendEscapeFlags\(BC250_DEFAULT_HWID, c, sizeof\(\*c\), 0, &status\)\)"),
        ("refused-KEEP resend", r"if \(op == BC250_CPU_OP_KEEP && NT_SUCCESS\(status\) &&\s*"
                                r"c->Status == BC250_ESCAPE_STATUS_REFUSED && "
                                r"c->NtStatus == 0xC000000Dul\)\s*\{\s*"
                                r"keepLegacy = 1;\s*\*c = sent;\s*"
                                r"if \(SendEscapeFlags\(BC250_DEFAULT_HWID, c, sizeof\(\*c\), 0, &status\)\)"),
    ),
}


def client_flag_problems(display_source, cli_source):
    """display.c's dispatch of the four commands, and the flags bc250kmd_cli.c and bc250control.dll send for them.
    Returns a list of sentences, empty when all of it holds."""
    found = []
    # The three software snapshots are dispatched ahead of display.c's NoAdapterSynchronization refusal, with the
    # exact request size and the caller's flag word handed to the handler.
    refusal = display_source.find("data->Command!=BC250_ESCAPE_RUN_CLOCK")
    if refusal < 0:
        found.append("display.c: the NoAdapterSynchronization refusal is gone")
    for command, handler, size in (
            ("BC250_ESCAPE_RUN_START_HEALTH", "StartHealthRequest", "sizeof(BC250_ESCAPE_START_HEALTH)"),
            ("BC250_ESCAPE_RUN_HWMON", "HwmonRequest", "sizeof(BC250_ESCAPE_HWMON)"),
            ("BC250_ESCAPE_RUN_DPM_CURVE", "DpmCurveRequest", "sizeof(BC250_ESCAPE_DPM_CURVE)"),
            ("BC250_ESCAPE_RUN_FAN", "FanRequest", "sizeof(BC250_ESCAPE_FAN)")):
        at = re.search(r"==\s*" + command + r"\s*\)\s*\{(.*?)\n    \}", display_source, re.S)
        if not at:
            found.append(f"display.c: no {command} dispatch")
            continue
        if refusal >= 0 and at.start() > refusal:
            found.append(f"display.c: {command} is dispatched after the NoAdapterSynchronization refusal")
        if ("PrivateDriverDataSize != " + size) not in at.group(1) and \
           ("PrivateDriverDataSize!=" + size) not in at.group(1):
            found.append(f"display.c: {command} dispatch without its exact size check")
        if not re.search(handler + r"\(device,[^;]*Escape->Flags\.Value", at.group(1)):
            found.append(f"display.c: {command} dispatch does not hand the flag word to {handler}")
    # RUN_CPU sends mailbox messages for most operations, so it stays behind the Level Two gate and the
    # power-phase check, and is named in the exemption that lets its software operations through.
    cpu_at = display_source.find("data->Command == BC250_ESCAPE_RUN_CPU")
    if cpu_at < 0 or (refusal >= 0 and cpu_at < refusal):
        found.append("display.c: RUN_CPU is no longer dispatched behind the power-phase check")
    if not re.search(r"data->Command!=BC250_ESCAPE_RUN_CPU\s*&&\s*\n?\s*Escape->Flags\.NoAdapterSynchronization",
                     display_source):
        found.append("display.c: RUN_CPU is not exempt from the NoAdapterSynchronization refusal")
    # The CLI and the DLL: one sender per command, with the flags of the contract.
    senders = {
        # function, the number of RUN_* builders expected in the whole file, the flag argument it must pass
        "Bc250StartHealth": (r"SendEscapeFlags\(BC250_DEFAULT_HWID,data,sizeof\(\*data\),1,", "BC250_ESCAPE_RUN_START_HEALTH", 1),
        "Bc250Hwmon": (r"TelemetryEscape\(data, sizeof\(\*data\)\)", "BC250_ESCAPE_RUN_HWMON", 1),
        "Bc250Fan": (r"TelemetryEscape\(data, sizeof\(\*data\)\)", "BC250_ESCAPE_RUN_FAN", 1),
        "Bc250DpmCurveEx": (r"TelemetryEscape\(data, sizeof\(\*data\)\)", "BC250_ESCAPE_RUN_DPM_CURVE", 2),
        "CurveQuery": (r"SendEscapeFlags\(BC250_DEFAULT_HWID, c, sizeof\(\*c\), 1,", "BC250_ESCAPE_RUN_DPM_CURVE", 2),
        "Bc250Cpu": (r"TelemetryEscapeFlags\(data, sizeof\(\*data\),\s*op != BC250_CPU_OP_READ "
                     r"&& op != BC250_CPU_OP_KEEP\)", "BC250_ESCAPE_RUN_CPU", 2),
        "CpuQuery": (r"SendEscapeFlags\(BC250_DEFAULT_HWID, c, sizeof\(\*c\),\s*"
                     r"op == BC250_CPU_OP_READ \|\| op == BC250_CPU_OP_KEEP,", "BC250_ESCAPE_RUN_CPU", 2),
    }
    for name, (pattern, command, builders) in senders.items():
        body = function_body(cli_source, name)
        if body is None:
            found.append(f"bc250kmd_cli.c: {name} not found")
            continue
        if not re.search(r"Command\s*=\s*" + command + r"\s*;", body):
            found.append(f"bc250kmd_cli.c: {name} does not build a {command} request")
        if not re.search(pattern, body):
            found.append(f"bc250kmd_cli.c: {name} does not send {command} with the flags of the contract")
        seen = len(re.findall(r"Command\s*=\s*" + command + r"\s*;", cli_source))
        if seen != builders:
            found.append(f"bc250kmd_cli.c: {seen} {command} requests built, expected {builders}")
        for what, retry in LEGACY_RETRIES.get(name, ()):
            if not re.search(retry, body, re.S):
                found.append(f"bc250kmd_cli.c: {name} has no {what} for a driver of 0.7.212 or older")
    return found


# ---- the two numbers that a STATUS_RETRY note prints ------------------------------------------------------------
#
# The driver answers STATUS_RETRY at two gates of the same request, and the note that the tool prints must name the
# gate with the numbers of that gate: the generation and the serial that the read showed, against the ones the reply
# carries. TelemetryRetryNote builds the text and the host test of the exports holds it to its table of cases, but
# the host test cannot reach the two commands that call it (they are outside the block it compiles), so this test
# reads the call sites out of the source. A call that hands the reply's serial in place of the read's one prints the
# trial that runs as the trial a person showed, which sends that person back to the wrong reading.
RETRY_NOTE_CALLERS = (("CurveWriteBound", "BC250_DPM_CURVE_OP_KEEP"), ("CpuWriteBound", "BC250_CPU_OP_KEEP"))
RETRY_NOTE_PRINT = 'printf("# STATUS_RETRY: %s\\n", note);'


def retry_note_problems(cli_source):
    """The STATUS_RETRY note: one builder, and both call sites hand it the numbers of the read. Returns a list of
    sentences, empty when that holds."""
    found = []
    builder = function_body(cli_source, "TelemetryRetryReason")
    if builder is None:
        found.append("bc250kmd_cli.c: TelemetryRetryReason not found")
    elif not re.search(r"if\s*\(askedGeneration\s*!=\s*nowGeneration\)\s*return\s*BC250_RETRY_START\s*;\s*"
                       r"if\s*\(askedSerial\s*!=\s*0\s*&&\s*askedSerial\s*!=\s*nowSerial\)\s*"
                       r"return\s*BC250_RETRY_TRIAL\s*;", builder):
        found.append("bc250kmd_cli.c: TelemetryRetryReason no longer answers the start gate before the trial gate")
    calls = len(re.findall(r"\bTelemetryRetryNote\s*\(", cli_source))
    if calls != len(RETRY_NOTE_CALLERS) + 1:        # the definition and one call for each surface
        found.append(f"bc250kmd_cli.c: {calls - 1} calls of TelemetryRetryNote, expected {len(RETRY_NOTE_CALLERS)}")
    for name, keep in RETRY_NOTE_CALLERS:
        body = function_body(cli_source, name)
        if body is None:
            found.append(f"bc250kmd_cli.c: {name} not found")
            continue
        if not re.search(r"TelemetryRetryNote\(note,\s*sizeof\(note\),\s*before\.Generation,\s*c\.Generation,\s*"
                         r"op\s*==\s*" + keep + r"\s*\?\s*before\.Serial\s*:\s*0,\s*c\.Serial,", body):
            found.append(f"bc250kmd_cli.c: {name} does not hand the note the numbers of the read and of the reply")
        if not re.search(r"if\s*\(c\.NtStatus\s*==\s*0xC000022Dul\)\s*\{", body):
            found.append(f"bc250kmd_cli.c: {name} prints the note for an answer that is not STATUS_RETRY")
        if not re.search(r"\bTelemetryRetryNote\s*\([^;]*;\s*" + re.escape(RETRY_NOTE_PRINT), body):
            found.append(f"bc250kmd_cli.c: {name} does not print the note that it built")
    return found


class RetryNoteTest(unittest.TestCase):
    def test_the_call_sites(self):
        self.assertEqual(retry_note_problems(read(CLI)), [])

    def test_negative_controls(self):
        cli = read(CLI)
        mutations = [
            # The reply's serial handed in as the serial of the read: the note then prints the trial that runs as
            # the one the person showed, and the sentence sends them back to the reading they already have.
            cli.replace("op == BC250_DPM_CURVE_OP_KEEP ? before.Serial : 0", "c.Serial", 1),
            cli.replace("op == BC250_CPU_OP_KEEP ? before.Serial : 0", "c.Serial", 1),
            # The generation of the read dropped, so every refusal reads as the trial gate or as neither.
            cli.replace("before.Generation, c.Generation,\n                               "
                        "op == BC250_DPM_CURVE_OP_KEEP", "c.Generation, c.Generation,\n"
                        "                               op == BC250_DPM_CURVE_OP_KEEP", 1),
            # A keep that names no trial, which answers UNKNOWN for a trial that another writer took over.
            cli.replace("op == BC250_DPM_CURVE_OP_KEEP ? before.Serial : 0", "0", 1),
            # The trial gate asked first: a keep of another trial during a start would name the trial and not the
            # start, and the caller would keep the same trial again against the same new start.
            cli.replace("    if (askedGeneration != nowGeneration) return BC250_RETRY_START;\n"
                        "    if (askedSerial != 0 && askedSerial != nowSerial) return BC250_RETRY_TRIAL;",
                        "    if (askedSerial != 0 && askedSerial != nowSerial) return BC250_RETRY_TRIAL;\n"
                        "    if (askedGeneration != nowGeneration) return BC250_RETRY_START;", 1),
            # A third caller, which no rule here would cover.
            cli.replace("static int CurveWrite(", "static void CurveStray(void)\n{\n"
                        "    char note[BC250_RETRY_NOTE_BYTES];\n"
                        "    TelemetryRetryNote(note, sizeof(note), 0, 0, 0, 0, NULL);\n}\n"
                        "static int CurveWrite(", 1),
            # The note printed for every refusal, STATUS_RETRY or not.
            cli.replace("        if (c.NtStatus == 0xC000022Dul) {", "        if (1) {", 1),
            # The note built and then not printed, in the first command and in the last one.
            cli.replace(RETRY_NOTE_PRINT, "(void)note;", 1),
            "(void)note;".join(cli.rsplit(RETRY_NOTE_PRINT, 1)),
        ]
        for i, mutant in enumerate(mutations):
            with self.subTest(mutation=i):
                self.assertNotEqual(mutant, cli, "mutation did not apply")
                self.assertTrue(retry_note_problems(mutant))


class FlagContractTest(unittest.TestCase):
    def sources(self):
        return (read(START_HEALTH), read(CPU), read(HWMON), read(DPM))

    def test_gates_are_the_contract(self):
        self.assertEqual(driver_flag_contract(*self.sources()), FLAG_CONTRACT)

    def test_every_flag_word_of_every_operation(self):
        """The admitted and the refused combinations, one cell at a time, so a failure names the cell."""
        matrix = flag_matrix(driver_flag_contract(*self.sources()))
        for (command, operation, word), admitted in sorted(matrix.items()):
            with self.subTest(command=command, op=operation, flags=word):
                self.assertEqual(admitted, word in FLAG_CONTRACT[command][operation])

    def test_dispatch_and_clients(self):
        self.assertEqual(client_flag_problems(read(DISPLAY), read(CLI)), [])

    def test_negative_controls(self):
        health, cpu, hwmon, dpm = self.sources()
        display, cli = read(DISPLAY), read(CLI)
        asks = "    if (!CpuRequestAdmitted(&in, EscapeFlags)) return;\n"
        done = "    ExReleaseRundownProtection(&Device->StartHealth.Readers);\n}\n"
        gate_mutations = [
            # CONFIRM back to HardwareAccess only, as it was up to 0.7.212: a logon task would again suspend the
            # GPU scheduler every 5.5 s for two minutes.
            (health.replace("expectedFlags.NoAdapterSynchronization=1;",
                            "if (confirm) expectedFlags.HardwareAccess=1;\n"
                            "    else expectedFlags.NoAdapterSynchronization=1;", 1), cpu, hwmon, dpm),
            # The legacy word admitted for READ as well.
            (health.replace("!(confirm && EscapeFlags==legacyFlags.Value)",
                            "!(EscapeFlags==legacyFlags.Value)", 1), cpu, hwmon, dpm),
            # The gate loosened to "NoAdapterSynchronization set", which also admits 9, 10, 12 and 24.
            (health.replace("EscapeFlags!=expectedFlags.Value &&",
                            "!(EscapeFlags&expectedFlags.Value) &&", 1), cpu, hwmon, dpm),
            # KEEP back to HardwareAccess only: seven flushed registry writes with the scheduler suspended.
            (health, cpu.replace("(EscapeFlags == expectedRead.Value || EscapeFlags == expectedWrite.Value)",
                                 "(EscapeFlags == expectedWrite.Value)", 1), hwmon, dpm),
            # A mailbox operation admitted without HardwareAccess.
            (health, cpu.replace("if (In->Op == BC250_CPU_OP_KEEP)\n        return (",
                                 "if (In->Op >= BC250_CPU_OP_KEEP)\n        return (", 1), hwmon, dpm),
            # The rule is there and the request does not ask it.
            (health, cpu.replace(asks, "", 1), hwmon, dpm),
            # The request asks it after the work.
            (health, cpu.replace(asks, "", 1).replace(done, asks + done, 1), hwmon, dpm),
            # An operation that writes counts as a read: no administrator and no lock.
            (health, cpu.replace("write = in.Op != BC250_CPU_OP_READ ?", "write = in.Op == BC250_CPU_OP_SET ?", 1),
             hwmon, dpm),
            # The administrator is not asked for.
            (health, cpu.replace("    if (write && !Admin) {", "    if (write && !Admin && in.Given) {", 1), hwmon, dpm),
            # The hardware monitor's snapshot admitted with HardwareAccess, which idles the GPU per sample.
            (health, cpu, hwmon.replace("expectedFlags.NoAdapterSynchronization = 1;",
                                        "expectedFlags.HardwareAccess = 1;", 1), dpm),
            # The V/F curve's gate dropped.
            (health, cpu, hwmon, dpm.replace("op > BC250_DPM_CURVE_OP_RESET || Data->Reserved[0] || "
                                             "Data->Reserved[1] ||\n        EscapeFlags != expectedFlags.Value)",
                                             "op > BC250_DPM_CURVE_OP_RESET || Data->Reserved[0] || "
                                             "Data->Reserved[1])", 1)),
        ]
        fan = read(FAN)
        fan_mutations = [
            # The fan control's requests admitted with HardwareAccess: each one would idle the GPU, for a request
            # that only leaves a note for the governor thread.
            fan.replace("expectedFlags.NoAdapterSynchronization = 1;", "expectedFlags.HardwareAccess = 1;", 1),
            # Its gate dropped.
            fan.replace("store > 1u || EscapeFlags != expectedFlags.Value) return;", "store > 1u) return;", 1),
        ]
        for i, mutant in enumerate(fan_mutations):
            with self.subTest(fan_mutation=i):
                self.assertNotEqual(mutant, fan, "mutation did not apply")
                self.assertNotEqual(driver_flag_contract(health, cpu, hwmon, dpm, mutant), FLAG_CONTRACT)
        for i, sources in enumerate(gate_mutations):
            with self.subTest(gate_mutation=i):
                self.assertNotEqual(sources, (health, cpu, hwmon, dpm), "mutation did not apply")
                self.assertNotEqual(driver_flag_contract(*sources), FLAG_CONTRACT)
        client_mutations = [
            # The DLL sends CONFIRM with HardwareAccess again.
            (display, cli.replace("SendEscapeFlags(BC250_DEFAULT_HWID,data,sizeof(*data),1,",
                                  "SendEscapeFlags(BC250_DEFAULT_HWID,data,sizeof(*data),"
                                  "op!=BC250_START_HEALTH_CONFIRM,", 1)),
            # The DLL sends CPU KEEP with HardwareAccess again.
            (display, cli.replace("op != BC250_CPU_OP_READ && op != BC250_CPU_OP_KEEP)",
                                  "op != BC250_CPU_OP_READ)", 1)),
            # The CLI sends CPU KEEP with HardwareAccess again.
            (display, cli.replace("op == BC250_CPU_OP_READ || op == BC250_CPU_OP_KEEP,",
                                  "op == BC250_CPU_OP_READ,", 1)),
            # The three legacy-word fallbacks deleted, one at a time: a client of this release would then leave a
            # start unconfirmed, or lose a CPU trial, against the still-loaded 0.7.212 driver (C57).
            (display, cli.replace("            confirmLegacy=1;\n"
                                  "            *data=request;\n"
                                  "            if(SendEscapeFlags(BC250_DEFAULT_HWID,data,sizeof(*data),0,&status))"
                                  "return status;\n", "", 1)),
            (display, cli.replace("            keepLegacy = 1;\n"
                                  "            *data = sent;\n"
                                  "            status = TelemetryEscapeFlags(data, sizeof(*data), 1);\n", "", 1)),
            (display, cli.replace("            keepLegacy = 1;\n"
                                  "            *c = sent;\n"
                                  "            if (SendEscapeFlags(BC250_DEFAULT_HWID, c, sizeof(*c), 0, &status)) "
                                  "return 1;\n", "", 1)),
            # The fallback fires but is forgotten, so every later CONFIRM of the process is refused again.
            (display, cli.replace("            confirmLegacy=1;\n", "", 1)),
            # The refusal that triggers the resend widened to any refusal, which would also resend a well-formed
            # request that the new driver refused for a reason of its own.
            (display, cli.replace("data->Status==BC250_ESCAPE_STATUS_REFUSED && data->NtStatus==0xC000000Dul",
                                  "data->Status==BC250_ESCAPE_STATUS_REFUSED", 1)),
            # A second place builds a start-health request, which no flag rule would cover.
            (display, cli.replace("static int StartHealth(int argc,wchar_t** argv)",
                                  "static void HealthStray(BC250_ESCAPE_START_HEALTH* d)\n"
                                  "{\n    d->Command=BC250_ESCAPE_RUN_START_HEALTH;\n}\n"
                                  "static int StartHealth(int argc,wchar_t** argv)", 1)),
            # The hardware monitor dispatched behind the power-phase check, where a snapshot does not belong.
            (display.replace("command == BC250_ESCAPE_RUN_HWMON", "command == 0xFFFFFFFFu", 1), cli),
            # The fan control's dispatch gone, or without its exact size check.
            (display.replace("command == BC250_ESCAPE_RUN_FAN", "command == 0xFFFFFFFDu", 1), cli),
            (display.replace("PrivateDriverDataSize != sizeof(BC250_ESCAPE_FAN)",
                             "PrivateDriverDataSize < sizeof(BC250_ESCAPE_FAN)", 1), cli),
            # A second place builds a fan request, which no flag rule would cover.
            (display, cli.replace("static int FanControl(int argc, WCHAR **argv)",
                                  "static void FanStray(BC250_ESCAPE_FAN *d)\n"
                                  "{\n    d->Command = BC250_ESCAPE_RUN_FAN;\n}\n"
                                  "static int FanControl(int argc, WCHAR **argv)", 1)),
            # RUN_CPU moved in front of the power-phase check, with its mailbox writes.
            (display.replace("data->Command == BC250_ESCAPE_RUN_CPU", "data->Command == 0xFFFFFFFEu", 1), cli),
        ]
        for i, (d, c) in enumerate(client_mutations):
            with self.subTest(client_mutation=i):
                self.assertNotEqual((d, c), (display, cli), "mutation did not apply")
                self.assertTrue(client_flag_problems(d, c))


def nagi_telemetry_problems(display_source, telemetry_source, cli_source):
    """Escape 41 (NAGI_ESCAPE_GET_TELEMETRY): display.c must dispatch variable-length Escape 41 ahead of the
    NoAdapterSynchronization refusal, telemetry.c must admit NoAdapterSynchronization alone after validating the
    buffer capacity, and bc250kmd_cli.c must build the request in NagiGetTelemetry alone using TelemetryEscape."""
    found = []
    var_body = function_body(display_source, "Bc250VariableEscape")
    if var_body is None:
        found.append("display.c: Bc250VariableEscape not found")
    elif not re.search(r"if\s*\(\s*data->Command\s*==\s*NAGI_ESCAPE_GET_TELEMETRY\s*\)\s*\{\s*"
                       r"\*Handled\s*=\s*TRUE\s*;\s*return\s+TelemetryEscapeDispatch\(Device,\s*Escape\)\s*;\s*\}",
                       var_body, re.S):
        found.append("display.c: Bc250VariableEscape does not dispatch NAGI_ESCAPE_GET_TELEMETRY to TelemetryEscapeDispatch")
    escape_body = function_body(display_source, "Bc250Escape")
    if escape_body is None:
        found.append("display.c: Bc250Escape not found")
    else:
        call_at = escape_body.find("Bc250VariableEscape(")
        refusal = escape_body.find("data->Command!=BC250_ESCAPE_RUN_CLOCK")
        if call_at < 0 or refusal < 0 or call_at > refusal:
            found.append("display.c: Bc250VariableEscape is not called ahead of the NoAdapterSynchronization refusal")

    dispatch = function_body(telemetry_source, "TelemetryEscapeDispatch")
    if dispatch is None:
        found.append("telemetry.c: TelemetryEscapeDispatch not found")
    else:
        if not re.search(r"nagi_telemetry_buffer_capacity\(Escape->PrivateDriverDataSize,\s*&cap\)", dispatch):
            found.append("telemetry.c: TelemetryEscapeDispatch does not validate buffer capacity")
        if set(re.findall(r"expectedFlags\.(\w+)\s*=\s*1\s*;", dispatch)) != {"NoAdapterSynchronization"}:
            found.append("telemetry.c: TelemetryEscapeDispatch expectedFlags is not NoAdapterSynchronization alone")
        if not re.search(r"if\s*\(\s*Escape->Flags\.Value\s*!=\s*expectedFlags\.Value\s*\)\s*\{\s*"
                         r"TelemetryWriteRefused\(Escape->pPrivateDriverData,\s*Escape->PrivateDriverDataSize,\s*"
                         r"cap,\s*STATUS_INVALID_PARAMETER\)\s*;\s*return\s+STATUS_SUCCESS\s*;\s*\}",
                         dispatch, re.S):
            found.append("telemetry.c: TelemetryEscapeDispatch does not refuse non-NO_SYNC flags with STATUS_INVALID_PARAMETER")
        if len(re.findall(r"Escape->Flags\b", dispatch)) != 1:
            found.append("telemetry.c: TelemetryEscapeDispatch has an extra or missing Escape->Flags check")

    export = function_body(cli_source, "NagiGetTelemetry")
    if export is None:
        found.append("bc250kmd_cli.c: NagiGetTelemetry not found")
    else:
        if not re.search(r"nagi_telemetry_buffer_capacity\(\(unsigned int\)bytes,\s*&capacity\)", export):
            found.append("bc250kmd_cli.c: NagiGetTelemetry does not validate buffer capacity")
        if not re.search(r"memset\(data,\s*0,\s*bytes\)\s*;", export):
            found.append("bc250kmd_cli.c: NagiGetTelemetry must zero exactly bytes")
        calls = re.findall(r"\b(TelemetryEscape\w*|SendEscape\w*)\s*\(", export)
        if calls != ["TelemetryEscape"] or not re.search(r"TelemetryEscape\(data,\s*\(unsigned\)bytes\)", export):
            found.append("bc250kmd_cli.c: NagiGetTelemetry must use TelemetryEscape(data, (unsigned)bytes) alone")
    builder = r"command\s*=\s*NAGI_ESCAPE_GET_TELEMETRY\s*;"
    if [len(re.findall(builder, body)) for body in (cli_source, export or "")] != [1, 1]:
        found.append("bc250kmd_cli.c: expected exactly one NAGI_ESCAPE_GET_TELEMETRY request builder, in NagiGetTelemetry")
    return found


class NagiTelemetryFlagsTest(unittest.TestCase):
    def test_driver_and_cli(self):
        self.assertEqual(nagi_telemetry_problems(read(DISPLAY), read(TELEMETRY), read(CLI)), [])

    def test_negative_controls(self):
        display, telemetry, cli = read(DISPLAY), read(TELEMETRY), read(CLI)
        mutations = [
            # display.c drops Escape 41 dispatch.
            (display.replace("data->Command == NAGI_ESCAPE_GET_TELEMETRY", "data->Command == 0xFFFFFFFFu", 1),
             telemetry, cli),
            # display.c drops Bc250VariableEscape call ahead of the refusal.
            (display.replace("Bc250VariableEscape(device, Escape, &handled)", "STATUS_SUCCESS", 1),
             telemetry, cli),
            # telemetry.c admits HardwareAccess instead of NoAdapterSynchronization.
            (display, telemetry.replace("expectedFlags.NoAdapterSynchronization = 1;",
                                        "expectedFlags.HardwareAccess = 1;", 1), cli),
            # telemetry.c loosens exact flag equality to bitmask test.
            (display, telemetry.replace("Escape->Flags.Value != expectedFlags.Value",
                                        "!(Escape->Flags.Value & expectedFlags.Value)", 1), cli),
            # telemetry.c removes capacity validation.
            (display, telemetry.replace("if (!nagi_telemetry_buffer_capacity(Escape->PrivateDriverDataSize, &cap))",
                                        "if (Escape->PrivateDriverDataSize < 80)", 1), cli),
            # bc250kmd_cli.c sends Escape 41 with HardwareAccess=1.
            (display, telemetry, cli.replace("TelemetryEscape(data, (unsigned)bytes)",
                                             "TelemetryEscapeFlags(data, (unsigned)bytes, 1)", 1)),
            # bc250kmd_cli.c zeroes sizeof(*data) instead of bytes.
            (display, telemetry, cli.replace("    memset(data, 0, bytes);\n    data->magic = BC250_ESCAPE_MAGIC;\n"
                                             "    data->command = NAGI_ESCAPE_GET_TELEMETRY;",
                                             "    memset(data, 0, sizeof(*data));\n    data->magic = BC250_ESCAPE_MAGIC;\n"
                                             "    data->command = NAGI_ESCAPE_GET_TELEMETRY;", 1)),
            # bc250kmd_cli.c builds a second Escape 41 request outside NagiGetTelemetry.
            (display, telemetry, cli + "\nstatic void StrayTelem(struct nagi_telemetry_header *h) { h->command = NAGI_ESCAPE_GET_TELEMETRY; }\n"),
        ]
        for i, (d, t, c) in enumerate(mutations):
            with self.subTest(mutation=i):
                self.assertNotEqual((d, t, c), (display, telemetry, cli), "mutation did not apply")
                self.assertTrue(nagi_telemetry_problems(d, t, c))


if __name__ == "__main__":
    unittest.main()
