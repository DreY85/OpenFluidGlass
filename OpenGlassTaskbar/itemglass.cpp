// File Explorer item glass, loaded into explorer by pillhost.exe. It replaces the grey hover and selection of the
// folder view and the navigation pane with dark glass: a translucent rounded fill tinted with the accent color, a light
// rim and a sheen, rounded like the window corners. The keyboard focus outline becomes a glass rim, and the classic
// tooltips get a dark glass face in a window DWM rounds. Only theme parts it knows are replaced. Anything else, or a
// target it cannot draw into, keeps the theme's own drawing.
// FluidGlassItems (HKCU DWM key, default on) turns it off and on while it runs. It loads once per explorer and stays.
// It is also a shell folder extension, so the Open and Save dialogs of other apps load it with their folder view.
// There it only stays when FluidGlassDialogs is set (off when the value is missing, but the installer writes it on),
// and it installs its hooks only once that process shows a folder view (see WaitForView).
#define NOMINMAX
#include <windows.h>
#include <commctrl.h>
#include <ocidl.h>
#include <dwmapi.h>
#include <uxtheme.h>
#include <vssym32.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <iterator>
#include <map>
#include <mutex>
#include <new>
#include <string>
#include <string_view>
#include <vector>
#include <intrin.h>
#include <KNSoft/SlimDetours/SlimDetours.h>
#include "pilllog.h"
#include "explorerpane.h"
#include "engraving.h"
#include "textmaskcache.h"
#include "explorermotion.h"
#include "../Common/MotionSettings.hpp"

#ifdef FLUIDGLASS_HEADER
// headerglass.cpp: the halo for File Explorer's WinUI 3 header.
void HeaderGlassStart(HMODULE module);
void HeaderGlassSettings(bool on, int strength, int size, DWORD textDark, DWORD textLight, DWORD secondDark, DWORD secondLight, DWORD iconDark, DWORD iconLight,
	int glow, int glowSize, int outline, int outlineSize, int outlineLight, int outlineLightSize, int engraved);
#endif

namespace
{
	enum class Kind { Other, Items, Focus, Tree, Tooltip };

	struct Theme
	{
		Kind kind{};
		HWND window{};
		bool darkText{};	// a tooltip whose theme writes dark text, like the desktop's, which stays light in dark mode
	};

	std::mutex g_lock;
	std::map<HTHEME, Theme> g_themes;
	std::atomic<bool> g_enabled{ true };
	std::atomic<bool> g_light{};	// apps in light mode draw dark text, so the glass turns light under it
	bool g_inExplorer{};	// false inside another app's Open or Save dialog
	float g_accent[3]{ 0, 120, 215 };	// red, green, blue

	decltype(&OpenThemeData) g_openThemeData = OpenThemeData;
	decltype(&OpenThemeDataForDpi) g_openThemeDataForDpi = OpenThemeDataForDpi;
	decltype(&OpenThemeDataEx) g_openThemeDataEx = OpenThemeDataEx;
	decltype(&CloseThemeData) g_closeThemeData = CloseThemeData;
	decltype(&DrawThemeBackground) g_drawThemeBackground = DrawThemeBackground;
	decltype(&DrawThemeBackgroundEx) g_drawThemeBackgroundEx = DrawThemeBackgroundEx;
	decltype(&DrawThemeTextEx) g_drawThemeTextEx = DrawThemeTextEx;
	decltype(&BeginBufferedPaint) g_beginBufferedPaint = BeginBufferedPaint;
	decltype(&EndBufferedPaint) g_endBufferedPaint = EndBufferedPaint;
	HMODULE g_module{};
	std::atomic<int> g_grayText{ 1 };	// FluidGlassGrayText: 0 off, 1 halo, 2 frosted patch behind the grey and black item text in light mode
	std::atomic<int> g_grayStrength{ 60 };	// FluidGlassGrayTextStrength: halo peak opacity in percent, 0 to 100
	std::atomic<int> g_graySize{ 3 };	// FluidGlassGrayTextSize / 100: halo reach in pixels, 1 to 10
	std::atomic<int> g_glowStrength{};	// FluidGlassTextGlow: dark mode glow in the text's own colour, peak opacity in percent, 0 off
	std::atomic<int> g_glowSize{ 4 };	// FluidGlassTextGlowSize / 100: glow reach in pixels, 1 to 10
	std::atomic<int> g_outlineStrength{};	// FluidGlassTextOutline: dark mode black outline around the text, opacity in percent, 0 off
	std::atomic<int> g_outlineSize{ 1 };	// FluidGlassTextOutlineSize / 100: outline width in pixels, 1 or 2
	std::atomic<int> g_outlineLightStrength{};	// FluidGlassTextOutlineLight: light mode white outline around the dark text, percent, 0 off
	std::atomic<int> g_outlineLightSize{ 1 };	// FluidGlassTextOutlineSizeLight / 100: its width in pixels, 1 or 2
	std::atomic<int> g_engraved{};
	bool g_observePane{}; // settings worker only
	std::atomic<bool> g_explorerFill{ true };	// FluidGlassExplorerFill: paint a folder window's blank surface black, hold a passing light colour on its tree
	// FluidGlassTextColorDark and FluidGlassTextColorLight: the user's colour for the item and navigation pane text,
	// 0x01000000 | COLORREF, or 0 for the system's own colour. Index 1 is light mode.
	std::atomic<DWORD> g_textColor[2]{};
	std::atomic<DWORD> g_secondColor[2]{};	// secondary text (descriptions, sizes, dates), index 1 = light

	void Log(const wchar_t* line)
	{
		if (FILE* file = OpenLog(L"itemglass.txt"))
		{
			SYSTEMTIME now{};
			GetLocalTime(&now);
			fwprintf(file, L"%02u:%02u:%02u.%03u %s\n", now.wHour, now.wMinute, now.wSecond, now.wMilliseconds, line);
			fclose(file);
		}
	}

#pragma comment(lib, "comctl32.lib")	// SetWindowSubclass for the folder window fill and the paint trace

	decltype(&DwmSetWindowAttribute) g_dwmSetAttribute = DwmSetWindowAttribute;	// hooked in explorer, see DwmSetAttributeHook

#ifdef FLUIDGLASS_LOGS
	// Dev trace of a folder window's first seconds, for the dark flash on the first open after a reboot: when its
	// parts are created and shown, which backdrop and frame it asks DWM for, and what its class erases with.
	std::atomic<LONGLONG> g_traceStart{};
	decltype(&DwmExtendFrameIntoClientArea) g_dwmExtendFrame = DwmExtendFrameIntoClientArea;

	decltype(&FillRect) g_fillRect = FillRect;
	decltype(&BufferedPaintSetAlpha) g_bufferedPaintSetAlpha = BufferedPaintSetAlpha;
	std::map<HTHEME, std::wstring> g_themeNames;

	// Milliseconds since the last folder window started, or -1 past its first five seconds or outside it. A null
	// window is a memory DC, kept on the chance that it draws for the folder window.
	long long TraceTime(HWND window)
	{
		wchar_t name[32]{};
		LARGE_INTEGER now{}, frequency{};
		QueryPerformanceCounter(&now);
		QueryPerformanceFrequency(&frequency);
		const long long ms = (now.QuadPart - g_traceStart) * 1000 / frequency.QuadPart;
		if (!g_traceStart || ms > 5000 || (window && (!GetClassNameW(GetAncestor(window, GA_ROOT), name, ARRAYSIZE(name)) || wcscmp(name, L"CabinetWClass")))) return -1;
		return ms;
	}

	void Trace(HWND window, const wchar_t* what)
	{
		const long long ms = TraceTime(window);
		if (ms < 0) return;
		wchar_t name[64]{}, line[320];
		if (window) GetClassNameW(window, name, ARRAYSIZE(name));
		swprintf_s(line, L"trace +%lldms t%lu %s %p %s visible=%d", ms, GetCurrentThreadId(), what, window, name, window && IsWindowVisible(window));
		Log(line);
	}

	bool Big(const RECT* rect) { return rect && rect->right - rect->left >= 100 && rect->bottom - rect->top >= 100; }

	int WINAPI FillRectHook(HDC dc, const RECT* rect, HBRUSH brush)
	{
		if (g_traceStart && Big(rect) && TraceTime(nullptr) >= 0)
		{
			LOGBRUSH look{};
			wchar_t what[128];
			if (reinterpret_cast<ULONG_PTR>(brush) < 64) look.lbColor = GetSysColor(static_cast<int>(reinterpret_cast<ULONG_PTR>(brush)) - 1);
			else GetObjectW(brush, sizeof(look), &look);
			swprintf_s(what, L"FillRect %ldx%ld color %06lX", rect->right - rect->left, rect->bottom - rect->top, static_cast<unsigned long>(look.lbColor));
			Trace(WindowFromDC(dc), what);
		}
		return g_fillRect(dc, rect, brush);
	}

	HRESULT WINAPI BufferedPaintSetAlphaHook(HPAINTBUFFER buffer, const RECT* rect, BYTE alpha)
	{
		if (g_traceStart && TraceTime(nullptr) >= 0)
		{
			wchar_t what[96];
			swprintf_s(what, L"BufferedPaintSetAlpha %u %s", alpha, rect ? L"rect" : L"all");
			Trace(WindowFromDC(GetBufferedPaintTargetDC(buffer)), what);
		}
		return g_bufferedPaintSetAlpha(buffer, rect, alpha);
	}

	void TraceEndBufferedPaint(HPAINTBUFFER buffer, BOOL update)
	{
		if (g_traceStart && update && TraceTime(nullptr) >= 0)
		{
			RECT rect{};
			GetBufferedPaintTargetRect(buffer, &rect);
			if (Big(&rect))
			{
				wchar_t what[96];
				swprintf_s(what, L"EndBufferedPaint %ldx%ld", rect.right - rect.left, rect.bottom - rect.top);
				Trace(WindowFromDC(GetBufferedPaintTargetDC(buffer)), what);
			}
		}
	}

	void TraceTheme(HTHEME theme, HWND window, LPCWSTR classList)
	{
		if (!theme || !classList) return;
		{
			std::lock_guard guard{ g_lock };
			g_themeNames[theme] = classList;
		}
		wchar_t what[96];
		swprintf_s(what, L"OpenThemeData %.60s", classList);
		Trace(window, what);
	}

	void TraceDraw(HTHEME theme, HDC dc, int part, int state, const RECT* rect)
	{
		if (!g_traceStart || !Big(rect) || TraceTime(nullptr) < 0) return;
		std::wstring name;
		{
			std::lock_guard guard{ g_lock };
			if (const auto found = g_themeNames.find(theme); found != g_themeNames.end()) name = found->second;
		}
		wchar_t what[128];
		swprintf_s(what, L"DrawThemeBackground %.60s part %d state %d %ldx%ld", name.c_str(), part, state, rect->right - rect->left, rect->bottom - rect->top);
		Trace(WindowFromDC(dc), what);
	}

	// Where a part of the folder window sits, relative to the folder window, so a log line can be matched to the
	// area that shows white under the address bar.
	void TracePlace(HWND window, const wchar_t* what)
	{
		RECT part{}, root{};
		GetWindowRect(window, &part);
		GetWindowRect(GetAncestor(window, GA_ROOT), &root);
		wchar_t line[160];
		swprintf_s(line, L"%s at %ld,%ld %ldx%ld", what, part.left - root.left, part.top - root.top, part.right - part.left, part.bottom - part.top);
		Trace(window, line);
	}

