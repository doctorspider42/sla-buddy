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

    // Lists the mailbox to prove the credentials work.
    static bool test(const Connection& conn, std::string& message);

    // Exposed for the parser tests and for the "raw message" view.
    static EmailMessage parseRfc822(const std::string& raw);
};

} // namespace sb
