# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Check the public Phoenix header in isolation. No link or device access."""

import argparse
import hashlib
import os
from pathlib import Path
import re
import subprocess


HERE = Path(__file__).resolve().parent
HEADER = "nagi_phoenix_api.h"
# Mutate one definition after including the real header. Do not edit the header.
NEGATIVE_CASES = (
    ("NAGI_PHX_IP_VER", "(a,b,c) (((uint32_t)(a) << 16) | ((uint32_t)(b) << 8) | (c))", "IP major byte"),
    ("NAGI_PHX_HWID_DMU", " 15u", "DMU"),
    ("NAGI_PHX_MSI_COUNT_UNKNOWN", " 1", "zero initialization cannot prove an MSI count"),
    ("NAGI_PHX_HARVEST_PRESENT", " 0", "harvest state encoding"),
    ("NAGI_PHX_MSI_COUNT_LINE_OR_INVALID", " 1", "MSI evidence"),
    ("NAGI_PHX_STEP_GFXHUB", " 32", "journal step ID"),
    ("NAGI_PHX_STEP_SDMA", " 9", "journal step ID"),
    ("NAGI_PHX_IH_CLIENTID_GRBM_CP", " 0x15u", "IH client IDs"),
    ("NAGI_PHX_IRQSRC_CP_EOP", " 180u", "IH IRQ source IDs"),
    ("NAGI_PHX_MAX_SUBMIT_IBS", " 8u", "queue and submit limits"),
)
# Compile modified declarations from memory. Each pattern must identify exactly one site.
FIELD_CASES = (
    (rb"#define NAGI_PHX_API_VERSION\b", b"#define uint16_t uint8_t\n#define NAGI_PHX_API_VERSION",
     "hardware ID type"),
    (rb"#define NAGI_PHX_API_VERSION\b", b"#define uint32_t uint64_t\n#define NAGI_PHX_API_VERSION",
     "IP word type"),
    (rb"uint8_t\s+harvest\s*;", b"bool harvest;", "harvest field type"),
    (rb"uint32_t\s+msi_message_count\s*;", b"bool msi_message_count;", "MSI count type"),
    (rb"uint32_t\s+msi_message_number\s*;", b"uint8_t msi_message_number;", "MSI number type"),
    (rb"NagiPhxMsiCountState\s+msi_count_state\s*;", b"bool msi_count_state;", "MSI state type"),
    (rb"uint32_t\s+acquire_count\s*;", b"bool acquire_count;", "journal count types"),
    (rb"uint32_t\s+unwind_count\s*;", b"bool unwind_count;", "journal count types"),
    (rb"acquire_order\s*\[\s*NAGI_PHX_MAX_JOURNAL_STEPS\s*\]", b"acquire_order[1]", "acquire order capacity"),
    (rb"unwind_order\s*\[\s*NAGI_PHX_MAX_JOURNAL_STEPS\s*\]", b"unwind_order[1]", "unwind order capacity"),
    (rb"bool\s+enable_m5_runtime\s*;", b"uint32_t enable_m5_runtime;", "runtime enable flags"),
    (rb"uint32_t\s+gb_addr_config\s*;", b"uint64_t gb_addr_config;", "GFX config fields"),
    (rb"uint64_t\s+gpu_mc_addr\s*;\s*\n\s*uint32_t\s+length_dw\s*;",
     b"uint32_t gpu_mc_addr;\n    uint32_t length_dw;", "IB descriptor fields"),
    (rb"uint32_t\s+cp_eop_count\s*;", b"uint64_t cp_eop_count;", "IRQ drain stats fields"),
)


def compiler_env(environ):
    # A forced include from driver options can be absent from clang's -H trace.
    ignored = {"CL", "_CL_", "INCLUDE", "CPATH", "C_INCLUDE_PATH", "CCC_OVERRIDE_OPTIONS"}
    return {k: v for k, v in environ.items() if k.upper() not in ignored}