	// What each part of a new folder window does with erase and paint in its first seconds. The FillRect trace only
	// sees fills that go through user32 FillRect, so a part that erases another way, or not at all, shows up here.
	LRESULT CALLBACK TraceProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR id, DWORD_PTR)
	{
		if (message == WM_NCDESTROY || TraceTime(window) < 0)
		{
			RemoveWindowSubclass(window, TraceProc, id);
			return DefSubclassProc(window, message, wParam, lParam);
		}
		wchar_t what[128];
		switch (message)
		{
		case WM_ERASEBKGND:
		{
			const LRESULT result = DefSubclassProc(window, message, wParam, lParam);
			RECT clip{};
			GetClipBox(reinterpret_cast<HDC>(wParam), &clip);
			swprintf_s(what, L"WM_ERASEBKGND clip %ld,%ld %ldx%ld returned %Id", clip.left, clip.top, clip.right - clip.left, clip.bottom - clip.top, result);
			Trace(window, what);
			return result;
		}
		case WM_PAINT:
		{
			RECT update{};
			GetUpdateRect(window, &update, FALSE);
			swprintf_s(what, L"WM_PAINT update %ld,%ld %ldx%ld", update.left, update.top, update.right - update.left, update.bottom - update.top);
			Trace(window, what);
			const LRESULT result = DefSubclassProc(window, message, wParam, lParam);
			if (GetUpdateRect(window, &update, FALSE)) Trace(window, L"WM_PAINT left part of it unpainted");
			return result;
		}
		case WM_WINDOWPOSCHANGED:
			if (const auto* pos = reinterpret_cast<const WINDOWPOS*>(lParam); (pos->flags & (SWP_NOSIZE | SWP_NOMOVE)) != (SWP_NOSIZE | SWP_NOMOVE) || (pos->flags & (SWP_SHOWWINDOW | SWP_HIDEWINDOW)))
				TracePlace(window, L"placed");
			break;
		}
		return DefSubclassProc(window, message, wParam, lParam);
	}

	void CALLBACK TraceEvent(HWINEVENTHOOK, DWORD event, HWND window, LONG object, LONG, DWORD, DWORD)
	{
		if (object != OBJID_WINDOW || !window) return;
		wchar_t name[32]{};
		// Parts made while it handles WM_CREATE come before the window itself, so the first of them starts the trace.
		if (event == EVENT_OBJECT_CREATE && TraceTime(nullptr) < 0 && GetClassNameW(GetAncestor(window, GA_ROOT), name, ARRAYSIZE(name)) && !wcscmp(name, L"CabinetWClass"))
		{
			LARGE_INTEGER now{};
			QueryPerformanceCounter(&now);
			g_traceStart = now.QuadPart;
		}
		if (event == EVENT_OBJECT_CREATE && GetClassNameW(window, name, ARRAYSIZE(name)) && !wcscmp(name, L"CabinetWClass"))
		{
			LOGBRUSH brush{};
			const auto handle = reinterpret_cast<HBRUSH>(GetClassLongPtrW(window, GCLP_HBRBACKGROUND));
			wchar_t line[128];
			if (reinterpret_cast<ULONG_PTR>(handle) < 64) swprintf_s(line, L"trace folder class brush is system color %Iu", reinterpret_cast<ULONG_PTR>(handle) - 1);
			else if (GetObjectW(handle, sizeof(brush), &brush)) swprintf_s(line, L"trace folder class brush style %u color %06lX", brush.lbStyle, static_cast<unsigned long>(brush.lbColor));
			else swprintf_s(line, L"trace folder class brush %p unreadable", handle);
			Log(line);
		}
		if (event == EVENT_OBJECT_CREATE || event == EVENT_OBJECT_SHOW) TracePlace(window, event == EVENT_OBJECT_CREATE ? L"create" : L"show");
		else Trace(window, event == EVENT_OBJECT_HIDE ? L"hide" : L"destroy");
		// The in-context hook runs on the thread that made the window, the only thread that may subclass it.
		if (event == EVENT_OBJECT_CREATE && TraceTime(window) >= 0 && !SetWindowSubclass(window, TraceProc, 1, 0)) Trace(window, L"subclass failed");
	}

	HRESULT WINAPI DwmSetWindowAttributeHook(HWND window, DWORD attribute, LPCVOID value, DWORD size)
	{
		const HRESULT hr = g_dwmSetAttribute(window, attribute, value, size);
		wchar_t what[64];
		swprintf_s(what, L"DwmSetWindowAttribute %lu = %ld hr %08lX", attribute, value && size >= sizeof(LONG) ? *static_cast<const LONG*>(value) : 0L, static_cast<unsigned long>(hr));
		Trace(window, what);
		return hr;
	}

	HRESULT WINAPI DwmExtendFrameHook(HWND window, const MARGINS* margins)
	{
		const HRESULT hr = g_dwmExtendFrame(window, margins);
		wchar_t what[80];
		if (!margins) return hr;
		swprintf_s(what, L"DwmExtendFrameIntoClientArea %d %d %d %d", margins->cxLeftWidth, margins->cxRightWidth, margins->cyTopHeight, margins->cyBottomHeight);
		Trace(window, what);
		return hr;
	}

	// Grey-text probe, log only: which API and colour Explorer uses for each kind of item text (name, type, size),
	// so a later build can darken or glow only the secondary text in light mode. It changes nothing on screen.
	// Every unique combination of API, calling module, theme class, part, state and colour is logged once.
	decltype(&GetThemeColor) g_getThemeColor = GetThemeColor;
	decltype(&GetThemeSysColor) g_getThemeSysColor = GetThemeSysColor;
	decltype(&DrawThemeText) g_drawThemeText = DrawThemeText;
	decltype(&DrawTextW) g_drawTextW = DrawTextW;
	decltype(&DrawTextExW) g_drawTextExW = DrawTextExW;
	decltype(&ExtTextOutW) g_extTextOutW = ExtTextOutW;
	decltype(&GetSysColor) g_getSysColor = GetSysColor;
	decltype(&SetTextColor) g_setTextColor = SetTextColor;

	std::mutex g_probeLock;	// own lock: the probe can run while the code above holds g_lock
	std::map<HTHEME, std::wstring> g_probeNames;
	std::map<unsigned long long, bool> g_probeSeen;
	std::atomic<bool> g_probeFull{};
	constexpr size_t ProbeLimit = 400;
	thread_local bool t_probing{};	// the APIs call each other, so only the outermost call is logged

	struct ProbeScope
	{
		bool outer;
		ProbeScope() : outer(!t_probing) { t_probing = true; }
		~ProbeScope() { if (outer) t_probing = false; }
	};

	void ProbeName(HTHEME theme, LPCWSTR classList)
	{
		std::lock_guard guard{ g_probeLock };
		g_probeNames[theme] = classList;
	}

	unsigned long long ProbeMix(unsigned long long hash, unsigned long long value)
	{
		hash ^= value + 0x9e3779b97f4a7c15ull + (hash << 6) + (hash >> 2);
		return hash;
	}

	// True the first time this key is seen. Fills the theme class name for the log line.
	bool ProbeFirst(unsigned long long key, HTHEME theme, std::wstring& name)
	{
		if (g_probeFull) return false;
		std::lock_guard guard{ g_probeLock };
		if (theme)
		{
			if (const auto found = g_probeNames.find(theme); found != g_probeNames.end()) name = found->second;
			else name = L"?";
		}
		if (g_probeSeen.count(key)) return false;
		g_probeSeen[key] = true;
		if (g_probeSeen.size() >= ProbeLimit)
		{
			g_probeFull = true;
			Log(L"probe: limit reached, logging stops");
		}
		return true;
	}

	unsigned long long ProbeClassHash(HTHEME theme)
	{
		if (!theme) return 0;
		std::lock_guard guard{ g_probeLock };
		const auto found = g_probeNames.find(theme);
		return found == g_probeNames.end() ? 1 : std::hash<std::wstring>{}(found->second);
	}

	// Calling module as "name+offset", so a later hook can tell Explorer's own text from the ribbon's or a dialog's.
	void ProbeCaller(void* address, wchar_t* out, size_t size)
	{
		PVOID base{};
		RtlPcToFileHeader(address, &base);
		wchar_t path[MAX_PATH]{};
		if (!base || !GetModuleFileNameW(static_cast<HMODULE>(base), path, MAX_PATH))
		{
			swprintf_s(out, size, L"?");
			return;
		}
		const wchar_t* file = wcsrchr(path, L'\\');
		swprintf_s(out, size, L"%s+%llx", file ? file + 1 : path, static_cast<unsigned long long>(static_cast<BYTE*>(address) - static_cast<BYTE*>(base)));
	}

	unsigned long long ProbeBase(void* address)
	{
		PVOID base{};
		RtlPcToFileHeader(address, &base);
		return reinterpret_cast<unsigned long long>(base);
	}

	void ProbeSample(LPCWSTR text, int count, wchar_t* out, size_t size)
	{
		size_t n = 0;
		if (text)
		{
			for (int i = 0; (count < 0 ? text[i] != 0 : i < count) && n + 1 < size && n < 24; ++i)
				out[n++] = text[i] < 32 ? L' ' : text[i];
		}
		out[n] = 0;
	}

	// Font face and height of the DC, plus the text colour, for the text calls.
	void ProbeFont(HDC dc, wchar_t* out, size_t size)
	{
		TEXTMETRICW metrics{};
		wchar_t face[40]{};
		if (dc) { GetTextMetricsW(dc, &metrics); GetTextFaceW(dc, 40, face); }
		swprintf_s(out, size, L"font '%s' h %ld w %ld", face, metrics.tmHeight, metrics.tmWeight);
	}

	void ProbeText(const wchar_t* api, void* caller, HTHEME theme, HDC dc, int part, int state, COLORREF color, DWORD flags, const wchar_t* extra, LPCWSTR text, int count, const RECT* rect)
	{
		unsigned long long key = ProbeMix(std::hash<std::wstring_view>{}(api), ProbeBase(caller));
		key = ProbeMix(key, ProbeClassHash(theme));
		key = ProbeMix(key, (static_cast<unsigned long long>(part) << 32) | static_cast<unsigned>(state));
		key = ProbeMix(key, color);
		key = ProbeMix(key, g_light ? 1 : 2);
		std::wstring name;
		if (!ProbeFirst(key, theme, name)) return;
		wchar_t from[96], font[96], sample[32], line[512];
		ProbeCaller(caller, from, std::size(from));
		ProbeFont(dc, font, std::size(font));
		ProbeSample(text, count, sample, std::size(sample));
		const long height = rect ? rect->bottom - rect->top : -1;
		swprintf_s(line, L"probe %s from %s class '%.50s' part %d state %d color %06lx flags %lx %s rect h %ld %s light %d text '%s'",
			api, from, theme ? name.c_str() : L"-", part, state, static_cast<unsigned long>(color), static_cast<unsigned long>(flags), extra ? extra : L"", height, font, g_light ? 1 : 0, sample);
		Log(line);
	}

	HRESULT WINAPI GetThemeColorHook(HTHEME theme, int part, int state, int property, COLORREF* color)
	{
		ProbeScope scope;
		const HRESULT hr = g_getThemeColor(theme, part, state, property, color);
		if (!scope.outer || g_probeFull) return hr;
		const COLORREF value = SUCCEEDED(hr) && color ? *color : 0xFFFFFFFF;
		void* caller = _ReturnAddress();
		unsigned long long key = ProbeMix(0x47544331, ProbeBase(caller));
		key = ProbeMix(key, ProbeClassHash(theme));
		key = ProbeMix(key, (static_cast<unsigned long long>(part) << 40) | (static_cast<unsigned long long>(state) << 20) | static_cast<unsigned>(property));
		key = ProbeMix(key, value);
		key = ProbeMix(key, g_light ? 1 : 2);
		std::wstring name;
		if (!ProbeFirst(key, theme, name)) return hr;
		wchar_t from[96], line[256];
		ProbeCaller(caller, from, std::size(from));
		swprintf_s(line, L"probe GetThemeColor from %s class '%.50s' part %d state %d prop %d color %06lx hr %lx light %d",
			from, name.c_str(), part, state, property, static_cast<unsigned long>(value), static_cast<unsigned long>(hr), g_light ? 1 : 0);
		Log(line);
		return hr;
	}

	COLORREF WINAPI GetThemeSysColorHook(HTHEME theme, int index)
	{
		ProbeScope scope;
		const COLORREF value = g_getThemeSysColor(theme, index);
		if (!scope.outer) return value;
		void* caller = _ReturnAddress();
		unsigned long long key = ProbeMix(0x47545343, ProbeBase(caller));
		key = ProbeMix(key, ProbeClassHash(theme));
		key = ProbeMix(key, (static_cast<unsigned long long>(index) << 32) | value);
		key = ProbeMix(key, g_light ? 1 : 2);
		std::wstring name;
		if (!ProbeFirst(key, theme, name)) return value;
		wchar_t from[96], line[256];
		ProbeCaller(caller, from, std::size(from));
		swprintf_s(line, L"probe GetThemeSysColor from %s class '%.50s' index %d color %06lx light %d", from, name.c_str(), index, static_cast<unsigned long>(value), g_light ? 1 : 0);
		Log(line);
		return value;
	}

	HRESULT WINAPI DrawThemeTextHook(HTHEME theme, HDC dc, int part, int state, LPCWSTR text, int count, DWORD flags, DWORD flags2, LPCRECT rect)
	{
		ProbeScope scope;
		if (scope.outer)
		{
			COLORREF themed = 0xFFFFFFFF;
			g_getThemeColor(theme, part, state, TMT_TEXTCOLOR, &themed);
			wchar_t extra[64];
			swprintf_s(extra, L"themeText %06lx", static_cast<unsigned long>(themed));
			ProbeText(L"DrawThemeText", _ReturnAddress(), theme, dc, part, state, themed, flags, extra, text, count, rect);
		}
		return g_drawThemeText(theme, dc, part, state, text, count, flags, flags2, rect);
	}

	// Logs one DrawThemeTextEx call. The hook itself sits with the grey-text backdrop, outside the logs block.
	void ProbeDrawThemeTextEx(void* caller, HTHEME theme, HDC dc, int part, int state, LPCWSTR text, int count, DWORD flags, LPRECT rect, const DTTOPTS* options)
	{
		{
			COLORREF themed = 0xFFFFFFFF;
			g_getThemeColor(theme, part, state, TMT_TEXTCOLOR, &themed);
			const DWORD dtt = options ? options->dwFlags : 0;
			const COLORREF color = dtt & DTT_TEXTCOLOR ? options->crText : themed;
			wchar_t extra[128];
			swprintf_s(extra, L"dtt %lx themeText %06lx glow %d composited %d", static_cast<unsigned long>(dtt), static_cast<unsigned long>(themed),
				options && dtt & DTT_GLOWSIZE ? options->iGlowSize : -1, dtt & DTT_COMPOSITED ? 1 : 0);
			ProbeText(L"DrawThemeTextEx", caller, theme, dc, part, state, color, flags, extra, text, count, rect);
		}
	}

	int WINAPI DrawTextWHook(HDC dc, LPCWSTR text, int count, LPRECT rect, UINT format)
	{
		ProbeScope scope;
		if (scope.outer) ProbeText(L"DrawTextW", _ReturnAddress(), nullptr, dc, 0, 0, GetTextColor(dc), format, nullptr, text, count, rect);
		return g_drawTextW(dc, text, count, rect, format);
	}

	int WINAPI DrawTextExWHook(HDC dc, LPWSTR text, int count, LPRECT rect, UINT format, LPDRAWTEXTPARAMS params)
	{
		ProbeScope scope;
		if (scope.outer) ProbeText(L"DrawTextExW", _ReturnAddress(), nullptr, dc, 0, 0, GetTextColor(dc), format, nullptr, text, count, rect);
		return g_drawTextExW(dc, text, count, rect, format, params);
	}

	BOOL WINAPI ExtTextOutWHook(HDC dc, int x, int y, UINT options, const RECT* rect, LPCWSTR text, UINT count, const INT* dx)
	{
		ProbeScope scope;
		if (scope.outer && count)
		{
			const bool glyphs = (options & ETO_GLYPH_INDEX) != 0;
			ProbeText(glyphs ? L"ExtTextOutW(glyphs)" : L"ExtTextOutW", _ReturnAddress(), nullptr, dc, 0, 0, GetTextColor(dc), options, nullptr,
				glyphs ? nullptr : text, static_cast<int>(count), rect);
		}
		return g_extTextOutW(dc, x, y, options, rect, text, count, dx);
	}

	DWORD WINAPI GetSysColorHook(int index)
	{
		ProbeScope scope;
		const DWORD value = g_getSysColor(index);
		if (!scope.outer || g_probeFull) return value;
		void* caller = _ReturnAddress();
		unsigned long long key = ProbeMix(0x47534331, ProbeBase(caller));
		key = ProbeMix(key, (static_cast<unsigned long long>(index) << 32) | value);
		key = ProbeMix(key, g_light ? 1 : 2);
		std::wstring name;
		if (!ProbeFirst(key, nullptr, name)) return value;
		wchar_t from[96], line[192];
		ProbeCaller(caller, from, std::size(from));
		swprintf_s(line, L"probe GetSysColor from %s index %d color %06lx light %d", from, index, static_cast<unsigned long>(value), g_light ? 1 : 0);
		Log(line);
		return value;
	}

	COLORREF WINAPI SetTextColorHook(HDC dc, COLORREF color)
	{
		ProbeScope scope;
		if (scope.outer && !g_probeFull)
		{
			void* caller = _ReturnAddress();
			unsigned long long key = ProbeMix(0x53544331, ProbeBase(caller));
			key = ProbeMix(key, color);
			key = ProbeMix(key, g_light ? 1 : 2);
			std::wstring name;
			if (ProbeFirst(key, nullptr, name))
			{
				wchar_t from[96], line[192];
				ProbeCaller(caller, from, std::size(from));
				swprintf_s(line, L"probe SetTextColor from %s color %06lx light %d", from, static_cast<unsigned long>(color), g_light ? 1 : 0);
				Log(line);
			}
		}
		return g_setTextColor(dc, color);
	}
