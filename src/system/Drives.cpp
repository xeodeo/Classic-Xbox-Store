#include "system/Drives.h"

#include "XboxXtl.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#ifdef XBOX_RXDK
// RXDK declares the kernel exports; XeImageFileName is ANSI_STRING[1] there.
typedef ANSI_STRING KernelString;
#define XBOX_IMAGE_FILE_NAME (XeImageFileName[0])
#else
namespace
{
// Kernel ANSI_STRING.
struct KernelString
{
    USHORT Length;
    USHORT MaximumLength;
    PCHAR Buffer;
};
} // namespace

extern "C" __declspec(dllimport) LONG __stdcall IoCreateSymbolicLink(KernelString* link, KernelString* device);
extern "C" __declspec(dllimport) LONG __stdcall IoDeleteSymbolicLink(KernelString* link);
// The running XBE, as a device path:
// "\Device\Harddisk0\Partition1\Apps\ClassicXboxStore\default.xbe".
extern "C" __declspec(dllimport) KernelString XeImageFileName;
#define XBOX_IMAGE_FILE_NAME XeImageFileName
#endif

namespace
{
// Xbox disk partitions: 1 = E, 6 = F, 7 = G (F and G exist only with large
// disks and a BIOS or kernel that enables them).
const struct { char letter; const char* device; } kPartitions[Drives::kDriveCount] = {
    {'E', "\\Device\\Harddisk0\\Partition1"},
    {'F', "\\Device\\Harddisk0\\Partition6"},
    {'G', "\\Device\\Harddisk0\\Partition7"},
};

Drives::Drive s_drives[Drives::kDriveCount];
Drives::GameFolder s_folders[Drives::kMaxFolders];
int s_folderCount;
Drives::Game s_games[Drives::kMaxGames];
int s_gameCount;

void mountOne(char letter, const char* device)
{
    char linkName[] = "\\??\\X:";
    linkName[4] = letter;
    char deviceName[64];
    _snprintf(deviceName, sizeof(deviceName), "%s", device);
    deviceName[sizeof(deviceName) - 1] = 0;
    KernelString link = {static_cast<USHORT>(strlen(linkName)), static_cast<USHORT>(sizeof(linkName)), linkName};
    KernelString target = {static_cast<USHORT>(strlen(deviceName)), static_cast<USHORT>(sizeof(deviceName)), deviceName};
    IoDeleteSymbolicLink(&link);
    IoCreateSymbolicLink(&link, &target);
}

bool fileExists(const char* path)
{
    return GetFileAttributesA(path) != (DWORD)-1;
}

// "F:\Apps", "E:\Applications", "F:\Aplicaciones"... -> applications, not games.
bool isAppFolder(const char* folder)
{
    const char* name = strrchr(folder, '\\');
    name = name ? name + 1 : folder;
    if (_strnicmp(name, "apl", 3) == 0) return true;   // Aplicaciones (Spanish)
    for (; *name; ++name)
        if (_strnicmp(name, "app", 3) == 0) return true;   // Apps, Applications, MyApps
    return false;
}

bool hasImage(const char* folder)
{
    char pattern[160];
    _snprintf(pattern, sizeof(pattern), "%s\\*.iso", folder);
    pattern[sizeof(pattern) - 1] = 0;
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    FindClose(h);
    return true;
}

// Games inside `folder` (each subfolder with a default.xbe or an XISO image). Returns the count.
int scanGameFolder(const char* folder, char drive)
{
    const bool app = isAppFolder(folder);
    char pattern[96];
    _snprintf(pattern, sizeof(pattern), "%s\\*", folder);
    pattern[sizeof(pattern) - 1] = 0;
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE)
        return 0;
    int found = 0;
    do
    {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == '.')
            continue;
        char game[160], xbe[176];
        _snprintf(game, sizeof(game), "%s\\%s", folder, fd.cFileName);
        game[sizeof(game) - 1] = 0;
        _snprintf(xbe, sizeof(xbe), "%s\\default.xbe", game);
        xbe[sizeof(xbe) - 1] = 0;
        const bool image = !fileExists(xbe);
        if (image && !hasImage(game))
            continue;
        ++found;
        if (s_gameCount < Drives::kMaxGames)
        {
            Drives::Game& g = s_games[s_gameCount++];
            _snprintf(g.name, sizeof(g.name), "%s", fd.cFileName);
            g.name[sizeof(g.name) - 1] = 0;
            g.drive = drive;
            g.app = app;
            g.image = image;
            _snprintf(g.folder, sizeof(g.folder), "%s", folder);
            g.folder[sizeof(g.folder) - 1] = 0;
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return found;
}

// Each top-level folder of the drive with games inside (E:\Games,
// F:\Juegos, ...) is recorded as a games folder.
void scanDrive(char letter)
{
    char pattern[8];
    _snprintf(pattern, sizeof(pattern), "%c:\\*", letter);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE)
        return;
    do
    {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == '.')
            continue;
        char folder[64];
        _snprintf(folder, sizeof(folder), "%c:\\%s", letter, fd.cFileName);
        folder[sizeof(folder) - 1] = 0;
        const int count = scanGameFolder(folder, letter);
        if (count > 0 && s_folderCount < Drives::kMaxFolders)
        {
            Drives::GameFolder& f = s_folders[s_folderCount++];
            memcpy(f.path, folder, sizeof(f.path));
            f.count = count;
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}

void sortGames()
{
    for (int i = 1; i < s_gameCount; ++i)
        for (int j = i; j > 0 && (s_games[j - 1].app != s_games[j].app ? s_games[j - 1].app
                                                                          : _stricmp(s_games[j - 1].name, s_games[j].name) > 0);
             --j)
        {
            const Drives::Game tmp = s_games[j];
            s_games[j] = s_games[j - 1];
            s_games[j - 1] = tmp;
        }
}
} // namespace

