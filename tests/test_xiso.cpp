#include "store/Xiso.h"

#include <stdio.h>
#include <string.h>

#include <map>
#include <string>
#include <vector>

static int failures = 0;

#define CHECK(cond)                                                                \
    do {                                                                           \
        if (!(cond)) {                                                             \
            fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); \
            failures++;                                                            \
        }                                                                          \
    } while (0)

using Bytes = std::vector<unsigned char>;
using Tree = std::map<std::string, Bytes>;   // path to contents; directories end with "\\"

const size_t kSector = 2048;
const char kMagic[] = "MICROSOFT*XBOX*MEDIA";

static void put32(Bytes& b, size_t at, unsigned v)
{
    for (int i = 0; i < 4; ++i) b[at + i] = static_cast<unsigned char>(v >> (8 * i));
}

static void put16(Bytes& b, size_t at, unsigned v)
{
    b[at] = static_cast<unsigned char>(v);
    b[at + 1] = static_cast<unsigned char>(v >> 8);
}

static unsigned get32(const Bytes& b, size_t at)
{
    return b[at] | b[at + 1] << 8 | b[at + 2] << 16 | static_cast<unsigned>(b[at + 3]) << 24;
}

static unsigned get16(const Bytes& b, size_t at)
{
    return b[at] | b[at + 1] << 8;
}

struct Node
{
    const char* name;
    unsigned sector;
    unsigned size;
    bool directory;
};

// A directory table holding `nodes` as a right-leaning chain.
static void table(Bytes& disc, unsigned sector, const std::vector<Node>& nodes)
{
    size_t at = sector * kSector;
    for (size_t i = 0; i < nodes.size(); ++i) {
        const size_t length = strlen(nodes[i].name);
        const size_t next = (at + 14 + length + 3) / 4 * 4;
        put16(disc, at, 0);
        put16(disc, at + 2, i + 1 < nodes.size() ? static_cast<unsigned>((next - sector * kSector) / 4) : 0);
        put32(disc, at + 4, nodes[i].sector);
        put32(disc, at + 8, nodes[i].size);
        disc[at + 12] = nodes[i].directory ? 0x10 : 0x20;
        disc[at + 13] = static_cast<unsigned char>(length);
        memcpy(&disc[at + 14], nodes[i].name, length);
        at = next;
    }
}

static void fill(Bytes& disc, unsigned sector, unsigned size, unsigned char seed)
{
    for (unsigned i = 0; i < size; ++i) disc[sector * kSector + i] = static_cast<unsigned char>(seed + i * 7);
}

// Root: default.xbe, media\ (a.bin, b.bin sharing a.bin's data, empty.bin), with
// gaps between everything, as on a pressed disc.
static Bytes sampleDisc()
{
    Bytes disc(400 * kSector, 0xEE);
    memset(&disc[32 * kSector], 0, kSector);
    memcpy(&disc[32 * kSector], kMagic, 20);
    memcpy(&disc[33 * kSector - 20], kMagic, 20);
    put32(disc, 32 * kSector + 0x14, 50);
    put32(disc, 32 * kSector + 0x18, kSector);
    memset(&disc[50 * kSector], 0xFF, kSector);
    table(disc, 50, {{"default.xbe", 300, 5000, false}, {"media", 90, kSector, true}});
    memset(&disc[90 * kSector], 0xFF, kSector);
    table(disc, 90, {{"a.bin", 200, 10, false}, {"b.bin", 200, 10, false}, {"empty.bin", 0, 0, false}});
    fill(disc, 300, 5000, 1);
    fill(disc, 200, 10, 9);
    return disc;
}

struct Walker
{
    const Bytes& image;
    Tree tree;

    void directory(unsigned sector, unsigned size, const std::string& prefix)
    {
        if (size == 0) return;
        node(sector * kSector, sector * kSector, prefix);
    }

    void node(size_t base, size_t at, const std::string& prefix)
    {
        if (get16(image, at) == 0xFFFF) return;
        const unsigned left = get16(image, at), right = get16(image, at + 2);
        if (left) node(base, base + left * 4, prefix);
        const std::string name(reinterpret_cast<const char*>(&image[at + 14]), image[at + 13]);
        const unsigned sector = get32(image, at + 4), size = get32(image, at + 8);
        if (image[at + 12] & 0x10) {
            tree[prefix + name + "\\"];
            directory(sector, size, prefix + name + "\\");
        } else {
            tree[prefix + name] = Bytes(image.begin() + sector * kSector, image.begin() + sector * kSector + size);
        }
        if (right) node(base, base + right * 4, prefix);
    }
};

static Tree files(const Bytes& image)
{
    Walker w{image, {}};
    w.directory(get32(image, 32 * kSector + 0x14), get32(image, 32 * kSector + 0x18), "");
    return w.tree;
}

static Xiso::Reader reader(const Bytes& disc)
{
    return [&disc](long long offset, unsigned char* out, size_t length) {
        if (offset < 0 || static_cast<size_t>(offset) + length > disc.size()) return false;
        memcpy(out, &disc[offset], length);
        return true;
    };
}

static Bytes image(const Xiso::Layout& layout, const Xiso::Reader& read)
{
    Bytes out(static_cast<size_t>(layout.total.value) * kSector);
    // In uneven pieces, so pieces cross segment boundaries.
    for (unsigned first = 0; first < layout.total.value; first += 7) {
        const unsigned n = layout.total.value - first < 7 ? layout.total.value - first : 7;
        CHECK(Xiso::fill(layout, read, Xiso::SectorIndex{first}, Xiso::SectorCount{n}, &out[first * kSector]));
    }
    return out;
}

