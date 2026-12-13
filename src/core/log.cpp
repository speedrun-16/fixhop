#include "core/log.h"

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <cwchar>

namespace fixhop
{
    namespace
    {
        wchar_t g_log_path[MAX_PATH] = {};
        SRWLOCK g_log_lock = SRWLOCK_INIT;
    }

    void log_init(HINSTANCE inst)
    {
        wchar_t dir[MAX_PATH] = {};
        const DWORD len = GetModuleFileNameW(inst, dir, MAX_PATH);
        if (len == 0 || len >= MAX_PATH)
            return;

        if (wchar_t *slash = wcsrchr(dir, L'\\'))
            *(slash + 1) = 0;

        AcquireSRWLockExclusive(&g_log_lock);
        _snwprintf(g_log_path, MAX_PATH - 1, L"%sfixhop.log", dir);
        g_log_path[MAX_PATH - 1] = 0;
        ReleaseSRWLockExclusive(&g_log_lock);
    }

    void log_line(const char *fmt, ...)
    {
        char buf[512];
        va_list ap;
        va_start(ap, fmt);
        _vsnprintf(buf, sizeof(buf) - 2, fmt, ap);
        va_end(ap);
        buf[sizeof(buf) - 2] = 0;
        strcat(buf, "\n");

        OutputDebugStringA(buf);

        AcquireSRWLockExclusive(&g_log_lock);
        if (g_log_path[0])
        {
            // timestamped, because the log spans sessions and the only thing
            // that makes an old line distinguishable from this run is the clock
            SYSTEMTIME t;
            GetLocalTime(&t);

            if (FILE *f = _wfopen(g_log_path, L"a"))
            {
                fprintf(f, "%04d-%02d-%02d %02d:%02d:%02d ",
                        t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
                fputs(buf, f);
                fclose(f);
            }
        }
        ReleaseSRWLockExclusive(&g_log_lock);
    }
}
