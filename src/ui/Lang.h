#pragma once

#include "LangMessages.h"   // generated

#include <optional>

// UI language. Texts come from lang/<code>.txt through scripts/make_lang.py.
namespace Lang
{
// Same order as the generated table: English, then the other catalogs by code.
enum class Language { English, Spanish, Portuguese };

Language current();
void set(Language language);
Language next(Language language);
const char* name(Language language);   // in that language
const char* code(Language language);   // catalog name, as stored in the settings
std::optional<Language> fromCode(const char* code);
}

const char* tr(Msg message);
