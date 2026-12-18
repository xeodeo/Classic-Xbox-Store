#pragma once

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

// Failure text from a worker thread ("" if none); the UI shows it.
const char* crashText();
}