namespace Drives
{
bool mapDTo(const char* folder)
{
    if (!folder || !folder[0] || folder[1] != ':') return false;
    const char* device = nullptr;
    for (int i = 0; i < kDriveCount; ++i)
        if (kPartitions[i].letter == toupper(static_cast<unsigned char>(folder[0]))) device = kPartitions[i].device;
    if (!device) return false;
    // "F:\Games\Halo 2" -> "\Device\Harddisk0\Partition6\Games\Halo 2"
    char target[260];
    _snprintf(target, sizeof(target), "%s%s", device, folder + 2);
    target[sizeof(target) - 1] = 0;
    size_t length = strlen(target);
    while (length > 0 && target[length - 1] == '\\') target[--length] = 0;
    char linkName[] = "\\??\\D:";
    KernelString link = {static_cast<USHORT>(sizeof(linkName) - 1), static_cast<USHORT>(sizeof(linkName)), linkName};
    KernelString dest = {static_cast<USHORT>(length), static_cast<USHORT>(sizeof(target)), target};
    IoDeleteSymbolicLink(&link);
    return IoCreateSymbolicLink(&link, &dest) >= 0;
}

void mount()
{
    for (int i = 0; i < kDriveCount; ++i)
        mountOne(kPartitions[i].letter, kPartitions[i].device);

    // D: to the XBE folder. Some dashboards (UnleashX, XBMC...) leave D: on the
    // DVD drive, and then files next to default.xbe (ia_session.json) are not
    // found. Same as XboxGameDrive in OptiCraft.
    const KernelString& image = XBOX_IMAGE_FILE_NAME;
    if (image.Buffer == nullptr || image.Length == 0) return;
    int slash = -1;
    for (int i = 0; i < image.Length; ++i)
        if (image.Buffer[i] == '\\') slash = i;
    char folder[260];
    if (slash <= 0 || slash >= static_cast<int>(sizeof(folder))) return;
    memcpy(folder, image.Buffer, slash);
    folder[slash] = 0;
    char linkName[] = "\\??\\D:";
    KernelString link = {static_cast<USHORT>(sizeof(linkName) - 1), static_cast<USHORT>(sizeof(linkName)), linkName};
    KernelString device = {static_cast<USHORT>(slash), static_cast<USHORT>(sizeof(folder)), folder};
    IoDeleteSymbolicLink(&link);
    IoCreateSymbolicLink(&link, &device);
}

void scan()
{
    s_folderCount = 0;
    s_gameCount = 0;
    for (int i = 0; i < kDriveCount; ++i)
    {
        Drive& d = s_drives[i];
        d.letter = kPartitions[i].letter;
        char root[4] = {d.letter, ':', '\\', 0};
        ULARGE_INTEGER freeToCaller, total, freeTotal;
        d.present = GetDiskFreeSpaceExA(root, &freeToCaller, &total, &freeTotal) != 0;
        d.freeBytes = d.present ? freeToCaller.QuadPart : 0;
        d.totalBytes = d.present ? total.QuadPart : 0;
        if (d.present)
            scanDrive(d.letter);
    }
    sortGames();
}

const Drive* drives() { return s_drives; }

const GameFolder* folders(int* count)
{
    *count = s_folderCount;
    return s_folders;
}

const Game* games(int* count)
{
    *count = s_gameCount;
    return s_games;
}
} // namespace Drives
