// The entry point of a program (see startup.c). Apart, because a library has no main.

int plana_initialize(void);
void __cdecl plana_run_at_exit(void);
int __cdecl _crt_atexit(void(__cdecl *function)(void));
int main(int count, char **arguments, char **environment);
int __cdecl _configure_narrow_argv(int mode);
int __cdecl _initialize_narrow_environment(void);
void __cdecl _set_app_type(int type);
int *__cdecl __p___argc(void);
char ***__cdecl __p___argv(void);
__declspec(noreturn) void __cdecl exit(int code);

int mainCRTStartup(void) {
    enum { CONSOLE_PROGRAM = 1, UNEXPANDED_ARGUMENTS = 1 };
    _set_app_type(CONSOLE_PROGRAM);
    _configure_narrow_argv(UNEXPANDED_ARGUMENTS);
    _initialize_narrow_environment();
    if (!plana_initialize()) {
        exit(255);
    }
    _crt_atexit(plana_run_at_exit);
    exit(main(*__p___argc(), *__p___argv(), 0));
}