#endif

	// Grey item text (type, size, status) on glass in light mode. Its colour is fixed by the theme while the glass shows
	// whatever lies behind the window, so on a dark wallpaper it nearly vanishes. Instead of a darker grey, which fails
	// the same way, the text gets local contrast: a soft white halo around its letters, or a frosted patch behind it.
	// Black item names fade the same way, so they get it too. Only DrawThemeTextEx calls from DUI70 (the folder view)
	// and ExplorerBlurMica (it redraws the navigation pane text) with a neutral colour from black to mid grey are
	// touched. Lighter text, such as white text on a selection, and coloured text, such as links, stay as they are.
	HMODULE g_dui{};
	HMODULE g_blurMica{};

	bool IsNeutralDark(COLORREF color)
	{
		const int r = GetRValue(color), g = GetGValue(color), b = GetBValue(color);
		return r == g && g == b && r <= 0xA0;
	}

	// Dark enough for the light mode halo, for a colour the user picked (it need not be grey).
	bool IsDarkInk(COLORREF color)
	{
		return GetRValue(color) * 299 + GetGValue(color) * 587 + GetBValue(color) * 114 <= 0xA0 * 1000;
	}

	// The plain text colour of the mode, the one a user colour replaces: near black to mid grey in light mode, light grey
	// to white in dark mode. White text on a selection in light mode and coloured names (compressed, encrypted, links)
	// keep their colour.
	bool IsPlainText(COLORREF color, bool light)
	{
		const int r = GetRValue(color), g = GetGValue(color), b = GetBValue(color);
		if (std::max({ r, g, b }) - std::min({ r, g, b }) > 8) return false;
		return light ? r <= 0xA0 : r >= 0x60;
	}

	// Item names and folder names are drawn in the mode's strongest ink (black in light mode, white in dark mode).
	// Descriptions, sizes, dates and other secondary text use a softer grey, which gets the secondary colour.
	bool IsPrimaryText(COLORREF color, bool light)
	{
		const int r = GetRValue(color);
		return light ? r <= 0x10 : r >= 0xF0;
	}

	// Two blue greys of the light theme that the grey-only checks above turn away: the details view column headers
	// (Name, Date modified, Type, Size, ItemsView::Header, #4C607A) and the status bar text ("5 items", #1E395B).
	// These exact inks count as secondary text.
	bool IsColumnHeaderInk(COLORREF color, bool light)
	{
		const COLORREF ink = color & 0xFFFFFF;
		return light && (ink == RGB(0x4C, 0x60, 0x7A) || ink == RGB(0x1E, 0x39, 0x5B));
	}

	bool InModule(void* address, HMODULE module)
	{
		PVOID base{};
		return module && RtlPcToFileHeader(address, &base) && base == module;
	}

	// ExplorerBlurMica draws each navigation pane label into a paint buffer exactly the size of the label's rect,
	// then blends it onto the pane. A halo drawn into that buffer loses everything outside the rect, so the start of
	// the first letter had no halo. Its open buffers are kept per thread, and the halo goes onto the DC underneath.
	// The buffer uses the target's coordinates, and its clear pixels leave what is under them as it was.
	// The folder view's DirectUI draws its labels the same way, each into a buffer that starts where the text starts,
	// so the halo lost its left edge there too. Its buffers count only when they blend with per-pixel alpha: a buffer
	// copied over its target would hide a halo drawn underneath.
	struct OpenBuffer
	{
		HPAINTBUFFER buffer;
		HDC bufferDc;
		HDC targetDc;
	};
	thread_local OpenBuffer t_buffers[8]{};
	thread_local int t_bufferCount{};

	HPAINTBUFFER WINAPI BeginBufferedPaintHook(HDC target, const RECT* rect, BP_BUFFERFORMAT format, BP_PAINTPARAMS* params, HDC* bufferDc)
	{
		void* caller = _ReturnAddress();
		const HPAINTBUFFER buffer = g_beginBufferedPaint(target, rect, format, params, bufferDc);
		const bool blurMica = InModule(caller, g_blurMica);
		const BLENDFUNCTION* blend = params ? params->pBlendFunction : nullptr;
		const bool blended = blend && blend->BlendOp == AC_SRC_OVER && blend->AlphaFormat == AC_SRC_ALPHA && blend->SourceConstantAlpha == 255;
#ifdef FLUIDGLASS_LOGS
		if (buffer && !blurMica)
		{
			// Which other modules open buffers, and how they blend: once per module and kind, at most 24 lines.
			static std::atomic<int> s_lines{};
			static std::mutex s_lock;
			static std::vector<std::pair<PVOID, DWORD>> s_seen;
			PVOID base{};
			RtlPcToFileHeader(caller, &base);
			const DWORD kind = (params ? params->dwFlags : 0xFFFF) | (blend ? 0x10000u : 0u) | (blended ? 0x20000u : 0u) | static_cast<DWORD>(format) << 24;
			bool fresh = false;
			if (s_lines < 24)
			{
				std::lock_guard guard{ s_lock };
				if (std::find(s_seen.begin(), s_seen.end(), std::make_pair(base, kind)) == s_seen.end())
				{
					s_seen.emplace_back(base, kind);
					fresh = true;
					++s_lines;
				}
			}
			if (fresh)
			{
				wchar_t path[MAX_PATH]{};
				if (base) GetModuleFileNameW(static_cast<HMODULE>(base), path, MAX_PATH);
				const wchar_t* name = wcsrchr(path, L'\\');
				wchar_t line[320];
				swprintf_s(line, L"buffer from %s format %d flags %lx blend %d op %d alpha %d format %d, %ldx%ld, %s", name ? name + 1 : L"?", format,
					params ? params->dwFlags : 0, blend != nullptr, blend ? blend->BlendOp : -1, blend ? blend->SourceConstantAlpha : -1, blend ? blend->AlphaFormat : -1,
					rect ? rect->right - rect->left : 0, rect ? rect->bottom - rect->top : 0, blended ? L"halo goes under" : L"halo stays in the buffer");
				Log(line);
			}
		}
#endif
		if (buffer && bufferDc && *bufferDc && t_bufferCount < static_cast<int>(std::size(t_buffers)) && (blurMica || blended))
		{
			t_buffers[t_bufferCount++] = { buffer, *bufferDc, target };
		}
		return buffer;
	}

	HRESULT WINAPI EndBufferedPaintHook(HPAINTBUFFER buffer, BOOL update)
	{
#ifdef FLUIDGLASS_LOGS
		TraceEndBufferedPaint(buffer, update);
#endif
		for (int i = t_bufferCount - 1; i >= 0; --i)
		{
			if (t_buffers[i].buffer == buffer)
			{
				for (int j = i + 1; j < t_bufferCount; ++j) t_buffers[j - 1] = t_buffers[j];
				--t_bufferCount;
				break;
			}
		}
		return g_endBufferedPaint(buffer, update);
	}

	HDC TargetUnder(HDC bufferDc)
	{
		for (int i = t_bufferCount - 1; i >= 0; --i)
		{
			if (t_buffers[i].bufferDc == bufferDc) return t_buffers[i].targetDc;
		}
		return nullptr;
	}

	// The folder view clips its text to the label's rect, which also cut the halo off where the first letter starts
	// and above and below tall letters. The clip is widened by the halo's margin while it is drawn, then put back.
	class WiderClip
	{
	public:
		WiderClip(HDC dc, const RECT& place, bool widen) : m_dc{ dc }
		{
			if (!widen) return;
			m_saved = CreateRectRgn(0, 0, 0, 0);
			if (!m_saved) return;
			if (GetClipRgn(dc, m_saved) != 1)
			{
				// No clip region: nothing narrower than the bitmap to widen.
				DeleteObject(m_saved);
				m_saved = nullptr;
				return;
			}
			POINT corners[2]{ { place.left, place.top }, { place.right, place.bottom } };
			LPtoDP(dc, corners, 2);
			HRGN wider = CreateRectRgn(std::min(corners[0].x, corners[1].x), std::min(corners[0].y, corners[1].y),
				std::max(corners[0].x, corners[1].x), std::max(corners[0].y, corners[1].y));
			if (wider)
			{
				CombineRgn(wider, wider, m_saved, RGN_OR);
				m_changed = ExtSelectClipRgn(dc, wider, RGN_COPY) != ERROR;
				DeleteObject(wider);
			}
		}
		~WiderClip()
		{
			if (!m_saved) return;
			if (m_changed) SelectClipRgn(m_dc, m_saved);
			DeleteObject(m_saved);
		}
		WiderClip(const WiderClip&) = delete;
		WiderClip& operator=(const WiderClip&) = delete;

	private:
		HDC m_dc;
		HRGN m_saved{};
		bool m_changed{};
	};

#ifdef FLUIDGLASS_LOGS
	// Timing of the effects under the labels, per thread. One log line every 200 labels gives the average cost, the
	// part spent drawing the text's shape, the cost of the label's own text as a yardstick, and how many labels came
	// back unchanged among the last 512, which is the hit rate a mask cache would have.
	struct EffectStats
	{
		unsigned calls, repeats, next;
		uint64_t effects, effectsMax, mask, draw, area, worked;
		uint64_t keys[512];
	};
	thread_local EffectStats t_stats{};

	uint64_t Ticks()
	{
		LARGE_INTEGER now;
		QueryPerformanceCounter(&now);
		return static_cast<uint64_t>(now.QuadPart);
	}

	unsigned Micro(uint64_t ticks, unsigned divisor)
	{
		static const uint64_t frequency = [] { LARGE_INTEGER value; QueryPerformanceFrequency(&value); return static_cast<uint64_t>(value.QuadPart); }();
		return static_cast<unsigned>(ticks * 1000000 / frequency / (divisor ? divisor : 1));
	}

	void EffectKey(LPCWSTR text, int count, const RECT& rect, int signature)
	{
		const int length = count < 0 ? lstrlenW(text) : count;
		uint64_t hash = 1469598103934665603ull;
		for (int i = 0; i < length; ++i) { hash ^= text[i]; hash *= 1099511628211ull; }
		hash ^= static_cast<uint64_t>(rect.right - rect.left) << 32 ^ static_cast<uint64_t>(rect.bottom - rect.top) << 48 ^ static_cast<uint64_t>(signature);
		hash *= 1099511628211ull;
		for (const uint64_t key : t_stats.keys)
			if (key == hash) { ++t_stats.repeats; return; }
		t_stats.keys[t_stats.next++ % 512] = hash;
	}

	void EffectDrawn(uint64_t effects, uint64_t draw)
	{
		t_stats.effects += effects;
		t_stats.effectsMax = std::max(t_stats.effectsMax, effects);
		t_stats.draw += draw;
		if (++t_stats.calls < 200) return;
		const unsigned n = t_stats.calls;
		wchar_t line[224];
		swprintf_s(line, L"text effects over %u labels: %u us each (max %u), shape %u us, own text %u us, area %llu px, worked %llu px, repeats %u%%",
			n, Micro(t_stats.effects, n), Micro(t_stats.effectsMax, 1), Micro(t_stats.mask, n), Micro(t_stats.draw, n), t_stats.area / n, t_stats.worked / n,
			t_stats.repeats * 100 / n);
		Log(line);
		t_stats.calls = t_stats.repeats = 0;
		t_stats.effects = t_stats.effectsMax = t_stats.mask = t_stats.draw = t_stats.area = t_stats.worked = 0;
	}