def check_includes(output, public, builtin):
    # clang -H emits a dot per level. Check the transitive closure, including quoted paths.
    seen = False
    for line in output.splitlines():
        match = re.fullmatch(r"\.+ (.+)", line)
        if match:
            path = Path(match[1]).resolve()
            if path == public:
                seen = True
            elif not path.is_relative_to(builtin):
                raise ValueError(f"non-public dependency: {path.name}")
    if not seen:
        raise ValueError("missing public header in clang include trace")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--include", type=Path, default=HERE.parents[1] / "driver/phoenix/include")
    parser.add_argument("--clang-cl", type=Path, help="Override the workspace compiler")
    parser.add_argument("--plan", action="store_true")
    args = parser.parse_args()
    compiler = args.clang_cl
    if compiler is None:
        if not os.environ.get("BC250_ROOT"):
            parser.error("set BC250_ROOT or use --clang-cl")
        compiler = Path(os.environ["BC250_ROOT"]) / "toolchain/llvm-23.1.4-win64/bin/clang-cl.exe"
    public = args.include.resolve() / HEADER
    command = [str(compiler.resolve()), "--no-default-config", "/nologo", "/TC", "/std:c17", "/Zs", "/W4", "/WX",
               "/clang:-ffreestanding", "/clang:-nostdlibinc", "/clang:-march=x86-64-v3",
               "/clang:-H", "/I" + str(public.parent), "-"]
    count = len(NEGATIVE_CASES) + len(FIELD_CASES) + 2
    if args.plan:
        print(subprocess.list2cmdline(command))
        print("Compile m2_phoenix_contract.c and run", count, "negative controls.")
        return

    env = compiler_env(os.environ)
    test = Path(__file__).resolve().with_suffix(".c")
    src = test.read_bytes()
    original = public.read_bytes()
    digest = hashlib.sha256(original).hexdigest()
    resource = subprocess.check_output([command[0], "--no-default-config", "/clang:-print-resource-dir"],
                                       env=env, timeout=30, text=True).strip()
    builtin = (Path(resource) / "include").resolve(strict=True)

    def compile_check(code):
        return subprocess.run(command, input=code, env=env, timeout=30,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT)

    result = compile_check(src)
    if result.returncode:
        raise SystemExit(result.stdout.decode(errors="replace") or "header compilation failed")
    check_includes(result.stdout.decode(errors="strict"), public.resolve(), builtin)
    inherited = dict(os.environ, CCC_OVERRIDE_OPTIONS="+/FIm2_must_not_be_included.h")
    if compiler_env(inherited) != env:
        raise SystemExit("forced include options reached clang")
    # Include the same assertions via a file. Compiling still works, but the dependency must fail.
    extra = compile_check(f'#include "{test.as_posix()}"\n'.encode("utf-8"))
    if extra.returncode:
        raise SystemExit(extra.stdout.decode(errors="replace") or "dependency control failed to compile")
    try:
        check_includes(extra.stdout.decode(errors="strict"), public.resolve(), builtin)
    except ValueError as exc:
        if str(exc) != f"non-public dependency: {test.name}":
            raise
    else:
        raise SystemExit("extra include accepted")

    def reject(code, reason):
        result = compile_check(code)
        diagnostic = result.stdout.decode(errors="replace")
        if result.returncode != 1 or not any("error: static assertion failed" in line and reason in line
                                             for line in diagnostic.splitlines()):
            raise SystemExit(f"missing rejection for {reason}\n{diagnostic}")

    for name, value, reason in NEGATIVE_CASES:
        prefix = f"#include <{HEADER}>\n#undef {name}\n#define {name}{value}\n"
        reject(prefix.encode("ascii") + src, reason)
    for pattern, replacement, reason in FIELD_CASES:
        modified, changes = re.subn(pattern, replacement, original)
        if changes != 1:
            raise SystemExit(f"cannot apply control for {reason}")
        reject(modified + b"\n" + src, reason)
    if hashlib.sha256(public.read_bytes()).hexdigest() != digest:
        raise SystemExit("header changed during the check")
    print(f"PASS Phoenix header {digest}, {count} negative controls")


if __name__ == "__main__":
    main()
