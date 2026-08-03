#include "services/email_service.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <sstream>

#include "core/http.h"
#include "core/log.h"
#include "core/paths.h"
#include "core/process.h"
#include "core/strutil.h"

namespace sb {
namespace {

constexpr const char* kSrc = "email";

struct ImapTarget {
    std::string url;        // imaps://host:port/FOLDER
    std::string user;
    std::string password;
    bool insecure = false;
};

std::string urlEncodePath(const std::string& s) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : s) {
        if (isalnum(c) || c == '.' || c == '-' || c == '_' || c == '~' || c == '/') {
            out.push_back((char)c);
        } else {
            out.push_back('%');
            out.push_back(hex[c >> 4]);
            out.push_back(hex[c & 0xf]);
        }
    }
    return out;
}

ImapTarget imapTarget(const Connection& conn, const std::string& folder) {
    ImapTarget t;
    std::string host = trim(conn.param("imap_host"));
    int port = conn.paramInt("imap_port", 993);
    std::string scheme = (port == 143) ? "imap" : "imaps";
    std::string f = folder.empty() ? conn.param("imap_folder", "INBOX") : folder;
    t.url = scheme + "://" + host + ":" + std::to_string(port) + "/" + urlEncodePath(f);
    t.user = resolveSecret(conn.param("imap_user"));
    t.password = resolveSecret(conn.param("imap_password"));
    t.insecure = conn.paramBool("insecure_tls", false);
    return t;
}

std::vector<std::string> curlAuthArgs(const ImapTarget& t) {
    std::vector<std::string> args = {"-sS", "--user", t.user + ":" + t.password};
    if (t.insecure) args.push_back("--insecure");
    return args;
}

// ------------------------------------------------------------------ decoding
int b64Value(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

std::string base64Decode(const std::string& in) {
    std::string out;
    int buffer = 0, bits = 0;
    for (char c : in) {
        int v = b64Value(c);
        if (v < 0) continue;
        buffer = (buffer << 6) | v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back((char)((buffer >> bits) & 0xff));
        }
    }
    return out;
}

std::string base64Encode(const std::string& in) {
    static const char* tbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    size_t i = 0;
    while (i + 2 < in.size()) {
        unsigned v = ((unsigned char)in[i] << 16) | ((unsigned char)in[i + 1] << 8) |
                     (unsigned char)in[i + 2];
        out.push_back(tbl[(v >> 18) & 0x3f]);
        out.push_back(tbl[(v >> 12) & 0x3f]);
        out.push_back(tbl[(v >> 6) & 0x3f]);
        out.push_back(tbl[v & 0x3f]);
        i += 3;
    }
    size_t rest = in.size() - i;
    if (rest == 1) {
        unsigned v = (unsigned char)in[i] << 16;
        out.push_back(tbl[(v >> 18) & 0x3f]);
        out.push_back(tbl[(v >> 12) & 0x3f]);
        out += "==";
    } else if (rest == 2) {
        unsigned v = ((unsigned char)in[i] << 16) | ((unsigned char)in[i + 1] << 8);
        out.push_back(tbl[(v >> 18) & 0x3f]);
        out.push_back(tbl[(v >> 12) & 0x3f]);
        out.push_back(tbl[(v >> 6) & 0x3f]);
        out.push_back('=');
    }
    return out;
}

std::string quotedPrintableDecode(const std::string& in, bool underscoreIsSpace) {
    std::string out;
    for (size_t i = 0; i < in.size(); ++i) {
        char c = in[i];
        if (c == '=' && i + 1 < in.size()) {
            if (in[i + 1] == '\r' || in[i + 1] == '\n') {   // soft line break
                if (in[i + 1] == '\r' && i + 2 < in.size() && in[i + 2] == '\n') ++i;
                ++i;
                continue;
            }
            if (i + 2 < in.size() && isxdigit((unsigned char)in[i + 1]) &&
                isxdigit((unsigned char)in[i + 2])) {
                std::string hex = in.substr(i + 1, 2);
                out.push_back((char)strtol(hex.c_str(), nullptr, 16));
                i += 2;
                continue;
            }
        }
        if (underscoreIsSpace && c == '_') {
            out.push_back(' ');
            continue;
        }
        out.push_back(c);
    }
    return out;
}

