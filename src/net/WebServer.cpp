#include "net/WebServer.h"

#include "XboxXtl.h"
#include "net/WebForm.h"
#include "store/Session.h"
#include "store/WebPages.h"
#include "system/Files.h"
#include "system/Log.h"
#include "ui/Lang.h"

#include <string.h>

#include <string>

namespace
{
const u_short kPort = 80;
const size_t kMaxHead = 4096;
const size_t kMaxBody = 4096;
// A slow client must not hold the only server thread: one deadline per request.
const DWORD kRequestDeadlineMs = 10000;
const DWORD kReceiveTimeoutMs = 2000;
const DWORD kSendTimeoutMs = 5000;
// The UI thread answers within a frame, unless it is busy exiting or launching a game.
const DWORD kAnswerTimeoutMs = 5000;

volatile LONG s_started = 0;
volatile LONG s_accepting = 0;

// One request at a time goes from the server thread to the UI thread.
enum class Slot { Empty, Posted, Taken, Answered };
Lock s_lock;
HANDLE s_answered = NULL;
Slot s_slot = Slot::Empty;
const WebRequest::Request* s_request = nullptr;
std::optional<WebServer::Response> s_response;

std::optional<WebServer::Response> askUi(const WebRequest::Request& request)
{
    {
        Guard guard(s_lock);
        s_request = &request;
        s_slot = Slot::Posted;
        ResetEvent(s_answered);
    }
    if (WaitForSingleObject(s_answered, kAnswerTimeoutMs) != WAIT_OBJECT_0) {
        Guard guard(s_lock);
        if (s_slot == Slot::Posted) {
            s_slot = Slot::Empty;
            return std::nullopt;
        }
    }
    // Taken: the UI thread is answering and `request` must outlive that.
    WaitForSingleObject(s_answered, INFINITE);
    Guard guard(s_lock);
    std::optional<WebServer::Response> response = std::move(s_response);
    s_response.reset();
    s_slot = Slot::Empty;
    return response;
}

void wipe(std::string& secret)
{
    volatile char* p = &secret[0];
    for (size_t i = 0; i < secret.size(); ++i) p[i] = 0;
    secret.clear();
}

bool receiveMore(SOCKET s, DWORD start, std::string& buffer)
{
    if (GetTickCount() - start > kRequestDeadlineMs) return false;
    char chunk[512];
    const int n = recv(s, chunk, sizeof(chunk), 0);
    if (n > 0) buffer.append(chunk, n);
    volatile char* p = chunk;
    for (size_t i = 0; i < sizeof(chunk); ++i) p[i] = 0;
    return n > 0;
}

// A request without Content-Length has no body, as RFC 9112 specifies.
// Strings are reserved up front: a reallocation would free a copy of the password unwiped.
std::optional<WebForm::Head> readRequest(SOCKET s, std::string& body)
{
    const DWORD start = GetTickCount();
    std::string buffer;
    buffer.reserve(kMaxHead + kMaxBody + 1024);
    size_t end;
    while ((end = buffer.find("\r\n\r\n")) == std::string::npos) {
        if (buffer.size() > kMaxHead || !receiveMore(s, start, buffer)) {
            wipe(buffer);
            return std::nullopt;
        }
    }
    std::optional<WebForm::Head> head = WebForm::parseHead(buffer.substr(0, end));
    const size_t length = head ? head->contentLength.value_or(0) : 0;
    while (head && length <= kMaxBody && buffer.size() - end - 4 < length) {
        if (!receiveMore(s, start, buffer)) head.reset();
    }
    if (head && length <= kMaxBody) {
        body.reserve(length);
        body.assign(buffer, end + 4, length);
    } else {
        head.reset();
    }
    wipe(buffer);
    return head;
}

void sendAll(SOCKET s, const std::string& data)
{
    size_t sent = 0;
    while (sent < data.size()) {
        const int n = send(s, data.data() + sent, static_cast<int>(data.size() - sent), 0);
        if (n <= 0) return;
        sent += static_cast<size_t>(n);
    }
}

void sendHtml(SOCKET s, const char* status, const std::string& html)
{
    sendAll(s, std::string("HTTP/1.0 ") + status +
                   "\r\nContent-Type: text/html; charset=utf-8\r\nCache-Control: no-store\r\n"
                   "Connection: close\r\nContent-Length: " + std::to_string(html.size()) + "\r\n\r\n" + html);
}

// A page of its own, for what the UI thread does not answer.
void sendPage(SOCKET s, const char* status, const std::string& content)
{
    sendHtml(s, status, WebPages::document({std::nullopt, std::string(), content, std::nullopt}));
}

void sendResponse(SOCKET s, const WebServer::Response& response)
{
    if (const WebServer::Html* html = std::get_if<WebServer::Html>(&response)) {
        sendHtml(s, "200 OK", html->document);
    } else {
        sendAll(s, "HTTP/1.0 303 See Other\r\nLocation: " + std::get<WebServer::Redirect>(response).location +
                       "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
    }
}

std::string closed()
{
    return WebPages::paragraph(tr(Msg::WebOpenSettingsScreen));
}

// Starts the sign-in; the settings page shows how it ends. A page to show
// instead when it cannot start.
std::optional<std::string> login(const std::string& body)
{
    std::optional<std::string> email = WebForm::field(body, "email");
    std::optional<std::string> password = WebForm::field(body, "password");
    std::optional<std::string> refused;
    if (!email || !password || email->empty() || password->empty())
        refused = WebPages::loginForm(std::string(tr(Msg::WebEnterCredentials)));
    else if (!Session::startLogin(email->c_str(), password->c_str()))
        refused = WebPages::loginForm(std::string(tr(Msg::WebSignInBusy)));
    if (email) wipe(*email);
    if (password) wipe(*password);
    return refused;
}

void handle(SOCKET s)
{
    std::string body;
    const std::optional<WebForm::Head> head = readRequest(s, body);
    if (!head) {
        sendPage(s, "400 Bad Request", WebPages::paragraph(tr(Msg::WebInvalidRequest)));
        return;
    }
    // A page of another site must not read or change the store through the browser.
    if (!WebForm::addressedByIp(*head) || (head->method == "POST" && !WebForm::sameOrigin(*head))) {
        sendPage(s, "403 Forbidden", WebPages::paragraph(tr(Msg::WebInvalidRequest)));
        wipe(body);
        return;
    }
    const std::variant<WebRequest::Request, WebRequest::Error> parsed = WebRequest::parse(head->method, head->path, body);
    if (const WebRequest::Error* error = std::get_if<WebRequest::Error>(&parsed)) {
        if (*error == WebRequest::Error::NotFound)
            sendPage(s, "404 Not Found", WebPages::paragraph(tr(Msg::WebNotFound)) + "<p><a href=\"/\">/</a></p>");
        else
            sendPage(s, "400 Bad Request", WebPages::paragraph(tr(Msg::WebInvalidRequest)));
    } else if (std::holds_alternative<WebRequest::Login>(std::get<WebRequest::Request>(parsed))) {
        if (s_accepting == 0) sendPage(s, "200 OK", closed());
        else if (const std::optional<std::string> refused = login(body)) sendPage(s, "200 OK", *refused);
        else sendResponse(s, WebServer::Redirect{"/settings"});
    } else if (const std::optional<WebServer::Response> response = askUi(std::get<WebRequest::Request>(parsed))) {
        sendResponse(s, *response);
    } else {
        sendPage(s, "503 Service Unavailable", WebPages::paragraph(tr(Msg::WebBusy)));
    }
    wipe(body);
}

DWORD WINAPI serverThread(void*)
{
    const SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in address;
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_port = htons(kPort);
    address.sin_addr.s_addr = INADDR_ANY;
    if (listener == INVALID_SOCKET || bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
        listen(listener, 4) != 0) {
        Log::write("web: cannot listen on port %d (%d)", kPort, WSAGetLastError());
        if (listener != INVALID_SOCKET) closesocket(listener);
        InterlockedExchange(&s_started, 0);   // the next network check tries again
        return 0;
    }
    Log::write("web: listening on port %d", kPort);
    for (;;) {
        const SOCKET client = accept(listener, NULL, NULL);
        if (client == INVALID_SOCKET) {
            Sleep(1000);
            continue;
        }
        const DWORD receiveTimeout = kReceiveTimeoutMs, sendTimeout = kSendTimeoutMs;
        setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&receiveTimeout),
                   sizeof(receiveTimeout));
        setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&sendTimeout), sizeof(sendTimeout));
        handle(client);
        closesocket(client);
    }
}
} // namespace

namespace WebServer
{
void start()
{
    if (InterlockedCompareExchange(&s_started, 1, 0) != 0) return;
    if (!s_answered) s_answered = CreateEvent(NULL, TRUE, FALSE, NULL);
    if (!s_answered) {
        Log::write("web: cannot create the answer event");
        InterlockedExchange(&s_started, 0);
        return;
    }
    HANDLE h = CreateThread(NULL, 64 * 1024, serverThread, NULL, 0, NULL);
    if (h) {
        CloseHandle(h);
    } else {
        Log::write("web: cannot create server thread");
        InterlockedExchange(&s_started, 0);
    }
}

void setAccepting(bool accepting)
{
    InterlockedExchange(&s_accepting, accepting ? 1 : 0);
}

void serve(const std::function<Response(const WebRequest::Request&)>& answer)
{
    const WebRequest::Request* request;
    {
        Guard guard(s_lock);
        if (s_slot != Slot::Posted) return;
        s_slot = Slot::Taken;
        request = s_request;
    }
    Response response = answer(*request);
    {
        Guard guard(s_lock);
        s_response = std::move(response);
        s_slot = Slot::Answered;
    }
    SetEvent(s_answered);
}
} // namespace WebServer
