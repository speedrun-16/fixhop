#pragma once

#include <windows.h>

// fixhop.log, written beside the module, plus the debugger output stream

namespace fixhop
{
    // picks the log path from where the module was loaded from
    void log_init(HINSTANCE inst);

    void log_line(const char *fmt, ...);
}
