# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Translate an active BOARD_CAPS reply into the package function names."""

import struct

# bc250kmd_escape.h, ABI 5. The provider identifies the platform services.
# Flags describe support, not current module readiness or permission to write.
PROVIDER = "asrock-bc250"
CAPS = {
    1: ("efi-stage", "tpm"),                     # SUPPORTED
    2: ("fan",),                                  # FAN
    4: ("sensors", "clocks", "voltage", "cu-mode"),  # GPU
    8: ("cores",),                                # CPU
    16: ("uma",),                                 # MEMORY
}


def reported_functions(reply):
    if len(reply) != 1312:
        raise ValueError("BOARD_CAPS size")
    magic, command, status, ntstatus, abi, provider, flags, reason = struct.unpack_from("<8I", reply)
    if (magic, command, status, ntstatus, abi) != (0x30353242, 33, 0, 0, 5):
        raise ValueError("BOARD_CAPS header")
    if (provider, flags, reason) == (0, 0, 1):
        return set()
    if provider != 1 or reason != 0 or not flags & 1 or flags & ~sum(CAPS):
        raise ValueError("expected an active BOARD_CAPS provider")
    return {name for bit, names in CAPS.items() if flags & bit for name in names}


def _family_errors(family, reply):
    """The family list is the upper bound. Only a confirmed board can use it."""
    names = family.get("functions")
    if not isinstance(names, list) or not all(isinstance(s, str) for s in names):
        return ["functions must be an array of names"]
    if len(names) != len(set(names)):
        return ["duplicate name in functions"]
    provider = family.get("board_provider")
    if provider not in ("none", PROVIDER):
        return ["unknown board_provider for functions"]
    expected = set()
    if provider == PROVIDER:
        expected = {name for names_for_bit in CAPS.values() for name in names_for_bit}
        if reply is not None:
            reported = reported_functions(reply)
            if reported != set(names):
                return ["functions disagree with BOARD_CAPS: " + ", ".join(sorted(reported ^ set(names)))]
    if set(names) != expected:
        return ["functions disagree with provider: " + ", ".join(sorted(expected ^ set(names)))]
    return []


def function_errors(families, reply=None):
    """Match the provider to one board row before comparing the active reply."""
    if not isinstance(families, list) or not all(isinstance(f, dict) for f in families):
        return ["expected a list of families for functions"]
    found = False
    for family in families:
        rows = family.get("pci_ids")
        if not isinstance(rows, list) or not all(
                isinstance(row, dict) and isinstance(row.get("board_features"), bool) for row in rows):
            return ["invalid board_features for functions"]
        owns_board = family.get("board_provider") == PROVIDER
        if sum(row["board_features"] for row in rows) != int(owns_board):
            return ["board_features disagree with functions"]
        if owns_board:
            if family.get("status") != "release":
                return ["board functions require a release family"]
            if found:
                return ["ambiguous board provider for functions"]
            found = True
        errors = _family_errors(family, reply)
        if errors:
            return [f"{family.get('id')}: {message}" for message in errors]
    if reply is not None and not found:
        return ["no family for the BOARD_CAPS reply"]
    return []
