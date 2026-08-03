#include <iostream>

#include "core/jsonvars.h"
#include "core/schedule.h"
#include "core/sha256.h"
#include "core/strutil.h"
#include "core/version.h"

using nlohmann::json;

int main() {
    int failures = 0;
    auto expect = [&](bool value, const char* message) {
        if (value) return;
        std::cerr << "FAILED: " << message << '\n';
        ++failures;
    };

    expect(sb::sha256Hex("") ==
               "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
           "SHA-256 empty vector");
    expect(sb::sha256Hex("abc") ==
               "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
           "SHA-256 abc vector");
    expect(sb::isVersionNewer("v0.1.2", "0.1.1"), "patch update");
    expect(sb::isVersionNewer("1.0.0", "0.99.99"), "major update");
    expect(!sb::isVersionNewer("0.1.0", "0.1.0-dev"), "same numeric version");
    expect(!sb::isVersionNewer("0.0.9", "0.1.0"), "older version");

    // ------------------------------------------------------------- times of day
    int minutes = 0;
    expect(sb::parseTimeOfDay("09:30", minutes) && minutes == 570, "HH:MM");
    expect(sb::parseTimeOfDay("9:30", minutes) && minutes == 570, "H:MM");
    expect(sb::parseTimeOfDay("0930", minutes) && minutes == 570, "HHMM");
    expect(sb::parseTimeOfDay("8", minutes) && minutes == 480, "bare hour");
    expect(sb::parseTimeOfDay("5pm", minutes) && minutes == 1020, "pm");
    expect(sb::parseTimeOfDay("12am", minutes) && minutes == 0, "midnight as 12am");
    expect(!sb::parseTimeOfDay("half past nine", minutes), "words are not a time");
    expect(!sb::parseTimeOfDay("25:00", minutes), "no 25th hour");
    expect(sb::formatTimeOfDay(570) == "09:30", "formatting a time of day");

    // ------------------------------------------------------------------- days
    sb::DayMask weekdays = sb::parseDays("Mon-Fri");
    expect(!weekdays.allows(0) && weekdays.allows(1) && weekdays.allows(5) && !weekdays.allows(6),
           "Mon-Fri covers Monday to Friday only");
    expect(weekdays.label() == "Mon-Fri", "Mon-Fri reads as itself");
    sb::DayMask listed = sb::parseDays("mon,wed,fri");
    expect(listed.allows(1) && !listed.allows(2) && listed.allows(3) && listed.allows(5),
           "a list of days");
    sb::DayMask all = sb::parseDays("");
    expect(all.any() && all.allows(0) && all.allows(6), "empty means every day");
    expect(sb::parseDays("weekends").allows(6) && !sb::parseDays("weekends").allows(3), "weekends");
    expect(!sb::parseDays("someday").any(), "an unreadable day list allows nothing");
    sb::DayMask wrapping = sb::parseDays("fri-mon");
    expect(wrapping.allows(5) && wrapping.allows(6) && wrapping.allows(0) && wrapping.allows(1) &&
               !wrapping.allows(3),
           "a range that wraps past Sunday");
    expect(sb::largestGapDays(sb::parseDays("all")) == 1, "every day is a gap of one");
    expect(sb::largestGapDays(sb::parseDays("Mon-Fri")) == 3, "Friday to Monday is three days");
    expect(sb::largestGapDays(sb::parseDays("mon")) == 7, "one day a week is a gap of seven");

    // -------------------------------------------------------- the next occurrence
    // Local noon on a known day, read through the same path the app uses.
    std::time_t noon = 0;
    expect(sb::parseTimestamp("2026-08-03 12:00:00", noon), "reading a plain timestamp");
    int minutesOfDay = 0, weekday = 0;
    sb::localClock(noon, minutesOfDay, weekday);
    expect(minutesOfDay == 720, "noon is 720 minutes in");
    expect(weekday == 1, "2026-08-03 was a Monday");

    expect(sb::secondsUntilNextOccurrence(13 * 60, all, noon) == 3600.0, "one hour until 13:00");
    expect(sb::secondsUntilNextOccurrence(11 * 60, all, noon) == 23.0 * 3600.0,
           "11:00 has passed, so it is tomorrow");
    expect(sb::secondsUntilNextOccurrence(12 * 60, all, noon) == 24.0 * 3600.0,
           "the current minute counts as done");
    expect(sb::secondsUntilNextOccurrence(9 * 60, sb::parseDays("wed"), noon) == 45.0 * 3600.0,
           "Monday noon to Wednesday 09:00");
    expect(sb::secondsUntilNextOccurrence(9 * 60, sb::parseDays("nonsense"), noon) == 0.0,
           "no day means no next occurrence");

    // ------------------------------------------------------------ daily windows
    sb::DayMask mondays = sb::parseDays("mon");
    expect(sb::withinDailyWindow(9 * 60, 17 * 60, mondays, noon), "Monday noon is working hours");
    expect(!sb::withinDailyWindow(9 * 60, 11 * 60, mondays, noon), "noon is past 11:00");
    expect(!sb::withinDailyWindow(9 * 60, 17 * 60, sb::parseDays("tue"), noon),
           "Monday is not Tuesday");
    // A night shift belongs to the day it started on.
    std::time_t tuesdayEarly = 0;
    sb::parseTimestamp("2026-08-04 02:00:00", tuesdayEarly);
    expect(sb::withinDailyWindow(22 * 60, 6 * 60, mondays, tuesdayEarly),
           "Monday night reaches into Tuesday morning");
    expect(!sb::withinDailyWindow(22 * 60, 6 * 60, sb::parseDays("tue"), tuesdayEarly),
           "Tuesday's night shift has not started at 02:00");

    // -------------------------------------------------------------- timestamps
    std::time_t withZone = 0, sameMoment = 0;
    expect(sb::parseTimestamp("2026-08-03T10:00:00Z", withZone), "ISO 8601 with Z");
    expect(sb::parseTimestamp("Mon, 3 Aug 2026 12:00:00 +0200", sameMoment), "RFC 2822 date");
    expect(withZone == sameMoment, "the same moment written two ways");
    std::time_t offset = 0;
    expect(sb::parseTimestamp("2026-08-03T12:00:00+02:00", offset) && offset == withZone,
           "an explicit offset with a colon");
    expect(!sb::parseTimestamp("not a date", offset), "text that is not a date");
    double hours = 0.0;
    expect(sb::hoursSinceTimestamp("1999-01-01 00:00:00", hours) && hours > 0.0,
           "a date in the past is behind us");

    // ------------------------------------------------------------------- JSON
    json document = json::parse(R"({"id":42,"open":true,"ratio":3.5,
                                    "issue":{"summary":"disk full","tags":["p1","infra"]}})");
    json value;
    expect(sb::jsonAtPath(document, "id", value) && sb::jsonValueToText(value) == "42",
           "a top-level number");
    expect(sb::jsonAtPath(document, "issue.summary", value) &&
               sb::jsonValueToText(value) == "disk full",
           "a nested string");
    expect(sb::jsonAtPath(document, "issue.tags[1]", value) && sb::jsonValueToText(value) == "infra",
           "an array element");
    expect(!sb::jsonAtPath(document, "issue.missing", value), "a path that leads nowhere");
    expect(!sb::jsonAtPath(document, "issue.tags[9]", value), "an index past the end");
    expect(sb::jsonAtPath(document, "open", value) && sb::jsonValueToText(value) == "true",
           "a boolean reads as true");
    expect(sb::jsonAtPath(document, "ratio", value) && sb::jsonValueToText(value) == "3.5",
           "a float without trailing zeros");

    std::map<std::string, std::string> vars;
    sb::jsonToVariables(document, "webhook.json", vars);
    expect(vars["webhook.json.id"] == "42", "flattened number");
    expect(vars["webhook.json.issue.summary"] == "disk full", "flattened nested string");
    expect(vars["webhook.json.issue.tags.count"] == "2", "an array reports its length");

    expect(sb::firstJsonDocument("Sure! Here you go:\n```json\n{\"a\":1}\n```") == "{\"a\":1}",
           "JSON out of a chatty answer");
    expect(sb::firstJsonDocument("{\"a\":\"}\"}") == "{\"a\":\"}\"}",
           "a brace inside a string is not the end");
    expect(sb::firstJsonDocument("no json here").empty(), "no JSON at all");

    // ------------------------------------------------------------------ globs
    expect(sb::globMatch("*@client.com", "ada@client.com"), "a wildcard address");
    expect(sb::globMatch("urgent", "This is URGENT, please"),
           "a pattern without wildcards is a contains match");
    expect(!sb::globMatch("[SLA]*", "Re: nothing to do here"), "a prefix that does not match");

    return failures == 0 ? 0 : 1;
}
