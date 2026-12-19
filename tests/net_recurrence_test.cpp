#include "core/NetRecurrence.h"

#include <QDate>
#include <QDateTime>
#include <QTime>
#include <QTimeZone>

#include <iostream>

using namespace AetherSDR;

namespace {

bool expect(bool condition, const char* message)
{
    if (!condition)
        std::cerr << "FAIL: " << message << '\n';
    return condition;
}

QDateTime utc(int y, int mo, int d, int h, int mi)
{
    return QDateTime(QDate(y, mo, d), QTime(h, mi), QTimeZone::UTC);
}

} // namespace

int main()
{
    bool ok = true;

    // --- parseRule ------------------------------------------------------
    {
        const auto r = NetRecurrence::parseRule("FREQ=WEEKLY;BYDAY=TU");
        ok &= expect(r.isValid() && r.freq == NetRecurrence::ParsedRule::Freq::Weekly,
                     "weekly rule parses");
        ok &= expect(r.weekdays.size() == 1 && r.weekdays.first() == 2,
                     "weekly BYDAY=TU maps to Qt day 2");
    }
    {
        const auto r = NetRecurrence::parseRule("FREQ=WEEKLY;INTERVAL=2;BYDAY=MO,WE,FR");
        ok &= expect(r.interval == 2 && r.weekdays.size() == 3,
                     "weekly interval + multi BYDAY parse");
    }
    {
        const auto r = NetRecurrence::parseRule("FREQ=MONTHLY;BYDAY=1SU");
        ok &= expect(r.isValid() && r.monthlyOrdinal == 1 && r.monthlyWeekday == 7,
                     "monthly first-Sunday parses");
    }
    {
        const auto r = NetRecurrence::parseRule("FREQ=MONTHLY;BYDAY=-1WE");
        ok &= expect(r.isValid() && r.monthlyOrdinal == -1 && r.monthlyWeekday == 3,
                     "monthly last-Wednesday parses");
    }
    {
        ok &= expect(!NetRecurrence::parseRule("FREQ=YEARLY").isValid(),
                     "unsupported FREQ is invalid");
        ok &= expect(!NetRecurrence::parseRule("garbage").isValid(),
                     "garbage rule is invalid");
        ok &= expect(!NetRecurrence::parseRule("FREQ=MONTHLY").isValid(),
                     "monthly without BYDAY is invalid");
    }

    // --- weekly next occurrence ----------------------------------------
    {
        // Tuesdays 20:00 UTC. After 2026-06-01 00:00Z → Tue Jun 2 20:00Z.
        const QDateTime occ = NetRecurrence::nextOccurrence(
            "FREQ=WEEKLY;BYDAY=TU", "20:00", "Etc/UTC", QDate(), utc(2026, 6, 1, 0, 0));
        ok &= expect(occ.toUTC() == utc(2026, 6, 2, 20, 0),
                     "weekly Tuesday picks the next Tuesday at 20:00 UTC");
    }
    {
        // Same day but earlier than the time → still fires today.
        const QDateTime occ = NetRecurrence::nextOccurrence(
            "FREQ=WEEKLY;BYDAY=TU", "20:00", "Etc/UTC", QDate(), utc(2026, 6, 2, 10, 0));
        ok &= expect(occ.toUTC() == utc(2026, 6, 2, 20, 0),
                     "same-day occurrence later than now is returned");
    }
    {
        // Strictly after: at exactly the occurrence, return the next week.
        const QDateTime occ = NetRecurrence::nextOccurrence(
            "FREQ=WEEKLY;BYDAY=TU", "20:00", "Etc/UTC", QDate(), utc(2026, 6, 2, 20, 0));
        ok &= expect(occ.toUTC() == utc(2026, 6, 9, 20, 0),
                     "occurrence is strictly after the reference instant");
    }
    {
        const QDateTime after = utc(2026, 6, 5, 0, 0);
        const QDateTime anchored = NetRecurrence::nextOccurrence(
            "FREQ=WEEKLY", "20:00", "Etc/UTC", QDate(2026, 6, 4), after);
        const QDateTime unanchored = NetRecurrence::nextOccurrence(
            "FREQ=WEEKLY", "20:00", "Etc/UTC", QDate(), after);
        ok &= expect(anchored.toUTC() == utc(2026, 6, 11, 20, 0),
                     "weekly rule without BYDAY uses the anchor's weekday");
        ok &= expect(!unanchored.isValid(),
                     "weekly rule without BYDAY or anchor has no occurrence");
    }

    // --- weekly INTERVAL phase (needs startDate anchor) -----------------
    {
        // Every 2 weeks on Tuesday, anchored Tue Jun 2 → Jun 2, 16, 30 (NOT Jun 9).
        const QDateTime occ = NetRecurrence::nextOccurrence(
            "FREQ=WEEKLY;INTERVAL=2;BYDAY=TU", "20:00", "Etc/UTC", QDate(2026, 6, 2),
            utc(2026, 6, 2, 20, 0));
        ok &= expect(occ.toUTC() == utc(2026, 6, 16, 20, 0),
                     "biweekly skips the off-week using the startDate anchor");
    }

    // --- monthly nth weekday -------------------------------------------
    {
        // First Sunday of the month. After Jun 1 2026 → Sun Jun 7.
        const QDateTime occ = NetRecurrence::nextOccurrence(
            "FREQ=MONTHLY;BYDAY=1SU", "09:00", "Etc/UTC", QDate(), utc(2026, 6, 1, 0, 0));
        ok &= expect(occ.toUTC() == utc(2026, 6, 7, 9, 0),
                     "monthly first-Sunday resolves to Jun 7");
    }
    {
        // Last Wednesday of June 2026 is Jun 24.
        const QDateTime occ = NetRecurrence::nextOccurrence(
            "FREQ=MONTHLY;BYDAY=-1WE", "09:00", "Etc/UTC", QDate(), utc(2026, 6, 1, 0, 0));
        ok &= expect(occ.toUTC() == utc(2026, 6, 24, 9, 0),
                     "monthly last-Wednesday resolves to Jun 24");
    }
    {
        const QDateTime occ = NetRecurrence::nextOccurrence(
            "FREQ=MONTHLY;BYDAY=5MO", "09:00", "Etc/UTC", QDate(), utc(2026, 2, 1, 0, 0));
        ok &= expect(occ.toUTC() == utc(2026, 3, 30, 9, 0),
                     "fifth Monday skips February and occurs on March 30");
    }
    {
        // February 2028 starts on a Tuesday and has 29 days, so the leap day is
        // both its fifth and its last Tuesday.
        const QDateTime fifth = NetRecurrence::nextOccurrence(
            "FREQ=MONTHLY;BYDAY=5TU", "09:00", "Etc/UTC", QDate(), utc(2028, 2, 1, 0, 0));
        const QDateTime last = NetRecurrence::nextOccurrence(
            "FREQ=MONTHLY;BYDAY=-1TU", "09:00", "Etc/UTC", QDate(), utc(2028, 2, 1, 0, 0));
        ok &= expect(fifth.toUTC() == utc(2028, 2, 29, 9, 0),
                     "fifth Tuesday of February 2028 is the leap day");
        ok &= expect(last.toUTC() == utc(2028, 2, 29, 9, 0),
                     "last Tuesday of February 2028 is the leap day");
    }

    // --- daily interval -------------------------------------------------
    {
        // Every 3 days anchored Jun 1 → Jun 1, 4, 7. After Jun 2 → Jun 4.
        const QDateTime occ = NetRecurrence::nextOccurrence(
            "FREQ=DAILY;INTERVAL=3", "12:00", "Etc/UTC", QDate(2026, 6, 1),
            utc(2026, 6, 2, 0, 0));
        ok &= expect(occ.toUTC() == utc(2026, 6, 4, 12, 0),
                     "every-3-days honors the anchor phase");
    }

    // --- DST correctness (America/Chicago, 20:00 local stays 20:00) -----
    // A host without these zones fails here rather than on a DST assertion.
    ok &= expect(QTimeZone("America/Chicago").isValid()
                     && QTimeZone("Australia/Lord_Howe").isValid(),
                 "the time zone database has America/Chicago and Australia/Lord_Howe");
    {
        // Winter (CST = UTC-6): Tue Feb 3 2026, 20:00 CST = Feb 4 02:00 UTC.
        const QDateTime winter = NetRecurrence::nextOccurrence(
            "FREQ=WEEKLY;BYDAY=TU", "20:00", "America/Chicago", QDate(), utc(2026, 2, 1, 0, 0));
        const QDateTime winterLocal = winter.toTimeZone(QTimeZone("America/Chicago"));
        ok &= expect(winterLocal.time() == QTime(20, 0),
                     "winter net is 20:00 local (CST)");
        ok &= expect(winter.toUTC() == utc(2026, 2, 4, 2, 0),
                     "20:00 CST equals 02:00 UTC");

        // Summer (CDT = UTC-5): Tue Jul 7 2026, 20:00 CDT = Jul 8 01:00 UTC.
        // Use noon UTC as the reference so the local search day is Jul 1 (a
        // midnight-UTC reference would land on Jun 30 evening Chicago time).
        const QDateTime summer = NetRecurrence::nextOccurrence(
            "FREQ=WEEKLY;BYDAY=TU", "20:00", "America/Chicago", QDate(), utc(2026, 7, 1, 12, 0));
        const QDateTime summerLocal = summer.toTimeZone(QTimeZone("America/Chicago"));
        ok &= expect(summerLocal.time() == QTime(20, 0),
                     "summer net is still 20:00 local (CDT)");
        ok &= expect(summer.toUTC() == utc(2026, 7, 8, 1, 0),
                     "20:00 CDT equals 01:00 UTC — DST offset applied");
    }
    {
        const QDateTime gap = NetRecurrence::nextOccurrence(
            "FREQ=WEEKLY;BYDAY=SU", "02:30", "America/Chicago", QDate(), utc(2026, 3, 8, 7, 55));
        const QDateTime following = NetRecurrence::nextOccurrence(
            "FREQ=WEEKLY;BYDAY=SU", "02:30", "America/Chicago", QDate(), utc(2026, 3, 8, 8, 30));
        ok &= expect(gap.toUTC() == utc(2026, 3, 8, 8, 30),
                     "02:30 in the spring-forward gap resolves to 03:30 CDT that day");
        ok &= expect(following.toUTC() == utc(2026, 3, 15, 7, 30),
                     "the following week returns to 02:30 CDT");
    }
    {
        // Lord Howe Island springs forward 30 minutes (02:00 -> 02:30) on Sun
        // Oct 4 2026, so a skipped 02:15 moves by the gap, to 02:45 local.
        const QDateTime gap = NetRecurrence::nextOccurrence(
            "FREQ=WEEKLY;BYDAY=SU", "02:15", "Australia/Lord_Howe", QDate(), utc(2026, 10, 3, 0, 0));
        ok &= expect(gap.toUTC() == utc(2026, 10, 3, 15, 45),
                     "a 30-minute gap moves 02:15 to 02:45 local, not 03:15");
    }
    {
        // 01:30 happens twice in Chicago on Sun Nov 1 2026 (02:00 CDT falls back
        // to 01:00 CST). RFC 5545 takes the first: 01:30 CDT = 06:30Z.
        const QDateTime overlap = NetRecurrence::nextOccurrence(
            "FREQ=WEEKLY;BYDAY=SU", "01:30", "America/Chicago", QDate(), utc(2026, 10, 31, 12, 0));
        const QDateTime following = NetRecurrence::nextOccurrence(
            "FREQ=WEEKLY;BYDAY=SU", "01:30", "America/Chicago", QDate(), overlap);
        ok &= expect(overlap.toUTC() == utc(2026, 11, 1, 6, 30),
                     "01:30 on the fall-back night is the first 01:30 (CDT)");
        ok &= expect(following.toUTC() == utc(2026, 11, 8, 7, 30),
                     "the repeated 01:30 does not fire a second time that night");
    }

    // --- one-time ("Once" / Repeat = Never) -----------------------------
    {
        // Empty rule = single event at startDate + timeOfDay.
        const QDateTime occ = NetRecurrence::nextOccurrence(
            "", "20:00", "Etc/UTC", QDate(2026, 6, 20), utc(2026, 6, 19, 0, 0));
        ok &= expect(occ.toUTC() == utc(2026, 6, 20, 20, 0),
                     "one-time net fires at its start date/time");

        // Already past → no occurrence.
        const QDateTime gone = NetRecurrence::nextOccurrence(
            "", "20:00", "Etc/UTC", QDate(2026, 6, 20), utc(2026, 6, 21, 0, 0));
        ok &= expect(!gone.isValid(), "one-time net does not recur once past");

        // Same-day-later still fires (the same-day testing case).
        const QDateTime sameDay = NetRecurrence::nextOccurrence(
            "", "20:00", "Etc/UTC", QDate(2026, 6, 19), utc(2026, 6, 19, 10, 0));
        ok &= expect(sameDay.toUTC() == utc(2026, 6, 19, 20, 0),
                     "one-time net later the same day still fires");

        // No date → nothing.
        ok &= expect(!NetRecurrence::nextOccurrence("", "20:00", "Etc/UTC", QDate(),
                                                    utc(2026, 6, 19, 0, 0)).isValid(),
                     "one-time net with no date yields nothing");
    }

    // --- describeRule ---------------------------------------------------
    {
        ok &= expect(NetRecurrence::describeRule("FREQ=WEEKLY;BYDAY=TU") == "Weekly on Tuesday",
                     "weekly description");
        ok &= expect(NetRecurrence::describeRule("FREQ=WEEKLY;INTERVAL=2;BYDAY=MO,WE")
                         == "Every 2 weeks on Monday, Wednesday",
                     "biweekly multi-day description");
        ok &= expect(NetRecurrence::describeRule("FREQ=MONTHLY;BYDAY=1SU")
                         == "Monthly on the first Sunday",
                     "monthly description");
        ok &= expect(NetRecurrence::describeRule("FREQ=DAILY") == "Daily", "daily description");
        ok &= expect(NetRecurrence::describeRule("") == "Once", "empty rule describes as Once");
    }

    return ok ? 0 : 1;
}
