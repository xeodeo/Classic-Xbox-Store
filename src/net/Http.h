#pragma once

// Minimal HTTP/HTTPS client: GET with redirects, chunked or Content-Length
// bodies. HTTPS through mbedTLS (TLS 1.2), with the certificate chain checked
// against the roots in assets/certs/roots.pem.
// Blocking: call it from a worker thread, never from the UI thread.
namespace Http
{
struct Response
{
    int status;                 // 200, 404... (0 if there was no answer)
    long long contentLength;    // -1 if the server does not send it
    char finalUrl[512];         // where the redirects ended
};

// Receives the body in pieces. Return false to stop the download.
typedef bool (*Sink)(const unsigned char* data, int length, void* user);

// `url` is already encoded (%20...). `extraHeaders`: "Name: value\r\n" lines or
// nullptr (for example the archive.org cookie). Returns false if the network,
// TLS or the sink failed; `error` says why, in the UI language.
bool get(const char* url, const char* extraHeaders, Sink sink, void* user, Response* response, char* error,
         int errorSize);

// HTTP proxy (CONNECT) forced for downloads, "ip:port"; "" lets store/Route
// choose. Encryption stays end to end: the proxy only sees which server is
// contacted.
void setProxy(const char* hostPort);
const char* proxy();

// Reused (keep-alive) connection for range requests on one file. No redirects:
// pass the final URL. Several at once share a download: the Xbox TCP stack
// does not scale its window (64 KB in flight at most), so at ~0.2 s round trip
// one connection stays under ~0.3 MB/s.
class RangeClient
{
public:
    RangeClient();
    ~RangeClient();
    // Fetches [start, start + length) into `out`. False on failure (the
    // connection is closed and the next call reconnects).
    bool fetch(const char* url, const char* extraHeaders, long long start, int length, unsigned char* out,
               char* error, int errorSize);
    void close();
    // Route for its requests: "ip:port" of a proxy, or "" for direct.
    // If the proxy does not open the tunnel, this connection goes direct.
    void setProxy(const char* hostPort);
    bool usingProxy() const { return m_proxyHost[0] != 0; }      // a proxy is set
    bool connectedViaProxy() const { return m_viaProxy; }        // the current connection uses it

private:
    bool m_viaProxy = false;
    void* m_connection = nullptr;
    char m_proxyHost[64] = "";
    int m_proxyPort = 0;
    char m_host[128] = "";
    int m_port = 0;
    bool m_secure = false;
};

// Request with a method and a body (form POST). `extraHeaders` must carry the
// Content-Type; this function adds Content-Length.
bool request(const char* method, const char* url, const char* extraHeaders, const void* body, int bodyLength,
             Sink sink, void* user, Response* response, char* error, int errorSize);

// Whole body into memory (malloc; release with free). For JSON and small
// images. Fails above `maxBytes`.
bool getToMemory(const char* url, const char* extraHeaders, int maxBytes, unsigned char** data, int* length,
                 Response* response, char* error, int errorSize);
bool postToMemory(const char* url, const char* extraHeaders, const void* body, int bodyLength, int maxBytes,
                  unsigned char** data, int* length, Response* response, char* error, int errorSize);
}
