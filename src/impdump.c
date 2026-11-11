// impdump - list DLLs a PE file imports (and functions for a chosen DLL), static and delay-load.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <string.h>

static void *rva(HMODULE m, DWORD r) { return (BYTE *)m + r; }

int main(int argc, char **argv) {
    HMODULE m = LoadLibraryExA(argv[1], NULL, DONT_RESOLVE_DLL_REFERENCES);
    if (!m) { printf("load failed %lu\n", GetLastError()); return 1; }
    IMAGE_NT_HEADERS *nt = rva(m, ((IMAGE_DOS_HEADER *)m)->e_lfanew);
    IMAGE_DATA_DIRECTORY *dd = nt->OptionalHeader.DataDirectory;
    const char *want = argc > 2 ? argv[2] : "";

    printf("== static imports\n");
    if (dd[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress) {
        for (IMAGE_IMPORT_DESCRIPTOR *d = rva(m, dd[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress); d->Name; d++) {
            const char *dll = rva(m, d->Name);
            int n = 0;
            IMAGE_THUNK_DATA *t = rva(m, d->OriginalFirstThunk ? d->OriginalFirstThunk : d->FirstThunk);
            for (IMAGE_THUNK_DATA *x = t; x->u1.AddressOfData; x++) n++;
            printf("%s (%d)\n", dll, n);
            if (!_stricmp(dll, want))
                for (; t->u1.AddressOfData; t++)
                    if (!IMAGE_SNAP_BY_ORDINAL(t->u1.Ordinal))
                        printf("    %s\n", ((IMAGE_IMPORT_BY_NAME *)rva(m, (DWORD)t->u1.AddressOfData))->Name);
        }
    }
    printf("== delay-load imports\n");
    if (dd[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT].VirtualAddress) {
        for (IMAGE_DELAYLOAD_DESCRIPTOR *d = rva(m, dd[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT].VirtualAddress); d->DllNameRVA; d++)
            printf("%s\n", (char *)rva(m, d->DllNameRVA));
    }
    return 0;
}
