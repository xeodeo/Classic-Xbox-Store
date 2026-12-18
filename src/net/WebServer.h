#pragma once

#include "net/WebRequest.h"

#include <functional>
#include <string>
#include <variant>

// The console's web page: http://<console IP>/ shows the store, the queue, the
// installed games and the settings, and takes the archive.org sign-in.
// Plain HTTP: the password crosses the local network unencrypted.
namespace WebServer
{
// Starts the server thread on port 80 once. Call after Network::initialize().
void start();

// Credentials are accepted only while this is true: the Account screen is open
// and its on-screen keyboard is not.
void setAccepting(bool accepting);

struct Html
{
    std::string document;
};
struct Redirect
{
    std::string location;   // a local path
};
using Response = std::variant<Html, Redirect>;

// UI thread, once per frame: answers the request that waits for it, if any.
// Every request but the sign-in runs here, beside the rest of the UI state.
void serve(const std::function<Response(const WebRequest::Request&)>& answer);
}
