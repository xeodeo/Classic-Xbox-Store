// File log and crash handler (adapted from XboxCrashLog in OptiCraft, which
// sends the same over the network).
#include "system/Log.h"

#include "XboxXtl.h"

#include <exception>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

namespace
{
const char kPath[] = "T:\\cxs_log.txt";

volatile LONG s_lock;
const int kRecent = 16;
char s_recent[kRecent][128];
int s_recentNext;
int s_recentCount;
DWORD s_mainThreadId;
volatile LONG s_reported;
char s_crashText[160];

void lock()
{
    while (InterlockedCompareExchange(&s_lock, 1, 0) != 0) Sleep(1);
}

void unlock()
{
    InterlockedExchange(&s_lock, 0);
}

void append(const char* text, int length)
{
    HANDLE f = CreateFileA(kPath, GENERIC_WRITE, FILE_SHARE_READ, NULL, OPEN_ALWAYS, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    SetFilePointer(f, 0, NULL, FILE_END);
    DWORD written = 0;
    WriteFile(f, text, length, &written, NULL);
    CloseHandle(f);   // closed after each line: if the console hangs, the text is kept
}

// Addresses inside the loaded XBE (base 0x10000); the .map shows them 0x3F0000 higher.
bool looksLikeCode(DWORD value)
{
    return value >= 0x00011000 && value < 0x00800000;
}

void logStackWords(DWORD esp)
{
    char line[256];
    int length = 0, found = 0;
    const DWORD* stack = reinterpret_cast<const DWORD*>(esp);
    for (int i = 0; i < 512 && found < 24; ++i) {
        DWORD value = 0;
        __try {
            value = stack[i];
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            break;
        }
        if (!looksLikeCode(value)) continue;
        ++found;
        length += _snprintf(line + length, sizeof(line) - length, " %08lx", value + 0x3F0000);
        if (length > 200) {
            Log::write("stack (.map addresses):%s", line);
            length = 0;
        }
    }
    if (length > 0) Log::write("stack (.map addresses):%s", line);
}

[[noreturn]] void park()
{
    // The thread stays parked: if it was a worker, the UI keeps running and shows the failure.
    for (;;) Sleep(1000);
}

LONG WINAPI unhandledFilter(EXCEPTION_POINTERS* info)
{
    const DWORD thread = GetCurrentThreadId();
    if (InterlockedExchange(&s_reported, 1) != 0) park();
    const EXCEPTION_RECORD* record = info ? info->ExceptionRecord : nullptr;
    const CONTEXT* context = info ? info->ContextRecord : nullptr;
    const DWORD mapAddress = record ? reinterpret_cast<DWORD>(record->ExceptionAddress) + 0x3F0000 : 0;
    _snprintf(s_crashText, sizeof(s_crashText), "Exception %08lx in the %s thread (map %08lx)",
              record ? record->ExceptionCode : 0, thread == s_mainThreadId ? "main" : "worker", mapAddress);
    Log::write("FAILURE: exception %08lx at %p, %s thread %lu (.map address %08lx)",
               record ? record->ExceptionCode : 0, record ? record->ExceptionAddress : nullptr,
               thread == s_mainThreadId ? "main" : "worker", thread, mapAddress);
    if (record && record->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && record->NumberParameters >= 2)
        Log::write("access violation: %s %08lx", record->ExceptionInformation[0] ? "write to" : "read from",
                   static_cast<DWORD>(record->ExceptionInformation[1]));
    if (context) {
        Log::write("eax=%08lx ebx=%08lx ecx=%08lx edx=%08lx esi=%08lx edi=%08lx eip=%08lx esp=%08lx ebp=%08lx",
                   context->Eax, context->Ebx, context->Ecx, context->Edx, context->Esi, context->Edi, context->Eip,
                   context->Esp, context->Ebp);
        logStackWords(context->Esp);
    }
    park();
}

[[noreturn]] void terminateHandler()
{
    const char* what = "unknown";
    try {
        const std::exception_ptr current = std::current_exception();
        if (current) std::rethrow_exception(current);
        what = "std::terminate without an exception";
    } catch (const std::exception& e) {
        _snprintf(s_crashText, sizeof(s_crashText), "Exception: %s", e.what());
        Log::write("FAILURE: uncaught C++ exception: %s", e.what());
        park();
    } catch (...) {
        what = "exception not derived from std::exception";
    }
    _snprintf(s_crashText, sizeof(s_crashText), "Exception: %s", what);
    Log::write("FAILURE: uncaught C++ exception: %s", what);
    park();
}
} // namespace

namespace Log
{
void write(const char* format, ...)
{
    char line[512];
    const DWORD now = GetTickCount();
    int length = _snprintf(line, sizeof(line), "[%6lu.%03lu] ", now / 1000, now % 1000);
    va_list args;
    va_start(args, format);
    const int n = _vsnprintf(line + length, sizeof(line) - length - 3, format, args);
    va_end(args);
    length = n < 0 ? static_cast<int>(sizeof(line)) - 3 : length + n;
    line[length++] = '\r';
    line[length++] = '\n';
    lock();
    append(line, length);
    _snprintf(s_recent[s_recentNext], sizeof(s_recent[0]), "%.*s", length - 2, line);
    s_recent[s_recentNext][sizeof(s_recent[0]) - 1] = 0;
    s_recentNext = (s_recentNext + 1) % kRecent;
    if (s_recentCount < kRecent) ++s_recentCount;
    unlock();
}

std::variant<Tail, TailError> tail(unsigned long maxBytes)
{
    // Allocated before the lock: a throw while holding it would stop every later Log::write.
    Tail result{std::string(maxBytes, '\0'), false};
    lock();   // no line is half written while it is read
    HANDLE f = CreateFileA(kPath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        unlock();
        return TailError::NoFile;
    }
    const DWORD size = GetFileSize(f, NULL);
    const DWORD start = size > maxBytes ? size - maxBytes : 0;
    DWORD got = 0;
    const bool ok = size != INVALID_FILE_SIZE &&
                    SetFilePointer(f, static_cast<LONG>(start), NULL, FILE_BEGIN) != INVALID_SET_FILE_POINTER &&
                    ReadFile(f, &result.text[0], size - start, &got, NULL);
    CloseHandle(f);
    unlock();
    if (!ok) return TailError::ReadFailed;
    result.text.resize(got);
    result.cut = start > 0;
    return result;
}

void installCrashHandler()
{
    s_mainThreadId = GetCurrentThreadId();
    SetUnhandledExceptionFilter(unhandledFilter);
    std::set_terminate(terminateHandler);
    Log::write("--- Classic Xbox Store starting ---");
}

int recent(char lines[][128], int maxLines)
{
    lock();
    const int n = s_recentCount < maxLines ? s_recentCount : maxLines;
    for (int i = 0; i < n; ++i) {
        const int index = (s_recentNext - n + i + kRecent) % kRecent;
        memcpy(lines[i], s_recent[index], sizeof(s_recent[0]));
    }
    unlock();
    return n;
}

const char* crashText()
{
    return s_crashText;
}
} // namespace Log
