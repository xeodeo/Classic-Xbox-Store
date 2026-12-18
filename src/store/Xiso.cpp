#include "store/Xiso.h"

#include <string.h>

#include <algorithm>
#include <optional>

namespace
{
const uint32_t kSector = 2048;
const uint32_t kDescriptorSector = 32;
const uint32_t kFirstData = kDescriptorSector + 1;
const uint32_t kPad = 32;   // extract-xiso pads images to 64 KiB
const char kMagic[] = "MICROSOFT*XBOX*MEDIA";
const size_t kMagicLength = 20;
// Child offsets are 16-bit counts of 4 bytes, so no entry starts past 256 KiB.
const uint32_t kTableMax = 0x10000u * 4 + kSector;
const unsigned kEmptyTable = 0xFFFF;

uint32_t rd32(const unsigned char* p)
{
    return p[0] | p[1] << 8 | p[2] << 16 | static_cast<uint32_t>(p[3]) << 24;
}

unsigned rd16(const unsigned char* p)
{
    return p[0] | p[1] << 8;
}

void wr32(unsigned char* p, uint32_t v)
{
    for (int i = 0; i < 4; ++i) p[i] = static_cast<unsigned char>(v >> (8 * i));
}

uint32_t sectorsFor(uint32_t size)
{
    return static_cast<uint32_t>((static_cast<unsigned long long>(size) + kSector - 1) / kSector);
}

struct Table
{
    uint32_t oldSector;
    uint32_t size;
    size_t block;
    uint32_t newSector;
};

// One directory entry, patched with its new start sector.
struct Entry
{
    size_t table;
    uint32_t offset;
    uint32_t oldSector;
    uint32_t size;
    bool directory;
    uint32_t target;   // table index for a directory, new sector for a file
};

Xiso::Error error(Xiso::ErrorKind kind, uint32_t sector)
{
    return Xiso::Error{kind, Xiso::SectorIndex{sector}};
}

struct Builder
{
    const Xiso::Reader& read;
    Xiso::Layout& out;
    std::vector<Table> tables;
    std::vector<Entry> entries;

    std::optional<Xiso::Error> addTable(uint32_t sector, uint32_t size, uint32_t* index)
    {
        for (const Table& t : tables)
            if (t.oldSector == sector) return error(Xiso::ErrorKind::Corrupt, sector);
        if (size > kTableMax) return error(Xiso::ErrorKind::Corrupt, sector);
        *index = static_cast<uint32_t>(tables.size());
        tables.push_back(Table{sector, size, 0, 0});
        return std::nullopt;
    }

    std::optional<Xiso::Error> load(size_t index)
    {
        Table& t = tables[index];
        // The rest of the last sector is 0xFF, as extract-xiso writes it.
        std::vector<unsigned char> data(static_cast<size_t>(sectorsFor(t.size)) * kSector, 0xFF);
        if (!read(static_cast<long long>(t.oldSector) * kSector, data.data(), t.size))
            return error(Xiso::ErrorKind::Read, t.oldSector);
        t.block = out.blocks.size();
        out.blocks.push_back(std::move(data));
        return std::nullopt;
    }

    // Records each entry of one table and queues its sub-directory tables.
    std::optional<Xiso::Error> walk(size_t index)
    {
        const uint32_t size = tables[index].size, sector = tables[index].oldSector;
        const std::vector<unsigned char>& data = out.blocks[tables[index].block];
        if (rd16(data.data()) == kEmptyTable) return std::nullopt;
        std::vector<bool> visited(size / 4 + 1);
        std::vector<uint32_t> stack{0};
        while (!stack.empty()) {
            const uint32_t at = stack.back();
            stack.pop_back();
            if (at + 14ULL > size || at + 14ULL + data[at + 13] > size || data[at + 13] == 0 || visited[at / 4])
                return error(Xiso::ErrorKind::Corrupt, sector);
            visited[at / 4] = true;
            const unsigned char* e = data.data() + at;
            Entry entry{index, at, rd32(e + 4), rd32(e + 8), (e[12] & 0x10) != 0, 0};
            if (entry.directory && entry.size > 0)
                if (auto failed = addTable(entry.oldSector, entry.size, &entry.target)) return failed;
            entries.push_back(entry);
            for (const unsigned child : {rd16(e), rd16(e + 2)})
                if (child) stack.push_back(child * 4);
        }
        return std::nullopt;
    }

    void add(Xiso::Segment s)
    {
        if (s.count.value) out.segments.push_back(s);
    }

