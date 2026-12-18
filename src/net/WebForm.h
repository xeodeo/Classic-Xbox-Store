#pragma once

#include <stddef.h>

#include <optional>
#include <string>

// Parsing for the small HTTP server of the web page (net/WebServer.h).
namespace WebForm
{
struct Head
{
    std::string method;
    std::string path;
    std::optional<size_t> contentLength;
    std::optional<std::string> host;
    std::optional<std::string> origin;
};

// `text`: request line and headers, without the blank line that ends them.
std::optional<Head> parseHead(const std::string& text);

// A field of an application/x-www-form-urlencoded body, decoded. Absent or
// malformed: nullopt.
std::optional<std::string> field(const std::string& body, const char* name);

std::string htmlEscape(const std::string& text);

// The form page: "/", "/index.html" or "/index.htm", with or without a query.
bool isIndex(const std::string& path);

// False when the request comes from a page of another site: an Origin header
// that is not http://<Host>. Requests without Origin pass.
bool sameOrigin(const Head& head);

// True when Host is an IPv4 address, with or without a port. A site that points
// its own name at the console (DNS rebinding) sends that name instead.
bool addressedByIp(const Head& head);
}
