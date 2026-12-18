#include "store/Installer.h"

#include "ui/Lang.h"

#include "XboxXtl.h"
#include "net/Http.h"
#include "store/SegmentSchedule.h"
#include "store/Session.h"
#include "store/Settings.h"
#include "store/Xiso.h"
#include "system/Files.h"
#include "system/Log.h"

#include "zlib.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <optional>
#include <string>
#include <vector>

namespace
{
const long long kPartSize = 0xF0000000LL;        // 3.75 GB: FATX does not allow 4 GB files
const long long kRedumpGameOffset = 0x18300000LL; // game partition in a redump image
const long long kHeaderOffset = 0x10000;          // XDVDFS header (sector 32)
const int kSector = 2048;
const char kMagic[] = "MICROSOFT*XBOX*MEDIA";
const int kMagicLength = 20;
const int kMaxParts = 4;

Lock s_lock;
Installer::Progress s_progress;
volatile LONG s_busy;
volatile LONG s_cancel;
volatile LONG s_pause;
DownloadQueue::EntryId s_id;
Catalog::Game s_game;
char s_drive;

void setPhase(Installer::Phase phase, const char* text)
{
    Guard guard(s_lock);
    s_progress.phase = phase;
    _snprintf(s_progress.text, sizeof(s_progress.text), "%s", text);
    s_progress.text[sizeof(s_progress.text) - 1] = 0;
}

void setCounters(long long done, long long total, float speed)
{
    Guard guard(s_lock);
    s_progress.done = done;
    s_progress.total = total;
    s_progress.speed = speed;
}

void fail(const char* text)
{
    Log::write("install: FAILED: %s", text);
    setPhase(Installer::Phase::Failed, text);
}

long long freeBytes(char drive)
{
    char root[4] = {drive, ':', '\\', 0};
    ULARGE_INTEGER freeToCaller, total, freeTotal;
    if (!GetDiskFreeSpaceExA(root, &freeToCaller, &total, &freeTotal)) return 0;
    return static_cast<long long>(freeToCaller.QuadPart);
}

void formatGb(long long bytes, char* out, int size)
{
    _snprintf(out, size, "%.1f GB", double(bytes) / (1024.0 * 1024.0 * 1024.0));
    out[size - 1] = 0;
}

// Game partition parts on disk.
class Parts
{
public:
    explicit Parts(const char* folder)
    {
        _snprintf(m_folder, sizeof(m_folder), "%s", folder);
        m_folder[sizeof(m_folder) - 1] = 0;
        for (int i = 0; i < kMaxParts; ++i) m_write[i] = m_read[i] = INVALID_HANDLE_VALUE;
    }

    ~Parts()
    {
        close();
        free(m_buffer);
    }

    bool create()
    {
        Files::makeDirectories(m_folder);
        removeFiles();
        return Files::exists(m_folder);
    }

    // To resume a download: reuses the existing parts, cut to `written`
    // bytes (what was on disk at the last checkpoint).
    bool openExisting(long long written)
    {
        for (int part = 0; part < kMaxParts; ++part) {
            const long long start = part * kPartSize;
            char path[128];
            partPath(part, path, sizeof(path));
            if (start >= written) {
                DeleteFileA(path);   // data after the checkpoint is not needed
                continue;
            }
            const long long size = written - start < kPartSize ? written - start : kPartSize;
            HANDLE h = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
            if (h == INVALID_HANDLE_VALUE) return false;
            LONG high = 0;
            if (SetFilePointer(h, static_cast<LONG>(size & 0xFFFFFFFF), &high, FILE_BEGIN) == INVALID_SET_FILE_POINTER &&
                GetLastError() != NO_ERROR) {
                CloseHandle(h);
                return false;
            }
            if (!SetEndOfFile(h)) {
                CloseHandle(h);
                return false;
            }
            if (size == kPartSize) CloseHandle(h);   // full part: never written again
            else m_write[part] = h;                  // writing continues here
        }
        m_flushed = written;
        m_accepted = written;
        return true;
    }

    // Bytes already on disk and readable with read().
    long long flushed() const { return m_flushed; }
    // Bytes accepted (on disk, queued or in the buffer).
    long long written() const { return m_accepted; }

    // Copies data into a buffer; full buffers are written by another thread, so
    // download and inflate do not stop while the disk works.
    bool write(const unsigned char* data, int length)
    {
        while (length > 0) {
            if (m_failed) return false;
            if (!m_buffer) m_buffer = static_cast<unsigned char*>(malloc(kBuffer));
            if (!m_buffer) return false;
            const int n = length < kBuffer - m_fill ? length : kBuffer - m_fill;
            memcpy(m_buffer + m_fill, data, n);
            m_fill += n;
            m_accepted += n;
            data += n;
            length -= n;
            if (m_fill == kBuffer && !queueBuffer()) return false;
        }
        return true;
    }

    // Forces written data to the disk (not only the Xbox cache): a checkpoint
    // must survive power-off.
    bool sync()
    {
        if (!flush()) return false;
        for (int i = 0; i < kMaxParts; ++i)
            if (m_write[i] != INVALID_HANDLE_VALUE && !FlushFileBuffers(m_write[i])) return false;
        return true;
    }

    // Waits until everything accepted is on disk.
    bool flush()
    {
        if (m_fill > 0 && !queueBuffer()) return false;
        for (;;) {
            {
                Guard guard(m_lock);
                if (m_queue.empty() && !m_writing) break;
            }
            if (m_failed) return false;
            Sleep(2);
        }
        return !m_failed;
    }

    // Reads from data already written (offset within the game partition).
    bool read(long long offset, void* out, int length)
    {
        unsigned char* dst = static_cast<unsigned char*>(out);
        while (length > 0) {
            if (offset + length > m_flushed) return false;
            const int part = static_cast<int>(offset / kPartSize);
            if (m_read[part] == INVALID_HANDLE_VALUE) {
                char path[128];
                partPath(part, path, sizeof(path));
                m_read[part] = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                                           0, NULL);
                if (m_read[part] == INVALID_HANDLE_VALUE) return false;
            }
            const long long inPart = offset % kPartSize;
            LONG high = 0;
            if (SetFilePointer(m_read[part], static_cast<LONG>(inPart & 0xFFFFFFFF), &high, FILE_BEGIN) ==
                    INVALID_SET_FILE_POINTER &&
                GetLastError() != NO_ERROR)
                return false;
            const long long room = kPartSize - inPart;
            const DWORD n = static_cast<DWORD>(length < room ? length : room);
            DWORD got = 0;
            if (!ReadFile(m_read[part], dst, n, &got, NULL) || got != n) return false;
            offset += n;
            dst += n;
            length -= n;
        }
        return true;
    }

    void close()
    {
        stopWriter();
        for (int i = 0; i < kMaxParts; ++i) {
            if (m_write[i] != INVALID_HANDLE_VALUE) CloseHandle(m_write[i]);
            if (m_read[i] != INVALID_HANDLE_VALUE) CloseHandle(m_read[i]);
            m_write[i] = m_read[i] = INVALID_HANDLE_VALUE;
        }
    }

    void removeAll()
    {
        close();
        removeFiles();
        RemoveDirectoryA(m_folder);
    }

private:
    static const int kBuffer = 512 * 1024;
    static const int kMaxQueued = 12;   // at most 6 MB waiting for the disk

    struct Pending
    {
        unsigned char* data;
        int length;
    };

    void partPath(int part, char* out, int size) const
    {
        _snprintf(out, size, "%s\\part%d.bin", m_folder, part);
        out[size - 1] = 0;
    }

    void removeFiles()
    {
        for (int i = 0; i < kMaxParts; ++i) {
            char path[128];
            partPath(i, path, sizeof(path));
            DeleteFileA(path);
        }
    }

    // Hands the full buffer to the writer thread (started the first time).
    bool queueBuffer()
    {
        if (!m_writer) {
            m_stop = 0;
            m_wake = CreateEvent(NULL, FALSE, FALSE, NULL);
            m_writer = CreateThread(NULL, 64 * 1024, writerThread, this, 0, NULL);
            if (!m_writer) return writeNow(m_buffer, m_fill);   // no thread: write here
        }
        // If the disk falls far behind, wait (do not fill memory).
        for (;;) {
            {
                Guard guard(m_lock);
                if (static_cast<int>(m_queue.size()) < kMaxQueued) {
                    m_queue.push_back(Pending{m_buffer, m_fill});
                    break;
                }
            }
            if (m_failed) return false;
            Sleep(2);
        }
        m_buffer = nullptr;
        m_fill = 0;
        SetEvent(m_wake);
        return !m_failed;
    }

