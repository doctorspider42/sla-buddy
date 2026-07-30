#pragma once
#include <string>
#include <vector>

namespace sb {

struct HttpRequest {
    std::string method = "GET";
    std::string url;
    std::vector<std::string> headers;   // "Name: value"
    std::string body;
    int timeoutMs = 60000;
    bool insecure = false;              // skip TLS verification (self-signed servers)
};

struct HttpResponse {
    bool transportOk = false;   // curl itself ran and got a reply
    int status = 0;
    std::string body;
    std::string error;
    double seconds = 0.0;

    bool ok() const { return transportOk && status >= 200 && status < 300; }
    std::string failureReason() const;
};

// HTTPS is done through the curl executable: it is present on Windows 10+,
// macOS and every mainstream Linux, and it keeps the app free of a TLS
// dependency that would have to be built per platform.
HttpResponse httpRequest(const HttpRequest& req);

// Path/name of the curl executable used for HTTP, IMAP and SMTP.
const char* curlExe();
bool curlAvailable();
std::string curlVersion();

} // namespace sb
