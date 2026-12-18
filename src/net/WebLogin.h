#pragma once

// Web page for the archive.org login: http://<console IP>/ takes the email and
// password from a browser on the local network and starts Session::startLogin.
// Plain HTTP: the password crosses the local network unencrypted.
namespace WebLogin
{
// Starts the server thread on port 80 once. Call after Network::initialize().
void start();

// Credentials are accepted only while this is true: the Account screen is open
// and its on-screen keyboard is not.
void setAccepting(bool accepting);
}
