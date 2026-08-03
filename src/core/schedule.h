#pragma once
#include <ctime>
#include <string>

namespace sb {

// Wall-clock scheduling in the user's own time zone: "every weekday at 08:30"
// is what an SLA is written in, not "every 86400 seconds". Everything here works
// on local time, because that is the only clock the person reading the report
// cares about.

// Which days of the week a rule applies to. Index 0 is Sunday, matching tm_wday.
struct DayMask {
    bool days[7] = {true, true, true, true, true, true, true};

    bool any() const;
    bool allows(int weekday) const;   // weekday as tm_wday: 0 = Sunday
    std::string label() const;        // "every day", "Mon-Fri", "Sat, Sun"
};

// "mon-fri", "mon,wed,fri", "weekdays", "weekend", "all", "" (= every day).
// Anything unrecognised leaves that day out; a mask with no day at all is
// reported by any() so a node can warn instead of never firing.
DayMask parseDays(const std::string& text);

// "09:30" / "9:30" / "0930" / "9" -> minutes since midnight. False when the text
// is not a time at all.
bool parseTimeOfDay(const std::string& text, int& minutesOut);
std::string formatTimeOfDay(int minutes);   // 570 -> "09:30"

// Seconds from `now` until the next `hh:mm` that falls on an allowed day. Always
// strictly in the future, so a trigger cannot fire twice for the same minute.
// Returns 0 when the time or the mask is unusable - the caller then treats the
// node as misconfigured rather than firing it in a loop.
double secondsUntilNextOccurrence(int minutesOfDay, const DayMask& days, std::time_t now);

// True when `now` is inside [from, to] on an allowed day. A window whose end is
// before its start wraps around midnight ("22:00 - 06:00" is a night shift), and
// the day is then the day the window started on.
bool withinDailyWindow(int fromMinutes, int toMinutes, const DayMask& days, std::time_t now);

// Local minutes since midnight and tm_wday of a point in time.
void localClock(std::time_t when, int& minutesOfDay, int& weekday);

// Reads the timestamps that actually turn up in a run: "2026-08-03 09:15:00" as
// the app writes it, ISO 8601 with a Z or a +02:00, and the RFC 2822 form a mail
// header carries ("Mon, 3 Aug 2026 09:15:00 +0200"). False when the text is not
// a time at all. A value without a zone is read as local time.
bool parseTimestamp(const std::string& text, std::time_t& out);

// Hours between that timestamp and now - the answer to "has this ticket been
// open too long". Negative for a time in the future.
bool hoursSinceTimestamp(const std::string& text, double& hoursOut);

// "2026-08-03 09:15:00" in local time, the same shape nowIso() writes.
std::string formatTimestamp(std::time_t when);

// The longest run of days between two allowed days, in days. A trigger that only
// fires on Mondays is not broken on Wednesday, so the health check needs to know
// how long a legitimate silence can be.
int largestGapDays(const DayMask& days);

} // namespace sb
