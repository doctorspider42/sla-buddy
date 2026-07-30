#include "core/strutil.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <sstream>

namespace sb {

std::string trim(const std::string& s) {
    size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return {};
    size_t e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

std::string toLower(const std::string& s) {
    std::string r = s;
    std::transform(r.begin(), r.end(), r.begin(),
                   [](unsigned char c) { return static_cast<char>(::tolower(c)); });
    return r;
}

bool containsCI(const std::string& haystack, const std::string& needle) {
    if (needle.empty()) return true;
    return toLower(haystack).find(toLower(needle)) != std::string::npos;
}

bool equalsCI(const std::string& a, const std::string& b) {
    return a.size() == b.size() && toLower(a) == toLower(b);
}

bool startsWithCI(const std::string& s, const std::string& prefix) {
    if (s.size() < prefix.size()) return false;
    return equalsCI(s.substr(0, prefix.size()), prefix);
}

std::vector<std::string> split(const std::string& s, char sep) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (c == sep) {
            out.push_back(cur);
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    out.push_back(cur);
    return out;
}

std::vector<std::string> splitLines(const std::string& s) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (c == '\n') {
            if (!cur.empty() && cur.back() == '\r') cur.pop_back();
            out.push_back(cur);
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    if (!cur.empty()) {
        if (cur.back() == '\r') cur.pop_back();
        out.push_back(cur);
    }
    return out;
}

std::string join(const std::vector<std::string>& parts, const std::string& sep) {
    std::string out;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i) out += sep;
        out += parts[i];
    }
    return out;
}

std::string replaceAll(std::string s, const std::string& from, const std::string& to) {
    if (from.empty()) return s;
    size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
    return s;
}

std::vector<std::string> parseList(const std::string& s) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (c == ',' || c == '\n' || c == ';') {
            std::string t = trim(cur);
            if (!t.empty()) out.push_back(t);
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    std::string t = trim(cur);
    if (!t.empty()) out.push_back(t);
    return out;
}

static bool globCore(const char* p, const char* t) {
    while (*p) {
        if (*p == '*') {
            ++p;
            if (!*p) return true;
            for (const char* s = t; ; ++s) {
                if (globCore(p, s)) return true;
                if (!*s) return false;
            }
        }
        if (!*t) return false;
        if (*p != '?' && *p != *t) return false;
        ++p;
        ++t;
    }
    return *t == 0;
}

bool globMatch(const std::string& pattern, const std::string& text) {
    std::string p = toLower(trim(pattern));
    std::string t = toLower(text);
    if (p.empty()) return true;
    if (p.find('*') == std::string::npos && p.find('?') == std::string::npos)
        return t.find(p) != std::string::npos;
    return globCore(p.c_str(), t.c_str());
}

std::string expandTemplate(const std::string& tpl,
                           const std::function<bool(const std::string&, std::string&)>& lookup) {
    std::string out;
    out.reserve(tpl.size());
    size_t i = 0;
    while (i < tpl.size()) {
        if (tpl[i] == '{' && i + 1 < tpl.size() && tpl[i + 1] == '{') {
            size_t end = tpl.find("}}", i + 2);
            if (end != std::string::npos) {
                std::string key = trim(tpl.substr(i + 2, end - i - 2));
                std::string value;
                if (lookup(key, value)) {
                    out += value;
                } else {
                    out += tpl.substr(i, end + 2 - i);
                }
                i = end + 2;
                continue;
            }
        }
        out.push_back(tpl[i++]);
    }
    return out;
}

std::string expandTemplate(const std::string& tpl, const std::map<std::string, std::string>& vars) {
    return expandTemplate(tpl, [&](const std::string& key, std::string& out) {
        auto it = vars.find(key);
        if (it == vars.end()) return false;
        out = it->second;
        return true;
    });
}

std::string urlEncode(const std::string& s) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back((char)c);
        } else {
            out.push_back('%');
            out.push_back(hex[c >> 4]);
            out.push_back(hex[c & 0x0F]);
        }
    }
    return out;
}

std::string urlDecode(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '+') {
            out.push_back(' ');
        } else if (s[i] == '%' && i + 2 < s.size() && isxdigit((unsigned char)s[i + 1]) &&
                   isxdigit((unsigned char)s[i + 2])) {
            out.push_back((char)strtol(s.substr(i + 1, 2).c_str(), nullptr, 16));
            i += 2;
        } else {
            out.push_back(s[i]);
        }
    }
    return out;
}

std::string truncate(const std::string& s, size_t maxLen) {
    if (s.size() <= maxLen) return s;
    if (maxLen <= 3) return s.substr(0, maxLen);
    return s.substr(0, maxLen - 3) + "...";
}

std::string countOf(int count, const std::string& noun, const std::string& nounPlural) {
    if (count == 1) return "1 " + noun;
    return std::to_string(count) + " " + (nounPlural.empty() ? noun + "s" : nounPlural);
}

std::string shellQuote(const std::string& s) {
    if (s.find_first_of(" \t\"'") == std::string::npos) return s;
    return "\"" + replaceAll(s, "\"", "\\\"") + "\"";
}

static std::string formatTime(const char* fmt) {
    std::time_t t = std::time(nullptr);
    std::tm tmv{};
#if defined(_WIN32)
    localtime_s(&tmv, &t);
#else
    localtime_r(&t, &tmv);
#endif
    char buf[64];
    std::strftime(buf, sizeof(buf), fmt, &tmv);
    return buf;
}

std::string nowIso() { return formatTime("%Y-%m-%d %H:%M:%S"); }
std::string clockHM() { return formatTime("%H:%M:%S"); }

std::string humanDuration(double seconds) {
    char buf[64];
    if (seconds < 1.0) {
        snprintf(buf, sizeof(buf), "%.0f ms", seconds * 1000.0);
    } else if (seconds < 60.0) {
        snprintf(buf, sizeof(buf), "%.1f s", seconds);
    } else if (seconds < 3600.0) {
        snprintf(buf, sizeof(buf), "%d m %02d s", (int)(seconds / 60), (int)seconds % 60);
    } else {
        snprintf(buf, sizeof(buf), "%d h %02d m", (int)(seconds / 3600), ((int)seconds % 3600) / 60);
    }
    return buf;
}

std::string newId(const std::string& prefix) {
    static std::atomic<uint64_t> counter{0};
    uint64_t n = ++counter;
    auto now = std::chrono::system_clock::now().time_since_epoch();
    uint64_t ms = (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
    char buf[64];
    snprintf(buf, sizeof(buf), "%s%llx%02llx", prefix.c_str(), (unsigned long long)(ms & 0xffffffffull),
             (unsigned long long)(n & 0xffull));
    return buf;
}

} // namespace sb