std::string latin1ToUtf8(const std::string& in) {
    std::string out;
    for (unsigned char c : in) {
        if (c < 0x80) {
            out.push_back((char)c);
        } else {
            out.push_back((char)(0xc0 | (c >> 6)));
            out.push_back((char)(0x80 | (c & 0x3f)));
        }
    }
    return out;
}

bool looksLikeUtf8(const std::string& s) {
    size_t i = 0;
    while (i < s.size()) {
        unsigned char c = (unsigned char)s[i];
        size_t extra = 0;
        if (c < 0x80) extra = 0;
        else if ((c & 0xe0) == 0xc0) extra = 1;
        else if ((c & 0xf0) == 0xe0) extra = 2;
        else if ((c & 0xf8) == 0xf0) extra = 3;
        else return false;
        if (i + extra >= s.size() + 0 && extra > 0 && i + extra > s.size() - 1) return false;
        for (size_t k = 1; k <= extra; ++k)
            if (((unsigned char)s[i + k] & 0xc0) != 0x80) return false;
        i += extra + 1;
    }
    return true;
}

std::string toUtf8(const std::string& text, const std::string& charset) {
    std::string cs = toLower(charset);
    if (cs.empty() || cs.find("utf-8") != std::string::npos || cs.find("utf8") != std::string::npos)
        return looksLikeUtf8(text) ? text : latin1ToUtf8(text);
    if (cs.find("ascii") != std::string::npos) return text;
    // iso-8859-*, windows-125*: treat as latin1, which keeps text readable.
    return latin1ToUtf8(text);
}

// RFC 2047 "=?UTF-8?B?...?=" header words.
std::string decodeEncodedWords(const std::string& in) {
    std::string out;
    size_t i = 0;
    while (i < in.size()) {
        size_t start = in.find("=?", i);
        if (start == std::string::npos) {
            out += in.substr(i);
            break;
        }
        out += in.substr(i, start - i);
        size_t csEnd = in.find('?', start + 2);
        if (csEnd == std::string::npos) { out += in.substr(start); break; }
        size_t encEnd = in.find('?', csEnd + 1);
        if (encEnd == std::string::npos) { out += in.substr(start); break; }
        size_t end = in.find("?=", encEnd + 1);
        if (end == std::string::npos) { out += in.substr(start); break; }

        std::string charset = in.substr(start + 2, csEnd - start - 2);
        char enc = (char)toupper((unsigned char)in[csEnd + 1]);
        std::string payload = in.substr(encEnd + 1, end - encEnd - 1);
        std::string decoded = (enc == 'B') ? base64Decode(payload)
                                           : quotedPrintableDecode(payload, true);
        out += toUtf8(decoded, charset);
        i = end + 2;
        // Whitespace between two adjacent encoded words is not content.
        size_t peek = i;
        while (peek < in.size() && (in[peek] == ' ' || in[peek] == '\t')) ++peek;
        if (peek + 1 < in.size() && in[peek] == '=' && in[peek + 1] == '?') i = peek;
    }
    return out;
}

std::string encodeHeaderValue(const std::string& value) {
    bool ascii = std::all_of(value.begin(), value.end(),
                             [](char c) { return (unsigned char)c < 0x80 && c != '\r' && c != '\n'; });
    if (ascii) return value;
    return "=?UTF-8?B?" + base64Encode(value) + "?=";
}

// -------------------------------------------------------------- MIME parsing
struct HeaderMap {
    std::vector<std::pair<std::string, std::string>> items;
    std::string get(const std::string& name) const {
        for (const auto& [k, v] : items)
            if (equalsCI(k, name)) return v;
        return {};
    }
};

