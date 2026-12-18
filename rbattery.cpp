// rbattery - a Deskbar tray battery gauge for Haiku.
//
// It shows the battery charge in the Deskbar tray (the replicant shelf, next
// to the clock) and nowhere else: no window, and no entry in the Deskbar team
// list. The executable adds a replicant to the tray and then quits, so the
// reading lives inside Deskbar's own process. Deskbar persists its shelf, so
// the gauge reappears on its own after a reboot as long as this executable
// stays where it is.
//
// The readings come from the ACPI battery driver at /dev/power/acpi_battery/N,
// through its ioctls (GET_BATTERY_INFO for the _BST status, and
// GET_EXTENDED_BATTERY_INFO for the _BIX/_BIF information: design capacity,
// last full charge, cycle count, model, serial, chemistry). If the ioctls are
// refused, the short text report a read() returns is parsed instead:
//
//     Battery Status:
//      State 2, Current Rate 1500, Capacity 16290, Voltage 8262
//
//     Battery Info:
//      Power Unit 0, Design Capacity 16800, Last Full Charge 16460, ...
//
// State is the ACPI _BST bit field: 1 discharging, 2 charging, 4 critical.
// /dev/power/acpi_ac is not used: a read on it blocks, which would freeze
// Deskbar's window thread. "Not discharging" is taken to mean AC power.
//
// The time left is smoothed (see battery_logic.h), the low battery
// notifications are sent with BNotification, and the thresholds are kept in
// ~/config/settings/rbattery_settings. Click the tray icon for the menu.
//
// Battery health history (see health_history.h): while the tray item (or the
// health window) runs, one sample a day of the last full charge, the design
// capacity, the health and the cycle count goes to
// ~/config/settings/rbattery_health. There is no scheduler: a day on which
// R Battery does not run simply has no sample. "Battery health..." in the
// menu starts `rbattery --health`, a separate team, so that the window and
// its drawing code live outside Deskbar.
//
// Test hook: if RBATTERY_FAKE_BATTERY names a file, or
// ~/config/settings/rbattery_fake_battery exists, the battery is read from
// that file instead of the driver. It holds the driver's text report (as
// above), plus an optional "Cycle Count N". RBATTERY_TODAY=YYYY-MM-DD sets
// the date a sample is recorded under.
//
// IMPORTANT - build with the PRIMARY architecture. On an x86 hybrid Haiku,
// Deskbar is the x86_gcc2 binary and can only load add-ons of the same
// architecture, so this must be built with the gcc2 compiler (the default
// `g++`). The code is kept gcc2-compatible for that reason.
//
// Build:  make
// Use:    ./rbattery            add it to the tray
//         ./rbattery --remove   take it back out
//         ./rbattery --help     the other options (readings, settings, ...)
//
// This file is both the application (main) and the Deskbar add-on that Deskbar
// loads to re-create the replicant (instantiate_deskbar_item).

#include <Alert.h>
#include <Application.h>
#include <Deskbar.h>
#include <Drivers.h>
#include <File.h>
#include <FindDirectory.h>
#include <Font.h>
#include <LocaleRoster.h>
#include <Menu.h>
#include <MenuItem.h>
#include <MessageRunner.h>
#include <Notification.h>
#include <OS.h>
#include <Path.h>
#include <PopUpMenu.h>
#include <Roster.h>
#include <String.h>
#include <View.h>
#include <Window.h>

#include <ctype.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "battery_logic.h"
#include "health_history.h"
#include "rbattery_strings.h"

#define APP_SIGNATURE	"application/x-vnd.rain-rbattery"
#define REPLICANT_NAME	"rbattery"
#define SETTINGS_NAME	"rbattery_settings"
#define HISTORY_NAME	"rbattery_health"
#define FAKE_NAME		"rbattery_fake_battery"

static const uint32 kMsgTick = 'tick';
static const uint32 kMsgSetWarning = 'swrn';
static const uint32 kMsgSetCritical = 'scrt';
static const uint32 kMsgToggleFull = 'sful';
static const uint32 kMsgShowDetails = 'dtls';
static const uint32 kMsgShowHealth = 'hlth';
static const bigtime_t kInterval = 5000000;		// refresh every 5 seconds

static const int32 kWarningChoices[] = { 0, 10, 15, 20, 25, 30 };
static const int32 kCriticalChoices[] = { 0, 3, 5, 7, 10 };


// ---- the battery driver's interface ---------------------------------------
// From headers/private/device/power_managment.h, which is not part of the
// public SDK; copied so that this builds against any Haiku development
// package.

enum {
	kIdentifyDevice = B_DEVICE_OP_CODES_END + 20001,
	kGetBatteryInfo,
	kGetExtendedBatteryInfo
};

#define BATTERY_STRING_LENGTH	32
#define ACPI_UNKNOWN			0xffffffffUL
#define ACPI_REVISION_BIF		0xffff

struct acpi_status_info {
	uint32	state;
	uint32	current_rate;
	uint32	capacity;
	uint32	voltage;
};

struct acpi_extended_info {
	uint32	power_unit;
	uint32	design_capacity;
	uint32	last_full_charge;
	uint32	technology;
	uint32	design_voltage;
	uint32	design_capacity_warning;
	uint32	design_capacity_low;
	uint32	capacity_granularity_1;
	uint32	capacity_granularity_2;
	char	model_number[BATTERY_STRING_LENGTH];
	char	serial_number[BATTERY_STRING_LENGTH];
	char	type[BATTERY_STRING_LENGTH];
	char	oem_info[BATTERY_STRING_LENGTH];
	// ACPI 4.0 (_BIX); a kernel from before these fields copies less, and
	// they stay zero
	uint16	revision;
	uint32	cycles;
	uint32	accuracy;
	uint32	max_sampling_time;
	uint32	min_sampling_time;
	uint32	max_average_interval;
	uint32	min_average_interval;
	uint32	swapping_capability;
	// room in case a later kernel's structure grows
	uint32	reserved[16];
};


// ---- readings --------------------------------------------------------------

struct BatteryReading {
	float	percent;		// 0..100
	int32	state;			// ACPI _BST bits, OR-ed over all batteries
	double	capacity;		// remaining, summed over all batteries
	double	full;			// last full charge, summed
	double	rate;			// summed current rate, -1 if any is unknown
	double	voltage;		// mV of the first battery, -1 if unknown
	int32	count;			// batteries found
	bool	viaIoctl;		// false: parsed from the text report
};

struct BatteryDetails {
	bool	valid;
	bool	extended;		// _BIX: cycles and the rest are meaningful
	uint32	powerUnit;		// 0 mWh/mW, 1 mAh/mA
	double	design;			// summed over all batteries
	double	lastFull;		// summed
	uint32	technology;		// 0 primary, 1 rechargeable
	double	designVoltage;	// mV, first battery
	bool	hasCycles;
	uint32	cycles;			// first battery
	char	model[BATTERY_STRING_LENGTH + 1];
	char	serial[BATTERY_STRING_LENGTH + 1];
	char	type[BATTERY_STRING_LENGTH + 1];
	char	oem[BATTERY_STRING_LENGTH + 1];
};


static bool
Known(uint32 value)
{
	return value != ACPI_UNKNOWN && value != 0x7fffffff;
}


// Return the integer after "key" in buf, or -1.
static double
FindValue(const char* buf, const char* key)
{
	const char* p = strstr(buf, key);
	if (p == NULL)
		return -1;
	return strtod(p + strlen(key), NULL);
}


static void
FindString(const char* buf, const char* key, char* out, size_t size)
{
	out[0] = '\0';
	const char* p = strstr(buf, key);
	if (p == NULL)
		return;
	p += strlen(key);
	size_t n = 0;
	while (p[n] != '\0' && p[n] != ',' && p[n] != '\n' && n + 1 < size)
		n++;
	memcpy(out, p, n);
	out[n] = '\0';
}


static void
CopyString(char* out, const char* in)
{
	// The firmware's strings need not be terminated, and some are padded.
	size_t n = 0;
	while (n < BATTERY_STRING_LENGTH && in[n] != '\0')
		n++;
	memcpy(out, in, n);
	out[n] = '\0';
	while (n > 0 && (out[n - 1] == ' ' || !isprint((unsigned char)out[n - 1])))
		out[--n] = '\0';
}