    static DWORD WINAPI writerThread(void* param)
    {
        Parts& p = *static_cast<Parts*>(param);
        for (;;) {
            Pending next = {nullptr, 0};
            {
                Guard guard(p.m_lock);
                if (!p.m_queue.empty()) {
                    next = p.m_queue.front();
                    p.m_queue.erase(p.m_queue.begin());
                    p.m_writing = true;
                }
            }
            if (!next.data) {
                if (p.m_stop) return 0;
                WaitForSingleObject(p.m_wake, 50);
                continue;
            }
            if (!p.m_failed && !p.writeNow(next.data, next.length)) p.m_failed = true;
            free(next.data);
            Guard guard(p.m_lock);
            p.m_writing = false;
        }
    }

    bool writeNow(const unsigned char* data, int length)
    {
        while (length > 0) {
            const int part = static_cast<int>(m_flushed / kPartSize);
            if (part >= kMaxParts) return false;
            if (m_write[part] == INVALID_HANDLE_VALUE) {
                char path[128];
                partPath(part, path, sizeof(path));
                m_write[part] = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, 0, NULL);
                if (m_write[part] == INVALID_HANDLE_VALUE) return false;
            }
            const long long room = kPartSize - m_flushed % kPartSize;
            const DWORD n = static_cast<DWORD>(length < room ? length : room);
            DWORD done = 0;
            if (!WriteFile(m_write[part], data, n, &done, NULL) || done != n) return false;
            m_flushed += n;
            data += n;
            length -= n;
            if (m_flushed % kPartSize == 0) {   // part full
                CloseHandle(m_write[part]);
                m_write[part] = INVALID_HANDLE_VALUE;
            }
        }
        return true;
    }

    void stopWriter()
    {
        if (!m_writer) return;
        m_stop = 1;
        SetEvent(m_wake);
        WaitForSingleObject(m_writer, INFINITE);
        CloseHandle(m_writer);
        CloseHandle(m_wake);
        m_writer = NULL;
        m_wake = NULL;
        for (const Pending& p : m_queue) free(p.data);   // not written (cancel)
        m_queue.clear();
    }

    char m_folder[96];
    HANDLE m_write[kMaxParts];
    HANDLE m_read[kMaxParts];
    unsigned char* m_buffer = nullptr;
    int m_fill = 0;
    long long m_accepted = 0;
    volatile long long m_flushed = 0;   // changed only by the writer
    Lock m_lock;
    std::vector<Pending> m_queue;
    bool m_writing = false;
    HANDLE m_writer = NULL;
    HANDLE m_wake = NULL;
    volatile LONG m_stop = 0;
    volatile bool m_failed = false;
};

// XDVDFS: the Xbox disc file system.
struct FileEntry
{
    std::string path;   // relative: "media\\sound.xwb"
    unsigned sector;
    unsigned size;
    bool directory;
};

enum class Parse { Ok, NeedMore, Bad };

unsigned u32(const unsigned char* p)
{
    return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<unsigned>(p[3]) << 24);
}

unsigned u16(const unsigned char* p)
{
    return p[0] | (p[1] << 8);
}

struct TreeReader
{
    Parts& parts;
    std::vector<FileEntry>& files;
    long long end = 0;      // end of the last useful data
    int visited = 0;

    Parse directory(unsigned sector, unsigned size, const std::string& prefix, int depth)
    {
        if (size == 0) return Parse::Ok;
        if (depth > 32 || size > 4 * 1024 * 1024) return Parse::Bad;
        const long long offset = static_cast<long long>(sector) * kSector;
        if (offset + size > parts.flushed()) return Parse::NeedMore;
        std::vector<unsigned char> table(size);
        if (!parts.read(offset, table.data(), static_cast<int>(size))) return Parse::NeedMore;
        if (offset + size > end) end = offset + size;
        return node(table, 0, prefix, depth);
    }

    // Binary tree: left, the node, right (offsets in units of 4 bytes).
    Parse node(const std::vector<unsigned char>& table, unsigned at, const std::string& prefix, int depth)
    {
        if (++visited > 200000 || at + 14 > table.size()) return Parse::Bad;
        const unsigned char* e = table.data() + at;
        const unsigned left = u16(e), right = u16(e + 2);
        if (left == 0xFFFF) return Parse::Ok;   // padding: empty directory
        const unsigned sector = u32(e + 4), size = u32(e + 8);
        const unsigned char attributes = e[12], nameLength = e[13];
        if (at + 14 + nameLength > table.size() || nameLength == 0) return Parse::Bad;
        if (left) {
            const Parse r = node(table, left * 4, prefix, depth);
            if (r != Parse::Ok) return r;
        }
        FileEntry f;
        f.path = prefix + std::string(reinterpret_cast<const char*>(e + 14), nameLength);
        f.sector = sector;
        f.size = size;
        f.directory = (attributes & 0x10) != 0;
        files.push_back(f);
        if (f.directory) {
            const Parse r = directory(sector, size, f.path + "\\", depth + 1);
            if (r != Parse::Ok) return r;
        } else {
            const long long fileEnd = static_cast<long long>(sector) * kSector + size;
            if (fileEnd > end) end = fileEnd;
        }
        if (right) return node(table, right * 4, prefix, depth);
        return Parse::Ok;
    }
};

Parse readTree(Parts& parts, std::vector<FileEntry>& files, long long* end)
{
    files.clear();
    unsigned char header[kSector];
    if (parts.flushed() < kHeaderOffset + kSector || !parts.read(kHeaderOffset, header, kSector)) return Parse::NeedMore;
    if (memcmp(header, kMagic, kMagicLength) != 0 || memcmp(header + kSector - kMagicLength, kMagic, kMagicLength) != 0)
        return Parse::Bad;
    TreeReader reader{parts, files};
    const Parse r = reader.directory(u32(header + 20), u32(header + 24), "", 0);
    *end = reader.end;
    return r;
}

// The ZIP is downloaded (not the ISO inside it: archive.org extracts that very
// slowly and does not allow resuming it) and inflated here with zlib. The ZIP
// supports Range, so after a dropped connection the download continues at the
// exact byte and zlib carries on: its state is in memory.
struct Download
{
    Parts* parts;
    // ZIP
    long long dataStart = 0;         // start of the compressed ISO data
    long long consumed = 0;          // compressed bytes already used
    long long isoSize = -1;          // ISO size (if the ZIP states it)
    bool stored = false;             // ZIP without compression
    z_stream zs;
    unsigned char* out = nullptr;
    bool streamEnd = false;
    std::string dataUrl;             // final ZIP URL (after redirects)
    const volatile LONG* fetchedKB = nullptr;   // KB fetched by the connections (speed)
    // ISO
    long long position = 0;          // within the whole ISO
    long long gameOffset = -1;       // start of the game partition (-1: not known yet)
    std::vector<unsigned char> head; // the start, until gameOffset is known
    long long needed = -1;           // partition bytes needed (after reading the tree)
    long long nextParse = 0;
    bool enough = false;
    char error[160] = "";
    std::vector<FileEntry> files;
    // Notices
    DWORD speedTick = 0;
    long long speedBytes = 0;
    float speed = 0;
    DWORD reportTick = 0;
    // Where the time goes (ms), for the stats line.
    DWORD startTick = 0;
    DWORD inflateMs = 0;
    DWORD writeMs = 0;
    DWORD waitMs = 0;          // the inflater waiting for network segments
    DWORD logTick = 0;
    // Resume
    unsigned char ring[32768];         // last 32 KB of ISO (the zlib window)
    long long lastCheckpoint = 0;
    bool networkFailure = false;       // the network failed: the download can be resumed
    bool paused = false;               // stopped on request; the data is kept
};

const int kInflateChunk = 256 * 1024;