HeaderMap parseHeaders(const std::string& block) {
    HeaderMap headers;
    std::vector<std::string> lines = splitLines(block);
    std::string name, value;
    auto flush = [&]() {
        if (!name.empty()) headers.items.push_back({name, trim(value)});
        name.clear();
        value.clear();
    };
    for (const auto& line : lines) {
        if (!line.empty() && (line[0] == ' ' || line[0] == '\t')) {
            value += " " + trim(line);   // folded continuation
            continue;
        }
        flush();
        size_t colon = line.find(':');
        if (colon == std::string::npos) continue;
        name = trim(line.substr(0, colon));
        value = trim(line.substr(colon + 1));
    }
    flush();
    return headers;
}

std::string headerParam(const std::string& headerValue, const std::string& key) {
    std::string lower = toLower(headerValue);
    size_t pos = lower.find(toLower(key) + "=");
    if (pos == std::string::npos) return {};
    pos += key.size() + 1;
    if (pos >= headerValue.size()) return {};
    if (headerValue[pos] == '"') {
        size_t end = headerValue.find('"', pos + 1);
        if (end == std::string::npos) return {};
        return headerValue.substr(pos + 1, end - pos - 1);
    }
    size_t end = headerValue.find_first_of("; \t", pos);
    return headerValue.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
}

std::string stripHtml(const std::string& html) {
    std::string out;
    bool inTag = false;
    for (size_t i = 0; i < html.size(); ++i) {
        char c = html[i];
        if (c == '<') { inTag = true; continue; }
        if (c == '>') { inTag = false; out.push_back('\n'); continue; }
        if (!inTag) out.push_back(c);
    }
    out = replaceAll(out, "&nbsp;", " ");
    out = replaceAll(out, "&amp;", "&");
    out = replaceAll(out, "&lt;", "<");
    out = replaceAll(out, "&gt;", ">");
    out = replaceAll(out, "&quot;", "\"");
    // Collapse the blank-line storm that tag stripping produces.
    std::string collapsed;
    int newlines = 0;
    for (char c : out) {
        if (c == '\n') {
            if (++newlines > 2) continue;
        } else if (!isspace((unsigned char)c)) {
            newlines = 0;
        }
        collapsed.push_back(c);
    }
    return trim(collapsed);
}

std::string decodePart(const std::string& body, const HeaderMap& headers) {
    std::string enc = toLower(trim(headers.get("Content-Transfer-Encoding")));
    std::string charset = headerParam(headers.get("Content-Type"), "charset");
    std::string decoded = body;
    if (enc == "base64") decoded = base64Decode(body);
    else if (enc == "quoted-printable") decoded = quotedPrintableDecode(body, false);
    return toUtf8(decoded, charset);
}

