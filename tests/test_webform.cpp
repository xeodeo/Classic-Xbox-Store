#include "net/WebForm.h"

#include <stdio.h>

static int failures = 0;

#define CHECK(cond)                                                                \
    do {                                                                           \
        if (!(cond)) {                                                             \
            fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); \
            failures++;                                                            \
        }                                                                          \
    } while (0)

static void parses_post_head()
{
    const auto head = WebForm::parseHead("POST /login HTTP/1.1\r\nHost: 10.0.0.174\r\n"
                                         "content-length: 42\r\nContent-Type: application/x-www-form-urlencoded");
    CHECK(head.has_value());
    if (!head) return;
    CHECK(head->method == "POST");
    CHECK(head->path == "/login");
    CHECK(head->contentLength == 42u);
}

static void reads_host_and_origin()
{
    const auto head = WebForm::parseHead("POST /login HTTP/1.1\r\nhost: 10.0.0.174\r\nOrigin:  http://10.0.0.174 ");
    CHECK(head.has_value());
    if (!head) return;
    CHECK(head->host == std::string("10.0.0.174"));
    CHECK(head->origin == std::string("http://10.0.0.174"));
}

/* A form on another site must not post credentials to the console. */
static void checks_origin()
{
    WebForm::Head head;
    CHECK(WebForm::sameOrigin(head));
    head.host = "10.0.0.174";
    CHECK(WebForm::sameOrigin(head));
    head.origin = "http://10.0.0.174";
    CHECK(WebForm::sameOrigin(head));
    head.origin = "http://evil.example";
    CHECK(!WebForm::sameOrigin(head));
    head.origin = "null";
    CHECK(!WebForm::sameOrigin(head));
    head.host.reset();
    head.origin = "http://10.0.0.174";
    CHECK(!WebForm::sameOrigin(head));
}

static void parses_get_head_without_length()
{
    const auto head = WebForm::parseHead("GET / HTTP/1.1\r\nHost: x");
    CHECK(head.has_value());
    if (!head) return;
    CHECK(head->method == "GET");
    CHECK(head->path == "/");
    CHECK(!head->contentLength.has_value());
}

static void rejects_bad_heads()
{
    CHECK(!WebForm::parseHead("").has_value());
    CHECK(!WebForm::parseHead("GET\r\n").has_value());
    CHECK(!WebForm::parseHead("GET / HTTP/1.1\r\nContent-Length: abc").has_value());
    CHECK(!WebForm::parseHead("GET / HTTP/1.1\r\nContent-Length: 99999999999999999999").has_value());
}

static void decodes_fields()
{
    const std::string body = "email=me%40example.com&password=a+b%26c%3D%25&empty=";
    CHECK(WebForm::field(body, "email") == std::string("me@example.com"));
    CHECK(WebForm::field(body, "password") == std::string("a b&c=%"));
    CHECK(WebForm::field(body, "empty") == std::string(""));
    CHECK(!WebForm::field(body, "missing").has_value());
    CHECK(!WebForm::field(body, "mail").has_value());
    CHECK(!WebForm::field("x=%4", "x").has_value());
    CHECK(!WebForm::field("x=%zz", "x").has_value());
    CHECK(WebForm::field("a=1&x=%C3%A9", "x") == std::string("\xC3\xA9"));
    /* A NUL would silently cut the value when passed on as a C string. */
    CHECK(!WebForm::field("x=a%00b", "x").has_value());
}

static void recognizes_index_paths()
{
    CHECK(WebForm::isIndex("/"));
    CHECK(WebForm::isIndex("/index.html"));
    CHECK(WebForm::isIndex("/index.htm"));
    CHECK(WebForm::isIndex("/?from=bookmark"));
    CHECK(WebForm::isIndex("/index.html?x=1"));
    CHECK(!WebForm::isIndex("/login"));
    CHECK(!WebForm::isIndex("/favicon.ico"));
    CHECK(!WebForm::isIndex("/index.html/x"));
    CHECK(!WebForm::isIndex(""));
}

static void escapes_html()
{
    CHECK(WebForm::htmlEscape("<a href=\"x\">'&'</a>") ==
          "&lt;a href=&quot;x&quot;&gt;&#39;&amp;&#39;&lt;/a&gt;");
    CHECK(WebForm::htmlEscape("plain") == "plain");
}

/* A page of another site that points its name at the console sends its own name as Host. */
static void accepts_only_an_address_as_host()
{
    WebForm::Head head;
    CHECK(!WebForm::addressedByIp(head));
    head.host = "10.0.0.174";
    CHECK(WebForm::addressedByIp(head));
    head.host = "10.0.0.174:80";
    CHECK(WebForm::addressedByIp(head));
    head.host = "evil.example";
    CHECK(!WebForm::addressedByIp(head));
    head.host = "10.0.0.174.evil.example";
    CHECK(!WebForm::addressedByIp(head));
    head.host = "1.2.3";
    CHECK(!WebForm::addressedByIp(head));
    head.host = "1.2.3.4:";
    CHECK(!WebForm::addressedByIp(head));
    head.host = "1.2.3.4444";
    CHECK(!WebForm::addressedByIp(head));
}

int main()
{
    accepts_only_an_address_as_host();
    parses_post_head();
    parses_get_head_without_length();
    reads_host_and_origin();
    checks_origin();
    rejects_bad_heads();
    decodes_fields();
    escapes_html();
    recognizes_index_paths();
    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("all tests passed\n");
    return 0;
}
