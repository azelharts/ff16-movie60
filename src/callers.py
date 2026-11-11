"""Find direct (E8 rel32) callers of a function RVA in a PE file, and reads of an object field offset."""
import sys, bisect
import pefile

path, target = sys.argv[1], int(sys.argv[2], 16)
pe = pefile.PE(path, fast_load=True)
pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY['IMAGE_DIRECTORY_ENTRY_EXCEPTION']])
funcs = sorted((e.struct.BeginAddress, e.struct.EndAddress) for e in pe.DIRECTORY_ENTRY_EXCEPTION)
starts = [f[0] for f in funcs]
def func_of(rva):
    i = bisect.bisect_right(starts, rva) - 1
    return funcs[i] if i >= 0 and funcs[i][0] <= rva < funcs[i][1] else None

text = next(s for s in pe.sections if s.Name.startswith(b'.text'))
code = text.get_data()
i = 0
while True:
    i = code.find(b'\xe8', i)
    if i < 0 or i + 5 > len(code):
        break
    rel = int.from_bytes(code[i + 1:i + 5], 'little', signed=True)
    rva = text.VirtualAddress + i
    if rva + 5 + rel == target:
        f = func_of(rva)
        print(f"call at {rva:#x} in func {f[0]:#x}-{f[1]:#x}" if f else f"call at {rva:#x}")
    i += 1
