#include "core/schedule.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "core/strutil.h"

namespace sb {
namespace {

const char* kShortNames[7] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};

// "monday" / "mon" / "mo" / "1" all mean the same day to the person typing it.
int weekdayFromName(const std::string& raw) {
    std::string s = toLower(trim(raw));
    if (s.empty()) return -1;
    static const char* names[7] = {"sunday", "monday", "tuesday", "wednesday",
                                   "thursday", "friday", "saturday"};
    for (int i = 0; i < 7; ++i) {
        std::string full = names[i];
        if (s == full || s == full.substr(0, 3) || s == full.substr(0, 2)) return i;
    }
    // ISO numbering, where Monday is 1 and Sunday is 7 - and 0 for the people who
    // think of Sunday as the first day.
    if (s.size() == 1 && isdigit((unsigned char)s[0])) {
        int n = s[0] - '0';
        if (n == 0 || n == 7) return 0;
        if (n >= 1 && n <= 6) return n;
    }
    return -1;
}

std::vector<std::string> splitOnCommas(const std::string& text) {
    std::vector<std::string> out;
    std::string current;
    for (char c : text) {
        if (c == ',' || c == ';' || c == '\n' || c == '\r' || c == ' ' || c == '\t') {
            if (!trim(current).empty()) out.push_back(trim(current));
            current.clear();
        } else {
            current.push_back(c);
        }
    }
    if (!trim(current).empty()) out.push_back(trim(current));
    return out;
}

} // namespace

bool DayMask::any() const {
    for (bool day : days)
        if (day) return true;
    return false;
}

bool DayMask::allows(int weekday) const {
    if (weekday < 0 || weekday > 6) return false;
    return days[weekday];
}

std::string DayMask::label() const {
    int count = 0;
    for (bool day : days)
        if (day) ++count;
    if (count == 7) return "every day";
    if (count == 0) return "no day";
    if (count == 5 && days[1] && days[2] && days[3] && days[4] && days[5]) return "Mon-Fri";
    if (count == 2 && days[0] && days[6]) return "weekends";
    std::vector<std::string> parts;
    for (int i = 1; i <= 7; ++i) {   // start the list on Monday, end on Sunday
        int index = i % 7;
        if (days[index]) parts.push_back(kShortNames[index]);
    }
    return join(parts, ", ");
}

DayMask parseDays(const std::string& text) {
    DayMask mask;
    std::string s = toLower(trim(text));
    if (s.empty() || s == "all" || s == "any" || s == "every day" || s == "daily") return mask;

    for (bool& day : mask.days) day = false;
    if (s == "weekdays" || s == "working days" || s == "business days") {
        for (int i = 1; i <= 5; ++i) mask.days[i] = true;
        return mask;
    }
    if (s == "weekend" || s == "weekends") {
        mask.days[0] = mask.days[6] = true;
        return mask;
    }

    for (const auto& part : splitOnCommas(s)) {
        size_t dash = part.find('-');
        if (dash != std::string::npos && dash > 0 && dash + 1 < part.size()) {
            int from = weekdayFromName(part.substr(0, dash));
            int to = weekdayFromName(part.substr(dash + 1));
            if (from < 0 || to < 0) continue;
            // Ranges are read forwards through the week, so "fri-mon" is the
            // long weekend somebody meant rather than nothing at all.
            for (int i = 0; i < 7; ++i) {
                int day = (from + i) % 7;
                mask.days[day] = true;
                if (day == to) break;
            }
            continue;
        }
        int day = weekdayFromName(part);
        if (day >= 0) mask.days[day] = true;
    }
    return mask;
}

bool parseTimeOfDay(const std::string& text, int& minutesOut) {
    std::string s = trim(text);
    if (s.empty()) return false;
    // Accept a trailing am/pm, because somebody will write it.
    bool pm = false, am = false;
    std::string lower = toLower(s);
    if (lower.size() > 2) {
        std::string tail = lower.substr(lower.size() - 2);
        if (tail == "pm") pm = true;
        if (tail == "am") am = true;
        if (pm || am) s = trim(s.substr(0, s.size() - 2));
    }

    int hours = 0, minutes = 0;
    size_t colon = s.find(':');
    if (colon == std::string::npos) colon = s.find('.');
    if (colon != std::string::npos) {
        std::string h = trim(s.substr(0, colon));
        std::string m = trim(s.substr(colon + 1));
        if (h.empty() || m.empty()) return false;
        for (char c : h)
            if (!isdigit((unsigned char)c)) return false;
        for (char c : m)
            if (!isdigit((unsigned char)c)) return false;
        hours = std::atoi(h.c_str());
        minutes = std::atoi(m.c_str());
    } else {
        for (char c : s)
            if (!isdigit((unsigned char)c)) return false;
        if (s.size() <= 2) {
            hours = std::atoi(s.c_str());
        } else if (s.size() == 3 || s.size() == 4) {   // "930" / "0930"
            hours = std::atoi(s.substr(0, s.size() - 2).c_str());
            minutes = std::atoi(s.substr(s.size() - 2).c_str());
        } else {
            return false;
        }
    }

    if (pm && hours < 12) hours += 12;
    if (am && hours == 12) hours = 0;
    if (hours < 0 || hours > 23 || minutes < 0 || minutes > 59) return false;
    minutesOut = hours * 60 + minutes;
    return true;
}

