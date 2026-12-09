#!/usr/bin/env python3
"""Make Wine's 64-bit wow64cpu.dll reload SS before it jumps back into 32-bit code.

    patch-wow64cpu.py <wow64cpu.dll>      (patched in place; does nothing if already patched)

On AMD processors a 64-bit syscall return can leave SS null with stale hidden attributes
(Linux calls this X86_BUG_SYSRET_SS_ATTRS and reloads SS in its kernel). macOS on a Ryzen
Hackintosh runs with a forced Intel CPU family and has no such workaround, so when
wow64cpu's fast return path far-jumps to the 32-bit code segment the first stack access
faults, and Wine reports it as a stack overflow: 32-bit programs die and the prefix's
syswow64 stays half built. Only the iretq path reloaded SS.

Both fast paths (syscall_32to64 and unix_call_32to64) end in

    xchg %r14,%rsp ; cmpl $0,<rosetta flag> ; jne <lretq workaround> ; ljmp *(%r14)

and become

    xchg %r14,%rsp ; mov ss32_sel(%rip),%edx ; mov %edx,%ss ; ljmp *(%r14) ; nop ; nop

The Rosetta 2 workaround goes away (this engine only runs natively on x86_64). %edx is
free at that point: it held the far pointer's selector, already stored. On Intel the
extra segment load is the only change. Tested on an i9 (no change) and a Ryzen 5 5500
(fixed) on 2026-12-08.
"""
import re
import struct
import sys

path = sys.argv[1]
d = bytearray(open(path, 'rb').read())
pe = struct.unpack_from('<I', d, 0x3c)[0]
opt = pe + 24
assert struct.unpack_from('<H', d, opt)[0] == 0x20b, 'not a 64-bit PE'
base = struct.unpack_from('<Q', d, opt + 24)[0]
nsec = struct.unpack_from('<H', d, pe + 6)[0]
sec = opt + struct.unpack_from('<H', d, pe + 20)[0]
sections = []
for i in range(nsec):
    s = sec + 40 * i
    vsize, rva, rsize, roff = struct.unpack_from('<IIII', d, s + 8)
    sections.append((rva, max(vsize, rsize), roff))


def rva_of(off):
    for rva, size, roff in sections:
        if roff <= off < roff + size:
            return rva + off - roff
    raise ValueError(off)


def off_of(rva):
    for srva, size, roff in sections:
        if srva <= rva < srva + size:
            return roff + rva - srva
    raise ValueError(rva)


new_tail = re.compile(rb'\x4c\x87\xf4\x8b\x15....\x8e\xd2\x41\xff\x2e\x90\x90', re.S)
old_tail = re.compile(rb'\x4c\x87\xf4\x83\x3c\x25(....)\x00\x75\x03\x41\xff\x2e', re.S)
if len(new_tail.findall(d)) == 2 and not old_tail.search(d):
    print('==> wow64cpu already reloads SS')
    sys.exit(0)

# BTCpuSimulate: mov ss32_sel(%rip),%eax ; mov %eax,0xc8(%r13)  (context->SegSs)
m = list(re.finditer(rb'\x8b\x05(....)\x41\x89\x85\xc8\x00\x00\x00', d, re.S))
assert len(m) == 1, 'ss32_sel load not found'
ss32 = rva_of(m[0].start() + 6) + struct.unpack('<i', m[0].group(1))[0]

sites = list(old_tail.finditer(d))
assert len(sites) == 2, f'expected 2 return paths, found {len(sites)}'
fixed = set()
for s in sites:
    at = s.start() + 3                      # the cmpl
    rva = rva_of(at)
    disp = ss32 - (rva + 6)
    d[at:at + 13] = b'\x8b\x15' + struct.pack('<i', disp) + b'\x8e\xd2\x41\xff\x2e\x90\x90'
    fixed.add(rva + 3)                      # the cmpl's absolute address had a relocation

# Drop the relocations of the removed absolute addresses (type 0 = padding, skipped).
reloc_rva, reloc_size = struct.unpack_from('<II', d, opt + 112 + 5 * 8)
p, end, dropped = off_of(reloc_rva), off_of(reloc_rva) + reloc_size, 0
while p < end:
    page, block = struct.unpack_from('<II', d, p)
    if block == 0:
        break
    for i in range((block - 8) // 2):
        e = struct.unpack_from('<H', d, p + 8 + 2 * i)[0]
        if e >> 12 and page + (e & 0xfff) in fixed:
            struct.pack_into('<H', d, p + 8 + 2 * i, e & 0xfff)
            dropped += 1
    p += block
assert dropped == len(fixed), f'dropped {dropped} relocations, expected {len(fixed)}'

open(path, 'wb').write(d)
print(f'==> wow64cpu reloads SS (ss32_sel at {base + ss32:#x})')
