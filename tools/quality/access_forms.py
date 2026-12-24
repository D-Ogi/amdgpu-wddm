# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Does the recorder of hardware accesses see every access of the kernel driver?

driver/kmd/access_hook.h gives each access function of the lab flavour to access_record.c. The driver gets the interface
of dxgkrnl only as the argument of a start, and access_record.c puts its own functions into it before that
(`Given.<name> = `). So a member that the recorder replaces is its function in each file, also behind a copy of the
pointer: `map = Device->Dxgk.DxgkCbMapMemory`. This gate fails on what goes past them:

  form     a function that touches the hardware and is in neither of the two
  bypass   a recorded function without its argument list, as in `(READ_REGISTER_ULONG)(p)` or `f = MmUnmapIoSpace`:
           the macro of access_hook.h does not replace it
  order    a recorded function that the compiler reads before access_hook.h: in the source itself, or in a file that
           comes with an #include, through any number of other files
  pointer  the pointer to the register file, Mmio, in a form that can be an access past the recorder, as in
           `Device->Mmio[n] = v`, `*(Device->Mmio + n)` or `(*device).Mmio[n]`. The driver writes it as Device->Mmio,
           gives it to a recorded function, tests it, sets it, and hands it on as the last argument of a call. The word
           Mmio in each other form or spelling is a finding, except in the declaration of the pointer
  first    a DriverEntry whose first call is not AccessRecordInit: a mapping before it would take a lock of the recorder
           that has no value yet

