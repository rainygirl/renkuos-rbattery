// battery_logic.h - the parts of R Battery that do not touch Haiku: the
// smoothed time estimate, the low battery notification rules and the health
// figure. Kept free of Haiku headers (and of anything gcc 2.95 cannot
// compile) so that tests/test_logic.cpp can run them on any host with
// synthetic series.
//
// Units: capacities and rates are whatever the ACPI battery reports, either
// mWh and mW or mAh and mA. Only ratios are used, so either works. Times are
// seconds.

#ifndef RBATTERY_BATTERY_LOGIC_H
#define RBATTERY_BATTERY_LOGIC_H

#include <math.h>


// ACPI _BST state bits.
enum {
	kBatteryDischarging	= 0x01,
	kBatteryCharging	= 0x02,
	kBatteryCritical	= 0x04
};


// Smooths the charge or discharge rate and turns it into minutes to empty or
// to full.
//
// - The rate is an exponential moving average with a time constant of
//   kTau seconds, weighted by the time between samples, so a five second
//   poll and an irregular one give the same result.
// - When the direction changes (plugged in, unplugged, charging done) the
//   average starts over, and the first kSettle seconds after that are thrown
//   away: right after a plug or unplug the firmware often reports a rate that
//   is far off for a few readings.
// - Once warmed up, a single sample is clamped to between a third and three
//   times the average, so one wild reading cannot swing the estimate.
// - It reports nothing ("estimating") until it has averaged at least kMinSpan
//   seconds of samples.
// - The rate is the battery's own Current Rate when it gives a sane one;
//   otherwise it is worked out from how fast the remaining capacity moves.
// - A gap of more than kMaxGap seconds between readings (sleep, a stalled
//   poll) also starts over.
class RateEstimator {
public:
	enum Mode {
		kModeIdle = 0,			// on AC and not charging, or no battery
		kModeDischarging,
		kModeCharging
	};

	RateEstimator()
	{
		Reset(kModeIdle, 0.0);
	}

	// Feed one reading. rate is the reported Current Rate, or a negative
	// value if the battery did not report one.
	void Add(double now, int state, double capacity, double full, double rate)
	{
		(void)full;
		int mode = ModeFor(state);
		bool gap = now - fLastSeen > kMaxGap || now < fLastSeen;
		fLastSeen = now;
		if (mode != fMode || gap) {
			Reset(mode, now);
			return;
		}
		if (mode == kModeIdle)
			return;
		if (now - fModeStart < kSettle)
			return;

		double sample = -1.0;
		if (rate > 0.0 && rate < kMaxRate) {
			sample = rate;
			fHaveAnchor = false;
		} else
			sample = DeltaRate(now, capacity);
		if (sample <= 0.0)
			return;

		if (!fHaveSample) {
			fRate = sample;
			fFirstSample = now;
			fLastSample = now;
			fHaveSample = true;
			fSamples = 1;
			return;
		}

		double dt = now - fLastSample;
		if (dt <= 0.0)
			return;
		if (fSamples >= kWarmSamples) {
			if (sample > fRate * 3.0)
				sample = fRate * 3.0;
			else if (sample < fRate / 3.0)
				sample = fRate / 3.0;
		}
		double alpha = 1.0 - exp(-dt / kTau);
		fRate += alpha * (sample - fRate);
		fLastSample = now;
		fSamples++;
	}

	int Mode() const { return fMode; }

	bool Ready() const
	{
		return fMode != kModeIdle && fHaveSample && fSamples >= 2
			&& fLastSample - fFirstSample >= kMinSpan && fRate > 0.0;
	}

	// Smoothed rate, or -1 if there is none yet.
	double Rate() const { return fHaveSample ? fRate : -1.0; }

	// Minutes to empty (discharging) or to full (charging); -1 while still
	// estimating, when idle, or when the answer would be absurd (over two
	// days).
	int Minutes(double capacity, double full) const
	{
		if (!Ready())
			return -1;
		double left;
		if (fMode == kModeDischarging)
			left = capacity;
		else {
			left = full - capacity;
			if (left < 0.0)
				left = 0.0;
		}
		double minutes = left * 60.0 / fRate;
		if (minutes > 48.0 * 60.0)
			return -1;
		return (int)(minutes + 0.5);
	}

	static int ModeFor(int state)
	{
		if ((state & kBatteryDischarging) != 0)
			return kModeDischarging;
		if ((state & kBatteryCharging) != 0)
			return kModeCharging;
		return kModeIdle;
	}

