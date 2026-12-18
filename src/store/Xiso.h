#pragma once

#include <stdint.h>

#include <functional>
#include <string>
#include <variant>
#include <vector>

// XISO images rebuilt from a game partition: the directory tables and files
// packed without gaps, as extract-xiso -r does.
namespace Xiso
{
struct SectorIndex
{
    uint32_t value;
};

struct SectorCount
{
    uint32_t value;
};

unsigned long long bytes(SectorCount count);

// Reads partition bytes [offset, offset + length); false if they are not there.
// Reads never go past the end of a file or table, where the partition may end.
using Reader = std::function<bool(long long offset, unsigned char* out, size_t length)>;

enum class Source { Zero, Memory, Partition };

struct Segment
{
    SectorIndex outFirst;
    SectorCount count;
    Source source;
    SectorIndex partitionFirst;   // Partition
    uint32_t partitionBytes;      // Partition: data bytes; the rest of the last sector is zeros
    size_t block;                 // Memory: index into Layout::blocks
};

struct Layout
{
    std::vector<Segment> segments;   // consecutive, from sector 0
    SectorCount total;
    std::vector<std::vector<unsigned char>> blocks;   // descriptor and directory tables, patched
};

enum class ErrorKind { Read, NotXdvdfs, Corrupt };

struct Error
{
    ErrorKind kind;
    SectorIndex sector;   // partition sector involved
};

std::variant<Layout, Error> rebuild(const Reader& read);
const char* name(ErrorKind kind);

// Output sectors [first, first + count) into `out`.
bool fill(const Layout& layout, const Reader& read, SectorIndex first, SectorCount count, unsigned char* out);

// FATX files stay below 4 GiB, so a large image is split into parts.
struct PartIndex
{
    uint32_t value;
};

struct PartCount
{
    uint32_t value;
};

// dvd2xbox's slice size (4 GiB - 2 MiB): FATX rounds a file up to whole
// clusters, and the allocation must stay below 4 GiB for clusters up to 2 MiB.
constexpr SectorCount kPartSectors{0xFFE00000u / 2048};
constexpr PartCount kMaxParts{3};   // a whole DVD-9 game partition

PartCount partCount(SectorCount total);
// "<stem>.iso" for a single part, else "<stem>.<index + 1>.iso".
std::string partName(const std::string& stem, PartIndex index, PartCount count);
}
