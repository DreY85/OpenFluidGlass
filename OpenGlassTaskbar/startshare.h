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
// The glass window's user data carries:
// - bits 0..15: 0 while the glass is not shown, else corner radius in DIPs * 100 + 1 (1..20001).
// - bit 20 (StartGlassHideBit): hold MainMenu Opacity at 0 while Start slides invisibly.
// - bit 21 (StartGlassLensOpenBit): play the synced 260 ms elliptical reveal clip on MainMenu at rest.
// - bits 40..62: nonzero request for a committed Start close, echoed in closeAck.
// - bits 24..39: signed Q14.2 logical X of the Start button relative to menu.left.
// Not in the window's extra bytes: SearchHost runs in an app container, at low
// integrity, and from there those read back as 0, while the user data reads fine.
constexpr LONG_PTR StartGlassRadiusMask = 0xFFFF;
constexpr LONG_PTR StartGlassHideBit = 0x100000;
constexpr LONG_PTR StartGlassLensOpenBit = 0x200000;
// Only pre-hide on close once pillhost has a stationary snapshot and a working overlay.
constexpr LONG_PTR StartGlassCloseReadyBit = 0x400000;
constexpr int StartGlassAnchorShift = 24;
constexpr int StartCloseShift = 40;
constexpr LONG StartCloseMask = 0x7FFFFF;
inline LONG_PTR StartCloseRequest(LONG token)
{
	return static_cast<LONG_PTR>(token & StartCloseMask) << StartCloseShift;
}

inline LONG StartCloseToken(LONG_PTR data)
{
	return static_cast<LONG>((data >> StartCloseShift) & StartCloseMask);
}

constexpr int StartPictureWait = 16;	// how long, in ms, a dismissed Start leaves its menu up for the host to put its picture there first
constexpr ULONGLONG StartListenLimit = 60000;	// how long the TAP waits, in ms, for the process's XAML to start listening

struct StartShare
{
	volatile LONG sequence;	// odd while the TAP is writing
	UINT64 window;	// the flyout's CoreWindow, so the host can tell whether DWM shows it
	RECT menu;	// the flyout's outline, physical pixels on screen; empty until known
	LONG unparked;	// Start's menu is where a fresh Start laid it out and has never been below the screen
	LONG lensSeq;	// incremented by starttap each frame it advances the open lens reveal
	LONG lensPhase;	// 0..10000 (phase * 10000), driven directly by starttap's CompositionTarget::Rendering
	LONG closeAck;	// occupies the old tail padding. Minus the close token from just before Start hides its menu, the token itself once that is committed, else zero.
};
static_assert(sizeof(StartShare) == 48 && offsetof(StartShare, closeAck) == 44);
