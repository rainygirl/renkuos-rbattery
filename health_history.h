// health_history.h - R Battery's battery health history: one sample per day
// of the last full charge, the design capacity, the health percentage and the
// cycle count, kept as a small text file in the user's settings directory.
//
// Like battery_logic.h this has no Haiku headers and nothing gcc 2.95 cannot
// compile, so tests/test_logic.cpp runs it on any host.
//
// The file (~/config/settings/rbattery_health):
//
//     # R Battery health history 1
//     # date full design health cycles unit
//     2026-12-18 16460 16800 98 - mWh
//
// "-" for cycles: the battery does not report a cycle count (ACPI before
// 4.0, or a firmware that reports 0). Unknown lines are skipped on reading.
//
// Size: the last kDailyDays days keep one line per day; older ones are thinned
// to the first sample of each month, and never more than kMaxSamples lines are
// kept. Ten years of daily use stay under 20 KB.

#ifndef RBATTERY_HEALTH_HISTORY_H
#define RBATTERY_HEALTH_HISTORY_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>


// Days since 1970-01-01 of a proleptic Gregorian date, and back
// (H. Hinnant's days_from_civil / civil_from_days).
inline long
DaysFromCivil(int year, int month, int day)
{
	year -= month <= 2 ? 1 : 0;
	long era = (year >= 0 ? year : year - 399) / 400;
	long yoe = year - era * 400;
	long doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
	long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
	return era * 146097 + doe - 719468;
}


inline void
CivilFromDays(long days, int* year, int* month, int* day)
{
	days += 719468;
	long era = (days >= 0 ? days : days - 146096) / 146097;
	long doe = days - era * 146097;
	long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
	long y = yoe + era * 400;
	long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
	long mp = (5 * doy + 2) / 153;
	*day = (int)(doy - (153 * mp + 2) / 5 + 1);
	*month = (int)(mp < 10 ? mp + 3 : mp - 9);
	*year = (int)(y + (*month <= 2 ? 1 : 0));
}


inline void
FormatDay(long days, char* text, size_t size)
{
	int y, m, d;
	CivilFromDays(days, &y, &m, &d);
	snprintf(text, size, "%04d-%02d-%02d", y, m, d);
}


struct HealthSample {
	long	day;		// days since 1970-01-01, local date
	double	full;		// last full charge
	double	design;		// design capacity
	int		health;		// percent (full / design), not clamped at 100
	long	cycles;		// -1: not reported
	int		unit;		// 0 mWh, 1 mAh
};


class HealthHistory {
public:
	enum {
		kMaxSamples = 600,
		kDailyDays = 400,
		kLineLength = 96
	};

	HealthHistory() : fCount(0) {}

	int Count() const { return fCount; }
	const HealthSample& At(int index) const { return fSamples[index]; }
	const HealthSample* Last() const
	{
		return fCount > 0 ? &fSamples[fCount - 1] : NULL;
	}

	void Clear() { fCount = 0; }

	// Parse the file's text. Lines that do not parse are skipped, samples are
	// kept in date order and one per day (the first one of a day wins).
	void Parse(const char* text)
	{
		fCount = 0;
		const char* line = text;
		while (line != NULL && *line != '\0') {
			const char* end = strchr(line, '\n');
			size_t length = end != NULL ? (size_t)(end - line) : strlen(line);
			if (length > 0 && length < kLineLength && line[0] != '#') {
				char buffer[kLineLength];
				memcpy(buffer, line, length);
				buffer[length] = '\0';
				HealthSample sample;
				if (ParseLine(buffer, &sample))
					Insert(sample);
			}
			line = end != NULL ? end + 1 : NULL;
		}
	}

	// Record a sample for its day unless that day already has one. Returns
	// true if the history changed (and so should be written).
	bool Record(const HealthSample& sample)
	{
		if (sample.health <= 0 || sample.full <= 0 || sample.design <= 0)
			return false;
		if (!Insert(sample))
			return false;
		Thin(sample.day);
		return true;
	}

	bool HasDay(long day) const
	{
		for (int i = fCount - 1; i >= 0; i--) {
			if (fSamples[i].day == day)
				return true;
			if (fSamples[i].day < day)
				break;
		}
		return false;
	}

	// The whole file.
	void Write(FILE* file) const
	{
		fprintf(file, "# R Battery health history 1\n"
			"# date full design health cycles unit\n");
		for (int i = 0; i < fCount; i++) {
			char line[kLineLength];
			FormatLine(fSamples[i], line, sizeof(line));
			fprintf(file, "%s\n", line);
		}
	}

	static void FormatLine(const HealthSample& sample, char* line, size_t size)
	{
		char date[16];
		FormatDay(sample.day, date, sizeof(date));
		char cycles[24];
		if (sample.cycles >= 0)
			snprintf(cycles, sizeof(cycles), "%ld", sample.cycles);
		else
			strcpy(cycles, "-");
		snprintf(line, size, "%s %.0f %.0f %d %s %s", date, sample.full,
			sample.design, sample.health, cycles,
			sample.unit == 1 ? "mAh" : "mWh");
	}

	static bool ParseLine(const char* line, HealthSample* sample)
	{
		int y, m, d;
		double full, design;
		int health;
		char cycles[16];
		char unit[8];
		unit[0] = '\0';
		int got = sscanf(line, "%d-%d-%d %lf %lf %d %15s %7s", &y, &m, &d,
			&full, &design, &health, cycles, unit);
		if (got < 7 || y < 1970 || y > 9999 || m < 1 || m > 12 || d < 1
			|| d > 31 || full <= 0 || design <= 0 || health <= 0
			|| health > 1000)
			return false;
		sample->day = DaysFromCivil(y, m, d);
		sample->full = full;
		sample->design = design;
		sample->health = health;
		if (cycles[0] >= '0' && cycles[0] <= '9')
			sample->cycles = strtol(cycles, NULL, 10);
		else
			sample->cycles = -1;
		sample->unit = strcmp(unit, "mAh") == 0 ? 1 : 0;
		return true;
	}

private:
	// Insert in date order; false if the day is already there.
	bool Insert(const HealthSample& sample)
	{
		int at = fCount;
		while (at > 0 && fSamples[at - 1].day > sample.day)
			at--;
		if (at > 0 && fSamples[at - 1].day == sample.day)
			return false;
		if (fCount == kMaxSamples) {
			if (at == 0)
				return false;		// older than everything in a full list
			memmove(&fSamples[0], &fSamples[1],
				(at - 1) * sizeof(HealthSample));
			at--;
			fCount--;
		}
		memmove(&fSamples[at + 1], &fSamples[at],
			(fCount - at) * sizeof(HealthSample));
		fSamples[at] = sample;
		fCount++;
		return true;
	}

	// Samples older than kDailyDays before today: only the first of each
	// month stays.
	void Thin(long today)
	{
		int kept = 0;
		int lastYear = 0;
		int lastMonth = 0;
		for (int i = 0; i < fCount; i++) {
			const HealthSample& sample = fSamples[i];
			if (sample.day < today - kDailyDays) {
				int y, m, d;
				CivilFromDays(sample.day, &y, &m, &d);
				if (y == lastYear && m == lastMonth)
					continue;
				lastYear = y;
				lastMonth = m;
			}
			fSamples[kept++] = sample;
		}
		fCount = kept;
	}

	HealthSample	fSamples[kMaxSamples];
	int				fCount;
};


#endif	// RBATTERY_HEALTH_HISTORY_H
