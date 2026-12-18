#include "net/WebLogin.h"

#include "XboxXtl.h"
#include "net/WebForm.h"
#include "store/Session.h"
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
// Longer than a login takes on a slow connection.
const DWORD kLoginTimeoutMs = 60000;

volatile LONG s_started = 0;
volatile LONG s_accepting = 0;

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

void sendPage(SOCKET s, const char* status, const std::string& content)
{
    const std::string html =
        "<!DOCTYPE html><html><head><meta charset=\"utf-8\">"
        "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">"
        "<title>Classic Xbox Store</title><style>"
        "body{font-family:sans-serif;max-width:26em;margin:3em auto;padding:0 1em;background:#111;color:#eee}"
        "input{display:block;width:100%;box-sizing:border-box;margin:.3em 0 1em;padding:.5em;font-size:1em}"
        "button{padding:.6em 1.2em;font-size:1em}a{color:#7c7}"
        "</style></head><body><h1>" + WebForm::htmlEscape(tr("Cuenta de archive.org")) + "</h1>" + content +
        "</body></html>";
    sendAll(s, std::string("HTTP/1.0 ") + status +
                   "\r\nContent-Type: text/html; charset=utf-8\r\nCache-Control: no-store\r\n"
                   "Connection: close\r\nContent-Length: " + std::to_string(html.size()) + "\r\n\r\n" + html);
}

std::string paragraph(const char* text)
{
    return "<p>" + WebForm::htmlEscape(text) + "</p>";
}

std::string form(const char* notice)
{
    return (notice ? paragraph(notice) : std::string()) +
           "<form method=\"post\" action=\"/login\">"
           "<label>" + WebForm::htmlEscape(tr("Correo")) +
           "<input name=\"email\" type=\"email\" autocomplete=\"username\" required></label>"
           "<label>" + WebForm::htmlEscape(tr("Contrasena")) +
           "<input name=\"password\" type=\"password\" autocomplete=\"current-password\" required></label>"
           "<button type=\"submit\">" + WebForm::htmlEscape(tr("Iniciar sesion")) + "</button></form>" +
           paragraph(tr("La contrasena no se guarda: solo la sesion que devuelve archive.org."));
}

std::string closed()
{
    return paragraph(tr("Abre la pantalla de cuenta en la consola (Start) para iniciar sesion desde aqui."));
}

std::string login(const std::string& body)
{
    std::optional<std::string> email = WebForm::field(body, "email");
    std::optional<std::string> password = WebForm::field(body, "password");
    std::string result;
    if (!email || !password || email->empty() || password->empty()) {
        result = form(tr("Escribe el correo y la contrasena."));
    } else if (!Session::startLogin(email->c_str(), password->c_str())) {
        result = form(tr("Ya se esta iniciando una sesion."));
    } else {
        const DWORD start = GetTickCount();
        while (Session::loginState() == Session::Login::Working && GetTickCount() - start < kLoginTimeoutMs)
            Sleep(200);
        const std::string message = Session::loginMessageText();
        if (Session::loginState() == Session::Login::Ok)
            result = paragraph(message.c_str()) + paragraph(tr("Ya puedes cerrar esta pagina."));
        else
            result = form(message.c_str());
    }
    if (email) wipe(*email);
    if (password) wipe(*password);
    return result;
}

void handle(SOCKET s)
{
    std::string body;
    const std::optional<WebForm::Head> head = readRequest(s, body);
    const bool accepting = s_accepting != 0;
    if (!head) {
        sendPage(s, "400 Bad Request", paragraph(tr("Peticion no valida.")));
    } else if (WebForm::isIndex(head->path) && head->method == "GET") {
        sendPage(s, "200 OK", accepting ? form(nullptr) : closed());
    } else if (head->path == "/login" && head->method == "POST") {
        if (!WebForm::sameOrigin(*head))
            sendPage(s, "403 Forbidden", paragraph(tr("Peticion no valida.")));
        else
            sendPage(s, "200 OK", accepting ? login(body) : closed());
    } else {
        sendPage(s, "404 Not Found", paragraph(tr("No existe.")) + "<p><a href=\"/\">/</a></p>");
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
        Log::write("web: no se puede escuchar en el puerto %d (%d)", kPort, WSAGetLastError());
        if (listener != INVALID_SOCKET) closesocket(listener);
        InterlockedExchange(&s_started, 0);   // the next network check tries again
        return 0;
    }
    Log::write("web: escuchando en el puerto %d", kPort);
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

namespace WebLogin
{
void start()
{
    if (InterlockedCompareExchange(&s_started, 1, 0) != 0) return;
    HANDLE h = CreateThread(NULL, 64 * 1024, serverThread, NULL, 0, NULL);
    if (h) {
        CloseHandle(h);
    } else {
        Log::write("web: no se pudo crear el hilo");
        InterlockedExchange(&s_started, 0);
    }
}

void setAccepting(bool accepting)
{
    InterlockedExchange(&s_accepting, accepting ? 1 : 0);
}
} // namespace WebLogin