// Walks a (possibly nested) MIME tree and returns the best text body.
std::string extractBody(const std::string& body, const HeaderMap& headers, int depth = 0) {
    std::string contentType = toLower(headers.get("Content-Type"));
    if (depth > 6) return decodePart(body, headers);

    if (contentType.find("multipart/") != std::string::npos) {
        std::string boundary = headerParam(headers.get("Content-Type"), "boundary");
        if (boundary.empty()) return decodePart(body, headers);
        std::string delim = "--" + boundary;
        std::vector<std::string> parts;
        size_t pos = body.find(delim);
        while (pos != std::string::npos) {
            size_t startOfPart = body.find('\n', pos);
            if (startOfPart == std::string::npos) break;
            ++startOfPart;
            size_t next = body.find(delim, startOfPart);
            parts.push_back(body.substr(startOfPart,
                                        next == std::string::npos ? std::string::npos
                                                                  : next - startOfPart));
            if (next == std::string::npos) break;
            if (next + delim.size() + 1 < body.size() && body[next + delim.size()] == '-') break;
            pos = next;
        }

        std::string htmlFallback;
        for (const auto& part : parts) {
            size_t split = part.find("\r\n\r\n");
            size_t skip = 4;
            if (split == std::string::npos) { split = part.find("\n\n"); skip = 2; }
            if (split == std::string::npos) continue;
            HeaderMap ph = parseHeaders(part.substr(0, split));
            std::string pbody = part.substr(split + skip);
            std::string ptype = toLower(ph.get("Content-Type"));
            if (ptype.find("multipart/") != std::string::npos) {
                std::string nested = extractBody(pbody, ph, depth + 1);
                if (!trim(nested).empty()) return nested;
            } else if (ptype.find("text/plain") != std::string::npos || ptype.empty()) {
                std::string text = decodePart(pbody, ph);
                if (!trim(text).empty()) return text;
            } else if (ptype.find("text/html") != std::string::npos && htmlFallback.empty()) {
                htmlFallback = stripHtml(decodePart(pbody, ph));
            }
        }
        return htmlFallback;
    }

    std::string text = decodePart(body, headers);
    if (contentType.find("text/html") != std::string::npos) return stripHtml(text);
    return text;
}

void splitAddress(const std::string& raw, std::string& address, std::string& name) {
    std::string v = trim(decodeEncodedWords(raw));
    size_t lt = v.find('<');
    size_t gt = v.rfind('>');
    if (lt != std::string::npos && gt != std::string::npos && gt > lt) {
        address = trim(v.substr(lt + 1, gt - lt - 1));
        name = trim(v.substr(0, lt));
        if (name.size() >= 2 && name.front() == '"' && name.back() == '"')
            name = name.substr(1, name.size() - 2);
    } else {
        address = v;
        name.clear();
    }
}

} // namespace

EmailMessage EmailService::parseRfc822(const std::string& raw) {
    EmailMessage msg;
    size_t split = raw.find("\r\n\r\n");
    size_t skip = 4;
    if (split == std::string::npos) {
        split = raw.find("\n\n");
        skip = 2;
    }
    std::string headerBlock = split == std::string::npos ? raw : raw.substr(0, split);
    std::string bodyBlock = split == std::string::npos ? std::string() : raw.substr(split + skip);

    HeaderMap headers = parseHeaders(headerBlock);
    splitAddress(headers.get("From"), msg.from, msg.fromName);
    std::string dummy;
    splitAddress(headers.get("To"), msg.to, dummy);
    msg.subject = decodeEncodedWords(headers.get("Subject"));
    msg.date = headers.get("Date");
    msg.messageId = headers.get("Message-ID");
    msg.body = trim(extractBody(bodyBlock, headers));
    return msg;
}

