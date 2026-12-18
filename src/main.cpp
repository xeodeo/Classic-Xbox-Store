// Classic Xbox Store: UI views, input handling and the network diagnostics.
// The style follows PKGi: a compact list between two thin lines, status at the
// top right and free space at the bottom.

#include "XboxXtl.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <optional>
#include <string>
#include <vector>

#include "net/Http.h"
#include "net/WebServer.h"
#include "store/Art.h"
#include "store/Catalog.h"
#include "store/Eta.h"
#include "store/Installer.h"
#include "store/Route.h"
#include "store/Settings.h"
#include "store/Session.h"
#include "store/WebPages.h"
#include "system/Drives.h"
#include "system/Files.h"
#include "system/Log.h"
#include "system/Network.h"
#include "ui/Gfx.h"
#include "ui/ImageDecode.h"
#include "ui/Keyboard.h"
#include "ui/Lang.h"

namespace {

const unsigned long kGreen = 0xFF7CD67C;
const unsigned long kRed = 0xFFFF6B5E;
const unsigned long kText = 0xFFF2F7F2;
const unsigned long kTextList = 0xFFDDE6DD;
const unsigned long kTextDim = 0xFF8FA88F;
const unsigned long kTextFaint = 0xFF5F7A5F;
const unsigned long kRule = 0x80FFFFFF;
const unsigned long kSelected = 0x40FFFFFF;

const float kMargin = 32;

enum : unsigned {
    kUp = 1, kDown = 2, kA = 4, kB = 8, kX = 16, kLeft = 32, kRight = 64, kY = 128, kPageUp = 256, kPageDown = 512,
    kStart = 1024, kBack = 2048,
};

HANDLE g_pads[4];

unsigned readButtons()
{
    DWORD insertions = 0, removals = 0;
    if (XGetDeviceChanges(XDEVICE_TYPE_GAMEPAD, &insertions, &removals)) {
        for (int p = 0; p < 4; ++p) {
            if ((removals & (1u << p)) && g_pads[p]) {
                XInputClose(g_pads[p]);
                g_pads[p] = NULL;
            }
            if ((insertions & (1u << p)) && !g_pads[p])
                g_pads[p] = XInputOpen(XDEVICE_TYPE_GAMEPAD, p, XDEVICE_NO_SLOT, NULL);
        }
    }
    unsigned bits = 0;
    for (int p = 0; p < 4; ++p) {
        XINPUT_STATE s;
        if (!g_pads[p] || XInputGetState(g_pads[p], &s) != ERROR_SUCCESS) continue;
        const XINPUT_GAMEPAD& g = s.Gamepad;
        if ((g.wButtons & XINPUT_GAMEPAD_DPAD_UP) || g.sThumbLY > 16000) bits |= kUp;
        if ((g.wButtons & XINPUT_GAMEPAD_DPAD_DOWN) || g.sThumbLY < -16000) bits |= kDown;
        if (g.bAnalogButtons[XINPUT_GAMEPAD_A] > 30) bits |= kA;
        if (g.bAnalogButtons[XINPUT_GAMEPAD_B] > 30) bits |= kB;
        if (g.bAnalogButtons[XINPUT_GAMEPAD_X] > 30) bits |= kX;
        if (g.bAnalogButtons[XINPUT_GAMEPAD_Y] > 30) bits |= kY;
        if ((g.wButtons & XINPUT_GAMEPAD_DPAD_LEFT) || g.sThumbLX < -16000) bits |= kLeft;
        if ((g.wButtons & XINPUT_GAMEPAD_DPAD_RIGHT) || g.sThumbLX > 16000) bits |= kRight;
        if (g.bAnalogButtons[XINPUT_GAMEPAD_LEFT_TRIGGER] > 60) bits |= kPageUp;
        if (g.bAnalogButtons[XINPUT_GAMEPAD_RIGHT_TRIGGER] > 60) bits |= kPageDown;
        if (g.wButtons & XINPUT_GAMEPAD_START) bits |= kStart;
        if (g.wButtons & XINPUT_GAMEPAD_BACK) bits |= kBack;
    }
    return bits;
}

void initInput()
{
    XInitDevices(0, NULL);
    const DWORD present = XGetDevices(XDEVICE_TYPE_GAMEPAD);
    for (int p = 0; p < 4; ++p)
        if (present & (1u << p)) g_pads[p] = XInputOpen(XDEVICE_TYPE_GAMEPAD, p, XDEVICE_NO_SLOT, NULL);
}

enum class NetState { Starting, Offline, Online };
enum class ArchiveState { Waiting, Checking, Ok, Failed };

// Checks run on a worker thread so the UI does not freeze. The thread writes the
// texts before changing the state; the UI only reads.
volatile LONG g_drivesReady;
// UI thread only. Loaded before the first scan, which gets a copy of the owners.
DownloadQueue::Queue g_queue;
const char kQueuePath[] = "T:\\cxs_queue.txt";
// Entries whose saved downloads survive the cleanup at the first scan; none when
// the queue file was damaged, so nothing is deleted.
std::optional<std::vector<Installer::Owner>> g_cleanupKeep;
bool g_cleanupDone;   // test thread only
volatile LONG g_testRunning;
volatile NetState g_net = NetState::Starting;
volatile ArchiveState g_archive = ArchiveState::Waiting;
char g_ip[24];
char g_archiveText[128];

// Network diagnostics (X button): several connections to see which fails and why.
enum class ProbeState { Pending, Ok, Failed, Info };
struct Probe {
    char label[48];
    char result[80];
    volatile ProbeState state;
};
const int kMaxProbes = 10;
Probe g_probes[kMaxProbes];
volatile LONG g_probeCount;

const char* errorName(int error)
{
    switch (error) {
    case WSAETIMEDOUT: return tr(Msg::SocketTimedOut);
    case WSAECONNREFUSED: return tr(Msg::SocketRefused);
    case WSAEHOSTUNREACH: return tr(Msg::SocketNoRoute);
    case WSAENETUNREACH: return tr(Msg::SocketNetworkUnreachable);
    case WSAECONNRESET: return tr(Msg::SocketReset);
    case WSAEWOULDBLOCK: return tr(Msg::SocketStillWaiting);
    default: return tr(Msg::SocketError);
    }
}

Probe& addProbe(const char* label)
{
    Probe& p = g_probes[g_probeCount < kMaxProbes ? g_probeCount : kMaxProbes - 1];
    _snprintf(p.label, sizeof(p.label), "%s", label);
    p.label[sizeof(p.label) - 1] = 0;
    p.result[0] = 0;
    p.state = ProbeState::Pending;
    if (g_probeCount < kMaxProbes) InterlockedIncrement(&g_probeCount);
    return p;
}

void info(const char* label, const char* value)
{
    Probe& p = addProbe(label);
    _snprintf(p.result, sizeof(p.result), "%s", value);
    p.result[sizeof(p.result) - 1] = 0;
    p.state = ProbeState::Info;
}

void probeTcp(const char* label, unsigned long address, int port, bool blocking)
{
    Probe& p = addProbe(label);
    const DWORD start = GetTickCount();
    const intptr_t s = Network::tcpConnect(address, port, 10000, blocking);
    const DWORD ms = GetTickCount() - start;
    if (s == Network::kInvalidSocket) {
        const int error = Network::lastError();
        _snprintf(p.result, sizeof(p.result), "%s  (%d, %lu ms)", errorName(error), error, ms);
        p.state = ProbeState::Failed;
    } else {
        Network::tcpClose(s);
        _snprintf(p.result, sizeof(p.result), tr(Msg::ProbeConnects), ms);
        p.state = ProbeState::Ok;
    }
    p.result[sizeof(p.result) - 1] = 0;
}

void probeHttps(const char* label, const char* url)
{
    Probe& p = addProbe(label);
    const DWORD start = GetTickCount();
    unsigned char* data = nullptr;
    int length = 0;
    Http::Response response;
    char error[128];
    if (!Http::getToMemory(url, nullptr, 4 * 1024 * 1024, &data, &length, &response, error, sizeof(error))) {
        _snprintf(p.result, sizeof(p.result), "%s", error);
        p.result[sizeof(p.result) - 1] = 0;
        p.state = ProbeState::Failed;
        return;
    }
    const DWORD ms = GetTickCount() - start;
    _snprintf(p.result, sizeof(p.result), tr(Msg::ProbeHttpResult), response.status, length / 1024, ms);
    p.result[sizeof(p.result) - 1] = 0;
    p.state = ProbeState::Ok;
    free(data);
}

void runProbes(unsigned long archive)
{
    g_probeCount = 0;
    const unsigned long flags = Network::addressFlags();
    char line[80];
    _snprintf(line, sizeof(line), tr(Msg::ConsoleAddressLine), g_ip,
              (flags & XNET_GET_XNADDR_DHCP) ? "DHCP" : (flags & XNET_GET_XNADDR_STATIC) ? tr(Msg::StaticIp) : "?",
              (flags & XNET_GET_XNADDR_GATEWAY) ? tr(Msg::Yes) : tr(Msg::No), (flags & XNET_GET_XNADDR_DNS) ? tr(Msg::Yes) : tr(Msg::No));
    info(tr(Msg::Console), line);
    const unsigned long cloudflare = inet_addr("1.1.1.1");
    unsigned long router = 0;
    if (g_ip[0]) {
        router = inet_addr(g_ip);
        reinterpret_cast<unsigned char*>(&router)[3] = 1;   // a.b.c.1, the usual router
    }
    if (archive) {
        probeTcp("archive.org : 443", archive, 443, false);
        probeTcp(tr(Msg::ProbeArchiveBlocking), archive, 443, true);
        probeTcp("archive.org : 80", archive, 80, false);
    }
    probeTcp("1.1.1.1 : 443", cloudflare, 443, false);
    probeTcp("1.1.1.1 : 80", cloudflare, 80, false);
    if (router) {
        char label[48], routerText[24];
        Network::formatIPv4(router, routerText, sizeof(routerText));
        _snprintf(label, sizeof(label), "Router %s : 80", routerText);
        probeTcp(label, router, 80, false);
    }
    // Real TLS: archive.org data and a GitHub image (covers).
    probeHttps("HTTPS archive.org", "https://archive.org/metadata/microsoft_xbox_a/metadata");
    probeHttps(tr(Msg::ProbeGithubCovers),
               "https://raw.githubusercontent.com/MobCat/MobCats-original-xbox-game-list/main/background/4D53/4D530064.jpg");
}

void loadQueue()
{
    std::vector<unsigned char> saved;
    bool sound = true;
    if (Files::readAll(kQueuePath, saved)) {
        const auto parsed = DownloadQueue::Queue::parse(std::string(saved.begin(), saved.end()));
        sound = parsed && parsed->droppedLines == 0;
        if (parsed) g_queue = parsed->queue;
        // A damaged file must not cost the saved downloads: nothing is cleaned up this time.
        if (!sound) Log::write("queue: %s is damaged; saved downloads are kept", kQueuePath);
    }
    if (!sound) return;
    std::vector<Installer::Owner> keep;
    for (const DownloadQueue::Entry& e : g_queue.entries()) keep.push_back(Installer::Owner{e.id, e.drive});
    g_cleanupKeep = keep;
}

DWORD WINAPI testThread(void*)
{
    if (!g_drivesReady) {
        Drives::scan();
        if (!g_cleanupDone && g_cleanupKeep) Installer::cleanupLeftovers(*g_cleanupKeep);
        g_cleanupDone = true;
        InterlockedExchange(&g_drivesReady, 1);
    }

    g_archive = ArchiveState::Waiting;
    if (!Network::initialize()) {
        _snprintf(g_archiveText, sizeof(g_archiveText), tr(Msg::NetworkStartFailed));
        g_net = NetState::Offline;
        g_archive = ArchiveState::Failed;
        InterlockedExchange(&g_testRunning, 0);
        return 0;
    }
    Network::localAddress(g_ip, sizeof(g_ip));
    const bool cable = Network::cableConnected();
    g_net = cable && g_ip[0] ? NetState::Online : NetState::Offline;
    if (!cable) {
        _snprintf(g_archiveText, sizeof(g_archiveText), tr(Msg::NoNetworkCable));
        g_archive = ArchiveState::Failed;
        InterlockedExchange(&g_testRunning, 0);
        return 0;
    }
    WebServer::start();

    g_archive = ArchiveState::Checking;
    unsigned long address = 0;
    const char* via = "";
    if (!Network::resolveIPv4("archive.org", &address, &via)) {
        _snprintf(g_archiveText, sizeof(g_archiveText), tr(Msg::NoDns),
                  Network::hasGateway() ? tr(Msg::Yes) : tr(Msg::No), Network::hasDnsServer() ? tr(Msg::Yes) : tr(Msg::No));
        g_archive = ArchiveState::Failed;
        runProbes(0);
        InterlockedExchange(&g_testRunning, 0);
        return 0;
    }
    char remote[24];
    Network::formatIPv4(address, remote, sizeof(remote));
    const DWORD start = GetTickCount();
    const intptr_t s = Network::tcpConnect(address, 443, 10000);
    const DWORD ms = GetTickCount() - start;
    if (s == Network::kInvalidSocket) {
        const int error = Network::lastError();
        _snprintf(g_archiveText, sizeof(g_archiveText), tr(Msg::ArchiveStatus), remote,
                  errorName(error), error);
        g_archive = ArchiveState::Failed;
    } else {
        Network::tcpClose(s);
        _snprintf(g_archiveText, sizeof(g_archiveText), tr(Msg::ArchiveLatency), ms, via);
        g_archive = ArchiveState::Ok;
    }
    runProbes(address);
    InterlockedExchange(&g_testRunning, 0);
    return 0;
}

DWORD WINAPI rescanThread(void*)
{
    Drives::scan();
    InterlockedExchange(&g_drivesReady, 1);
    return 0;
}

// Scans for games again (after an install). The list is not read meanwhile.
void rescanDrives()
{
    if (g_testRunning || !g_drivesReady) return;
    InterlockedExchange(&g_drivesReady, 0);
    HANDLE h = CreateThread(NULL, 64 * 1024, rescanThread, NULL, 0, NULL);
    if (h) CloseHandle(h);
    else InterlockedExchange(&g_drivesReady, 1);
}

#if STORE_AUTOTEST
bool countSink(const unsigned char*, int length, void* user)
{
    *static_cast<long long*>(user) += length;
    return true;
}

void speedTest(const char* label, bool blocking)
{
    Network::setBlockingStreams(blocking);
    Probe& p = addProbe(label);
    long long bytes = 0;
    Http::Response response;
    char error[128];
    const DWORD start = GetTickCount();
    const bool ok = Http::get("http://10.0.2.2:8000/Halo%20-%20Combat%20Evolved%20%28Europe%29.zip",
                              "Range: bytes=0-31457279\r\n", countSink, &bytes, &response, error, sizeof(error));
    const DWORD ms = GetTickCount() - start;
    _snprintf(p.result, sizeof(p.result), "%s%.2f MB/s  (%d MB in %lu ms)", ok ? "" : tr(Msg::ProbeFailed),
              bytes / 1048576.0 / (ms / 1000.0 + 0.001), static_cast<int>(bytes / 1048576), ms);
    p.state = ok ? ProbeState::Ok : ProbeState::Failed;
    Network::setBlockingStreams(false);
}

DWORD WINAPI speedTestThread(void*)
{
    while (g_testRunning) Sleep(100);
    g_probeCount = 0;
    speedTest("HTTP local, non-blocking", false);
    speedTest("HTTP local, blocking", true);
    speedTest("HTTP local, non-blocking (again)", false);
    return 0;
}
#endif

void startTest()
{
    if (InterlockedCompareExchange(&g_testRunning, 1, 0) != 0) return;
    HANDLE h = CreateThread(NULL, 256 * 1024, testThread, NULL, 0, NULL);
    if (h) CloseHandle(h);
    else InterlockedExchange(&g_testRunning, 0);
}

// Three views: Store (archive.org catalog by letter), Installed and Network.
// In Store and Installed the selected game shows its background behind (faded)
// and its cover on the right; the art comes from store/Art on another thread.

enum class View { Store, Installed, Queue, Network, Settings };

const float kStatusY = 36;   // second header row: the queue status
const float kRuleTop = 60;
const float kLettersY = 66;
const float kListTopStore = 94;
const float kListTopInstalled = 68;
const float kRowHeight = 22;
const float kRuleBottom = 404;
const float kCoverW = 150, kCoverH = 210;
const float kListRight = Gfx::kWidth - kMargin - kCoverW - 16;   // the cover sits on the right

struct Cursor {
    int selected = 0;
    int scroll = 0;
};

// One background layer: the image and its animated opacity.
struct Layer {
    Gfx::Image image;
    const ArtIndex::Entry* entry = nullptr;
    float alpha = 0;
};

struct QueueMenu {
    DownloadQueue::EntryId id;
    DownloadQueue::State state;
    int item;
};

struct ActiveEntry {
    DownloadQueue::EntryId id;
    char drive;
};

struct Ui {
    View view = View::Store;
    View before = View::Store;   // where X returns to from Network
    int letter = 1;              // A
    Cursor store, installed, queue;
    // Settings (Start): menu, or keyboard for the email (1) or the password (2).
    View beforeSettings = View::Store;
    int accountStep = 0;
    std::string loginEmail;
    Keyboard keyboard;
    char launchError[96] = "";    // set when a game did not start
    bool proxyPanel = false;      // Network: proxy panel instead of diagnostics
    char toast[96] = "";          // short on-screen notice (a few seconds)
    DWORD toastUntil = 0;
    std::optional<DWORD> exitRequested;   // from the web page, at this tick
    int installedRowScroll = 0;   // Installed: scroll in rows (headers included)

