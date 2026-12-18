// rbattery_strings.h - R Battery's user-visible text in English and Korean.
//
// The language is the first of the user's preferred languages (Locale
// preferences) that R Battery knows; RBATTERY_LANG=en or ko overrides it.
// The table is in the code rather than in locale kit catalogs so that one
// self-contained binary works as a Deskbar add-on on every architecture,
// including gcc2.
//
// Every translation must take the same printf arguments, in the same order,
// as the English text.

#ifndef RBATTERY_STRINGS_H
#define RBATTERY_STRINGS_H

#include <stdlib.h>
#include <string.h>


enum StringId {
	S_DISCHARGING,
	S_CHARGING,
	S_ON_AC,
	S_LEFT,
	S_TO_FULL,
	S_ESTIMATING,
	S_HEALTH_TIP,
	S_NO_BATTERY,
	S_MENU_DETAILS,
	S_MENU_WARNING,
	S_MENU_CRITICAL,
	S_MENU_FULL,
	S_OFF,
	S_OK,
	S_DETAILS_TITLE,
	S_D_CHARGE,
	S_D_STATE,
	S_D_TIME_LEFT,
	S_D_TIME_FULL,
	S_D_RATE,
	S_D_HEALTH,
	S_D_CYCLES,
	S_D_CYCLES_NA,
	S_D_VOLTAGE,
	S_D_VOLTAGE_DESIGN,
	S_D_CHEMISTRY,
	S_D_MAKER,
	S_D_MODEL,
	S_D_SERIAL,
	S_D_BATTERIES,
	S_N_LOW_TITLE,
	S_N_LOW_TEXT,
	S_N_LOW_TEXT_TIME,
	S_N_CRITICAL_TITLE,
	S_N_CRITICAL_TEXT,
	S_N_CHARGED_TITLE,
	S_N_CHARGED_TEXT,
	S_MENU_HEALTH,
	S_H_TITLE,
	S_H_CURRENT,
	S_H_CAPACITY,
	S_H_NOT_REPORTED,
	S_H_CHANGE,
	S_H_SPAN,
	S_H_EMPTY,
	S_H_ONE_SAMPLE,
	S_H_NO_HISTORY,
	S_COUNT
};


static const char* const kStringsEnglish[S_COUNT] = {
	"discharging",
	"charging",
	"plugged in, not charging",
	"%s left",
	"%s to full",
	"estimating\xe2\x80\xa6",
	"Health %d%%",
	"No battery found",
	"Battery details\xe2\x80\xa6",
	"Low battery warning",
	"Critical battery warning",
	"Notify when charged",
	"Off",
	"OK",
	"Battery details",
	"Charge: %d%% (%s of %s)",
	"State: %s",
	"Time left: %s",
	"Time to full: %s",
	"Rate (smoothed): %s",
	"Health: %d%% (full charge %s of %s design)",
	"Charge cycles: %u",
	"Charge cycles: not reported by the battery",
	"Voltage: %.2f V",
	"Voltage: %.2f V (design %.2f V)",
	"Chemistry: %s",
	"Manufacturer: %s",
	"Model: %s",
	"Serial number: %s",
	"Batteries: %d",
	"Battery low",
	"%d%% left.",
	"%d%% left, about %s.",
	"Battery critically low",
	"%d%% left. Plug in the charger or save your work.",
	"Charging finished",
	"The battery is at %d%%.",
	"Battery health\xe2\x80\xa6",
	"Battery health",
	"Health %d%%",
	"Full charge %s of %s design",
	"The battery does not report its design capacity, so its health cannot be worked out.",
	"%+d points since %s",
	"%d days recorded, %s to %s",
	"No history yet.",
	"R Battery records one sample a day while it runs; the graph fills in from tomorrow.",
	"R Battery records one sample a day while it runs."
};


static const char* const kStringsKorean[S_COUNT] = {
	"방전 중",
	"충전 중",
	"전원 연결됨, 충전 안 함",
	"%s 남음",
	"완충까지 %s",
	"계산 중\xe2\x80\xa6",
	"배터리 성능 %d%%",
	"배터리를 찾을 수 없음",
	"배터리 정보\xe2\x80\xa6",
	"배터리 부족 알림",
	"배터리 위험 알림",
	"충전 완료 알림",
	"끄기",
	"확인",
	"배터리 정보",
	"충전량: %d%% (%s / %s)",
	"상태: %s",
	"남은 시간: %s",
	"완충까지: %s",
	"소비율(평균): %s",
	"배터리 성능: %d%% (완충 용량 %s / 설계 용량 %s)",
	"충전 사이클: %u회",
	"충전 사이클: 배터리가 알려 주지 않음",
	"전압: %.2f V",
	"전압: %.2f V (설계 %.2f V)",
	"종류: %s",
	"제조사: %s",
	"모델: %s",
	"일련번호: %s",
	"배터리 수: %d",
	"배터리 부족",
	"%d%% 남았습니다.",
	"%d%% 남았습니다. 약 %s 동안 쓸 수 있습니다.",
	"배터리 매우 부족",
	"%d%% 남았습니다. 충전기를 연결하거나 작업을 저장하세요.",
	"충전 완료",
	"배터리가 %d%%입니다.",
	"배터리 성능 기록\xe2\x80\xa6",
	"배터리 성능 기록",
	"배터리 성능 %d%%",
	"완충 용량 %s / 설계 용량 %s",
	"배터리가 설계 용량을 알려 주지 않아 성능을 계산할 수 없습니다.",
	"%+d%%p (%s 이후)",
	"%d일 기록, %s ~ %s",
	"아직 기록이 없습니다.",
	"R Battery는 실행 중에 하루 한 번 기록합니다. 내일부터 그래프가 그려집니다.",
	"R Battery는 실행 중에 하루 한 번 기록합니다."
};


// tests/test_logic.cpp includes only the tables.
#ifndef RBATTERY_STRINGS_TABLES_ONLY

#include <LocaleRoster.h>
#include <Message.h>


static const char* const*
ChooseStrings()
{
	const char* forced = getenv("RBATTERY_LANG");
	if (forced != NULL && forced[0] != '\0')
		return strncmp(forced, "ko", 2) == 0 ? kStringsKorean : kStringsEnglish;

	BMessage languages;
	if (BLocaleRoster::Default()->GetPreferredLanguages(&languages) == B_OK) {
		const char* language;
		for (int32 i = 0;
				languages.FindString("language", i, &language) == B_OK; i++) {
			if (strncmp(language, "ko", 2) == 0)
				return kStringsKorean;
			if (strncmp(language, "en", 2) == 0)
				return kStringsEnglish;
		}
	}
	return kStringsEnglish;
}


static const char*
T(StringId id)
{
	static const char* const* sStrings = NULL;
	if (sStrings == NULL)
		sStrings = ChooseStrings();
	return sStrings[id];
}

#endif	// RBATTERY_STRINGS_TABLES_ONLY


#endif	// RBATTERY_STRINGS_H
