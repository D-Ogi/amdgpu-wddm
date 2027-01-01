# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""BD-090: every register that a call of MmioDcnWriteEx names is on the list that function admits.

MmioDcnWriteEx (mmio.c) admits g_MmioDcnWriteAllow, the flip registers of M87, and in the lab flavour also
g_MmioDcnLabWriteAllow. It refuses any other offset with STATUS_ACCESS_DENIED, at run time, on the lab. The host suites'
register stubs did not know that list, so f50880f4 could write HUBP0_DCHUBP_CNTL there and pass: on unit A every
firmware-surface restore of the 31 line then failed, and the PnP stop handed Windows no POST display.

This reads the call sites in the KMD sources and the two lists in regs.generated.h, resolves each file's own #define
aliases, and refuses a site whose register is on neither list, or on the lab list outside an
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) block. It also refuses a site whose register argument it cannot resolve to a
name. A read-modify-write wrapper (WRAPPERS) is a write site of the register it names, and its own write of its
parameter is a pass-through. Before the scan, fixed snippets are the positive and the negative controls.

A per-pipe write site names its register through a local variable. Such a variable is followed to every assignment
the driver compiles, and each register it can hold must be admitted. The check refuses it as before when any
assignment is not a register name, when the variable takes a form the check does not model, or when its address
escapes. Assignments inside an #ifdef BC250_TEST_* block belong to a host suite, which steers the register of a
pipe through its own macro; no build of the driver compiles them.
"""
from pathlib import Path
import argparse
import re
import sys

# dcn_cursor.c's CursorUpdate reads a cursor register and writes it back through MmioDcnWriteEx.
WRAPPERS = ('CursorUpdate',)
CALL = re.compile(r'\b(?:MmioDcnWriteEx|' + '|'.join(WRAPPERS) + r')\s*\(\s*(\w+)\s*,\s*([^,()]+?)\s*,')
ALIAS = re.compile(r'^\s*#\s*define\s+(\w+)\s+(BC250_REG_DMU_\w+)\s*$', re.M)
LAB = 'AMDGPU_WDDM_LAB_FLAVOUR'
TEST = 'BC250_TEST_'
PASS_THROUGH = {('dcn_cursor.c', 'Offset')}
VARIABLE = re.compile(r'^[A-Za-z_]\w*$')
COMPARISONS = ('==', '!=', '<=', '>=')


def strip_comments(text):
    """C comments to spaces, newlines kept, string and character literals left alone."""
    out, i, n = [], 0, len(text)
    while i < n:
        c = text[i]
        if c in '"\'':
            j = i + 1
            while j < n and text[j] != c:
                j += 2 if text[j] == '\\' else 1
            out.append(text[i:j + 1]); i = j + 1
        elif text.startswith('//', i):
            j = text.find('\n', i)
            j = n if j < 0 else j
            out.append(' ' * (j - i)); i = j
        elif text.startswith('/*', i):
            j = text.find('*/', i + 2)
            j = n if j < 0 else j + 2
            out.append(re.sub(r'[^\n]', ' ', text[i:j])); i = j
        else:
            out.append(c); i += 1
    return ''.join(out)


def lab_lines(text):
    """For each line (0-based), whether it lies inside an #if block that only the lab flavour compiles."""
    return [state[0] for state in conditional_lines(text)]


def conditional_lines(text):
    """For each line (0-based): inside a lab-flavour-only block, and inside a host-suite-only block.

    A host suite defines a BC250_TEST_* macro to steer the register of a pipe. No build of the driver defines one,
    so the driver always takes the other branch of such a block."""
    stack, inside = [], []
    for line in text.split('\n'):
        d = line.strip()
        if re.match(r'#\s*if', d):
            if re.match(r'#\s*ifdef\s+' + LAB + r'\b', d) or re.match(r'#\s*if\s+defined\s*\(\s*' + LAB + r'\s*\)\s*$', d):
                stack.append('lab')
            elif re.match(r'#\s*ifndef\s+' + LAB + r'\b', d) or re.match(r'#\s*if\s+!\s*defined\s*\(\s*' + LAB + r'\s*\)\s*$', d):
                stack.append('release')
            elif re.match(r'#\s*ifdef\s+' + TEST + r'\w+', d) or re.match(r'#\s*if\s+defined\s*\(\s*' + TEST + r'\w+\s*\)\s*$', d):
                stack.append('test')
            else:
                stack.append('other')
        elif re.match(r'#\s*el', d) and stack:
            stack[-1] = {'lab': 'release', 'release': 'lab', 'test': 'other'}.get(stack[-1], 'other')
        elif re.match(r'#\s*endif', d) and stack:
            stack.pop()
        inside.append(('lab' in stack, 'test' in stack))
    return inside


def held_registers(code, name, aliases, test_at):
    """Every register a local register variable can hold in a build of the driver, or None when it cannot be followed."""
    found = set()
    for m in re.finditer(r'\b' + re.escape(name) + r'\s*([-+*/|&^%!<>=]*=)\s*([^;]*);', code):
        operator = m.group(1)
        if operator in COMPARISONS:
            continue                                        # a comparison, not an assignment
        if operator != '=':
            return None                                     # a compound assignment this check does not model
        if test_at[code.count('\n', 0, m.start())]:
            continue                                        # a host suite's own register, never the driver's
        register = m.group(2).strip()
        register = aliases.get(register, register)
        if not register.startswith('BC250_REG_DMU_'):
            return None
        found.add(register)
    for m in re.finditer(r'&\s*' + re.escape(name) + r'\b', code):
        if not test_at[code.count('\n', 0, m.start())]:
            return None                                     # its address escapes: the writes cannot be followed
    return found or None