    // Copy of the current letter of the catalog.
    std::vector<Catalog::Game> games;
    Catalog::State state = Catalog::State::Empty;
    std::string message;
    long version = -1;
    int shownLetter = -1;

    // Art of the selected game.
    const ArtIndex::Entry* selectedArt = nullptr;
    DWORD selectedSince = 0;
    bool artRequested = false;
    Gfx::Image cover;
    const ArtIndex::Entry* coverFor = nullptr;
    Layer background, fading;   // the new one and the one fading out

    // Install.
    bool confirm = false;          // dialog "Install X to F:\Games"
    Catalog::Game confirmGame;
    char confirmDrive = 'E';

    // Queue: the options menu of one entry, as it was when the menu opened.
    std::optional<QueueMenu> queueMenu;
    // Entry the installer is working on.
    std::optional<ActiveEntry> active;
};

// Cuts the text with "..." to fit `maxWidth`.
void fit(Gfx::Font font, const char* src, float maxWidth, char* out, int size)
{
    _snprintf(out, size, "%s", src);
    out[size - 1] = 0;
    if (Gfx::textWidth(font, out) <= maxWidth) return;
    int len = static_cast<int>(strlen(out));
    while (len > 0) {
        --len;
        while (len > 0 && (static_cast<unsigned char>(out[len]) & 0xC0) == 0x80) --len;   // do not split a UTF-8 character
        memcpy(out + len, "...", 4);
        if (Gfx::textWidth(font, out) <= maxWidth) return;
    }
}

// Paragraph wrapped at words; at most `maxLines`. Returns the y below it.
float wrap(Gfx::Font font, const char* text, float x, float y, float width, int maxLines, unsigned long color)
{
    const float lineH = Gfx::lineHeight(font);
    std::string rest = text;
    for (int line = 0; line < maxLines && !rest.empty(); ++line) {
        size_t take = rest.size();
        while (take > 0 && Gfx::textWidth(font, rest.substr(0, take).c_str()) > width) {
            const size_t space = rest.rfind(' ', take - 1);
            take = space == std::string::npos || space == 0 ? take - 1 : space;
        }
        if (take == 0) take = 1;
        std::string piece = rest.substr(0, take);
        rest = rest.substr(take);
        while (!rest.empty() && rest[0] == ' ') rest.erase(0, 1);
        if (line == maxLines - 1 && !rest.empty()) {
            char fitted[160];
            fit(font, (piece + " " + rest).c_str(), width, fitted, sizeof(fitted));
            piece = fitted;
        }
        Gfx::text(font, piece.c_str(), x, y, color);
        y += lineH;
    }
    return y;
}

void rule(float y)
{
    Gfx::rect(kMargin, y, Gfx::kWidth - kMargin * 2, 1, kRule, kRule);
}

void formatSize(long long bytes, char* out, int size)
{
    if (bytes >= 1024LL * 1024 * 1024)
        _snprintf(out, size, "%.1f GB", double(bytes) / (1024.0 * 1024.0 * 1024.0));
    else
        _snprintf(out, size, "%.0f MB", double(bytes) / (1024.0 * 1024.0));
    out[size - 1] = 0;
}

// "USA, Europe" -> "USA/EUR"
std::string shortRegion(const std::string& region)
{
    static const char* const kNames[][2] = {
        {"USA", "USA"}, {"Europe", "EUR"}, {"Japan", "JPN"}, {"Australia", "AUS"}, {"Germany", "GER"},
        {"France", "FRA"}, {"Spain", "ESP"}, {"Italy", "ITA"}, {"Korea", "KOR"}, {"Asia", "ASIA"},
        {"UK", "UK"}, {"Netherlands", "NED"}, {"Sweden", "SWE"}, {"Russia", "RUS"}, {"Brazil", "BRA"},
        {"China", "CHN"}, {"Taiwan", "TWN"}, {"World", "WLD"}, {"Canada", "CAN"}, {"Scandinavia", "SCA"},
    };
    std::string out;
    size_t at = 0;
    while (at < region.size()) {
        size_t comma = region.find(',', at);
        if (comma == std::string::npos) comma = region.size();
        std::string word = region.substr(at, comma - at);
        while (!word.empty() && word[0] == ' ') word.erase(0, 1);
        const char* code = nullptr;
        for (const auto& n : kNames)
            if (word == n[0]) code = n[1];
        if (!out.empty()) out += "/";
        out += code ? code : word.substr(0, 3);
        at = comma + 1;
    }
    return out;
}

// Called by the view each frame with the selected game; requests the art once
// the selection has been still for a moment (scrolling fast does not request each row).
void chooseArt(Ui& ui, const ArtIndex::Entry* entry, DWORD now)
{
    if (entry != ui.selectedArt) {
        ui.selectedArt = entry;
        ui.selectedSince = now;
        ui.artRequested = false;
    }
    if (!ui.artRequested && now - ui.selectedSince > 180) {
        Art::want(entry);
        ui.artRequested = true;
    }
}

void adoptArt(Ui& ui)
{
    Art::Pixels px;
    while (Art::take(px)) {
        if (px.entry == ui.selectedArt) {
            if (px.kind == Art::kCover) {
                Gfx::freeImage(&ui.cover);
                Gfx::createImage(px.rgba, px.width, px.height, &ui.cover, 512);
                ui.coverFor = px.entry;
            } else {
                // The old one fades out; the new one appears on top.
                Gfx::freeImage(&ui.fading.image);
                ui.fading = ui.background;
                ui.background = Layer();
                Gfx::createImage(px.rgba, px.width, px.height, &ui.background.image, 640);
                ui.background.entry = px.entry;
            }
        }
        ImageDecode::release(px.rgba);
    }
}

void animateBackground(Ui& ui, float dt)
{
    const float speed = dt * 4;   // ~0.25 s
    const bool current = ui.background.entry && ui.background.entry == ui.selectedArt;
    ui.background.alpha += current ? speed : -speed;
    ui.background.alpha = ui.background.alpha < 0 ? 0 : ui.background.alpha > 1 ? 1 : ui.background.alpha;
    ui.fading.alpha -= speed;
    if (ui.fading.alpha <= 0 && ui.fading.image.texture) {
        Gfx::freeImage(&ui.fading.image);
        ui.fading = Layer();
    }
}

void drawLayer(const Layer& layer)
{
    if (!layer.image.texture || layer.alpha <= 0) return;
    // Cropped to 4:3 and darkened so the list stays readable.
    const float aspect = float(layer.image.width) / layer.image.height;
    const float keep = aspect > 4.0f / 3.0f ? (4.0f / 3.0f) / aspect : 1, u0 = (1 - keep) / 2;
    Gfx::image(layer.image, 0, 0, Gfx::kWidth, Gfx::kHeight, Gfx::alpha(0xFF5A5A5A, layer.alpha), u0, 0, u0 + keep, 1);
}

void drawBackground(const Ui& ui)
{
    Gfx::rect(0, 0, Gfx::kWidth, Gfx::kHeight, 0xFF0F2A14, 0xFF050E07);
    Gfx::glow(Gfx::kWidth, Gfx::kHeight, 420, 300, 0x301F9F2F);
    drawLayer(ui.fading);
    drawLayer(ui.background);
    if (ui.background.alpha > 0 || ui.fading.alpha > 0)
        Gfx::rect(0, 0, Gfx::kWidth, Gfx::kHeight, 0x40000000, 0xD0000000);
}

// Cover and game details on the right.
void drawDetails(const Ui& ui, float top, const char* title, const char* region, const char* sizeText,
                 const ArtIndex::Entry* art)
{
    const float x = Gfx::kWidth - kMargin - kCoverW;
    Gfx::rect(x - 1, top - 1, kCoverW + 2, kCoverH + 2, 0x60FFFFFF, 0x60FFFFFF);
    if (ui.cover.texture && ui.coverFor == art && art) {
        Gfx::image(ui.cover, x, top, kCoverW, kCoverH);
    } else {
        // No cover (yet or ever): a box with the name.
        Gfx::rect(x, top, kCoverW, kCoverH, 0xFF1C3A22, 0xFF0B160D);
        wrap(Gfx::kLabel, title, x + 10, top + 14, kCoverW - 20, 5, 0xC0FFFFFF);
        if (art && art->thumbnail[0])
            Gfx::text(Gfx::kSmall, tr(Msg::LoadingCover), x + 10, top + kCoverH - 26, kTextDim);
    }
    float y = top + kCoverH + 8;
    y = wrap(Gfx::kLabel, title, x, y, kCoverW, 2, kText);
    if (region && region[0]) y = wrap(Gfx::kSmall, region, x, y, kCoverW, 2, kTextDim);
    if (sizeText && sizeText[0]) {
        Gfx::text(Gfx::kSmall, sizeText, x, y, kTextDim);
        y += Gfx::lineHeight(Gfx::kSmall);
    }
    if (art && art->titleId[0]) {
        char id[32];
        _snprintf(id, sizeof(id), "ID %s", art->titleId);
        Gfx::text(Gfx::kSmall, id, x, y, kTextFaint);
    }
}

void drawScrollbar(float top, int visible, int count, int scroll)
{
    if (count <= visible) return;
    const float trackH = visible * kRowHeight;
    const float thumbH = trackH * visible / count < 12 ? 12 : trackH * visible / count;
    const float thumbY = top + (trackH - thumbH) * scroll / (count - visible);
    Gfx::rect(kListRight + 4, thumbY, 2, thumbH, kTextDim, kTextDim);
}

void moveCursor(Cursor& c, unsigned pressed, int count, int visible)
{
    if (count <= 0) {
        c.selected = c.scroll = 0;
        return;
    }
    if (pressed & kDown) ++c.selected;
    if (pressed & kUp) --c.selected;
    if (pressed & kPageDown) c.selected += visible;
    if (pressed & kPageUp) c.selected -= visible;
    if (c.selected >= count) c.selected = count - 1;
    if (c.selected < 0) c.selected = 0;
    if (c.selected < c.scroll) c.scroll = c.selected;
    if (c.selected >= c.scroll + visible) c.scroll = c.selected - visible + 1;
    if (c.scroll > count - visible) c.scroll = count - visible > 0 ? count - visible : 0;
}

// "Downloading 45%" while an install runs; false when none does.
bool shortProgress(const Installer::Progress& p, char* out, int size)
{
    const int percent = p.total > 0 ? int(double(p.done) * 100 / double(p.total)) : 0;
    if (p.phase == Installer::Phase::Downloading) _snprintf(out, size, tr(Msg::QueueDownloading), percent);
    else if (p.phase == Installer::Phase::Installing) _snprintf(out, size, tr(Msg::QueueInstalling), percent);
    else if (p.phase == Installer::Phase::Starting) _snprintf(out, size, "%s", tr(Msg::QueueStarting));
    else return false;
    out[size - 1] = 0;
    return true;
}

// "Downloading 45%  -  3 in the queue  -  2.4 MB/s  -  12:30 left  -  all within 1:05:00".
// Empty while nothing is queued.
std::string queueStatus()
{
    // The copy step reports no speed: the waiting downloads are estimated at the last one.
    static float s_downloadSpeed;
    const Installer::Progress p = Installer::progress();
    if (p.phase == Installer::Phase::Downloading && p.speed > 0) s_downloadSpeed = p.speed;
    const DownloadQueue::Pending pending = g_queue.pending();
    char part[96];
    std::string line;
    const auto add = [&line](const char* text) {
        if (!line.empty()) line += "  -  ";
        line += text;
    };
    if (shortProgress(p, part, sizeof(part))) {
        add(part);
    } else if (pending.games > 0 && !Session::loggedIn()) {
        add(tr(Msg::QueueWaitsForSignIn));
    }
    if (pending.games > 0) {
        _snprintf(part, sizeof(part), tr(Msg::QueueCount), pending.games);
        add(part);
    }
    const bool downloading = p.phase == Installer::Phase::Downloading;
    if (downloading && p.speed > 0) {
        _snprintf(part, sizeof(part), "%.1f MB/s", p.speed / (1024 * 1024));
        add(part);
    }
    // ZIP bytes left of the current game; none while the download's total is unknown.
    std::optional<long long> left;
    if (downloading && p.total >= 0) left = p.total > p.done ? p.total - p.done : 0;
    else if (!downloading) left = 0;   // copying: no download left
    if (const auto game = downloading && left ? Eta::remaining(*left, p.speed) : std::nullopt) {
        _snprintf(part, sizeof(part), tr(Msg::HeaderEtaGame), Eta::clock(*game).c_str());
        add(part);
    }
    if (pending.waitingZipBytes > 0 && left) {
        if (const auto all = Eta::remaining(*left + pending.waitingZipBytes, s_downloadSpeed)) {
            _snprintf(part, sizeof(part), tr(Msg::HeaderEtaAll), Eta::clock(*all).c_str());
            add(part);
        }
    }
    return line;
}

void drawHeader(const Ui& ui)
{
    const float w = Gfx::text(Gfx::kTitle, "Classic Xbox Store", kMargin, 8, kText);
    const char* section = ui.view == View::Store       ? tr(Msg::SectionStore)
                          : ui.view == View::Installed ? tr(Msg::SectionInstalled)
                          : ui.view == View::Queue     ? tr(Msg::SectionQueue)
                          : ui.view == View::Settings   ? tr(Msg::SectionSettings)
                                                       : tr(Msg::SectionNetwork);
    Gfx::text(Gfx::kBody, section, kMargin + w + 14, 16, kGreen);
    char status[200];
    fit(Gfx::kSmall, queueStatus().c_str(), Gfx::kWidth - kMargin * 2, status, sizeof(status));
    Gfx::text(Gfx::kSmall, status, kMargin, kStatusY, kTextDim);

    // Network and archive.org on the right, like the temperature in PKGi.
    char line[160];
    unsigned long color = kTextDim;
    if (g_net == NetState::Starting || g_archive == ArchiveState::Waiting) {
        _snprintf(line, sizeof(line), tr(Msg::Connecting));
    } else if (g_archive == ArchiveState::Checking) {
        _snprintf(line, sizeof(line), tr(Msg::LookingForArchive), g_ip);
    } else if (g_archive == ArchiveState::Ok) {
        _snprintf(line, sizeof(line), tr(Msg::JoinedPair), g_ip, g_archiveText);
        color = kGreen;
    } else {
        _snprintf(line, sizeof(line), "%s", g_archiveText);
        color = kRed;
    }
    char fitted[160];
    fit(Gfx::kSmall, line, 250, fitted, sizeof(fitted));
    Gfx::textRight(Gfx::kSmall, fitted, Gfx::kWidth - kMargin, 16, color);
    rule(kRuleTop);
}

// Controller button: a small colored circle with the letter, and its action.
float hint(float x, float y, const char* button, unsigned long color, const char* action)
{
    // A circle for A, B, X, Y; a wider pill for "Back" or "Start".
    const float cy = y + Gfx::lineHeight(Gfx::kBody) / 2;
    const float textW = Gfx::textWidth(Gfx::kSmall, button);
    const float w = textW + 10 > 16 ? textW + 10 : 16;
    Gfx::roundRect(x, cy - 8, w, 16, 8, color, Gfx::mix(color, 0xFF000000, 0.35f));
    Gfx::textCenter(Gfx::kSmall, button, x + w / 2, cy - Gfx::lineHeight(Gfx::kSmall) / 2, 0xFFFFFFFF);
    return x + w + 6 + Gfx::text(Gfx::kBody, action, x + w + 6, y, kText) + 16;
}

void drawFooter(const Ui& ui, const char* left)
{
    rule(kRuleBottom);
    const float y = 414;
    char fitted[96];
    fit(Gfx::kBody, left, 150, fitted, sizeof(fitted));
    Gfx::text(Gfx::kBody, fitted, kMargin, y, kText);

    float x = 150;
    if (ui.view == View::Network && ui.proxyPanel) {
        x = 110;
        if (Route::state() != Route::State::Searching) x = hint(x, y, "A", 0xFF3FB53F, tr(Msg::HintSearch));
        if (Settings::proxyCount() > 0)
            x = hint(x, y, "Y", 0xFFE0B419, Settings::proxyOn() ? tr(Msg::HintTurnOff) : tr(Msg::HintTurnOn));
        hint(x, y, "B", 0xFFD03A3A, tr(Msg::HintBack));
        return;
    } else if (ui.view == View::Network) {
        x = 110;
        x = hint(x, y, "A", 0xFF3FB53F, tr(Msg::HintTest));
        x = hint(x, y, "Y", 0xFFE0B419, tr(Msg::HintProxies));
        hint(x, y, "B", 0xFFD03A3A, tr(Msg::HintBack));
        return;
    } else if (ui.view == View::Settings) {
        x = 110;
        if (Session::loginState() != Session::Login::Working) x = hint(x, y, "A", 0xFF3FB53F, tr(Msg::HintSignIn));
        if (Session::source() == Session::Source::Console) x = hint(x, y, "X", 0xFF2F6FD0, tr(Msg::HintSignOut));
        x = hint(x, y, "Y", 0xFFE0B419, tr(Msg::HintLanguage));
        hint(x, y, "B", 0xFFD03A3A, tr(Msg::HintBack));
        return;
    } else {
        // Y goes on to the next view; B leads back to the store and is not shown, so the row fits.
        if (ui.view == View::Store) x = hint(x, y, "A", 0xFF3FB53F, tr(Msg::HintInstall));
        if (ui.view == View::Installed && g_drivesReady) {
            int count = 0;
            const Drives::Game* games = Drives::games(&count);
            if (ui.installed.selected < count && !games[ui.installed.selected].image)
                x = hint(x, y, "A", 0xFF3FB53F, tr(Msg::HintOpen));
        }
        if (ui.view == View::Queue && !g_queue.entries().empty())
            x = hint(x, y, "A", 0xFF3FB53F, tr(Msg::HintOptions));
        x = hint(x, y, "Y", 0xFFE0B419,
                 ui.view == View::Store ? tr(Msg::HintInstalled)
                 : ui.view == View::Installed ? tr(Msg::HintQueue)
                                              : tr(Msg::HintStore));
        x = hint(x, y, "X", 0xFF2F6FD0, tr(Msg::HintNetwork));
        x = hint(x, y, "Start", 0xFF707070, tr(Msg::HintSettings));
    }
    if (ui.view == View::Store) x = hint(x, y, "Back", 0xFF707070, tr(Msg::HintExit));

    // Free space of each present drive.
    char space[96] = "";
    if (g_drivesReady) {
        const Drives::Drive* d = Drives::drives();
        for (int i = 0; i < Drives::kDriveCount; ++i) {
            if (!d[i].present) continue;
            char gb[24], part[32];
            formatSize(static_cast<long long>(d[i].freeBytes), gb, sizeof(gb));
            _snprintf(part, sizeof(part), "%s%c: %s", space[0] ? "  " : "", d[i].letter, gb);
            part[sizeof(part) - 1] = 0;
            strcat(space, part);
        }
    }
    // Only if it fits: the buttons come first.
    if (x + Gfx::textWidth(Gfx::kSmall, space) < Gfx::kWidth - kMargin)
        Gfx::textRight(Gfx::kSmall, space, Gfx::kWidth - kMargin, y + 2, kTextDim);
}

void syncCatalog(Ui& ui)
{
    const long version = Catalog::version();
    if (ui.shownLetter == ui.letter && version == ui.version) return;
    if (ui.shownLetter != ui.letter) {
        ui.store = Cursor();
        std::vector<Catalog::Game> unused;
        std::string message;
        if (Catalog::snapshot(ui.letter, unused, message) == Catalog::State::Empty) Catalog::request(ui.letter);
    }
    ui.state = Catalog::snapshot(ui.letter, ui.games, ui.message);
    ui.version = version;
    ui.shownLetter = ui.letter;
}

void drawLetters(const Ui& ui)
{
    const float step = (Gfx::kWidth - kMargin * 2) / Catalog::kLetterCount;
    for (int i = 0; i < Catalog::kLetterCount; ++i) {
        const float cx = kMargin + step * (i + 0.5f);
        const bool current = i == ui.letter;
        Gfx::textCenter(current ? Gfx::kLabel : Gfx::kSmall, Catalog::letterLabel(i), cx, kLettersY + (current ? 0 : 2),
                        current ? kGreen : kTextDim);
        if (current) Gfx::rect(cx - 6, kLettersY + 21, 12, 2, kGreen, kGreen);
    }
}

const int kStoreRows = 14;

void drawStore(Ui& ui, DWORD now)
{
    drawLetters(ui);
    const float textY = (kRowHeight - Gfx::lineHeight(Gfx::kBody)) / 2;
    const int count = static_cast<int>(ui.games.size());
    if (count == 0) {
        chooseArt(ui, nullptr, now);
        const char* text = ui.state == Catalog::State::Failed ? ui.message.c_str() : tr(Msg::LoadingList);
        Gfx::text(Gfx::kBody, text, kMargin + 8, kListTopStore + textY,
                  ui.state == Catalog::State::Failed ? kRed : kTextDim);
        return;
    }
    for (int i = 0; i < kStoreRows && ui.store.scroll + i < count; ++i) {
        const int index = ui.store.scroll + i;
        const Catalog::Game& g = ui.games[index];
        const float y = kListTopStore + i * kRowHeight;
        const bool selected = index == ui.store.selected;
        if (selected) Gfx::rect(kMargin, y, kListRight - kMargin, kRowHeight, kSelected, kSelected);
        char size[24];
        formatSize(g.size, size, sizeof(size));
        const float sizeW = Gfx::textWidth(Gfx::kSmall, size);
        const std::string region = shortRegion(g.region);
        const float regionX = kListRight - 8 - sizeW - 12 - Gfx::textWidth(Gfx::kSmall, region.c_str());
        char name[96];
        fit(Gfx::kBody, g.title.c_str(), regionX - kMargin - 20, name, sizeof(name));
        Gfx::text(Gfx::kBody, name, kMargin + 8, y + textY, selected ? 0xFFFFFFFF : kTextList);
        const float smallY = y + (kRowHeight - Gfx::lineHeight(Gfx::kSmall)) / 2;
        Gfx::text(Gfx::kSmall, region.c_str(), regionX, smallY, selected ? kText : kTextDim);
        Gfx::textRight(Gfx::kSmall, size, kListRight - 8, smallY, selected ? kText : kTextDim);
    }
    drawScrollbar(kListTopStore, kStoreRows, count, ui.store.scroll);

    const Catalog::Game& g = ui.games[ui.store.selected];
    chooseArt(ui, g.art, now);
    char size[24];
    formatSize(g.size, size, sizeof(size));
    drawDetails(ui, kListTopStore, g.title.c_str(), g.region.c_str(), size, g.art);
}

const int kInstalledRows = 15;

void drawInstalled(Ui& ui, DWORD now)
{
    const float textY = (kRowHeight - Gfx::lineHeight(Gfx::kBody)) / 2;
    if (!g_drivesReady) {
        chooseArt(ui, nullptr, now);
        Gfx::text(Gfx::kBody, tr(Msg::LookingForGames), kMargin + 8, kListTopInstalled + textY, kTextDim);
        return;
    }
    int count = 0;
    const Drives::Game* games = Drives::games(&count);
    if (count == 0) {
        chooseArt(ui, nullptr, now);
        Gfx::text(Gfx::kBody, tr(Msg::NoGamesFound), kMargin + 8, kListTopInstalled + textY,
                  kTextDim);
        return;
    }
    // List rows: a header before the games and another before the
    // applications (sorted: games first, then apps).
    const int kGamesHeader = -1, kAppsHeader = -2;
    std::vector<int> rows;
    int gameCount = 0, appCount = 0, selectedRow = 0;
    for (int i = 0; i < count; ++i) (games[i].app ? appCount : gameCount)++;
    for (int i = 0; i < count; ++i) {
        if (i == 0 && !games[i].app) rows.push_back(kGamesHeader);
        if (games[i].app && (i == 0 || !games[i - 1].app)) rows.push_back(kAppsHeader);
        if (i == ui.installed.selected) selectedRow = static_cast<int>(rows.size());
        rows.push_back(i);
    }
    const int rowCount = static_cast<int>(rows.size());
    // Keep the selected row visible (and its header above, if it fits).
    int& scroll = ui.installedRowScroll;
    if (selectedRow - 1 < scroll) scroll = selectedRow > 0 && rows[selectedRow - 1] < 0 ? selectedRow - 1 : selectedRow;
    if (selectedRow >= scroll + kInstalledRows) scroll = selectedRow - kInstalledRows + 1;
    if (scroll > rowCount - kInstalledRows) scroll = rowCount - kInstalledRows > 0 ? rowCount - kInstalledRows : 0;
    if (scroll < 0) scroll = 0;

    for (int i = 0; i < kInstalledRows && scroll + i < rowCount; ++i) {
        const int row = rows[scroll + i];
        const float y = kListTopInstalled + i * kRowHeight;
        if (row < 0) {
            // Section header, with a thin line to the edge.
            char label[48];
            _snprintf(label, sizeof(label), "%s  (%d)", row == kGamesHeader ? tr(Msg::GamesHeader) : tr(Msg::ApplicationsHeader),
                      row == kGamesHeader ? gameCount : appCount);
            const float w = Gfx::text(Gfx::kLabel, label, kMargin + 8, y + (kRowHeight - Gfx::lineHeight(Gfx::kLabel)) / 2,
                                      kGreen);
            Gfx::rect(kMargin + 18 + w, y + kRowHeight / 2, kListRight - kMargin - 26 - w, 1, kRule, kRule);
            continue;
        }
        const Drives::Game& g = games[row];
        const bool selected = row == ui.installed.selected;
        if (selected) Gfx::rect(kMargin, y, kListRight - kMargin, kRowHeight, kSelected, kSelected);
        char drive[4] = {g.drive, ':', 0};
        Gfx::text(Gfx::kBody, drive, kMargin + 8, y + textY, selected ? kText : kTextDim);
        const float tag = g.image ? Gfx::textWidth(Gfx::kSmall, "XISO") + 12 : 0;
        char name[64];
        fit(Gfx::kBody, g.name, kListRight - kMargin - 56 - tag, name, sizeof(name));
        Gfx::text(Gfx::kBody, name, kMargin + 40, y + textY, selected ? 0xFFFFFFFF : kTextList);
        if (g.image)
            Gfx::textRight(Gfx::kSmall, "XISO", kListRight - 8, y + (kRowHeight - Gfx::lineHeight(Gfx::kSmall)) / 2,
                           kTextDim);
    }
    drawScrollbar(kListTopInstalled, kInstalledRows, rowCount, scroll);

    // The folder is usually named like the ZIP, so its art can be found.
    const Drives::Game& g = games[ui.installed.selected];
    const ArtIndex::Entry* art = ArtIndex::find(g.name);
    chooseArt(ui, art, now);
    std::string title, region;
    const char* paren = strstr(g.name, " (");
    title.assign(g.name, paren ? paren - g.name : strlen(g.name));
    char where[96];
    _snprintf(where, sizeof(where), tr(Msg::OnDrive), g.drive);
    if (g.image) {
        const size_t used = strlen(where);
        _snprintf(where + used, sizeof(where) - used, " %s", tr(Msg::IsoOpenFromDashboard));
        where[sizeof(where) - 1] = 0;
    }
    drawDetails(ui, kListTopInstalled, title.c_str(), paren ? paren + 1 : "", where, art);
}

// Last relevant log lines (T:\cxs_log.txt) from `y` down to the footer.
// Lines for each web request (http: GET, TLS...) stay in the file only.
void drawRecentLog(float y)
{
    char lines[16][128];
    const int n = Log::recent(lines, 16);
    const char* keep[16];
    int kept = 0;
    for (int i = 0; i < n; ++i)
        if (!strstr(lines[i], "] http:")) keep[kept++] = lines[i];
    const int room = static_cast<int>((kRuleBottom - 6 - y - 18) / 17);
    if (kept == 0 || room <= 0) return;
    Gfx::text(Gfx::kSmall, tr(Msg::LogPath), kMargin + 8, y, kTextDim);
    y += 18;
    for (int i = kept > room ? kept - room : 0; i < kept; ++i, y += 17) {
        char fitted[140];
        fit(Gfx::kSmall, keep[i], Gfx::kWidth - kMargin * 2 - 16, fitted, sizeof(fitted));
        Gfx::text(Gfx::kSmall, fitted, kMargin + 8, y, kTextFaint);
    }
}

// Stored proxy, on the title line of the Network view.
void drawProxyStatus(float y)
{
    char line[96];
    if (Settings::proxyCount() == 0) _snprintf(line, sizeof(line), tr(Msg::ProxiesNone));
    else if (Settings::proxyCount() == 1)
        _snprintf(line, sizeof(line), "Proxy: %s (%s)", Settings::proxyAt(0), Settings::proxyOn() ? tr(Msg::ProxyStateOn) : tr(Msg::ProxyStateOff));
    else
        _snprintf(line, sizeof(line), tr(Msg::ProxiesSummary), Settings::proxyCount(), Settings::proxyAt(0),
                  Settings::proxyOn() ? tr(Msg::ProxiesStateOn) : tr(Msg::ProxiesStateOff));
    Gfx::textRight(Gfx::kSmall, line, Gfx::kWidth - kMargin - 8, y, Settings::proxyOn() ? kGreen : kTextDim);
}

// Result of the proxy search (Y). Returns the y below it.
float drawRoute()
{
    const float textY = (kRowHeight - Gfx::lineHeight(Gfx::kBody)) / 2;
    const float top = kListTopInstalled;
    Gfx::text(Gfx::kLabel, "Proxies", kMargin + 8, top + textY, kText);
    drawProxyStatus(top + textY + 2);
    float y = top + kRowHeight + 4;
    if (Route::state() == Route::State::Idle) {
        // Not searched yet in this session: the stored list.
        if (Settings::proxyCount() == 0) {
            Gfx::text(Gfx::kBody, tr(Msg::NoSavedProxies), kMargin + 8, y + textY, kTextDim);
            return y + kRowHeight + 8;
        }
        for (int i = 0; i < Settings::proxyCount(); ++i, y += kRowHeight) {
            Gfx::text(Gfx::kBody, Settings::proxyAt(i), kMargin + 8, y + textY, kTextList);
            Gfx::textRight(Gfx::kBody, i == 0 ? tr(Msg::ProxySavedBest) : tr(Msg::ProxySaved), Gfx::kWidth - kMargin - 8,
                           y + textY, Settings::proxyOn() ? kGreen : kTextDim);
        }
        Gfx::text(Gfx::kSmall,
                  Settings::proxyOn() ? tr(Msg::ProxiesOnHelp)
                                      : tr(Msg::ProxiesOffHelp),
                  kMargin + 8, y + 4, kTextDim);
        return y + 26;
    }
    Route::Result results[Route::kMaxResults];
    char message[160];
    const int count = Route::results(results, message, sizeof(message));
    for (int i = 0; i < count; ++i, y += kRowHeight) {
        Gfx::text(Gfx::kBody, results[i].label, kMargin + 8, y + textY, kTextList);
        char speed[48];
        if (!results[i].done) _snprintf(speed, sizeof(speed), tr(Msg::ProxyTesting));
        else if (results[i].speed > 0) _snprintf(speed, sizeof(speed), tr(Msg::ProxySpeed), results[i].speed);
        else _snprintf(speed, sizeof(speed), tr(Msg::ProxyNotWorking));
        Gfx::textRight(Gfx::kBody, speed, Gfx::kWidth - kMargin - 8, y + textY,
                       !results[i].done ? kTextDim : results[i].speed > 0 ? kGreen : kRed);
    }
    char fitted[160];
    fit(Gfx::kSmall, message, Gfx::kWidth - kMargin * 2 - 16, fitted, sizeof(fitted));
    Gfx::text(Gfx::kSmall, fitted, kMargin + 8, y + 4, Route::state() == Route::State::Done ? kText : kTextDim);
    return y + 26;
}

float drawProbes()
{
    const float textY = (kRowHeight - Gfx::lineHeight(Gfx::kBody)) / 2;
    const float top = kListTopInstalled;
    Gfx::text(Gfx::kLabel, tr(Msg::NetworkDiagnostics), kMargin + 8, top + textY, kText);
    drawProxyStatus(top + textY + 2);
    const int count = g_probeCount;
    if (count == 0) {
        Gfx::text(Gfx::kBody, g_testRunning ? tr(Msg::Testing) : tr(Msg::PressAToTest), kMargin + 8,
                  top + kRowHeight + textY, kTextDim);
        return top + kRowHeight * 2 + 8;
    }
    for (int i = 0; i < count; ++i) {
        const Probe& p = g_probes[i];
        const float y = top + (i + 1) * kRowHeight + 4;
        Gfx::text(Gfx::kBody, p.label, kMargin + 8, y + textY, kTextList);
        unsigned long color = kTextDim;
        const char* result = p.result;
        if (p.state == ProbeState::Pending) result = tr(Msg::ProxyTesting);
        else if (p.state == ProbeState::Ok) color = kGreen;
        else if (p.state == ProbeState::Failed) color = kRed;
        else color = kText;
        char fitted[96];
        fit(Gfx::kBody, result, 360, fitted, sizeof(fitted));
        Gfx::textRight(Gfx::kBody, fitted, Gfx::kWidth - kMargin - 8, y + textY, color);
    }
    return top + (count + 1) * kRowHeight + 12;
}

void drawSettings(const Ui& ui)
{
    const float x = kMargin + 8;
    float y = kListTopInstalled + 6;
    Gfx::text(Gfx::kTitle, tr(Msg::AccountTitle), x, y, kText);
    y += 40;
    if (Session::loggedIn()) {
        char line[160];
        _snprintf(line, sizeof(line), tr(Msg::SignedInAs), Session::user()[0] ? Session::user() : tr(Msg::NoUserName));
        Gfx::text(Gfx::kBody, line, x, y, kGreen);
        y += 24;
        Gfx::text(Gfx::kSmall,
                  Session::source() == Session::Source::Console ? tr(Msg::SignedInHere)
                                                                : tr(Msg::SessionCopiedFromPc),
                  x, y, kTextDim);
    } else {
        Gfx::text(Gfx::kBody, tr(Msg::NotSignedIn), x, y, kRed);
    }
    y += 40;
    wrap(Gfx::kSmall,
         tr(Msg::SignInHelp),
         x, y, Gfx::kWidth - kMargin * 2 - 16, 3, kTextDim);
    y += 60;
    if (g_ip[0]) {
        char web[96];
        _snprintf(web, sizeof(web), tr(Msg::SignInFromBrowser), g_ip);
        Gfx::text(Gfx::kSmall, web, x, y, kTextDim);
        y += 30;
    }
    char language[96];
    _snprintf(language, sizeof(language), tr(Msg::LanguageLine), Lang::name(Lang::current()));
    Gfx::text(Gfx::kBody, language, x, y, kText);
    y += 26;
    char format[128];
    _snprintf(format, sizeof(format), tr(Msg::InstallFormatLine),
              Settings::installFormat() == Settings::InstallFormat::Xiso ? tr(Msg::FormatXiso) : tr(Msg::FormatFiles));
    Gfx::text(Gfx::kBody, format, x, y, kText);
    y += 34;
    const Session::Login state = Session::loginState();
    if (state != Session::Login::Idle)
        Gfx::text(Gfx::kBody, Session::loginMessage(), x, y,
                  state == Session::Login::Ok ? kGreen : state == Session::Login::Failed ? kRed : kText);
    if (ui.accountStep > 0) ui.keyboard.draw();
}

// Drive with the most free space (among those present), to suggest it.
char bestDrive()
{
    char best = 'E';
    unsigned long long most = 0;
    if (!g_drivesReady) return best;
    const Drives::Drive* d = Drives::drives();
    for (int i = 0; i < Drives::kDriveCount; ++i)
        if (d[i].present && d[i].freeBytes > most) {
            most = d[i].freeBytes;
            best = d[i].letter;
        }
    return best;
}

// Next present drive, forward or backward.
char cycleDrive(char current, int step)
{
    if (!g_drivesReady) return current;
    const Drives::Drive* d = Drives::drives();
    int index = 0;
    for (int i = 0; i < Drives::kDriveCount; ++i)
        if (d[i].letter == current) index = i;
    for (int n = 0; n < Drives::kDriveCount; ++n) {
        index = (index + step + Drives::kDriveCount) % Drives::kDriveCount;
        if (d[index].present) return d[index].letter;
    }
    return current;
}

unsigned long long driveFree(char letter)
{
    if (!g_drivesReady) return 0;
    const Drives::Drive* d = Drives::drives();
    for (int i = 0; i < Drives::kDriveCount; ++i)
        if (d[i].letter == letter && d[i].present) return d[i].freeBytes;
    return 0;
}

void panel(float x, float y, float w, float h)
{
    Gfx::rect(0, 0, Gfx::kWidth, Gfx::kHeight, 0xA0000000, 0xA0000000);
    Gfx::rect(x - 1, y - 1, w + 2, h + 2, kRule, kRule);
    Gfx::rect(x, y, w, h, 0xF0102414, 0xF0060E08);
}

void drawConfirm(const Ui& ui)
{
    const float x = 100, y = 120, w = Gfx::kWidth - 200, h = 230;
    panel(x, y, w, h);
    const Catalog::Game& g = ui.confirmGame;
    float ty = y + 16;
    Gfx::text(Gfx::kSmall, tr(Msg::InstallTitle), x + 20, ty, kGreen);
    ty += 20;
    ty = wrap(Gfx::kTitle, g.title.c_str(), x + 20, ty, w - 40, 2, kText);
    ty += 6;

    char line[160], size[24], freeText[24];
    formatSize(g.size, size, sizeof(size));
    _snprintf(line, sizeof(line), tr(Msg::GameSize), g.region.c_str(), size);
    Gfx::text(Gfx::kSmall, line, x + 20, ty, kTextDim);
    ty += 28;

    formatSize(static_cast<long long>(driveFree(ui.confirmDrive)), freeText, sizeof(freeText));
    _snprintf(line, sizeof(line), tr(Msg::TargetDrive), ui.confirmDrive, freeText);
    Gfx::text(Gfx::kBody, line, x + 20, ty, kText);
    ty += 24;
    if (Session::loggedIn()) {
        _snprintf(line, sizeof(line), tr(Msg::ArchiveSession), Session::user()[0] ? Session::user() : tr(Msg::Yes));
        Gfx::text(Gfx::kSmall, line, x + 20, ty, kTextDim);
    } else {
        wrap(Gfx::kSmall, tr(Msg::NotSignedInStartHere), x + 20, ty,
             w - 40, 2, kRed);
    }

    const float hy = y + h - 34;
    float hx = hint(x + 20, hy, "A", 0xFF3FB53F, tr(Msg::HintInstall));
    hint(hx, hy, "B", 0xFFD03A3A, tr(Msg::HintCancel));
}

const int kQueueRows = 7;
const float kQueueRowHeight = 42;

// Second line of a queue row.
void entryStatus(const DownloadQueue::Entry& e, const Installer::Progress& p, char* out, int size,
                 unsigned long* color)
{
    *color = kTextDim;
    switch (e.state) {
    case DownloadQueue::State::Waiting:
        _snprintf(out, size, "%s", tr(Msg::QueueWaiting));
        break;
    case DownloadQueue::State::Pausing:
        _snprintf(out, size, "%s", tr(Msg::QueuePausing));
        break;
    case DownloadQueue::State::Paused:
        _snprintf(out, size, "%s", tr(Msg::Paused));
        break;
    case DownloadQueue::State::Failed:
        _snprintf(out, size, "%s", e.failure.value_or("").c_str());
        *color = kRed;
        break;
    case DownloadQueue::State::Active: {
        *color = kText;
        char head[64];
        if (!shortProgress(p, head, sizeof(head))) _snprintf(head, sizeof(head), "%s", tr(Msg::QueueStarting));
        if (p.phase == Installer::Phase::Downloading && p.speed > 0 && p.total > 0) {
            const int seconds = int((p.total - p.done) / p.speed);
            char eta[48];
            if (seconds >= 3600) _snprintf(eta, sizeof(eta), tr(Msg::TimeLeftHours), seconds / 3600, seconds / 60 % 60);
            else _snprintf(eta, sizeof(eta), tr(Msg::TimeLeftMinutes), seconds / 60 + 1);
            _snprintf(out, size, "%s  -  %.1f MB/s%s", head, p.speed / (1024 * 1024), eta);
        } else {
            _snprintf(out, size, "%s", head);
        }
        break;
    }
    }
    out[size - 1] = 0;
}

void drawQueue(Ui& ui, const Installer::Progress& p, DWORD now)
{
    const std::vector<DownloadQueue::Entry>& entries = g_queue.entries();
    const int count = static_cast<int>(entries.size());
    if (count == 0) {
        chooseArt(ui, nullptr, now);
        wrap(Gfx::kBody, tr(Msg::QueueEmpty), kMargin + 8, kListTopInstalled + 8, kListRight - kMargin - 16, 3, kTextDim);
        return;
    }
    if (ui.queue.selected >= count) ui.queue.selected = count - 1;
    moveCursor(ui.queue, 0, count, kQueueRows);   // keeps the selection visible after removals
    for (int i = 0; i < kQueueRows && ui.queue.scroll + i < count; ++i) {
        const int index = ui.queue.scroll + i;
        const DownloadQueue::Entry& e = entries[index];
        const float y = kListTopInstalled + i * kQueueRowHeight;
        const bool selected = index == ui.queue.selected;
        if (selected) Gfx::rect(kMargin, y, kListRight - kMargin, kQueueRowHeight - 2, kSelected, kSelected);
        char name[96], line[160], fitted[160];
        fit(Gfx::kBody, e.game.title.c_str(), kListRight - kMargin - 50, name, sizeof(name));
        Gfx::text(Gfx::kBody, name, kMargin + 8, y + 3, selected ? 0xFFFFFFFF : kTextList);
        char drive[4] = {e.drive, ':', 0, 0};
        Gfx::textRight(Gfx::kSmall, drive, kListRight - 8, y + 5, kTextDim);
        unsigned long color;
        entryStatus(e, p, line, sizeof(line), &color);
        fit(Gfx::kSmall, line, kListRight - kMargin - 16, fitted, sizeof(fitted));
        Gfx::text(Gfx::kSmall, fitted, kMargin + 8, y + 22, color);
        if (e.state == DownloadQueue::State::Active && p.total > 0) {
            const float barX = kMargin + 8, barW = kListRight - kMargin - 16, barY = y + kQueueRowHeight - 6;
            const float fraction = float(double(p.done) / double(p.total));
            Gfx::rect(barX, barY, barW, 2, 0x30FFFFFF, 0x30FFFFFF);
            Gfx::rect(barX, barY, barW * (fraction < 1 ? fraction : 1), 2, kGreen, kGreen);
        }
    }
    if (count > kQueueRows) {
        const float trackH = kQueueRows * kQueueRowHeight;
        const float thumbH = trackH * kQueueRows / count;
        const float thumbY = kListTopInstalled + (trackH - thumbH) * ui.queue.scroll / (count - kQueueRows);
        Gfx::rect(kListRight + 4, thumbY, 2, thumbH, kTextDim, kTextDim);
    }

    // Where the time goes in the running download: shown for any selection.
    float y = kListTopInstalled + kQueueRows * kQueueRowHeight + 4;
    char route[96] = "";
    if (p.route[0]) _snprintf(route, sizeof(route), tr(Msg::RouteLine), p.route);
    route[sizeof(route) - 1] = 0;
    const char* lines[2] = {p.detail, route};
    for (const char* text : lines) {
        if (p.phase != Installer::Phase::Downloading || !text[0]) continue;
        char fitted[140];
        fit(Gfx::kSmall, text, kListRight - kMargin, fitted, sizeof(fitted));
        Gfx::text(Gfx::kSmall, fitted, kMargin + 8, y, kTextFaint);
        y += 16;
    }

    DownloadQueue::Entry e = entries[ui.queue.selected];
    const std::string base = e.game.file.size() > 4 ? e.game.file.substr(0, e.game.file.size() - 4) : e.game.file;
    const ArtIndex::Entry* art = ArtIndex::find(base.c_str());
    chooseArt(ui, art, now);
    char size[24];
    formatSize(e.game.size, size, sizeof(size));
    drawDetails(ui, kListTopInstalled, e.game.title.c_str(), e.game.region.c_str(), size, art);
}

const char* actionName(const DownloadQueue::Entry& e, DownloadQueue::Action action)
{
    switch (action) {
    case DownloadQueue::Action::Pause: return tr(Msg::QueueActionPause);
    case DownloadQueue::Action::Resume:
        return e.state == DownloadQueue::State::Failed ? tr(Msg::QueueActionRetry) : tr(Msg::QueueActionResume);
    case DownloadQueue::Action::DownloadNow: return tr(Msg::QueueActionDownloadNow);
    case DownloadQueue::Action::Remove: return tr(Msg::QueueActionRemove);
    }
    return "";
}

void drawQueueMenu(const QueueMenu& menu)
{
    const DownloadQueue::Entry* entry = g_queue.find(menu.id);
    if (!entry) return;
    const DownloadQueue::Entry& e = *entry;
    const std::vector<DownloadQueue::Action> actions = DownloadQueue::actions(e.state);
    const int n = static_cast<int>(actions.size());
    const float w = 300, h = 70 + n * 26, x = (Gfx::kWidth - w) / 2, y = 140;
    panel(x, y, w, h);
    char title[96];
    fit(Gfx::kLabel, e.game.title.c_str(), w - 40, title, sizeof(title));
    Gfx::text(Gfx::kLabel, title, x + 20, y + 14, kText);
    for (int i = 0; i < n; ++i) {
        const float ry = y + 44 + i * 26;
        if (i == menu.item) Gfx::rect(x + 12, ry - 2, w - 24, 24, kSelected, kSelected);
        Gfx::text(Gfx::kBody, actionName(e, actions[i]), x + 24, ry, actions[i] == DownloadQueue::Action::Remove ? kRed : kText);
    }
}

void saveQueue()
{
    const std::string text = g_queue.format();
    if (!Files::writeAll(kQueuePath, text.data(), text.size())) Log::write("queue: cannot save %s", kQueuePath);
}

// Applies a stopped install's result to the queue.
void takeResult(Ui& ui, const Installer::Progress& p, DWORD now, bool exiting)
{
    const ActiveEntry a = *ui.active;
    ui.active.reset();
    DownloadQueue::Effect effect = DownloadQueue::Effect::None;
    switch (p.phase) {
    case Installer::Phase::Done:
        effect = g_queue.finish(a.id, DownloadQueue::Outcome::Done);
        if (!exiting) rescanDrives();
        _snprintf(ui.toast, sizeof(ui.toast), "%s", p.text);
        ui.toastUntil = now + 5000;
        break;
    case Installer::Phase::Paused:
        // On exit a paused install stays active: it is saved as waiting and continues first.
        if (!exiting) effect = g_queue.finish(a.id, DownloadQueue::Outcome::Paused);
        break;
    case Installer::Phase::Failed:
        effect = g_queue.fail(a.id, p.text);
        _snprintf(ui.toast, sizeof(ui.toast), tr(Msg::QueueFailedToast), p.title);
        ui.toast[sizeof(ui.toast) - 1] = 0;
        ui.toastUntil = now + 5000;
        break;
    default:
        effect = g_queue.finish(a.id, DownloadQueue::Outcome::Cancelled);
        break;
    }
    if (effect == DownloadQueue::Effect::DeleteData) Installer::discard(a.id, a.drive);   // removed while stopping
    saveQueue();
}

// Back in the store: a running install first writes a checkpoint, so nothing is
// downloaded again, and its result reaches the saved queue.
void exitStore(Ui& ui)
{
    if (ui.active) {
        Installer::pause();
        const DWORD start = GetTickCount();
        std::optional<Installer::Progress> result;
        while (!(result = Installer::dismiss()) && GetTickCount() - start < 30000) {
            Gfx::beginFrame(0xFF000000);
            drawBackground(ui);
            Gfx::textCenter(Gfx::kBody, tr(Msg::SavingBeforeExit), Gfx::kWidth / 2.0f, 230, kText);
            Gfx::endFrame();
        }
        if (!result) {
            // Still stopping (all connections hung): its last checkpoint on disk is used.
            Log::write("store: the install did not stop in 30 s; exiting anyway");
        } else if (result->phase != Installer::Phase::Idle) {
            takeResult(ui, *result, GetTickCount(), true);
        }
    }
    saveQueue();
    Log::write("store: exiting to the dashboard");
    Log::write("store: exiting failed (%lu)", XLaunchNewImage(NULL, NULL));   // returns only on failure
}

void applyQueueAction(Ui& ui, const DownloadQueue::Entry& e, DownloadQueue::Action action)
{
    switch (action) {
    case DownloadQueue::Action::Pause:
        if (g_queue.pause(e.id) == DownloadQueue::Effect::PauseActive) Installer::pause();
        break;
    case DownloadQueue::Action::Resume:
        g_queue.resume(e.id);
        break;
    case DownloadQueue::Action::DownloadNow:
        g_queue.downloadNow(e.id);
        for (size_t i = 0; i < g_queue.entries().size(); ++i)
            if (g_queue.entries()[i].id == e.id) ui.queue.selected = static_cast<int>(i);
        break;
    case DownloadQueue::Action::Remove:
        switch (g_queue.remove(e.id)) {
        case DownloadQueue::Effect::CancelActive: Installer::cancel(); break;
        case DownloadQueue::Effect::DeleteData: Installer::discard(e.id, e.drive); break;
        default: break;
        }
        break;
    }
    Log::write("queue: %s %s", actionName(e, action), e.game.file.c_str());
    saveQueue();
}

// Hands finished installs back to the queue and starts the next entry.
void runQueue(Ui& ui, DWORD now)
{
    if (!g_drivesReady) return;
    const Installer::Phase phase = Installer::progress().phase;
    const bool stopped = phase == Installer::Phase::Done || phase == Installer::Phase::Paused ||
                         phase == Installer::Phase::Failed || phase == Installer::Phase::Cancelled;
    const std::optional<Installer::Progress> result = stopped && ui.active ? Installer::dismiss() : std::nullopt;
    if (result) takeResult(ui, *result, now, false);
    // Without a session every entry would fail at once: they wait for sign-in.
    if (ui.active || Installer::progress().phase != Installer::Phase::Idle || (!Session::loggedIn() && !STORE_AUTOTEST))
        return;
    const std::optional<DownloadQueue::EntryId> next = g_queue.startNext();
    if (!next) return;
    DownloadQueue::Entry e = *g_queue.find(*next);
    const std::string base = e.game.file.size() > 4 ? e.game.file.substr(0, e.game.file.size() - 4) : e.game.file;
    e.game.art = ArtIndex::find(base.c_str());
    Session::reload();
    if (Installer::start(e.id, e.game, e.drive)) {
        ui.active = ActiveEntry{e.id, e.drive};
    } else {
        g_queue.fail(e.id, tr(Msg::QueueStartFailed));
        saveQueue();
    }
}

void draw(Ui& ui, DWORD now)
{
    Gfx::beginFrame(0xFF000000);
    drawBackground(ui);
    drawHeader(ui);
    char left[96];
    if (ui.view == View::Store) {
        drawStore(ui, now);
        if (ui.games.empty()) _snprintf(left, sizeof(left), tr(Msg::LetterGroup), Catalog::letterLabel(ui.letter));
        else if (!ui.message.empty()) _snprintf(left, sizeof(left), "%s", ui.message.c_str());
        else _snprintf(left, sizeof(left), tr(Msg::GameCount), static_cast<int>(ui.games.size()));
    } else if (ui.view == View::Installed) {
        drawInstalled(ui, now);
        int count = 0;
        if (g_drivesReady) Drives::games(&count);
        int apps = 0;
        const Drives::Game* games = g_drivesReady ? Drives::games(&count) : nullptr;
        for (int i = 0; i < count; ++i) apps += games[i].app ? 1 : 0;
        _snprintf(left, sizeof(left), tr(Msg::GameAndAppCount), count - apps, apps);
        if (ui.launchError[0]) _snprintf(left, sizeof(left), "%s", ui.launchError);
    } else if (ui.view == View::Queue) {
        drawQueue(ui, Installer::progress(), now);
        _snprintf(left, sizeof(left), tr(Msg::QueueCount), static_cast<int>(g_queue.entries().size()));
    } else if (ui.view == View::Settings) {
        chooseArt(ui, nullptr, now);
        _snprintf(left, sizeof(left), tr(Msg::SectionSettings));
    } else {
        chooseArt(ui, nullptr, now);
        const float below = ui.proxyPanel ? drawRoute() : drawProbes();
        drawRecentLog(below);
        _snprintf(left, sizeof(left), ui.proxyPanel ? "Proxies" : tr(Msg::SectionNetwork));
    }
    left[sizeof(left) - 1] = 0;
    if (Log::crashText()[0]) _snprintf(left, sizeof(left), "%s", Log::crashText());
    drawFooter(ui, left);
    if (ui.view == View::Settings) drawSettings(ui);   // above the footer: the keyboard covers the screen
    if (ui.toast[0] && static_cast<long>(ui.toastUntil - now) > 0) {
        // Notice centered above the footer.
        const float w = Gfx::textWidth(Gfx::kBody, ui.toast) + 32;
        const float x = (Gfx::kWidth - w) / 2, y = kRuleBottom - 44;
        Gfx::roundRect(x, y, w, 32, 16, 0xF0204A26, 0xF0102814);
        Gfx::textCenter(Gfx::kBody, ui.toast, Gfx::kWidth / 2.0f, y + (32 - Gfx::lineHeight(Gfx::kBody)) / 2, kText);
    }
    if (ui.confirm) drawConfirm(ui);
    if (ui.queueMenu) drawQueueMenu(*ui.queueMenu);
    Gfx::endFrame();
}

} // namespace