	// Tuning, in seconds.
	enum {
		kTau = 180,			// EMA time constant: about the last three minutes
		kSettle = 30,		// ignored after a plug/unplug
		kMinSpan = 60,		// of samples before the first estimate
		kMaxGap = 600,		// longer than this between samples: start over
		kWarmSamples = 4	// samples before spikes are clamped
	};

private:
	// Rate from the capacity itself: the time between two steps of the
	// remaining capacity. The first step after (re)anchoring only marks where
	// a step happened, since the anchor itself was taken somewhere inside one.
	double DeltaRate(double now, double capacity)
	{
		if (capacity < 0.0)
			return -1.0;
		if (!fHaveAnchor) {
			fHaveAnchor = true;
			fAnchorExact = false;
			fAnchorTime = now;
			fAnchorCapacity = capacity;
			return -1.0;
		}
		if (capacity == fAnchorCapacity)
			return -1.0;

		bool expected = fMode == kModeDischarging
			? capacity < fAnchorCapacity : capacity > fAnchorCapacity;
		double result = -1.0;
		if (expected && fAnchorExact && now > fAnchorTime) {
			result = fabs(capacity - fAnchorCapacity) * 3600.0
				/ (now - fAnchorTime);
		}
		fAnchorExact = expected;
		fAnchorTime = now;
		fAnchorCapacity = capacity;
		return result;
	}

	void Reset(int mode, double now)
	{
		fMode = mode;
		fModeStart = now;
		fLastSeen = now;
		fRate = 0.0;
		fHaveSample = false;
		fSamples = 0;
		fFirstSample = 0.0;
		fLastSample = 0.0;
		fHaveAnchor = false;
		fAnchorExact = false;
		fAnchorTime = now;
		fAnchorCapacity = 0.0;
	}

	// Above this, a reported rate is taken as "unknown" (0xFFFFFFFF and the
	// like): 100 kW or 100 A.
	enum { kMaxRate = 100000000 };

	int		fMode;
	double	fModeStart;
	double	fLastSeen;
	double	fRate;
	bool	fHaveSample;
	int		fSamples;
	double	fFirstSample;
	double	fLastSample;
	bool	fHaveAnchor;
	bool	fAnchorExact;
	double	fAnchorTime;
	double	fAnchorCapacity;
};


struct AlertSettings {
	int		warning;		// percent, 0 = off
	int		critical;		// percent, 0 = off
	bool	notifyFull;		// tell when charging has finished

	AlertSettings()
		:
		warning(15),
		critical(7),
		notifyFull(false)
	{
	}
};


// Decides when to send the low battery and "charged" notifications.
//
// - On battery, each threshold fires once per discharge cycle. Reaching the
//   critical level (or the firmware flagging the battery critical) also counts
//   as the warning, so a fast drop past both gives one notification only.
// - Any reading that is not discharging (plugged in) re-arms both.
// - "Charged" fires once when the battery was seen charging and then stops
//   charging while still plugged in, or reaches 100% while charging. It is
//   not sent when the gauge starts up on an already full, plugged-in battery,
//   and it re-arms once the battery discharges again.
class LowBatteryAlerter {
public:
	enum {
		kEventNone		= 0,
		kEventWarning	= 1,
		kEventCritical	= 2,
		kEventCharged	= 4
	};

	LowBatteryAlerter()
		:
		fWarned(false),
		fCritical(false),
		fSawCharging(false),
		fChargedSent(false)
	{
	}

	int Update(const AlertSettings& settings, double percent, int state)
	{
		if ((state & kBatteryDischarging) == 0) {
			fWarned = false;
			fCritical = false;
			if (!settings.notifyFull) {
				fSawCharging = (state & kBatteryCharging) != 0;
				return kEventNone;
			}
			if ((state & kBatteryCharging) != 0) {
				if (!fSawCharging)
					fChargedSent = false;
				fSawCharging = true;
				if (percent >= 99.5 && !fChargedSent) {
					fChargedSent = true;
					return kEventCharged;
				}
				return kEventNone;
			}
			if (fSawCharging && !fChargedSent) {
				fSawCharging = false;
				fChargedSent = true;
				return kEventCharged;
			}
			fSawCharging = false;
			return kEventNone;
		}

		fSawCharging = false;
		fChargedSent = false;

		bool critical = settings.critical > 0
			&& (percent <= settings.critical
				|| (state & kBatteryCritical) != 0);
		if (critical && !fCritical) {
			fCritical = true;
			fWarned = true;
			return kEventCritical;
		}
		if (settings.warning > 0 && percent <= settings.warning && !fWarned) {
			fWarned = true;
			return kEventWarning;
		}
		return kEventNone;
	}

private:
	bool	fWarned;
	bool	fCritical;
	bool	fSawCharging;
	bool	fChargedSent;
};


// Health: last full charge as a percentage of the design capacity, or -1 if
// either is unknown. Not clamped at 100: a new battery can exceed its design.
inline int
BatteryHealth(double lastFull, double design)
{
	if (lastFull <= 0.0 || design <= 0.0 || lastFull >= 4.0e9
		|| design >= 4.0e9)
		return -1;
	return (int)(lastFull * 100.0 / design + 0.5);
}


#endif	// RBATTERY_BATTERY_LOGIC_H