// Every 128 MB of ISO a checkpoint is stored in T:\cxs_resume_<entry>.bin, at a
// deflate block boundary (as in the zlib zran example): the ZIP position, the
// spare bits of the last byte, the ISO position, the data on disk and the last
// 32 KB of ISO (the zlib dictionary). That allows inflating to continue from
// there even after the console was switched off.

const unsigned kResumeMagic = 0x32535843;   // "CXS2"
const long long kCheckpointEvery = 128LL * 1024 * 1024;
const int kWindow = 32768;

// What is left once the checkpoint was written.
enum class Stage : int { Downloading = 0, CopyingFiles = 1, WritingImage = 2 };

struct ResumeState
{
    unsigned magic;
    char file[256];
    char title[96];
    char region[64];
    char collection[64];
    long long zipSize;
    char drive;
    char folder[96];
    long long dataStart;
    long long consumed;          // compressed bytes used (from dataStart)
    int bits;                    // unused bits of the last byte read (inflatePrime)
    long long position;          // ISO bytes produced
    long long gameOffset;
    long long written;           // partition bytes in the parts
    Stage stage;
    unsigned char window[kWindow];
};

struct Path
{
    char text[64];
};

Path resumePath(DownloadQueue::EntryId id)
{
    Path p;
    _snprintf(p.text, sizeof(p.text), "T:\\cxs_resume_%u.bin", id.value);
    return p;
}

// Part files of one queue entry: several unfinished downloads can be kept.
Path tempFolder(char drive, DownloadQueue::EntryId id)
{
    Path p;
    _snprintf(p.text, sizeof(p.text), "%c:\\Games\\_cxs_tmp\\%u", drive, id.value);
    return p;
}

bool loadResume(DownloadQueue::EntryId id, ResumeState& out)
{
    std::vector<unsigned char> bytes;
    if (!Files::readAll(resumePath(id).text, bytes) || bytes.size() != sizeof(ResumeState)) return false;
    memcpy(&out, bytes.data(), sizeof(ResumeState));
    return out.magic == kResumeMagic &&
           (out.stage == Stage::Downloading || out.stage == Stage::CopyingFiles || out.stage == Stage::WritingImage);
}

void deleteResume()
{
    DeleteFileA(resumePath(s_id).text);
}

char s_folder[96];   // final folder of the running install

bool feed(Download& d, const unsigned char* data, int length)
{
    // The part inside the game partition goes to the parts.
    const long long end = d.position + length;
    if (end > d.gameOffset) {
        const long long skip = d.gameOffset > d.position ? d.gameOffset - d.position : 0;
        const DWORD t = GetTickCount();
        const bool written = d.parts->write(data + skip, static_cast<int>(length - skip));
        d.writeMs += GetTickCount() - t;
        if (!written) {
            _snprintf(d.error, sizeof(d.error), tr(Msg::DiskWriteFailed));
            return false;
        }
    }
    d.position = end;
    return true;
}

// ISO bytes already inflated. False to stop (error or enough data).
bool iso(Download& d, const unsigned char* data, int length)
{
    // Until the header arrives it is unknown whether this is redump (with a video partition) or an XISO.
    if (d.gameOffset < 0) {
        d.head.insert(d.head.end(), data, data + length);
        if (d.head.size() < kHeaderOffset + kMagicLength) return true;
        d.gameOffset = memcmp(d.head.data() + kHeaderOffset, kMagic, kMagicLength) == 0 ? 0 : kRedumpGameOffset;
        std::vector<unsigned char> head;
        head.swap(d.head);
        if (!feed(d, head.data(), static_cast<int>(head.size()))) return false;
    } else if (!feed(d, data, length)) {
        return false;
    }

    const long long written = d.parts->written();
    // Every 64 MB a read of the file tree is attempted: once it succeeds, the stop point is known.
    if (d.needed < 0 && written >= d.nextParse && written > kHeaderOffset + kSector) {
        d.nextParse = written + 64LL * 1024 * 1024;
        if (!d.parts->flush()) {
            _snprintf(d.error, sizeof(d.error), tr(Msg::DiskWriteFailed));
            return false;
        }
        long long end = 0;
        const Parse r = readTree(*d.parts, d.files, &end);
        if (r == Parse::Bad) {
            _snprintf(d.error, sizeof(d.error), tr(Msg::IsoNotXbox));
            return false;
        }
        if (r == Parse::Ok) {
            d.needed = end;
            Log::write("install: file tree read: %d entries, partition needed up to %I64d",
                       static_cast<int>(d.files.size()), d.needed);
            // Now the remainder is known: what is left to fetch plus the installed game.
            long long gameBytes = 0;
            for (const FileEntry& f : d.files)
                if (!f.directory) gameBytes += f.size;
            const long long need = (d.needed - written) + gameBytes + 64LL * 1024 * 1024;
            if (freeBytes(s_drive) < need) {
                char gb[24];
                formatGb(need, gb, sizeof(gb));
                _snprintf(d.error, sizeof(d.error), tr(Msg::NotEnoughSpace), s_drive, gb);
                return false;
            }
        }
    }
    if (d.needed > 0 && written >= d.needed) {
        d.enough = true;   // the rest is padding
        return false;
    }
    return true;
}

// Progress in ZIP bytes actually downloaded: the first 387 MB of the ISO
// (the video partition) are not stored, so counting only stored data would look stalled.
void report(Download& d)
{
    const DWORD now = GetTickCount();
    // Speed: what the connections fetch, not what is already inflated.
    const long long fetched = d.fetchedKB ? static_cast<long long>(*d.fetchedKB) * 1024 : d.consumed;
    if (!d.speedTick) {
        d.speedTick = now;
        d.speedBytes = fetched;
    }
    if (now - d.speedTick >= 1000) {
        const float instant = (fetched - d.speedBytes) * 1000.0f / (now - d.speedTick);
        d.speed = d.speed > 0 ? d.speed * 0.7f + instant * 0.3f : instant;
        d.speedTick = now;
        d.speedBytes = fetched;
    }
    if (now - d.logTick >= 10000) {
        // Stats to the log every 10 s: read over FTP on the console.
        d.logTick = now;
        const DWORD elapsed = now - d.startTick > 0 ? now - d.startTick : 1;
        Log::write("stats: network %.2f MB/s, fetched %I64d MB, ZIP used %I64d MB, ISO %I64d MB, saved %I64d MB "
                   "(on disk %I64d MB); zlib %lu%%, disk %lu%%, waiting for network %lu%%",
                   d.speed / 1048576.0, fetched >> 20, d.consumed >> 20, d.position >> 20, d.parts->written() >> 20,
                   d.parts->flushed() >> 20, d.inflateMs * 100 / elapsed, d.writeMs * 100 / elapsed,
                   d.waitMs * 100 / elapsed);
    }
    if (now - d.reportTick < 250) return;
    d.reportTick = now;
    // Total: the whole ZIP or, once the stop point is known, an estimate from
    // the compressed/ISO ratio so far.
    long long total = s_game.size > 0 ? s_game.size - d.dataStart : -1;
    if (d.needed > 0 && d.position > 0) {
        const double ratio = double(d.consumed) / double(d.position);
        const long long estimate = static_cast<long long>(ratio * double(d.gameOffset + d.needed));
        if (estimate > d.consumed && (total < 0 || estimate < total)) total = estimate;
    }
    setCounters(d.consumed, total, d.speed);

    {
        // Stats: how much time goes to zlib and the disk (the rest is network and TLS).
        const DWORD elapsed = now - d.startTick > 0 ? now - d.startTick : 1;
        Guard guard(s_lock);
        _snprintf(s_progress.detail, sizeof(s_progress.detail), tr(Msg::WaitBreakdown),
                  d.inflateMs * 100 / elapsed, d.writeMs * 100 / elapsed, d.waitMs * 100 / elapsed);
    }
    char text[160], iso[24];
    formatGb(d.position, iso, sizeof(iso));
    if (d.gameOffset < 0 || d.position < d.gameOffset)
        _snprintf(text, sizeof(text), tr(Msg::SkippingVideoPartition), iso);
    else if (d.needed < 0)
        _snprintf(text, sizeof(text), tr(Msg::DownloadingFindingFileList), iso);
    else
        _snprintf(text, sizeof(text), tr(Msg::DownloadingGame), iso);
    text[sizeof(text) - 1] = 0;
    Guard guard(s_lock);
    if (s_progress.phase == Installer::Phase::Downloading)
        _snprintf(s_progress.text, sizeof(s_progress.text), "%s", text);
}

