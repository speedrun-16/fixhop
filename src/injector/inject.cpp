#include <windows.h>
#include <tlhelp32.h>

#include <cstdio>
#include <cstdlib>
#include <cwchar>

// minimal x86 LoadLibrary injector
//   inject.exe <process.exe> <dll> [timeout_sec] [--new]
// waits for the target to appear, then runs LoadLibraryW in it

namespace
{
    constexpr int max_ignored = 64;

    // with --new, pids already running when we started are skipped, so a stale
    // instance of the game cannot swallow an injection meant for the one being
    // launched right now
    DWORD find_pid(const wchar_t *name, const DWORD *ignored, int num_ignored)
    {
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap == INVALID_HANDLE_VALUE)
            return 0;

        PROCESSENTRY32W pe = {};
        pe.dwSize = sizeof(pe);
        DWORD pid = 0;

        if (Process32FirstW(snap, &pe))
        {
            do
            {
                if (_wcsicmp(pe.szExeFile, name) != 0)
                    continue;

                bool skip = false;
                for (int i = 0; i < num_ignored && !skip; i++)
                    skip = ignored[i] == pe.th32ProcessID;

                if (!skip)
                {
                    pid = pe.th32ProcessID;
                    break;
                }
            } while (Process32NextW(snap, &pe));
        }

        CloseHandle(snap);
        return pid;
    }

    int snapshot_pids(const wchar_t *name, DWORD *out, int cap)
    {
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap == INVALID_HANDLE_VALUE)
            return 0;

        PROCESSENTRY32W pe = {};
        pe.dwSize = sizeof(pe);
        int n = 0;

        if (Process32FirstW(snap, &pe))
        {
            do
            {
                if (_wcsicmp(pe.szExeFile, name) == 0 && n < cap)
                    out[n++] = pe.th32ProcessID;
            } while (Process32NextW(snap, &pe));
        }

        CloseHandle(snap);
        return n;
    }

    bool already_injected(DWORD pid, const wchar_t *dll_name, wchar_t *loaded_as, size_t loaded_cap)
    {
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, pid);
        if (snap == INVALID_HANDLE_VALUE)
            return false;

        MODULEENTRY32W me = {};
        me.dwSize = sizeof(me);
        bool found = false;

        if (Module32FirstW(snap, &me))
        {
            do
            {
                if (_wcsicmp(me.szModule, dll_name) == 0
                    || _wcsicmp(me.szModule, L"fixhop.asi") == 0)
                {
                    wcsncpy(loaded_as, me.szModule, loaded_cap - 1);
                    loaded_as[loaded_cap - 1] = 0;
                    found = true;
                    break;
                }
            } while (Module32NextW(snap, &me));
        }

        CloseHandle(snap);
        return found;
    }

    bool inject(DWORD pid, const wchar_t *dll_path)
    {
        HANDLE proc = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION
                                  | PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ,
                                  FALSE, pid);
        if (!proc)
        {
            printf("[inject] OpenProcess failed (%lu), try running as admin\n", GetLastError());
            return false;
        }

        bool ok = false;
        bool safe_to_free = true;
        const SIZE_T bytes = (wcslen(dll_path) + 1) * sizeof(wchar_t);
        void *remote = VirtualAllocEx(proc, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);

        if (!remote)
        {
            printf("[inject] VirtualAllocEx failed (%lu)\n", GetLastError());
        }
        else if (!WriteProcessMemory(proc, remote, dll_path, bytes, nullptr))
        {
            printf("[inject] WriteProcessMemory failed (%lu)\n", GetLastError());
        }
        else
        {
            // kernel32 loads at the same base in every process of one bitness,
            // so our own LoadLibraryW is valid in the target
            auto loadlib = (LPTHREAD_START_ROUTINE)GetProcAddress(
                GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW");

            HANDLE th = CreateRemoteThread(proc, nullptr, 0, loadlib, remote, 0, nullptr);
            if (!th)
            {
                printf("[inject] CreateRemoteThread failed (%lu)\n", GetLastError());
            }
            else
            {
                const DWORD wait = WaitForSingleObject(th, 10000);
                if (wait != WAIT_OBJECT_0)
                {
                    // the remote thread may still be reading the path string,
                    // so leave the allocation intact rather than risking a UAF
                    safe_to_free = false;
                    printf("[inject] LoadLibraryW timed out (wait=%lu)\n", wait);
                }
                else
                {
                    DWORD base = 0;
                    GetExitCodeThread(th, &base);
                    if (base && base != STILL_ACTIVE)
                    {
                        printf("[inject] injected, module base 0x%08lX\n", base);
                        ok = true;
                    }
                    else
                    {
                        printf("[inject] LoadLibraryW returned null\n");
                    }
                }
                CloseHandle(th);
            }
        }

        if (remote && safe_to_free)
            VirtualFreeEx(proc, remote, 0, MEM_RELEASE);
        CloseHandle(proc);
        return ok;
    }
}

int wmain(int argc, wchar_t **argv)
{
    if (argc < 3)
    {
        printf("usage: inject.exe <process.exe> <path\\to.dll> [timeout_sec] [--new]\n");
        return 1;
    }

    const wchar_t *proc_name = argv[1];
    int timeout = 120;
    bool only_new = false;

    for (int i = 3; i < argc; i++)
    {
        if (wcscmp(argv[i], L"--new") == 0)
            only_new = true;
        else
            timeout = _wtoi(argv[i]);
    }
    if (timeout < 1)
        timeout = 1;

    wchar_t full[MAX_PATH];
    const DWORD full_len = GetFullPathNameW(argv[2], MAX_PATH, full, nullptr);
    if (full_len == 0 || full_len >= MAX_PATH
        || GetFileAttributesW(full) == INVALID_FILE_ATTRIBUTES)
    {
        wprintf(L"[inject] no such file: %s\n", argv[2]);
        return 1;
    }

    const wchar_t *dll_name = wcsrchr(full, L'\\');
    dll_name = dll_name ? dll_name + 1 : full;

    DWORD ignored[max_ignored];
    const int num_ignored = only_new ? snapshot_pids(proc_name, ignored, max_ignored) : 0;

    if (num_ignored)
        wprintf(L"[inject] ignoring %d %s already running\n", num_ignored, proc_name);
    wprintf(L"[inject] waiting for %s (up to %d s)\n", proc_name, timeout);

    DWORD pid = 0;
    for (int i = 0; i < timeout * 4 && !pid; i++)
    {
        pid = find_pid(proc_name, ignored, num_ignored);
        if (!pid)
            Sleep(250);
    }

    if (!pid)
    {
        wprintf(L"[inject] timed out, %s never appeared\n", proc_name);
        return 1;
    }

    printf("[inject] found pid %lu\n", pid);
    Sleep(1500); // let the process finish its own loader work

    wchar_t loaded_as[MAX_PATH] = {};
    if (already_injected(pid, dll_name, loaded_as, MAX_PATH))
    {
        wprintf(L"[inject] %s is already loaded in pid %lu\n", loaded_as, pid);
        return 0;
    }

    return inject(pid, full) ? 0 : 1;
}
