"""Find an IDA-style byte pattern ("48 ?? 8B ...") in a PE's code and disassemble around each hit."""
import sys, re, bisect
import pefile
from capstone import Cs, CS_ARCH_X86, CS_MODE_64

path, pattern = sys.argv[1], sys.argv[2]
before = int(sys.argv[3], 0) if len(sys.argv) > 3 else 0x40
after = int(sys.argv[4], 0) if len(sys.argv) > 4 else 0x60

rx = re.compile(b''.join(b'.' if t == '??' else re.escape(bytes([int(t, 16)])) for t in pattern.split()), re.S)
pe = pefile.PE(path, fast_load=True)
pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY['IMAGE_DIRECTORY_ENTRY_EXCEPTION']])
funcs = sorted((e.struct.BeginAddress, e.struct.EndAddress) for e in pe.DIRECTORY_ENTRY_EXCEPTION)
starts = [f[0] for f in funcs]
base = pe.OPTIONAL_HEADER.ImageBase
img = pe.get_memory_mapped_image()
text = next(s for s in pe.sections if s.Name.startswith(b'.text'))
code = text.get_data()
md = Cs(CS_ARCH_X86, CS_MODE_64)
hits = [text.VirtualAddress + m.start() for m in rx.finditer(code)]
print(f"{len(hits)} hit(s)")
for rva in hits[:4]:
    i = bisect.bisect_right(starts, rva) - 1
    f = funcs[i] if i >= 0 and funcs[i][0] <= rva < funcs[i][1] else None
    lo = max(f[0], rva - before) if f else rva - before
    print(f"--- hit at RVA {rva:#x}" + (f" in func {f[0]:#x}-{f[1]:#x}" if f else ""))
    # disassemble from function start so instruction boundaries are right, print the window
    start = f[0] if f else lo
    for ins in md.disasm(img[start:rva + after], base + start):
        r = ins.address - base
        if r >= lo:
            print(f"{r:#09x}: {ins.mnemonic:8s} {ins.op_str}{'  <== HIT' if r == rva else ''}")
