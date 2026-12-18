// Host tests for battery_logic.h with synthetic battery series.
//
//   make test        (any C++ compiler; no Haiku needed)

#include "../battery_logic.h"
#include "../health_history.h"
#define RBATTERY_STRINGS_TABLES_ONLY
#include "../rbattery_strings.h"

#include <stdio.h>
#include <stdlib.h>

static int sFailures = 0;
static int sChecks = 0;

#define CHECK(cond) \
	do { \
		sChecks++; \
		if (!(cond)) { \
			sFailures++; \
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
		} \
	} while (0)

#define CHECK_NEAR(value, expected, tolerance) \
	do { \
		sChecks++; \
		double v_ = (value), e_ = (expected); \
		if (fabs(v_ - e_) > (tolerance)) { \
			sFailures++; \
			printf("FAIL %s:%d: %s = %g, expected %g +- %g\n", __FILE__, \
				__LINE__, #value, v_, e_, (double)(tolerance)); \
		} \
	} while (0)


static const int D = kBatteryDischarging;
static const int C = kBatteryCharging;


// Steady 8 W discharge, the battery reports the rate: "estimating" first,
// then the exact answer.
static void
TestSteadyReportedRate()
{
	RateEstimator e;
	double cap = 16000.0;
	int firstReady = -1;
	for (int t = 0; t <= 600; t += 5) {
		e.Add(t, D, cap, 16000.0, 8000.0);
		if (firstReady < 0 && e.Ready())
			firstReady = t;
		if (t < 30 + 60)
			CHECK(e.Minutes(cap, 16000.0) == -1);
		cap -= 8000.0 * 5 / 3600.0;
	}
	// settle (30 s) + span (60 s)
	CHECK(firstReady == 90);
	CHECK_NEAR(e.Rate(), 8000.0, 1.0);
	CHECK_NEAR(e.Minutes(cap, 16000.0), cap * 60.0 / 8000.0, 1.0);
}


// A spike right after unplugging (the first readings) must not show.
static void
TestUnplugSpikeIgnored()
{
	RateEstimator e;
	double cap = 15000.0;
	for (int t = 0; t < 60; t += 5)
		e.Add(t, C, cap, 16000.0, 5000.0);
	CHECK(e.Mode() == RateEstimator::kModeCharging);

	// Unplug at t=60: 40 W for the first 25 s, then 7 W.
	for (int t = 60; t <= 400; t += 5) {
		double rate = t < 85 ? 40000.0 : 7000.0;
		e.Add(t, D, cap, 16000.0, rate);
		cap -= rate * 5 / 3600.0;
	}
	CHECK(e.Mode() == RateEstimator::kModeDischarging);
	CHECK_NEAR(e.Rate(), 7000.0, 1.0);
}


// Noisy reported rate: the estimate should stay within a few percent of the
// true mean and move far less than the raw minutes would.
static void
TestNoisyRateIsStable()
{
	RateEstimator e;
	srand(42);
	double cap = 16000.0;
	int lo = 1 << 30, hi = -1;
	double rawLo = 1e9, rawHi = -1;
	for (int t = 0; t <= 1800; t += 5) {
		// 6..10 W uniform noise, mean 8 W, and a 30 W burst once in a while
		double rate = 6000.0 + 4000.0 * (rand() / (double)RAND_MAX);
		if (t % 300 == 150)
			rate = 30000.0;
		e.Add(t, D, cap, 16000.0, rate);
		cap -= 8000.0 * 5 / 3600.0;
		if (t >= 600) {
			int m = e.Minutes(cap, 16000.0);
			int expected = (int)(cap * 60.0 / 8000.0);
			int diff = m - expected;
			if (diff < lo) lo = diff;
			if (diff > hi) hi = diff;
			double raw = cap * 60.0 / rate - expected;
			if (raw < rawLo) rawLo = raw;
			if (raw > rawHi) rawHi = raw;
		}
	}
	printf("  noisy: estimate error %d..%d min, raw error %.0f..%.0f min\n",
		lo, hi, rawLo, rawHi);
	CHECK(lo >= -8 && hi <= 8);
	CHECK(hi - lo < (rawHi - rawLo) / 4);
}


// No reported rate (0): the rate comes from capacity steps.
static void
TestDeltaRateFallback()
{
	RateEstimator e;
	// 6 W discharge, capacity reported in 10 mWh steps, polled every 5 s.
	double exact = 12000.0;
	for (int t = 0; t <= 900; t += 5) {
		double reported = floor(exact / 10.0) * 10.0;
		e.Add(t, D, reported, 16000.0, 0.0);
		exact -= 6000.0 * 5 / 3600.0;
	}
	CHECK(e.Ready());
	CHECK_NEAR(e.Rate(), 6000.0, 600.0);
	int m = e.Minutes(exact, 16000.0);
	CHECK_NEAR(m, exact * 60.0 / 6000.0, 12.0);
}


// Charging: time to full uses full - capacity.
static void
TestChargingTimeToFull()
{
	RateEstimator e;
	double cap = 8000.0;
	for (int t = 0; t <= 300; t += 5) {
		e.Add(t, C, cap, 16000.0, 12000.0);
		cap += 12000.0 * 5 / 3600.0;
	}
	CHECK(e.Ready());
	CHECK_NEAR(e.Minutes(cap, 16000.0), (16000.0 - cap) * 60.0 / 12000.0, 1.0);
	CHECK(e.Minutes(16000.0, 16000.0) == 0);
}


// On AC and not charging: nothing to estimate. Rate 24 with state 0 is what
// the VAIO P reports when full on AC.
static void
TestIdle()
{
	RateEstimator e;
	for (int t = 0; t <= 300; t += 5)
		e.Add(t, 0, 15800.0, 15960.0, 24.0);
	CHECK(!e.Ready());
	CHECK(e.Minutes(15800.0, 15960.0) == -1);
}


// A long gap (sleep) starts the estimate over.
static void
TestGapResets()
{
	RateEstimator e;
	double cap = 16000.0;
	for (int t = 0; t <= 300; t += 5)
		e.Add(t, D, cap, 16000.0, 8000.0);
	CHECK(e.Ready());
	e.Add(300 + 3600, D, cap, 16000.0, 8000.0);
	CHECK(!e.Ready());
}


// An absurd answer (tiny rate) is not shown.
static void
TestAbsurdHidden()
{
	RateEstimator e;
	for (int t = 0; t <= 300; t += 5)
		e.Add(t, D, 16000.0, 16000.0, 50.0);
	CHECK(e.Ready());
	CHECK(e.Minutes(16000.0, 16000.0) == -1);
	RateEstimator f;
	for (int t = 0; t <= 300; t += 5)
		f.Add(t, D, 16000.0, 16000.0, 4294967295.0);
	CHECK(!f.Ready());
}


// ---- notifications --------------------------------------------------------

static void
TestThresholdsOncePerCycle()
{
	AlertSettings s;		// 15 / 7, no "charged"
	LowBatteryAlerter a;
	int warnings = 0, criticals = 0;
	for (int cycle = 0; cycle < 2; cycle++) {
		for (double p = 40.0; p >= 2.0; p -= 0.5) {
			int ev = a.Update(s, p, D);
			if (ev == LowBatteryAlerter::kEventWarning) {
				warnings++;
				CHECK_NEAR(p, 15.0, 0.01);
			}
			if (ev == LowBatteryAlerter::kEventCritical) {
				criticals++;
				CHECK_NEAR(p, 7.0, 0.01);
			}
			// Some jitter around the threshold must not repeat it.
			if (p < 14.0 && p > 13.0)
				CHECK(a.Update(s, 15.2, D) == LowBatteryAlerter::kEventNone);
		}
		// Plug in: re-armed for the next discharge.
		CHECK(a.Update(s, 3.0, C) == LowBatteryAlerter::kEventNone);
	}
	CHECK(warnings == 2);
	CHECK(criticals == 2);
}


static void
TestFastDropGivesOnlyCritical()
{
	AlertSettings s;
	LowBatteryAlerter a;
	CHECK(a.Update(s, 50.0, D) == LowBatteryAlerter::kEventNone);
	CHECK(a.Update(s, 5.0, D) == LowBatteryAlerter::kEventCritical);
	CHECK(a.Update(s, 4.0, D) == LowBatteryAlerter::kEventNone);
}


static void
TestStartBelowThreshold()
{
	AlertSettings s;
	LowBatteryAlerter a;
	CHECK(a.Update(s, 12.0, D) == LowBatteryAlerter::kEventWarning);
	CHECK(a.Update(s, 11.0, D) == LowBatteryAlerter::kEventNone);
}


static void
TestFirmwareCriticalFlag()
{
	AlertSettings s;
	LowBatteryAlerter a;
	CHECK(a.Update(s, 30.0, D | kBatteryCritical)
		== LowBatteryAlerter::kEventCritical);
	s.critical = 0;
	LowBatteryAlerter b;
	CHECK(b.Update(s, 30.0, D | kBatteryCritical)
		== LowBatteryAlerter::kEventNone);
}


static void
TestThresholdsOff()
{
	AlertSettings s;
	s.warning = 0;
	s.critical = 0;
	LowBatteryAlerter a;
	for (double p = 100.0; p >= 0.0; p -= 1.0)
		CHECK(a.Update(s, p, D) == LowBatteryAlerter::kEventNone);
}


static void
TestCharged()
{
	AlertSettings s;
	s.notifyFull = true;
	LowBatteryAlerter a;

	// Starting up full on AC: nothing.
	CHECK(a.Update(s, 100.0, 0) == LowBatteryAlerter::kEventNone);
	CHECK(a.Update(s, 100.0, 0) == LowBatteryAlerter::kEventNone);

	// Charging, then the charger stops at 80% (battery care limit): once.
	CHECK(a.Update(s, 70.0, C) == LowBatteryAlerter::kEventNone);
	CHECK(a.Update(s, 80.0, 0) == LowBatteryAlerter::kEventCharged);
	CHECK(a.Update(s, 80.0, 0) == LowBatteryAlerter::kEventNone);

	// Charging up to 100% still flagged charging: once, not again when the
	// charging bit then drops.
	CHECK(a.Update(s, 60.0, D) == LowBatteryAlerter::kEventNone);
	CHECK(a.Update(s, 99.0, C) == LowBatteryAlerter::kEventNone);
	CHECK(a.Update(s, 100.0, C) == LowBatteryAlerter::kEventCharged);
	CHECK(a.Update(s, 100.0, C) == LowBatteryAlerter::kEventNone);
	CHECK(a.Update(s, 100.0, 0) == LowBatteryAlerter::kEventNone);

	// Off: never.
	s.notifyFull = false;
	LowBatteryAlerter b;
	CHECK(b.Update(s, 70.0, C) == LowBatteryAlerter::kEventNone);
	CHECK(b.Update(s, 100.0, C) == LowBatteryAlerter::kEventNone);
	CHECK(b.Update(s, 100.0, 0) == LowBatteryAlerter::kEventNone);
}


static void
TestHealth()
{
	CHECK(BatteryHealth(15960.0, 16800.0) == 95);
	CHECK(BatteryHealth(16800.0, 16800.0) == 100);
	CHECK(BatteryHealth(0.0, 16800.0) == -1);
	CHECK(BatteryHealth(15960.0, 0.0) == -1);
	CHECK(BatteryHealth(4294967295.0, 16800.0) == -1);
}


static HealthSample
Sample(long day, double full, double design, long cycles)
{
	HealthSample s;
	s.day = day;
	s.full = full;
	s.design = design;
	s.health = BatteryHealth(full, design);
	s.cycles = cycles;
	s.unit = 0;
	return s;
}


static void
TestDates()
{
	CHECK(DaysFromCivil(1970, 1, 1) == 0);
	CHECK(DaysFromCivil(2000, 3, 1) == 11017);
	CHECK(DaysFromCivil(2026, 12, 18) == 20805);
	for (long d = 18000; d < 23000; d += 7) {
		int y, m, dd;
		CivilFromDays(d, &y, &m, &dd);
		CHECK(DaysFromCivil(y, m, dd) == d);
	}
	char text[16];
	FormatDay(DaysFromCivil(2024, 2, 29), text, sizeof(text));
	CHECK(strcmp(text, "2024-02-29") == 0);
}


// One sample per day, written and read back the same.
static void
TestHistoryRoundTrip()
{
	static HealthHistory h;
	h.Clear();
	long today = DaysFromCivil(2026, 12, 18);
	CHECK(h.Record(Sample(today, 16460, 16800, -1)));
	CHECK(!h.Record(Sample(today, 16000, 16800, -1)));		// same day
	CHECK(h.Record(Sample(today - 3, 16600, 16800, 41)));		// out of order
	CHECK(!h.Record(Sample(today + 1, 0, 16800, 5)));		// health unknown
	CHECK(!h.Record(Sample(today + 1, 16000, 0, 5)));
	CHECK(h.Count() == 2);
	CHECK(h.At(0).day == today - 3 && h.At(0).cycles == 41);
	CHECK(h.Last()->day == today && h.Last()->health == 98);
	CHECK(h.HasDay(today) && !h.HasDay(today - 1));

	char line[HealthHistory::kLineLength];
	HealthHistory::FormatLine(h.At(1), line, sizeof(line));
	CHECK(strcmp(line, "2026-12-18 16460 16800 98 - mWh") == 0);

	FILE* file = tmpfile();
	h.Write(file);
	rewind(file);
	char text[4096];
	size_t got = fread(text, 1, sizeof(text) - 1, file);
	text[got] = '\0';
	fclose(file);

	static HealthHistory back;
	back.Parse(text);
	CHECK(back.Count() == 2);
	CHECK(back.At(0).day == today - 3 && back.At(0).cycles == 41
		&& back.At(0).health == 99);
	CHECK(back.At(1).cycles == -1 && back.At(1).full == 16460.0);

	// Damaged lines and comments are skipped; the rest still reads.
	back.Parse("# x\ngarbage\n2026-13-01 1 2 3 - mWh\n"
		"2026-12-01 5000 6000 83 12 mAh\n2026-12-02 0 6000 0 - mWh\n"
		"2026-12-01 4000 6000 67 13 mAh");
	CHECK(back.Count() == 1);
	CHECK(back.At(0).health == 83 && back.At(0).unit == 1
		&& back.At(0).cycles == 12);
}


// Years of daily samples stay small: old ones thinned to one a month.
static void
TestHistoryThinning()
{
	static HealthHistory h;
	h.Clear();
	long start = DaysFromCivil(2016, 1, 1);
	long end = DaysFromCivil(2026, 12, 31);
	double full = 48000;
	for (long d = start; d <= end; d++) {
		h.Record(Sample(d, full, 48000, (d - start) / 2));
		full -= 3.0;
	}
	CHECK(h.Count() <= HealthHistory::kMaxSamples);
	CHECK(h.Count() >= HealthHistory::kDailyDays);
	CHECK(h.Last()->day == end);
	// The last kDailyDays days are all there.
	for (long d = end - HealthHistory::kDailyDays; d <= end; d++)
		CHECK(h.HasDay(d));
	// Still in order, one per day.
	for (int i = 1; i < h.Count(); i++)
		CHECK(h.At(i).day > h.At(i - 1).day);

	FILE* file = tmpfile();
	h.Write(file);
	long size = ftell(file);
	fclose(file);
	CHECK(size < 24 * 1024);
	printf("  11 years of daily samples: %d lines, %ld bytes\n", h.Count(),
		size);
}


// The printf conversions of each string, e.g. "%d%s" for "%d%% (%s)".
static void
Conversions(const char* format, char* out, size_t size)
{
	size_t n = 0;
	for (const char* p = format; *p != '\0'; p++) {
		if (*p != '%')
			continue;
		p++;
		if (*p == '%')
			continue;
		while (*p != '\0' && strchr("0123456789.-+# l", *p) != NULL)
			p++;
		if (n + 2 < size) {
			out[n++] = '%';
			out[n++] = *p;
		}
	}
	out[n] = '\0';
}


static void
TestTranslationsMatch()
{
	for (int i = 0; i < S_COUNT; i++) {
		char en[64], ko[64];
		CHECK(kStringsEnglish[i] != NULL && kStringsKorean[i] != NULL);
		Conversions(kStringsEnglish[i], en, sizeof(en));
		Conversions(kStringsKorean[i], ko, sizeof(ko));
		if (strcmp(en, ko) != 0)
			printf("  string %d: \"%s\" vs \"%s\"\n", i, en, ko);
		CHECK(strcmp(en, ko) == 0);
	}
}


int
main()
{
	TestSteadyReportedRate();
	TestUnplugSpikeIgnored();
	TestNoisyRateIsStable();
	TestDeltaRateFallback();
	TestChargingTimeToFull();
	TestIdle();
	TestGapResets();
	TestAbsurdHidden();
	TestThresholdsOncePerCycle();
	TestFastDropGivesOnlyCritical();
	TestStartBelowThreshold();
	TestFirmwareCriticalFlag();
	TestThresholdsOff();
	TestCharged();
	TestHealth();
	TestDates();
	TestHistoryRoundTrip();
	TestHistoryThinning();
	TestTranslationsMatch();

	printf("%d checks, %d failed\n", sChecks, sFailures);
	return sFailures == 0 ? 0 : 1;
}
