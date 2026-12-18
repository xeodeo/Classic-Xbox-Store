#pragma once

#include <optional>
#include <string>

// archive.org session: T:\ia_session.json (from signing in on the console)
// or D:\ia_session.json (copied from the PC by Classic Xbox Loader; same format).
namespace Session
{
// Reads the file once; reload() reads it again.
bool loggedIn();
void reload();

const char* user();               // email or name, "" without a session
// "Cookie: logged-in-user=...; logged-in-sig=...\r\n", or "" without a session.
const char* cookieHeader();

// Sign in from the console: POST to the official archive.org service
// (services/xauthn, used by its "ia" program). The password is not stored,
// only the returned cookies, in T:\ia_session.json.
enum class Login { Idle, Working, Ok, Failed };
// False when a login is already running; nothing changes then.
bool startLogin(const char* email, const char* password);
Login loginState();
const char* loginMessage();
// Copy of the message, safe to take from another thread.
std::string loginMessageText();
// Signs out on the console (deletes T:\ia_session.json).
void logout();
enum class Source { Console, Pc };
// Where the session file came from; empty without a session.
std::optional<Source> source();
}
