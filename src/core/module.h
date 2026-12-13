#pragma once

#include <windows.h>

// a loaded pe image as a range of memory: where it is, what its sections
// are, finding bytes in it and writing over its code. nothing here knows
// what the module is for

namespace fixhop
{
    // a module's mapped address range, for deciding whether a pointer lands
    // inside it
    struct code_range
    {
        BYTE *base = nullptr;
        SIZE_T size = 0;

        bool contains(const void *p) const {
            return base && (BYTE *)p >= base && (BYTE *)p < base + size;
        }
    };

    // empty range when the module is not loaded or its headers do not parse
    code_range module_range(const char *name);

    struct section
    {
        BYTE *begin;
        BYTE *end;
        DWORD chars; // IMAGE_SCN_* characteristics
    };

    // calls fn(const section &) for every section whose characteristics
    // include all of wanted. section memory is always readable, so the
    // callback can walk it without probing
    using section_fn = void (*)(const section &s, void *ctx);
    void each_section(const code_range &mod, DWORD wanted, section_fn fn, void *ctx);

    template <class F>
    void each_section(const code_range &mod, DWORD wanted, F &&fn)
    {
        each_section(mod, wanted, [](const section &s, void *ctx) { (*(F *)ctx)(s); }, &fn);
    }

    // occurrences of pat across the sections that match wanted, with the
    // first one in *first. a caller that needs a unique match checks for 1
    int count_matches(const code_range &mod, DWORD wanted, const void *pat, size_t n, BYTE **first);

    // copies over code: lifts the page protection for the write, puts it
    // back and flushes the instruction cache. false with GetLastError set
    // when the protection could not be changed
    bool write_code(void *dst, const void *src, size_t n);
}
