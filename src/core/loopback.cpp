#include "core/loopback.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <string>

#include "core/log.h"
#include "core/strutil.h"

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
using socket_t = SOCKET;
using socklen_type = int;
#define SB_INVALID_SOCKET INVALID_SOCKET
#define SB_CLOSE_SOCKET closesocket
#else
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
using socket_t = int;
using socklen_type = socklen_t;
#define SB_INVALID_SOCKET (-1)
#define SB_CLOSE_SOCKET ::close
#endif

namespace sb {
namespace {

constexpr const char* kSrc = "loopback";
// Generous enough for a ticket system's webhook payload, small enough that a
// broken client cannot make the app eat memory.
constexpr size_t kMaxRequestBytes = 512 * 1024;

#if defined(_WIN32)
// Winsock has to be started once per process. GLFW does it too, but relying on
// that would make this file depend on the order the interface is created in.
bool winsockReady() {
    static bool ready = [] {
        WSADATA data;
        return WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();
    return ready;
}
std::string socketError() { return "winsock error " + std::to_string(WSAGetLastError()); }
#else
bool winsockReady() { return true; }
std::string socketError() { return std::string(strerror(errno)); }
#endif

socket_t handleOf(long long value) { return (socket_t)value; }

// Waits until the socket has something to read. -1 error, 0 timeout, 1 ready.
int waitReadable(socket_t sock, int timeoutMs) {
    fd_set set;
    FD_ZERO(&set);
    FD_SET(sock, &set);
    timeval tv;
    tv.tv_sec = timeoutMs / 1000;
    tv.tv_usec = (timeoutMs % 1000) * 1000;
    int ready = ::select((int)sock + 1, &set, nullptr, nullptr, &tv);
#if !defined(_WIN32)
    if (ready < 0 && errno == EINTR) return 0;
#endif
    return ready;
}

void sendAll(socket_t sock, const std::string& data) {
    size_t sent = 0;
    while (sent < data.size()) {
        int chunk = ::send(sock, data.data() + sent, (int)(data.size() - sent), 0);
        if (chunk <= 0) return;
        sent += (size_t)chunk;
    }
}

// "GET /slack/callback?code=1&state=2 HTTP/1.1" -> method, path, decoded query.
bool parseRequestLine(const std::string& line, LoopbackRequest& out) {
    size_t start = line.find(' ');
    if (start == std::string::npos) return false;
    out.method = line.substr(0, start);
    size_t end = line.find(' ', start + 1);
    std::string target = line.substr(start + 1, end == std::string::npos ? std::string::npos
                                                                         : end - start - 1);
    if (target.empty()) return false;

    size_t mark = target.find('?');
    out.path = mark == std::string::npos ? target : target.substr(0, mark);
    if (mark == std::string::npos) return true;

    for (const auto& pair : split(target.substr(mark + 1), '&')) {
        if (pair.empty()) continue;
        size_t eq = pair.find('=');
        std::string key = eq == std::string::npos ? pair : pair.substr(0, eq);
        std::string value = eq == std::string::npos ? std::string() : pair.substr(eq + 1);
        out.query[urlDecode(key)] = urlDecode(value);
    }
    return true;
}

std::string statusLine(int status) {
    switch (status) {
        case 200: return "200 OK";
        case 202: return "202 Accepted";
        case 204: return "204 No Content";
        case 400: return "400 Bad Request";
        case 401: return "401 Unauthorized";
        case 404: return "404 Not Found";
        case 413: return "413 Payload Too Large";
        default:  return std::to_string(status) + " Status";
    }
}

// "Content-Type: application/json" -> headers["content-type"].
void parseHeaders(const std::string& block, LoopbackRequest& out) {
    size_t pos = 0;
    while (pos < block.size()) {
        size_t end = block.find("\r\n", pos);
        if (end == std::string::npos) end = block.size();
        std::string line = block.substr(pos, end - pos);
        pos = end + 2;
        size_t colon = line.find(':');
        if (colon == std::string::npos) continue;
        out.headers[toLower(trim(line.substr(0, colon)))] = trim(line.substr(colon + 1));
    }
}

} // namespace

std::string LoopbackRequest::header(const std::string& lowerCaseName) const {
    auto it = headers.find(lowerCaseName);
    return it == headers.end() ? std::string() : it->second;
}

LoopbackServer::~LoopbackServer() { close(); }

bool LoopbackServer::listenOn(int port, std::string& error) {
    if (!winsockReady()) {
        error = "the network stack could not be initialised";
        return false;
    }
    close();
    stopped_ = false;

    socket_t sock = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock == SB_INVALID_SOCKET) {
        error = "could not create a socket: " + socketError();
        return false;
    }

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons((unsigned short)port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);   // never reachable from outside
    if (::bind(sock, (sockaddr*)&address, sizeof(address)) != 0) {
        error = "port " + std::to_string(port) + " is already in use (" + socketError() + ")";
        SB_CLOSE_SOCKET(sock);
        return false;
    }
    // A webhook receiver is polled rather than blocked on accept(), so the
    // backlog is what holds the calls that arrive between two checks.
    if (::listen(sock, 32) != 0) {
        error = "could not listen on port " + std::to_string(port) + ": " + socketError();
        SB_CLOSE_SOCKET(sock);
        return false;
    }

