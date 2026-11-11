"""List every call site in ffxvi.exe that calls a bink2w64.dll function (via the delay-load IAT),
grouped by the containing function (from .pdata)."""
import sys, bisect
import pefile
from capstone import Cs, CS_ARCH_X86, CS_MODE_64

path = sys.argv[1]
pe = pefile.PE(path, fast_load=True)
pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY['IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT'],
                                       pefile.DIRECTORY_ENTRY['IMAGE_DIRECTORY_ENTRY_EXCEPTION']])
base = pe.OPTIONAL_HEADER.ImageBase
slots = {}
for d in pe.DIRECTORY_ENTRY_DELAY_IMPORT:
    if d.dll.decode().lower() != 'bink2w64.dll':
        continue
    for imp in d.imports:
        slots[imp.address] = imp.name.decode()   # VA of the IAT slot
print(f"{len(slots)} bink slots")

funcs = sorted((e.struct.BeginAddress, e.struct.EndAddress) for e in pe.DIRECTORY_ENTRY_EXCEPTION)
starts = [f[0] for f in funcs]
def func_of(rva):
    i = bisect.bisect_right(starts, rva) - 1
    return funcs[i] if i >= 0 and funcs[i][0] <= rva < funcs[i][1] else None

text = next(s for s in pe.sections if s.Name.startswith(b'.text'))
code = text.get_data()
tva = base + text.VirtualAddress
md = Cs(CS_ARCH_X86, CS_MODE_64)
md.skipdata = True
hits = {}
# fast pre-filter: FF 15 = call [rip+disp32], 48 8B 05.. = mov rax,[rip+disp] (address taken)
i = 0
n = len(code)
while True:
    i = code.find(b'\xff\x15', i)
    if i < 0:
        break
    disp = int.from_bytes(code[i + 2:i + 6], 'little', signed=True)
    target = tva + i + 6 + disp
    if target in slots:
        rva = text.VirtualAddress + i
        f = func_of(rva)
        hits.setdefault(f, []).append((rva, slots[target]))
    i += 2
for f, calls in sorted(hits.items(), key=lambda kv: kv[0] or (0, 0)):
    names = ', '.join(f"{name}@{rva:#x}" for rva, name in calls)
    print(f"func {f[0]:#x}-{f[1]:#x} ({f[1]-f[0]} bytes): {names}" if f else f"(no func): {names}")