#endif

	// Working buffers that only grow, one set per thread, so a scroll does not allocate for every label.
	thread_local std::vector<BYTE> t_alpha, t_shape, t_work, t_grown, t_temp;
	thread_local std::vector<DWORD> t_pixels;

	// Premultiplied pixels AlphaBlended onto the DC at the given place.
	void BlendPixels(HDC dc, int x, int y, const std::vector<DWORD>& source, int width, int height)
	{
		BITMAPINFO info{};
		info.bmiHeader = { sizeof(BITMAPINFOHEADER), width, -height, 1, 32, BI_RGB };
		void* bits{};
		HBITMAP bitmap = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
		if (!bitmap) return;
		memcpy(bits, source.data(), static_cast<size_t>(width) * height * sizeof(DWORD));
		if (HDC memory = CreateCompatibleDC(dc))
		{
			const HGDIOBJ old = SelectObject(memory, bitmap);
			const BLENDFUNCTION blend{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
			GdiAlphaBlend(dc, x, y, width, height, memory, 0, 0, width, height, blend);
			SelectObject(memory, old);
			DeleteDC(memory);
		}
		DeleteObject(bitmap);
	}

	// Box blur of one channel in place, radius r, horizontal then vertical, with a running sum. The edges repeat the
	// border pixel, as the old blur that summed every tap did, so the result is the same.
	void Blur(std::vector<BYTE>& map, int width, int height, int r)
	{
		t_temp.resize(map.size());
		const int span = 2 * r + 1;
		for (int y = 0; y < height; ++y)
		{
			const BYTE* row = &map[static_cast<size_t>(y) * width];
			int sum = 0;
			for (int k = -r; k <= r; ++k) sum += row[std::clamp(k, 0, width - 1)];
			for (int x = 0; x < width; ++x)
			{
				t_temp[static_cast<size_t>(y) * width + x] = static_cast<BYTE>(sum / span);
				sum += row[std::min(x + r + 1, width - 1)] - row[std::max(x - r, 0)];
			}
		}
		for (int x = 0; x < width; ++x)
		{
			int sum = 0;
			for (int k = -r; k <= r; ++k) sum += t_temp[static_cast<size_t>(std::clamp(k, 0, height - 1)) * width + x];
			for (int y = 0; y < height; ++y)
			{
				map[static_cast<size_t>(y) * width + x] = static_cast<BYTE>(sum / span);
				sum += t_temp[static_cast<size_t>(std::min(y + r + 1, height - 1)) * width + x] - t_temp[static_cast<size_t>(std::max(y - r, 0)) * width + x];
			}
		}
	}

	// One effect under a label: mode 1 halo or glow, 2 frosted patch, 3 outline. The ink is white for the light mode
	// halo and patch, the text's own colour for the dark mode glow, black for the outline.
	struct TextEffect { int mode, strength, size; COLORREF ink; };

	// The outline's shape for each width: a disk with an anti-aliased rim, weights out of 256, made once.
	struct Tap { int dx, dy, weight; };
	const std::vector<Tap>& OutlineTaps(int size)
	{
		static const std::vector<std::vector<Tap>> table = []
		{
			std::vector<std::vector<Tap>> taps(11);
			for (int s = 1; s <= 10; ++s)
				for (int dy = -s; dy <= s; ++dy)
					for (int dx = -s; dx <= s; ++dx)
					{
						const float weight = std::clamp(s + 1.f - std::sqrt(static_cast<float>(dx * dx + dy * dy)), 0.f, 1.f);
						if (weight > 0.f) taps[s].push_back({ dx, dy, static_cast<int>(std::lround(weight * 256)) });
					}
			return taps;
		}();
		return table[std::clamp(size, 1, 10)];
	}

	// dc is where the text is drawn and gives its font, blendDc is where the effects go. The text's shape is drawn once
	// for all the effects, they are worked out only around the letters, composed in order (the first one lowest) and
	// blended in one go.
	void DrawTextEffects(HTHEME theme, HDC dc, HDC blendDc, int part, int state, LPCWSTR text, int count, DWORD flags, const RECT& rect,
		const TextEffect* effects, int effectCount)
	{
		// The halo, glow and outline reach size pixels past the letters, the patch stays inside four.
		int Pad = 0;
		for (int i = 0; i < effectCount; ++i)
			if (effects[i].mode == 2 || effects[i].strength > 0)
				Pad = std::max(Pad, effects[i].mode == 2 ? 4 : std::clamp(effects[i].size, 1, 10) + 1);
		if (!Pad) return;
		const int width = rect.right - rect.left + 2 * Pad, height = rect.bottom - rect.top + 2 * Pad;
		if (width <= 2 * Pad || height <= 2 * Pad || width > 4096 || height > 512) return;
#ifdef FLUIDGLASS_LOGS
		const uint64_t shapeStart = Ticks();
#endif

		int left = width, top = height, right = -1, bottom = -1;
		TextMaskCache::Key key{};
		std::wstring_view label;
		RECT bounds{};
		bool cacheable = g_inExplorer && size_t(width) * height <= TextMaskCache::MaxPixels && GetDeviceCaps(dc, TECHNOLOGY) == DT_RASDISPLAY;
		if (cacheable)
		{
			const size_t length = count < 0 ? wcsnlen_s(text, TextMaskCache::MaxLetters + 1) : static_cast<size_t>(count);
			key.font = GetCurrentObject(dc, OBJ_FONT);
			cacheable = length > 0 && length <= TextMaskCache::MaxLetters && key.font &&
				GetObjectW(key.font, sizeof(key.description), &key.description) == sizeof(key.description);
			if (cacheable)
			{
				label = std::wstring_view(text, length);
				key.theme = theme; key.part = part; key.state = state; key.flags = flags;
				key.width = width; key.height = height; key.pad = Pad;
				key.dpiX = GetDeviceCaps(dc, LOGPIXELSX); key.dpiY = GetDeviceCaps(dc, LOGPIXELSY);
				key.layout = GetLayout(dc);
				key.display = TextMaskCache::displayEpoch.load(std::memory_order_relaxed);
				key.generation = TextMaskCache::ThemeEpoch(theme).load(std::memory_order_relaxed);
			}
		}
		if (cacheable && TextMaskCache::Find(key, label, bounds, t_alpha))
		{
			left = bounds.left; top = bounds.top; right = bounds.right; bottom = bounds.bottom;
		}
		else
		{
			// The text once, white, into a clear bitmap: its alpha is the exact shape and place of the letters.
			BITMAPINFO info{};
			info.bmiHeader = { sizeof(BITMAPINFOHEADER), width, -height, 1, 32, BI_RGB };
			void* bits{};
			HBITMAP bitmap = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
			if (!bitmap) return;
			HDC memory = CreateCompatibleDC(dc);
			if (!memory) { DeleteObject(bitmap); return; }
			const HGDIOBJ oldBitmap = SelectObject(memory, bitmap);
			const HGDIOBJ oldFont = SelectObject(memory, GetCurrentObject(dc, OBJ_FONT));
			RECT local{ Pad, Pad, width - Pad, height - Pad };
			DTTOPTS options{ sizeof(options) };
			options.dwFlags = DTT_TEXTCOLOR | DTT_COMPOSITED;
			options.crText = RGB(255, 255, 255);
			const HRESULT raster = g_drawThemeTextEx(theme, memory, part, state, text, count, flags & ~(DT_CALCRECT | DT_MODIFYSTRING), &local, &options);
			GdiFlush();
			t_alpha.resize(static_cast<size_t>(width) * height);
			const auto* pixels = static_cast<const DWORD*>(bits);
			for (int y = 0; y < height; ++y)
				for (int x = 0; x < width; ++x)
				{
					const DWORD p = pixels[y * width + x];
					const BYTE a = static_cast<BYTE>(std::max({ p >> 24, (p >> 16) & 0xFF, (p >> 8) & 0xFF, p & 0xFF }));
					t_alpha[static_cast<size_t>(y) * width + x] = a;
					if (a > 16) { left = std::min(left, x); right = std::max(right, x); top = std::min(top, y); bottom = std::max(bottom, y); }
				}
			SelectObject(memory, oldFont);
			SelectObject(memory, oldBitmap);
			DeleteDC(memory);
			DeleteObject(bitmap);
			if (cacheable && SUCCEEDED(raster) && right >= 0)
				TextMaskCache::Store(key, label, { left, top, right, bottom }, t_alpha);
		}
#ifdef FLUIDGLASS_LOGS
		t_stats.mask += Ticks() - shapeStart;
		t_stats.area += static_cast<uint64_t>(width) * height;
#endif
		if (right < 0) return;

		// Only the letters and what the effects reach past them are worked on. Pad covers the reach, two more pixels
		// cover the patch's soft edge and the faint pixels the box test left out.
		const int margin = Pad + 2;
		const int cx = std::max(0, left - margin), cy = std::max(0, top - margin);
		const int cw = std::min(width, right + margin + 1) - cx, ch = std::min(height, bottom + margin + 1) - cy;
		const size_t cells = static_cast<size_t>(cw) * ch;
		t_shape.resize(cells);
		for (int y = 0; y < ch; ++y) memcpy(&t_shape[static_cast<size_t>(y) * cw], &t_alpha[static_cast<size_t>(cy + y) * width + cx], cw);
		left -= cx; right -= cx; top -= cy; bottom -= cy;
#ifdef FLUIDGLASS_LOGS
		t_stats.worked += cells;
#endif
		t_pixels.assign(cells, 0);

		static std::atomic<unsigned> s_logged{};
		for (int i = 0; i < effectCount; ++i)
		{
			const TextEffect& effect = effects[i];
			const int mode = effect.mode, strength = effect.strength, size = std::clamp(effect.size, 1, 10);
			if (mode != 2 && strength <= 0) continue;
			t_work.assign(t_shape.begin(), t_shape.end());
			t_grown.resize(cells);
			if (mode == 1)
			{
				// Halo: the letters grown by a third of the size, then softened over the rest with two box blurs.
				// Size 3 is one pixel grown and two softened. Larger sizes give the wide soft cloud of the Windows 7 glow.
				const int grow = std::max(1, size / 3), soft = size - grow;
				const int r1 = (soft + 1) / 2, r2 = soft - r1;
				for (int y = 0; y < ch; ++y)
					for (int x = 0; x < cw; ++x)
					{
						BYTE m = 0;
						for (int k = -grow; k <= grow; ++k) m = std::max(m, t_work[static_cast<size_t>(y) * cw + std::clamp(x + k, 0, cw - 1)]);
						t_grown[static_cast<size_t>(y) * cw + x] = m;
					}
				for (int y = 0; y < ch; ++y)
					for (int x = 0; x < cw; ++x)
					{
						BYTE m = 0;
						for (int k = -grow; k <= grow; ++k) m = std::max(m, t_grown[static_cast<size_t>(std::clamp(y + k, 0, ch - 1)) * cw + x]);
						t_work[static_cast<size_t>(y) * cw + x] = m;
					}
				if (r1) Blur(t_work, cw, ch, r1);
				if (r2) Blur(t_work, cw, ch, r2);
				// A wider blur spreads the same white thinner, so the gain rises from 2 at size 3 to 4 at size 6.
				const int gain3 = std::clamp(2 * size, 6, 12);
				for (BYTE& a : t_work) a = static_cast<BYTE>(std::min(255, a * gain3 / 3) * strength / 100);
			}
			else if (mode == 5 || mode == 6)
			{
				// Only the exposed edge of the native glyph mask contributes: under the letters for 5, above them for 6.
				const size_t row = static_cast<size_t>(cw);
				for (size_t c = 0; c < cells; ++c)
				{
					const int neighbour = mode == 5 ? (c >= row ? t_shape[c - row] : 0) : (c + row < cells ? t_shape[c + row] : 0);
					t_work[c] = Engraving::Edge(neighbour, t_shape[c], strength);
				}
			}
			else if (mode == 7)
			{
				// Rim: the same exposed edge from all eight neighbours, the diagonal ones at 150/256, so every side of
				// the letters gets it.
				for (int y = 0; y < ch; ++y)
					for (int x = 0; x < cw; ++x)
					{
						int neighbour = 0;
						for (int dy = -1; dy <= 1; ++dy)
							for (int dx = -1; dx <= 1; ++dx)
							{
								const int sx = x + dx, sy = y + dy;
								if ((!dx && !dy) || sx < 0 || sy < 0 || sx >= cw || sy >= ch) continue;
								const int covered = t_shape[static_cast<size_t>(sy) * cw + sx];
								neighbour = std::max(neighbour, dx && dy ? covered * 150 >> 8 : covered);
							}
						const size_t c = static_cast<size_t>(y) * cw + x;
						t_work[c] = Engraving::Edge(neighbour, t_shape[c], strength);
					}
			}
			else if (mode == 3)
			{
				// Outline: the letters grown by size pixels with a round, anti-aliased edge and no blur, like an outside
				// stroke. The text drawn on top covers the inside, so only the rim shows.
				const auto& taps = OutlineTaps(size);
				for (int y = 0; y < ch; ++y)
					for (int x = 0; x < cw; ++x)
					{
						int m = 0;
						for (const auto& tap : taps)
						{
							const int sx = x + tap.dx, sy = y + tap.dy;
							if (sx < 0 || sy < 0 || sx >= cw || sy >= ch) continue;
							m = std::max(m, t_shape[static_cast<size_t>(sy) * cw + sx] * tap.weight >> 8);
						}
						t_work[static_cast<size_t>(y) * cw + x] = static_cast<BYTE>(std::min(255, m) * strength / 100);
					}
			}
			else
			{
				// Frosted patch: a rounded rectangle around the text, 60 % white, with a one pixel soft edge.
				const float x0 = left - 3.0f, x1 = right + 4.0f, y0 = top - 1.0f, y1 = bottom + 2.0f, radius = 4.0f;
				for (int y = 0; y < ch; ++y)
					for (int x = 0; x < cw; ++x)
					{
						const float px = x + 0.5f, py = y + 0.5f;
						const float qx = std::max(std::max(x0 + radius - px, px - (x1 - radius)), 0.0f);
						const float qy = std::max(std::max(y0 + radius - py, py - (y1 - radius)), 0.0f);
						const float outside = std::sqrt(qx * qx + qy * qy) - radius;
						const float cover = std::clamp(0.5f - outside, 0.0f, 1.0f);
						t_work[static_cast<size_t>(y) * cw + x] = static_cast<BYTE>(std::lround(cover * 153));
					}
			}

			// This effect over the ones before it, premultiplied.
			const COLORREF ink = mode == 2 ? RGB(255, 255, 255) : effect.ink;
			const DWORD r = GetRValue(ink), g = GetGValue(ink), b = GetBValue(ink);
			for (size_t c = 0; c < cells; ++c)
			{
				const DWORD a = t_work[c];
				if (!a) continue;
				const DWORD under = t_pixels[c], keep = 255 - a;
				const DWORD oa = a + (((under >> 24) * keep + 127) / 255);
				const DWORD orr = (r * a + 127) / 255 + ((((under >> 16) & 0xFF) * keep + 127) / 255);
				const DWORD og = (g * a + 127) / 255 + ((((under >> 8) & 0xFF) * keep + 127) / 255);
				const DWORD ob = (b * a + 127) / 255 + (((under & 0xFF) * keep + 127) / 255);
				t_pixels[c] = (std::min<DWORD>(oa, 255) << 24) | (std::min<DWORD>(orr, 255) << 16) | (std::min<DWORD>(og, 255) << 8) | std::min<DWORD>(ob, 255);
			}

			// Each kind is logged the first time only. A bit per kind, so glow and outline drawn in turn stay quiet.
			const int kind = mode == 1 && ink != RGB(255, 255, 255) ? 4 : mode;
			const unsigned bit = 1u << kind;
			if (!(s_logged.fetch_or(bit) & bit))
				Log(kind == 7 ? L"text engraving: first rim drawn" : kind == 5 ? L"text engraving: first lower edge drawn" : kind == 4 ? L"text glow: first glow drawn" : kind == 3 ? L"text outline: first outline drawn" : kind == 1 ? L"grey text: first halo drawn" : L"grey text: first frosted patch drawn");
		}

		const RECT place{ rect.left - Pad + cx, rect.top - Pad + cy, rect.left - Pad + cx + cw, rect.top - Pad + cy + ch };
		// Under a paint buffer the target's clip is the list's own visible area, which leaves out the column header bar
		// over a scrolled list. Widening it there brought back the effect of the row hidden under the header, as a dark
		// ghost of its text. Only a direct draw is widened.
		const bool direct = blendDc == dc;
#ifdef FLUIDGLASS_LOGS
		if (!direct)
		{
			// Which clip the target carries, against the text: the first few times only.
			static std::atomic<int> s_clipLines{};
			if (s_clipLines.fetch_add(1) < 12)
			{
				RECT box{};
				const int kind = GetClipBox(blendDc, &box);
				wchar_t line[200];
				swprintf_s(line, L"effect under buffer: clip %ld,%ld-%ld,%ld kind %d, text %ld,%ld-%ld,%ld", box.left, box.top, box.right, box.bottom, kind,
					rect.left, rect.top, rect.right, rect.bottom);
				Log(line);
			}
		}
#endif
		WiderClip clip{ blendDc, place, direct };
		BlendPixels(blendDc, place.left, place.top, t_pixels, cw, ch);
	}

	HRESULT WINAPI DrawThemeTextExHook(HTHEME theme, HDC dc, int part, int state, LPCWSTR text, int count, DWORD flags, LPRECT rect, const DTTOPTS* options)
	{
		void* caller = _ReturnAddress();
#ifdef FLUIDGLASS_LOGS
		ProbeScope scope;	// held across the drawing below, so the calls it makes inside uxtheme are not logged again
		if (scope.outer) ProbeDrawThemeTextEx(caller, theme, dc, part, state, text, count, flags, rect, options);
#endif
		const int mode = g_grayText;
		const bool light = g_light;
		const DWORD custom = g_textColor[light ? 1 : 0], second = g_secondColor[light ? 1 : 0];
		const bool halo = mode && g_enabled && light;
		const int glowStrength = g_glowStrength;
		const bool glow = !light && glowStrength > 0 && g_enabled;
		const int outlineStrength = g_outlineStrength;
		const bool outline = !light && outlineStrength > 0 && g_enabled;
		const int outlineLightStrength = g_outlineLightStrength;
		const int engraved = g_engraved;
		const bool outlineLight = light && outlineLightStrength > 0 && g_enabled;
		const bool recolor = (custom || second) && (g_inExplorer || g_enabled);
		if ((engraved || halo || glow || outline || outlineLight || recolor) && rect && dc && text && !(flags & DT_CALCRECT) && options)
		{
			if (!g_dui) g_dui = GetModuleHandleW(L"DUI70.dll");
			if (!g_blurMica) g_blurMica = GetModuleHandleW(L"ExplorerBlurMica.dll");
			const bool fromBlurMica = InModule(caller, g_blurMica);
			if (fromBlurMica || InModule(caller, g_dui))
			{
				// Without DTT_TEXTCOLOR the text takes the theme's colour, as the navigation pane does on hover.
				COLORREF color = options->crText;
				bool known = (options->dwFlags & DTT_TEXTCOLOR) != 0;
				if (!known) known = SUCCEEDED(GetThemeColor(theme, part, state, TMT_TEXTCOLOR, &color));
				DTTOPTS changed{};
				bool replaced{};
				const bool header = known && IsColumnHeaderInk(color, light);
				const DWORD user = recolor && known && (header || IsPlainText(color, light)) ? (!header && IsPrimaryText(color, light) ? custom : second) : 0;
				if (user)
				{
					// A copy, so the caller's options stay as they were. Older callers pass a shorter structure.
					const UINT size = std::min<UINT>(options->dwSize, sizeof(changed));
					memcpy(&changed, options, size);
					changed.dwSize = size;
					changed.dwFlags |= DTT_TEXTCOLOR;
					changed.crText = user & 0xFFFFFF;
					color = changed.crText;
					replaced = true;
				}
				TextEffect effects[2]{};
				int effectCount = 0;
				// Engraved text in light mode: a one-pixel edge under the letters, white under dark ink.
				if (engraved >= 2 && known && (replaced || header || IsPlainText(color, light)))
				{
					const bool dark = Engraving::LightEdge(GetRValue(color), GetGValue(color), GetBValue(color));
					if (engraved == 3)
					{
						// Etched with a rim: the rim goes lowest, light around dark ink and a shadow around light ink. Over it
						// stays the one edge of the cut that differs from the rim, the shadow above or the light below.
						effects[effectCount++] = { 7, Engraving::RingStrength(dark), 1, dark ? RGB(255, 255, 255) : RGB(0, 0, 0) };
						effects[effectCount++] = dark ? TextEffect{ 6, Engraving::UpperStrength(dark), 1, RGB(0, 0, 0) }
							: TextEffect{ 5, Engraving::LowerStrength(dark, light), 1, RGB(255, 255, 255) };
					}
					else
					{
						effects[effectCount++] = { 6, Engraving::UpperStrength(dark), 1, RGB(0, 0, 0) };
						effects[effectCount++] = { 5, Engraving::LowerStrength(dark, light), 1, RGB(255, 255, 255) };
					}
				}
				else if (engraved && light && known && (replaced || header || IsPlainText(color, true)))
				{
					const bool dark = Engraving::LightEdge(GetRValue(color), GetGValue(color), GetBValue(color));
					effects[effectCount++] = { 5, Engraving::Strength, 1, dark ? RGB(255, 255, 255) : RGB(0, 0, 0) };
				}
				// Light mode: a soft white halo, a crisp white outline, or both, behind the dark text. The halo goes lowest.
				else if ((halo || outlineLight) && known && (replaced ? IsDarkInk(color) : header || IsNeutralDark(color)))
				{
					if (halo) effects[effectCount++] = { mode, g_grayStrength, g_graySize, RGB(255, 255, 255) };
					if (outlineLight) effects[effectCount++] = { 3, outlineLightStrength, g_outlineLightSize, RGB(255, 255, 255) };
				}
				// Engraved text in dark mode: the edge sits above the letters, black over light ink, like a cut in the glass.
				else if (engraved && !light && known && (replaced || IsPlainText(color, false)))
				{
					const bool dark = Engraving::LightEdge(GetRValue(color), GetGValue(color), GetBValue(color));
					effects[effectCount++] = { 6, Engraving::Strength, 1, dark ? RGB(255, 255, 255) : RGB(0, 0, 0) };
				}
				// Dark mode: the light text, or a colour the user picked, glows in its own colour like neon, and a black
				// outline under the letters keeps it readable over bright backdrops. The glow goes under the outline.
				else if ((glow || outline) && known && (replaced || IsPlainText(color, false)))
				{
					if (glow) effects[effectCount++] = { 1, glowStrength, g_glowSize, color & 0xFFFFFF };
					if (outline) effects[effectCount++] = { 3, outlineStrength, g_outlineSize, RGB(0, 0, 0) };
				}
				if (effectCount)
				{
#ifdef FLUIDGLASS_LOGS
					const uint64_t start = Ticks();
#endif
					HDC under = TargetUnder(dc);
					DrawTextEffects(theme, dc, under ? under : dc, part, state, text, count, flags, *rect, effects, effectCount);
#ifdef FLUIDGLASS_LOGS
					const uint64_t drawn = Ticks();
					EffectKey(text, count, *rect, effects[0].mode | effectCount << 4);
					const HRESULT result = g_drawThemeTextEx(theme, dc, part, state, text, count, flags, rect, replaced ? &changed : options);
					EffectDrawn(drawn - start, Ticks() - drawn);
					return result;
#endif
				}
				if (replaced) return g_drawThemeTextEx(theme, dc, part, state, text, count, flags, rect, &changed);
			}
		}
		return g_drawThemeTextEx(theme, dc, part, state, text, count, flags, rect, options);
	}

	// When a folder window is restored from the taskbar, or opened, Windows hands it a new surface filled with one
	// flat colour (white in light mode, near black in dark mode). Explorer only paints over it about 200 ms later,
	// so the glass shows a white sheet until then. The surface is written between messages, while the window is
	// still cloaked, so the window proc checks it around every message for a short while and paints it black,
	// which is clear glass, the same as Explorer's own erase. Only a surface that is one flat colour at three
	// spread points is painted, so content Explorer has already drawn is never wiped.
	constexpr UINT_PTR kFillId = 0x46474C46;	// 'FGLF'
	constexpr wchar_t kFillUntil[] = L"FluidGlassFillUntil";	// tick count until which the surface is watched
	constexpr wchar_t kFillMinimized[] = L"FluidGlassFillMinimized";
	constexpr ULONGLONG kFillOpenMs = 1500, kFillRestoreMs = 500;

	void ArmFill(HWND window, ULONGLONG span)
	{
		if (g_enabled && g_explorerFill) SetPropW(window, kFillUntil, reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(GetTickCount64() + span)));
	}

	void FillIfBlank(HWND window)
	{
		const auto until = reinterpret_cast<ULONG_PTR>(GetPropW(window, kFillUntil));
		if (!until) return;
		if (GetTickCount64() > until || !g_enabled || !g_explorerFill)
		{
			RemovePropW(window, kFillUntil);
			return;
		}
		RECT client{};
		if (IsIconic(window) || !GetClientRect(window, &client) || client.right < 16 || client.bottom < 16) return;
		// No DCX_CLIPCHILDREN: the blank surface is shared with the children, and they have not painted yet.
		const HDC dc = GetDCEx(window, nullptr, DCX_CACHE);
		if (!dc) return;
		const COLORREF a = GetPixel(dc, client.right / 2, client.bottom * 3 / 4);
		const COLORREF b = GetPixel(dc, client.right / 4, client.bottom / 2);
		const COLORREF c = GetPixel(dc, client.right * 3 / 4, client.bottom * 9 / 10);
		const bool blank = a != CLR_INVALID && a != RGB(0, 0, 0) && a == b && a == c;
		if (blank) FillRect(dc, &client, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
		ReleaseDC(window, dc);
#ifdef FLUIDGLASS_LOGS
		if (blank)
		{
			wchar_t line[64];
			swprintf_s(line, L"fill %p over %06lX", window, static_cast<unsigned long>(a));
			Log(line);
		}
#endif
	}

	LRESULT CALLBACK FillProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR id, DWORD_PTR)
	{
		switch (message)
		{
		case WM_THEMECHANGED:
		case WM_SETTINGCHANGE:
		case WM_FONTCHANGE:
		case WM_DPICHANGED:
			TextMaskCache::displayEpoch.fetch_add(1, std::memory_order_relaxed);
			break;
		case WM_SIZE:
			if (wParam == SIZE_MINIMIZED) SetPropW(window, kFillMinimized, reinterpret_cast<HANDLE>(1));
			else ExplorerMotion::AfterResize(window);
			break;
		case WM_SYSCOMMAND:
			if ((wParam & 0xFFF0) == SC_MINIMIZE)
			{
				// The glass minimize takes over here. The default handling would call ShowWindow on this thread, so that
				// call is not looked at again.
				ExplorerMotion::BeforeMinimize(window);
				ExplorerMotion::MinimizingInSubclass(true);
				FillIfBlank(window);
				const LRESULT result = DefSubclassProc(window, message, wParam, lParam);
				ExplorerMotion::MinimizingInSubclass(false);
				FillIfBlank(window);
				return result;
			}
			if ((wParam & 0xFFF0) == SC_CLOSE)
			{
				ExplorerMotion::BeforeClose(window);
			}
			break;
		case WM_QUERYOPEN:
		{
			// Only a restore the window agrees to.
			const LRESULT result = DefSubclassProc(window, message, wParam, lParam);
			if (result) ExplorerMotion::BeforeRestore(window);
			return result;
		}
		case WM_CLOSE:
			ExplorerMotion::BeforeClose(window);
			break;
		case WM_WINDOWPOSCHANGING:
			// A hidden folder window about to show opens out of a seam.
			if (lParam && (reinterpret_cast<const WINDOWPOS*>(lParam)->flags & SWP_SHOWWINDOW) && !IsWindowVisible(window))
				ExplorerMotion::BeforeOpen(window);
			// The first resize after a minimize is the restore.
			if (GetPropW(window, kFillMinimized) && lParam && !(reinterpret_cast<const WINDOWPOS*>(lParam)->flags & SWP_NOSIZE))
			{
				RemovePropW(window, kFillMinimized);
				ArmFill(window, kFillRestoreMs);
			}
			break;
		case WM_NCDESTROY:
			RemovePropW(window, kFillUntil);
			RemovePropW(window, kFillMinimized);
			ExplorerMotion::Forget(window);
			RemoveWindowSubclass(window, FillProc, id);
			return DefSubclassProc(window, message, wParam, lParam);
		}
		FillIfBlank(window);
		const LRESULT result = DefSubclassProc(window, message, wParam, lParam);
		FillIfBlank(window);
		return result;
	}

	// A wallpaper change sends WM_SETTINGCHANGE "WindowsThemeElement". About 330 ms later the navigation pane's tree
	// is given a light background (white in light mode, the theme's grey in dark mode), and 20-150 ms after that it
	// is set back to black. The tree paints once in between, so the glass flashes white over the whole pane. While
	// the tree is black, a change to another colour is held back for a moment. If black comes back first, the change
	// is dropped and nothing paints. A colour that stays is applied when the hold ends, so a real change still lands.
	// Reads return the held colour, so whoever restores black still sees the colour it has to replace.
	constexpr UINT_PTR kTreeId = 0x46474254;	// 'FGBT', the subclass and its hold timer
	constexpr wchar_t kTreeHeld[] = L"FluidGlassTreeHeld";	// the colour held back, never 0 because black is not held
	constexpr UINT kTreeHoldMs = 600;

	COLORREF TreeHeld(HWND tree)
	{
		return static_cast<COLORREF>(reinterpret_cast<ULONG_PTR>(GetPropW(tree, kTreeHeld)));
	}

	LRESULT CALLBACK TreeProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR id, DWORD_PTR)
	{
		switch (message)
		{
		case TVM_SETBKCOLOR:
		{
			const auto wanted = static_cast<COLORREF>(lParam);
			if (const COLORREF held = TreeHeld(window))
			{
				if (wanted == RGB(0, 0, 0))
				{
					KillTimer(window, kTreeId);
					RemovePropW(window, kTreeHeld);
#ifdef FLUIDGLASS_LOGS
					wchar_t line[64];
					swprintf_s(line, L"tree %p kept black, dropped %06lX", window, static_cast<unsigned long>(held));
					Log(line);
#endif
				}
				else SetPropW(window, kTreeHeld, reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(wanted)));
				return held;
			}
			if (wanted != RGB(0, 0, 0) && g_enabled && g_explorerFill &&
				static_cast<COLORREF>(DefSubclassProc(window, TVM_GETBKCOLOR, 0, 0)) == RGB(0, 0, 0) && SetTimer(window, kTreeId, kTreeHoldMs, nullptr))
			{
				SetPropW(window, kTreeHeld, reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(wanted)));
#ifdef FLUIDGLASS_LOGS
				wchar_t line[48];
				swprintf_s(line, L"tree %p held %06lX", window, static_cast<unsigned long>(wanted));
				Log(line);
#endif
				return RGB(0, 0, 0);
			}
			break;
		}
		case TVM_GETBKCOLOR:
			if (const COLORREF held = TreeHeld(window)) return held;
			break;
		case WM_TIMER:
			if (wParam != kTreeId) break;
			KillTimer(window, kTreeId);
			if (const COLORREF held = TreeHeld(window))
			{
				RemovePropW(window, kTreeHeld);
				DefSubclassProc(window, TVM_SETBKCOLOR, 0, static_cast<LPARAM>(held));
#ifdef FLUIDGLASS_LOGS
				wchar_t line[48];
				swprintf_s(line, L"tree %p applied %06lX", window, static_cast<unsigned long>(held));
				Log(line);
#endif
			}
			return 0;
		case WM_NCDESTROY:
			KillTimer(window, kTreeId);
			RemovePropW(window, kTreeHeld);
			RemoveWindowSubclass(window, TreeProc, id);
			break;
		}
		return DefSubclassProc(window, message, wParam, lParam);
	}

	// Only on the tree's own thread: a subclass set from another thread does not take.
	void WatchTree(HWND window)
	{
		wchar_t name[32]{};
		DWORD_PTR data{};
		if (GetWindowThreadProcessId(window, nullptr) != GetCurrentThreadId() || !GetClassNameW(window, name, ARRAYSIZE(name)) ||
			wcscmp(name, L"SysTreeView32") || GetWindowSubclass(window, TreeProc, kTreeId, &data)) return;
		SetWindowSubclass(window, TreeProc, kTreeId, 0);
	}

	BOOL CALLBACK WatchTreeChild(HWND window, LPARAM)
	{
		WatchTree(window);
		return TRUE;
	}

	// Runs on the window's own thread, from the in-context create event. A window that was open before we loaded is
	// watched from the first part it creates, a new one from its creation.
	void WatchFill(HWND root, bool created)
	{
		if (GetWindowThreadProcessId(root, nullptr) != GetCurrentThreadId()) return;
		DWORD_PTR data{};
		if (!GetWindowSubclass(root, FillProc, kFillId, &data))
		{
			if (!SetWindowSubclass(root, FillProc, kFillId, 0)) return;
			if (IsIconic(root)) SetPropW(root, kFillMinimized, reinterpret_cast<HANDLE>(1));
			// A window open before we loaded already has its navigation tree.
			EnumChildWindows(root, WatchTreeChild, 0);
		}
		// A new folder window creates its parts before its own create event arrives, so the first event seen is
		// often a part's. A window not shown yet is still opening: arm it from that first sight.
		if (created || !IsWindowVisible(root)) ArmFill(root, kFillOpenMs);
	}

	// A folder window shows long before it asks DWM for its backdrop: about 0.6 s on the first open after a reboot.
	// Until then it is a plain window, erased grey with a black band on top, and the glass only takes over after.
	// Asking for the backdrop as soon as its first part exists makes it glass from its first frame. Black paints as
	// clear glass and grey as a lighter haze, so the class erases black.
	void CALLBACK FolderFocusEvent(HWINEVENTHOOK, DWORD, HWND window, LONG, LONG, DWORD, DWORD)
	{
		if (!window) return;
		const HWND root = GetAncestor(window, GA_ROOT);
		wchar_t name[32]{};
		if (!root || !GetClassNameW(root, name, ARRAYSIZE(name)) || wcscmp(name, L"CabinetWClass")) return;
		WatchFill(root, false);
	}

	void CALLBACK FolderEvent(HWINEVENTHOOK hook, DWORD event, HWND window, LONG object, LONG child, DWORD thread, DWORD time)
	{
#ifdef FLUIDGLASS_LOGS
		TraceEvent(hook, event, window, object, child, thread, time);
#endif
		if (event != EVENT_OBJECT_CREATE || object != OBJID_WINDOW || !window) return;
		const HWND root = GetAncestor(window, GA_ROOT);
		wchar_t name[32]{};
		if (!root || !GetClassNameW(root, name, ARRAYSIZE(name)) || wcscmp(name, L"CabinetWClass")) return;
		WatchFill(root, window == root);
		if (window != root) WatchTree(window);
		DWM_SYSTEMBACKDROP_TYPE backdrop{};
		if (SUCCEEDED(DwmGetWindowAttribute(root, DWMWA_SYSTEMBACKDROP_TYPE, &backdrop, sizeof(backdrop))) && backdrop >= DWMSBT_MAINWINDOW) return;
		backdrop = DWMSBT_MAINWINDOW;
		DwmSetWindowAttribute(root, DWMWA_SYSTEMBACKDROP_TYPE, &backdrop, sizeof(backdrop));
		const MARGINS sheet{ -1, -1, -1, -1 };
		DwmExtendFrameIntoClientArea(root, &sheet);
		// Explorer can register the class again later, with its grey brush, so this is checked for every window.
		const auto black = reinterpret_cast<LONG_PTR>(GetStockObject(BLACK_BRUSH));
		if (GetClassLongPtrW(root, GCLP_HBRBACKGROUND) != black) SetClassLongPtrW(root, GCLP_HBRBACKGROUND, black);
	}

	HTHEME Remember(HTHEME theme, HWND window, LPCWSTR classList)
	{
		if (!theme || !classList) return theme;
#ifdef FLUIDGLASS_LOGS
		TraceTheme(theme, window, classList);
		ProbeName(theme, classList);
#endif
		Kind kind = Kind::Other;
		if (!_wcsicmp(classList, L"ItemsView::ListView")) kind = Kind::Items;
		else if (!_wcsicmp(classList, L"ItemsView")) kind = Kind::Focus;
		else if (!_wcsicmp(classList, L"TreeView") || !_wcsicmp(classList, L"Explorer::TreeView")) kind = Kind::Tree;
		else if (!_wcsicmp(classList, L"Tooltip")) kind = Kind::Tooltip;
		// Our dark base under the desktop's dark tooltip text left it grey on black. Such a tooltip keeps its own face.
		bool darkText = false;
		COLORREF text{};
		if (kind == Kind::Tooltip && SUCCEEDED(GetThemeColor(theme, TTP_STANDARD, TTSS_NORMAL, TMT_TEXTCOLOR, &text)))
		{
			darkText = GetRValue(text) * 299 + GetGValue(text) * 587 + GetBValue(text) * 114 < 128 * 1000;
#ifdef FLUIDGLASS_LOGS
			wchar_t line[96];
			swprintf_s(line, L"tooltip theme text %06lX, %s", static_cast<unsigned long>(text), darkText ? L"dark" : L"light");
			Log(line);
#endif
		}
		std::lock_guard guard{ g_lock };
		if (kind == Kind::Other) g_themes.erase(theme);
		else g_themes[theme] = { kind, window, darkText };
		return theme;
	}

	HTHEME WINAPI OpenThemeDataHook(HWND window, LPCWSTR classList) { return Remember(g_openThemeData(window, classList), window, classList); }
	HTHEME WINAPI OpenThemeDataForDpiHook(HWND window, LPCWSTR classList, UINT dpi) { return Remember(g_openThemeDataForDpi(window, classList, dpi), window, classList); }
	HTHEME WINAPI OpenThemeDataExHook(HWND window, LPCWSTR classList, DWORD flags) { return Remember(g_openThemeDataEx(window, classList, flags), window, classList); }

	HRESULT WINAPI CloseThemeDataHook(HTHEME theme)
	{
		{
			std::lock_guard guard{ g_lock };
			g_themes.erase(theme);
		}
		TextMaskCache::ThemeEpoch(theme).fetch_add(1, std::memory_order_relaxed);
		return g_closeThemeData(theme);
	}

	// The look, in 0..1 alpha: a black fill, a tint of the accent color over it, a white rim brighter at the top,
	// and a white sheen fading down to the middle.
	struct Look
	{
		float fill, rimTop, rimBottom, sheen, tint;
	};

	// By theme state: 2 hot, 3 selected, 5 selected in an unfocused window, 6 selected and hot. Slot 1 is the keyboard
	// focus outline of the folder view (ItemsView part 3), a rim without fill. Slot 4 is the plain tooltip, drawn over
	// an opaque base of TipBase grey. Tuned by eye on the dark theme over Fluid Glass. In light mode the fill turns
	// white and the rim dark at LightRim of its strength, over a TipBaseLight grey for tooltips.
	constexpr Look Looks[7]{ {}, { 0.0f, 0.55f, 0.20f, 0.0f, 0.0f }, { 0.45f, 0.85f, 0.30f, 0.18f, 0.12f }, { 0.55f, 1.0f, 0.35f, 0.25f, 0.30f },
		{ 0.0f, 0.45f, 0.12f, 0.10f, 0.08f }, { 0.45f, 0.70f, 0.25f, 0.15f, 0.15f }, { 0.60f, 1.0f, 0.40f, 0.30f, 0.35f } };
	constexpr float Radius = 8, TipBase = 0.13f, TipBaseLight = 0.96f, LightRim = 0.3f;

	bool LookFor(Kind kind, int part, int state, Look& look)
	{
		if (kind == Kind::Tooltip)
		{
			if (part != TTP_STANDARD) return false;
			state = 4;
		}
		else if (kind == Kind::Focus)
		{
			if (part != 3) return false;
			state = 1;
		}
		else
		{
			const bool item = (kind == Kind::Items && part == LVP_LISTITEM) || (kind == Kind::Tree && part == TVP_TREEITEM);
			if (!item || (state != 2 && state != 3 && state != 5 && state != 6)) return false;
		}
		look = Looks[state];
		return true;
	}

	// Signed distance from a point to a rounded rectangle, negative inside.
	float RoundedDistance(float x, float y, float left, float top, float right, float bottom, float radius)
	{
		const float cx = (left + right) / 2, cy = (top + bottom) / 2;
		const float hx = (right - left) / 2 - radius, hy = (bottom - top) / 2 - radius;
		const float qx = std::fabs(x - cx) - hx, qy = std::fabs(y - cy) - hy;
		const float ox = std::max(qx, 0.0f), oy = std::max(qy, 0.0f);
		return std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.0f) - radius;
	}

	// Paints the glass into a premultiplied 32-bit DIB the size of the item, then blends it onto the DC with
	// AlphaBlend, which works on any target and keeps its alpha. The DC's own clipping still applies.
	// (Explorer's buffers are not always DIBs, so drawing into their bits directly fell back too often.)
	bool DrawGlass(HDC dc, const RECT& rect, const RECT* clip, HWND window, const Look& look)
	{
		const LONG width = rect.right - rect.left, height = rect.bottom - rect.top;
		if (width <= 0 || height <= 0) return true;

		BITMAPINFO info{};
		info.bmiHeader = { sizeof(BITMAPINFOHEADER), width, -height, 1, 32, BI_RGB };
		void* bits{};
		const HBITMAP bitmap = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
		if (!bitmap) return false;

		// Rounded like the window corners: 8 px at 100 percent, scaled with the window's DPI.
		const UINT dpi = window ? GetDpiForWindow(window) : 96;
		const float scale = (dpi ? dpi : 96) / 96.0f;
		const float radius = std::min(Radius * scale, std::min(static_cast<float>(width), static_cast<float>(height)) / 2);
		const float rimWidth = std::max(1.0f, scale);
		float accent[3];
		{
			std::lock_guard guard{ g_lock };
			std::copy(std::begin(g_accent), std::end(g_accent), accent);
		}

		const bool light = g_light;
		const float fillShade = light ? 255.0f : 0.0f, rimShade = light ? 0.0f : 255.0f, rimStrength = light ? LightRim : 1.0f;

		auto* pixels = static_cast<BYTE*>(bits);
		for (LONG y = 0; y < height; ++y)
		{
			const float py = y + 0.5f;
			const float rimAlpha = (look.rimTop + (look.rimBottom - look.rimTop) * (py / height)) * rimStrength;
			for (LONG x = 0; x < width; ++x)
			{
				const float d = RoundedDistance(x + 0.5f, py, 0, 0, static_cast<float>(width), static_cast<float>(height), radius);
				const float inside = std::clamp(0.5f - d, 0.0f, 1.0f);
				const float rim = inside * std::clamp(d + rimWidth + 0.5f, 0.0f, 1.0f) * rimAlpha;
				const float sheen = inside * look.sheen * std::max(0.0f, 1 - py / (height / 2.0f));
				const float tint = inside * look.tint;
				// Fill (black, or white in light mode), the accent tint over it, then the white sheen and the rim over
				// that, premultiplied. BGRA.
				float alpha = inside * look.fill;
				float color[3]{};
				for (float& c : color) c = fillShade * alpha;
				for (int c = 0; c < 3; ++c) color[c] = tint * accent[c] + color[c] * (1 - tint);
				alpha = tint + alpha * (1 - tint);
				for (const auto [layer, shade] : { std::pair{ sheen, 255.0f }, std::pair{ rim, rimShade } })
				{
					for (float& c : color) c = shade * layer + c * (1 - layer);
					alpha = layer + alpha * (1 - layer);
				}
				BYTE* p = pixels + (static_cast<size_t>(y) * width + x) * 4;
				for (int c = 0; c < 3; ++c) p[2 - c] = static_cast<BYTE>(std::lround(color[c]));
				p[3] = static_cast<BYTE>(std::lround(255 * alpha));
			}
		}

		const HDC source = CreateCompatibleDC(dc);
		const HGDIOBJ old = SelectObject(source, bitmap);
		const int saved = SaveDC(dc);
		if (clip) IntersectClipRect(dc, clip->left, clip->top, clip->right, clip->bottom);
		const BLENDFUNCTION blend{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
		const BOOL blended = AlphaBlend(dc, rect.left, rect.top, width, height, source, 0, 0, width, height, blend);
		RestoreDC(dc, saved);
		SelectObject(source, old);
		DeleteDC(source);
		DeleteObject(bitmap);
		return blended != FALSE;
	}

	// Tooltips are their own popup windows and opaque: ask DWM to round the window like Windows 11 does, and lay the
	// dark base the glass is drawn over. The window is the DC's own or, when the tooltip paints through a buffer, the
	// one its tree view or list view owns. Translucent tooltips would lose their text, which GDI draws without alpha.
	void PrepareTooltip(HDC dc, const RECT& rect, const RECT* clip, HWND owner)
	{
		HWND tip = WindowFromDC(dc);
		wchar_t name[32]{};
		if (!tip || !GetClassNameW(tip, name, ARRAYSIZE(name)) || _wcsicmp(name, L"tooltips_class32"))
		{
			tip = nullptr;
			if (owner && GetClassNameW(owner, name, ARRAYSIZE(name)))
			{
				if (!_wcsicmp(name, L"SysTreeView32")) tip = reinterpret_cast<HWND>(SendMessageW(owner, TVM_GETTOOLTIPS, 0, 0));
				else if (!_wcsicmp(name, L"SysListView32")) tip = reinterpret_cast<HWND>(SendMessageW(owner, LVM_GETTOOLTIPS, 0, 0));
			}
		}
		if (tip)
		{
			const DWM_WINDOW_CORNER_PREFERENCE corner = DWMWCP_ROUND;
			DwmSetWindowAttribute(tip, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));
		}
		const BYTE level = static_cast<BYTE>(std::lround(255 * (g_light ? TipBaseLight : TipBase)));
		const int saved = SaveDC(dc);
		if (clip) IntersectClipRect(dc, clip->left, clip->top, clip->right, clip->bottom);
		const HBRUSH base = CreateSolidBrush(RGB(level, level, level));
		FillRect(dc, &rect, base);
		DeleteObject(base);
		RestoreDC(dc, saved);
	}

	bool Replace(HTHEME theme, HDC dc, int part, int state, const RECT* rect, const RECT* clip)
	{
		if (!rect || !g_enabled) return false;
		Theme known{};
		{
			std::lock_guard guard{ g_lock };
			const auto found = g_themes.find(theme);
			if (found == g_themes.end()) return false;
			known = found->second;
		}
		if (known.darkText && !g_light) return false;
		Look look{};
		if (!LookFor(known.kind, part, state, look)) return false;
		if (known.kind == Kind::Tooltip) PrepareTooltip(dc, *rect, clip, known.window);
		return DrawGlass(dc, *rect, clip, known.window, look);
	}

	HRESULT WINAPI DrawThemeBackgroundHook(HTHEME theme, HDC dc, int part, int state, LPCRECT rect, LPCRECT clip)
	{
#ifdef FLUIDGLASS_LOGS
		TraceDraw(theme, dc, part, state, rect);
#endif
		if (Replace(theme, dc, part, state, rect, clip)) return S_OK;
		return g_drawThemeBackground(theme, dc, part, state, rect, clip);
	}

	HRESULT WINAPI DrawThemeBackgroundExHook(HTHEME theme, HDC dc, int part, int state, LPCRECT rect, const DTBGOPTS* options)
	{
#ifdef FLUIDGLASS_LOGS
		TraceDraw(theme, dc, part, state, rect);
#endif
		const RECT* clip = options && (options->dwFlags & DTBG_CLIPRECT) ? &options->rcClip : nullptr;
		if (Replace(theme, dc, part, state, rect, clip)) return S_OK;
		return g_drawThemeBackgroundEx(theme, dc, part, state, rect, options);
	}

	// Explorer uncloaks a folder window just after it shows or restores, from a thread of its own. While a glass
	// animation holds the window cloaked that uncloak is skipped: the animation uncloaks it at its end, and a watchdog
	// on the window's thread after a second at the latest.
	HRESULT WINAPI DwmSetAttributeHook(HWND window, DWORD attribute, LPCVOID value, DWORD size)
	{
		if (attribute == DWMWA_CLOAK && value && size >= sizeof(BOOL) && !*static_cast<const BOOL*>(value) && ExplorerMotion::HoldsCloak(window))
		{
			ExplorerMotion::OnReadyToShow(window);
#ifdef FLUIDGLASS_LOGS
			Trace(window, L"DwmSetWindowAttribute 13 = 0 held for the glass animation");
#endif
			return S_OK;
		}
#ifdef FLUIDGLASS_LOGS
		return DwmSetWindowAttributeHook(window, attribute, value, size);
#else
		return g_dwmSetAttribute(window, attribute, value, size);
#endif
	}

	// The taskbar minimizes a folder window with ShowWindow from its own thread, which the window's subclass never sees
	// as SC_MINIMIZE.
	decltype(&ShowWindow) g_showWindow = ShowWindow;
	decltype(&ShowWindowAsync) g_showWindowAsync = ShowWindowAsync;

	BOOL WINAPI ShowWindowHook(HWND window, int command)
	{
		if (ExplorerMotion::IsMinimizeCommand(command)) ExplorerMotion::BeforeMinimize(window);
		return g_showWindow(window, command);
	}

	BOOL WINAPI ShowWindowAsyncHook(HWND window, int command)
	{
		if (ExplorerMotion::IsMinimizeCommand(command)) ExplorerMotion::BeforeMinimize(window);
		return g_showWindowAsync(window, command);
	}

	// Nothing in here may allocate or write to the log: every other thread is suspended until the commit, and one of them
	// may hold the heap lock. A log line in the -dev builds once left a starting Explorer waiting for itself, without a
	// taskbar.
	HRESULT Hook()
	{
		HRESULT hr = SlimDetoursTransactionBegin();
		if (FAILED(hr)) return hr;
		SlimDetoursAttach(reinterpret_cast<PVOID*>(&g_openThemeData), OpenThemeDataHook);
		SlimDetoursAttach(reinterpret_cast<PVOID*>(&g_openThemeDataForDpi), OpenThemeDataForDpiHook);
		SlimDetoursAttach(reinterpret_cast<PVOID*>(&g_openThemeDataEx), OpenThemeDataExHook);
		SlimDetoursAttach(reinterpret_cast<PVOID*>(&g_closeThemeData), CloseThemeDataHook);
		SlimDetoursAttach(reinterpret_cast<PVOID*>(&g_drawThemeBackground), DrawThemeBackgroundHook);
		SlimDetoursAttach(reinterpret_cast<PVOID*>(&g_drawThemeBackgroundEx), DrawThemeBackgroundExHook);
		if (g_inExplorer)
		{
			SlimDetoursAttach(reinterpret_cast<PVOID*>(&g_drawThemeTextEx), DrawThemeTextExHook);
			SlimDetoursAttach(reinterpret_cast<PVOID*>(&g_beginBufferedPaint), BeginBufferedPaintHook);
			SlimDetoursAttach(reinterpret_cast<PVOID*>(&g_endBufferedPaint), EndBufferedPaintHook);
			SlimDetoursAttach(reinterpret_cast<PVOID*>(&g_showWindow), ShowWindowHook);
			SlimDetoursAttach(reinterpret_cast<PVOID*>(&g_showWindowAsync), ShowWindowAsyncHook);
			SlimDetoursAttach(reinterpret_cast<PVOID*>(&g_dwmSetAttribute), DwmSetAttributeHook);
		}
#ifdef FLUIDGLASS_LOGS
		if (g_inExplorer)
		{
			SlimDetoursAttach(reinterpret_cast<PVOID*>(&g_dwmExtendFrame), DwmExtendFrameHook);
			SlimDetoursAttach(reinterpret_cast<PVOID*>(&g_fillRect), FillRectHook);
			SlimDetoursAttach(reinterpret_cast<PVOID*>(&g_bufferedPaintSetAlpha), BufferedPaintSetAlphaHook);
			SlimDetoursAttach(reinterpret_cast<PVOID*>(&g_getThemeColor), GetThemeColorHook);
			SlimDetoursAttach(reinterpret_cast<PVOID*>(&g_getThemeSysColor), GetThemeSysColorHook);
			SlimDetoursAttach(reinterpret_cast<PVOID*>(&g_drawThemeText), DrawThemeTextHook);
			SlimDetoursAttach(reinterpret_cast<PVOID*>(&g_drawTextW), DrawTextWHook);
			SlimDetoursAttach(reinterpret_cast<PVOID*>(&g_drawTextExW), DrawTextExWHook);
			SlimDetoursAttach(reinterpret_cast<PVOID*>(&g_extTextOutW), ExtTextOutWHook);
			SlimDetoursAttach(reinterpret_cast<PVOID*>(&g_getSysColor), GetSysColorHook);
			SlimDetoursAttach(reinterpret_cast<PVOID*>(&g_setTextColor), SetTextColorHook);
		}
#endif
		return SlimDetoursTransactionCommit();
	}

	// Only the controls whose themes we replace: the folder view and the navigation pane, which also owns its tooltip.
	// A theme change sent to the address bar and toolbars made a dialog's top bar flash light before it went dark again.
	BOOL CALLBACK ThemeChanged(HWND window, LPARAM)
	{
		wchar_t name[32]{};
		if (!GetClassNameW(window, name, ARRAYSIZE(name))) return TRUE;
		if (!wcscmp(name, L"SHELLDLL_DefView") || !wcscmp(name, L"DUIViewWndClassName") || !wcscmp(name, L"DirectUIHWND") || !wcscmp(name, L"SysTreeView32"))
			SendMessageTimeoutW(window, WM_THEMECHANGED, 0, 0, SMTO_ABORTIFHUNG, 1000, nullptr);
		return TRUE;
	}

	// Folder windows and dialogs open before the hooks have their themes already. A theme change makes their folder
	// view and navigation pane open them again, through the hooks. Repaint alone is enough when the effect is turned
	// on or off.
	BOOL CALLBACK RefreshFolder(HWND window, LPARAM rethemeAll)
	{
		wchar_t name[32]{};
		DWORD pid{};
		GetWindowThreadProcessId(window, &pid);
		if (pid != GetCurrentProcessId() || !GetClassNameW(window, name, ARRAYSIZE(name)) || (wcscmp(name, L"CabinetWClass") && wcscmp(name, L"#32770"))) return TRUE;
		if (rethemeAll)
		{
			EnumChildWindows(window, ThemeChanged, 0);
		}
		RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_FRAME);
		return TRUE;
	}

	DWORD ReadSwitchValue(const wchar_t* name, DWORD fallback)
	{
		// The user's own value first, then the standard one the installer wrote for the machine.
		DWORD value = fallback, size = sizeof(value);
		if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM", name, RRF_RT_REG_DWORD, nullptr, &value, &size) != ERROR_SUCCESS)
		{
			size = sizeof(value);
			RegGetValueW(HKEY_LOCAL_MACHINE, L"Software\\Microsoft\\Windows\\DWM", name, RRF_RT_REG_DWORD, nullptr, &value, &size);
		}
		return value;
	}

	bool ReadSwitch(const wchar_t* name, DWORD fallback)
	{
		return ReadSwitchValue(name, fallback) != 0;
	}

	// A user colour: 0x01000000 | COLORREF, or 0 for the system's colour. Anything else counts as unset.
	DWORD ReadColor(const wchar_t* name)
	{
		DWORD value{}, size = sizeof(value);
		if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM", name, RRF_RT_REG_DWORD, nullptr, &value, &size) != ERROR_SUCCESS)
		{
			size = sizeof(value);
			RegGetValueW(HKEY_LOCAL_MACHINE, L"Software\\Microsoft\\Windows\\DWM", name, RRF_RT_REG_DWORD, nullptr, &value, &size);
		}
		return (value & 0xFF000000) == 0x01000000 ? value : 0;
	}

	void ReadSettings()
	{
		const bool enabled = g_inExplorer ? ReadSwitch(L"FluidGlassItems", 1) : ReadSwitch(L"FluidGlassDialogs", 0);
		g_explorerFill = ReadSwitch(L"FluidGlassExplorerFill", 1);
		// With the window droplet on, DWM animates File Explorer's windows like every other app's, and pillhost sends their
		// taskbar ripple (appmotion.h).
		const bool native = OpenGlass::MotionSettings::NativeBuild() && OpenGlass::MotionSettings::AppWindows(ReadSwitchValue)
			&& ReadSwitch(L"FluidGlassAnimProbe", 1);
		ExplorerMotion::SetEnabled(g_inExplorer && !native && ReadSwitch(L"FluidGlassMotion", 1) && OpenGlass::MotionSettings::SystemAllowsMotion());
		DWORD lightTheme{}, size = sizeof(lightTheme);
		RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &lightTheme, &size);
		const bool light = lightTheme != 0;
		HIGHCONTRASTW contrast{ sizeof(contrast) };
		const bool highContrast = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) && (contrast.dwFlags & HCF_HIGHCONTRASTON);
		g_observePane = g_inExplorer && light && !highContrast && ReadSwitch(L"FluidGlassExplorerClearPane", 0) &&
			ReadSwitch(L"FluidGlassShadowLift", 0) && ReadSwitch(L"FluidGlass", 0);
		const bool lightChanged = g_light.exchange(light) != light;
		DWORD grayText = 1, grayTextSize = sizeof(grayText);
		if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM", L"FluidGlassGrayText", RRF_RT_REG_DWORD, nullptr, &grayText, &grayTextSize) != ERROR_SUCCESS)
		{
			grayTextSize = sizeof(grayText);
			RegGetValueW(HKEY_LOCAL_MACHINE, L"Software\\Microsoft\\Windows\\DWM", L"FluidGlassGrayText", RRF_RT_REG_DWORD, nullptr, &grayText, &grayTextSize);
		}
		grayText = std::min<DWORD>(grayText, 2);
		DWORD grayStrength = 60, grayStrengthSize = sizeof(grayStrength);
		if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM", L"FluidGlassGrayTextStrength", RRF_RT_REG_DWORD, nullptr, &grayStrength, &grayStrengthSize) != ERROR_SUCCESS)
		{
			grayStrengthSize = sizeof(grayStrength);
			RegGetValueW(HKEY_LOCAL_MACHINE, L"Software\\Microsoft\\Windows\\DWM", L"FluidGlassGrayTextStrength", RRF_RT_REG_DWORD, nullptr, &grayStrength, &grayStrengthSize);
		}
		grayStrength = std::min<DWORD>(grayStrength, 100);
		DWORD graySize = 300, graySizeSize = sizeof(graySize);
		if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM", L"FluidGlassGrayTextSize", RRF_RT_REG_DWORD, nullptr, &graySize, &graySizeSize) != ERROR_SUCCESS)
		{
			graySizeSize = sizeof(graySize);
			RegGetValueW(HKEY_LOCAL_MACHINE, L"Software\\Microsoft\\Windows\\DWM", L"FluidGlassGrayTextSize", RRF_RT_REG_DWORD, nullptr, &graySize, &graySizeSize);
		}
		graySize = std::clamp<DWORD>((std::min<DWORD>(graySize, 100000) + 50) / 100, 1, 10);
		auto readDword = [](const wchar_t* name, DWORD fallback)
		{
			DWORD value = fallback, size = sizeof(value);
			if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM", name, RRF_RT_REG_DWORD, nullptr, &value, &size) != ERROR_SUCCESS)
			{
				value = fallback;
				size = sizeof(value);
				if (RegGetValueW(HKEY_LOCAL_MACHINE, L"Software\\Microsoft\\Windows\\DWM", name, RRF_RT_REG_DWORD, nullptr, &value, &size) != ERROR_SUCCESS) value = fallback;
			}
			return value;
		};
		const DWORD textStyle = g_inExplorer && !highContrast ? readDword(L"FluidGlassEngravedText", 0) : 0;
		const int engraved = textStyle == 2 || textStyle == 3 ? static_cast<int>(textStyle) : textStyle != 0 ? 1 : 0;
		const DWORD glowStrength = std::min<DWORD>(readDword(L"FluidGlassTextGlow", 0), 100);
		const DWORD glowSize = std::clamp<DWORD>((std::min<DWORD>(readDword(L"FluidGlassTextGlowSize", 400), 100000) + 50) / 100, 1, 10);
		const DWORD outlineStrength = std::min<DWORD>(readDword(L"FluidGlassTextOutline", 0), 100);
		const DWORD outlineSize = std::clamp<DWORD>((std::min<DWORD>(readDword(L"FluidGlassTextOutlineSize", 100), 100000) + 50) / 100, 1, 2);
		const DWORD outlineLightStrength = std::min<DWORD>(readDword(L"FluidGlassTextOutlineLight", 0), 100);
		const DWORD outlineLightSize = std::clamp<DWORD>((std::min<DWORD>(readDword(L"FluidGlassTextOutlineSizeLight", 100), 100000) + 50) / 100, 1, 2);
		// BeginBufferedPaintHook needs this before the first label is drawn.
		if (g_inExplorer && !g_blurMica) g_blurMica = GetModuleHandleW(L"ExplorerBlurMica.dll");
		const DWORD textDark = ReadColor(L"FluidGlassTextColorDark"), textLight = ReadColor(L"FluidGlassTextColorLight");
		const DWORD secondDark = ReadColor(L"FluidGlassSecondaryTextColorDark"), secondLight = ReadColor(L"FluidGlassSecondaryTextColorLight");
		const bool grayTextChanged =
			(g_engraved.exchange(engraved) != engraved) |
			(g_grayText.exchange(static_cast<int>(grayText)) != static_cast<int>(grayText)) |
			(g_grayStrength.exchange(static_cast<int>(grayStrength)) != static_cast<int>(grayStrength)) |
			(g_graySize.exchange(static_cast<int>(graySize)) != static_cast<int>(graySize)) |
			(g_glowStrength.exchange(static_cast<int>(glowStrength)) != static_cast<int>(glowStrength)) |
			(g_glowSize.exchange(static_cast<int>(glowSize)) != static_cast<int>(glowSize)) |
			(g_outlineStrength.exchange(static_cast<int>(outlineStrength)) != static_cast<int>(outlineStrength)) |
			(g_outlineSize.exchange(static_cast<int>(outlineSize)) != static_cast<int>(outlineSize)) |
			(g_outlineLightStrength.exchange(static_cast<int>(outlineLightStrength)) != static_cast<int>(outlineLightStrength)) |
			(g_outlineLightSize.exchange(static_cast<int>(outlineLightSize)) != static_cast<int>(outlineLightSize)) |
			(g_textColor[0].exchange(textDark) != textDark) |
			(g_textColor[1].exchange(textLight) != textLight) |
			(g_secondColor[0].exchange(secondDark) != secondDark) |
			(g_secondColor[1].exchange(secondLight) != secondLight);
