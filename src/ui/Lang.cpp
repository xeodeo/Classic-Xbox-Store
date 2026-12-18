#include "ui/Lang.h"

#include <string.h>

namespace
{
#include "LangTable.inc"

static_assert(static_cast<int>(Lang::Language::Portuguese) + 1 == kLanguageCount,
              "Lang::Language must list every catalog in lang/");

// Read by the web login thread.
volatile Lang::Language s_language = Lang::Language::English;

const char* text(Lang::Language language, Msg message)
{
    return kTexts[static_cast<int>(language)][static_cast<int>(message)];
}
} // namespace

namespace Lang
{
Language current()
{
    return s_language;
}

void set(Language language)
{
    s_language = language;
}

Language next(Language language)
{
    return static_cast<Language>((static_cast<int>(language) + 1) % kLanguageCount);
}

const char* name(Language language)
{
    return text(language, Msg::LanguageName);
}

const char* code(Language language)
{
    return kLanguageCodes[static_cast<int>(language)];
}

std::optional<Language> fromCode(const char* code)
{
    if (!code) return std::nullopt;
    for (int i = 0; i < kLanguageCount; ++i)
        if (strcmp(code, kLanguageCodes[i]) == 0) return static_cast<Language>(i);
    return std::nullopt;
}
} // namespace Lang

const char* tr(Msg message)
{
    return text(s_language, message);
}
