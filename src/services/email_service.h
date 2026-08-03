#pragma once
#include <set>
#include <string>
#include <vector>

#include "model/model.h"

namespace sb {

struct EmailMessage {
    std::string uid;
    std::string from;        // bare address
    std::string fromName;
    std::string to;
    std::string subject;
    std::string body;        // plain text, decoded
    std::string date;
    std::string messageId;
};

struct EmailFetchResult {
    bool ok = false;
    std::string error;
    std::vector<EmailMessage> messages;
    int scanned = 0;
};

// IMAP and SMTP are spoken through curl, which handles TLS on all three
// platforms without adding a build dependency.
class EmailService {
public:
    static EmailFetchResult fetch(const Connection& conn, const std::string& folder, bool unseenOnly,
                                  int maxCount, const std::set<std::string>& skipUids);

    static bool markSeen(const Connection& conn, const std::string& folder, const std::string& uid,
                         std::string& error);

    static bool send(const Connection& conn, const std::string& to, const std::string& subject,
                     const std::string& body, const std::string& inReplyTo, std::string& error);

    // Everything an outgoing message can carry. Blind copies are handed to the
    // server as recipients but never written into a header - that is the whole
    // point of them.
    struct Outgoing {
        std::string to;          // one or more addresses, comma separated
        std::string cc;
        std::string bcc;
        std::string subject;
        std::string body;
        std::string inReplyTo;
        bool html = false;       // send the body as text/html instead of text/plain
    };
    static bool send(const Connection& conn, const Outgoing& message, std::string& error);

    // "a@x.com, b@y.com" -> {"a@x.com", "b@y.com"}, also accepting newlines and
    // semicolons, because that is how address lists get pasted.
    static std::vector<std::string> parseAddressList(const std::string& text);

    // Lists the mailbox to prove the credentials work.
    static bool test(const Connection& conn, std::string& message);

    // Exposed for the parser tests and for the "raw message" view.
    static EmailMessage parseRfc822(const std::string& raw);
};

} // namespace sb