    void place(size_t descriptor)
    {
        add(Xiso::Segment{{0}, {kDescriptorSector}, Xiso::Source::Zero, {0}, 0, 0});
        add(Xiso::Segment{{kDescriptorSector}, {1}, Xiso::Source::Memory, {0}, 0, descriptor});
        uint32_t cursor = kFirstData;
        for (Table& t : tables) {
            t.newSector = cursor;
            add(Xiso::Segment{{cursor}, {sectorsFor(t.size)}, Xiso::Source::Memory, {0}, 0, t.block});
            cursor += sectorsFor(t.size);
        }
        // Files in partition order, so reading goes forward.
        std::vector<Entry*> files;
        for (Entry& e : entries)
            if (!e.directory && e.size > 0) files.push_back(&e);
        std::stable_sort(files.begin(), files.end(), [](const Entry* a, const Entry* b) {
            return a->oldSector != b->oldSector ? a->oldSector < b->oldSector : a->size < b->size;
        });
        const Entry* previous = nullptr;
        for (Entry* f : files) {
            // Entries sharing the same data keep sharing it.
            if (previous && previous->oldSector == f->oldSector && previous->size == f->size) {
                f->target = previous->target;
                continue;
            }
            f->target = cursor;
            add(Xiso::Segment{{cursor}, {sectorsFor(f->size)}, Xiso::Source::Partition, {f->oldSector}, f->size, 0});
            cursor += sectorsFor(f->size);
            previous = f;
        }
        out.total.value = (cursor + kPad - 1) / kPad * kPad;
        add(Xiso::Segment{{cursor}, {out.total.value - cursor}, Xiso::Source::Zero, {0}, 0, 0});
    }

    void patch(size_t descriptor)
    {
        for (const Entry& e : entries) {
            uint32_t sector = 0;
            if (e.size > 0) sector = e.directory ? tables[e.target].newSector : e.target;
            wr32(out.blocks[tables[e.table].block].data() + e.offset + 4, sector);
        }
        wr32(out.blocks[descriptor].data() + 0x14, tables[0].newSector);
    }
};

const Xiso::Segment& segmentAt(const Xiso::Layout& layout, uint32_t sector)
{
    const auto after = std::upper_bound(layout.segments.begin(), layout.segments.end(), sector,
                                        [](uint32_t s, const Xiso::Segment& seg) { return s < seg.outFirst.value; });
    return *(after - 1);
}
} // namespace

namespace Xiso
{
unsigned long long bytes(SectorCount count)
{
    return static_cast<unsigned long long>(count.value) * kSector;
}

std::variant<Layout, Error> rebuild(const Reader& read)
{
    Layout layout;
    Builder b{read, layout, {}, {}};
    std::vector<unsigned char> descriptor(kSector);
    if (!read(static_cast<long long>(kDescriptorSector) * kSector, descriptor.data(), kSector))
        return error(ErrorKind::Read, kDescriptorSector);
    if (memcmp(descriptor.data(), kMagic, kMagicLength) != 0 ||
        memcmp(descriptor.data() + kSector - kMagicLength, kMagic, kMagicLength) != 0)
        return error(ErrorKind::NotXdvdfs, kDescriptorSector);
    const size_t descriptorBlock = layout.blocks.size();
    layout.blocks.push_back(descriptor);

    const uint32_t rootSize = rd32(descriptor.data() + 0x18);
    if (rootSize == 0) return error(ErrorKind::Corrupt, kDescriptorSector);
    uint32_t root = 0;
    if (auto failed = b.addTable(rd32(descriptor.data() + 0x14), rootSize, &root)) return *failed;
    for (size_t i = 0; i < b.tables.size(); ++i) {
        if (auto failed = b.load(i)) return *failed;
        if (auto failed = b.walk(i)) return *failed;
    }
    b.place(descriptorBlock);
    b.patch(descriptorBlock);
    return layout;
}

const char* name(ErrorKind kind)
{
    switch (kind) {
    case ErrorKind::Read: return "read failed";
    case ErrorKind::NotXdvdfs: return "no XDVDFS volume";
    case ErrorKind::Corrupt: return "corrupt directory";
    }
    return "unknown";
}

bool fill(const Layout& layout, const Reader& read, SectorIndex first, SectorCount count, unsigned char* out)
{
    uint32_t sector = first.value;
    const uint32_t end = first.value + count.value;
    while (sector < end) {
        const Segment& s = segmentAt(layout, sector);
        const uint32_t skip = sector - s.outFirst.value;
        const uint32_t n = std::min(s.count.value - skip, end - sector);
        unsigned char* dst = out + static_cast<size_t>(sector - first.value) * kSector;
        const size_t length = static_cast<size_t>(n) * kSector;
        switch (s.source) {
        case Source::Zero:
            memset(dst, 0, length);
            break;
        case Source::Memory:
            memcpy(dst, layout.blocks[s.block].data() + static_cast<size_t>(skip) * kSector, length);
            break;
        case Source::Partition: {
            const unsigned long long from = static_cast<unsigned long long>(skip) * kSector;
            const size_t data = from >= s.partitionBytes ? 0 : std::min<size_t>(length, s.partitionBytes - from);
            if (data && !read(static_cast<long long>(s.partitionFirst.value + skip) * kSector, dst, data)) return false;
            memset(dst + data, 0, length - data);
            break;
        }
        }
        sector += n;
    }
    return true;
}

PartCount partCount(SectorCount total)
{
    return PartCount{(total.value + kPartSectors.value - 1) / kPartSectors.value};
}

std::string partName(const std::string& stem, PartIndex index, PartCount count)
{
    if (count.value <= 1) return stem + ".iso";
    return stem + "." + std::to_string(index.value + 1) + ".iso";
}
} // namespace Xiso