def judge(register, names, release, lab, lab_line):
    """None when MmioDcnWriteEx admits the register at this site, else the reason it refuses it."""
    if register not in names:
        return 'not a register name this check can resolve'
    offset = names[register]
    if offset in release:
        return None
    if offset in lab and lab_line:
        return None
    return ('on the lab list only, outside a lab-flavour block' if offset in lab else
            'not on g_MmioDcnWriteAllow: MmioDcnWriteEx refuses it with STATUS_ACCESS_DENIED')


def tables(regs):
    text = regs.read_text(encoding='utf-8')
    names = {m.group(1): int(m.group(2), 16)
             for m in re.finditer(r'#define (BC250_REG_DMU_\w+) 0x([0-9A-Fa-f]+)ul', text)}

    def table(name):
        m = re.search(r'static const unsigned long ' + name + r'\[\w+\] = \{(.*?)\};', text, re.S)
        if not m:
            sys.exit(f'{regs}: no table {name}')
        return {int(x, 16) for x in re.findall(r'0x([0-9A-Fa-f]+)', m.group(1))}
    return names, table('g_MmioDcnWriteAllow'), table('g_MmioDcnLabWriteAllow')


def scan(name, text, names, release, lab):
    """The refusals of one source file: (line, register argument, reason)."""
    code = strip_comments(text)
    aliases = dict(ALIAS.findall(code))
    inside = conditional_lines(code)
    lab_at = [state[0] for state in inside]
    test_at = [state[1] for state in inside]
    refusals, sites = [], 0
    for m in CALL.finditer(code):
        sites += 1
        line = code.count('\n', 0, m.start())
        argument = m.group(2).strip()
        register = aliases.get(argument, argument)
        if register in names:
            reason = judge(register, names, release, lab, lab_at[line])
            if reason:
                refusals.append((line + 1, register, reason))
            continue
        if (name, argument) in PASS_THROUGH:
            continue
        held = held_registers(code, argument, aliases, test_at) if VARIABLE.match(argument) else None
        if held is None:
            refusals.append((line + 1, argument, 'not a register name this check can resolve'))
            continue
        for register in sorted(held):
            reason = judge(register, names, release, lab, lab_at[line])
            if reason:
                refusals.append((line + 1, f'{argument} holds {register}', reason))
    return sites, refusals


def controls(names, release, lab):
    by_offset = {v: k for k, v in names.items()}
    allowed = by_offset[min(release)]
    refused = 'BC250_REG_DMU_HUBP0_DCHUBP_CNTL'
    write = 'x = MmioDcnWriteEx(Device, reg, v, TRUE);'
    cases = [(f'x = MmioDcnWriteEx(Device, {allowed}, v, TRUE);', 0),
             (f'x = MmioDcnWriteEx(Device, {refused}, v, TRUE);', 1),
             (f'x = CursorUpdate(Device, {allowed}, m, v);', 0),
             (f'x = CursorUpdate(Device, {refused}, m, v);', 1),
             # A register held in a local variable: every assignment the driver compiles must be admitted, an
             # assignment that is not a register name is refused, and so is an escape of the variable's address.
             (f'ULONG reg = {allowed};\n{write}', 0),
             (f'ULONG reg = {refused};\n{write}', 1),
             (f'ULONG reg = {allowed};\nreg = {refused};\n{write}', 1),
             (f'ULONG reg = {allowed};\nreg = PipeRegister(k);\n{write}', 1),
             (f'ULONG reg = {allowed};\nreg += 4ul;\n{write}', 1),
             (f'ULONG reg = {allowed};\nTake(&reg);\n{write}', 1),
             (write, 1),
             (f'ULONG reg = {allowed};\nif (reg == 0ul) return;\n{write}', 0),
             (f'ULONG reg = {allowed};\n#ifdef {TEST}PIPE_REG\nreg = {TEST}PIPE_REG(k);\n#endif\n{write}', 0),
             (f'ULONG reg = {allowed};\n#ifdef {TEST}PIPE_REG\nreg = {TEST}PIPE_REG(k);\n#else\nreg = {refused};\n'
              f'#endif\n{write}', 1)]
    if lab:
        lab_name = by_offset[min(lab)]
        cases += [(f'#if defined({LAB})\nx = MmioDcnWriteEx(Device, {lab_name}, v, TRUE);\n#endif\n', 0),
                  (f'x = MmioDcnWriteEx(Device, {lab_name}, v, TRUE);', 1)]
    passed = 0
    for snippet, expected in cases:
        if len(scan('control.c', snippet, names, release, lab)[1]) == expected:
            passed += 1
        else:
            print(f'FAIL control: expected {expected} refusal(s) for {snippet!r}')
    return passed, len(cases)


def main():
    p = argparse.ArgumentParser()
    here = Path(__file__).resolve().parents[1]
    p.add_argument('--source', type=Path, default=here, help='directory of the KMD .c files')
    p.add_argument('--regs', type=Path, default=None, help='regs.generated.h (default: in --source, else the tree)')
    a = p.parse_args()
    regs = a.regs or (a.source / 'regs.generated.h' if (a.source / 'regs.generated.h').exists() else here / 'regs.generated.h')
    names, release, lab = tables(regs)
    passed, total = controls(names, release, lab)
    files = sorted(a.source.glob('*.c'))
    sites, refused = 0, 0
    for f in files:
        n, refusals = scan(f.name, f.read_text(encoding='utf-8'), names, release, lab)
        sites += n
        for line, register, reason in refusals:
            refused += 1
            print(f'FAIL {f.name}:{line}: {register}: {reason}')
    print(f'dcn write sites: {sites} sites in {len(files)} files, {refused} refused; controls {passed} of {total}')
    return 1 if refused or passed != total or not sites else 0


if __name__ == '__main__':
    sys.exit(main())
