// Shared between pilltap.dll (inside explorer) and pillhost.exe (our app).
#pragma once
#include <windows.h>
#include <cstdio>

constexpr wchar_t PillShareName[] = L"Local\\FluidGlassTaskbarGroups";
constexpr wchar_t PillHostClass[] = L"FluidGlassTaskbarHost";
constexpr UINT PillCount = 3;	// apps, tray, clock
constexpr UINT PillChanged = WM_APP + 1;	// posted by the TAP to the host after it publishes
constexpr ULONGLONG TapListenLimit = 60000;	// how long the TAP waits, in ms, for explorer's XAML to start listening

// One visible app button on the Windows 11 taskbar, published live by pilltap.dll inside explorer.exe.
constexpr UINT PillMaxButtons = 32;
struct PillButton
{
	LONG centerX;	// physical pixels relative to Shell_TrayWnd.left (or .top for vertical)
	wchar_t name[64];	// lowercase UIA peer / element name (e.g. "open fluid glass (beta) - 1 running window")
	wchar_t autoId[96];	// lowercase UIA AutomationId (e.g. "appid: c:\program files\...\openglassgui.exe")
};

// What the taskbar shows, without any styling: the host decides how big each pill is.
struct PillShare
{
	volatile LONG sequence;	// odd while the TAP is writing
	RECT groups[PillCount];	// physical pixels, relative to the taskbar window, the full taskbar across it; empty when absent
	LONG buttonCount;	// number of valid entries in buttons[]
	PillButton buttons[PillMaxButtons];
};

// Events the host creates before it hooks explorer and the TAP sets when its attach attempt ends.
// Named per explorer process, so an old explorer's TAP never answers for a new one.
inline void PillEventName(wchar_t (&name)[96], DWORD explorer, const wchar_t* what)
{
	swprintf_s(name, L"Local\\FluidGlassTaskbarTap%lu%s", explorer, what);
}

// Settings: written by the Taskbar tab of OpenGlassGUI, read live by the host. Sizes are pixels at 100% scale.
constexpr wchar_t PillSettingsKey[] = L"Software\\OpenGlass\\Taskbar";
constexpr wchar_t PillHostPathValue[] = L"HostPath";	// where the host last ran from, so the GUI can start it
struct PillSetting { const wchar_t* name; DWORD minimum, maximum, fallback; };
constexpr PillSetting PillEnabled{ L"Enabled", 0, 1, 1 };
constexpr PillSetting PillHeight{ L"Height", 24, 48, 42 };	// the taskbar is 48
constexpr PillSetting PillPadding{ L"Padding", 0, 24, 6 };	// room left and right of the icons
constexpr PillSetting PillGap{ L"Gap", 0, 32, 9 };	// space between the tray and the clock
constexpr PillSetting PillJoin{ L"Join", 0, 1, 0 };	// tray and clock in one pill
constexpr PillSetting PillTrayTextStyle{ L"TrayTextStyle", 0, 2, 0 };	// Standard, Engraved, Etched
constexpr PillSetting PillAnimate{ L"Animate", 0, 1, 1 };	// springy pills and the sign-in entrance; 0 jumps straight there
constexpr PillSetting PillStartGlass{ L"StartGlass", 0, 1, 1 };	// glass under the Start menu and Search
constexpr PillSetting PillIconSize{ L"IconSize", 16, 40, 32 };	// app icons, in DIPs; the taskbar's own size is 24

inline DWORD ReadPillSetting(const PillSetting& setting)
{
	DWORD value{}, size = sizeof(value);
	if (RegGetValueW(HKEY_CURRENT_USER, PillSettingsKey, setting.name, RRF_RT_REG_DWORD, nullptr, &value, &size) != ERROR_SUCCESS) return setting.fallback;
	return value < setting.minimum ? setting.minimum : value > setting.maximum ? setting.maximum : value;
}
