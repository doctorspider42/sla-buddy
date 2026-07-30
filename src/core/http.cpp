#include "core/http.h"

#include <algorithm>
#include <cstdlib>

#include "core/log.h"
#include "core/paths.h"
#include "core/process.h"
#include "core/strutil.h"

namespace sb {

const char* curlExe() {
#if defined(_WIN32)
    return "curl.exe";
#else
    return "curl";
#endif
}

std::string curlVersion() {
    ProcessResult r = runProcess(curlExe(), {"--version"}, {}, 5000);
    if (!r.started) return {};
    auto lines = splitLines(r.out);
    return lines.empty() ? std::string() : lines.front();
}

bool curlAvailable() {
    static int cached = -1;
    if (cached < 0) cached = curlVersion().empty() ? 0 : 1;
    return cached == 1;
}

std::string HttpResponse::failureReason() const {
    if (!transportOk) return error.empty() ? "no response" : error;
    if (status < 200 || status >= 300) {
        std::string detail = truncate(trim(body), 400);
        return "HTTP " + std::to_string(status) + (detail.empty() ? "" : ": " + detail);
    }
    return {};
}

HttpResponse httpRequest(const HttpRequest& req) {
    HttpResponse res;
    if (!curlAvailable()) {
        res.error = "curl was not found on PATH - install curl to enable HTTP requests";
        return res;
    }

    std::string tag = newId("http");
    std::string bodyPath = tempDir() + "/" + tag + ".req";
    std::string outPath = tempDir() + "/" + tag + ".res";

    std::vector<std::string> args = {
        "-sS", "--location", "--max-time", std::to_string(std::max(1, req.timeoutMs / 1000)),
        "-X", req.method, "-o", outPath, "-w", "%{http_code}", req.url,
    };
    if (req.insecure) args.push_back("--insecure");
    for (const auto& h : req.headers) {
        args.push_back("-H");
        args.push_back(h);
    }
    if (!req.body.empty()) {
        if (!writeFile(bodyPath, req.body)) {
            res.error = "could not write the request body to " + bodyPath;
            return res;
        }
        args.push_back("--data-binary");
        args.push_back("@" + bodyPath);
    }

    ProcessResult proc = runProcess(curlExe(), args, {}, req.timeoutMs + 5000);
    res.seconds = proc.seconds;
    readFile(outPath, res.body);
    removeFile(outPath);
    if (!req.body.empty()) removeFile(bodyPath);

    if (!proc.started) {
        res.error = "could not run curl";
        return res;
    }
    if (proc.timedOut) {
        res.error = "request timed out after " + humanDuration(proc.seconds);
        return res;
    }
    if (proc.exitCode != 0) {
        res.error = trim(proc.err).empty() ? ("curl exit code " + std::to_string(proc.exitCode))
                                           : truncate(trim(proc.err), 300);
        return res;
    }

    res.transportOk = true;
    res.status = atoi(trim(proc.out).c_str());
    return res;
}

} // namespace sb