std::string formatTimeOfDay(int minutes) {
    if (minutes < 0) minutes = 0;
    minutes %= 24 * 60;
    char buffer[8];
    std::snprintf(buffer, sizeof(buffer), "%02d:%02d", minutes / 60, minutes % 60);
    return buffer;
}

void localClock(std::time_t when, int& minutesOfDay, int& weekday) {
    std::tm parts{};
#if defined(_WIN32)
    localtime_s(&parts, &when);
#else
    localtime_r(&when, &parts);
#endif
    minutesOfDay = parts.tm_hour * 60 + parts.tm_min;
    weekday = parts.tm_wday;
}

double secondsUntilNextOccurrence(int minutesOfDay, const DayMask& days, std::time_t now) {
    if (minutesOfDay < 0 || minutesOfDay >= 24 * 60 || !days.any()) return 0.0;

    std::tm parts{};
#if defined(_WIN32)
    localtime_s(&parts, &now);
#else
    localtime_r(&now, &parts);
#endif
    int nowMinutes = parts.tm_hour * 60 + parts.tm_min;
    int seconds = parts.tm_sec;

    for (int offset = 0; offset <= 8; ++offset) {
        int weekday = (parts.tm_wday + offset) % 7;
        if (!days.allows(weekday)) continue;
        // Today's slot only counts while it is still ahead of us. Equal minutes
        // count as past: the trigger has just run in this very minute.
        if (offset == 0 && minutesOfDay <= nowMinutes) continue;
        double untilMidnight = (24 * 60 - nowMinutes) * 60.0 - seconds;
        if (offset == 0) return (minutesOfDay - nowMinutes) * 60.0 - seconds;
        return untilMidnight + (offset - 1) * 24 * 3600.0 + minutesOfDay * 60.0;
    }
    return 0.0;
}

