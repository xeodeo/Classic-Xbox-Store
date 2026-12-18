#include "ui/Lang.h"

#include <stdio.h>
#include <string.h>

static int failures = 0;

#define CHECK(cond)                                                                \
    do {                                                                           \
        if (!(cond)) {                                                             \
            fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); \
            failures++;                                                            \
        }                                                                          \
    } while (0)

static bool same(const char* a, const char* b)
{
    return strcmp(a, b) == 0;
}

static void codes_follow_the_generated_table()
{
    CHECK(same(Lang::code(Lang::Language::English), "en"));
    CHECK(same(Lang::code(Lang::Language::Spanish), "es"));
    CHECK(same(Lang::code(Lang::Language::Portuguese), "pt"));
}

static void reads_codes()
{
    CHECK(Lang::fromCode("pt") == Lang::Language::Portuguese);
    CHECK(!Lang::fromCode("xx").has_value());
    CHECK(!Lang::fromCode(nullptr).has_value());
}

static void translates_into_the_current_language()
{
    Lang::set(Lang::Language::Spanish);
    CHECK(same(tr(Msg::KeyDone), "Listo"));
    Lang::set(Lang::Language::English);
    CHECK(same(tr(Msg::KeyDone), "Done"));
}

static void names_each_language_in_itself()
{
    Lang::set(Lang::Language::English);
    CHECK(same(Lang::name(Lang::Language::Portuguese), "Portugu\xc3\xaas"));
}

static void cycles_through_all_languages()
{
    CHECK(Lang::next(Lang::Language::English) == Lang::Language::Spanish);
    CHECK(Lang::next(Lang::Language::Portuguese) == Lang::Language::English);
}

int main()
{
    codes_follow_the_generated_table();
    reads_codes();
    translates_into_the_current_language();
    names_each_language_in_itself();
    cycles_through_all_languages();
    if (failures) fprintf(stderr, "%d failures\n", failures);
    return failures ? 1 : 0;
}