static void rebuilt_image_holds_the_same_files()
{
    const Bytes disc = sampleDisc();
    const auto built = Xiso::rebuild(reader(disc));
    CHECK(std::holds_alternative<Xiso::Layout>(built));
    if (!std::holds_alternative<Xiso::Layout>(built)) return;
    const Xiso::Layout& layout = std::get<Xiso::Layout>(built);
    const Bytes out = image(layout, reader(disc));
    CHECK(memcmp(&out[32 * kSector], kMagic, 20) == 0);
    CHECK(files(out) == files(disc));
    CHECK(files(out).size() == 5);
}

// The download stops at the last byte of the last file, inside its last sector.
static void partition_may_end_inside_the_last_sector()
{
    const Bytes disc = sampleDisc();
    const Bytes cut(disc.begin(), disc.begin() + 300 * kSector + 5000);
    const auto built = Xiso::rebuild(reader(cut));
    CHECK(std::holds_alternative<Xiso::Layout>(built));
    if (!std::holds_alternative<Xiso::Layout>(built)) return;
    CHECK(files(image(std::get<Xiso::Layout>(built), reader(cut))) == files(disc));
}

static void keeps_empty_directories()
{
    Bytes disc = sampleDisc();
    // media\ is replaced by "none" (size 0) and "blank" (a table marked empty).
    table(disc, 50, {{"default.xbe", 300, 5000, false}, {"none", 0, 0, true}, {"blank", 90, kSector, true}});
    memset(&disc[90 * kSector], 0xFF, kSector);
    const auto built = Xiso::rebuild(reader(disc));
    CHECK(std::holds_alternative<Xiso::Layout>(built));
    if (!std::holds_alternative<Xiso::Layout>(built)) return;
    const Tree out = files(image(std::get<Xiso::Layout>(built), reader(disc)));
    CHECK(out == files(disc));
    CHECK(out.count("none\\") == 1 && out.count("blank\\") == 1);
}

static void rebuilt_image_is_packed_and_padded()
{
    const Bytes disc = sampleDisc();
    const Xiso::Layout layout = std::get<Xiso::Layout>(Xiso::rebuild(reader(disc)));
    // Descriptor, two tables, default.xbe (3 sectors) and one shared a.bin sector,
    // padded to 32 sectors.
    CHECK(layout.total.value == 64);
    CHECK(Xiso::bytes(layout.total) == 64ULL * 2048);
}

static void rejects_a_partition_without_xdvdfs()
{
    Bytes disc = sampleDisc();
    disc[32 * kSector] = 'X';
    const auto built = Xiso::rebuild(reader(disc));
    CHECK(std::holds_alternative<Xiso::Error>(built) &&
          std::get<Xiso::Error>(built).kind == Xiso::ErrorKind::NotXdvdfs);
}

static void reports_a_failed_read()
{
    const Bytes disc = sampleDisc();
    const Bytes cut(disc.begin(), disc.begin() + 60 * kSector);   // media table missing
    const auto built = Xiso::rebuild(reader(cut));
    CHECK(std::holds_alternative<Xiso::Error>(built) && std::get<Xiso::Error>(built).kind == Xiso::ErrorKind::Read &&
          std::get<Xiso::Error>(built).sector.value == 90);
}

static void rejects_a_directory_cycle()
{
    Bytes disc = sampleDisc();
    table(disc, 90, {{"loop", 50, kSector, true}});   // media\loop is the root again
    const auto built = Xiso::rebuild(reader(disc));
    CHECK(std::holds_alternative<Xiso::Error>(built) &&
          std::get<Xiso::Error>(built).kind == Xiso::ErrorKind::Corrupt);
}

static void fill_fails_when_the_partition_read_fails()
{
    const Bytes disc = sampleDisc();
    const Xiso::Layout layout = std::get<Xiso::Layout>(Xiso::rebuild(reader(disc)));
    const Bytes cut(disc.begin(), disc.begin() + 250 * kSector);   // default.xbe missing
    Bytes out(static_cast<size_t>(layout.total.value) * kSector);
    CHECK(!Xiso::fill(layout, reader(cut), Xiso::SectorIndex{0}, layout.total, out.data()));
}

static void names_split_parts()
{
    const Xiso::PartCount one = Xiso::partCount(Xiso::SectorCount{100});
    CHECK(one.value == 1);
    CHECK(Xiso::partName("Halo", Xiso::PartIndex{0}, one) == "Halo.iso");
    // Whole clusters up to 2 MiB still leave the allocation below 4 GiB.
    CHECK(Xiso::bytes(Xiso::kPartSectors) % (2ULL << 20) == 0);
    CHECK(Xiso::bytes(Xiso::kPartSectors) < (1ULL << 32));
    CHECK(Xiso::partCount(Xiso::kPartSectors).value == 1);
    const Xiso::PartCount two = Xiso::partCount(Xiso::SectorCount{Xiso::kPartSectors.value + 1});
    CHECK(two.value == 2);
    CHECK(Xiso::partName("Halo", Xiso::PartIndex{1}, two) == "Halo.2.iso");
}

int main()
{
    rebuilt_image_holds_the_same_files();
    partition_may_end_inside_the_last_sector();
    keeps_empty_directories();
    rebuilt_image_is_packed_and_padded();
    rejects_a_partition_without_xdvdfs();
    reports_a_failed_read();
    rejects_a_directory_cycle();
    fill_fails_when_the_partition_read_fails();
    names_split_parts();
    if (failures) fprintf(stderr, "%d failures\n", failures);
    else printf("test_xiso: ok\n");
    return failures ? 1 : 0;
}
