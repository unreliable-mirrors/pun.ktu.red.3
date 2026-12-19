// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Issue #464: in an MSVC debug build a failed runtime check (assert,
// _ASSERTE, a checked iterator, an out-of-range index) opens a dialog and
// waits for a click, so an unattended test run hangs. Linked into every test
// program: before main, the CRT's reports go to stderr instead, with the
// call stack, and an assert or error ends the program at once (exit code 3),
// so the test fails with the report in its output.
#if defined(_MSC_VER) && defined(_DEBUG)

#include <crtdbg.h>
#include <cstdio>
#include <cstdlib>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dbghelp.h>

#pragma comment(lib, "dbghelp.lib")

namespace {

void print_stack() {
    void* frames[48] = {};
    const USHORT count = CaptureStackBackTrace(2, 48, frames, nullptr);
    HANDLE process = GetCurrentProcess();
    SymSetOptions(SYMOPT_LOAD_LINES | SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
    const bool symbols = SymInitialize(process, nullptr, TRUE) != FALSE;
    alignas(SYMBOL_INFO) char storage[sizeof(SYMBOL_INFO) + 512] = {};
    auto* symbol = reinterpret_cast<SYMBOL_INFO*>(storage);
    for (USHORT i = 0; i < count; ++i) {
        const auto address = reinterpret_cast<DWORD64>(frames[i]);
        symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
        symbol->MaxNameLen = 511;
        DWORD64 offset = 0;
        IMAGEHLP_LINE64 line = {};
        line.SizeOfStruct = sizeof(line);
        DWORD line_offset = 0;
        if (symbols && SymFromAddr(process, address, &offset, symbol)) {
            if (SymGetLineFromAddr64(process, address, &line_offset, &line)) {
                std::fprintf(stderr, "  %s  %s(%lu)\n", symbol->Name, line.FileName, line.LineNumber);
            } else {
                std::fprintf(stderr, "  %s\n", symbol->Name);
            }
        } else {
            std::fprintf(stderr, "  0x%llx\n", static_cast<unsigned long long>(address));
        }
    }
    std::fflush(stderr);
}

int report_to_stderr(int type, char* message, int* /*return_value*/) {
    std::fputs(message ? message : "(no message)\n", stderr);
    std::fflush(stderr);
    if (type == _CRT_WARN) {
        return 1; // handled; carry on
    }
    std::fputs("CRT debug report (issue #464), the call stack:\n", stderr);
    print_stack();
    std::fputs("ending the test program\n", stderr);
    std::fflush(stderr);
    std::_Exit(3);
}

struct CrtReportsToStderr {
    CrtReportsToStderr() {
        _CrtSetReportHook2(_CRT_RPTHOOK_INSTALL, report_to_stderr);
        // Reports the hook doesn't see (none expected) still never open a window.
        for (int type : {_CRT_WARN, _CRT_ERROR, _CRT_ASSERT}) {
            _CrtSetReportMode(type, _CRTDBG_MODE_FILE | _CRTDBG_MODE_DEBUG);
            _CrtSetReportFile(type, _CRTDBG_FILE_STDERR);
        }
        _set_error_mode(_OUT_TO_STDERR);
        // abort()'s own "Debug Error!" dialog and the error-reporting step.
        _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    }
};

const CrtReportsToStderr crt_reports_to_stderr;

} // namespace

#endif
