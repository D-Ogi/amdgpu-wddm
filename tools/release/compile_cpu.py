# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Check the CPU options of every command in an x64 compilation database."""
from __future__ import annotations

import ctypes
import json
import os
from pathlib import Path, PureWindowsPath

DATABASE = 'compile_commands.json'
_OPERANDS = {'/D', '-D', '/U', '-U', '/I', '-I', '/FI', '-FI', '/Fo', '-Fo',
             '/Fd', '-Fd', '-o', '-include', '-imacros', '-isystem', '-MF', '-MQ'}


def required(row: dict, directory: Path) -> bool:
    """Meson rows must supply a database. Check other rows whenever they have one."""
    if (directory / DATABASE).exists():
        return True
    # Release recipes pass the Meson build directory as -Build {out}.
    if any(arg.lower() == '-build' for arg in row.get('args') or ()):
        return True
    if any((directory / name).is_dir() for name in ('meson-private', 'meson-info', 'meson-logs')):
        return True
    recipe = directory / 'recipe.json'
    if recipe.is_file():
        record = json.loads(recipe.read_bytes())
        return isinstance(record, dict) and 'meson_options' in record
    return False


def _split(command: str) -> list[str]:
    if os.name != 'nt':
        raise ValueError('Windows is required to parse a command string')
    split = ctypes.windll.shell32.CommandLineToArgvW
    split.argtypes = [ctypes.c_wchar_p, ctypes.POINTER(ctypes.c_int)]
    split.restype = ctypes.POINTER(ctypes.c_wchar_p)
    count = ctypes.c_int()
    argv = split(command, ctypes.byref(count))
    if not argv:
        raise ValueError('CommandLineToArgvW failed')
    try:
        return argv[:count.value]
    finally:
        ctypes.windll.kernel32.LocalFree(argv)


def _word(value) -> bool:
    return isinstance(value, str) and bool(value.strip()) and not any(c in value for c in '\0\r\n')


def _arguments(row: dict) -> list[str]:
    if 'command' in row and 'arguments' in row:
        raise ValueError('ambiguous command and arguments')
    if 'command' in row:
        if not _word(row['command']):
            raise ValueError('invalid command')
        return _split(row['command'].strip())
    args = row.get('arguments')
    if not isinstance(args, list) or not args or not all(map(_word, args)):
        raise ValueError('missing or invalid arguments')
    return args


def _options(args: list[str]):
    words = iter(args)
    for arg in words:
        if arg in _OPERANDS:
            if next(words, None) is None:
                raise ValueError(f'missing operand for {arg}')
        else:
            yield arg


def _check(args: list[str]) -> None:
    if PureWindowsPath(args[0]).name.lower() in ('ccache', 'ccache.exe', 'sccache', 'sccache.exe'):
        args = args[1:]
    compiler = PureWindowsPath(args[0]).name.lower().removesuffix('.exe') if args else ''
    if compiler not in ('clang-cl', 'cl'):
        raise ValueError('expected clang-cl or cl')
    if any(word.startswith(('@', '/clang:@', '-clang:@')) for word in args[1:]):
        raise ValueError('unexpanded response file')
    # clang-cl appends both /clang: and -clang: options after its own options.
    direct, forwarded = [], []
    for arg in _options(args[1:]):
        if arg.startswith(('/clang:', '-clang:')):
            if compiler != 'clang-cl':
                raise ValueError('clang option for cl')
            forwarded.append(arg[7:])
        else:
            direct.append(arg)
    arch = tune = msvc = None
    for arg in direct + list(_options(forwarded)):
        if arg.startswith('-mno-') or arg.lower() in ('/link', '-link', '--', '&', '&&', '|', '||'):
            raise ValueError(f'unsupported option {arg}')
        if arg.startswith('-march='):
            arch = arg[7:]
        if arg.startswith('-mtune='):
            tune = arg[7:]
        if arg.lower().startswith(('/arch:', '-arch:')):
            msvc = arg[6:].upper()
    if compiler == 'cl':
        if msvc != 'AVX2':
            raise ValueError('expected /arch:AVX2')
    elif arch != 'x86-64-v3' or tune != 'znver2':
        raise ValueError(f'expected -march=x86-64-v3 -mtune=znver2, got {arch!r} and {tune!r}')


def check_database(path: Path | str) -> int:
    """Return the number of verified commands, including subprojects."""
    location = str(path)
    try:
        rows = json.loads(Path(path).read_bytes())
        if not isinstance(rows, list):
            raise ValueError('expected a compilation database array')
        checked = 0
        for index, row in enumerate(rows, 1):
            location = f'{path} entry {index}'
            if not isinstance(row, dict) or not _word(row.get('file')) or row['file'] != row['file'].strip():
                raise ValueError('missing or invalid source file')
            source = row['file']
            location += f' ({source})'
            _check(_arguments(row))
            checked += 1
        if not checked:
            location = str(path)
            raise ValueError('no compile commands')
        return checked
    except (OSError, ValueError) as error:
        raise ValueError(f'{location}: {error}') from error