// Receives compressed ZIP bytes in order: inflates them and passes them to iso().
// False to stop (error, enough data or end of ZIP).
// Stores the output in the 32 KB ring buffer (before iso() advances position).
void remember(Download& d, const unsigned char* data, int length)
{
    if (length >= kWindow) {
        const long long p = d.position + length - kWindow;
        for (int i = 0; i < kWindow; ++i) d.ring[(p + i) % kWindow] = data[length - kWindow + i];
        return;
    }
    const int at = static_cast<int>(d.position % kWindow);
    const int first = kWindow - at < length ? kWindow - at : length;
    memcpy(d.ring + at, data, first);
    memcpy(d.ring, data + first, length - first);
}

// Checkpoint: everything produced is on disk and the zlib state is in T:\.
void checkpoint(Download& d)
{
    d.lastCheckpoint = d.position;
    if (d.gameOffset < 0 || d.position < d.gameOffset + kWindow) return;
    if (!d.parts->sync()) return;
    ResumeState* st = new ResumeState;
    memset(st, 0, sizeof(*st));
    st->magic = kResumeMagic;
    _snprintf(st->file, sizeof(st->file) - 1, "%s", s_game.file.c_str());
    _snprintf(st->title, sizeof(st->title) - 1, "%s", s_game.title.c_str());
    _snprintf(st->region, sizeof(st->region) - 1, "%s", s_game.region.c_str());
    _snprintf(st->collection, sizeof(st->collection) - 1, "%s", s_game.collection.c_str());
    st->zipSize = s_game.size;
    st->drive = s_drive;
    _snprintf(st->folder, sizeof(st->folder) - 1, "%s", s_folder);
    st->dataStart = d.dataStart;
    st->consumed = d.consumed;
    st->bits = d.zs.data_type & 7;
    st->position = d.position;
    st->gameOffset = d.gameOffset;
    st->written = d.parts->flushed();
    for (int i = 0; i < kWindow; ++i) st->window[i] = d.ring[(d.position - kWindow + i) % kWindow];
    if (Files::writeDurable(resumePath(s_id).text, st, sizeof(*st)))
        Log::write("install: checkpoint: ZIP %I64d, ISO %I64d MB, saved %I64d MB", d.consumed,
                   d.position >> 20, st->written >> 20);
    delete st;
}

bool consume(Download& d, const unsigned char* data, int length)
{
    if (s_cancel) return false;
    if (d.stored) {
        if (s_pause) {
            d.paused = true;   // a stored ZIP has no checkpoints: it starts over when resumed
            return false;
        }
        d.consumed += length;
        const bool go = iso(d, data, length);
        report(d);
        return go;
    }
    d.zs.next_in = const_cast<unsigned char*>(data);
    d.zs.avail_in = static_cast<uInt>(length);
    while (d.zs.avail_in > 0 && !d.streamEnd) {
        d.zs.next_out = d.out;
        d.zs.avail_out = kInflateChunk;
        const uInt before = d.zs.avail_in;
        const DWORD t = GetTickCount();
        // Z_BLOCK: stops at each block boundary, where checkpoints can be taken.
        const int ret = inflate(&d.zs, Z_BLOCK);
        d.inflateMs += GetTickCount() - t;
        d.consumed += before - d.zs.avail_in;
        const int produced = kInflateChunk - static_cast<int>(d.zs.avail_out);
        if (produced > 0) {
            remember(d, d.out, produced);
            if (!iso(d, d.out, produced)) return false;
        }
        const bool boundary = (d.zs.data_type & 128) && !(d.zs.data_type & 64);
        if (boundary && s_pause) {
            checkpoint(d);
            d.paused = true;
            return false;
        }
        if (boundary && d.position - d.lastCheckpoint >= kCheckpointEvery) checkpoint(d);
        if (ret == Z_STREAM_END) {
            d.streamEnd = true;
        } else if (ret != Z_OK && ret != Z_BUF_ERROR) {
            _snprintf(d.error, sizeof(d.error), tr(Msg::ZipDamaged), ret);
            return false;
        } else if (before == d.zs.avail_in && produced == 0) {
            break;   // zlib makes no progress with this: wait for more data
        }
    }
    report(d);
    return !d.streamEnd;
}

// Reads the local ZIP header: where the data starts, how it is stored and the ISO size.
// Also stores the final URL (after redirects), which the segment requests use.
bool readZipHeader(const std::string& url, Download& d, char* error, int errorSize)
{
    std::string headers = Session::cookieHeader();
    headers += "Range: bytes=0-65535\r\n";
    unsigned char* data = nullptr;
    int length = 0;
    Http::Response response;
    if (!Http::getToMemory(url.c_str(), headers.c_str(), 128 * 1024, &data, &length, &response, error, errorSize)) {
        if (response.status == 403 || response.status == 401)
            _snprintf(error, errorSize, tr(Msg::ArchiveDenied));
        return false;
    }
    d.dataUrl = response.finalUrl;
    bool ok = false;
    Log::write("install: ZIP header: %d bytes, HTTP %d, %s", length, response.status, response.finalUrl);
    if (length >= 30 && u32(data) == 0x04034B50) {
        const unsigned flags = u16(data + 6), method = u16(data + 8);
        const unsigned nameLength = u16(data + 26), extraLength = u16(data + 28);
        d.dataStart = 30 + nameLength + extraLength;
        d.stored = method == 0;
        ok = method == 0 || method == 8;
        if (!ok) _snprintf(error, errorSize, tr(Msg::ZipUnknownMethod), method);
        // ISO size: in the header or, if it does not fit in 32 bits, in the ZIP64 extra field.
        const unsigned size32 = u32(data + 22);
        if (!(flags & 8) && size32 != 0xFFFFFFFF) d.isoSize = size32;
        const unsigned char* extra = data + 30 + nameLength;
        for (unsigned at = 0; at + 4 <= extraLength && 30 + nameLength + at + 4 <= static_cast<unsigned>(length);) {
            const unsigned id = u16(extra + at), size = u16(extra + at + 2);
            if (id == 1 && size >= 8 && size32 == 0xFFFFFFFF)
                d.isoSize = static_cast<long long>(u32(extra + at + 4)) | (static_cast<long long>(u32(extra + at + 8)) << 32);
            at += 4 + size;
        }
    } else {
        _snprintf(error, errorSize, tr(Msg::NotAZip));
    }
    free(data);
    Log::write("install: data offset %I64d, %s, ISO of %I64d bytes", d.dataStart, d.stored ? "stored" : "deflate",
               d.isoSize);
    return ok;
}

// The Xbox TCP stack does not scale the window: at most 64 KB in flight per
// connection. At ~0.2 s round trip to archive.org that is ~0.3 MB/s (measured
// on the console). Several connections request consecutive ZIP segments at once
// and the installer thread inflates them in order.

const int kSegment = 1024 * 1024;   // size of each request
// Measured on the console: each connection gives ~0.25 MB/s (64 KB window) and the
// inflater spent 85-90 % of its time waiting for the network with 8. 16 doubles
// the share; the disk (3 %) and zlib (<20 %) have room to spare.
const int kWorkers = 16;            // concurrent connections
const int kMaxAhead = 32;           // at most this many segments ahead (limited by free memory)

struct Fetcher
{
    std::vector<std::string> proxies;   // from the settings, best first (empty = all direct)
    std::string url;          // final ZIP URL
    std::string headers;      // the cookie
    long long base = 0;       // start of the compressed data
    long long end = 0;        // end of the ZIP
    Lock lock;
    SegmentSchedule* schedule = nullptr;
    unsigned char* data[kMaxAhead] = {};
    int length[kMaxAhead] = {};
    volatile LONG ready[kMaxAhead] = {};
    volatile LONG stop = 0;
    volatile LONG running = 0;
    volatile LONG fetchedKB = 0;
    char error[200] = "";
};

