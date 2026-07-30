#pragma once
#include <string>
#include <vector>
#include <map>
#include <functional>

namespace sb {

std::string trim(const std::string& s);
std::string toLower(const std::string& s);
bool containsCI(const std::string& haystack, const std::string& needle);
bool equalsCI(const std::string& a, const std::string& b);
bool startsWithCI(const std::string& s, const std::string& prefix);

std::vector<std::string> split(const std::string& s, char sep);
std::vector<std::string> splitLines(const std::string& s);
std::string join(const std::vector<std::string>& parts, const std::string& sep);
std::string replaceAll(std::string s, const std::string& from, const std::string& to);

// Comma/newline separated list of patterns -> vector of trimmed, non-empty items.
std::vector<std::string> parseList(const std::string& s);

// Case-insensitive glob with '*' and '?'. A pattern without wildcards is a
// "contains" match, which is what people actually expect from a subject filter.
bool globMatch(const std::string& pattern, const std::string& text);

// Expands {{name}} placeholders using the lookup function. Unknown keys are
// left untouched so a broken template is visible instead of silently empty.
std::string expandTemplate(const std::string& tpl,
                           const std::function<bool(const std::string&, std::string&)>& lookup);
std::string expandTemplate(const std::string& tpl, const std::map<std::string, std::string>& vars);

// Percent encoding for one query string component, and its inverse ('+' counts
// as a space, the way a form encodes it).
std::string urlEncode(const std::string& s);
std::string urlDecode(const std::string& s);

std::string truncate(const std::string& s, size_t maxLen);
// "1 message" / "3 messages". The interface should read like a sentence, not
// like a log line full of "message(s)".
std::string countOf(int count, const std::string& noun, const std::string& nounPlural = {});
std::string shellQuote(const std::string& s);   // for logging/display only
std::string nowIso();                           // local time, "YYYY-MM-DD HH:MM:SS"
std::string clockHM();                          // "HH:MM:SS"
std::string humanDuration(double seconds);
std::string newId(const std::string& prefix);

} // namespace sb
