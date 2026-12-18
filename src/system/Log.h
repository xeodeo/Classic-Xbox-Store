#pragma once

#include <string>
#include <variant>

// Log in T:\cxs_log.txt (= E:\TDATA\FFFF4358\cxs_log.txt, readable over FTP)
// and crash handler: an access violation or an exception escaping any thread
// is logged with registers and stack, to look up in the .map file.
namespace Log
{
void write(const char* format, ...);

// Call at the start of main(), on the UI thread.
void installCrashHandler();

// Last lines written (newest last), for display.
int recent(char lines[][128], int maxLines);

struct Tail
{
    std::string text;
    bool cut;   // the log is longer: `text` starts inside a line
};
enum class TailError { NoFile, ReadFailed };
// The last `maxBytes` of the log file.
std::variant<Tail, TailError> tail(unsigned long maxBytes);

// Failure text from a worker thread ("" if none); the UI shows it.
const char* crashText();
}