struct WorkerStart
{
    Fetcher* fetcher;
    int index;
};

DWORD WINAPI fetchWorker(void* param)
{
    WorkerStart* startInfo = static_cast<WorkerStart*>(param);
    Fetcher& f = *startInfo->fetcher;
    const int index = startInfo->index;
    delete startInfo;
    Http::RangeClient client;
    // With proxies: even connections use them (spread over the list), odd ones
    // go direct. The routes add up, and if the proxies fail only half is lost.
    const int proxyCount = static_cast<int>(f.proxies.size());
    int proxy = -1;   // index in the list, or -1 = direct
    if (proxyCount > 0 && index % 2 == 0) {
        proxy = (index / 2) % proxyCount;
        client.setProxy(f.proxies[proxy].c_str());
    }
    while (!f.stop && !s_cancel) {
        std::optional<SegmentSchedule::Work> next;
        {
            Guard guard(f.lock);
            if (f.schedule->finished()) break;
            next = f.schedule->next(SegmentSchedule::Tick{GetTickCount()});
        }
        if (!next) {
            Sleep(20);   // far ahead: wait for the inflater
            continue;
        }
        const long long segment = next->segment.index;
        if (next->repeat) Log::write("install: segment %I64d is overdue; connection %d fetches it again", segment, index);
        const long long start = f.base + segment * kSegment;
        const int length = static_cast<int>(f.end - start < kSegment ? f.end - start : kSegment);
        unsigned char* buffer = static_cast<unsigned char*>(malloc(length));
        char error[160];
        _snprintf(error, sizeof(error), "%s", tr(Msg::OutOfMemory));
        const SegmentSchedule::Segment wantedSegment{segment};
        const auto stillWanted = [&f, wantedSegment]() {
            Guard guard(f.lock);
            return f.schedule->wanted(wantedSegment);
        };
        bool fetched = false;
        // Proxy failures do not use up the 10 attempts: with several dead proxies
        // the connection must get to go direct before giving up.
        for (int attempt = 0; buffer && !f.stop && !s_cancel && stillWanted();) {
            fetched = client.fetch(f.url.c_str(), f.headers.c_str(), start, length, buffer, error, sizeof(error));
            if (fetched) break;
            if (proxy >= 0) {
                // The proxy failed: this connection continues direct (no other proxy is tried).
                Log::write("install: segment %I64d through proxy %s: %s; connection %d continues without proxy", segment,
                           f.proxies[proxy].c_str(), error, index);
                proxy = -1;
                client.setProxy("");
                continue;
            }
            ++attempt;
            Log::write("install: segment %I64d, attempt %d: %s", segment, attempt, error);
            if (attempt == 10) break;
            for (int i = 0; i < attempt * 10 && !f.stop && !s_cancel; ++i) Sleep(100);
        }
        if (f.stop || s_cancel) {
            free(buffer);
            break;
        }
        if (!fetched) {
            // Out of memory, out of attempts, or another copy arrived first.
            free(buffer);
            Guard guard(f.lock);
            if (!f.schedule->fail(wantedSegment)) continue;   // another copy is in flight or arrived
            _snprintf(f.error, sizeof(f.error), tr(Msg::ArchiveConnectionLost), error);
            f.stop = 1;
            break;
        }
        {
            Guard guard(f.lock);
            if (!f.schedule->deliver(wantedSegment, SegmentSchedule::Tick{GetTickCount()})) {
                free(buffer);   // the other copy arrived first
                continue;
            }
            const int slot = static_cast<int>(segment % kMaxAhead);
            f.data[slot] = buffer;
            f.length[slot] = length;
            InterlockedExchangeAdd(&f.fetchedKB, length / 1024);
            InterlockedExchange(&f.ready[slot], 1);
        }
    }
    InterlockedDecrement(&f.running);
    return 0;
}

// Downloads and inflates the game. False on failure or cancel.
bool download(const std::string& url, Download& d, const ResumeState* resume)
{
    char error[160] = "";
    setPhase(Installer::Phase::Downloading, tr(Msg::ConnectingToArchive));
    if (!readZipHeader(url, d, error, sizeof(error))) {
        d.networkFailure = true;
        fail(error);
        return false;
    }
    memset(&d.zs, 0, sizeof(d.zs));
    if (!d.stored && inflateInit2(&d.zs, -MAX_WBITS) != Z_OK) {
        fail(tr(Msg::ZlibStartFailed));
        return false;
    }
    if (resume) {
        if (d.stored || resume->dataStart != d.dataStart) {
            fail(tr(Msg::ZipChanged));
            return false;
        }
        d.consumed = resume->consumed;
        d.position = resume->position;
        d.gameOffset = resume->gameOffset;
        d.lastCheckpoint = d.position;
        for (int i = 0; i < kWindow; ++i) d.ring[(d.position - kWindow + i) % kWindow] = resume->window[i];
        Log::write("install: resuming at ZIP %I64d (bits %d), ISO %I64d MB, saved %I64d MB", d.consumed, resume->bits,
                   d.position >> 20, resume->written >> 20);
    }
    d.out = static_cast<unsigned char*>(malloc(kInflateChunk));
    d.startTick = GetTickCount();

    Fetcher* f = new Fetcher;
    f->url = d.dataUrl;
    f->headers = Session::cookieHeader();
    // Resuming with spare bits also requests the previous byte (for inflatePrime).
    const int primeBits = resume ? resume->bits : 0;
    f->base = d.dataStart + d.consumed - (primeBits ? 1 : 0);
    f->end = s_game.size > 0 ? s_game.size : d.dataStart + 16LL * 1024 * 1024 * 1024;
    d.fetchedKB = &f->fetchedKB;
    // Segments ahead: as many as fit while leaving 12 MB free (64 MB total on the Xbox).
    MEMORYSTATUS memory;
    GlobalMemoryStatus(&memory);
    const int freeMB = static_cast<int>(memory.dwAvailPhys >> 20);
    int ahead = freeMB - 12 - 8;   // 8 MB: disk buffer, zlib and connections
    if (ahead > kMaxAhead) ahead = kMaxAhead;
    if (ahead < kWorkers) ahead = kWorkers;
    f->schedule = new SegmentSchedule((f->end - f->base + kSegment - 1) / kSegment, ahead);
    Log::write("install: %d connections, %d KB segments, %d ahead (%d MB free memory), up to byte %I64d",
               kWorkers, kSegment / 1024, ahead, freeMB, f->end);
    // Proxies are chosen in the Network view (A searches, Y turns on); here they are only used.
    if (Settings::proxyOn())
        for (int i = 0; i < Settings::proxyCount(); ++i) f->proxies.push_back(Settings::proxyAt(i));
    {
        Guard guard(s_lock);
        if (f->proxies.empty()) _snprintf(s_progress.route, sizeof(s_progress.route), tr(Msg::ProxyDirect));
        else _snprintf(s_progress.route, sizeof(s_progress.route), tr(Msg::RouteProxies),
                       static_cast<int>(f->proxies.size()), f->proxies[0].c_str());
    }
    for (int i = 0; i < kWorkers; ++i) {
        InterlockedIncrement(&f->running);
        WorkerStart* startInfo = new WorkerStart{f, i};
        HANDLE h = CreateThread(NULL, 128 * 1024, fetchWorker, startInfo, 0, NULL);
        if (h) {
            CloseHandle(h);
        } else {
            delete startInfo;
            InterlockedDecrement(&f->running);
        }
    }
    setPhase(Installer::Phase::Downloading, tr(Msg::Downloading));

    bool ok = false;
    // After a pause request more data is still taken for a while, so inflating reaches a
    // block boundary and checkpoints there; past that it continues from the last checkpoint.
    const DWORD kPauseGraceMs = 10000;
    std::optional<DWORD> pauseSeen;
    const auto pauseDue = [&pauseSeen, kPauseGraceMs, &d]() {
        if (!s_pause) return false;
        if (d.stored) return true;   // no checkpoints: nothing to wait for
        if (!pauseSeen) pauseSeen = GetTickCount();
        return GetTickCount() - *pauseSeen >= kPauseGraceMs;
    };
    for (long long segment = 0;; ++segment) {
        if (f->base + segment * kSegment >= f->end) {
            ok = true;   // whole ZIP (without Z_STREAM_END the tree decides whether it is enough)
            break;
        }
        const int slot = static_cast<int>(segment % kMaxAhead);
        const DWORD waitStart = GetTickCount();
        while (!f->ready[slot] && !f->stop && !s_cancel && !pauseDue()) {
            Sleep(5);
            report(d);
        }
        d.waitMs += GetTickCount() - waitStart;
        if (!s_cancel && !f->ready[slot] && s_pause) d.paused = true;   // continues from the last checkpoint
        if (s_cancel || !f->ready[slot]) break;   // cancelled, paused, or the workers failed
        unsigned char* buffer = f->data[slot];
        const int length = f->length[slot];
        f->data[slot] = nullptr;
        InterlockedExchange(&f->ready[slot], 0);
        int skip = 0;
        if (segment == 0 && resume) {
            // Restore the zlib state: spare bits and dictionary (last 32 KB).
            if (primeBits) {
                inflatePrime(&d.zs, primeBits, buffer[0] >> (8 - primeBits));
                skip = 1;
            }
            inflateSetDictionary(&d.zs, resume->window, kWindow);
        }
        const bool go = consume(d, buffer + skip, length - skip);
        free(buffer);
        {
            Guard guard(f->lock);
            f->schedule->consumed(SegmentSchedule::Segment{segment});
        }
        if (!go) {
            ok = d.enough || d.streamEnd;
            break;
        }
    }

    // Stop the workers (at most the time of their current request).
    InterlockedExchange(&f->stop, 1);
    if (!ok && !s_cancel && !d.paused && !d.error[0] && f->error[0]) {
        _snprintf(d.error, sizeof(d.error), "%s", f->error);
        d.networkFailure = true;
    }
    if (!ok && !s_cancel && !d.paused && !d.error[0]) d.networkFailure = true;   // interrupted without a specific cause
    if (!d.paused)
        setPhase(Installer::Phase::Downloading, ok ? tr(Msg::FinishingDownload) : tr(Msg::ClosingConnections));
    while (f->running) Sleep(20);
    for (int i = 0; i < kMaxAhead; ++i) free(f->data[i]);
    d.fetchedKB = nullptr;
    delete f->schedule;
    delete f;
    Log::write("install: download finished: ZIP %I64d, ISO %I64d, saved %I64d%s%s", d.consumed, d.position,
               d.parts->written(), d.enough ? ", enough" : "", d.streamEnd ? ", end of ZIP" : "");

    if (!d.stored) inflateEnd(&d.zs);
    free(d.out);
    d.out = nullptr;
    if (!ok && !s_cancel && !d.paused) fail(d.error[0] ? d.error : tr(Msg::DownloadInterrupted));
    return ok;
}

