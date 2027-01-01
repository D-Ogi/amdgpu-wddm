# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Extract the production replug request and its escape wrapper for a CPU-only test."""
import argparse
from pathlib import Path
import re
import sys


def body(source, name):
    found = list(re.finditer(r"(?m)^(?:static )?(?:NTSTATUS|void|LONG|int|BOOLEAN|CONNECTOR_DISABLE_NEXT|BC250_CONNECTOR_SNAPSHOT\*) " + name +
                             r"\([^;]*?\)\s*\{", source))
    if len(found) != 1:
        raise SystemExit(f"Expected one definition of {name}, found {len(found)}")
    start = found[0].start()
    end = source.index("{", start) + 1
    depth = 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--out", type=Path, required=True)
    # Negative control: the BD-195 rule, which re-armed the worker only after a BUSY disable.
    parser.add_argument("--busy-only", action="store_true")
    args = parser.parse_args()
    here = Path(__file__).resolve().parent
    connector = (here.parent / "connector.c").read_text(encoding="utf-8")
    display = (here.parent / "display.c").read_text(encoding="utf-8")
    sys.path.insert(0, str(here.parents[2] / "tools/quality"))
    from escape_commands import check
    commands, errors = check(here.parents[2])
    if errors:
        raise SystemExit("\n".join(errors))
    names = {c["name"] for c in commands}
    checks = (here.parent / "escape_commands.h").read_text(encoding="utf-8")
    # One numeric namespace holds both prefixes: a NAGI_ESCAPE_* command counts as covered too.
    covered = set(re.findall(r"case ((?:BC250|NAGI)_\w+):", checks))
    if names != covered:
        raise SystemExit(f"Escape namespace check differs: missing {sorted(names-covered)}, extra {sorted(covered-names)}")
    # BD-195: the disable re-arm bound and its result type come with the decision, so that the test reads the
    # shipped values.
    bound = re.findall(r"(?m)^#define CONNECTOR_DISABLE_REARMS .*$", connector)
    if len(bound) != 1:
        raise SystemExit(f"Expected one CONNECTOR_DISABLE_REARMS, found {len(bound)}")
    kinds = re.findall(r"(?ms)^typedef enum _CONNECTOR_DISABLE_NEXT \{.*?^\} CONNECTOR_DISABLE_NEXT;$", connector)
    if len(kinds) != 1:
        raise SystemExit(f"Expected one CONNECTOR_DISABLE_NEXT, found {len(kinds)}")
    decision = body(connector, "ConnectorDisableNext")
    if args.busy_only:
        needle = "if (NT_SUCCESS(Status)) return CONNECTOR_DISABLE_PROCEED;"
        if decision.count(needle) != 1:
            raise SystemExit("Disable decision mutation anchor changed")
        decision = decision.replace(needle, needle + "\n    if (Status != STATUS_DEVICE_BUSY) return CONNECTOR_DISABLE_STOPPED;")
    actual = "\n\n".join([bound[0], kinds[0]] + [body(connector, name) for name in ("ReadAtomic",)] + [decision] +
                         [body(connector, name) for name in
                          ("ConnectorGenerationCurrent", "DiscoveryCurrent", "ConnectorInterrupt",
                           "ConnectorSnapshotAcquire", "ConnectorSnapshotRelease", "Publish",
                           "ConnectorDiscoveryRetryable", "Indicate", "ConnectorDpc", "ConnectorReplug")])
    actual += "\n\n" + body(display, "ConnectorReplugEscape")
    template = (here / "connector_replug_test.c").read_text(encoding="utf-8")
    if template.count("/* ACTUAL_SOURCE */") != 1:
        raise SystemExit("Production source marker changed")
    args.out.write_text(template.replace("/* ACTUAL_SOURCE */", actual), encoding="utf-8")
    # Keep the complete dispatcher, including the earlier HIP branch and release
    # guards. Only hardware/token endpoints are mocked by the host fixture.
    cli = (here.parents[2] / "tools/win/bc250kmd_cli/bc250kmd_cli.c").read_text(encoding="utf-8")
    dispatch = (here / "connector_dispatch_test.c").read_text(encoding="utf-8")
    # The variable-size commands are routed ahead of the fixed-size check, in a helper of the dispatcher, so the
    # complete dispatcher is both functions.
    actual_dispatch = "\n\n".join(body(display, name) for name in
                                  ("WddmDiagnosticAllowed", "Bc250VariableEscape", "Bc250Escape"))
    # SendEscapeFlags reads the adapter handle of the current action: take its declaration from the client too.
    handle = re.findall(r"(?m)^static [^;(]*(?:\([^;)]*\)[^;(]*)?\bg_ActionHandle;$", cli)
    if len(handle) != 1:
        raise SystemExit(f"Expected one g_ActionHandle, found {len(handle)}")
    actual_cli = "\n\n".join(handle + [body(cli, name) for name in
                             ("EscapeOn", "CloseAdapterHandle", "SendEscapeFlags", "ConnectorReplug")])
    actual_cli = actual_cli.replace("static int ConnectorReplug(void)", "static int CliConnectorReplug(void)")
    for marker, text in (("/* ACTUAL_DISPATCH */", actual_dispatch), ("/* ACTUAL_CLI */", actual_cli)):
        if dispatch.count(marker) != 1:
            raise SystemExit(f"Expected one {marker}")
        dispatch = dispatch.replace(marker, text)
    args.out.with_name("connector_dispatch_actual.c").write_text(dispatch, encoding="utf-8")


if __name__ == "__main__":
    main()