    socklen_type size = sizeof(address);
    if (::getsockname(sock, (sockaddr*)&address, &size) == 0) port_ = ntohs(address.sin_port);
    else port_ = port;

    socket_ = (long long)sock;
    SB_LOG_DEBUG(kSrc, "listening on 127.0.0.1:" + std::to_string(port_));
    return true;
}

bool LoopbackServer::waitForRequest(int timeoutMs, LoopbackRequest& out,
                                    const std::string& replyHtml) {
    return waitForRequest(timeoutMs, out, [&replyHtml](const LoopbackRequest&) {
        LoopbackReply reply;
        reply.body = replyHtml;
        return reply;
    });
}

bool LoopbackServer::waitForRequest(
    int timeoutMs, LoopbackRequest& out,
    const std::function<LoopbackReply(const LoopbackRequest&)>& respond) {
    if (socket_ == -1) return false;
    socket_t server = handleOf(socket_);

    // Polled in short slices rather than blocked on accept(), so that stop()
    // from the interface thread is noticed within a fraction of a second.
    int waited = 0;
    socket_t client = SB_INVALID_SOCKET;
    while (waited < timeoutMs) {
        if (stopped_) return false;
        int slice = std::min(200, timeoutMs - waited);
        int ready = waitReadable(server, slice);
        if (ready < 0) return false;
        waited += slice;
        if (ready == 0) continue;
        client = ::accept(server, nullptr, nullptr);
        if (client == SB_INVALID_SOCKET) continue;
        break;
    }
    if (client == SB_INVALID_SOCKET) return false;

    // First the head, which is the whole request for a GET.
    std::string request;
    while (request.find("\r\n\r\n") == std::string::npos && request.size() < kMaxRequestBytes) {
        if (waitReadable(client, 5000) != 1) break;
        char buffer[4096];
        int got = ::recv(client, buffer, (int)sizeof(buffer), 0);
        if (got <= 0) break;
        request.append(buffer, (size_t)got);
    }

    LoopbackRequest parsed;
    bool ok = parseRequestLine(request.substr(0, request.find("\r\n")), parsed);
    size_t headEnd = request.find("\r\n\r\n");
    if (ok && headEnd != std::string::npos) {
        size_t firstLine = request.find("\r\n");
        parseHeaders(request.substr(firstLine + 2, headEnd - firstLine), parsed);
        parsed.body = request.substr(headEnd + 4);

        // A POST body may still be on its way: keep reading until Content-Length
        // is satisfied. Without a length (chunked, or a client that leaves it
        // out) whatever arrived with the head is what we work with.
        size_t expected = 0;
        std::string lengthHeader = parsed.header("content-length");
        if (!lengthHeader.empty()) {
            long long value = std::atoll(lengthHeader.c_str());
            if (value > 0) expected = std::min((size_t)value, kMaxRequestBytes);
        }
        while (parsed.body.size() < expected) {
            if (waitReadable(client, 5000) != 1) break;
            char buffer[4096];
            int got = ::recv(client, buffer, (int)sizeof(buffer), 0);
            if (got <= 0) break;
            parsed.body.append(buffer, (size_t)got);
        }
    }

    LoopbackReply reply;
    if (ok) {
        reply = respond(parsed);
    } else {
        reply.status = 400;
        reply.body = "<h1>Bad request</h1>";
    }
    std::string response = "HTTP/1.1 " + statusLine(reply.status) + "\r\n" +
                           "Content-Type: " + reply.contentType + "\r\n" +
                           "Content-Length: " + std::to_string(reply.body.size()) + "\r\n" +
                           "Cache-Control: no-store\r\n" + "Connection: close\r\n\r\n" + reply.body;
    sendAll(client, response);
    SB_CLOSE_SOCKET(client);

    if (!ok) return false;
    out = std::move(parsed);
    return true;
}

void LoopbackServer::stop() { stopped_ = true; }

void LoopbackServer::close() {
    if (socket_ == -1) return;
    SB_CLOSE_SOCKET(handleOf(socket_));
    socket_ = -1;
}

} // namespace sb
