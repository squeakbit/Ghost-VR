#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 theghostonline
"""The TGOVR build the app carries, in app/ghost-vr/src/data/tgovr_build.json.

TGOVR names itself where it starts and at each game's start ("tgovr: resident, agent N bytes, build
xxxxxxxx": ps4/payload/main.c, FNV-1a of the agent.elf it embeds), and the app compares that with
what it came with (data/tgovr.js tgovrStale), so a player running an older TGOVR is told to restart
the console. This writes the JSON from a tgovr.elf: run it after make -C ps4 (or with TGOVR_ELF
naming a released one), and commit the JSON when the agent changed.

Reconstructed for the fork: the agent is found by its symbols (agent_elf, agent_elf_end) and read
through the program headers, so the file's own layout doesn't matter.
"""
import json
import os
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'app' / 'ghost-vr' / 'src' / 'data' / 'tgovr_build.json'


def symbol(data, name):
    """The value of a symbol in an ELF64 little-endian file's symtab."""
    if data[:6] != b'\x7fELF\x02\x01':
        raise SystemExit(f'tgovr_build: {name}: not an ELF64 little-endian file')
    e_shoff, = struct.unpack_from('<Q', data, 40)
    e_shentsize, e_shnum = struct.unpack_from('<HH', data, 58)
    sections = []
    for i in range(e_shnum):
        at = e_shoff + i * e_shentsize
        _, sh_type, _, _, sh_offset, sh_size, sh_link, _ = struct.unpack_from('<IIQQQQII', data, at)
        sections.append((sh_type, sh_offset, sh_size, sh_link))
    for sh_type, sh_offset, sh_size, sh_link in sections:
        if sh_type != 2:  # SHT_SYMTAB
            continue
        str_offset, str_size, = sections[sh_link][1], sections[sh_link][2]
        for at in range(sh_offset, sh_offset + sh_size - 23, 24):
            st_name, _, _, _, st_value, _st_size = struct.unpack_from('<IBBHQQ', data, at)
            end = data.index(b'\0', str_offset + st_name, str_offset + str_size)
            if data[str_offset + st_name:end] == name.encode():
                return st_value
    raise SystemExit(f'tgovr_build: no symbol {name} in the elf (a stripped one won\'do)')


def offset_of(data, vaddr):
    """Where a virtual address lies in the file, through its PT_LOAD segments."""
    e_phoff, = struct.unpack_from('<Q', data, 32)
    e_phentsize, e_phnum = struct.unpack_from('<HH', data, 54)
    for i in range(e_phnum):
        at = e_phoff + i * e_phentsize
        p_type, = struct.unpack_from('<I', data, at)
        p_offset, p_vaddr, _, p_filesz, p_memsz = struct.unpack_from('<QQQQQ', data, at + 8)
        if p_type == 1 and p_vaddr <= vaddr < p_vaddr + p_memsz:
            return p_offset + (vaddr - p_vaddr)
    raise SystemExit(f'tgovr_build: {vaddr:#x} is in no segment')


def main():
    elf = Path(sys.argv[1] if len(sys.argv) > 1 else os.environ.get('TGOVR_ELF') or ROOT / 'ps4' / 'tgovr.elf')
    if not elf.is_file():
        raise SystemExit(f'tgovr_build: no {elf}: build it (make -C ps4) or name one with TGOVR_ELF')
    data = elf.read_bytes()
    agent = data[offset_of(data, symbol(data, 'agent_elf')):offset_of(data, symbol(data, 'agent_elf_end'))]
    build = 2166136261
    for byte in agent:
        build = ((build ^ byte) * 16777619) & 0xFFFFFFFF
    OUT.write_text(json.dumps({'agent': f'{build:08x}', 'bytes': len(agent)}) + '\n')
    print(f"tgovr_build: {elf.name} carries a {len(agent)}-byte agent, build {build:08x} -> {OUT.relative_to(ROOT)}")


if __name__ == '__main__':
    main()