EmailFetchResult EmailService::fetch(const Connection& conn, const std::string& folder,
                                    bool unseenOnly, int maxCount,
                                    const std::set<std::string>& skipUids) {
    EmailFetchResult result;
    if (!curlAvailable()) {
        result.error = "curl was not found on PATH - it is required for IMAP access";
        return result;
    }
    ImapTarget target = imapTarget(conn, folder);
    if (trim(conn.param("imap_host")).empty()) {
        result.error = "the mailbox connection has no IMAP host configured";
        return result;
    }
    if (target.user.empty()) {
        result.error = "the mailbox connection has no IMAP user configured";
        return result;
    }

    std::vector<std::string> args = curlAuthArgs(target);
    args.push_back("--url");
    args.push_back(target.url);
    args.push_back("-X");
    args.push_back(unseenOnly ? "UID SEARCH UNSEEN" : "UID SEARCH ALL");

    ProcessResult search = runProcess(curlExe(), args, {}, 45000);
    if (!search.ok()) {
        result.error = "IMAP search failed: " + search.failureReason();
        return result;
    }

    std::vector<std::string> uids;
    for (const auto& line : splitLines(search.out)) {
        std::string l = trim(line);
        if (!startsWithCI(l, "* SEARCH")) continue;
        std::istringstream ss(l.substr(8));
        std::string uid;
        while (ss >> uid) uids.push_back(uid);
    }
    result.scanned = (int)uids.size();

    // Newest messages first: IMAP returns ascending UIDs.
    std::reverse(uids.begin(), uids.end());
    int taken = 0;
    for (const auto& uid : uids) {
        if (maxCount > 0 && taken >= maxCount) break;
        if (skipUids.count(uid)) continue;

        std::vector<std::string> fetchArgs = curlAuthArgs(target);
        fetchArgs.push_back("--url");
        fetchArgs.push_back(target.url + ";UID=" + uid);
        ProcessResult msgProc = runProcess(curlExe(), fetchArgs, {}, 60000);
        if (!msgProc.ok()) {
            SB_LOG_WARN(kSrc, "could not download message UID " + uid + ": " + msgProc.failureReason());
            continue;
        }
        EmailMessage msg = parseRfc822(msgProc.out);
        msg.uid = uid;
        result.messages.push_back(std::move(msg));
        ++taken;
    }

    // Oldest first so the flow handles tickets in arrival order.
    std::reverse(result.messages.begin(), result.messages.end());
    result.ok = true;
    return result;
}

bool EmailService::markSeen(const Connection& conn, const std::string& folder, const std::string& uid,
                           std::string& error) {
    ImapTarget target = imapTarget(conn, folder);
    std::vector<std::string> args = curlAuthArgs(target);
    args.push_back("--url");
    args.push_back(target.url);
    args.push_back("-X");
    args.push_back("UID STORE " + uid + " +Flags \\Seen");
    ProcessResult r = runProcess(curlExe(), args, {}, 30000);
    if (!r.ok()) {
        error = "could not flag message UID " + uid + " as read: " + r.failureReason();
        return false;
    }
    return true;
}

std::vector<std::string> EmailService::parseAddressList(const std::string& text) {
    std::vector<std::string> out;
    std::string current;
    auto flush = [&] {
        std::string address = trim(current);
        current.clear();
        if (!address.empty()) out.push_back(address);
    };
    for (char c : text) {
        if (c == ',' || c == ';' || c == '\n' || c == '\r') flush();
        else current.push_back(c);
    }
    flush();
    return out;
}

bool EmailService::send(const Connection& conn, const std::string& to, const std::string& subject,
                       const std::string& body, const std::string& inReplyTo, std::string& error) {
    Outgoing message;
    message.to = to;
    message.subject = subject;
    message.body = body;
    message.inReplyTo = inReplyTo;
    return send(conn, message, error);
}

