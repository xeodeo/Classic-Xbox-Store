#include "net/WebRequest.h"

#include <stdio.h>

static int failures = 0;

#define CHECK(cond)                                                                \
    do {                                                                           \
        if (!(cond)) {                                                             \
            fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); \
            failures++;                                                            \
        }                                                                          \
    } while (0)

using namespace WebRequest;

// Only for a result that outlives the pointer.
template <typename T>
static const T* as(const std::variant<Request, Error>& parsed)
{
    const Request* request = std::get_if<Request>(&parsed);
    return request ? std::get_if<T>(request) : nullptr;
}

static bool isError(const std::variant<Request, Error>& parsed, Error error)
{
    const Error* e = std::get_if<Error>(&parsed);
    return e && *e == error;
}

static void shows_the_pages()
{
    CHECK(as<ShowCatalog>(parse("GET", "/", "")));
    CHECK(as<ShowCatalog>(parse("GET", "/index.html", "")));
    CHECK(as<ShowQueue>(parse("GET", "/queue", "")));
    CHECK(as<ShowInstalled>(parse("GET", "/installed", "")));
    CHECK(as<ShowSettings>(parse("GET", "/settings?x=1", "")));
    CHECK(as<ShowLog>(parse("GET", "/log", "")));
    CHECK(isError(parse("GET", "/exit", ""), Error::NotFound));
    CHECK(isError(parse("GET", "/favicon.ico", ""), Error::NotFound));
    CHECK(isError(parse("POST", "/queue", ""), Error::NotFound));
    CHECK(isError(parse("DELETE", "/", ""), Error::NotFound));
}

static void reads_the_catalog_query()
{
    const auto first = parse("GET", "/?letter=8&q=halo+2&drive=F", "");
    const ShowCatalog* page = as<ShowCatalog>(first);
    CHECK(page);
    if (!page) return;
    CHECK(page->letter == 8);
    CHECK(page->search == std::string("halo 2"));
    CHECK(page->drive == 'F');

    const auto second = parse("GET", "/?letter=27&q=&drive=C", "");
    page = as<ShowCatalog>(second);
    CHECK(page);
    if (!page) return;
    CHECK(!page->letter);
    CHECK(!page->search);
    CHECK(!page->drive);
}

static void adds_a_game()
{
    const auto parsed = parse("POST", "/queue/add", "drive=G&back=%2F%3Fletter%3D8&add=8%3AHalo+2+%28USA%29.zip");
    const AddToQueue* add = as<AddToQueue>(parsed);
    CHECK(add);
    if (!add) return;
    CHECK(add->letter == 8);
    CHECK(add->file == "Halo 2 (USA).zip");
    CHECK(add->drive == 'G');
    CHECK(add->back == "/?letter=8");
}

// A crafted form must not send the browser to another site or split the response.
static void rejects_unsafe_return_paths()
{
    CHECK(isError(parse("POST", "/queue/add", "drive=E&add=1%3Aa.zip&back=%2F%2Fevil.example"), Error::Invalid));
    CHECK(isError(parse("POST", "/queue/add", "drive=E&add=1%3Aa.zip&back=http%3A%2F%2Fevil.example"), Error::Invalid));
    CHECK(isError(parse("POST", "/queue/add", "drive=E&add=1%3Aa.zip&back=%2F%0D%0ASet-Cookie%3A+x"), Error::Invalid));
    CHECK(isError(parse("POST", "/queue/add", "drive=E&add=1%3Aa.zip&back=%2F%5Cevil.example"), Error::Invalid));
}

static void rejects_malformed_additions()
{
    CHECK(isError(parse("POST", "/queue/add", "drive=E&back=%2F"), Error::Invalid));
    CHECK(isError(parse("POST", "/queue/add", "drive=E&back=%2F&add=a.zip"), Error::Invalid));
    CHECK(isError(parse("POST", "/queue/add", "drive=E&back=%2F&add=99%3Aa.zip"), Error::Invalid));
    CHECK(isError(parse("POST", "/queue/add", "drive=E&back=%2F&add=1%3A"), Error::Invalid));
    CHECK(isError(parse("POST", "/queue/add", "drive=D&back=%2F&add=1%3Aa.zip"), Error::Invalid));
}

static void changes_an_entry()
{
    const auto parsed = parse("POST", "/queue/change", "id=12&action=pause");
    const ChangeEntry* change = as<ChangeEntry>(parsed);
    CHECK(change);
    if (!change) return;
    CHECK(change->id == DownloadQueue::EntryId{12});
    CHECK(change->action == DownloadQueue::Action::Pause);
    CHECK(as<ChangeEntry>(parse("POST", "/queue/change", "id=1&action=resume"))->action ==
          DownloadQueue::Action::Resume);
    CHECK(as<ChangeEntry>(parse("POST", "/queue/change", "id=1&action=now"))->action ==
          DownloadQueue::Action::DownloadNow);
    CHECK(as<ChangeEntry>(parse("POST", "/queue/change", "id=1&action=remove"))->action ==
          DownloadQueue::Action::Remove);
    CHECK(isError(parse("POST", "/queue/change", "id=1&action=explode"), Error::Invalid));
    CHECK(isError(parse("POST", "/queue/change", "id=-1&action=pause"), Error::Invalid));
    CHECK(isError(parse("POST", "/queue/change", "id=99999999999&action=pause"), Error::Invalid));
    CHECK(isError(parse("POST", "/queue/change", "action=pause"), Error::Invalid));
}

static void changes_the_settings()
{
    const auto first = parse("POST", "/settings", "language=pt&format=xiso&proxies=on");
    const ChangeSettings* change = as<ChangeSettings>(first);
    CHECK(change);
    if (!change) return;
    CHECK(change->language == Lang::Language::Portuguese);
    CHECK(change->format == SettingsFile::InstallFormat::Xiso);
    CHECK(change->proxyOn == true);

    const auto second = parse("POST", "/settings", "language=en&format=files");
    change = as<ChangeSettings>(second);
    CHECK(change);
    if (!change) return;
    CHECK(!change->proxyOn);
    CHECK(as<ChangeSettings>(parse("POST", "/settings", "language=en&format=files&proxies=off"))->proxyOn == false);
    CHECK(isError(parse("POST", "/settings", "language=xx&format=files"), Error::Invalid));
    CHECK(isError(parse("POST", "/settings", "language=en&format=zip"), Error::Invalid));
    CHECK(isError(parse("POST", "/settings", "language=en&format=files&proxies=maybe"), Error::Invalid));
}

static void exits_to_the_dashboard()
{
    CHECK(as<ExitToDashboard>(parse("POST", "/exit", "")));
}

static void signs_in()
{
    CHECK(as<Login>(parse("POST", "/login", "email=a&password=b")));
}

int main()
{
    shows_the_pages();
    reads_the_catalog_query();
    adds_a_game();
    rejects_unsafe_return_paths();
    rejects_malformed_additions();
    changes_an_entry();
    changes_the_settings();
    exits_to_the_dashboard();
    signs_in();
    if (failures) return 1;
    printf("test_web_request: ok\n");
    return 0;
}
