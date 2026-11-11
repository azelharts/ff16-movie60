"""Disassemble the function containing an RVA in a PE file (finds the start via the .pdata unwind table)."""
import sys
import pefile
from capstone import Cs, CS_ARCH_X86, CS_MODE_64

path, rva = sys.argv[1], int(sys.argv[2], 16)
before = int(sys.argv[3]) if len(sys.argv) > 3 else 0x200

pe = pefile.PE(path, fast_load=True)
pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY['IMAGE_DIRECTORY_ENTRY_EXCEPTION']])
base = pe.OPTIONAL_HEADER.ImageBase

start, end = rva - before, rva + 0x40
for e in getattr(pe, 'DIRECTORY_ENTRY_EXCEPTION', []):
    s, t = e.struct.BeginAddress, e.struct.EndAddress
    if s <= rva < t:
        start, end = s, t
        print(f"function: RVA {s:#x}-{t:#x} ({t - s} bytes)")
        break

data = pe.get_memory_mapped_image()[start:end]
md = Cs(CS_ARCH_X86, CS_MODE_64)
for ins in md.disasm(data, base + start):
    r = ins.address - base
    mark = '  <== FAULT' if r <= rva < r + ins.size else ''
    print(f"{r:#09x}: {ins.mnemonic:8s} {ins.op_str}{mark}")