bool EmailService::send(const Connection& conn, const Outgoing& message, std::string& error) {
    if (!curlAvailable()) {
        error = "curl was not found on PATH - it is required for sending mail";
        return false;
    }
    std::string host = trim(conn.param("smtp_host"));
    if (host.empty()) {
        error = "the mailbox connection has no SMTP host configured";
        return false;
    }
    std::vector<std::string> toList = parseAddressList(message.to);
    std::vector<std::string> ccList = parseAddressList(message.cc);
    std::vector<std::string> bccList = parseAddressList(message.bcc);
    if (toList.empty() && ccList.empty() && bccList.empty()) {
        error = "no recipient address";
        return false;
    }
    const std::string& subject = message.subject;
    const std::string& body = message.body;
    const std::string& inReplyTo = message.inReplyTo;

    std::string user = resolveSecret(conn.param("smtp_user"));
    if (user.empty()) user = resolveSecret(conn.param("imap_user"));
    std::string password = resolveSecret(conn.param("smtp_password"));
    if (password.empty()) password = resolveSecret(conn.param("imap_password"));
    std::string from = trim(conn.param("from_address"));
    if (from.empty()) from = user;
    std::string fromName = conn.param("from_name", "SLA Buddy");
    std::string security = toLower(conn.param("smtp_security", "starttls"));
    int port = conn.paramInt("smtp_port", 587);

    std::ostringstream mail;
    mail << "From: " << encodeHeaderValue(fromName) << " <" << from << ">\r\n";
    if (!toList.empty()) mail << "To: " << join(toList, ", ") << "\r\n";
    if (!ccList.empty()) mail << "Cc: " << join(ccList, ", ") << "\r\n";
    // Bcc deliberately has no header: it is passed to the server as a recipient
    // and nobody on the message ever sees it.
    mail << "Subject: " << encodeHeaderValue(subject) << "\r\n";
    if (!inReplyTo.empty()) {
        mail << "In-Reply-To: " << inReplyTo << "\r\n";
        mail << "References: " << inReplyTo << "\r\n";
    }
    mail << "MIME-Version: 1.0\r\n";
    mail << "Content-Type: " << (message.html ? "text/html" : "text/plain") << "; charset=UTF-8\r\n";
    mail << "Content-Transfer-Encoding: base64\r\n";
    mail << "X-Mailer: SLA Buddy\r\n\r\n";
    std::string encoded = base64Encode(body);
    for (size_t i = 0; i < encoded.size(); i += 76)
        mail << encoded.substr(i, 76) << "\r\n";

    std::string path = tempDir() + "/" + newId("mail") + ".eml";
    if (!writeFile(path, mail.str())) {
        error = "could not write the outgoing message to " + path;
        return false;
    }

    std::string scheme = (security == "ssl" || port == 465) ? "smtps" : "smtp";
    std::vector<std::string> args = {
        "-sS", "--url", scheme + "://" + host + ":" + std::to_string(port),
        "--mail-from", from, "--upload-file", path,
    };
    for (const auto& list : {toList, ccList, bccList})
        for (const auto& address : list) {
            // The envelope wants the bare address, even where the header carries
            // a display name: "Ada <ada@example.com>" -> "ada@example.com".
            std::string bare = address;
            size_t open = bare.find('<'), close = bare.find('>');
            if (open != std::string::npos && close != std::string::npos && close > open)
                bare = trim(bare.substr(open + 1, close - open - 1));
            if (bare.empty()) continue;
            args.push_back("--mail-rcpt");
            args.push_back(bare);
        }
    if (security == "starttls" && scheme == "smtp") args.push_back("--ssl-reqd");
    if (!user.empty()) {
        args.push_back("--user");
        args.push_back(user + ":" + password);
    }
    if (conn.paramBool("insecure_tls", false)) args.push_back("--insecure");

    ProcessResult r = runProcess(curlExe(), args, {}, 60000);
    removeFile(path);
    if (!r.ok()) {
        error = "SMTP send failed: " + r.failureReason();
        return false;
    }
    return true;
}

bool EmailService::test(const Connection& conn, std::string& message) {
    if (!curlAvailable()) {
        message = "curl was not found on PATH";
        return false;
    }
    ImapTarget target = imapTarget(conn, {});
    std::vector<std::string> args = curlAuthArgs(target);
    args.push_back("--url");
    args.push_back(target.url);
    args.push_back("-X");
    args.push_back("UID SEARCH UNSEEN");
    ProcessResult r = runProcess(curlExe(), args, {}, 30000);
    if (!r.ok()) {
        message = "IMAP login failed: " + r.failureReason();
        return false;
    }
    int unseen = 0;
    for (const auto& line : splitLines(r.out)) {
        std::string l = trim(line);
        if (!startsWithCI(l, "* SEARCH")) continue;
        std::istringstream ss(l.substr(8));
        std::string uid;
        while (ss >> uid) ++unseen;
    }
    message = "IMAP ok - " + countOf(unseen, "unread message") + " in " +
              conn.param("imap_folder", "INBOX");
    return true;
}

} // namespace sb