#ifdef FLUIDGLASS_HEADER
		if (g_inExplorer)
			HeaderGlassSettings(enabled && grayText && grayStrength, static_cast<int>(grayStrength), static_cast<int>(graySize), textDark, textLight, secondDark, secondLight,
				ReadColor(L"FluidGlassIconColorDark"), ReadColor(L"FluidGlassIconColorLight"), enabled ? static_cast<int>(glowStrength) : 0, static_cast<int>(glowSize),
				enabled ? static_cast<int>(outlineStrength) : 0, static_cast<int>(outlineSize),
				enabled ? static_cast<int>(outlineLightStrength) : 0, static_cast<int>(outlineLightSize), engraved);
#endif
		if (grayTextChanged)
		{
			wchar_t line[176];
			swprintf_s(line, L"grey text mode %lu strength %lu size %lu, glow %lu size %lu, outline %lu size %lu, light outline %lu size %lu", grayText, grayStrength,
				graySize, glowStrength, glowSize, outlineStrength, outlineSize, outlineLightStrength, outlineLightSize);
			Log(line);
		}
		if (g_enabled.exchange(enabled) != enabled)
		{
			Log(enabled ? L"turned on" : L"turned off");
			EnumWindows(RefreshFolder, FALSE);
		}
		else if (lightChanged || grayTextChanged)
		{
			EnumWindows(RefreshFolder, FALSE);
		}
		DWORD color{};
		BOOL opaque{};
		if (SUCCEEDED(DwmGetColorizationColor(&color, &opaque)))
		{
			std::lock_guard guard{ g_lock };
			g_accent[0] = static_cast<float>((color >> 16) & 0xFF);
			g_accent[1] = static_cast<float>((color >> 8) & 0xFF);
			g_accent[2] = static_cast<float>(color & 0xFF);
		}
	}

	// Any app that walks shell folders loads folder extensions, not only one that shows a dialog. Outside explorer the
	// hooks wait for a folder view, so a background process that never shows one keeps its theme drawing untouched.
	BOOL CALLBACK IsView(HWND window, LPARAM found)
	{
		wchar_t name[32]{};
		if (!GetClassNameW(window, name, ARRAYSIZE(name)) || wcscmp(name, L"SHELLDLL_DefView")) return TRUE;
		*reinterpret_cast<bool*>(found) = true;
		return FALSE;
	}

	BOOL CALLBACK FindView(HWND window, LPARAM found)
	{
		DWORD pid{};
		GetWindowThreadProcessId(window, &pid);
		if (pid == GetCurrentProcessId()) EnumChildWindows(window, IsView, found);
		return !*reinterpret_cast<bool*>(found);
	}

	void CALLBACK ViewCreated(HWINEVENTHOOK, DWORD, HWND window, LONG object, LONG, DWORD, DWORD)
	{
		bool found{};
		if (object == OBJID_WINDOW && window) IsView(window, reinterpret_cast<LPARAM>(&found));
		if (found) PostQuitMessage(0);
	}

	void WaitForView()
	{
		// Listen first, then look, so a view created in between is not missed. The events cost nothing while we wait.
		const HWINEVENTHOOK listener = SetWinEventHook(EVENT_OBJECT_CREATE, EVENT_OBJECT_CREATE, nullptr, ViewCreated, GetCurrentProcessId(), 0, WINEVENT_OUTOFCONTEXT);
		bool found{};
		EnumWindows(FindView, reinterpret_cast<LPARAM>(&found));
		if (!found && listener)
		{
			MSG message;
			while (GetMessageW(&message, nullptr, 0, 0) > 0) DispatchMessageW(&message);
		}
		if (listener) UnhookWinEvent(listener);
	}

	DWORD WINAPI Run(void*)
	{
		wchar_t line[MAX_PATH + 32], exe[MAX_PATH];
		GetModuleFileNameW(nullptr, exe, MAX_PATH);
		const wchar_t* file = wcsrchr(exe, L'\\') + 1;
		if (!g_inExplorer) WaitForView();
		ReadSettings();
		const HRESULT hr = Hook();
		if (FAILED(hr))
		{
			swprintf_s(line, L"hooking failed in %s, error 0x%08lX", file, static_cast<unsigned long>(hr));
			Log(line);
			return 0;
		}
		swprintf_s(line, L"hooks installed in %s", file);
		Log(line);
		// In context, so a new folder window is seen while it is created, before it shows. The dev trace also wants
		// its parts shown and hidden.
#ifdef FLUIDGLASS_LOGS
		constexpr DWORD lastEvent = EVENT_OBJECT_HIDE;
#else
		constexpr DWORD lastEvent = EVENT_OBJECT_CREATE;
#endif
		if (g_inExplorer && !SetWinEventHook(EVENT_OBJECT_CREATE, lastEvent, g_module, FolderEvent, GetCurrentProcessId(), 0, WINEVENT_INCONTEXT)) Log(L"folder hook failed");
		if (g_inExplorer) SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, g_module, FolderFocusEvent, GetCurrentProcessId(), 0, WINEVENT_INCONTEXT);
		if (g_inExplorer) ExplorerMotion::Start(g_module, Log);
		EnumWindows(RefreshFolder, TRUE);
