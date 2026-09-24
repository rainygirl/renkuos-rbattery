// rbattery - a Deskbar tray battery gauge for Haiku.
//
// It shows the battery charge in the Deskbar tray (the replicant shelf, next
// to the clock) and nowhere else: no window, and no entry in the Deskbar team
// list. The executable adds a replicant to the tray and then quits, so the
// reading lives inside Deskbar's own process. Deskbar persists its shelf, so
// the gauge reappears on its own after a reboot as long as this executable
// stays where it is.
//
// The charge comes from the ACPI battery the kernel publishes at
// /dev/power/acpi_battery/N. That device returns a short text report, e.g.
//
//     Battery Status:
//      State 2, Current Rate 1500, Capacity 16290, Voltage 8262
//
//     Battery Info:
//      Power Unit 0, Design Capacity 16800, Last Full Charge 16460, ...
//
// so this parses those lines. State is the ACPI _BST bit field: 1 means
// discharging, 2 charging, 4 critical. The read is one-shot and non-blocking,
// as in rtemperature. /dev/power/acpi_ac is not used: a read on it blocks,
// which would freeze Deskbar's window thread. "Not discharging" is taken to
// mean the machine is on AC power instead.
//
// IMPORTANT - build with the PRIMARY architecture. On an x86 hybrid Haiku,
// Deskbar is the x86_gcc2 binary and can only load add-ons of the same
// architecture, so this must be built with the gcc2 compiler (the default
// `g++`). The code is kept gcc2-compatible for that reason.
//
// Build:  make
// Use:    ./rbattery            add it to the tray
//         ./rbattery --remove   take it back out
//         ./rbattery --print    print the current reading and exit
//
// This file is both the application (main) and the Deskbar add-on that Deskbar
// loads to re-create the replicant (instantiate_deskbar_item).

#include <Application.h>
#include <Deskbar.h>
#include <MessageRunner.h>
#include <Roster.h>
#include <View.h>
#include <String.h>

#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define APP_SIGNATURE	"application/x-vnd.rain-rbattery"
#define REPLICANT_NAME	"rbattery"

static const uint32 kMsgTick = 'tick';
static const bigtime_t kInterval = 5000000;		// refresh every 5 seconds

static const int32 kStateDischarging = 1;
static const int32 kStateCharging = 2;
static const int32 kStateCritical = 4;


struct BatteryReading {
	float	percent;		// 0..100
	int32	state;			// ACPI _BST bits, OR-ed over all batteries
	int32	minutes;		// time to empty/full, -1 if unknown
};


// Return the integer after "key" in buf, or -1.
static int32
FindValue(const char* buf, const char* key)
{
	const char* p = strstr(buf, key);
	if (p == NULL)
		return -1;
	return atol(p + strlen(key));
}


// Read every ACPI battery and combine them. Returns false if none is present.
static bool
ReadBattery(BatteryReading* _reading)
{
	int64 capacity = 0;
	int64 full = 0;
	int64 rate = 0;
	int32 state = 0;
	bool rateKnown = true;
	bool found = false;

	for (int index = 0; index < 4; index++) {
		char path[64];
		snprintf(path, sizeof(path), "/dev/power/acpi_battery/%d", index);

		int fd = open(path, O_RDONLY | O_NONBLOCK);
		if (fd < 0)
			continue;

		char buf[1024];
		ssize_t got = read(fd, buf, sizeof(buf) - 1);
		close(fd);
		if (got <= 0)
			continue;
		buf[got] = '\0';

		int32 s = FindValue(buf, "State ");
		int32 c = FindValue(buf, "Capacity ");
		int32 f = FindValue(buf, "Last Full Charge ");
		int32 r = FindValue(buf, "Current Rate ");
		if (s < 0 || c < 0 || f <= 0)
			continue;

		found = true;
		state |= s;
		capacity += c;
		full += f;
		if (r <= 0)
			rateKnown = false;
		else
			rate += r;
	}

	if (!found)
		return false;

	float percent = 100.0f * capacity / full;
	if (percent > 100.0f)
		percent = 100.0f;

	int32 minutes = -1;
	if (rateKnown && rate > 0) {
		if ((state & kStateDischarging) != 0)
			minutes = (int32)(capacity * 60 / rate);
		else if ((state & kStateCharging) != 0 && full > capacity)
			minutes = (int32)((full - capacity) * 60 / rate);
	}
	// Some firmware reports nonsense rates; don't show days.
	if (minutes > 24 * 60)
		minutes = -1;

	_reading->percent = percent;
	_reading->state = state;
	_reading->minutes = minutes;
	return true;
}


static void
FormatReading(const BatteryReading& reading, char* text, size_t size)
{
	const char* what = "plugged in, not charging";
	if ((reading.state & kStateCharging) != 0)
		what = "charging";
	else if ((reading.state & kStateDischarging) != 0)
		what = "discharging";

	int whole = (int)(reading.percent + 0.5f);
	if (reading.minutes >= 0) {
		snprintf(text, size, "%d%%, %s, %d:%02d %s", whole, what,
			(int)(reading.minutes / 60), (int)(reading.minutes % 60),
			(reading.state & kStateCharging) != 0 ? "to full" : "left");
	} else
		snprintf(text, size, "%d%%, %s", whole, what);
}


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
	virtual void		GetPreferredSize(float* width, float* height);

private:
	void				Refresh();
	void				DrawBattery(BRect bounds);

	bool				fValid;
	BatteryReading		fReading;
	BMessageRunner*		fRunner;
};


BatteryView::BatteryView(BRect frame)
	:
	BView(frame, REPLICANT_NAME, B_FOLLOW_NONE, B_WILL_DRAW | B_FRAME_EVENTS),
	fValid(false),
	fRunner(NULL)
{
	memset(&fReading, 0, sizeof(fReading));
	SetViewColor(B_TRANSPARENT_COLOR);
}


BatteryView::BatteryView(BMessage* archive)
	:
	BView(archive),
	fValid(false),
	fRunner(NULL)
{
	memset(&fReading, 0, sizeof(fReading));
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
	if (message->what == kMsgTick) {
		Refresh();
		return;
	}
	BView::MessageReceived(message);
}


void
BatteryView::Refresh()
{
	BatteryReading now;
	memset(&now, 0, sizeof(now));
	bool valid = ReadBattery(&now);

	char tip[96];
	if (valid)
		FormatReading(now, tip, sizeof(tip));
	else
		strcpy(tip, "No battery found");
	SetToolTip(tip);

	if (valid != fValid || (int)(now.percent + 0.5f)
			!= (int)(fReading.percent + 0.5f)
		|| now.state != fReading.state) {
		fValid = valid;
		fReading = now;
		Invalidate();
	} else
		fReading = now;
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

	bool charging = fValid && (fReading.state & kStateCharging) != 0;

	if (fValid) {
		rgb_color fill = make_color(60, 170, 60);
		if (fReading.percent < 15.0f
			|| (fReading.state & kStateCritical) != 0)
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


int
main(int argc, char** argv)
{
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--print") == 0) {
			BatteryReading reading;
			if (ReadBattery(&reading)) {
				char text[96];
				FormatReading(reading, text, sizeof(text));
				printf("%s\n", text);
			} else
				printf("no battery found\n");
			return 0;
		}
	}

	App app;
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--remove") == 0)
			app.SetRemove(true);
	}
	app.Run();
	return 0;
}