// Valid FATX name: at most 42 characters and no unusual symbols.
std::string folderName(const std::string& title, size_t maxLength = 40)
{
    std::string out;
    for (unsigned char c : title) {
        if (c >= 0x80) continue;   // FATX does not allow accented letters
        if (isalnum(c) || c == ' ' || strchr("!#$%&'()-.@[]^_`{}~", c)) out += static_cast<char>(c);
    }
    while (!out.empty() && (out.back() == ' ' || out.back() == '.')) out.pop_back();
    if (out.size() > maxLength) out.resize(maxLength);
    while (!out.empty() && (out.back() == ' ' || out.back() == '.')) out.pop_back();
    return out.empty() ? "Game" : out;
}

// Size of a file, or -1 if it does not exist.
long long fileSize(const char* path)
{
    HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return -1;
    const DWORD size = GetFileSize(h, NULL);
    CloseHandle(h);
    return size;
}

// Deletes what was copied of a game (tree files and folders, innermost first) and
// its folder. Used only for folders the store created in this install.
void removeInstalled(const char* folder, const std::vector<FileEntry>& files)
{
    for (const FileEntry& f : files)
        if (!f.directory) DeleteFileA((std::string(folder) + "\\" + f.path).c_str());
    for (size_t i = files.size(); i-- > 0;)
        if (files[i].directory) RemoveDirectoryA((std::string(folder) + "\\" + files[i].path).c_str());
    RemoveDirectoryA(folder);
}

// Image name without ".iso": room is left for ".2.iso" in the 42 characters FATX allows.
std::string imageStem(const std::string& title)
{
    return folderName(title, 42 - 6);
}

std::string imagePart(const char* folder, const std::string& stem, Xiso::PartIndex index, Xiso::PartCount count)
{
    return std::string(folder) + "\\" + Xiso::partName(stem, index, count);
}

// Deletes an image (every part it may have) and its folder.
void removeImage(const char* folder, const std::string& stem)
{
    for (uint32_t i = 0; i < Xiso::kMaxParts.value; ++i)
        DeleteFileA(imagePart(folder, stem, Xiso::PartIndex{i}, Xiso::kMaxParts).c_str());
    DeleteFileA(imagePart(folder, stem, Xiso::PartIndex{0}, Xiso::PartCount{1}).c_str());
    RemoveDirectoryA(folder);
}

Xiso::Reader partsReader(Parts& parts)
{
    return [&parts](long long offset, unsigned char* out, size_t length) {
        return parts.read(offset, out, static_cast<int>(length));
    };
}

