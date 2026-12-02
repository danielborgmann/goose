// crashstack: runs a program under the Windows debug API and, at its first
// access violation or other fatal exception, prints the faulting thread's
// stack with symbols and source lines (from the program's PDB).
//
//   cl /O2 /EHsc /std:c++17 crashstack.cpp dbghelp.lib   (after vcvars64.bat)
//   crashstack goose.exe -O2 -o out.c test.goose
//
// Use a RelWithDebInfo build for useful frames. The exit code is the
// program's, or 3 after printing a stack.
#include <windows.h>
#include <dbghelp.h>
#include <cstdio>
#include <string>

static void PrintStack(HANDLE proc, HANDLE thread) {
    CONTEXT ctx = {};
    ctx.ContextFlags = CONTEXT_FULL;
    GetThreadContext(thread, &ctx);
    STACKFRAME64 f = {};
    f.AddrPC.Offset = ctx.Rip;    f.AddrPC.Mode = AddrModeFlat;
    f.AddrFrame.Offset = ctx.Rbp; f.AddrFrame.Mode = AddrModeFlat;
    f.AddrStack.Offset = ctx.Rsp; f.AddrStack.Mode = AddrModeFlat;
    for (int i = 0; i < 64; i++) {
        if (!StackWalk64(IMAGE_FILE_MACHINE_AMD64, proc, thread, &f, &ctx, nullptr,
                         SymFunctionTableAccess64, SymGetModuleBase64, nullptr))
            break;
        if (!f.AddrPC.Offset) break;
        char buf[sizeof(SYMBOL_INFO) + 512] = {};
        auto sym = (SYMBOL_INFO *)buf;
        sym->SizeOfStruct = sizeof(SYMBOL_INFO);
        sym->MaxNameLen = 511;
        DWORD64 disp = 0;
        auto name = SymFromAddr(proc, f.AddrPC.Offset, &disp, sym) ? sym->Name : "?";
        IMAGEHLP_LINE64 line = {};
        line.SizeOfStruct = sizeof(line);
        DWORD ldisp = 0;
        if (SymGetLineFromAddr64(proc, f.AddrPC.Offset, &ldisp, &line))
            printf("#%-2d %s  %s:%lu\n", i, name, line.FileName, line.LineNumber);
        else
            printf("#%-2d %s  +0x%llx\n", i, name, (unsigned long long)disp);
    }
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: crashstack program args...\n"); return 2; }
    std::string cmd;
    for (int i = 1; i < argc; i++) {
        if (i > 1) cmd += ' ';
        cmd += '"';
        cmd += argv[i];
        cmd += '"';
    }
    STARTUPINFOA si = { sizeof(si) };
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessA(nullptr, cmd.data(), nullptr, nullptr, FALSE, DEBUG_ONLY_THIS_PROCESS,
                        nullptr, nullptr, &si, &pi)) {
        fprintf(stderr, "crashstack: cannot start %s (%lu)\n", argv[1], GetLastError());
        return 2;
    }
    // The image's full path, so dbghelp finds the PDB the linker named.
    char full[MAX_PATH];
    std::string exe = GetFullPathNameA(argv[1], MAX_PATH, full, nullptr) ? full : argv[1];
    SymSetOptions(SYMOPT_LOAD_LINES | SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
    bool syminit = false;
    for (;;) {
        DEBUG_EVENT ev;
        if (!WaitForDebugEvent(&ev, INFINITE)) return 2;
        DWORD cont = DBG_CONTINUE;
        switch (ev.dwDebugEventCode) {
            case CREATE_PROCESS_DEBUG_EVENT:
                SymInitialize(pi.hProcess, nullptr, FALSE);
                SymLoadModuleEx(pi.hProcess, ev.u.CreateProcessInfo.hFile, exe.c_str(), nullptr,
                                (DWORD64)ev.u.CreateProcessInfo.lpBaseOfImage, 0, nullptr, 0);
                syminit = true;
                if (ev.u.CreateProcessInfo.hFile) CloseHandle(ev.u.CreateProcessInfo.hFile);
                break;
            case LOAD_DLL_DEBUG_EVENT:
                if (syminit)
                    SymLoadModuleEx(pi.hProcess, ev.u.LoadDll.hFile, nullptr, nullptr,
                                    (DWORD64)ev.u.LoadDll.lpBaseOfDll, 0, nullptr, 0);
                if (ev.u.LoadDll.hFile) CloseHandle(ev.u.LoadDll.hFile);
                break;
            case EXCEPTION_DEBUG_EVENT: {
                auto code = ev.u.Exception.ExceptionRecord.ExceptionCode;
                auto fatal = code == EXCEPTION_ACCESS_VIOLATION ||
                             code == EXCEPTION_STACK_OVERFLOW ||
                             code == EXCEPTION_ILLEGAL_INSTRUCTION ||
                             code == EXCEPTION_INT_DIVIDE_BY_ZERO ||
                             !ev.u.Exception.dwFirstChance;
                if (code == EXCEPTION_BREAKPOINT) break;   // The loader's.
                cont = DBG_EXCEPTION_NOT_HANDLED;
                if (fatal) {
                    printf("crashstack: exception 0x%08lx at %p\n", code,
                           ev.u.Exception.ExceptionRecord.ExceptionAddress);
                    // Every module is mapped by now: load them all afresh.
                    SymCleanup(pi.hProcess);
                    SymInitialize(pi.hProcess, nullptr, TRUE);
                    auto th = OpenThread(THREAD_ALL_ACCESS, FALSE, ev.dwThreadId);
                    PrintStack(pi.hProcess, th);
                    CloseHandle(th);
                    TerminateProcess(pi.hProcess, 3);
                    return 3;
                }
                break;
            }
            case EXIT_PROCESS_DEBUG_EVENT:
                return (int)ev.u.ExitProcess.dwExitCode;
        }
        ContinueDebugEvent(ev.dwProcessId, ev.dwThreadId, cont);
    }
}
