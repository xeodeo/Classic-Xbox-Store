#pragma once

#include <string>
#include <vector>

// Files and folders through XAPI. Paths like "T:\cache\art\x.jpg".
namespace Files
{
bool exists(const char* path);
bool readAll(const char* path, std::vector<unsigned char>& out);
// Writes to a temporary file and renames it: an interruption leaves no broken file.
bool writeAll(const char* path, const void* data, size_t length);
// Writes and forces the data to disk (FlushFileBuffers), without renaming: for
// data that must survive power-off or quitting with the button combination.
bool writeDurable(const char* path, const void* data, size_t length);
// Creates the folder and any missing parents.
void makeDirectories(const char* path);
// Cache root: T:\ (E:\TDATA\<title id>), which XAPI mounts by itself.
const char* cacheRoot();
}

// Lock for data shared by the UI thread and worker threads.
class Lock
{
public:
    Lock();
    ~Lock();
    void enter();
    void leave();

private:
    void* m_cs;
};

class Guard
{
public:
    explicit Guard(Lock& lock) : m_lock(lock) { m_lock.enter(); }
    ~Guard() { m_lock.leave(); }

private:
    Lock& m_lock;
};