It reads the text of the production sources, all conditional branches; comments and strings do not count. A copy to
or from a mapping of VRAM is not an access function: the recording has the mapping, not each word. And it does not
follow the pointer into a function that gets it, like SmuOwnerStart, which keeps it as Registers (smu.h)."""
import argparse
import re
import sys
from pathlib import Path

HOOK = "driver/kmd/access_hook.h"
RECORDER = "driver/kmd/access_record.c"
ENTRY = "driver/kmd/entry.c"
ROOTS = ("driver/kmd", "driver/common/board", "driver/contract", "driver/shim", "driver/state",
         "driver/amdgpu-import", "third_party/linux-amdgpu", "third_party/libdrm")
# directories compiled or #included (including relative ../contract and ../state) by driver/kmd/build.ps1
PARTS = (".h", ".inc")                  # a file that another one includes
# The families of functions that touch a device or map it. The recorder has some of the members, see `recorded`.
FAMILIES = re.compile(
    r"(?:READ|WRITE)_(?:REGISTER|PORT)_\w+|__(?:in|out)(?:byte|word|dword)(?:string)?|"
    r"Hal(?:Get|Set)BusData(?:ByOffset)?|HalMapIoSpace|Mm(?:Map|Unmap)IoSpace(?:Ex)?|MmMapVideoDisplay|"
    r"ZwMapViewOfSection|DxgkCb(?:Map|Unmap)Memory|DxgkCb(?:Read|Write)DeviceSpace|DxgkCbEvalAcpiMethod|"
    r"BUS_INTERFACE_STANDARD|"
    r"IRP_MN_(?:READ|WRITE)_CONFIG|__(?:read|write)msr|MmCopyMemory|KeStallExecutionProcessor|"
    r"KeDelayExecutionThread")
LEX = re.compile(r'/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'', re.S)

INCLUDE = re.compile(r'^[ \t]*#[ \t]*include[ \t]*[<"]([^>"]+)[>"]', re.M)
POINTER = re.compile(r"((?:\b\w+(?:->|\.))+)?\bMmio\b")     # each word Mmio; the group: what the driver writes before it
DECLARED = re.compile(r"\bvolatile ULONG\*\s*$")
FIRST_CALL = re.compile(r"\bDriverEntry\s*\([^;{]*\)\s*\{[^(]*?(\w+)\s*\(")
AROUND = 200                            # characters before and after the pointer that known_form gets
CALL = re.compile(r"\s*\(")


def code(text):
    """The text without comments, strings and characters. Every line keeps its number."""
    return LEX.sub(lambda m: re.sub(r"[^\n]", " ", m[0]), text)


def name_of(path):
    return path.rsplit("/", 1)[-1]


def recorded(files):
    """The macros of access_hook.h, and the functions of the interface that access_record.c replaces."""
    macros = set(re.findall(r"^#define (\w+)\(", files[HOOK], re.M))
    if not macros:
        raise ValueError(f"{HOOK} names no function")
    replaced = re.findall(r"\bGiven\.(\w+) = ", code(files[RECORDER]))
    return macros, {name for name in replaced if FAMILIES.fullmatch(name)}


def sources(root):
    for base in ROOTS:
        for path in sorted((root / base).rglob("*")):
            rel = path.relative_to(root)
            if (path.suffix.lower() in (".c",) + PARTS
                    and "test" not in rel.parts
                    and not path.name.lower().endswith("_test.c")):
                yield rel.as_posix(), path.read_text(encoding="utf-8-sig")


def known_form(given, owner, before, after):
    """Does the driver use the pointer to the register file in this form? `owner`: what stands before the word, as in
    Device->, or None. `before` and `after`: the text around both."""
    if owner is None:
        return bool(DECLARED.search(before) and re.match(r"\s*;", after))
    call = given.search(before)
    if call:                                                    # &p[n], or p with or without an offset
        return bool(re.match(r"\s*\[" if call[1] else r"\s*[+,)]", after))
    if re.match(r"\s*(?:[=!]=|&&|\|\|)", after):                # a test
        return not re.search(r"(?:[*)]|(?<!&)&)\s*$", before)
    if re.match(r"\s*=", after):                                # an assignment to the pointer
        return not re.search(r"\*\s*$", before)
    return bool(re.match(r"\s*\)", after) and re.search(r"(?:!|,|&&|\|\|)\s*$", before))    # a test, or handed on


def check(files):
    """`files`: path -> text. Returns the findings as lines of text."""
    names, members = recorded(files)
    # A recorded function whose first argument begins with the pointer, behind casts and parentheses, and perhaps an &.
    given = re.compile(rf"\b(?:{'|'.join(sorted(names))})\s*\((?:[\s(]|\([\w\s]+\*?\s*\))*(&?)[\s(]*$")
    word = re.compile(rf"\b(?:{'|'.join(sorted(names))}|{FAMILIES.pattern})\b")
    # Only a file with one of these words or with an #include is read without its comments. The large register headers of
    # AMD have neither.
    text = {path: code(body) if word.search(body) or "Mmio" in body or INCLUDE.search(body) else ""
            for path, body in files.items() if path not in (HOOK, RECORDER)}
    words = {path: list(word.finditer(body)) for path, body in text.items()}
    # What the compiler reads in each file, in the order of the text: the name of an included file, and None for a
    # recorded function. An #include inside of a comment is not in `text`.
    steps = {path: sorted([(m.start(), name_of(m[1])) for m in INCLUDE.finditer(files[path])
                           if body[m.start():m.end()].strip()]
                          + [(m.start(), None) for m in words[path] if m[0] in names], key=lambda step: step[0])
             for path, body in text.items()}
    parts = {}                              # the name of a file -> the files that have it, in different directories
    for path in text:
        parts.setdefault(name_of(path), []).append(path)

    def first(name, seen):
        """What comes first behind an #include: HOOK, the path of a file that uses a recorded function, or None. Each
        file counts one time, like behind an include guard."""
        if name == name_of(HOOK):
            return HOOK
        # This gate does not know which of two files with one name the compiler takes. So it reads each of them as the
        # only one, a use counts in any of them, and the hook only when all of them have it.
        before, answers = set(seen), []
        for path in parts.get(name, ()):
            if path not in before:
                read = before | {path}
                inside = (path if inner is None else first(inner, read) for _, inner in steps[path])
                answers.append(next(filter(None, inside), None))
                seen.update(read)
        used = [answer for answer in answers if answer not in (None, HOOK)]
        return used[0] if used else HOOK if answers and None not in answers else None

    found = []
    entry = FIRST_CALL.search(code(files[ENTRY]))
    if not entry or entry[1] != "AccessRecordInit":
        found.append(f"{ENTRY}: first, DriverEntry begins with {entry[1] if entry else 'no call'}")
    for path, body in text.items():
        def line(offset):
            return f"{path}:{files[path].count(chr(10), 0, offset) + 1}"
        for m in words[path]:
            if m[0] in members:
                continue                # the recorder's function, also in a copy: the driver gets no other interface
            if m[0] not in names:
                found.append(f"{line(m.start())}: form {m[0]} is not in {HOOK}")
            elif not CALL.match(body, m.end()):
                found.append(f"{line(m.start())}: bypass {m[0]} has no argument list")
        for m in POINTER.finditer(body):
            if not known_form(given, m[1], body[max(0, m.start() - AROUND):m.start()], body[m.end():m.end() + AROUND]):
                found.append(f"{line(m.start())}: pointer {m[0]} is in a form that can be an access past {HOOK}")
        if not path.endswith(".c"):
            continue
        seen = {path}
        for at, name in steps[path]:
            user = path if name is None else first(name, seen)
            if user == HOOK:
                break
            if user:
                found.append(f"{line(at)}: order, {user} uses a recorded function before {HOOK}")
            if user == path:
                break                       # one line for the uses of the source itself
    return found


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[2])
    args = parser.parse_args(argv)
    files = dict(sources(args.root))
    if not {HOOK, RECORDER, ENTRY} <= files.keys() or len(files) < 50:
        print(f"incomplete source tree: {len(files)} files")
        return 1
    found = check(files)
    print("\n".join(found) if found else
          f"access forms: {len(files)} files, {sum(map(len, recorded(files)))} recorded functions, no other form")
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main())
