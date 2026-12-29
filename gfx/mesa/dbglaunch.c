/* Tiny launcher-debugger: runs a program and, when it crashes or aborts, prints the stack of the faulting
 * thread as module + offset (to be looked up in the .pdb). Usage: dbglaunch.exe program.exe [args...]
 * Only the program it starts is debugged; it is killed when it faults or after 60 seconds. */
#include <windows.h>
#include <dbghelp.h>
#include <stdio.h>
#include <string.h>

#define MAXMOD 256
static struct { DWORD64 base; char name[260]; } mods[MAXMOD];
static int nmods;

static void add_module(HANDLE file, LPVOID base)
{
    char path[260] = "?";
    if (file) {
        typedef DWORD (WINAPI *PFN)(HANDLE, LPSTR, DWORD, DWORD);
        PFN f = (PFN)GetProcAddress(GetModuleHandleA("kernel32.dll"), "GetFinalPathNameByHandleA");
        if (f) f(file, path, sizeof(path), 0);
    }
    if (nmods < MAXMOD) { mods[nmods].base = (DWORD64)base; strncpy(mods[nmods].name, path, 259); ++nmods; }
}

static void where(HANDLE proc, DWORD64 addr)
{
    int best = -1;
    for (int i = 0; i < nmods; ++i) if (mods[i].base <= addr && (best < 0 || mods[i].base > mods[best].base)) best = i;
    if (best >= 0 && addr - mods[best].base < 0x10000000) printf("  %s + 0x%llx\n", mods[best].name, (unsigned long long)(addr - mods[best].base));
    else printf("  0x%llx\n", (unsigned long long)addr);
}

static DWORD64 read_mem(HANDLE proc, DWORD64 a) { DWORD64 v = 0; SIZE_T n; ReadProcessMemory(proc, (LPCVOID)a, &v, sizeof(v), &n); return v; }

static void dump_stack(HANDLE proc, HANDLE thread)
{
    CONTEXT ctx; memset(&ctx, 0, sizeof(ctx)); ctx.ContextFlags = CONTEXT_FULL;
    if (!GetThreadContext(thread, &ctx)) { printf("no thread context\n"); return; }
    /* ARM64 frame-pointer walk: [fp] = previous fp, [fp+8] = return address. Good enough to find the caller chain. */
    printf("pc, lr and frame-pointer chain:\n");
    where(proc, ctx.Pc);
    where(proc, ctx.Lr);
    DWORD64 fp = ctx.Fp;
    for (int i = 0; i < 40 && fp; ++i) {
        DWORD64 next = read_mem(proc, fp), ret = read_mem(proc, fp + 8);
        if (!ret) break;
        where(proc, ret);
        if (next <= fp) break;
        fp = next;
    }
}

int main(int argc, char **argv)
{
    if (argc < 2) { printf("usage: dbglaunch program [args]\n"); return 2; }
    char cmd[2048] = ""; for (int i = 1; i < argc; ++i) { strcat(cmd, "\""); strcat(cmd, argv[i]); strcat(cmd, "\" "); }
    STARTUPINFOA si = { sizeof(si) }; PROCESS_INFORMATION pi;
    if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE, DEBUG_ONLY_THIS_PROCESS, NULL, NULL, &si, &pi)) { printf("CreateProcess failed %lu\n", GetLastError()); return 1; }
    DWORD start = GetTickCount(); int done = 0;
    while (!done && GetTickCount() - start < 60000) {
        DEBUG_EVENT ev;
        if (!WaitForDebugEvent(&ev, 500)) continue;
        DWORD cont = DBG_CONTINUE;
        switch (ev.dwDebugEventCode) {
        case CREATE_PROCESS_DEBUG_EVENT: add_module(ev.u.CreateProcessInfo.hFile, ev.u.CreateProcessInfo.lpBaseOfImage); break;
        case LOAD_DLL_DEBUG_EVENT: add_module(ev.u.LoadDll.hFile, ev.u.LoadDll.lpBaseOfDll); break;
        case EXCEPTION_DEBUG_EVENT: {
            DWORD code = ev.u.Exception.ExceptionRecord.ExceptionCode;
            cont = DBG_EXCEPTION_NOT_HANDLED;
            if (code == 0xC0000409 || code == 0xC0000005 || code == 0xC0000374 || code == 0xC000001D || code == 0xC0000094 || code == 0x80000003 + 0x40000000) {
                printf("FAULT code 0x%08lx at %p (thread %lu, first chance %lu)\n", code, ev.u.Exception.ExceptionRecord.ExceptionAddress, ev.dwThreadId, ev.u.Exception.dwFirstChance);
                if (ev.u.Exception.ExceptionRecord.NumberParameters >= 1) printf("  param0 = %llu\n", (unsigned long long)ev.u.Exception.ExceptionRecord.ExceptionInformation[0]);
                HANDLE th = OpenThread(THREAD_ALL_ACCESS, FALSE, ev.dwThreadId);
                if (th) { dump_stack(pi.hProcess, th); CloseHandle(th); }
                done = 1;
            }
            break; }
        case EXIT_PROCESS_DEBUG_EVENT: printf("process exited with code %lu\n", ev.u.ExitProcess.dwExitCode); done = 1; break;
        }
        ContinueDebugEvent(ev.dwProcessId, ev.dwThreadId, cont);
    }
    TerminateProcess(pi.hProcess, 1);
    return 0;
}
