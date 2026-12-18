#pragma once

#include <stdint.h>

// XNet (the XDK network stack) and TCP sockets. Based on XboxNetwork from OptiCraft.
namespace Network
{
// XNetStartup without security (the only way to reach ordinary servers)
// plus WSAStartup, then waits for a DHCP address. Safe to call repeatedly.
bool initialize();

bool cableConnected();

// Console IP ("192.168.0.3"), or "" while it has none.
void localAddress(char* out, int size);

// XNET_GET_XNADDR_* flags (DHCP, gateway, DNS configured...).
unsigned long addressFlags();
bool hasGateway();
bool hasDnsServer();

// host: IPv4 text or a name. Tries the Xbox DNS (XNetDnsLookup) and, if it
// does not answer, asks 1.1.1.1 and 8.8.8.8 over UDP. `via` names the server
// that answered ("Xbox", "1.1.1.1", ...). Address in network byte order.
bool resolveIPv4(const char* host, unsigned long* address, const char** via = nullptr);
void formatIPv4(unsigned long address, char* out, int size);

const intptr_t kInvalidSocket = -1;

// On failure lastError() says why: WSAETIMEDOUT (10060) if nothing answered
// within `timeoutMs`, or the socket error (10061 refused, 10065 no route...).
// `blocking`: plain connect(), which waits as long as XNet decides (for comparison).
intptr_t tcpConnect(unsigned long address, int port, int timeoutMs, bool blocking = false);

// After connecting, put the socket in blocking mode (recv wakes as soon as data
// arrives; timeout through SO_RCVTIMEO) instead of non-blocking plus waiting.
void setBlockingStreams(bool blocking);
int tcpRecv(intptr_t socket, char* buffer, int length);          // > 0 bytes, <= 0 closed or error
int tcpSend(intptr_t socket, const char* buffer, int length);    // bytes sent, <= 0 error
void tcpClose(intptr_t socket);
int lastError();
}