#ifdef FLUIDGLASS_HEADER
		if (g_inExplorer) HeaderGlassStart(g_module);
#endif
		// A dialog loads its folder extensions while it builds the view, so its window may not be complete yet.
		if (!g_inExplorer)
		{
			Sleep(300);
			EnumWindows(RefreshFolder, TRUE);
		}
		ExplorerPaneObserver::Observer panes;
#ifdef FLUIDGLASS_LOGS
		panes.SetLog(Log);
#endif
		for (;;)
		{
			panes.WaitForLayoutChanges(g_observePane);
			ReadSettings();
		}
	}
}

// The folder extension object. The shell only needs it to exist: the work happens when the DLL loads.
namespace
{
	// {31DCA04E-200A-45C4-8969-9FEA9673B3D9}, registered under Drive\shellex\FolderExtensions by the installer.
	constexpr CLSID CLSID_ItemGlass{ 0x31dca04e, 0x200a, 0x45c4, { 0x89, 0x69, 0x9f, 0xea, 0x96, 0x73, 0xb3, 0xd9 } };

	class FolderExtension final : public IObjectWithSite
	{
		std::atomic<ULONG> m_references{ 1 };
		IUnknown* m_site{};

	public:
		~FolderExtension() { if (m_site) m_site->Release(); }
		HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override
		{
			if (!out) return E_POINTER;
			*out = riid == IID_IUnknown || riid == IID_IObjectWithSite ? static_cast<IObjectWithSite*>(this) : nullptr;
			if (!*out) return E_NOINTERFACE;
			AddRef();
			return S_OK;
		}
		ULONG STDMETHODCALLTYPE AddRef() override { return ++m_references; }
		ULONG STDMETHODCALLTYPE Release() override
		{
			const ULONG left = --m_references;
			if (!left) delete this;
			return left;
		}
		HRESULT STDMETHODCALLTYPE SetSite(IUnknown* site) override
		{
			if (site) site->AddRef();
			if (m_site) m_site->Release();
			m_site = site;
			return S_OK;
		}
		HRESULT STDMETHODCALLTYPE GetSite(REFIID riid, void** out) override
		{
			if (!out) return E_POINTER;
			*out = nullptr;
			return m_site ? m_site->QueryInterface(riid, out) : E_FAIL;
		}
	};

