#pragma once
#include <atomic>
#include <functional>
#include <map>
#include <string>

namespace sb {

// One request as the loopback receiver saw it.
struct LoopbackRequest {
    std::string method = "GET";
    std::string path;                             // "/slack/callback"
    std::map<std::string, std::string> query;     // already percent-decoded
    std::map<std::string, std::string> headers;   // names lower-cased
    std::string body;                             // POST/PUT payload, if any

    std::string header(const std::string& lowerCaseName) const;
};

// What the receiver answers with. The default is the OAuth case: an HTML page a
// browser shows the user.
struct LoopbackReply {
    int status = 200;
    std::string contentType = "text/html; charset=utf-8";
    std::string body;
};

// A tiny HTTP receiver bound to 127.0.0.1, used to catch an OAuth redirect on
// its way back from the browser. It exists for the few seconds a login takes:
// nothing outside this machine can reach the loopback interface, and the socket
// is closed again as soon as the answer arrived.
//
// The socket handle is kept as a long long so that <windows.h> stays out of
// every file that wants to start a login.
class LoopbackServer {
public:
    LoopbackServer() = default;
    ~LoopbackServer();
    LoopbackServer(const LoopbackServer&) = delete;
    LoopbackServer& operator=(const LoopbackServer&) = delete;

    // Port 0 asks the system for a free one - only useful when the redirect
    // address does not have to be registered with the provider in advance.
    bool listenOn(int port, std::string& error);
    int port() const { return port_; }
    bool listening() const { return socket_ != -1; }

    // Waits for one request, answers it with `replyHtml` and returns what was
    // asked for. False means the timeout ran out or stop() was called. It may
    // be called again for the next request: a browser also asks for
    // /favicon.ico, and that must not be mistaken for the redirect.
    bool waitForRequest(int timeoutMs, LoopbackRequest& out, const std::string& replyHtml);

    // The same, with the answer under the caller's control. A webhook receiver
    // wants to reply with JSON and a status of its own choosing, and it wants to
    // decide what to answer only after it has seen the request - so the reply is
    // built by a callback rather than passed in.
    bool waitForRequest(int timeoutMs, LoopbackRequest& out,
                        const std::function<LoopbackReply(const LoopbackRequest&)>& respond);

    // Lets a waiting waitForRequest() give up. Safe to call from another thread.
    void stop();
    void close();

private:
    long long socket_ = -1;
    int port_ = 0;
    std::atomic<bool> stopped_{false};
};

} // namespace sb