namespace {

// The web page reaches the same state and actions as the controller.
bool acceptingLogin(const Ui& ui)
{
    return ui.view == View::Settings && ui.accountStep == 0;
}

std::vector<WebPages::DriveSpace> webDrives()
{
    std::vector<WebPages::DriveSpace> list;
    if (!g_drivesReady) return list;
    const Drives::Drive* d = Drives::drives();
    for (int i = 0; i < Drives::kDriveCount; ++i)
        if (d[i].present) list.push_back(WebPages::DriveSpace{d[i].letter, d[i].freeBytes});
    return list;
}

bool drivePresent(char letter)
{
    for (const WebPages::DriveSpace& d : webDrives())
        if (d.letter == letter) return true;
    return false;
}

WebServer::Response webPage(WebPages::Section section, std::string content, std::optional<int> refreshSeconds)
{
    return WebServer::Html{WebPages::document({section, queueStatus(), std::move(content), refreshSeconds})};
}

bool queued(const std::string& file)
{
    for (const DownloadQueue::Entry& e : g_queue.entries())
        if (e.game.file == file) return true;
    return false;
}

std::string lower(const std::string& text)
{
    std::string out = text;
    for (char& c : out) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return out;
}

// Rows of one search page: a short search must not build a page of the whole catalog.
const size_t kMaxSearchRows = 200;

WebServer::Response webCatalog(const WebRequest::ShowCatalog& request)
{
    WebPages::CatalogView view;
    view.letter = request.letter.value_or(1);   // A, as the console starts
    view.drives = webDrives();
    view.drive = request.drive && drivePresent(*request.drive) ? *request.drive : bestDrive();
    view.self = "/?letter=" + std::to_string(view.letter) + "&drive=" + std::string(1, view.drive);
    std::vector<Catalog::Game> games;
    std::string message;
    std::optional<int> refresh;
    if (request.search) {
        view.self += "&q=" + Catalog::urlEncode(*request.search);
        // Only letters loaded so far: searching never starts downloads of the lists.
        WebPages::SearchResult result{*request.search, 0, false};
        const std::string wanted = lower(*request.search);
        for (int letter = 0; letter < Catalog::kLetterCount && !result.cut; ++letter) {
            if (Catalog::snapshot(letter, games, message) != Catalog::State::Ready) continue;
            ++result.lettersSearched;
            for (const Catalog::Game& g : games) {
                if (lower(g.title).find(wanted) == std::string::npos) continue;
                if (view.rows.size() == kMaxSearchRows) {
                    result.cut = true;
                    break;
                }
                view.rows.push_back({letter, g, queued(g.file)});
            }
        }
        view.list = result;
    } else {
        const Catalog::State state = Catalog::snapshot(view.letter, games, message);
        if (state == Catalog::State::Empty) Catalog::request(view.letter);
        if (state == Catalog::State::Empty || state == Catalog::State::Loading) refresh = 3;
        for (const Catalog::Game& g : games) view.rows.push_back({view.letter, g, queued(g.file)});
        view.list = WebPages::LetterList{state, message};
    }
    return webPage(WebPages::Section::Catalog, WebPages::catalog(view), refresh);
}

WebServer::Response webAdd(Ui& ui, const WebRequest::AddToQueue& request, DWORD now)
{
    std::vector<Catalog::Game> games;
    std::string message;
    Catalog::snapshot(request.letter, games, message);
    for (const Catalog::Game& g : games) {
        if (g.file != request.file || !drivePresent(request.drive)) continue;
        Session::reload();   // in case ia_session.json was just copied
        if (g_queue.add(g, request.drive)) {
            saveQueue();
            Log::write("queue: added from the web page %s", g.file.c_str());
            _snprintf(ui.toast, sizeof(ui.toast), tr(Msg::AddedToQueue), g.title.c_str());
            ui.toast[sizeof(ui.toast) - 1] = 0;
            ui.toastUntil = now + 3000;
        }
        break;
    }
    return WebServer::Redirect{request.back};
}

WebServer::Response webChange(Ui& ui, const WebRequest::ChangeEntry& request)
{
    // The page may be older than the entry's state: only what the console would offer now applies.
    if (const DownloadQueue::Entry* entry = g_queue.find(request.id)) {
        const DownloadQueue::Entry e = *entry;
        const std::vector<DownloadQueue::Action> offered = DownloadQueue::actions(e.state);
        if (std::find(offered.begin(), offered.end(), request.action) != offered.end())
            applyQueueAction(ui, e, request.action);
    }
    return WebServer::Redirect{"/queue"};
}

WebServer::Response webQueue()
{
    const Installer::Progress p = Installer::progress();
    WebPages::QueueView view;
    for (const DownloadQueue::Entry& e : g_queue.entries()) {
        char status[160];
        unsigned long color;
        entryStatus(e, p, status, sizeof(status), &color);
        WebPages::QueueRow row{e.id, e.game.title, e.drive, status, e.state == DownloadQueue::State::Failed,
                               std::nullopt, {}};
        if (e.state == DownloadQueue::State::Active && p.total > 0) row.fraction = double(p.done) / double(p.total);
        for (DownloadQueue::Action a : DownloadQueue::actions(e.state)) row.actions.push_back({a, actionName(e, a)});
        view.rows.push_back(row);
    }
    if (p.phase == Installer::Phase::Downloading) {
        if (p.detail[0]) view.details.push_back(p.detail);
        char route[96];
        _snprintf(route, sizeof(route), tr(Msg::RouteLine), p.route);
        route[sizeof(route) - 1] = 0;
        if (p.route[0]) view.details.push_back(route);
    }
    return webPage(WebPages::Section::Queue, WebPages::queue(view), 5);
}

WebServer::Response webInstalled()
{
    WebPages::InstalledView view;
    view.scanning = !g_drivesReady;
    view.drives = webDrives();
    int count = 0;
    const Drives::Game* games = g_drivesReady ? Drives::games(&count) : nullptr;
    for (int i = 0; i < count; ++i)
        view.games.push_back({games[i].drive, games[i].name, games[i].app, games[i].image});
    return webPage(WebPages::Section::Installed, WebPages::installed(view), view.scanning ? std::optional<int>(3) : std::nullopt);
}

WebServer::Response webSettings(const Ui& ui)
{
    WebPages::SettingsView view;
    if (Session::loggedIn()) view.user = std::string(Session::user());
    view.acceptingLogin = acceptingLogin(ui);
    const Session::Login login = Session::loginState();
    if (login != Session::Login::Idle) view.loginMessage = Session::loginMessageText();
    view.language = Lang::current();
    view.format = Settings::installFormat();
    view.proxyCount = Settings::proxyCount();
    view.proxyOn = Settings::proxyOn();
    return webPage(WebPages::Section::Settings, WebPages::settings(view),
                   login == Session::Login::Working ? std::optional<int>(2) : std::nullopt);
}

WebServer::Response webChangeSettings(const WebRequest::ChangeSettings& request)
{
    if (request.language != Lang::current()) Settings::setLanguage(request.language);
    if (request.format != Settings::installFormat()) Settings::setInstallFormat(request.format);
    if (request.proxyOn && Settings::proxyCount() > 0 && *request.proxyOn != Settings::proxyOn())
        Settings::setProxyOn(*request.proxyOn);
    return WebServer::Redirect{"/settings"};
}

// The log can be several MB: the page shows its end, where an install failure is.
const unsigned long kLogPageBytes = 64 * 1024;

WebServer::Response webLog()
{
    const std::variant<Log::Tail, Log::TailError> tail = Log::tail(kLogPageBytes);
    WebPages::LogView view = WebPages::LogProblem::Unreadable;
    if (const Log::Tail* t = std::get_if<Log::Tail>(&tail)) view = WebPages::LogText{t->text, t->cut};
    else if (std::get<Log::TailError>(tail) == Log::TailError::NoFile) view = WebPages::LogProblem::Missing;
    return webPage(WebPages::Section::Log, WebPages::log(view), std::nullopt);
}

WebServer::Response webExit(Ui& ui, DWORD now)
{
    Log::write("store: exit requested from the web page");
    ui.exitRequested = now;
    return WebServer::Html{WebPages::document({std::nullopt, "", WebPages::exiting(), std::nullopt})};
}

WebServer::Response answerWeb(Ui& ui, const WebRequest::Request& request)
{
    const DWORD now = GetTickCount();
    if (const auto* r = std::get_if<WebRequest::ShowCatalog>(&request)) return webCatalog(*r);
    if (std::holds_alternative<WebRequest::ShowQueue>(request)) return webQueue();
    if (std::holds_alternative<WebRequest::ShowInstalled>(request)) return webInstalled();
    if (std::holds_alternative<WebRequest::ShowSettings>(request)) return webSettings(ui);
    if (std::holds_alternative<WebRequest::ShowLog>(request)) return webLog();
    if (std::holds_alternative<WebRequest::ExitToDashboard>(request)) return webExit(ui, now);
    if (const auto* r = std::get_if<WebRequest::AddToQueue>(&request)) return webAdd(ui, *r, now);
    if (const auto* r = std::get_if<WebRequest::ChangeEntry>(&request)) return webChange(ui, *r);
    if (const auto* r = std::get_if<WebRequest::ChangeSettings>(&request)) return webChangeSettings(*r);
    return WebServer::Redirect{"/settings"};   // Login: the server thread handles it
}

} // namespace