namespace {

// Days since 1970-01-01 for a civil date, valid for any year we will ever see.
// timegm() is not portable and mktime() would apply the local zone, which is
// exactly what a timestamp with its own offset must not get.
long long daysFromCivil(int year, int month, int day) {
    year -= month <= 2;
    long long era = (year >= 0 ? year : year - 399) / 400;
    unsigned yoe = (unsigned)(year - era * 400);
    unsigned doy = (unsigned)((153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1);
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097LL + (long long)doe - 719468LL;
}

int monthFromName(const std::string& name) {
    static const char* months[12] = {"jan", "feb", "mar", "apr", "may", "jun",
                                     "jul", "aug", "sep", "oct", "nov", "dec"};
    std::string s = toLower(name).substr(0, 3);
    for (int i = 0; i < 12; ++i)
        if (s == months[i]) return i + 1;
    return 0;
}

std::time_t fromParts(int year, int month, int day, int hour, int minute, int second,
                      bool hasZone, int zoneOffsetSeconds) {
    if (hasZone) {
        long long days = daysFromCivil(year, month, day);
        return (std::time_t)(days * 86400LL + hour * 3600LL + minute * 60LL + second -
                             zoneOffsetSeconds);
    }
    std::tm parts{};
    parts.tm_year = year - 1900;
    parts.tm_mon = month - 1;
    parts.tm_mday = day;
    parts.tm_hour = hour;
    parts.tm_min = minute;
    parts.tm_sec = second;
    parts.tm_isdst = -1;
    return std::mktime(&parts);
}

// "+0200" / "+02:00" / "Z" / "GMT" -> seconds east of UTC.
bool parseZone(const std::string& text, int& offsetSeconds) {
    std::string s = trim(text);
    if (s.empty()) return false;
    if (s == "Z" || s == "z" || toLower(s) == "gmt" || toLower(s) == "utc") {
        offsetSeconds = 0;
        return true;
    }
    if (s[0] != '+' && s[0] != '-') return false;
    int sign = s[0] == '-' ? -1 : 1;
    std::string digits;
    for (size_t i = 1; i < s.size(); ++i)
        if (isdigit((unsigned char)s[i])) digits.push_back(s[i]);
    if (digits.size() != 4) return false;
    int hours = std::atoi(digits.substr(0, 2).c_str());
    int minutes = std::atoi(digits.substr(2, 2).c_str());
    offsetSeconds = sign * (hours * 3600 + minutes * 60);
    return true;
}

} // namespace

bool parseTimestamp(const std::string& text, std::time_t& out) {
    std::string s = trim(text);
    if (s.empty()) return false;

    // "2026-08-03 09:15:00", "2026-08-03T09:15:00Z", "2026-08-03T09:15:00+02:00"
    if (s.size() >= 10 && s[4] == '-' && s[7] == '-') {
        int year = std::atoi(s.substr(0, 4).c_str());
        int month = std::atoi(s.substr(5, 2).c_str());
        int day = std::atoi(s.substr(8, 2).c_str());
        int hour = 0, minute = 0, second = 0, offset = 0;
        bool hasZone = false;
        std::string rest = s.size() > 10 ? trim(s.substr(11)) : std::string();
        if (!rest.empty()) {
            hour = std::atoi(rest.substr(0, 2).c_str());
            if (rest.size() >= 5) minute = std::atoi(rest.substr(3, 2).c_str());
            if (rest.size() >= 8) second = std::atoi(rest.substr(6, 2).c_str());
            // Anything after the seconds that looks like a zone is one. Starting
            // at 8 keeps the '-' of a date and the ':' of a clock out of it.
            for (size_t i = 8; i < rest.size(); ++i) {
                char c = rest[i];
                if (c != 'Z' && c != 'z' && c != '+' && c != '-') continue;
                hasZone = parseZone(rest.substr(i), offset);
                break;
            }
        }
        if (month < 1 || month > 12 || day < 1 || day > 31) return false;
        out = fromParts(year, month, day, hour, minute, second, hasZone, offset);
        return out != (std::time_t)-1;
    }

    // "Mon, 3 Aug 2026 09:15:00 +0200" - what a mail header looks like.
    std::string work = s;
    size_t comma = work.find(',');
    if (comma != std::string::npos && comma <= 4) work = trim(work.substr(comma + 1));
    std::vector<std::string> parts = splitOnCommas(work);
    if (parts.size() < 4) return false;
    int day = std::atoi(parts[0].c_str());
    int month = monthFromName(parts[1]);
    int year = std::atoi(parts[2].c_str());
    if (day < 1 || day > 31 || month == 0 || year < 1970) return false;
    int hour = 0, minute = 0, second = 0;
    const std::string& clock = parts[3];
    if (clock.size() >= 5) {
        hour = std::atoi(clock.substr(0, 2).c_str());
        minute = std::atoi(clock.substr(3, 2).c_str());
        if (clock.size() >= 8) second = std::atoi(clock.substr(6, 2).c_str());
    }
    int offset = 0;
    bool hasZone = parts.size() > 4 && parseZone(parts[4], offset);
    out = fromParts(year, month, day, hour, minute, second, hasZone, offset);
    return out != (std::time_t)-1;
}

bool hoursSinceTimestamp(const std::string& text, double& hoursOut) {
    std::time_t when = 0;
    if (!parseTimestamp(text, when)) return false;
    hoursOut = std::difftime(std::time(nullptr), when) / 3600.0;
    return true;
}

std::string formatTimestamp(std::time_t when) {
    std::tm parts{};
#if defined(_WIN32)
    localtime_s(&parts, &when);
#else
    localtime_r(&when, &parts);
#endif
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%04d-%02d-%02d %02d:%02d:%02d", parts.tm_year + 1900,
                  parts.tm_mon + 1, parts.tm_mday, parts.tm_hour, parts.tm_min, parts.tm_sec);
    return buffer;
}

int largestGapDays(const DayMask& days) {
    if (!days.any()) return 7;
    int worst = 1;
    for (int start = 0; start < 7; ++start) {
        if (!days.allows(start)) continue;
        for (int gap = 1; gap <= 7; ++gap) {
            if (!days.allows((start + gap) % 7)) continue;
            worst = std::max(worst, gap);
            break;
        }
    }
    return worst;
}

bool withinDailyWindow(int fromMinutes, int toMinutes, const DayMask& days, std::time_t now) {
    if (!days.any()) return false;
    int nowMinutes = 0, weekday = 0;
    localClock(now, nowMinutes, weekday);

    if (fromMinutes <= toMinutes) return days.allows(weekday) && nowMinutes >= fromMinutes &&
                                          nowMinutes <= toMinutes;
    // A window that wraps past midnight belongs to the day it started on, so the
    // Friday night shift still counts as Friday at two in the morning.
    if (nowMinutes >= fromMinutes) return days.allows(weekday);
    if (nowMinutes <= toMinutes) return days.allows((weekday + 6) % 7);
    return false;
}

} // namespace sb
