# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Does the recorder of hardware accesses see every access of the kernel driver?

driver/kmd/access_hook.h gives each access function of the lab flavour to access_record.c. This gate fails on what
goes past it:

  form     a function that touches the hardware and is not in access_hook.h
  bypass   a recorded function without its argument list, as in `(READ_REGISTER_ULONG)(p)` or `f = MmUnmapIoSpace`:
           the macro of access_hook.h does not replace it
  hook     a source that uses a recorded function without bc250kmd.h or access_hook.h
  order    a source that includes a header with a recorded function before the hook
  pointer  an access to the register file through the pointer itself, as in `Device->Mmio[n] = v`

It reads the text of the production sources, all conditional branches; comments and strings do not count. A copy to
or from a mapping of VRAM is not an access function: the recording has the mapping, not each word."""
import argparse
import re
import sys
from pathlib import Path

HOOK = "driver/kmd/access_hook.h"
RECORDER = "driver/kmd/access_record.c"
HOOK_HEADERS = ("bc250kmd.h", "access_hook.h")
ROOTS = ("driver/kmd", "driver/shim", "driver/common", "driver/state", "driver/amdgpu-import", "third_party/linux-amdgpu",
         "third_party/libdrm")          # the directories that driver/kmd/build.ps1 compiles or includes
PARTS = (".h", ".inc")                  # a file that another one includes
# The families of functions that touch a device or map it. The members in access_hook.h are recorded.
FAMILIES = re.compile(
    r"(?:READ|WRITE)_(?:REGISTER|PORT)_\w+|__(?:in|out)(?:byte|word|dword)(?:string)?|"
    r"Hal(?:Get|Set)BusData(?:ByOffset)?|HalMapIoSpace|Mm(?:Map|Unmap)IoSpace(?:Ex)?|MmMapVideoDisplay|"
    r"ZwMapViewOfSection|DxgkCb(?:Map|Unmap)Memory|DxgkCbEvalAcpiMethod|BUS_INTERFACE_STANDARD|"
    r"IRP_MN_(?:READ|WRITE)_CONFIG|__(?:read|write)msr|MmCopyMemory|KeStallExecutionProcessor|"
    r"KeDelayExecutionThread")
LEX = re.compile(r'/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'', re.S)

INCLUDE = re.compile(r'^[ \t]*#[ \t]*include[ \t]*"([^"]+)"', re.M)
POINTER = re.compile(r"&?[ \t]*(?:\b\w+(?:->|\.))+Mmio[ \t]*\[")
CALL = re.compile(r"\s*\(")


def code(text):
    """The text without comments, strings and characters. Every line keeps its number."""
    return LEX.sub(lambda m: re.sub(r"[^\n]", " ", m[0]), text)


def recorded(hook):
    names = set(re.findall(r"^#define (\w+)\(", hook, re.M))
    if not names:
        raise ValueError(f"{HOOK} names no function")
    return names


def sources(root):
    for base in ROOTS:
        for path in sorted((root / base).rglob("*")):
            if path.suffix.lower() in (".c",) + PARTS and "test" not in path.relative_to(root).parts:
                yield path.relative_to(root).as_posix(), path.read_text(encoding="utf-8-sig")


def check(files):
    """`files`: path -> text. Returns the findings as lines of text."""
    names = recorded(files[HOOK])
    word = re.compile(rf"\b(?:{'|'.join(sorted(names))}|{FAMILIES.pattern})\b")
    # The large register headers of AMD have none of these words. Only a file that has one is read without its comments.
    text = {path: code(body) if word.search(body) or "Mmio" in body else ""
            for path, body in files.items() if path not in (HOOK, RECORDER)}
    words = {path: list(word.finditer(body)) for path, body in text.items()}
    users = {path for path, hits in words.items() if any(m[0] in names for m in hits)}
    headers = {path.rsplit("/", 1)[-1] for path in users if path.endswith(PARTS)}
    found = []
    for path, body in text.items():
        def line(offset):
            return f"{path}:{files[path].count(chr(10), 0, offset) + 1}"
        for m in words[path]:
            if m[0] not in names:
                found.append(f"{line(m.start())}: form {m[0]} is not in {HOOK}")
            elif not CALL.match(body, m.end()):
                found.append(f"{line(m.start())}: bypass {m[0]} has no argument list")
        for m in POINTER.finditer(body):
            if not m[0].startswith("&"):
                found.append(f"{line(m.start())}: pointer {m[0].strip()} reads or writes the register file directly")
        if not path.endswith(".c"):
            continue
        includes = [(m.start(), m[1].rsplit("/", 1)[-1]) for m in INCLUDE.finditer(files[path])]
        hook = next((at for at, name in includes if name in HOOK_HEADERS), None)
        if path in users and hook is None:
            found.append(f"{path}: hook missing, include access_hook.h")
        for at, name in includes:
            if name in headers and name not in HOOK_HEADERS and (hook is None or at < hook):
                found.append(f"{line(at)}: order, {name} uses a recorded function and comes before the hook")
    return found


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[2])
    args = parser.parse_args(argv)
    files = dict(sources(args.root))
    if HOOK not in files or RECORDER not in files or len(files) < 50:
        print(f"incomplete source tree: {len(files)} files")
        return 1
    found = check(files)
    print("\n".join(found) if found else
          f"access forms: {len(files)} files, {len(recorded(files[HOOK]))} recorded functions, no other form")
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main())