void __cdecl main()
{
    Log::installCrashHandler();
    Gfx::init();
    initInput();
    Drives::mount();
    Settings::load();
    loadQueue();
    startTest();

    Ui ui;
    unsigned previous = readButtons();
    DWORD repeatAt = 0;
    DWORD lastTick = GetTickCount();
    for (;;) {
        const DWORD now = GetTickCount();
        const float dt = (now - lastTick) / 1000.0f;
        lastTick = now;

        // Arrows and triggers repeat while held.
        const unsigned held = readButtons();
        unsigned pressed = held & ~previous;
        const unsigned firstPress = pressed;   // without the repeats added below
        const unsigned repeating = held & (kUp | kDown | kLeft | kRight | kPageUp | kPageDown);
        if (repeating && (pressed & repeating)) {
            repeatAt = now + 400;
        } else if (repeating && now >= repeatAt) {
            pressed |= repeating;
            repeatAt = now + ((repeating & (kLeft | kRight | kPageUp | kPageDown)) ? 180 : 70);
        }
        previous = held;

        const Installer::Progress progress = Installer::progress();
        // Proxies on and the list is hours old: renew it in the background (never
        // during a download, so it takes no bandwidth). Checked every minute.
        static DWORD proxyCheckAt = 0;
        if (g_drivesReady && now - proxyCheckAt > 60000 && progress.phase == Installer::Phase::Idle &&
            Route::state() != Route::State::Searching) {
            proxyCheckAt = now;
            if (Settings::proxySearchDue()) {
                Log::write("route: proxy list is hours old; searching again");
                Route::startSearch();
            }
        }
        runQueue(ui, now);
        if (ui.queueMenu) {
            // The entry may have finished or changed meanwhile: its actions would differ.
            const DownloadQueue::Entry* entry = g_queue.find(ui.queueMenu->id);
            if (!entry || entry->state != ui.queueMenu->state) {
                ui.queueMenu.reset();
            } else {
                const DownloadQueue::Entry e = *entry;
                const std::vector<DownloadQueue::Action> actions = DownloadQueue::actions(e.state);
                const int n = static_cast<int>(actions.size());
                int& item = ui.queueMenu->item;
                if (pressed & kUp) item = (item + n - 1) % n;
                if (pressed & kDown) item = (item + 1) % n;
                if (pressed & kA) {
                    applyQueueAction(ui, e, actions[item]);
                    ui.queueMenu.reset();
                } else if (pressed & kB) {
                    ui.queueMenu.reset();
                }
            }
            pressed = 0;
        } else if (ui.view == View::Settings) {
            if (ui.accountStep > 0) {
                // Keyboard: email (1), then password (2).
                unsigned keys = 0;
                if (pressed & kUp) keys |= Keyboard::kUp;
                if (pressed & kDown) keys |= Keyboard::kDown;
                if (pressed & kLeft) keys |= Keyboard::kLeft;
                if (pressed & kRight) keys |= Keyboard::kRight;
                if (pressed & kA) keys |= Keyboard::kA;
                if (pressed & kB) keys |= Keyboard::kB;
                if (pressed & kX) keys |= Keyboard::kX;
                if (pressed & kY) keys |= Keyboard::kY;
                if (pressed & kStart) keys |= Keyboard::kStart;
                if (pressed & kBack) keys |= Keyboard::kBack;
                const Keyboard::Result r = ui.keyboard.handle(keys);
                if (r == Keyboard::Result::Cancelled) {
                    ui.accountStep = 0;
                } else if (r == Keyboard::Result::Accepted && ui.accountStep == 1) {
                    ui.loginEmail = ui.keyboard.text();
                    ui.keyboard.open(tr(Msg::PromptPassword), "", true);
                    ui.accountStep = 2;
                } else if (r == Keyboard::Result::Accepted) {
                    Session::startLogin(ui.loginEmail.c_str(), ui.keyboard.text().c_str());
                    ui.keyboard.open("", "", true);   // do not keep the password in memory
                    ui.accountStep = 0;
                }
            } else {
                if ((pressed & kA) && Session::loginState() != Session::Login::Working) {
                    ui.keyboard.open(tr(Msg::PromptEmail), ui.loginEmail.c_str(), false);
                    ui.accountStep = 1;
                }
                if ((pressed & kX) && Session::source() == Session::Source::Console) Session::logout();
                if (pressed & kY) Settings::setLanguage(Lang::next(Lang::current()));   // stored
                if (firstPress & (kLeft | kRight))
                    Settings::setInstallFormat(Settings::installFormat() == Settings::InstallFormat::Xiso
                                                   ? Settings::InstallFormat::Files
                                                   : Settings::InstallFormat::Xiso);
                if (pressed & (kB | kStart)) ui.view = ui.beforeSettings;
            }
            pressed = 0;
        } else if (ui.confirm) {
            if (pressed & kStart) {   // no session: sign in from here
                ui.confirm = false;
                ui.beforeSettings = ui.view;
                ui.view = View::Settings;
                pressed = 0;
            }
            if (pressed & kLeft) ui.confirmDrive = cycleDrive(ui.confirmDrive, -1);
            if (pressed & kRight) ui.confirmDrive = cycleDrive(ui.confirmDrive, 1);
            if (pressed & kA) {
                Session::reload();   // in case ia_session.json was just copied
                const bool added = g_queue.add(ui.confirmGame, ui.confirmDrive).has_value();
                if (added) saveQueue();
                _snprintf(ui.toast, sizeof(ui.toast), added ? tr(Msg::AddedToQueue) : tr(Msg::AlreadyQueued),
                          ui.confirmGame.title.c_str());
                ui.toast[sizeof(ui.toast) - 1] = 0;
                ui.toastUntil = now + 3000;
                ui.confirm = false;
            }
            if (pressed & kB) ui.confirm = false;
            pressed = 0;
        }

        if (ui.view == View::Store) {
            syncCatalog(ui);
            if ((pressed & kA) && !ui.games.empty()) {
                ui.confirm = true;
                ui.confirmGame = ui.games[ui.store.selected];
                ui.confirmDrive = bestDrive();
                Session::reload();
            }
            if (pressed & kLeft) ui.letter = (ui.letter + Catalog::kLetterCount - 1) % Catalog::kLetterCount;
            if (pressed & kRight) ui.letter = (ui.letter + 1) % Catalog::kLetterCount;
            if (pressed & (kLeft | kRight)) syncCatalog(ui);
            moveCursor(ui.store, pressed, static_cast<int>(ui.games.size()), kStoreRows);
        } else if (ui.view == View::Installed) {
            int count = 0;
            const Drives::Game* games = g_drivesReady ? Drives::games(&count) : nullptr;
            moveCursor(ui.installed, pressed, count, kInstalledRows);
            // An XISO image is opened from the dashboard, which mounts it.
            if ((pressed & kA) && games && ui.installed.selected < count && !games[ui.installed.selected].image) {
                // Open the game: its default.xbe, as the dashboard does.
                const Drives::Game& g = games[ui.installed.selected];
                char xbe[160];
                _snprintf(xbe, sizeof(xbe), "%s\\%s\\default.xbe", g.folder, g.name);
                xbe[sizeof(xbe) - 1] = 0;
                Log::write("open: %s", xbe);
                Gfx::beginFrame(0xFF000000);
                drawBackground(ui);
                Gfx::textCenter(Gfx::kTitle, g.name, Gfx::kWidth / 2.0f, 210, kText);
                Gfx::textCenter(Gfx::kBody, tr(Msg::Opening), Gfx::kWidth / 2.0f, 250, kTextDim);
                Gfx::endFrame();
                Gfx::persist();
                // XLaunchNewImage accepts only paths on D:, so D: is mapped to the game
                // folder (as dashboards do) and its default.xbe is launched.
                char folder[160];
                _snprintf(folder, sizeof(folder), "%s\\%s", g.folder, g.name);
                folder[sizeof(folder) - 1] = 0;
                if (Drives::mapDTo(folder)) {
                    const DWORD result = XLaunchNewImage("D:\\default.xbe", NULL);
                    Log::write("open: launching D:\\default.xbe failed (%lu)", result);
                    Drives::mapDTo(nullptr);
                } else {
                    Log::write("open: cannot map D: to %s", folder);
                }
                // Reached only if it did not start. D: returns to the store folder.
                Drives::mount();
                _snprintf(ui.launchError, sizeof(ui.launchError), tr(Msg::CannotOpen), g.name);
            }
        } else if (ui.view == View::Queue) {
            moveCursor(ui.queue, pressed, static_cast<int>(g_queue.entries().size()), kQueueRows);
            if ((pressed & kA) && ui.queue.selected < static_cast<int>(g_queue.entries().size())) {
                const DownloadQueue::Entry& e = g_queue.entries()[ui.queue.selected];
                ui.queueMenu = QueueMenu{e.id, e.state, 0};
            }
        } else if (ui.view == View::Network && ui.proxyPanel) {
            // Proxies: everything about the proxy in one place (search, turn on, turn off).
            if ((pressed & kA) && Route::state() != Route::State::Searching) Route::startSearch();
            if (pressed & kY) {
                if (Settings::proxyCount() == 0) {
                    _snprintf(ui.toast, sizeof(ui.toast), tr(Msg::NoSavedProxiesStatus));
                } else {
                    Settings::setProxyOn(!Settings::proxyOn());
                    _snprintf(ui.toast, sizeof(ui.toast), Settings::proxyOn() ? tr(Msg::ProxiesOn)
                                                                             : tr(Msg::ProxiesOff),
                              Settings::proxyCount());
                }
                ui.toastUntil = now + 3000;
            }
            if (pressed & kB) ui.proxyPanel = false;
            if (pressed & kX) ui.proxyPanel = false;   // X also leaves Network (below)
            pressed &= ~(kA | kY | kB);
        } else if (ui.view == View::Network) {
            if (pressed & kA) startTest();
            if (pressed & kY) ui.proxyPanel = true;
            pressed &= ~kY;
        }

        if (pressed & kY) {
            if (ui.view == View::Store) ui.view = View::Installed;
            else if (ui.view == View::Installed) ui.view = View::Queue;
            else if (ui.view == View::Queue) ui.view = View::Store;
        }
        if ((pressed & kStart) && ui.view != View::Settings) {
            ui.beforeSettings = ui.view;
            ui.view = View::Settings;
        }
        if (pressed & kX) {
            if (ui.view == View::Network) {
                ui.view = ui.before;
            } else {
                ui.before = ui.view;
                ui.view = View::Network;
            }
        }
        // B goes back one level and never leaves the store; only BACK does, and only
        // from the store view (dialogs, the keyboard and the account screen clear `pressed`).
        if (pressed & kB) {
            if (ui.view == View::Network) ui.view = ui.before;
            else if (ui.view == View::Installed || ui.view == View::Queue) ui.view = View::Store;
        }
        if ((pressed & kBack) && ui.view == View::Store) exitStore(ui);
        // The server thread sends the reply after this thread answers: the
        // dashboard is started only once the browser had time to receive it.
        if (ui.exitRequested && now - *ui.exitRequested >= 1000) {
            ui.exitRequested.reset();   // tried once, as Back
            exitStore(ui);
        }

#if STORE_AUTOTEST
        // Test in xemu without a controller: installs a ZIP served from the PC (a
        // server with Range support at 10.0.2.2:8000), independent of archive.org and the session.
        static bool autotestStarted = false;
        if (!autotestStarted && ui.view == View::Store && g_drivesReady) {
            autotestStarted = true;
            Catalog::Game game;
            game.file = "Halo - Combat Evolved (Europe).zip";
            game.title = "Halo - Combat Evolved";
            game.region = "Europe";
            game.collection = "autotest";
            game.size = 6890733475LL;
            if (g_queue.add(game, 'E')) saveQueue();   // an unfinished one continues from the saved queue
        }
#endif
        WebServer::setAccepting(acceptingLogin(ui));
        WebServer::serve([&ui](const WebRequest::Request& request) { return answerWeb(ui, request); });
        adoptArt(ui);
        animateBackground(ui, dt);
        draw(ui, now);
    }
}