// One battery through the ioctls; returns false if they are not supported.
static bool
ReadOneIoctl(int fd, acpi_status_info* status, acpi_extended_info* info,
	bool* infoValid)
{
	memset(status, 0, sizeof(*status));
	memset(info, 0, sizeof(*info));
	if (ioctl(fd, kGetBatteryInfo, status, sizeof(*status)) != 0)
		return false;
	*infoValid = ioctl(fd, kGetExtendedBatteryInfo, info, sizeof(*info)) == 0;
	return true;
}


// One battery through read(); fills the same structures.
static bool
ReadOneText(int fd, acpi_status_info* status, acpi_extended_info* info,
	bool* infoValid)
{
	char buf[1024];
	ssize_t got = read(fd, buf, sizeof(buf) - 1);
	if (got <= 0)
		return false;
	buf[got] = '\0';

	double s = FindValue(buf, "State ");
	double c = FindValue(buf, "Capacity ");
	if (s < 0 || c < 0)
		return false;
	memset(status, 0, sizeof(*status));
	memset(info, 0, sizeof(*info));
	status->state = (uint32)s;
	status->capacity = (uint32)c;
	double r = FindValue(buf, "Current Rate ");
	status->current_rate = r < 0 ? ACPI_UNKNOWN : (uint32)r;
	double v = FindValue(buf, "Voltage ");
	status->voltage = v < 0 ? ACPI_UNKNOWN : (uint32)v;

	double f = FindValue(buf, "Last Full Charge ");
	*infoValid = f > 0;
	info->last_full_charge = f < 0 ? ACPI_UNKNOWN : (uint32)f;
	double d = FindValue(buf, "Design Capacity ");
	info->design_capacity = d < 0 ? ACPI_UNKNOWN : (uint32)d;
	double u = FindValue(buf, "Power Unit ");
	info->power_unit = u < 0 ? 0 : (uint32)u;
	double t = FindValue(buf, "Technology ");
	info->technology = t < 0 ? ACPI_UNKNOWN : (uint32)t;
	double dv = FindValue(buf, "Design Voltage ");
	info->design_voltage = dv < 0 ? ACPI_UNKNOWN : (uint32)dv;
	info->revision = ACPI_REVISION_BIF;
	FindString(buf, "Model Number ", info->model_number, BATTERY_STRING_LENGTH);
	FindString(buf, "Serial Number ", info->serial_number,
		BATTERY_STRING_LENGTH);
	FindString(buf, "Type ", info->type, BATTERY_STRING_LENGTH);
	FindString(buf, "OEM Info ", info->oem_info, BATTERY_STRING_LENGTH);
	// Not in the driver's report; the test hook's files may have it.
	double cycles = FindValue(buf, "Cycle Count ");
	if (cycles >= 0) {
		info->revision = 1;
		info->cycles = (uint32)cycles;
	}
	return true;
}


// The test hook's file, or NULL.
static const char*
FakeBatteryPath(BPath* storage)
{
	const char* fake = getenv("RBATTERY_FAKE_BATTERY");
	if (fake != NULL && fake[0] != '\0')
		return fake;
	struct stat st;
	if (find_directory(B_USER_SETTINGS_DIRECTORY, storage, false) == B_OK
		&& storage->Append(FAKE_NAME) == B_OK
		&& stat(storage->Path(), &st) == 0)
		return storage->Path();
	return NULL;
}


// Read every ACPI battery and combine them. Returns false if none is present.
static bool
ReadBattery(BatteryReading* _reading, BatteryDetails* _details)
{
	BatteryReading reading;
	memset(&reading, 0, sizeof(reading));
	reading.voltage = -1;
	BatteryDetails details;
	memset(&details, 0, sizeof(details));

	bool rateKnown = true;
	BPath fakeStorage;
	const char* fake = FakeBatteryPath(&fakeStorage);
	for (int index = 0; index < (fake != NULL ? 1 : 4); index++) {
		char path[B_PATH_NAME_LENGTH];
		if (fake != NULL)
			strlcpy(path, fake, sizeof(path));
		else
			snprintf(path, sizeof(path), "/dev/power/acpi_battery/%d", index);

		int fd = open(path, O_RDONLY | O_NONBLOCK);
		if (fd < 0)
			continue;

		acpi_status_info status;
		acpi_extended_info info;
		bool infoValid = false;
		bool viaIoctl = fake == NULL
			&& ReadOneIoctl(fd, &status, &info, &infoValid);
		if (!viaIoctl) {
			lseek(fd, 0, SEEK_SET);
			if (!ReadOneText(fd, &status, &info, &infoValid)) {
				close(fd);
				continue;
			}
		}
		close(fd);

		if (!infoValid || !Known(status.capacity)
			|| !Known(info.last_full_charge) || info.last_full_charge == 0)
			continue;

		if (reading.count == 0) {
			reading.viaIoctl = viaIoctl;
			reading.voltage = Known(status.voltage)
				? (double)status.voltage : -1.0;
			details.powerUnit = info.power_unit;
			details.technology = info.technology;
			details.designVoltage = Known(info.design_voltage)
				? (double)info.design_voltage : -1.0;
			details.extended = info.revision != ACPI_REVISION_BIF;
			details.hasCycles = details.extended && Known(info.cycles)
				&& info.cycles != 0;
			details.cycles = info.cycles;
			CopyString(details.model, info.model_number);
			CopyString(details.serial, info.serial_number);
			CopyString(details.type, info.type);
			CopyString(details.oem, info.oem_info);
		}
		reading.count++;
		reading.state |= status.state;
		reading.capacity += status.capacity;
		reading.full += info.last_full_charge;
		if (Known(status.current_rate) && status.current_rate > 0)
			reading.rate += status.current_rate;
		else
			rateKnown = false;
		if (Known(info.design_capacity))
			details.design += info.design_capacity;
		details.lastFull += info.last_full_charge;
		details.valid = true;
	}

	if (reading.count == 0)
		return false;

	if (!rateKnown)
		reading.rate = -1;
	reading.percent = 100.0f * reading.capacity / reading.full;
	if (reading.percent > 100.0f)
		reading.percent = 100.0f;

	*_reading = reading;
	if (_details != NULL)
		*_details = details;
	return true;
}


// ---- settings ----------------------------------------------------------------

static status_t
SettingsPath(BPath* path)
{
	status_t status = find_directory(B_USER_SETTINGS_DIRECTORY, path, true);
	if (status == B_OK)
		status = path->Append(SETTINGS_NAME);
	return status;
}


static time_t
SettingsModified()
{
	BPath path;
	struct stat st;
	if (SettingsPath(&path) != B_OK || stat(path.Path(), &st) != 0)
		return 0;
	return st.st_mtime;
}


static int32
ClampPercent(int32 value)
{
	if (value < 0)
		return 0;
	if (value > 90)
		return 90;
	return value;
}


static void
LoadSettings(AlertSettings* settings)
{
	*settings = AlertSettings();
	BPath path;
	if (SettingsPath(&path) != B_OK)
		return;
	BFile file(path.Path(), B_READ_ONLY);
	BMessage archive;
	if (file.InitCheck() != B_OK || archive.Unflatten(&file) != B_OK)
		return;
	int32 value;
	bool flag;
	if (archive.FindInt32("warning", &value) == B_OK)
		settings->warning = ClampPercent(value);
	if (archive.FindInt32("critical", &value) == B_OK)
		settings->critical = ClampPercent(value);
	if (archive.FindBool("notify_full", &flag) == B_OK)
		settings->notifyFull = flag;
}


