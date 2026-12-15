// Glass animations for File Explorer windows: minimize folds the window into its taskbar button, restore unfolds it
// from there, close draws it together into a seam, and a new window opens out of a seam. FluidGlassMotion (HKCU DWM key, default on) turns them off and on.
// They stay off while FluidGlassWindowDroplet is on: DWM then animates File Explorer's windows like every other app's.
// The window's own frame is captured, the system's transition is turned off for that window, and a click-through
// overlay plays the animation with GlassMotion.cpp on its own thread.
#pragma once
#include <windows.h>

namespace ExplorerMotion
{
	// Starts the animation thread once. The log is for rare events only.
	void Start(HMODULE module, void (*log)(const wchar_t*));
	void SetEnabled(bool enabled);

	// Before the window minimizes, from the window's subclass (SC_MINIMIZE) or from ShowWindow in this process.
	void BeforeMinimize(HWND window);
	// WM_QUERYOPEN: the minimized window is about to be restored.
	void BeforeRestore(HWND window);
	// WM_CLOSE on a visible window.
	void BeforeClose(HWND window);
	// WM_WINDOWPOSCHANGING with SWP_SHOWWINDOW on a hidden window: it is about to show for the first time.
	void BeforeOpen(HWND window);
	// WM_SIZE that is not a minimize: a restore we did not see gives the window its system transitions back.
	void AfterResize(HWND window);
	// WM_NCDESTROY.
	void Forget(HWND window);
	// True while an animation holds the window cloaked: Explorer's own uncloak (just after a show or a restore) waits.
	bool HoldsCloak(HWND window);
	// Called from DwmSetAttributeHook when Explorer tries to uncloak a newly opened folder window (WinUI 3 is ready).
	void OnReadyToShow(HWND window);

	// ShowWindow and ShowWindowAsync in this process pass minimize commands to BeforeMinimize (the taskbar minimizes a
	// window this way). While the subclass lets an SC_MINIMIZE through, the same thread's ShowWindow is not looked at.
	bool IsMinimizeCommand(int command);
	void MinimizingInSubclass(bool on);
}
