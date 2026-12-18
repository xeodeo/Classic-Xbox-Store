#include "net/WebForm.h"

#include <ctype.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

namespace
{
const char* const kCrlf = "\r\n";

bool equalsIgnoreCase(const std::string& a, const char* b)
{
    if (a.size() != strlen(b)) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (tolower(static_cast<unsigned char>(a[i])) != tolower(static_cast<unsigned char>(b[i]))) return false;
    return true;
}

std::string trim(const std::string& s)
{
    size_t begin = 0, end = s.size();
    while (begin < end && (s[begin] == ' ' || s[begin] == '\t')) ++begin;
    while (end > begin && (s[end - 1] == ' ' || s[end - 1] == '\t')) --end;
    return s.substr(begin, end - begin);
}

std::optional<size_t> parseLength(const std::string& text)
{
    if (text.empty()) return std::nullopt;
    size_t value = 0;
    for (char c : text) {
        if (c < '0' || c > '9') return std::nullopt;
        const size_t digit = static_cast<size_t>(c - '0');
        if (value > (SIZE_MAX - digit) / 10) return std::nullopt;
        value = value * 10 + digit;
    }
    return value;
}

int hexValue(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::optional<std::string> urlDecode(const std::string& text)
{
    std::string out;
    out.reserve(text.size());   // no reallocation leaves a partial copy behind
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '+') {
            out += ' ';
        } else if (text[i] == '%') {
            if (i + 2 >= text.size()) return std::nullopt;
            const int high = hexValue(text[i + 1]), low = hexValue(text[i + 2]);
            if (high < 0 || low < 0 || (high == 0 && low == 0)) return std::nullopt;
            out += static_cast<char>(high * 16 + low);
            i += 2;
        } else {
            out += text[i];
        }
    }
    return out;
}
} // namespace

namespace WebForm
{
std::optional<Head> parseHead(const std::string& text)
{
    size_t lineEnd = text.find(kCrlf);
    const std::string requestLine = text.substr(0, lineEnd);
    const size_t space1 = requestLine.find(' ');
    const size_t space2 = space1 == std::string::npos ? std::string::npos : requestLine.find(' ', space1 + 1);
    if (space1 == 0 || space2 == std::string::npos || space2 == space1 + 1) return std::nullopt;

    Head head;
    head.method = requestLine.substr(0, space1);
    head.path = requestLine.substr(space1 + 1, space2 - space1 - 1);
    while (lineEnd != std::string::npos) {
        const size_t start = lineEnd + 2;
        lineEnd = text.find(kCrlf, start);
        const std::string line = text.substr(start, lineEnd == std::string::npos ? std::string::npos : lineEnd - start);
        const size_t colon = line.find(':');
        if (colon == std::string::npos) continue;
        const std::string name = trim(line.substr(0, colon));
        const std::string value = trim(line.substr(colon + 1));
        if (equalsIgnoreCase(name, "Content-Length")) {
            head.contentLength = parseLength(value);
            if (!head.contentLength) return std::nullopt;
        } else if (equalsIgnoreCase(name, "Host")) {
            head.host = value;
        } else if (equalsIgnoreCase(name, "Origin")) {
            head.origin = value;
        }
    }
    return head;
}

std::optional<std::string> field(const std::string& body, const char* name)
{
    const size_t nameLength = strlen(name);
    size_t start = 0;
    while (start <= body.size()) {
        size_t end = body.find('&', start);
        if (end == std::string::npos) end = body.size();
        if (end - start > nameLength && body.compare(start, nameLength, name) == 0 && body[start + nameLength] == '=')
            return urlDecode(body.substr(start + nameLength + 1, end - start - nameLength - 1));
        start = end + 1;
    }
    return std::nullopt;
}

bool sameOrigin(const Head& head)
{
    return !head.origin || (head.host && *head.origin == "http://" + *head.host);
}

bool addressedByIp(const Head& head)
{
    if (!head.host) return false;
    const std::string& host = *head.host;
    const size_t colon = host.find(':');
    const std::string address = host.substr(0, colon);
    if (colon != std::string::npos) {
        const std::string port = host.substr(colon + 1);
        if (port.empty() || port.size() > 5 || port.find_first_not_of("0123456789") != std::string::npos) return false;
    }
    int parts = 0;
    size_t start = 0;
    for (;;) {
        const size_t dot = address.find('.', start);
        const std::string part = address.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
        if (part.empty() || part.size() > 3 || part.find_first_not_of("0123456789") != std::string::npos ||
            atoi(part.c_str()) > 255)
            return false;
        ++parts;
        if (dot == std::string::npos) break;
        start = dot + 1;
    }
    return parts == 4;
}

bool isIndex(const std::string& path)
{
    const std::string file = path.substr(0, path.find('?'));
    return file == "/" || file == "/index.html" || file == "/index.htm";
}

std::string htmlEscape(const std::string& text)
{
    std::string out;
    for (char c : text) {
        switch (c) {
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '&': out += "&amp;"; break;
        case '"': out += "&quot;"; break;
        case '\'': out += "&#39;"; break;
        default: out += c;
        }
    }
    return out;
}
} // namespace WebForm