static status_t
SaveSettings(const AlertSettings& settings)
{
	BPath path;
	status_t status = SettingsPath(&path);
	if (status != B_OK)
		return status;
	BMessage archive;
	archive.AddInt32("warning", settings.warning);
	archive.AddInt32("critical", settings.critical);
	archive.AddBool("notify_full", settings.notifyFull);
	BFile file(path.Path(), B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
	status = file.InitCheck();
	if (status == B_OK)
		status = archive.Flatten(&file);
	return status;
}


// ---- health history ----------------------------------------------------------

static status_t
HistoryPath(BPath* path)
{
	status_t status = find_directory(B_USER_SETTINGS_DIRECTORY, path, true);
	if (status == B_OK)
		status = path->Append(HISTORY_NAME);
	return status;
}


// Today's local date as days since 1970-01-01 (RBATTERY_TODAY=YYYY-MM-DD
// overrides it, for tests).
static long
Today()
{
	const char* forced = getenv("RBATTERY_TODAY");
	int y, m, d;
	if (forced != NULL && sscanf(forced, "%d-%d-%d", &y, &m, &d) == 3)
		return DaysFromCivil(y, m, d);
	time_t now = time(NULL);
	struct tm local;
	localtime_r(&now, &local);
	return DaysFromCivil(local.tm_year + 1900, local.tm_mon + 1,
		local.tm_mday);
}


static void
LoadHistory(HealthHistory* history)
{
	history->Clear();
	BPath path;
	if (HistoryPath(&path) != B_OK)
		return;
	FILE* file = fopen(path.Path(), "r");
	if (file == NULL)
		return;
	// Far more than kMaxSamples lines; a longer file is cut, not misread.
	const size_t kMaxSize = HealthHistory::kMaxSamples
		* HealthHistory::kLineLength;
	char* text = (char*)malloc(kMaxSize + 1);
	if (text != NULL) {
		size_t got = fread(text, 1, kMaxSize, file);
		text[got] = '\0';
		history->Parse(text);
		free(text);
	}
	fclose(file);
}


static status_t
SaveHistory(const HealthHistory& history)
{
	BPath path;
	status_t status = HistoryPath(&path);
	if (status != B_OK)
		return status;
	BString temporary(path.Path());
	temporary << ".new";
	FILE* file = fopen(temporary.String(), "w");
	if (file == NULL)
		return B_ERROR;
	history.Write(file);
	bool ok = ferror(file) == 0;
	if (fclose(file) != 0)
		ok = false;
	if (!ok || rename(temporary.String(), path.Path()) != 0) {
		unlink(temporary.String());
		return B_ERROR;
	}
	return B_OK;
}


// Today's sample from the battery's details; false if the health is unknown.
static bool
MakeSample(const BatteryDetails& details, long day, HealthSample* sample)
{
	int health = BatteryHealth(details.lastFull, details.design);
	if (health <= 0)
		return false;
	sample->day = day;
	sample->full = details.lastFull;
	sample->design = details.design;
	sample->health = health;
	sample->cycles = details.hasCycles ? (long)details.cycles : -1;
	sample->unit = details.powerUnit == 1 ? 1 : 0;
	return true;
}


// Add today's sample to the file if it has none yet. Returns false only if
// the health is unknown (so there is nothing to record today, yet).
static bool
RecordHealth(const BatteryDetails& details, long day)
{
	HealthSample sample;
	if (!MakeSample(details, day, &sample))
		return false;
	HealthHistory* history = new HealthHistory;
	LoadHistory(history);
	if (history->Record(sample))
		SaveHistory(*history);
	delete history;
	return true;
}


// ---- text ------------------------------------------------------------------

static void
FormatMinutes(int minutes, char* text, size_t size)
{
	snprintf(text, size, "%d:%02d", minutes / 60, minutes % 60);
}


static const char*
StateText(int32 state)
{
	if ((state & kBatteryCharging) != 0)
		return T(S_CHARGING);
	if ((state & kBatteryDischarging) != 0)
		return T(S_DISCHARGING);
	return T(S_ON_AC);
}


// "57%, discharging, 2:15 left" and the like. minutes: -1 still estimating,
// -2 nothing to estimate.
static void
FormatReading(const BatteryReading& reading, int minutes, char* text,
	size_t size)
{
	int whole = (int)(reading.percent + 0.5f);
	char tail[64];
	tail[0] = '\0';
	bool charging = (reading.state & kBatteryCharging) != 0;
	bool active = charging || (reading.state & kBatteryDischarging) != 0;
	if (active && minutes >= 0) {
		char hm[16];
		FormatMinutes(minutes, hm, sizeof(hm));
		snprintf(tail, sizeof(tail), charging ? T(S_TO_FULL) : T(S_LEFT), hm);
	} else if (active && minutes == -1)
		strlcpy(tail, T(S_ESTIMATING), sizeof(tail));

	if (tail[0] != '\0')
		snprintf(text, size, "%d%%, %s, %s", whole, StateText(reading.state),
			tail);
	else
		snprintf(text, size, "%d%%, %s", whole, StateText(reading.state));
}


static const char*
UnitText(const BatteryDetails& details, bool rate)
{
	if (details.powerUnit == 1)
		return rate ? "mA" : "mAh";
	return rate ? "mW" : "mWh";
}


static void
FormatAmount(double value, const BatteryDetails& details, bool rate,
	char* text, size_t size)
{
	if (details.powerUnit == 1 || value < 1000.0)
		snprintf(text, size, "%.0f %s", value, UnitText(details, rate));
	else
		snprintf(text, size, "%.1f %s", value / 1000.0, rate ? "W" : "Wh");
}


// "Lion" and friends, as ACPI firmware spells them.
static const char*
ChemistryText(const char* type)
{
	if (strcasecmp(type, "lion") == 0 || strcasecmp(type, "li-ion") == 0
		|| strcasecmp(type, "liion") == 0)
		return "Li-ion";
	if (strcasecmp(type, "lip") == 0 || strcasecmp(type, "lipo") == 0
		|| strcasecmp(type, "lipoly") == 0)
		return "Li-polymer";
	if (strcasecmp(type, "nimh") == 0)
		return "NiMH";
	return type;
}


static void
AppendLine(BString& text, const char* line)
{
	if (text.Length() > 0)
		text << "\n";
	text << line;
}


static BString
DetailsText(const BatteryReading& reading, const BatteryDetails& details,
	int minutes, double smoothedRate)
{
	BString text;
	char line[256];
	char a[32];
	char b[32];

	FormatAmount(reading.capacity, details, false, a, sizeof(a));
	FormatAmount(reading.full, details, false, b, sizeof(b));
	snprintf(line, sizeof(line), T(S_D_CHARGE),
		(int)(reading.percent + 0.5f), a, b);
	AppendLine(text, line);

	snprintf(line, sizeof(line), T(S_D_STATE), StateText(reading.state));
	AppendLine(text, line);

	bool charging = (reading.state & kBatteryCharging) != 0;
	if ((reading.state & (kBatteryCharging | kBatteryDischarging)) != 0) {
		char hm[32];
		if (minutes >= 0)
			FormatMinutes(minutes, hm, sizeof(hm));
		else
			strlcpy(hm, T(S_ESTIMATING), sizeof(hm));
		snprintf(line, sizeof(line),
			charging ? T(S_D_TIME_FULL) : T(S_D_TIME_LEFT), hm);
		AppendLine(text, line);
		if (smoothedRate > 0) {
			FormatAmount(smoothedRate, details, true, a, sizeof(a));
			snprintf(line, sizeof(line), T(S_D_RATE), a);
			AppendLine(text, line);
		}
	}

	int health = BatteryHealth(details.lastFull, details.design);
	if (health >= 0) {
		FormatAmount(details.lastFull, details, false, a, sizeof(a));
		FormatAmount(details.design, details, false, b, sizeof(b));
		snprintf(line, sizeof(line), T(S_D_HEALTH), health, a, b);
		AppendLine(text, line);
	}

	if (details.hasCycles)
		snprintf(line, sizeof(line), T(S_D_CYCLES), (unsigned)details.cycles);
	else
		strlcpy(line, T(S_D_CYCLES_NA), sizeof(line));
	AppendLine(text, line);

	if (reading.voltage > 0) {
		if (details.designVoltage > 0)
			snprintf(line, sizeof(line), T(S_D_VOLTAGE_DESIGN),
				reading.voltage / 1000.0, details.designVoltage / 1000.0);
		else
			snprintf(line, sizeof(line), T(S_D_VOLTAGE),
				reading.voltage / 1000.0);
		AppendLine(text, line);
	}

	if (details.type[0] != '\0') {
		snprintf(line, sizeof(line), T(S_D_CHEMISTRY),
			ChemistryText(details.type));
		AppendLine(text, line);
	}
	if (details.oem[0] != '\0') {
		snprintf(line, sizeof(line), T(S_D_MAKER), details.oem);
		AppendLine(text, line);
	}
	if (details.model[0] != '\0') {
		snprintf(line, sizeof(line), T(S_D_MODEL), details.model);
		AppendLine(text, line);
	}
	if (details.serial[0] != '\0') {
		snprintf(line, sizeof(line), T(S_D_SERIAL), details.serial);
		AppendLine(text, line);
	}
	if (reading.count > 1) {
		snprintf(line, sizeof(line), T(S_D_BATTERIES), (int)reading.count);
		AppendLine(text, line);
	}
	return text;
}


// ---- notifications -----------------------------------------------------------

static status_t
SendNotification(int event, const BatteryReading& reading, int minutes,
	bigtime_t timeout)
{
	notification_type type = B_INFORMATION_NOTIFICATION;
	const char* title;
	const char* id = "rbattery-low";
	char content[256];
	int whole = (int)(reading.percent + 0.5f);

	switch (event) {
		case LowBatteryAlerter::kEventWarning:
			type = B_IMPORTANT_NOTIFICATION;
			title = T(S_N_LOW_TITLE);
			if (minutes >= 0) {
				char hm[16];
				FormatMinutes(minutes, hm, sizeof(hm));
				snprintf(content, sizeof(content), T(S_N_LOW_TEXT_TIME), whole,
					hm);
			} else
				snprintf(content, sizeof(content), T(S_N_LOW_TEXT), whole);
			break;
		case LowBatteryAlerter::kEventCritical:
			type = B_ERROR_NOTIFICATION;
			title = T(S_N_CRITICAL_TITLE);
			snprintf(content, sizeof(content), T(S_N_CRITICAL_TEXT), whole);
			break;
		case LowBatteryAlerter::kEventCharged:
			title = T(S_N_CHARGED_TITLE);
			id = "rbattery-charged";
			snprintf(content, sizeof(content), T(S_N_CHARGED_TEXT), whole);
			break;
		default:
			return B_BAD_VALUE;
	}

	BNotification notification(type);
	notification.SetGroup("R Battery");
	notification.SetMessageID(id);
	notification.SetTitle(title);
	notification.SetContent(content);
	return notification.Send(timeout);
}


static const char*
EventName(int event)
{
	switch (event) {
		case LowBatteryAlerter::kEventWarning:
			return "warning";
		case LowBatteryAlerter::kEventCritical:
			return "critical";
		case LowBatteryAlerter::kEventCharged:
			return "charged";
	}
	return "-";
}


static double
Now()
{
	return system_time() / 1000000.0;
}


// ---- the tray view -------------------------------------------------------------

class BatteryView : public BView {
public:
						BatteryView(BRect frame);
						BatteryView(BMessage* archive);
	virtual				~BatteryView();

	static BArchivable*	Instantiate(BMessage* archive);
	virtual status_t	Archive(BMessage* archive, bool deep = true) const;

	virtual void		AttachedToWindow();
	virtual void		DetachedFromWindow();
	virtual void		Draw(BRect updateRect);
	virtual void		MessageReceived(BMessage* message);
	virtual void		MouseDown(BPoint where);
	virtual void		GetPreferredSize(float* width, float* height);

private:
	void				Init();
	void				Refresh();
	void				ReloadSettingsIfChanged();
	void				ApplySettings();
	void				ShowMenu(BPoint where);
	void				ShowDetails();
	void				ShowHealth();
	void				DrawBattery(BRect bounds);

	bool				fValid;
	BatteryReading		fReading;
	BatteryDetails		fDetails;
	int					fMinutes;
	BMessageRunner*		fRunner;
	RateEstimator		fEstimator;
	LowBatteryAlerter	fAlerter;
	AlertSettings		fSettings;
	time_t				fSettingsTime;
	long				fRecordedDay;
};


BatteryView::BatteryView(BRect frame)
	:
	BView(frame, REPLICANT_NAME, B_FOLLOW_NONE, B_WILL_DRAW | B_FRAME_EVENTS)
{
	Init();
}


BatteryView::BatteryView(BMessage* archive)
	:
	BView(archive)
{
	Init();
}


void
BatteryView::Init()
{
	fValid = false;
	fRunner = NULL;
	fMinutes = -2;
	fSettingsTime = 0;
	fRecordedDay = -1;
	memset(&fReading, 0, sizeof(fReading));
	memset(&fDetails, 0, sizeof(fDetails));
	SetViewColor(B_TRANSPARENT_COLOR);
}


BatteryView::~BatteryView()
{
	delete fRunner;
}


BArchivable*
BatteryView::Instantiate(BMessage* archive)
{
	if (!validate_instantiation(archive, REPLICANT_NAME))
		return NULL;
	return new BatteryView(archive);
}


status_t
BatteryView::Archive(BMessage* archive, bool deep) const
{
	status_t status = BView::Archive(archive, deep);
	if (status == B_OK)
		status = archive->AddString("add_on", APP_SIGNATURE);
	if (status == B_OK)
		status = archive->AddString("class", REPLICANT_NAME);
	return status;
}


void
BatteryView::AttachedToWindow()
{
	BView::AttachedToWindow();

	if (Parent() != NULL)
		SetLowColor(Parent()->ViewColor());
	else
		SetLowColor(ui_color(B_MENU_BACKGROUND_COLOR));

	fSettingsTime = SettingsModified();
	LoadSettings(&fSettings);
	Refresh();

	BMessage tick(kMsgTick);
	fRunner = new BMessageRunner(BMessenger(this), &tick, kInterval);
}


void
BatteryView::DetachedFromWindow()
{
	delete fRunner;
	fRunner = NULL;
}


void
BatteryView::MessageReceived(BMessage* message)
{
	int32 value;
	switch (message->what) {
		case kMsgTick:
			ReloadSettingsIfChanged();
			Refresh();
			return;
		case kMsgSetWarning:
			if (message->FindInt32("value", &value) == B_OK) {
				fSettings.warning = value;
				ApplySettings();
			}
			return;
		case kMsgSetCritical:
			if (message->FindInt32("value", &value) == B_OK) {
				fSettings.critical = value;
				ApplySettings();
			}
			return;
		case kMsgToggleFull:
			fSettings.notifyFull = !fSettings.notifyFull;
			ApplySettings();
			return;
		case kMsgShowDetails:
			ShowDetails();
			return;
		case kMsgShowHealth:
			ShowHealth();
			return;
	}
	BView::MessageReceived(message);
}


void
BatteryView::ApplySettings()
{
	SaveSettings(fSettings);
	fSettingsTime = SettingsModified();
}


void
BatteryView::ReloadSettingsIfChanged()
{
	time_t modified = SettingsModified();
	if (modified == fSettingsTime)
		return;
	fSettingsTime = modified;
	LoadSettings(&fSettings);
}


void
BatteryView::Refresh()
{
	BatteryReading now;
	BatteryDetails details;
	bool valid = ReadBattery(&now, &details);

	char tip[192];
	int minutes = -2;
	if (valid) {
		fEstimator.Add(Now(), now.state, now.capacity, now.full, now.rate);
		if (fEstimator.Mode() != RateEstimator::kModeIdle)
			minutes = fEstimator.Minutes(now.capacity, now.full);

		int event = fAlerter.Update(fSettings, now.percent, now.state);
		if (event != LowBatteryAlerter::kEventNone)
			SendNotification(event, now, minutes, -1);

		// One health sample a day; the file is only touched when the day
		// changes.
		long today = Today();
		if (today != fRecordedDay && RecordHealth(details, today))
			fRecordedDay = today;

		FormatReading(now, minutes, tip, sizeof(tip));
		int health = BatteryHealth(details.lastFull, details.design);
		if (health >= 0) {
			size_t length = strlen(tip);
			snprintf(tip + length, sizeof(tip) - length, "\n");
			length = strlen(tip);
			snprintf(tip + length, sizeof(tip) - length, T(S_HEALTH_TIP),
				health);
		}
	} else
		strlcpy(tip, T(S_NO_BATTERY), sizeof(tip));
	SetToolTip(tip);

	bool redraw = valid != fValid
		|| (int)(now.percent + 0.5f) != (int)(fReading.percent + 0.5f)
		|| now.state != fReading.state;
	fValid = valid;
	if (valid) {
		fReading = now;
		fDetails = details;
	}
	fMinutes = minutes;
	if (redraw)
		Invalidate();
}


void
BatteryView::MouseDown(BPoint where)
{
	ShowMenu(where);
}


static BMenu*
ThresholdMenu(const char* label, uint32 what, const int32* choices,
	int32 count, int32 current, BHandler* target)
{
	BMenu* menu = new BMenu(label);
	menu->SetRadioMode(true);
	for (int32 i = 0; i < count; i++) {
		BMessage* message = new BMessage(what);
		message->AddInt32("value", choices[i]);
		char text[32];
		if (choices[i] == 0)
			strlcpy(text, T(S_OFF), sizeof(text));
		else
			snprintf(text, sizeof(text), "%d%%", (int)choices[i]);
		BMenuItem* item = new BMenuItem(text, message);
		item->SetMarked(choices[i] == current);
		menu->AddItem(item);
	}
	menu->SetTargetForItems(target);
	return menu;
}


void
BatteryView::ShowMenu(BPoint where)
{
	BPopUpMenu* menu = new BPopUpMenu("rbattery", false, false);
	menu->SetAsyncAutoDestruct(true);

	char header[192];
	if (fValid)
		FormatReading(fReading, fMinutes, header, sizeof(header));
	else
		strlcpy(header, T(S_NO_BATTERY), sizeof(header));
	BMenuItem* item = new BMenuItem(header, NULL);
	item->SetEnabled(false);
	menu->AddItem(item);
	menu->AddSeparatorItem();

	item = new BMenuItem(T(S_MENU_DETAILS), new BMessage(kMsgShowDetails));
	item->SetEnabled(fValid);
	menu->AddItem(item);
	menu->AddItem(new BMenuItem(T(S_MENU_HEALTH), new BMessage(kMsgShowHealth)));
	menu->AddSeparatorItem();

	menu->AddItem(ThresholdMenu(T(S_MENU_WARNING), kMsgSetWarning,
		kWarningChoices, sizeof(kWarningChoices) / sizeof(kWarningChoices[0]),
		fSettings.warning, this));
	menu->AddItem(ThresholdMenu(T(S_MENU_CRITICAL), kMsgSetCritical,
		kCriticalChoices,
		sizeof(kCriticalChoices) / sizeof(kCriticalChoices[0]),
		fSettings.critical, this));
	item = new BMenuItem(T(S_MENU_FULL), new BMessage(kMsgToggleFull));
	item->SetMarked(fSettings.notifyFull);
	menu->AddItem(item);

	menu->SetTargetForItems(this);
	ConvertToScreen(&where);
	BRect clickToOpen(where, where);
	clickToOpen.InsetBy(-4, -4);
	menu->Go(where, true, true, clickToOpen, true);
}


void
BatteryView::ShowDetails()
{
	if (!fValid)
		return;
	BString text = DetailsText(fReading, fDetails, fMinutes,
		fEstimator.Ready() ? fEstimator.Rate() : -1);
	BAlert* alert = new BAlert(T(S_DETAILS_TITLE), text.String(), T(S_OK),
		NULL, NULL, B_WIDTH_AS_USUAL, B_INFO_ALERT);
	alert->SetShortcut(0, B_ESCAPE);
	alert->Go(NULL);
}


// The window runs as its own team (rbattery --health), not inside Deskbar.
void
BatteryView::ShowHealth()
{
	const char* args[] = { "--health" };
	status_t status = be_roster->Launch(APP_SIGNATURE, 1, args);
	if (status != B_OK && status != B_ALREADY_RUNNING)
		fprintf(stderr, "rbattery: cannot open the health window: %s\n",
			strerror(status));
}


void
BatteryView::GetPreferredSize(float* width, float* height)
{
	if (width != NULL)
		*width = 20.0f;
	if (height != NULL)
		*height = 15.0f;
}


// A small horizontal battery: dark outline, a nub on the right, filled from
// the left with the charge. The fill is green, turning amber and then red as
// the charge runs low. A lightning bolt is drawn over it while charging.
void
BatteryView::DrawBattery(BRect bounds)
{
	const rgb_color black = make_color(40, 40, 40);
	const rgb_color white = make_color(245, 245, 245);

	float midY = floorf(bounds.Height() / 2.0f);
	BRect body(1.0f, midY - 4.0f, 16.0f, midY + 4.0f);
	BRect nub(body.right + 1.0f, midY - 2.0f, body.right + 2.0f, midY + 2.0f);

	SetDrawingMode(B_OP_OVER);
	SetPenSize(1.0f);

	SetHighColor(white);
	FillRect(body);

	bool charging = fValid && (fReading.state & kBatteryCharging) != 0;

	if (fValid) {
		float red = fSettings.warning > 0 ? fSettings.warning : 15.0f;
		rgb_color fill = make_color(60, 170, 60);
		if (fReading.percent <= red
			|| (fReading.state & kBatteryCritical) != 0)
			fill = make_color(220, 40, 40);
		else if (fReading.percent < 30.0f)
			fill = make_color(230, 160, 30);

		BRect inside = body.InsetByCopy(2.0f, 2.0f);
		float w = (inside.Width() + 1.0f) * fReading.percent / 100.0f;
		if (w < 1.0f)
			w = 1.0f;
		SetHighColor(fill);
		FillRect(BRect(inside.left, inside.top, inside.left + w - 1.0f,
			inside.bottom));
	}

	SetHighColor(black);
	StrokeRect(body);
	FillRect(nub);

	if (charging) {
		float cx = (body.left + body.right) / 2.0f;
		BPoint bolt[6] = {
			BPoint(cx + 1.5f, midY - 5.0f),
			BPoint(cx - 3.0f, midY + 1.0f),
			BPoint(cx, midY + 1.0f),
			BPoint(cx - 1.5f, midY + 5.0f),
			BPoint(cx + 3.0f, midY - 1.0f),
			BPoint(cx, midY - 1.0f)
		};
		SetHighColor(make_color(255, 220, 0));
		FillPolygon(bolt, 6);
		SetHighColor(black);
		StrokePolygon(bolt, 6);
	}
}


void
BatteryView::Draw(BRect updateRect)
{
	FillRect(updateRect, B_SOLID_LOW);
	DrawBattery(Bounds());
}


// ---- the Deskbar add-on entry point --------------------------------------
// Deskbar calls this to (re-)create the replicant, including after a reboot.

extern "C" _EXPORT BView* instantiate_deskbar_item(float maxWidth,
	float maxHeight);

extern "C" _EXPORT BView*
instantiate_deskbar_item(float maxWidth, float maxHeight)
{
	(void)maxWidth;
	(void)maxHeight;
	return new BatteryView(BRect(0, 0, 19, 14));
}


// ---- the battery health window ---------------------------------------------
// Runs in its own team (rbattery --health): the current health on top, the
// recorded history as a graph below.

static const uint32 kMsgHealthTick = 'htck';
static const bigtime_t kHealthInterval = 60000000;	// re-read every minute


class HealthView : public BView {
public:
						HealthView(BRect frame);
	virtual				~HealthView();

	virtual void		AttachedToWindow();
	virtual void		Draw(BRect updateRect);
	virtual void		FrameResized(float width, float height);
	virtual void		MessageReceived(BMessage* message);

	void				Reload();

private:
	float				DrawHeader(float y);
	void				DrawGraph(BRect frame);
	void				DrawEmpty(BRect frame, const char* text);
	void				SetSmallColor(float tint);

	bool				fValid;
	BatteryReading		fReading;
	BatteryDetails		fDetails;
	HealthHistory*		fHistory;
	BMessageRunner*		fRunner;
};


HealthView::HealthView(BRect frame)
	:
	BView(frame, "health", B_FOLLOW_ALL,
		B_WILL_DRAW | B_FRAME_EVENTS | B_FULL_UPDATE_ON_RESIZE),
	fValid(false),
	fHistory(new HealthHistory),
	fRunner(NULL)
{
	memset(&fReading, 0, sizeof(fReading));
	memset(&fDetails, 0, sizeof(fDetails));
	SetViewColor(ui_color(B_PANEL_BACKGROUND_COLOR));
	SetLowColor(ViewColor());
}


HealthView::~HealthView()
{
	delete fRunner;
	delete fHistory;
}


void
HealthView::AttachedToWindow()
{
	BView::AttachedToWindow();
	Reload();
	BMessage tick(kMsgHealthTick);
	fRunner = new BMessageRunner(BMessenger(this), &tick, kHealthInterval);
}


void
HealthView::MessageReceived(BMessage* message)
{
	if (message->what == kMsgHealthTick) {
		Reload();
		return;
	}
	BView::MessageReceived(message);
}


// Read the battery, record today's sample if there is none yet, and read the
// history back.
void
HealthView::Reload()
{
	fValid = ReadBattery(&fReading, &fDetails);
	if (fValid)
		RecordHealth(fDetails, Today());
	LoadHistory(fHistory);
	Invalidate();
}


void
HealthView::FrameResized(float width, float height)
{
	BView::FrameResized(width, height);
	Invalidate();
}


void
HealthView::SetSmallColor(float tint)
{
	SetHighColor(tint_color(ui_color(B_PANEL_TEXT_COLOR), tint));
}


static void
DayLabel(long day, char* text, size_t size)
{
	FormatDay(day, text, size);
}


// The figures on top; returns the y below them.
float
HealthView::DrawHeader(float y)
{
	const float left = 14.0f;
	font_height plainHeight;
	be_plain_font->GetHeight(&plainHeight);
	float lineHeight = ceilf(plainHeight.ascent + plainHeight.descent
		+ plainHeight.leading) + 2.0f;

	BFont big(be_bold_font);
	big.SetSize(be_bold_font->Size() * 1.8f);
	font_height bigHeight;
	big.GetHeight(&bigHeight);

	char line[256];
	int health = fValid ? BatteryHealth(fDetails.lastFull, fDetails.design)
		: -1;

	// The headline: the health, or why there is none.
	SetFont(&big);
	SetHighColor(ui_color(B_PANEL_TEXT_COLOR));
	y += ceilf(bigHeight.ascent);
	if (health > 0)
		snprintf(line, sizeof(line), T(S_H_CURRENT), health);
	else if (!fValid)
		strlcpy(line, T(S_NO_BATTERY), sizeof(line));
	else
		strlcpy(line, T(S_H_TITLE), sizeof(line));
	DrawString(line, BPoint(left, y));
	y += ceilf(bigHeight.descent) + 6.0f;

	SetFont(be_plain_font);
	if (health > 0) {
		char a[32], b[32];
		FormatAmount(fDetails.lastFull, fDetails, false, a, sizeof(a));
		FormatAmount(fDetails.design, fDetails, false, b, sizeof(b));
		snprintf(line, sizeof(line), T(S_H_CAPACITY), a, b);
		y += lineHeight;
		DrawString(line, BPoint(left, y));
	} else if (fValid) {
		y += lineHeight;
		DrawString(T(S_H_NOT_REPORTED), BPoint(left, y));
	}
	if (fValid) {
		if (fDetails.hasCycles)
			snprintf(line, sizeof(line), T(S_D_CYCLES),
				(unsigned)fDetails.cycles);
		else
			strlcpy(line, T(S_D_CYCLES_NA), sizeof(line));
		y += lineHeight;
		DrawString(line, BPoint(left, y));
	}

	// The change since the first sample.
	if (fHistory->Count() >= 2) {
		const HealthSample& first = fHistory->At(0);
		const HealthSample* last = fHistory->Last();
		char date[16];
		DayLabel(first.day, date, sizeof(date));
		snprintf(line, sizeof(line), T(S_H_CHANGE),
			last->health - first.health, date);
		y += lineHeight;
		SetSmallColor(B_DARKEN_1_TINT);
		DrawString(line, BPoint(left, y));
		SetHighColor(ui_color(B_PANEL_TEXT_COLOR));
	}
	return y + 12.0f;
}


void
HealthView::DrawEmpty(BRect frame, const char* text)
{
	SetHighColor(tint_color(ViewColor(), B_DARKEN_1_TINT));
	StrokeRect(frame);
	SetSmallColor(B_LIGHTEN_1_TINT);
	float width = StringWidth(text);
	font_height height;
	GetFontHeight(&height);
	float x = frame.left + (frame.Width() - width) / 2.0f;
	if (x < frame.left + 6.0f)
		x = frame.left + 6.0f;
	DrawString(text, BPoint(x, frame.top + frame.Height() / 2.0f
		+ height.ascent / 2.0f));
}


// Health in percent over the recorded days.
void
HealthView::DrawGraph(BRect frame)
{
	int count = fHistory->Count();
	if (count == 0) {
		DrawEmpty(frame, T(S_H_EMPTY));
		return;
	}

	font_height fontHeight;
	GetFontHeight(&fontHeight);
	float textHeight = ceilf(fontHeight.ascent + fontHeight.descent);

	// Leave room for the percent labels on the left and the dates below.
	float labelWidth = StringWidth("100%") + 8.0f;
	BRect plot(frame.left + labelWidth, frame.top + textHeight / 2.0f,
		frame.right - 8.0f, frame.bottom - textHeight - 8.0f);
	if (plot.Width() < 40.0f || plot.Height() < 30.0f)
		return;

	// The vertical range: from a little below the lowest sample (in steps of
	// ten) to at least 100%.
	int low = 1000, high = 0;
	for (int k = 0; k < count; k++) {
		int h = fHistory->At(k).health;
		if (h < low)
			low = h;
		if (h > high)
			high = h;
	}
	int bottom = ((low - 5) / 10) * 10;
	if (bottom < 0)
		bottom = 0;
	int top = ((high + 9) / 10) * 10;
	if (top < 100)
		top = 100;
	if (top - bottom < 20)
		bottom = top - 20;
	int step = top - bottom <= 50 ? 10 : (top - bottom <= 100 ? 20 : 50);

	long firstDay = fHistory->At(0).day;
	long lastDay = fHistory->Last()->day;
	long span = lastDay - firstDay;

	rgb_color document = ui_color(B_DOCUMENT_BACKGROUND_COLOR);
	SetHighColor(document);
	FillRect(plot);

	// Grid and percent labels.
	rgb_color grid = tint_color(document, B_DARKEN_1_TINT);
	for (int p = bottom; p <= top; p += step) {
		float y = plot.bottom - (p - bottom) * plot.Height() / (top - bottom);
		SetHighColor(p == 100 ? tint_color(document, B_DARKEN_3_TINT) : grid);
		StrokeLine(BPoint(plot.left, y), BPoint(plot.right, y));
		char label[16];
		snprintf(label, sizeof(label), "%d%%", p);
		SetSmallColor(B_NO_TINT);
		DrawString(label, BPoint(plot.left - 6.0f - StringWidth(label),
			y + fontHeight.ascent / 2.0f - 1.0f));
	}
	SetHighColor(tint_color(document, B_DARKEN_2_TINT));
	StrokeRect(plot);

	// The samples: a line through them and a dot on each (dots only while
	// they do not crowd each other).
	BRect inner = plot.InsetByCopy(6.0f, 0.0f);
	rgb_color lineColor = make_color(40, 120, 210);
	SetHighColor(lineColor);
	SetPenSize(2.0f);
	BPoint previous;
	bool dots = span == 0 || inner.Width() / count >= 6.0f;
	for (int i = 0; i < count; i++) {
		const HealthSample& sample = fHistory->At(i);
		float x = span > 0
			? inner.left + (sample.day - firstDay) * inner.Width() / span
			: inner.left + inner.Width() / 2.0f;
		float y = plot.bottom
			- (sample.health - bottom) * plot.Height() / (top - bottom);
		if (y < plot.top)
			y = plot.top;
		BPoint point(x, y);
		if (i > 0)
			StrokeLine(previous, point);
		previous = point;
	}
	SetPenSize(1.0f);
	if (dots) {
		for (int j = 0; j < count; j++) {
			const HealthSample& sample = fHistory->At(j);
			float x = span > 0
				? inner.left + (sample.day - firstDay) * inner.Width() / span
				: inner.left + inner.Width() / 2.0f;
			float y = plot.bottom
				- (sample.health - bottom) * plot.Height() / (top - bottom);
			if (y < plot.top)
				y = plot.top;
			FillEllipse(BPoint(x, y), 2.5f, 2.5f);
		}
	}

	// The first and the last date under the graph.
	char first[16], last[16];
	DayLabel(firstDay, first, sizeof(first));
	DayLabel(lastDay, last, sizeof(last));
	float dateY = plot.bottom + 4.0f + fontHeight.ascent;
	SetSmallColor(B_NO_TINT);
	if (span > 0) {
		DrawString(first, BPoint(plot.left, dateY));
		DrawString(last, BPoint(plot.right - StringWidth(last), dateY));
	} else
		DrawString(first, BPoint(plot.left + (plot.Width()
			- StringWidth(first)) / 2.0f, dateY));
}


void
HealthView::Draw(BRect updateRect)
{
	(void)updateRect;
	BRect bounds = Bounds();
	float y = DrawHeader(10.0f);

	SetFont(be_plain_font);
	font_height fontHeight;
	GetFontHeight(&fontHeight);
	float lineHeight = ceilf(fontHeight.ascent + fontHeight.descent
		+ fontHeight.leading) + 2.0f;

	// The footer: how much history there is.
	char footer[256];
	int count = fHistory->Count();
	if (count >= 2) {
		char first[16], last[16];
		DayLabel(fHistory->At(0).day, first, sizeof(first));
		DayLabel(fHistory->Last()->day, last, sizeof(last));
		snprintf(footer, sizeof(footer), T(S_H_SPAN), count, first, last);
	} else if (count == 1)
		strlcpy(footer, T(S_H_ONE_SAMPLE), sizeof(footer));
	else
		strlcpy(footer, T(S_H_NO_HISTORY), sizeof(footer));

	BFont small(be_plain_font);
	small.SetSize(be_plain_font->Size() * 0.9f);
	SetFont(&small);
	font_height smallHeight;
	small.GetHeight(&smallHeight);
	float footerY = bounds.bottom - 10.0f - ceilf(smallHeight.descent);

	BRect graph(14.0f, y, bounds.right - 14.0f,
		footerY - ceilf(smallHeight.ascent) - lineHeight / 2.0f);
	DrawGraph(graph);

	SetFont(&small);
	SetSmallColor(B_LIGHTEN_1_TINT);
	DrawString(footer, BPoint(14.0f, footerY));
}


class HealthWindow : public BWindow {
public:
	HealthWindow()
		:
		BWindow(BRect(0, 0, 499, 379), T(S_H_TITLE), B_TITLED_WINDOW,
			B_ASYNCHRONOUS_CONTROLS)
	{
		SetSizeLimits(340, 2000, 280, 2000);
		fView = new HealthView(Bounds());
		AddChild(fView);
		CenterOnScreen();
	}

	virtual bool QuitRequested()
	{
		be_app->PostMessage(B_QUIT_REQUESTED);
		return true;
	}

	void Reload()
	{
		if (LockLooper()) {
			fView->Reload();
			UnlockLooper();
		}
	}

private:
	HealthView*	fView;
};


// ---- the tray item -----------------------------------------------------------

static void
UpdateTray(bool remove)
{
	BDeskbar deskbar;

	if (deskbar.HasItem(REPLICANT_NAME))
		deskbar.RemoveItem(REPLICANT_NAME);

	if (!remove) {
		app_info info;
		if (be_app->GetAppInfo(&info) == B_OK) {
			int32 id;
			if (deskbar.AddItem(&info.ref, &id) != B_OK)
				fprintf(stderr, "could not add the tray item\n");
		}
	}
}


// rbattery --health. The application is single-launch: running rbattery
// again while the window is open lands here as B_ARGV_RECEIVED (or
// B_SILENT_RELAUNCH without arguments), so those still do their job.
class HealthApp : public BApplication {
public:
	HealthApp()
		:
		BApplication(APP_SIGNATURE),
		fWindow(NULL)
	{
	}

	virtual void ReadyToRun()
	{
		fWindow = new HealthWindow;
		fWindow->Show();
	}

	virtual void ArgvReceived(int32 argc, char** argv)
	{
		if (fWindow == NULL)
			return;		// our own arguments, before ReadyToRun
		if (argc > 1 && strcmp(argv[1], "--remove") == 0)
			UpdateTray(true);
		else
			Activate();
	}

	virtual void MessageReceived(BMessage* message)
	{
		if (message->what == B_SILENT_RELAUNCH) {
			UpdateTray(false);
			return;
		}
		BApplication::MessageReceived(message);
	}

private:
	void Activate()
	{
		if (fWindow->Lock()) {
			fWindow->Activate();
			fWindow->Unlock();
		}
		fWindow->Reload();
	}

	HealthWindow*	fWindow;
};


// ---- the application: add the replicant, then get out of the way ----------

class App : public BApplication {
public:
	App()
		:
		BApplication(APP_SIGNATURE),
		fRemove(false)
	{
	}

	void SetRemove(bool remove) { fRemove = remove; }

	virtual void ReadyToRun()
	{
		UpdateTray(fRemove);
		Quit();
	}

private:
	bool fRemove;
};


// ---- command line ------------------------------------------------------------

static void
Usage()
{
	printf(
		"usage: rbattery              add the gauge to the Deskbar tray\n"
		"       rbattery --remove     take it out of the tray\n"
		"       rbattery --print      one line: charge, state, health\n"
		"       rbattery --info       everything the battery reports\n"
		"       rbattery --health     the battery health window\n"
		"       rbattery --history    the recorded health history\n"
		"       rbattery --watch [SECONDS [COUNT]]\n"
		"                             print a reading every SECONDS (5) with\n"
		"                             the smoothed rate, the time estimate and\n"
		"                             the notifications that would be sent;\n"
		"                             add --notify to really send them\n"
		"       rbattery --test-notification [warning|critical|charged]\n"
		"                             send one notification now\n"
		"       rbattery --settings   show the notification settings\n"
		"       rbattery --set warning=N critical=N full=on|off\n"
		"                             change them (N in percent, 0 = off);\n"
		"                             a running tray item picks them up\n");
}


static int
PrintLine()
{
	BatteryReading reading;
	BatteryDetails details;
	if (!ReadBattery(&reading, &details)) {
		printf("%s\n", T(S_NO_BATTERY));
		return 1;
	}
	char text[192];
	FormatReading(reading, -2, text, sizeof(text));
	int health = BatteryHealth(details.lastFull, details.design);
	if (health >= 0) {
		char h[64];
		snprintf(h, sizeof(h), T(S_HEALTH_TIP), health);
		printf("%s, %s\n", text, h);
	} else
		printf("%s\n", text);
	return 0;
}


static void
PrintRaw(int index)
{
	char path[64];
	snprintf(path, sizeof(path), "/dev/power/acpi_battery/%d", index);
	int fd = open(path, O_RDONLY | O_NONBLOCK);
	if (fd < 0)
		return;
	acpi_status_info status;
	acpi_extended_info info;
	bool infoValid = false;
	printf("\n%s (ioctl):\n", path);
	if (!ReadOneIoctl(fd, &status, &info, &infoValid)) {
		printf("  GET_BATTERY_INFO not supported\n");
		close(fd);
		return;
	}
	close(fd);
	printf("  state %#lx, current rate %lu, capacity %lu, voltage %lu\n",
		(unsigned long)status.state, (unsigned long)status.current_rate,
		(unsigned long)status.capacity, (unsigned long)status.voltage);
	if (!infoValid) {
		printf("  GET_EXTENDED_BATTERY_INFO failed\n");
		return;
	}
	char model[BATTERY_STRING_LENGTH + 1], serial[BATTERY_STRING_LENGTH + 1];
	char type[BATTERY_STRING_LENGTH + 1], oem[BATTERY_STRING_LENGTH + 1];
	CopyString(model, info.model_number);
	CopyString(serial, info.serial_number);
	CopyString(type, info.type);
	CopyString(oem, info.oem_info);
	printf("  power unit %lu (%s), design capacity %lu, last full charge %lu\n",
		(unsigned long)info.power_unit, info.power_unit == 1 ? "mAh" : "mWh",
		(unsigned long)info.design_capacity,
		(unsigned long)info.last_full_charge);
	printf("  technology %lu, design voltage %lu, warning %lu, low %lu\n",
		(unsigned long)info.technology, (unsigned long)info.design_voltage,
		(unsigned long)info.design_capacity_warning,
		(unsigned long)info.design_capacity_low);
	if (info.revision == ACPI_REVISION_BIF)
		printf("  source _BIF (no cycle count in ACPI before 4.0)\n");
	else {
		printf("  source _BIX revision %u: cycles %lu, accuracy %lu\n",
			(unsigned)info.revision, (unsigned long)info.cycles,
			(unsigned long)info.accuracy);
	}
	printf("  model \"%s\", serial \"%s\", type \"%s\", OEM \"%s\"\n", model,
		serial, type, oem);
}


static int
PrintInfo()
{
	BatteryReading reading;
	BatteryDetails details;
	if (!ReadBattery(&reading, &details)) {
		printf("%s\n", T(S_NO_BATTERY));
		return 1;
	}
	BString text = DetailsText(reading, details, -2, -1);
	printf("%s\n", text.String());
	for (int i = 0; i < 4; i++)
		PrintRaw(i);
	return 0;
}


static int
Watch(double interval, int count, bool notify)
{
	AlertSettings settings;
	LoadSettings(&settings);
	RateEstimator estimator;
	LowBatteryAlerter alerter;
	printf("settings: warning %d%%, critical %d%%, charged %s\n",
		settings.warning, settings.critical,
		settings.notifyFull ? "on" : "off");
	printf("%8s %5s %7s %9s %9s %9s %8s %6s  %s\n", "time", "state", "charge",
		"capacity", "rate", "smoothed", "estimate", "event", "tooltip");
	double start = Now();
	for (int i = 0; count <= 0 || i < count; i++) {
		if (i > 0)
			snooze((bigtime_t)(interval * 1000000.0));
		BatteryReading reading;
		if (!ReadBattery(&reading, NULL)) {
			printf("%8.0f %s\n", Now() - start, T(S_NO_BATTERY));
			fflush(stdout);
			continue;
		}
		double now = Now();
		estimator.Add(now, reading.state, reading.capacity, reading.full,
			reading.rate);
		int minutes = -2;
		if (estimator.Mode() != RateEstimator::kModeIdle)
			minutes = estimator.Minutes(reading.capacity, reading.full);
		int event = alerter.Update(settings, reading.percent, reading.state);
		if (notify && event != LowBatteryAlerter::kEventNone)
			SendNotification(event, reading, minutes, -1);

		char estimate[16];
		if (minutes >= 0)
			FormatMinutes(minutes, estimate, sizeof(estimate));
		else
			strlcpy(estimate, minutes == -1 ? "..." : "-", sizeof(estimate));
		char tip[192];
		FormatReading(reading, minutes, tip, sizeof(tip));
		printf("%8.0f %#5lx %6.1f%% %9.0f %9.0f %9.0f %8s %6s  %s\n",
			now - start, (unsigned long)reading.state, reading.percent,
			reading.capacity, reading.rate, estimator.Rate(), estimate,
			EventName(event), tip);
		fflush(stdout);
	}
	return 0;
}


// The history file as it is, after recording today's sample (if there is a
// battery whose health is known).
static int
PrintHistory()
{
	BatteryReading reading;
	BatteryDetails details;
	if (ReadBattery(&reading, &details))
		RecordHealth(details, Today());
	HealthHistory* history = new HealthHistory;
	LoadHistory(history);
	BPath path;
	HistoryPath(&path);
	printf("%s: %d samples\n", path.Path(), history->Count());
	for (int i = 0; i < history->Count(); i++) {
		char line[HealthHistory::kLineLength];
		HealthHistory::FormatLine(history->At(i), line, sizeof(line));
		printf("%s\n", line);
	}
	delete history;
	return 0;
}


static void
PrintSettings()
{
	AlertSettings settings;
	LoadSettings(&settings);
	BPath path;
	SettingsPath(&path);
	printf("warning=%d critical=%d full=%s\n", settings.warning,
		settings.critical, settings.notifyFull ? "on" : "off");
	printf("(%s)\n", path.Path());
}


static int
SetSettings(int argc, char** argv, int first)
{
	AlertSettings settings;
	LoadSettings(&settings);
	for (int i = first; i < argc; i++) {
		const char* arg = argv[i];
		if (strncmp(arg, "warning=", 8) == 0)
			settings.warning = ClampPercent(atoi(arg + 8));
		else if (strncmp(arg, "critical=", 9) == 0)
			settings.critical = ClampPercent(atoi(arg + 9));
		else if (strcmp(arg, "full=on") == 0)
			settings.notifyFull = true;
		else if (strcmp(arg, "full=off") == 0)
			settings.notifyFull = false;
		else {
			fprintf(stderr, "unknown setting: %s\n", arg);
			return 1;
		}
	}
	if (SaveSettings(settings) != B_OK) {
		fprintf(stderr, "could not write the settings\n");
		return 1;
	}
	PrintSettings();
	return 0;
}


int
main(int argc, char** argv)
{
	if (argc > 1 && strcmp(argv[1], "--remove") != 0) {
		const char* command = argv[1];
		if (strcmp(command, "--print") == 0)
			return PrintLine();
		if (strcmp(command, "--info") == 0)
			return PrintInfo();
		if (strcmp(command, "--health") == 0) {
			HealthApp app;
			app.Run();
			return 0;
		}
		if (strcmp(command, "--history") == 0)
			return PrintHistory();
		if (strcmp(command, "--settings") == 0) {
			PrintSettings();
			return 0;
		}
		if (strcmp(command, "--set") == 0)
			return SetSettings(argc, argv, 2);
		if (strcmp(command, "--watch") == 0) {
			double interval = 5;
			int count = 0;
			bool notify = false;
			int number = 0;
			for (int i = 2; i < argc; i++) {
				if (strcmp(argv[i], "--notify") == 0)
					notify = true;
				else if (number++ == 0)
					interval = atof(argv[i]);
				else
					count = atoi(argv[i]);
			}
			if (interval < 0.5)
				interval = 0.5;
			if (notify) {
				// BNotification takes its sender from the running app.
				BApplication app(APP_SIGNATURE);
				return Watch(interval, count, true);
			}
			return Watch(interval, count, false);
		}
		if (strcmp(command, "--test-notification") == 0) {
			int event = LowBatteryAlerter::kEventWarning;
			if (argc > 2 && strcmp(argv[2], "critical") == 0)
				event = LowBatteryAlerter::kEventCritical;
			else if (argc > 2 && strcmp(argv[2], "charged") == 0)
				event = LowBatteryAlerter::kEventCharged;
			BatteryReading reading;
			if (!ReadBattery(&reading, NULL)) {
				memset(&reading, 0, sizeof(reading));
				reading.percent = 50;
			}
			BApplication app(APP_SIGNATURE);
			status_t status = SendNotification(event, reading, -1, 5000000);
			printf("%s notification: %s\n", EventName(event), strerror(status));
			return status == B_OK ? 0 : 1;
		}
		Usage();
		return strcmp(command, "--help") == 0 || strcmp(command, "-h") == 0
			? 0 : 1;
	}

	App app;
	if (argc > 1)
		app.SetRemove(true);
	app.Run();
	return 0;
}
