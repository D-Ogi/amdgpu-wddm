# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Build and gate the isolated Phoenix MIT library (ADR 0022).

Steps:
  1. Stage and verify all 237 pinned Linux v7.3 MIT files + apply explicit patches.
  2. Compile 18 AMD block files + internal services/order with clang-cl /kernel -mno-avx -mno-x87.
  3. Compile plain-C firmware/IH module with MSVC cl.exe /kernel /W4 /WX (pure WDK km headers).
  4. Audit writable globals across ALL 18 AMD block .obj files AND ALL svc .obj files.
  5. Rename all internal library symbols to nagi_phx_int_* via llvm-objcopy --redefine-syms
     and archive into nagi_phoenix.lib.
  6. Run strict symbol-prefix & BC-250 cross-resolution isolation gate (+ mandatory negative test).
  7. Link real WDK nagi_phoenix_gate.sys with /WHOLEARCHIVE:nagi_phoenix.lib (0 test substitutes),
     prove ALL 18 AMD block .obj files appear in nagi_phoenix_gate.map, and pass stackbudget (<= 4096 B),
     kmd_pe, llvm-objdump SIMD/FPU (ymm=0, zmm=0, x87=0), and 0 data-target call/jmp branches.
  8. Build and run test_phoenix_m2.exe linked against the exact same nagi_phoenix.lib.
