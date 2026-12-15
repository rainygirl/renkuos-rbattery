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

#include <ctype.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "battery_logic.h"
#include "rbattery_strings.h"

#define APP_SIGNATURE	"application/x-vnd.rain-rbattery"
#define REPLICANT_NAME	"rbattery"
#define SETTINGS_NAME	"rbattery_settings"

static const uint32 kMsgTick = 'tick';
static const uint32 kMsgSetWarning = 'swrn';
static const uint32 kMsgSetCritical = 'scrt';
static const uint32 kMsgToggleFull = 'sful';
static const uint32 kMsgShowDetails = 'dtls';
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
	return true;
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
	for (int index = 0; index < 4; index++) {
		char path[64];
		snprintf(path, sizeof(path), "/dev/power/acpi_battery/%d", index);

		int fd = open(path, O_RDONLY | O_NONBLOCK);
		if (fd < 0)
			continue;

		acpi_status_info status;
		acpi_extended_info info;
		bool infoValid = false;
		bool viaIoctl = ReadOneIoctl(fd, &status, &info, &infoValid);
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
		BDeskbar deskbar;

		if (deskbar.HasItem(REPLICANT_NAME))
			deskbar.RemoveItem(REPLICANT_NAME);

		if (!fRemove) {
			app_info info;
			if (be_app->GetAppInfo(&info) == B_OK) {
				int32 id;
				if (deskbar.AddItem(&info.ref, &id) != B_OK)
					fprintf(stderr, "could not add the tray item\n");
			}
		}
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
