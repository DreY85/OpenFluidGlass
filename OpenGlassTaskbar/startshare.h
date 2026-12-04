// Shared between starttap.dll (inside StartMenuExperienceHost or SearchHost) and pillhost.exe (our app).
#pragma once
#include <windows.h>

// SearchHost runs in an app container, so these names, made there as Local\, land in its own namespace;
// pillhost opens them there (OpenContainerObject).
constexpr wchar_t StartShareName[] = L"Local\\FluidGlassStartMenu";
constexpr wchar_t SearchShareName[] = L"Local\\FluidGlassSearch";	// the same layout, for the Search flyout
constexpr wchar_t StartMovedName[] = L"Local\\FluidGlassStartMenuMoved";	// set by the TAP each time it publishes a new outline
constexpr wchar_t SearchMovedName[] = L"Local\\FluidGlassSearchMoved";
constexpr wchar_t StartWakeName[] = L"Local\\FluidGlassStartMenuWake";	// set by pillhost when the flyout may be opening
constexpr wchar_t SearchWakeName[] = L"Local\\FluidGlassSearchWake";
// pillhost's glass window. The TAPs clear the flyouts' acrylic only while it exists.
constexpr wchar_t StartGlassClass[] = L"FluidGlassStartGlass";
// The glass window's user data is 0 while the glass is not shown. While it shows, it holds the corner radius DWM gives
// the glass, in DIPs times 100, plus 1. The TAPs round the flyout's own fill and outline to it, or the flyout's 8 px
// corners showed past the glass. Not in the window's extra bytes: SearchHost runs in an app container, at low
// integrity, and from there those read back as 0, while the user data reads fine.
constexpr ULONGLONG StartListenLimit = 60000;	// how long the TAP waits, in ms, for the process's XAML to start listening

struct StartShare
{
	volatile LONG sequence;	// odd while the TAP is writing
	UINT64 window;	// the flyout's CoreWindow, so the host can tell whether DWM shows it
	RECT menu;	// the flyout's outline, physical pixels on screen; empty until known
	LONG unparked;	// Start's menu is where a fresh Start laid it out and has never been below the screen
};