// Writes the image from the start: a resumed one is written again.
bool writeImage(Parts& parts, const Xiso::Layout& layout, const char* folder, const std::string& stem)
{
    setPhase(Installer::Phase::Installing, tr(Msg::WritingImage));
    const long long total = static_cast<long long>(Xiso::bytes(layout.total));
    setCounters(0, total, 0);
    const Xiso::PartCount count = Xiso::partCount(layout.total);
    const uint32_t kChunk = 512;   // sectors: 1 MB
    std::vector<unsigned char> buffer(Xiso::bytes(Xiso::SectorCount{kChunk}));
    const Xiso::Reader read = partsReader(parts);
    for (uint32_t part = 0; part < count.value; ++part) {
        const std::string path = imagePart(folder, stem, Xiso::PartIndex{part}, count);
        const char* name = path.c_str() + strlen(folder) + 1;
        HANDLE out = CreateFileA(path.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
        if (out == INVALID_HANDLE_VALUE) {
            char text[160];
            _snprintf(text, sizeof(text), tr(Msg::CannotCreate), name);
            fail(text);
            return false;
        }
        const uint32_t first = part * Xiso::kPartSectors.value;
        const uint32_t end = std::min(layout.total.value - first, Xiso::kPartSectors.value) + first;
        bool ok = true;
        for (uint32_t sector = first; sector < end && ok; sector += kChunk) {
            if (s_cancel || s_pause) {
                ok = false;
                break;
            }
            const Xiso::SectorCount n{std::min(kChunk, end - sector)};
            DWORD written = 0;
            const DWORD length = static_cast<DWORD>(Xiso::bytes(n));
            ok = Xiso::fill(layout, read, Xiso::SectorIndex{sector}, n, buffer.data()) &&
                 WriteFile(out, buffer.data(), length, &written, NULL) && written == length;
            setCounters(static_cast<long long>(Xiso::bytes(Xiso::SectorCount{sector + n.value})), total, 0);
        }
        if (ok) ok = FlushFileBuffers(out) != 0;
        CloseHandle(out);
        if (!ok) {
            if (!s_cancel && !s_pause) {
                char text[160];
                _snprintf(text, sizeof(text), tr(Msg::CopyFailed), name);
                fail(text);
            }
            return false;
        }
    }
    Log::write("install: image of %u sectors in %u part(s)", layout.total.value, count.value);
    return true;
}

bool isRootXbe(const FileEntry& f)
{
    return !f.directory && _stricmp(f.path.c_str(), "default.xbe") == 0;
}

bool extract(Parts& parts, std::vector<FileEntry> files, const char* folder)
{
    // default.xbe last: dashboards list a folder as a game only if it has one,
    // so an unfinished game never looks complete.
    std::stable_partition(files.begin(), files.end(), [](const FileEntry& f) { return !isRootXbe(f); });
    long long total = 0;
    for (const FileEntry& f : files)
        if (!f.directory) total += f.size;
    long long done = 0;
    setPhase(Installer::Phase::Installing, tr(Msg::InstallingFiles));
    setCounters(0, total, 0);

    std::vector<unsigned char> buffer(1024 * 1024);
    int skipped = 0;
    for (const FileEntry& f : files) {
        if (s_cancel || s_pause) return false;
        std::string path = std::string(folder) + "\\" + f.path;
        if (f.directory) {
            CreateDirectoryA(path.c_str(), NULL);
            continue;
        }
        // Resuming an interrupted install: files already complete are not copied again
        // (default.xbe always is, in case it was cut off).
        if (!isRootXbe(f) && fileSize(path.c_str()) == static_cast<long long>(f.size)) {
            done += f.size;
            ++skipped;
            setCounters(done, total, 0);
            continue;
        }
        HANDLE out = CreateFileA(path.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
        if (out == INVALID_HANDLE_VALUE) {
            char text[160];
            _snprintf(text, sizeof(text), tr(Msg::CannotCreate), f.path.c_str());
            fail(text);
            return false;
        }
        long long offset = static_cast<long long>(f.sector) * kSector;
        unsigned left = f.size;
        bool ok = true;
        while (left > 0 && ok) {
            if (s_cancel || s_pause) {
                ok = false;
                break;
            }
            const int n = left < buffer.size() ? static_cast<int>(left) : static_cast<int>(buffer.size());
            DWORD written = 0;
            ok = parts.read(offset, buffer.data(), n) && WriteFile(out, buffer.data(), n, &written, NULL) &&
                 written == static_cast<DWORD>(n);
            offset += n;
            left -= n;
            done += n;
            setCounters(done, total, 0);
        }
        if (ok) ok = FlushFileBuffers(out) != 0;
        CloseHandle(out);
        if (!ok) {
            if (!s_cancel && !s_pause) {
                char text[160];
                _snprintf(text, sizeof(text), tr(Msg::CopyFailed), f.path.c_str());
                fail(text);
            }
            return false;
        }
    }
    if (skipped) Log::write("install: %d files were already copied", skipped);

    // Final check: each file has the size the original disc states.
    setPhase(Installer::Phase::Installing, tr(Msg::CheckingFiles));
    int bad = 0;
    for (const FileEntry& f : files) {
        if (f.directory) continue;
        const std::string path = std::string(folder) + "\\" + f.path;
        if (fileSize(path.c_str()) != static_cast<long long>(f.size)) {
            if (bad < 5) Log::write("install: %s size mismatch (%I64d instead of %u)", f.path.c_str(), fileSize(path.c_str()),
                                    f.size);
            ++bad;
        }
    }
    if (bad) {
        char text[160];
        _snprintf(text, sizeof(text), tr(Msg::FilesBad), bad);
        fail(text);
        return false;
    }
    Log::write("install: %d files checked", static_cast<int>(files.size()));
    return true;
}

ResumeState* s_resume;   // if not null, the running install resumes an unfinished one

void run()
{
    const bool autotest = STORE_AUTOTEST && s_game.collection == "autotest";
    if (!autotest && !Session::loggedIn()) {
        fail(tr(Msg::InstallNotSignedIn));
        return;
    }

    char games[16];
    _snprintf(games, sizeof(games), "%c:\\Games", s_drive);
    Files::makeDirectories(games);
    const Path temp = tempFolder(s_drive, s_id);
    // The final folder is chosen when copying starts: paused entries with the same
    // title must not share one.
    _snprintf(s_folder, sizeof(s_folder), "%s", s_resume && s_resume->stage != Stage::Downloading ? s_resume->folder : "");

    Parts parts(temp.text);
    if (s_resume ? !parts.openExisting(s_resume->written) : !parts.create()) {
        deleteResume();
        parts.removeAll();
        fail(s_resume ? tr(Msg::ResumeDataMissing)
                      : tr(Msg::TempFolderFailed));
        return;
    }

    Download d;
    d.parts = &parts;
    const std::string url = autotest ? "http://10.0.2.2:8000/" + Catalog::urlEncode(s_game.file)
                                     : Catalog::downloadUrl(s_game);
    const bool alreadyDownloaded = s_resume && s_resume->stage != Stage::Downloading;
    if (alreadyDownloaded) Log::write("install: already downloaded; continuing the file copy");
    const bool ok = alreadyDownloaded || download(url, d, s_resume);
    if (s_cancel) {
        Log::write("install: cancelled during download; deleting part files");
        parts.removeAll();
        deleteResume();
        setPhase(Installer::Phase::Cancelled, tr(Msg::Cancelled));
        Log::write("install: cancelled, cleaned up");
        return;
    }
    if (d.paused) {
        // Without a checkpoint nothing can be continued: it starts over when resumed.
        if (Files::exists(resumePath(s_id).text)) parts.close();
        else parts.removeAll();
        setPhase(Installer::Phase::Paused, tr(Msg::Paused));
        Log::write("install: paused");
        return;
    }
    if (!ok) {   // download() already set the reason
        // If the network failed and there is a checkpoint, the download is kept for resuming.
        if (d.networkFailure && Files::exists(resumePath(s_id).text)) {
            parts.close();
            Installer::Progress text = Installer::progress();
            char message[200];
            _snprintf(message, sizeof(message), tr(Msg::DownloadKept), text.text);
            setPhase(Installer::Phase::Failed, message);
            Log::write("install: keeping the download to resume later");
        } else {
            parts.removeAll();
            deleteResume();
        }
        return;
    }
    if (alreadyDownloaded) d.needed = -1;   // the tree is read below, from the parts
    if (!parts.flush()) {
        parts.removeAll();
        deleteResume();
        fail(tr(Msg::DiskWriteFailed));
        return;
    }
    // If the tree could not be read yet (it was at the end), read it now.
    if (d.needed < 0) {
        long long end = 0;
        if (readTree(parts, d.files, &end) != Parse::Ok) {
            parts.removeAll();
            deleteResume();
            fail(tr(Msg::DownloadedIsoNotXbox));
            return;
        }
    }

    // The format is chosen when copying starts; a resumed copy keeps its own.
    Stage stage = alreadyDownloaded ? s_resume->stage
                  : Settings::installFormat() == Settings::InstallFormat::Xiso ? Stage::WritingImage
                                                                              : Stage::CopyingFiles;
    std::optional<Xiso::Layout> layout;
    if (stage == Stage::WritingImage) {
        auto built = Xiso::rebuild(partsReader(parts));
        if (const Xiso::Error* e = std::get_if<Xiso::Error>(&built)) {
            // The file tree was readable, so the game is still installed, as files.
            Log::write("install: no image (%s at sector %u); installing files", Xiso::name(e->kind), e->sector.value);
            if (alreadyDownloaded) removeImage(s_folder, imageStem(s_game.title));
            stage = Stage::CopyingFiles;
        } else {
            layout = std::move(std::get<Xiso::Layout>(built));
            // A resumed image is written again from the start: its old parts must not count as used space.
            if (alreadyDownloaded) removeImage(s_folder, imageStem(s_game.title));
        }
    }

    long long gameBytes = 0;
    for (const FileEntry& f : d.files)
        if (!f.directory) gameBytes += f.size;
    if (layout) gameBytes = static_cast<long long>(Xiso::bytes(layout->total));
    if (freeBytes(s_drive) < gameBytes + 64LL * 1024 * 1024) {
        char gb[24], text[160];
        formatGb(gameBytes, gb, sizeof(gb));
        _snprintf(text, sizeof(text), tr(Msg::NotEnoughSpaceToInstall), s_drive, gb);
        // A finished download is kept: Try again continues once space is freed.
        if (alreadyDownloaded) {
            parts.close();
        } else {
            parts.removeAll();
            deleteResume();
        }
        fail(text);
        return;
    }

    if (!s_folder[0]) {
        // Unused final folder: "F:\Games\Halo 2", or "Halo 2 (2)" if it exists.
        const std::string name = folderName(s_game.title);
        _snprintf(s_folder, sizeof(s_folder), "%s\\%s", games, name.c_str());
        for (int n = 2; Files::exists(s_folder) && n < 100; ++n)
            _snprintf(s_folder, sizeof(s_folder), "%s\\%s (%d)", games, name.substr(0, 36).c_str(), n);
    }
    char folder[96];
    _snprintf(folder, sizeof(folder), "%s", s_folder);
    {
        Guard guard(s_lock);
        _snprintf(s_progress.folder, sizeof(s_progress.folder), "%s", folder);
    }

    // If copying is cut off, the entry continues from here: the parts stay until the end.
    {
        ResumeState* st = new ResumeState;
        memset(st, 0, sizeof(*st));
        st->magic = kResumeMagic;
        _snprintf(st->file, sizeof(st->file) - 1, "%s", s_game.file.c_str());
        _snprintf(st->title, sizeof(st->title) - 1, "%s", s_game.title.c_str());
        _snprintf(st->region, sizeof(st->region) - 1, "%s", s_game.region.c_str());
        _snprintf(st->collection, sizeof(st->collection) - 1, "%s", s_game.collection.c_str());
        st->zipSize = s_game.size;
        st->drive = s_drive;
        _snprintf(st->folder, sizeof(st->folder) - 1, "%s", folder);
        st->written = parts.flushed();
        st->stage = stage;
        parts.sync();
        Files::writeDurable(resumePath(s_id).text, st, sizeof(*st));
        delete st;
    }

    CreateDirectoryA(folder, NULL);
    const std::string stem = imageStem(s_game.title);
    const bool installed = layout ? writeImage(parts, *layout, folder, stem) : extract(parts, d.files, folder);
    if (!installed) {
        if (s_cancel) {
            // Cancelling during the copy: nothing is left half done.
            Log::write("install: cancelled while copying; deleting partial folder %s", folder);
            if (layout) removeImage(folder, stem);
            else removeInstalled(folder, d.files);
            parts.removeAll();
            deleteResume();
            setPhase(Installer::Phase::Cancelled, tr(Msg::CancelledDeleted));
        } else {
            parts.close();   // copy failed or paused: the parts stay for resuming
            if (s_pause) {
                setPhase(Installer::Phase::Paused, tr(Msg::Paused));
                Log::write("install: paused while copying");
            }
        }
        return;
    }
    parts.removeAll();
    deleteResume();
    char text[160];
    _snprintf(text, sizeof(text), tr(Msg::InstalledIn), folder);
    Log::write("install: %s", text);
    setPhase(Installer::Phase::Done, text);
}

DWORD WINAPI worker(void*)
{
    run();
    delete s_resume;
    s_resume = nullptr;
    InterlockedExchange(&s_busy, 0);
    return 0;
}

bool launch(const Catalog::Game& game, char drive)
{
    s_game = game;
    s_drive = drive;
    s_cancel = 0;
    s_pause = 0;
    {
        Guard guard(s_lock);
        s_progress = Installer::Progress();
        s_progress.phase = Installer::Phase::Starting;
        s_progress.art = game.art;
        _snprintf(s_progress.title, sizeof(s_progress.title), "%s", game.title.c_str());
        s_progress.title[sizeof(s_progress.title) - 1] = 0;
        _snprintf(s_progress.text, sizeof(s_progress.text), tr(Msg::ConnectingToArchive));
        s_progress.total = -1;
    }
    HANDLE h = CreateThread(NULL, 256 * 1024, worker, NULL, 0, NULL);
    if (!h) {
        delete s_resume;
        s_resume = nullptr;
        {
            Guard guard(s_lock);
            s_progress = Installer::Progress();   // Idle: the caller reports the failure
        }
        InterlockedExchange(&s_busy, 0);
        return false;
    }
    CloseHandle(h);
    return true;
}

void discardFiles(DownloadQueue::EntryId id, char drive)
{
    Parts parts(tempFolder(drive, id).text);
    ResumeState* st = new ResumeState;
    const bool saved = loadResume(id, *st);
    if (saved && st->stage == Stage::WritingImage) {
        Log::write("install: deleting partly written image in %s", st->folder);
        removeImage(st->folder, imageStem(st->title));
    } else if (saved && st->stage == Stage::CopyingFiles && parts.openExisting(st->written)) {
        // Stopped while copying: the files already copied are deleted too.
        std::vector<FileEntry> files;
        long long end = 0;
        if (readTree(parts, files, &end) == Parse::Ok) {
            Log::write("install: deleting partly installed folder %s", st->folder);
            removeInstalled(st->folder, files);
        }
    }
    delete st;
    parts.removeAll();
    DeleteFileA(resumePath(id).text);
}

bool owned(const std::vector<Installer::Owner>& keep, DownloadQueue::EntryId id, std::optional<char> drive)
{
    for (const Installer::Owner& o : keep)
        if (o.id == id && (!drive || o.drive == *drive)) return true;
    return false;
}

// Entry id from a name made by tempFolder() or resumePath(): decimal digits up to `end`.
std::optional<DownloadQueue::EntryId> entryId(const char* text, const char* end)
{
    if (end <= text || end - text > 10) return std::nullopt;
    unsigned long long value = 0;
    for (const char* c = text; c < end; ++c) {
        if (*c < '0' || *c > '9') return std::nullopt;
        value = value * 10 + static_cast<unsigned>(*c - '0');
    }
    if (value == 0 || value > 0xFFFFFFFFULL) return std::nullopt;
    return DownloadQueue::EntryId{static_cast<uint32_t>(value)};
}
} // namespace

namespace Installer
{
bool start(DownloadQueue::EntryId id, const Catalog::Game& game, char drive)
{
    if (InterlockedCompareExchange(&s_busy, 1, 0) != 0) return false;
    s_id = id;
    ResumeState* st = new ResumeState;
    if (loadResume(id, *st) && game.file == st->file && st->drive == drive) {
        s_resume = st;
        Log::write("install: resuming %s on %c:", game.file.c_str(), drive);
    } else {
        delete st;
        discardFiles(id, drive);   // nothing usable to continue from
        Log::write("install: %s on %c:", game.file.c_str(), drive);
    }
    return launch(game, drive);
}

void pause()
{
    Log::write("install: paused by the user");
    InterlockedExchange(&s_pause, 1);
}

void cancel()
{
    Log::write("install: cancelled by the user");
    InterlockedExchange(&s_cancel, 1);
}

Progress progress()
{
    Guard guard(s_lock);
    return s_progress;
}

void discard(DownloadQueue::EntryId id, char drive)
{
    if (s_busy && s_id == id) return;
    Log::write("install: deleting the saved download of entry %u", id.value);
    discardFiles(id, drive);
}

void cleanupLeftovers(const std::vector<Owner>& keep)
{
    if (s_busy) return;
    for (char drive = 'E'; drive <= 'G'; ++drive) {
        char folder[32], pattern[40];
        _snprintf(folder, sizeof(folder), "%c:\\Games\\_cxs_tmp", drive);
        if (!Files::exists(folder)) continue;
        Parts(folder).removeAll();   // parts of the single download kept by earlier versions
        _snprintf(pattern, sizeof(pattern), "%s\\*", folder);
        WIN32_FIND_DATAA fd;
        HANDLE h = FindFirstFileA(pattern, &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                const auto id = entryId(fd.cFileName, fd.cFileName + strlen(fd.cFileName));
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == '.' ||
                    (id && owned(keep, *id, drive)))
                    continue;
                char path[96];
                _snprintf(path, sizeof(path), "%s\\%s", folder, fd.cFileName);
                Log::write("install: deleting leftover part files in %s", path);
                Parts(path).removeAll();
            } while (FindNextFileA(h, &fd));
            FindClose(h);
        }
        RemoveDirectoryA(folder);   // only succeeds when empty
    }
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA("T:\\cxs_resume*.bin", &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            // The pattern guarantees the name is at least "cxs_resume.bin".
            const char* name = fd.cFileName + strlen("cxs_resume_");
            const auto id = entryId(name, fd.cFileName + strlen(fd.cFileName) - strlen(".bin"));
            if (id && owned(keep, *id, std::nullopt)) continue;
            char path[64];
            _snprintf(path, sizeof(path), "T:\\%s", fd.cFileName);
            DeleteFileA(path);
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
}

std::optional<Progress> dismiss()
{
    if (s_busy) return std::nullopt;
    Guard guard(s_lock);
    const Progress last = s_progress;
    s_progress = Progress();
    return last;
}
} // namespace Installer
