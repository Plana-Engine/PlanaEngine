// What the linker puts into every program and library on Windows and usually takes from Microsoft's msvcrt.lib: the entry
// points, the frame of thread-local storage and the stack probe. Written for this trial from the documented formats
// (PE/COFF: .tls and .CRT sections; x64 ABI: __chkstk). The C library itself is ucrtbase.dll, a part of Windows.
//
//     clang --target=x86_64-pc-windows-msvc -O2 -c startup.c program.c

typedef unsigned long long uintptr;
typedef int(__cdecl *Checked)(void);
typedef void(__cdecl *Plain)(void);
typedef void(__stdcall *TlsCallback)(void *, unsigned long, void *);

#pragma comment(lib, "ucrt")
#pragma comment(lib, "vcruntime")

int _fltused = 0x9875;

// Rust throws its panics as a C++ type of its own, whose description names this table. Nobody calls what is in it.
__attribute__((used)) const void *const type_info_table[2] __asm__("??_7type_info@@6B@") = {0, 0};

// Thread-local storage: Rust and C put their data between .tls and .tls$ZZZ, their callbacks between XLA and XLZ.
unsigned long _tls_index = 0;
#pragma section(".tls", read, write)
#pragma section(".tls$ZZZ", read, write)
#pragma section(".CRT$XLA", read)
#pragma section(".CRT$XLZ", read)
#pragma section(".CRT$XIA", read)
#pragma section(".CRT$XIZ", read)
#pragma section(".CRT$XCA", read)
#pragma section(".CRT$XCZ", read)
#pragma section(".rdata$T", read)
__declspec(allocate(".tls")) char _tls_start = 0;
__declspec(allocate(".tls$ZZZ")) char _tls_end = 0;
__declspec(allocate(".CRT$XLA")) const TlsCallback __xl_a = 0;
__declspec(allocate(".CRT$XLZ")) const TlsCallback __xl_z = 0;
__declspec(allocate(".CRT$XIA")) const Checked __xi_a = 0;
__declspec(allocate(".CRT$XIZ")) const Checked __xi_z = 0;
__declspec(allocate(".CRT$XCA")) const Plain __xc_a = 0;
__declspec(allocate(".CRT$XCZ")) const Plain __xc_z = 0;
typedef struct {
    uintptr start, end, index, callbacks;
    unsigned int zero_fill, characteristics;
} TlsDirectory;
__declspec(allocate(".rdata$T")) const TlsDirectory _tls_used = {
    (uintptr)&_tls_start, (uintptr)&_tls_end, (uintptr)&_tls_index, (uintptr)(&__xl_a + 1), 0, 0,
};

// What is to be called at the end, kept for each program and library, because a library can go earlier than the program.
typedef struct {
    Checked *first, *last, *end;
} ExitTable;
int __cdecl _initialize_onexit_table(ExitTable *table);
int __cdecl _register_onexit_function(ExitTable *table, Checked function);
int __cdecl _execute_onexit_table(ExitTable *table);
static ExitTable at_exit;
int __cdecl atexit(Plain function) {
    return _register_onexit_function(&at_exit, (Checked)function);
}
void __cdecl plana_run_at_exit(void) {
    _execute_onexit_table(&at_exit);
}

int plana_initialize(void) {
    if (_initialize_onexit_table(&at_exit)) {
        return 0;
    }
    for (const Checked *item = &__xi_a; item < &__xi_z; item++) {
        if (*item && (*item)()) {
            return 0;
        }
    }
    for (const Plain *item = &__xc_a; item < &__xc_z; item++) {
        if (*item) {
            (*item)();
        }
    }
    return 1;
}

int __stdcall default_dll_main(void *library, unsigned long reason, void *reserved) {
    return 1;
}
int __stdcall DllMain(void *library, unsigned long reason, void *reserved);
#pragma comment(linker, "/alternatename:DllMain=default_dll_main")

int __stdcall _DllMainCRTStartup(void *library, unsigned long reason, void *reserved) {
    enum { PROCESS_DETACH = 0, PROCESS_ATTACH = 1 };
    if (reason == PROCESS_ATTACH && !plana_initialize()) {
        return 0;
    }
    int result = DllMain(library, reason, reserved);
    if (reason == PROCESS_DETACH) {
        plana_run_at_exit();
    }
    return result;
}

// Touches each page of a stack frame larger than one, in order, as Windows grows a stack by one page at a time.
// rax holds the size and stays; every other register stays too.
__attribute__((naked)) void __chkstk(void) {
    __asm__("pushq %rcx\n"
            "pushq %rax\n"
            "leaq 24(%rsp), %rcx\n"
            "1: cmpq $0x1000, %rax\n"
            "jb 2f\n"
            "subq $0x1000, %rcx\n"
            "testb %cl, (%rcx)\n"
            "subq $0x1000, %rax\n"
            "jmp 1b\n"
            "2: subq %rax, %rcx\n"
            "testb %cl, (%rcx)\n"
            "popq %rax\n"
            "popq %rcx\n"
            "retq\n");
}
