#include "store/Session.h"

#include "ui/Lang.h"

#include "XboxXtl.h"
#include "net/Http.h"
#include "store/Catalog.h"
#include "system/Files.h"
#include "system/Log.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <string>
#include <vector>

namespace
{
const char kConsolePath[] = "T:\\ia_session.json";
const char kPcPath[] = "D:\\ia_session.json";

bool s_loaded;
std::string s_user;
std::string s_cookie;
std::optional<Session::Source> s_source;

Lock s_lock;
volatile Session::Login s_login = Session::Login::Idle;
char s_loginMessage[160];
std::string s_loginEmail, s_loginPassword;

// Next JSON string from `p` (no unusual escapes: cookies and email addresses).
bool nextString(const char*& p, const char* end, std::string& out)
{
    while (p < end && *p != '"') {
        if (*p == '}') return false;
        ++p;
    }
    if (p >= end) return false;
    const char* start = ++p;
    while (p < end && *p != '"') p += (*p == '\\') ? 2 : 1;
    out.assign(start, p < end ? p : end);
    if (p < end) ++p;
    return true;
}

// "key": "value" inside `text`. False if absent.
bool stringField(const std::string& text, const char* key, std::string& out)
{
    const std::string quoted = std::string("\"") + key + "\"";
    const size_t at = text.find(quoted);
    if (at == std::string::npos) return false;
    const char* p = text.c_str() + at + quoted.size();
    const char* end = text.c_str() + text.size();
    while (p < end && (*p == ' ' || *p == ':')) ++p;
    if (p >= end || *p != '"') return false;
    return nextString(p, end, out);
}

// Reads the "cookies": {"name": "value", ...} object and turns it into "a=b; c=d".
std::string cookiesFrom(const std::string& text)
{
    const size_t at = text.find("\"cookies\"");
    if (at == std::string::npos) return "";
    const char* p = static_cast<const char*>(memchr(text.c_str() + at, '{', text.size() - at));
    if (!p) return "";
    const char* end = text.c_str() + text.size();
    ++p;
    std::string header, name, value;
    while (nextString(p, end, name) && nextString(p, end, value)) {
        if (!header.empty()) header += "; ";
        header += name + "=" + value;
    }
    return header;
}

void load()
{
    s_loaded = true;
    s_user.clear();
    s_cookie.clear();
    s_source.reset();
    std::vector<unsigned char> bytes;
    // The console file first: signing in here overrides the copy from the PC.
    if (Files::readAll(kConsolePath, bytes)) s_source = Session::Source::Console;
    else if (Files::readAll(kPcPath, bytes)) s_source = Session::Source::Pc;
    else return;
    const std::string text(bytes.begin(), bytes.end());
    stringField(text, "username", s_user);
    const std::string header = cookiesFrom(text);
    if (header.find("logged-in-sig=") == std::string::npos) return;   // not valid without a signature
    s_cookie = "Cookie: " + header + "\r\n";
}

void setLogin(Session::Login state, const char* message)
{
    Guard guard(s_lock);
    _snprintf(s_loginMessage, sizeof(s_loginMessage) - 1, "%s", message);
    s_login = state;
}

DWORD WINAPI loginThread(void*)
{
    std::string email, password;
    {
        Guard guard(s_lock);
        email.swap(s_loginEmail);
        password.swap(s_loginPassword);
    }
    std::string body = "email=" + Catalog::urlEncode(email) + "&password=" + Catalog::urlEncode(password);
    password.assign(password.size(), '\0');
    unsigned char* data = nullptr;
    int length = 0;
    Http::Response response;
    char error[160];
    const bool ok = Http::postToMemory("https://archive.org/services/xauthn/?op=login",
                                       "Content-Type: application/x-www-form-urlencoded\r\n", body.data(),
                                       static_cast<int>(body.size()), 64 * 1024, &data, &length, &response, error,
                                       sizeof(error));
    body.assign(body.size(), '\0');
    if (!ok) {
        // With invalid credentials archive.org answers 401.
        Log::write("session: sign-in failed (HTTP %d, %s)", response.status, error);
        setLogin(Session::Login::Failed, response.status == 401 ? tr(Msg::LoginWrongCredentials)
                                                                 : tr(Msg::LoginCannotConnect));
        return 0;
    }
    const std::string reply(reinterpret_cast<char*>(data), length);
    free(data);
    const std::string cookies = cookiesFrom(reply);
    if (reply.find("\"success\":true") == std::string::npos || cookies.find("logged-in-sig=") == std::string::npos) {
        Log::write("session: response has no cookies");
        setLogin(Session::Login::Failed, tr(Msg::LoginNoSession));
        return 0;
    }
    // Same format as the ia_session.json of Classic Xbox Loader.
    std::string cookieObject;
    const char* p = reply.c_str() + reply.find("\"cookies\"");
    p = strchr(p, '{');
    const char* close = p ? strchr(p, '}') : nullptr;
    if (p && close) cookieObject.assign(p, close + 1);
    std::string screenName;
    stringField(reply, "screenname", screenName);
    const std::string file = "{\"logged_in\": true, \"username\": \"" + (screenName.empty() ? email : screenName) +
                             "\", \"cookies\": " + cookieObject + "}";
    if (!Files::writeDurable(kConsolePath, file.data(), file.size())) {
        setLogin(Session::Login::Failed, tr(Msg::LoginCannotSave));
        return 0;
    }
    load();
    Log::write("session: signed in as %s", s_user.c_str());
    char message[160];
    _snprintf(message, sizeof(message), tr(Msg::LoginDone), s_user.c_str());
    setLogin(Session::Login::Ok, message);
    return 0;
}
} // namespace

namespace Session
{
bool loggedIn()
{
    if (!s_loaded) load();
    return !s_cookie.empty();
}

void reload()
{
    load();
}

const char* user()
{
    if (!s_loaded) load();
    return s_cookie.empty() ? "" : s_user.c_str();
}

const char* cookieHeader()
{
    if (!s_loaded) load();
    return s_cookie.c_str();
}

std::optional<Source> source()
{
    if (!s_loaded) load();
    return s_cookie.empty() ? std::nullopt : s_source;
}

bool startLogin(const char* email, const char* password)
{
    {
        // Checked and set together: the console keyboard and the web page can both start one.
        Guard guard(s_lock);
        if (s_login == Login::Working) return false;
        s_loginEmail = email;
        s_loginPassword = password;
        _snprintf(s_loginMessage, sizeof(s_loginMessage) - 1, "%s", tr(Msg::SigningIn));
        s_login = Login::Working;
    }
    HANDLE h = CreateThread(NULL, 256 * 1024, loginThread, NULL, 0, NULL);
    if (h) CloseHandle(h);
    else setLogin(Login::Failed, tr(Msg::SignInFailed));
    return true;
}

Login loginState()
{
    return s_login;
}

const char* loginMessage()
{
    return s_loginMessage;
}

std::string loginMessageText()
{
    Guard guard(s_lock);
    return s_loginMessage;
}

void logout()
{
    DeleteFileA(kConsolePath);
    load();
    Log::write("session: signed out on the console");
    setLogin(Login::Idle, "");
}
} // namespace Session