"""
from __future__ import annotations

import argparse
import json
import os
import re
import subprocess
import sys
from pathlib import Path

sys.dont_write_bytecode = True

PHOENIX_BLOCKS = [
    "amdgpu/gfxhub_v3_0.c",
    "amdgpu/mmhub_v3_0_1.c",
    "amdgpu/hdp_v5_2.c",
    "amdgpu/nbio_v7_7.c",
    "amdgpu/gmc_v11_0.c",
    "amdgpu/ih_v6_0.c",
    "amdgpu/psp_v13_0_4.c",
    "amdgpu/imu_v11_0.c",
    "amdgpu/sdma_v6_0.c",
    "amdgpu/gfx_v11_0.c",
    "amdgpu/mes_v11_0.c",
    "amdgpu/soc21.c",
    "amdgpu/athub_v3_0.c",
    "amdgpu/lsdma_v6_0.c",
    "amdgpu/smuio_v13_0_6.c",
    "amdgpu/vcn_v4_0.c",
    "amdgpu/amdgpu_vcn.c",
    "pm/swsmu/smu13/smu_v13_0_4_ppt.c",
    "pm/swsmu/smu13/smu_v13_0.c",
    "pm/swsmu/smu_cmn.c",
]

VCN_BLOCKS = {
    "amdgpu/vcn_v4_0.c",
    "amdgpu/amdgpu_vcn.c",
}

VCN_SVC_SOURCES = {
    "svc/nagi_phx_svc_vcn.c",
}

VCN_DIRQL_ROOTS = {
    "vcn_v2_0_enc_ring_emit_fence",
    "vcn_v2_0_enc_ring_emit_ib",
    "vcn_v2_0_enc_ring_emit_reg_wait",
    "vcn_v2_0_enc_ring_emit_vm_flush",
    "vcn_v2_0_enc_ring_emit_wreg",
    "vcn_v2_0_enc_ring_insert_end",
}

VCN_DISPATCH_ROOTS = {
    "vcn_v4_0_process_interrupt",
    "vcn_v4_0_set_ras_interrupt_state",
}

# Shared release compile flags for all 4 library compile paths (AMD, DCN 3.1.4, svc, firmware).
KERNEL_LIB_COMMON_FLAGS = ["/kernel", "/GS-", "/O2", "/Zp8", "/Gy", "/Brepro", '/DNDEBUG']

PHOENIX_DISPLAY_BLOCKS = [
    "display/dmub/src/dmub_dcn31.c",
    "display/dmub/src/dmub_dcn314.c",
    "display/dmub/src/dmub_reg.c",
    "display/dmub/src/dmub_srv.c",
    "display/dmub/src/dmub_srv_stat.c",
    "display/dc/dml/dcn314/display_mode_vba_314.c",
    "display/dc/dml/dcn314/display_rq_dlg_calc_314.c",
    "display/dc/dml/display_mode_vba.c",
    "display/dc/dml/display_rq_dlg_helpers.c",
    "display/dc/dml/calcs/dcn_calc_math.c",
]

SVC_CLANG_SOURCES = [
    "svc/nagi_phx_adapter.c",
    "svc/nagi_phx_svc_os.c",
    "svc/nagi_phx_svc_mmio_pci.c",
    "svc/nagi_phx_svc_gmc_vm.c",
    "svc/nagi_phx_svc_ring_irq.c",
    "svc/nagi_phx_svc_fw_psp.c",
    "svc/nagi_phx_svc_gfx_mes_sdma.c",
    "svc/nagi_phx_svc_vcn.c",
    "svc/nagi_phx_svc_config.c",
    "svc/nagi_phx_svc_traps.c",
    "svc/nagi_phx_svc_dmub.c",
    "svc/nagi_phx_svc_dml314.c",
    "nagi_phx_order.c",
]

AMD_INC_SUBDIRS = [
    "include/asic_reg", "include", "amdgpu", "pm/inc", "pm/swsmu", "pm/swsmu/inc",
    "pm/swsmu/inc/pmfw_if", "pm/swsmu/smu13", "pm/swsmu/smu14", "acp/include",
    "display", "display/include", "display/modules/inc", "display/dc",
    "display/dc/inc", "display/dc/inc/hw", "display/dc/dml", "display/dc/dml/dcn314",
    "display/dc/dml/calcs", "display/dc/dsc", "display/dc/hwss", "display/dc/sspl",
    "display/dc/dml2_0", "display/dmub", "display/dmub/inc",
    "display/amdgpu_dm", "amdkfd", "ras/ras_mgr", "ras/rascore", "ras/core",
    "pm/powerplay/inc", "pm/powerplay/smumgr", "pm/powerplay/hwmgr", "pm/legacy-dpm",
]

# Read-only lookup tables in Linux v7.3 that lack `const` in upstream source, plus stateless ratelimit state.
APPROVED_AMD_WRITABLE_GLOBALS = {
    "mmhub_client_ids_v3_0_1",
    "sdma_v6_0_3_ras",
    "sriov_vcn_4_0_0_video_codecs_decode_array_vcn0",
    "sriov_vcn_4_0_0_video_codecs_decode_array_vcn1",
    "sriov_vcn_4_0_0_video_codecs_decode_vcn0",
    "sriov_vcn_4_0_0_video_codecs_decode_vcn1",
    "sriov_vcn_4_0_0_video_codecs_encode_array_vcn0",
    "sriov_vcn_4_0_0_video_codecs_encode_array_vcn1",
    "sriov_vcn_4_0_0_video_codecs_encode_vcn0",
    "sriov_vcn_4_0_0_video_codecs_encode_vcn1",
    "__smu_msg_v1_print_err_limited._rs",
    "pstate_policy_desc",
    "xgmi_plpd_policy_desc",
    "smu_v13_0_4_feature_mask_map",
    "smu_v13_0_4_message_map",
    "smu_v13_0_4_table_map",
    # Unmodified upstream dmub_srv.c non-314 register structs (never touched on DMUB_ASIC_DCN314).
    "dmub_srv_dcn32_regs",
    "dmub_srv_dcn35_regs",
    "dmub_srv_dcn42_regs",
    # Read-only upstream VCN 4.0 RAS/sysfs descriptors lacking `const`.
    "vcn_v4_0_ras",
    "dev_attr_vcn_reset_mask",
}

# Approved svc globals: Linux non-const extern module params (constant after start) + lock-free per-thread scope table.
APPROVED_SVC_WRITABLE_GLOBALS = {
    "g_phx_thread_scopes", "g_phx_tid_fn",
    "amdgpu_agp", "amdgpu_async_gfx_ring", "amdgpu_dpm", "amdgpu_emu_mode",
    "amdgpu_pp_feature_mask", "amdgpu_reset_method", "amdgpu_smu_pptable_id",
    "amdgpu_user_queue", "amdgpu_vm_fault_stop", "amdgpu_mes_log_enable",
    "amdgpu_vcnfw_log", "amdgpu_ras_in_intr",
}

KEEP_UNPREFIXED = {
    "memcpy", "memset", "memmove", "memcmp",
    "__chkstk", "__security_cookie", "__security_check_cookie",
    "_fltused",
}


def find_msvc_bin() -> Path:
    vswhere = Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")) / \
        r"Microsoft Visual Studio\Installer\vswhere.exe"
    vs = subprocess.check_output(
        [str(vswhere), "-latest", "-products", "*", "-property", "installationPath"],
        text=True,
    ).strip()
    msvc_root = Path(vs) / "VC" / "Tools" / "MSVC"
    latest = sorted(p for p in msvc_root.iterdir() if p.is_dir())[-1]
    return latest / "bin" / "Hostx64" / "x64"


def run(cmd: list[str], check: bool = True) -> subprocess.CompletedProcess:
    env = {k: v for k, v in os.environ.items() if k.upper() not in ("CL", "_CL_", "LINK", "_LINK_")}
    p = subprocess.run(cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
    if check and p.returncode != 0:
        print("CMD FAILED:", " ".join(cmd))
        print(p.stdout[-4000:])
        raise RuntimeError(f"Command failed rc={p.returncode}")
    return p


def collect_bc250_side_symbols(repo_dir: Path) -> set[str]:
    """Extract all non-static C function and global definitions recursively across BC-250 driver/shim, kmd, and common."""
    syms = {
        "amdgpu_device_rreg", "amdgpu_device_wreg", "kmalloc", "kfree",
        "udelay", "msleep", "soc15_program_register_sequence",
    }
    keywords = {"if", "for", "while", "switch", "return", "sizeof", "else", "do", "case", "typedef", "struct", "enum", "union"}
    fn_re = re.compile(r"^(?!\s*static\b)(?:[A-Za-z_][\w\s\*]+?)\b([A-Za-z_][A-Za-z0-9_]*)\s*\([^;]*\)\s*(?:\{|$)", re.M)
    data_re = re.compile(r"^(?!\s*(?:static|extern|typedef)\b)(?:const\s+)?(?:struct\s+|enum\s+|union\s+)?[A-Za-z_][\w\s\*]+?\b([A-Za-z_][A-Za-z0-9_]*)\s*(?:\[[^\]]*\])?\s*(?:=|;)", re.M)
    for sub in ("driver/shim", "driver/kmd", "driver/common"):
        d = repo_dir / sub
        if not d.is_dir():
            continue
        for cfile in d.rglob("*.c"):
            txt = cfile.read_text(encoding="utf-8", errors="ignore")
            for rx in (fn_re, data_re):
                for m in rx.finditer(txt):
                    name = m.group(1)
                    if name not in keywords and not name.startswith("nagi_phx_"):
                        syms.add(name)
    return syms


def parse_public_api_symbols(api_headers: list[Path]) -> set[str]:
    """Extract the exact set of public nagi_phx_* functions declared in public API headers."""
    syms: set[str] = set()
    for api_header in api_headers:
        txt = api_header.read_text(encoding="utf-8")
        found = set(re.findall(r"\b(nagi_phx_[a-z0-9_]+)\s*\(", txt))
        if not found:
            raise RuntimeError(f"Failed to parse public nagi_phx_* declarations from {api_header}")
        syms.update(found)
    return syms


def check_prefix_and_isolation(nm_exe: Path, lib_path: Path, forbidden_external_syms: set[str],
                               public_api_syms: set[str]) -> dict:
    p = run([str(nm_exe), "--defined-only", "--extern-only", str(lib_path)])
    defined_ext: set[str] = set()
    for line in p.stdout.splitlines():
        m = re.match(r"^[0-9a-fA-F]+\s+[A-Z]\s+(\S+)$", line.strip())
        if m:
            defined_ext.add(m.group(1))
    if not defined_ext:
        raise RuntimeError(f"Prefix gate failed: 0 external symbols found in {lib_path}")
    bad = sorted(s for s in defined_ext if not s.startswith("nagi_phx_"))
    if bad:
        raise RuntimeError(f"Prefix gate failed: unprefixed exported symbols: {bad[:20]}")
    non_int = {s for s in defined_ext if not s.startswith("nagi_phx_int_")}
    leaked_internal = sorted(non_int - public_api_syms)
    missing_public = sorted(public_api_syms - non_int)
    if leaked_internal or missing_public:
        raise RuntimeError(f"Public API surface mismatch! Leaked={leaked_internal}, Missing={missing_public}")

    pu = run([str(nm_exe), "--undefined-only", str(lib_path)])
    undef: set[str] = set()
    for line in pu.stdout.splitlines():
        parts = line.strip().split()
        if len(parts) == 2 and parts[0] == "U":
            undef.add(parts[1])
    external_undef = sorted(s for s in undef if s not in defined_ext)
    bad_undef = [s for s in external_undef if s not in KEEP_UNPREFIXED and not s.startswith("nagi_phx_")]
    if bad_undef:
        raise RuntimeError(f"Isolation gate failed: unresolved non-CRT external symbols: {bad_undef[:20]}")
    overlap = sorted((defined_ext | set(external_undef)) & forbidden_external_syms)
    if overlap:
        raise RuntimeError(f"Cross-resolution gate failed: symbols collide with BC-250 side: {overlap[:20]}")
    return {"defined_ext_count": len(defined_ext), "public_api_count": len(non_int), "external_undef": external_undef}


def audit_data_target_branches(nm_exe: Path, objdump_exe: Path, objs: list[Path]) -> int:
    """Verify 0 call/jmp relocation targets resolve to data symbols across all library objects (ADR 0022)."""
    data_syms: set[str] = set()
    for o in objs:
        p = run([str(nm_exe), "--defined-only", str(o)])
        for line in p.stdout.splitlines():
            m = re.match(r"^[0-9a-fA-F]+\s+([BbDdRrCc])\s+(\S+)$", line.strip())
            if m:
                data_syms.add(m.group(2))
    bad_calls: list[str] = []
    for o in objs:
        p = run([str(objdump_exe), "-dr", "--no-show-raw-insn", str(o)])
        prev_branch = False
        for line in p.stdout.splitlines():
            if "IMAGE_REL_AMD64_REL32" in line:
                if prev_branch:
                    parts = line.strip().split()
                    if parts and parts[-1] in data_syms:
                        bad_calls.append(f"{o.name}->{parts[-1]}")
                prev_branch = False
            elif "\t" in line:
                # Direct call/jmp/jcc tail-call (no '*' memory-indirect dereference of a const vtable slot)
                prev_branch = bool(re.search(r"\b(callq?|jmpq?|j[a-z]{1,3})\s+(?!\*)", line.lower()))
            else:
                prev_branch = False
    if bad_calls:
        raise RuntimeError(f"Data-target branch gate FAILED: {bad_calls[:20]}")
    return 0


def audit_simd_objdump(objdump_exe: Path, sys_path: Path) -> dict:
    p = run([str(objdump_exe), "-d", "--no-show-raw-insn", str(sys_path)])
    ymm = zmm = x87 = xmm = sse_fp = 0
    xmm_re = re.compile(r"\b%?xmm\d+\b")
    ymm_re = re.compile(r"\b%?ymm\d+\b")
    zmm_re = re.compile(r"\b%?zmm\d+\b")
    x87_ops = re.compile(r"\b(fld|fst|fstp|fadd|fsub|fmul|fdiv|fild|fist|fxch|fcom|fucom|fnst|finit|fninit)\b")
    sse_fp_ops = re.compile(
        r"\b(addss|subss|mulss|divss|sqrtss|rcpss|rsqrtss|minss|maxss|comiss|ucomiss|"
        r"addsd|subsd|mulsd|divsd|sqrtsd|minsd|maxsd|comisd|ucomisd|"
        r"addps|subps|mulps|divps|sqrtps|minps|maxps|addpd|subpd|mulpd|divpd|sqrtpd|minpd|maxpd|"
        r"cvtss2sd|cvtsd2ss|cvtsi2ss|cvtsi2sd|cvtss2si|cvtsd2si|cvttss2si|cvttsd2si|"
        r"cvtdq2ps|cvtdq2pd|cvtps2dq|cvtpd2dq|cvttps2dq|cvttpd2dq)\b"
    )
    for line in p.stdout.splitlines():
        if "\t" not in line:
            continue
        # Strip trailing symbol/address comments after '#' so symbol names never false-match.
        code_part = line.split("#", 1)[0].lower()
        if ymm_re.search(code_part):
            ymm += 1
        if zmm_re.search(code_part):
            zmm += 1
        if xmm_re.search(code_part):
            xmm += 1
        if x87_ops.search(code_part):
            x87 += 1
        if sse_fp_ops.search(code_part):
            sse_fp += 1
    return {"xmm": xmm, "sse_fp": sse_fp, "ymm": ymm, "zmm": zmm, "x87": x87}


def build_obj_callgraph(objdump_exe: Path, readobj_exe: Path, objs: list[Path]) -> tuple[dict[str, set[str]], dict[str, set[str]]]:
    """Return (callees_by_fn, refs_by_fn) across compiled COFF objects using llvm-objdump -dr + section-indexed .rdata vtable edges."""
    callees: dict[str, set[str]] = {}
    refs: dict[str, set[str]] = {}
    rdata_fn_ptrs: dict[str, set[str]] = {}
    defined_fns: set[str] = set()
    for o in objs:
        dis = run([str(objdump_exe), "-dr", "--no-show-raw-insn", str(o)]).stdout
        cur_fn: str | None = None
        prev_branch = False
        for line in dis.splitlines():
            m_fn = re.match(r"^[0-9a-fA-F]+\s+<([^>]+)>:$", line.strip())
            if m_fn:
                cur_fn = m_fn.group(1)
                defined_fns.add(cur_fn)
                callees.setdefault(cur_fn, set())
                refs.setdefault(cur_fn, set())
                prev_branch = False
                continue
            if not cur_fn:
                continue
            if "IMAGE_REL_AMD64_" in line:
                parts = line.strip().split()
                if parts:
                    sym = parts[-1]
                    refs[cur_fn].add(sym)
                    if prev_branch:
                        callees[cur_fn].add(sym)
                prev_branch = False
            elif "\t" in line:
                prev_branch = bool(re.search(r"\b(callq?|jmpq?|j[a-z]{1,3})\s+(?!\*)", line.lower()))
            else:
                prev_branch = False
    # Map const vtable / ops-struct symbols in .rdata to target functions keyed by 1-based COFF section number
    # (prevents COMDAT .rdata section-name collisions under clang-cl /Gy /GF).
    for o in objs:
        ro = run([str(readobj_exe), "--relocations", "--symbols", str(o)]).stdout
        rdata_relocs: dict[int, list[tuple[int, str]]] = {}
        sec_syms: dict[int, list[tuple[int, str]]] = {}
        mode: str | None = None
        cur_rdata_sec: int | None = None
        cur_sym_name: str | None = None
        cur_sym_val: int | None = None
        for line in ro.splitlines():
            s = line.strip()
            if s == "Relocations [":
                mode = "relocs"
                cur_rdata_sec = None
                continue
            if s == "Symbols [":
                mode = "symbols"
                cur_sym_name = None
                cur_sym_val = None
                continue
            if mode == "relocs":
                m_sec = re.match(r"^Section \((\d+)\) (\S+) \{$", s)
                if m_sec:
                    sec_num = int(m_sec.group(1))
                    sec_name = m_sec.group(2)
                    cur_rdata_sec = sec_num if sec_name.startswith(".rdata") else None
                    continue
                if cur_rdata_sec is not None and "IMAGE_REL_AMD64_ADDR64" in s:
                    m_rel = re.match(r"^0x([0-9A-Fa-f]+)\s+IMAGE_REL_AMD64_ADDR64\s+(\S+)\s+\(\d+\)$", s)
                    if m_rel:
                        tgt = m_rel.group(2)
                        if tgt in defined_fns:
                            rdata_relocs.setdefault(cur_rdata_sec, []).append((int(m_rel.group(1), 16), tgt))
            elif mode == "symbols":
                if s == "Symbol {":
                    cur_sym_name = None
                    cur_sym_val = None
                elif s.startswith("Name: "):
                    cur_sym_name = s[6:].strip()
                elif s.startswith("Value: "):
                    try:
                        cur_sym_val = int(s[7:].strip(), 0)
                    except ValueError:
                        cur_sym_val = None
                elif s.startswith("Section: ") and cur_sym_name and cur_sym_val is not None:
                    m_s = re.match(r"^Section:\s+(\S+)\s+\((\d+)\)$", s)
                    if m_s and m_s.group(1).startswith(".rdata"):
                        sec_num = int(m_s.group(2))
                        if sec_num in rdata_relocs and not cur_sym_name.startswith("."):
                            sec_syms.setdefault(sec_num, []).append((cur_sym_val, cur_sym_name))
        for sec_num, rels in rdata_relocs.items():
            slist = sorted(sec_syms.get(sec_num, []))
            if not slist:
                continue
            for off, tgt in rels:
                owner = None
                for soff, sname in slist:
                    if soff <= off:
                        owner = sname
                    else:
                        break
                if owner:
                    rdata_fn_ptrs.setdefault(owner, set()).add(tgt)
    for fn, sym_refs in refs.items():
        for r in sym_refs:
            if r in rdata_fn_ptrs:
                callees[fn].update(rdata_fn_ptrs[r])
    return callees, refs


def audit_call_chain_stack(repo_dir: Path, objdump_exe: Path, readobj_exe: Path, prefixed_objs: list[Path],
                           sys_path: Path, map_path: Path, limit_bytes: int = 4096,
                           dml_limit_bytes: int = 8192) -> tuple[int, str, int, str]:
    """Compute worst-case static call-chain stack depth from every public nagi_phx_* entry point."""
    import struct
    sys.path.insert(0, str(repo_dir / "tools" / "win"))
    import stackbudget  # type: ignore

    img = stackbudget.Image(str(sys_path))
    symbols = stackbudget.read_map(str(map_path), img.base)
    frames: dict[str, int] = {}
    for off in range(0, img.pdata_size, 12):
        begin, _end, unwind = struct.unpack("<III", img.at(img.pdata_rva + off, 12))
        if unwind == 0 or (unwind & 1):
            continue
        try:
            b, root = stackbudget.frame_bytes(img, unwind, None, begin)
        except ValueError:
            continue
        at = root if root is not None else begin
        nm = stackbudget.name_of(symbols, at)
        if nm and "+" not in nm:
            frames[nm] = max(frames.get(nm, 0), b)

    callees, _refs = build_obj_callgraph(objdump_exe, readobj_exe, prefixed_objs)
    public_entries = sorted(fn for fn in callees if fn.startswith("nagi_phx_") and not fn.startswith("nagi_phx_int_"))
    memo: dict[str, int] = {}

    def max_chain(fn: str, stack_seen: set[str]) -> int:
        if fn in memo:
            return memo[fn]
        if fn in stack_seen:
            return 0
        stack_seen.add(fn)
        own = frames.get(fn, 0) + 8  # +8 for return address on x64 call
        best_child = 0
        for c in callees.get(fn, ()):
            if c in callees or c in frames:
                best_child = max(best_child, max_chain(c, stack_seen))
        stack_seen.remove(fn)
        total = own + best_child
        memo[fn] = total
        return total

    # Identify all functions reachable from DML314 validation (PASSIVE_LEVEL-only floating-point solver).
    dml_entries = [e for e in public_entries if e.startswith("nagi_phx_dml314_")]
    dml_reachable: set[str] = set()
    dq = list(dml_entries)
    while dq:
        cur = dq.pop()
        if cur in dml_reachable:
            continue
        dml_reachable.add(cur)
        for nxt in callees.get(cur, ()):
            if nxt not in dml_reachable:
                dq.append(nxt)
    # Also include uncalled DML314 helper functions (e.g. dml314_rq_dlg_calc_314) in the DML set.
    for fn in set(callees.keys()) | set(frames.keys()):
        if (fn.startswith("nagi_phx_int_dml") or fn.startswith("nagi_phx_int_UseMinimumDCFCLK") or
                fn.startswith("nagi_phx_int_DISPCLK") or fn.startswith("nagi_phx_int_Calculate")):
            dml_reachable.add(fn)

    worst_pub = 0
    worst_pub_entry = "<none>"
    worst_dml = 0
    worst_dml_entry = "<none>"
    for ent in public_entries:
        depth = max_chain(ent, set())
        if ent in dml_entries:
            if depth > worst_dml:
                worst_dml = depth
                worst_dml_entry = ent
        else:
            if depth > worst_pub:
                worst_pub = depth
                worst_pub_entry = ent

    worst_all = 0
    worst_all_entry = "<none>"
    for fn in sorted((set(callees.keys()) | set(frames.keys())) - dml_reachable):
        depth = max_chain(fn, set())
        if depth > worst_all:
            worst_all = depth
            worst_all_entry = fn
    combined_bound = worst_pub + worst_all
    if combined_bound > limit_bytes:
        raise RuntimeError(
            f"Call-chain stack budget FAILED: public({worst_pub_entry}={worst_pub} B) + "
            f"vtable_bound({worst_all_entry}={worst_all} B) = {combined_bound} B > {limit_bytes} B"
        )
    if worst_dml > dml_limit_bytes:
        raise RuntimeError(
            f"DML314 PASSIVE call-chain stack budget FAILED: {worst_dml_entry}={worst_dml} B > {dml_limit_bytes} B"
        )
    return (
        combined_bound,
        f"{worst_pub_entry}({worst_pub}B)+{worst_all_entry}({worst_all}B)",
        worst_dml,
        f"{worst_dml_entry}({worst_dml}B)",
    )


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--root", default=os.environ.get("BC250_ROOT"))
    ap.add_argument("--out", required=True)
    ap.add_argument("--flavour", choices=("release", "lab"), default="release")
    ap.add_argument("--lib-only", action="store_true",
                    help="build and verify nagi_phoenix.lib with Step 7 gate .sys link (skip host tests)")
    args = ap.parse_args()
    if not args.root:
        ap.error("set --root or the BC250_ROOT environment variable")

    phx_dir = Path(__file__).resolve().parent.parent
    repo_dir = phx_dir.parent.parent
    root = Path(args.root)
    out = Path(args.out)
    staged = out / "staged_linux73"
    obj_raw = out / "obj_raw"
    obj_pref = out / "obj_prefixed"
    for d in (out, staged, obj_raw, obj_pref):
        d.mkdir(parents=True, exist_ok=True)

    llvm_bin = root / "toolchain" / "llvm-23.1.4-win64" / "bin"
    clang_cl = llvm_bin / "clang-cl.exe"
    objcopy = llvm_bin / "llvm-objcopy.exe"
    nm_exe = llvm_bin / "llvm-nm.exe"
    objdump = llvm_bin / "llvm-objdump.exe"
    readobj = llvm_bin / "llvm-readobj.exe"
    msvc_bin = find_msvc_bin()
    cl_exe = msvc_bin / "cl.exe"
    lib_exe = msvc_bin / "lib.exe"
    link_exe = msvc_bin / "link.exe"
    kits = root / "toolchain" / "nuget"
    kit_ver = "10.0.26100.0"
    wdk = kits / "microsoft.windows.wdk.x64" / "c"
    sdk = kits / "microsoft.windows.sdk.cpp" / "c"

    print("=== 1. Stage & verify pinned MIT Linux v7.3 files + patches ===")
    linux_repo = root / "ref" / "linux-src"
    if not args.lib_only:
        run([sys.executable, "-I", "-B", str(phx_dir / "tools" / "stage_linux_v73.py"), "--linux-repo", str(linux_repo), "--check"])
    run([sys.executable, "-I", "-B", str(phx_dir / "tools" / "stage_linux_v73.py"), "--linux-repo", str(linux_repo), "--out", str(staged)])

    amd_root = staged / "drivers" / "gpu" / "drm" / "amd"
    compat = phx_dir / "compat"
    own_incs = [str(phx_dir / "include"), str(phx_dir / "svc")]
    sys_incs = [
        str(compat),
        str(compat / "fwd"),
        str(staged / "include"),
    ] + [str(amd_root.joinpath(*s.split("/"))) for s in AMD_INC_SUBDIRS] + [
        str(staged / "include" / "uapi"),
    ]
    inc_flags = [f"/I{i}" for i in own_incs] + [f"/imsvc{i}" for i in sys_incs]

    is_release = (args.flavour == "release")
    amd_block_list = [rel for rel in PHOENIX_BLOCKS if not (is_release and rel in VCN_BLOCKS)]
    svc_source_list = [rel for rel in SVC_CLANG_SOURCES if not (is_release and rel in VCN_SVC_SOURCES)]

    print(f"=== 2. Compile {len(amd_block_list)} AMD Phoenix blocks + {len(PHOENIX_DISPLAY_BLOCKS)} DCN 3.1.4 MIT display blocks + {len(svc_source_list)} closed services ({args.flavour}, clang-cl /kernel -mno-avx -mno-x87) ===")
    amd_objs: list[Path] = []
    disp_objs: list[Path] = []
    compat_mtime = max(p.stat().st_mtime for p in compat.rglob("*.h"))
    patch_mtime = max((p.stat().st_mtime for p in (phx_dir / "patches").glob("*.patch")), default=0.0)
    meta_mtime = max(Path(__file__).stat().st_mtime, (phx_dir / "vendor_manifest.json").stat().st_mtime)
    for rel in amd_block_list:
        src = amd_root.joinpath(*rel.split("/"))
        obj = obj_raw / ("amd_" + rel.replace("/", "_")[:-2] + ".obj")
        if not (obj.is_file() and obj.stat().st_mtime > max(src.stat().st_mtime, compat_mtime, patch_mtime, meta_mtime)):
            run([
                str(clang_cl), "/nologo", "/c", "/TC", "/GF",
                *KERNEL_LIB_COMMON_FLAGS,
                "-mno-avx", "-mno-avx2", "-mno-avx512f", "-mno-x87",
                "-Wno-everything", "/D__KERNEL__", "/DLITTLEENDIAN_CPU",
                f"/Fo{obj}",
            ] + inc_flags + [str(src)])
        amd_objs.append(obj)

    for rel in PHOENIX_DISPLAY_BLOCKS:
        src = amd_root.joinpath(*rel.split("/"))
        obj = obj_raw / ("disp_" + rel.replace("/", "_")[:-2] + ".obj")
        if not (obj.is_file() and obj.stat().st_mtime > max(src.stat().st_mtime, compat_mtime, patch_mtime, meta_mtime)):
            run([
                str(clang_cl), "/nologo", "/c", "/TC", "/GF",
                *KERNEL_LIB_COMMON_FLAGS,
                "-mno-avx", "-mno-avx2", "-mno-avx512f", "-mno-x87",
                "-Wno-everything", "/D__KERNEL__", "/DLITTLEENDIAN_CPU",
                "/DCONFIG_DRM_AMD_DC", "/DCONFIG_DRM_AMD_DC_FP", "/DBUILD_FEATURE_TIMING_SYNC=0",
                f"/Fo{obj}",
            ] + inc_flags + [str(src)])
        disp_objs.append(obj)

    svc_flags = [
        str(clang_cl), "/nologo", "/c", "/TC", "/W4", "/WX", "/GF",
        *KERNEL_LIB_COMMON_FLAGS,
        "-mno-avx", "-mno-avx2", "-mno-avx512f", "-mno-x87",
        "-Wno-unused-parameter", "-Wno-gnu-statement-expression",
        "-Wno-visibility", "-Wno-gnu-zero-variadic-macro-arguments",
        "-Wno-sign-compare", "-Wno-missing-field-initializers",
        "/D__KERNEL__", "/DLITTLEENDIAN_CPU",
        "/DCONFIG_DRM_AMD_DC", "/DCONFIG_DRM_AMD_DC_FP", "/DBUILD_FEATURE_TIMING_SYNC=0",
    ] + (["/DNAGI_PHX_RELEASE_NO_VCN"] if is_release else []) + inc_flags
    svc_objs: list[Path] = []
    for rel in svc_source_list:
        src = phx_dir.joinpath(*rel.split("/"))
        obj = obj_raw / ("svc_" + rel.replace("/", "_")[:-2] + ".obj")
        run(svc_flags + [f"/Fo{obj}", str(src)])
        svc_objs.append(obj)

    print("=== 3. Compile plain-C firmware/IH module with MSVC cl.exe /kernel /W4 /WX ===")
    fw_obj = obj_pref / "nagi_phx_firmware.obj"
    run([
        str(cl_exe), "/nologo", "/c", "/TC", "/W4", "/WX",
        *KERNEL_LIB_COMMON_FLAGS,
        "/D_AMD64_", "/DAMD64", "/D_WIN64", "/DWINNT=1",
        f"/I{phx_dir / 'include'}",
        f"/I{wdk}\\Include\\{kit_ver}\\km",
        f"/I{wdk}\\Include\\{kit_ver}\\km\\crt",
        f"/I{wdk}\\Include\\{kit_ver}\\shared",
        f"/I{sdk}\\Include\\{kit_ver}\\shared",
        f"/Fo{fw_obj}",
        str(phx_dir / "nagi_phx_firmware.c"),
    ])

    print("=== 4. Audit writable globals in ALL 18 AMD + 10 display blocks, ALL svc objects, AND firmware module (ADR 0022) ===")
    unapproved_globals: list[str] = []
    for o in amd_objs + disp_objs:
        p = run([str(nm_exe), "--defined-only", str(o)])
        for line in p.stdout.splitlines():
            m = re.match(r"^[0-9a-fA-F]+\s+[BbDdCc]\s+(\S+)$", line.strip())
            if m and m.group(1) not in APPROVED_AMD_WRITABLE_GLOBALS:
                unapproved_globals.append(f"{o.name}:{m.group(1)}")
    for o in svc_objs + [fw_obj]:
        p = run([str(nm_exe), "--defined-only", str(o)])
        for line in p.stdout.splitlines():
            m = re.match(r"^[0-9a-fA-F]+\s+[BbDdCc]\s+(\S+)$", line.strip())
            if m and m.group(1) not in APPROVED_SVC_WRITABLE_GLOBALS:
                unapproved_globals.append(f"{o.name}:{m.group(1)}")
    if unapproved_globals:
        raise RuntimeError(f"Mutable-global gate FAILED: {unapproved_globals}")
    print(f"  GLOBALS GATE PASS: 0 unapproved mutable globals across all {len(amd_objs)} AMD + {len(disp_objs)} display + {len(svc_objs)} svc + firmware objects")

    # Verify 100% of non-CRT external symbols imported by the 18 AMD blocks are documented in g_service_catalog.
    amd_defined: set[str] = set()
    amd_undef: set[str] = set()
    for o in amd_objs:
        for line in run([str(nm_exe), "--defined-only", "--extern-only", str(o)]).stdout.splitlines():
            parts = line.strip().split()
            if len(parts) >= 3:
                amd_defined.add(parts[2])
        for line in run([str(nm_exe), "--undefined-only", str(o)]).stdout.splitlines():
            parts = line.strip().split()
            if len(parts) == 2 and parts[0] == "U":
                amd_undef.add(parts[1])
    amd_imports = (amd_undef - amd_defined) - KEEP_UNPREFIXED
    traps_src = (phx_dir / "svc" / "nagi_phx_svc_traps.c").read_text(encoding="utf-8")
    catalog_syms = {
        m.group(1) for m in re.finditer(r'\{\s*"([^"]+)"\s*,\s*\'[A-F]\'', traps_src)
    }
    missing_cat = sorted(amd_imports - catalog_syms)
    extra_cat = sorted(catalog_syms - amd_imports)
    if missing_cat or (not is_release and extra_cat):
        raise RuntimeError(f"Service catalog mismatch! Missing={missing_cat}, Extra={extra_cat}")
    skipped_vcn_syms = set(extra_cat) if is_release else set()
    # Verify ZERO DIRQL- or DISPATCH-cataloged services, public DIRQL/DISPATCH entrypoints, AND indirect
    # vtable targets can transitively reach thread-scope state OR call lower-IRQL services
    # (DIRQL -> {DISPATCH, PASSIVE}, DISPATCH -> PASSIVE; fail closed if any non-data root is missing!).
    dirql_catalog_syms = {
        m.group(1) for m in re.finditer(
            r'\{\s*"([^"]+)"\s*,\s*\'[A-F]\'\s*,\s*"[^"]+"\s*,\s*NAGI_PHX_IRQL_DIRQL\b',
            traps_src)
    }
    dispatch_catalog_syms = {
        m.group(1) for m in re.finditer(
            r'\{\s*"([^"]+)"\s*,\s*\'[A-F]\'\s*,\s*"[^"]+"\s*,\s*NAGI_PHX_IRQL_DISPATCH\b',
            traps_src)
    }
    passive_catalog_syms = {
        m.group(1) for m in re.finditer(
            r'\{\s*"([^"]+)"\s*,\s*\'[A-F]\'\s*,\s*"[^"]+"\s*,\s*NAGI_PHX_IRQL_PASSIVE\b',
            traps_src)
    }
    dirql_roots = dirql_catalog_syms | {
        # All DIRQL-documented public APIs (nagi_phoenix_api.h)
        "nagi_phx_adapter_size",
        "nagi_phx_validate_inventory",
        "nagi_phx_validate_m4_inventory",
        "nagi_phx_get_status",
        "nagi_phx_get_journal",
        "nagi_phx_report_host_fault",
        "nagi_phx_addr_flush_gpu_tlb",
        "nagi_phx_addr_flush_hdp_device",
        "nagi_phx_addr_flush_hdp_direct",
        "nagi_phx_addr_mc2pa",
        "nagi_phx_addr_validate_contiguous_dma_pages",
        "nagi_phx_fw_list",
        "nagi_phx_fw_enumerate_rlc",
        "nagi_phx_fw_plan_staging",
        "nagi_phx_gfx_get_config",
        "nagi_phx_gfx_get_fw_features",
        "nagi_phx_gfx_set_power_state",
        "nagi_phx_gfx_check_readable",
        "nagi_phx_queue_read_fence",
        "nagi_phx_queue_read_diag",
        "nagi_phx_psp_get_load_trace",
        "nagi_phx_queue_mes_build_map_legacy",
        "nagi_phx_queue_mes_build_unmap_legacy",
        "nagi_phx_queue_mes_build_reset_legacy",
        "nagi_phx_irq_validate_msi",
        "nagi_phx_irq_decode_iv",
        "nagi_phx_irq_classify_sdma_trap",
        "nagi_phx_sdma_arm_copy_boundary",
        "nagi_phx_sdma_record_trap_irq",
        "nagi_phx_sdma_verify_copy_proof",
        "nagi_phx_sdma_read_ring_ptrs",
        "nagi_phx_sdma_reset_copy_boundary",
        "nagi_phx_check_doorbell_bounds",
        "nagi_phx_dmub_classify_hw_state",
        "nagi_phx_dmub_seg2_reg_allowed",
        "nagi_phx_dmub_has_resident_bo",
        "nagi_phx_dmub_is_ready",
        "nagi_phx_dml314_workspace_size",
        # DIRQL AMD block functions & ring/IH vtable callbacks
        "hdp_v5_2_flush_hdp",
        "nbio_v7_7_get_memsize",
        "mmhub_v3_0_1_get_invalidate_req",
        "gfxhub_v3_0_get_invalidate_req",
        "gfx_v11_0_ring_begin_use",
        "gfx_v11_0_ring_end_use",
        "gfx_v11_0_ring_get_rptr_gfx",
        "gfx_v11_0_ring_get_wptr_gfx",
        "gfx_v11_0_ring_set_wptr_gfx",
        "gfx_v11_0_ring_get_rptr_compute",
        "gfx_v11_0_ring_get_wptr_compute",
        "gfx_v11_0_ring_set_wptr_compute",
        "gfx_v11_0_ring_emit_ib_gfx",
        "gfx_v11_0_ring_emit_ib_compute",
        "gfx_v11_0_ring_emit_fence",
        "gfx_v11_0_ring_emit_fence_kiq",
        "gfx_v11_0_ring_emit_pipeline_sync",
        "gfx_v11_0_ring_emit_vm_flush",
        "gfx_v11_0_ring_emit_gds_switch",
        "gfx_v11_0_ring_emit_hdp_flush",
        "gfx_v11_0_ring_emit_cntxcntl",
        "gfx_v11_0_ring_emit_gfx_shadow",
        "gfx_v11_0_ring_emit_init_cond_exec",
        "gfx_v11_0_ring_emit_frame_cntl",
        "gfx_v11_0_ring_emit_rreg",
        "gfx_v11_0_ring_emit_wreg",
        "gfx_v11_0_ring_emit_reg_wait",
        "gfx_v11_0_ring_emit_reg_write_reg_wait",
        "gfx_v11_0_emit_mem_sync",
        "gfx_v11_0_ring_emit_cleaner_shader",
        "gfx_v11_ring_insert_nop",
        "mes_v11_0_ring_get_rptr",
        "mes_v11_0_ring_get_wptr",
        "mes_v11_0_ring_set_wptr",
        "psp_v13_0_4_ring_set_wptr",
        "sdma_v6_0_ring_get_rptr",
        "sdma_v6_0_ring_get_wptr",
        "sdma_v6_0_ring_set_wptr",
        "sdma_v6_0_ring_emit_ib",
        "sdma_v6_0_ring_emit_mem_sync",
        "sdma_v6_0_ring_emit_fence",
        "sdma_v6_0_ring_emit_pipeline_sync",
        "sdma_v6_0_ring_emit_vm_flush",
        "sdma_v6_0_ring_emit_hdp_flush",
        "sdma_v6_0_ring_insert_nop",
        "sdma_v6_0_ring_pad_ib",
        "sdma_v6_0_ring_emit_wreg",
        "sdma_v6_0_ring_emit_reg_wait",
        "sdma_v6_0_ring_emit_reg_write_reg_wait",
        "sdma_v6_0_ring_init_cond_exec",
        "ih_v6_0_get_wptr",
        "ih_v6_0_set_rptr",
        "vcn_v2_0_enc_ring_emit_fence",
        "vcn_v2_0_enc_ring_emit_ib",
        "vcn_v2_0_enc_ring_emit_reg_wait",
        "vcn_v2_0_enc_ring_emit_vm_flush",
        "vcn_v2_0_enc_ring_emit_wreg",
        "vcn_v2_0_enc_ring_insert_end",
    }
    dispatch_roots = dispatch_catalog_syms | {
        "nagi_phx_irq_drain_dpc",
        # ALL indirect IRQ .set and .process vtable callbacks (DISPATCH-callable via amdgpu_irq_*/IH DPC)
        "gmc_v11_0_vm_fault_interrupt_state",
        "gmc_v11_0_process_interrupt",
        "gmc_v11_0_ecc_interrupt_state",
        "amdgpu_umc_process_ecc_irq",
        "ih_v6_0_self_irq",
        "sdma_v6_0_set_trap_irq_state",
        "sdma_v6_0_process_trap_irq",
        "sdma_v6_0_process_fence_irq",
        "sdma_v6_0_process_illegal_inst_irq",
        "gfx_v11_0_set_eop_interrupt_state",
        "gfx_v11_0_eop_irq",
        "gfx_v11_0_set_priv_reg_fault_state",
        "gfx_v11_0_priv_reg_irq",
        "gfx_v11_0_set_bad_op_fault_state",
        "gfx_v11_0_bad_op_irq",
        "gfx_v11_0_set_priv_inst_fault_state",
        "gfx_v11_0_priv_inst_irq",
        "gfx_v11_0_rlc_gc_fed_irq",
        "smu_v13_0_set_irq_state",
        "smu_v13_0_irq_process",
        "vcn_v4_0_process_interrupt",
        "vcn_v4_0_set_ras_interrupt_state",
    }
    scope_syms = {
        "g_phx_thread_scopes", "g_phx_tid_fn",
        "nagi_phx_scope_enter", "nagi_phx_scope_leave",
        "nagi_phx_scope_release_if_held", "nagi_phx_scope_reenter_count", "nagi_phx_scope_current",
        "nagi_phx_scope_spinlock_enter", "nagi_phx_scope_spinlock_leave", "nagi_phx_scope_spinlock_depth",
        "nagi_phx_scope_account_dispatch_stall", "scope_slot_current",
    }
    all_raw_objs = svc_objs + amd_objs + disp_objs + [fw_obj]
    data_only_syms: set[str] = set()
    for o in all_raw_objs:
        for line in run([str(nm_exe), "--defined-only", str(o)]).stdout.splitlines():
            m_d = re.match(r"^[0-9a-fA-F]+\s+[BbDdRrCc]\s+(\S+)$", line.strip())
            if m_d:
                data_only_syms.add(m_d.group(1))
    callees_all, refs_all = build_obj_callgraph(objdump, readobj, all_raw_objs)
    if is_release:
        dirql_roots -= (skipped_vcn_syms | VCN_DIRQL_ROOTS)
        dispatch_roots -= (skipped_vcn_syms | VCN_DISPATCH_ROOTS)
    all_checked_roots = dirql_roots | dispatch_roots
    missing_dirql_roots = sorted(r for r in all_checked_roots if r not in callees_all and r not in data_only_syms)
    if missing_dirql_roots:
        raise RuntimeError(f"DIRQL/DISPATCH gate missing root functions from callgraph (fail-closed): {missing_dirql_roots}")
    dirql_scope_bad: list[str] = []
    irql_inv_bad: list[str] = []
    for root_fn in sorted(all_checked_roots):
        if root_fn in data_only_syms and root_fn not in callees_all:
            continue
        is_dirql_root = root_fn in dirql_roots
        forbidden_callees = (dispatch_catalog_syms | passive_catalog_syms) if is_dirql_root else passive_catalog_syms
        visited: set[str] = set()
        queue = [root_fn]
        while queue:
            cur = queue.pop(0)
            if cur in visited:
                continue
            visited.add(cur)
            hit = sorted(refs_all.get(cur, set()) & scope_syms)
            if hit:
                dirql_scope_bad.append(f"{root_fn}->{cur}->{hit}")
            if cur != root_fn and cur in forbidden_callees:
                lvl = "DISPATCH" if cur in dispatch_catalog_syms else "PASSIVE"
                src_lvl = "DIRQL" if is_dirql_root else "DISPATCH"
                irql_inv_bad.append(f"{root_fn}({src_lvl})->{cur}({lvl})")
            for nxt in callees_all.get(cur, ()):
                if nxt not in visited:
                    queue.append(nxt)
    if dirql_scope_bad:
        raise RuntimeError(f"DIRQL/DISPATCH transitive global-scope gate FAILED: {dirql_scope_bad[:10]}")
    if irql_inv_bad:
        raise RuntimeError(f"DIRQL/DISPATCH catalog IRQL inversion gate FAILED: {irql_inv_bad[:10]}")
    print(f"  SERVICE CATALOG GATE PASS: {len(amd_imports)}/{len(amd_imports)} exact 1:1 match, 0 transitive DIRQL/DISPATCH scope refs & 0 IRQL inversions ({len(dirql_roots)} DIRQL + {len(dispatch_roots)} DISPATCH roots checked)")

    print("=== 5. Prefix internal symbols via llvm-objcopy --redefine-syms -> nagi_phoenix.lib ===")
    public_api_syms = parse_public_api_symbols([
        phx_dir / "include" / "nagi_phoenix_api.h",
        phx_dir / "include" / "nagi_phx_dcn314_api.h",
    ])
    internal_objs = amd_objs + disp_objs + svc_objs
    to_rename: dict[str, str] = {}
    for o in internal_objs:
        p = run([str(nm_exe), "--defined-only", "--extern-only", str(o)])
        for line in p.stdout.splitlines():
            m = re.match(r"^[0-9a-fA-F]+\s+[A-Z]\s+(\S+)$", line.strip())
            if m:
                sym = m.group(1)
                if sym in KEEP_UNPREFIXED or sym in public_api_syms or sym.startswith("nagi_phx_int_"):
                    continue
                if sym.startswith("nagi_phx_"):
                    to_rename[sym] = "nagi_phx_int_svc_" + sym[len("nagi_phx_"):]
                else:
                    to_rename[sym] = "nagi_phx_int_" + sym
    if len(set(to_rename.values())) != len(to_rename):
        raise RuntimeError("Symbol prefix rename map is not injective (collision detected)")
    redef_map = out / "redefine_syms.txt"
    redef_map.write_text("".join(f"{old} {new}\n" for old, new in sorted(to_rename.items())), encoding="utf-8")

    prefixed_objs: list[Path] = [fw_obj]
    for o in internal_objs:
        dst = obj_pref / o.name
        run([str(objcopy), f"--redefine-syms={redef_map}", str(o), str(dst)])
        prefixed_objs.append(dst)

    lib_path = out / "nagi_phoenix.lib"
    run([str(lib_exe), "/nologo", "/MACHINE:X64", f"/OUT:{lib_path}"] + [str(o) for o in prefixed_objs])
    print(f"  ARCHIVED {lib_path.name} ({lib_path.stat().st_size:,} B, {len(to_rename)} internal symbols prefixed)")

    print("=== 6. Prefix, Cross-Resolution Isolation & Data-Target Branch Gates (+ negative test) ===")
    bc250_side_syms = collect_bc250_side_symbols(repo_dir)
    iso_info = check_prefix_and_isolation(nm_exe, lib_path, bc250_side_syms, public_api_syms)
    print(f"  PREFIX/ISOLATION PASS: {iso_info['defined_ext_count']} exported symbols ({iso_info['public_api_count']}/{len(public_api_syms)} exact public APIs, rest nagi_phx_int_*), 0/{len(bc250_side_syms)} BC-250 collisions")

    bad_lib = out / "neg_unprefixed.lib"
    run([str(lib_exe), "/nologo", "/MACHINE:X64", f"/OUT:{bad_lib}", str(amd_objs[0])])
    neg_caught = False
    try:
        check_prefix_and_isolation(nm_exe, bad_lib, bc250_side_syms, public_api_syms)
    except RuntimeError:
        neg_caught = True
    bad_lib.unlink(missing_ok=True)
    if not neg_caught:
        raise RuntimeError("NEGATIVE TEST FAILED: prefix gate did not reject unprefixed object!")
    print("  PREFIX NEGATIVE CONTROL PASS: unprefixed AMD object cleanly rejected")

    audit_data_target_branches(nm_exe, objdump, prefixed_objs)
    print("  DATA-TARGET BRANCH GATE PASS: 0 call/jmp targets into data sections")

    if is_release:
        vcn_leaks: list[str] = []
        for line in run([str(nm_exe), "--defined-only", str(lib_path)]).stdout.splitlines():
            m_v = re.match(r"^[0-9a-fA-F]+\s+[A-Za-z]\s+(\S+)$", line.strip())
            if m_v:
                sym = m_v.group(1)
                if "??_C@" in sym:
                    continue
                if "vcn_v4_0" in sym or "amdgpu_vcn" in sym:
                    vcn_leaks.append(sym)
        if vcn_leaks:
            raise RuntimeError(f"Release VCN strip gate FAILED: VCN 4.0.2 symbols in {lib_path.name}: {vcn_leaks[:10]}")
        print("  RELEASE VCN STRIP GATE PASS: 0 vcn_v4_0 / amdgpu_vcn symbols in nagi_phoenix.lib")

    print("=== 7. Real WDK KMD Link Gate (/WHOLEARCHIVE:nagi_phoenix.lib, 0 test substitutes) ===")
    kmd_entry_obj = out / "kmd_gate_entry.obj"
    run([
        str(cl_exe), "/nologo", "/c", "/TC", "/kernel", "/GS-", "/W4", "/WX", "/O2", "/Zi", "/Zp8", "/GF", "/Gy", "/Brepro",
        "/wd4201", "/wd4214",
        "/D_AMD64_", "/DAMD64", "/D_WIN64", "/DWINNT=1", "/DNTDDI_VERSION=0x0A00000C", "/D_WIN32_WINNT=0x0A00", "/DNDEBUG",
        f"/I{phx_dir / 'include'}",
        f"/I{wdk}\\Include\\{kit_ver}\\km",
        f"/I{wdk}\\Include\\{kit_ver}\\km\\crt",
        f"/I{wdk}\\Include\\{kit_ver}\\shared",
        f"/I{sdk}\\Include\\{kit_ver}\\shared",
        f"/I{sdk}\\Include\\{kit_ver}\\um",
        f"/Fo{kmd_entry_obj}", f"/Fd{out}\\kmd_gate.pdb",
        str(phx_dir / "tests" / "kmd_gate_entry.c"),
    ])
    sys_out = out / "nagi_phoenix_gate.sys"
    map_out = out / "nagi_phoenix_gate.map"
    pdb_out = out / "nagi_phoenix_gate.pdb"
    run([
        str(link_exe), "/nologo", "/DRIVER", "/SUBSYSTEM:NATIVE,10.00", "/ENTRY:DriverEntry",
        "/NODEFAULTLIB", "/RELEASE", "/DEBUG", "/OPT:NOREF", "/MACHINE:X64",
        "/Brepro", "/PDBALTPATH:%_PDB%",
        f"/LIBPATH:{wdk}\\Lib\\{kit_ver}\\km\\x64",
        "ntoskrnl.lib", "hal.lib", "libcntpr.lib",
        f"/OUT:{sys_out}", f"/PDB:{pdb_out}", f"/MAP:{map_out}",
        str(kmd_entry_obj), f"/WHOLEARCHIVE:{lib_path}",
    ])
    print(f"  LINKED {sys_out.name} ({sys_out.stat().st_size:,} B)")

    # Prove ALL 18 core AMD + 10 DCN 3.1.4 display .obj files actually exist inside nagi_phoenix_gate.map!
    map_txt = map_out.read_text(encoding="latin1")
    missing_from_map = []
    for o in amd_objs + disp_objs:
        if o.name not in map_txt:
            missing_from_map.append(o.name)
    if missing_from_map:
        raise RuntimeError(f"WHOLEARCHIVE map gate FAILED: AMD/display blocks missing from .sys map: {missing_from_map}")
    print(f"  ALL {len(amd_objs)}/{len(amd_objs)} AMD + {len(disp_objs)}/{len(disp_objs)} DISPLAY BLOCKS VERIFIED IN {map_out.name}")

    sb = run([sys.executable, "-B", str(repo_dir / "tools" / "win" / "stackbudget.py"), str(sys_out), "--map", str(map_out)], check=False)
    (out / "stackbudget.txt").write_text(sb.stdout, encoding="utf-8")
    if sb.returncode != 0:
        print(sb.stdout)
        raise RuntimeError(f"stackbudget.py FAILED rc={sb.returncode}")
    print("  STACKBUDGET PASS:", sb.stdout.splitlines()[0] if sb.stdout.splitlines() else "OK")
    chain_bytes, chain_entry, dml_bytes, dml_entry = audit_call_chain_stack(
        repo_dir, objdump, readobj, prefixed_objs, sys_out, map_out, 4096, 8192
    )
    print(f"  CALL-CHAIN STACK PASS: non-DML {chain_entry} = {chain_bytes} B (<= 4096 B), DML314 PASSIVE {dml_entry} = {dml_bytes} B (<= 8192 B)")

    kpe = run([sys.executable, "-B", str(repo_dir / "tools" / "quality" / "kmd_pe.py"), str(sys_out), "--out", str(out / "kmd-pe.json")], check=False)
    if kpe.returncode != 0:
        print(kpe.stdout)
        raise RuntimeError(f"kmd_pe.py FAILED rc={kpe.returncode}")
    print("  KMD_PE PASS:", kpe.stdout.strip())

    # Audit SIMD/FPU:
    #   - Linked .sys and ALL new display/svc .obj files: strictly ymm=0, zmm=0, x87=0.
    #   - All 18 core AMD blocks, non-DML svc, firmware, and 5 dmub/ objects: strictly sse_fp=0, ymm=0, zmm=0, x87=0.
    simd = audit_simd_objdump(objdump, sys_out)
    if simd["ymm"] != 0 or simd["zmm"] != 0 or simd["x87"] != 0:
        raise RuntimeError(f"SIMD/FPU gate FAILED on {sys_out.name}: {simd}")
    dml_allowed_fp = {
        "disp_display_dc_dml_dcn314_display_mode_vba_314.obj",
        "disp_display_dc_dml_dcn314_display_rq_dlg_calc_314.obj",
        "disp_display_dc_dml_display_mode_vba.obj",
        "disp_display_dc_dml_display_rq_dlg_helpers.obj",
        "disp_display_dc_dml_calcs_dcn_calc_math.obj",
        "svc_svc_nagi_phx_svc_dml314.obj",
    }
    disp_obj_simd: dict[str, dict] = {}
    for o in prefixed_objs:
        osimd = audit_simd_objdump(objdump, o)
        if osimd["ymm"] != 0 or osimd["zmm"] != 0 or osimd["x87"] != 0:
            raise RuntimeError(f"SIMD/FPU gate FAILED on {o.name}: {osimd}")
        if o.name not in dml_allowed_fp and osimd["sse_fp"] != 0:
            raise RuntimeError(f"Non-DML SSE FP gate FAILED on {o.name}: {osimd}")
        if o.name.startswith("disp_") or o.name in (
            "svc_svc_nagi_phx_svc_dmub.obj",
            "svc_svc_nagi_phx_svc_dml314.obj",
        ):
            disp_obj_simd[o.name] = osimd
    print(f"  SIMD/FPU PASS: .sys={simd} (0 ymm, 0 zmm, 0 x87; 0 sse_fp on all non-DML objects)")
    print(f"  DMUB SVC SIMD: svc_svc_nagi_phx_svc_dmub.obj={disp_obj_simd.get('svc_svc_nagi_phx_svc_dmub.obj')}")

    if args.lib_only:
        print(f"  LIB-ONLY PASS ({args.flavour}): {lib_path} (stackbudget + call-chain + kmd_pe + SIMD verified)")
        return 0

    print("=== 8. Build & run host test suite (test_phoenix_m2.exe linked to SAME nagi_phoenix.lib) ===")
    test_obj = out / "test_phoenix_m2.obj"
    test_exe = out / "test_phoenix_m2.exe"
    ucrt_lib = kits / "microsoft.windows.sdk.cpp.x64" / "c" / "ucrt" / "x64"
    um_lib = kits / "microsoft.windows.sdk.cpp.x64" / "c" / "um" / "x64"
    vc_lib = msvc_bin.parent.parent.parent / "lib" / "x64"
    run([
        str(cl_exe), "/nologo", "/c", "/TC", "/W4", "/WX", "/O2", "/Zp8",
        "/D_CRT_SECURE_NO_WARNINGS",
        f"/I{phx_dir / 'include'}",
        f"/I{sdk}\\Include\\{kit_ver}\\ucrt",
        f"/I{sdk}\\Include\\{kit_ver}\\shared",
        f"/I{sdk}\\Include\\{kit_ver}\\um",
        f"/I{msvc_bin.parent.parent.parent}\\include",
        f"/Fo{test_obj}",
        str(phx_dir / "tests" / "test_phoenix_m2.c"),
    ])
    run([
        str(link_exe), "/nologo", "/SUBSYSTEM:CONSOLE", "/MACHINE:X64",
        f"/LIBPATH:{vc_lib}", f"/LIBPATH:{ucrt_lib}", f"/LIBPATH:{um_lib}",
        f"/OUT:{test_exe}",
        str(test_obj), str(lib_path),
    ])
    tres = run([str(test_exe)])
    print(tres.stdout.strip())

    print("=== 9. Build & run M5 Wave 1 host test suite (test_phoenix_m5.exe linked to SAME nagi_phoenix.lib) ===")
    m5_obj = out / "test_phoenix_m5.obj"
    m5_exe = out / "test_phoenix_m5.exe"
    run([
        str(cl_exe), "/nologo", "/c", "/TC", "/W4", "/WX", "/O2", "/Zp8",
        "/D_CRT_SECURE_NO_WARNINGS",
    ] + (["/DNAGI_PHX_RELEASE_NO_VCN"] if is_release else []) + [
        f"/I{phx_dir / 'include'}",
        f"/I{sdk}\\Include\\{kit_ver}\\ucrt",
        f"/I{sdk}\\Include\\{kit_ver}\\shared",
        f"/I{sdk}\\Include\\{kit_ver}\\um",
        f"/I{msvc_bin.parent.parent.parent}\\include",
        f"/Fo{m5_obj}",
        str(phx_dir / "tests" / "test_phoenix_m5.c"),
    ])
    run([
        str(link_exe), "/nologo", "/SUBSYSTEM:CONSOLE", "/MACHINE:X64",
        f"/LIBPATH:{vc_lib}", f"/LIBPATH:{ucrt_lib}", f"/LIBPATH:{um_lib}",
        f"/OUT:{m5_exe}",
        str(m5_obj), str(lib_path),
    ])
    m5res = run([str(m5_exe)])
    print(m5res.stdout.strip())

    print("=== 10. Build & run M6b Pillar 1 DMUB+DML314 host test suite (test_phoenix_m6_dmub_dml.exe linked to SAME nagi_phoenix.lib) ===")
    m6_obj = out / "test_phoenix_m6_dmub_dml.obj"
    m6_exe = out / "test_phoenix_m6_dmub_dml.exe"
    run([
        str(cl_exe), "/nologo", "/c", "/TC", "/W4", "/WX", "/O2", "/Zp8",
        "/D_CRT_SECURE_NO_WARNINGS",
        f"/I{phx_dir / 'include'}",
        f"/I{sdk}\\Include\\{kit_ver}\\ucrt",
        f"/I{sdk}\\Include\\{kit_ver}\\shared",
        f"/I{sdk}\\Include\\{kit_ver}\\um",
        f"/I{msvc_bin.parent.parent.parent}\\include",
        f"/Fo{m6_obj}",
        str(phx_dir / "tests" / "test_phoenix_m6_dmub_dml.c"),
    ])
    run([
        str(link_exe), "/nologo", "/SUBSYSTEM:CONSOLE", "/MACHINE:X64",
        f"/LIBPATH:{vc_lib}", f"/LIBPATH:{ucrt_lib}", f"/LIBPATH:{um_lib}",
        f"/OUT:{m6_exe}",
        str(m6_obj), str(lib_path),
    ])
    m6res = run([str(m6_exe)])
    print(m6res.stdout.strip())

    # Keep the regular test on the library above. Observe the actual arguments
    # to the DLG calculator in a second link with a copy of the service object.
    obs_raw = out / "dlg_inputs_raw.obj"
    obs = out / "dlg_inputs.obj"
    observed = out / "dlg_service.obj"
    obs_exe = out / "test_phoenix_dml_inputs.exe"
    run(svc_flags + [f"/Fo{obs_raw}", str(phx_dir / "tests" / "test_phoenix_dml_inputs.c")])
    run([str(objcopy), f"--redefine-syms={redef_map}", str(obs_raw), str(obs)])
    target = to_rename["dml314_rq_dlg_get_dlg_reg"]
    run([str(objcopy), f"--redefine-sym={target}=test_dlg_inputs",
         str(obj_pref / "svc_svc_nagi_phx_svc_dml314.obj"), str(observed)])
    run([
        str(link_exe), "/nologo", "/SUBSYSTEM:CONSOLE", "/MACHINE:X64",
        f"/LIBPATH:{vc_lib}", f"/LIBPATH:{ucrt_lib}", f"/LIBPATH:{um_lib}",
        f"/OUT:{obs_exe}", str(obs), str(observed), str(lib_path), "libcmt.lib",
    ])
    obs_result = run([str(obs_exe)])
    print("M6 DML314 inputs: PASS")

    report = {
        "lib_bytes": lib_path.stat().st_size,
        "sys_bytes": sys_out.stat().st_size,
        "amd_blocks_in_map": len(amd_objs),
        "display_blocks_in_map": len(disp_objs),
        "prefixed_internal_symbols": len(to_rename),
        "exported_symbols": iso_info["defined_ext_count"],
        "public_api_count": iso_info["public_api_count"],
        "bc250_checked_symbols": len(bc250_side_syms),
        "external_undef": iso_info["external_undef"],
        "simd": simd,
        "disp_obj_simd": disp_obj_simd,
        "test_rc": tres.returncode,
        "m5_test_rc": m5res.returncode,
        "m6_test_rc": m6res.returncode,
        "m6_dlg_inputs_rc": obs_result.returncode,
    }
    (out / "m2_gate_report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print("\nALL M2 + M5 + M6b PHOENIX LIBRARY GATES PASSED!")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