	class Factory final : public IClassFactory
	{
	public:
		HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override
		{
			if (!out) return E_POINTER;
			*out = riid == IID_IUnknown || riid == IID_IClassFactory ? static_cast<IClassFactory*>(this) : nullptr;
			return *out ? S_OK : E_NOINTERFACE;
		}
		ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
		ULONG STDMETHODCALLTYPE Release() override { return 1; }
		HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer, REFIID riid, void** out) override
		{
			if (outer) return CLASS_E_NOAGGREGATION;
			auto* extension = new (std::nothrow) FolderExtension;
			if (!extension) return E_OUTOFMEMORY;
			const HRESULT hr = extension->QueryInterface(riid, out);
			extension->Release();
			return hr;
		}
		HRESULT STDMETHODCALLTYPE LockServer(BOOL) override { return S_OK; }
	} g_factory;
}

extern "C" HRESULT __stdcall DllGetClassObject(REFCLSID clsid, REFIID riid, void** out)
{
	if (clsid != CLSID_ItemGlass) return CLASS_E_CLASSNOTAVAILABLE;
	return g_factory.QueryInterface(riid, out);
}

extern "C" HRESULT __stdcall DllCanUnloadNow() { return S_FALSE; }

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, void*)
{
	if (reason != DLL_PROCESS_ATTACH) return TRUE;
	wchar_t exe[MAX_PATH], name[64];
	GetModuleFileNameW(nullptr, exe, MAX_PATH);
	const wchar_t* file = wcsrchr(exe, L'\\');
	g_inExplorer = file && !_wcsicmp(file + 1, L"explorer.exe");
	// Another app's dialog keeps the DLL only when the user asked for it. Refusing the load leaves nothing behind.
	if (!g_inExplorer && !ReadSwitch(L"FluidGlassDialogs", 0)) return FALSE;
	// One copy per process: a second load (the host started again, or the shell after the host) starts nothing,
	// so only the first copy's hooks run.
	swprintf_s(name, L"Local\\FluidGlassItemGlass%lu", GetCurrentProcessId());
	const HANDLE once = CreateMutexW(nullptr, FALSE, name);
	const bool first = once && GetLastError() != ERROR_ALREADY_EXISTS;
	if (!first && once) CloseHandle(once);
	// Every copy that stays must never unload: the first because its hooks point into it for the life of the process,
	// a second because unloading it crashed. Refusing a second copy with FALSE made the loader unload it at once, and
	// its CRT then freed memory through a heap it had already closed (RtlFreeHeap with a null heap, caught by the
	// loader, a WER dump and a frozen explorer for seconds). A second copy now stays loaded and does nothing.
	HMODULE pinned{};
	GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, reinterpret_cast<LPCWSTR>(&DllMain), &pinned);
	DisableThreadLibraryCalls(module);
	if (!first) return TRUE;
	g_module = module;
	if (const HANDLE thread = CreateThread(nullptr, 0, Run, nullptr, 0, nullptr)) CloseHandle(thread);
	return TRUE;
}
