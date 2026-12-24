// Fluid Glass under the Start menu and Search, our side. Included once by pillhost.cpp, inside its namespace,
// after its helpers (Log, HostFolder, TapFolder); pillhost.cpp also includes what it needs. Runs on a thread of its own,
// so the pills never wait for it.
// It loads starttap.dll into StartMenuExperienceHost and SearchHost, again whenever Windows restarts them, and keeps one
// glass window under whichever flyout is open. Both sit in the same place, and Search shows along with Start (it holds
// Start's search box), so one glass serves both: it follows Start while Start is shown, else Search.

namespace StartGlass
{
	constexpr ULONGLONG ShellWaitLimit = 30000;	// how long, in ms, Start and Search wait for our TAP in explorer before we load into them
	// Start's close slide, measured at 75 Hz: from the moment it loses the foreground it eases in as e^(t / 43 ms) and is gone 200 ms in.
	constexpr double CloseEase = 43.3, CloseLength = 200;
	// DWM uncloaks Start two frames before its opening starts to slide, and the TAP sees the first frame a frame after it shows.
	constexpr double OpeningWait = 300;	// how long, in ms, the glass goes by the uncloak alone before it gives up
	// Start's opening, measured at 75 Hz: how far up the menu is, frame by frame, as a share of the way from where it parks
	// to where it rests. It runs on the compositor's clock, whatever Start's UI thread does meanwhile.
	constexpr double OpenCurve[] = { 0, .3916, .5568, .6705, .7558, .8211, .8716, .9116, .9421, .9653, .9821, .9926, .9989, 1 };
	constexpr double OpenStep = 1000.0 / 75;
	constexpr double UncloakEarly = 2 * OpenStep;
	// Filmed, the glass that started 35 ms after Start lost the foreground ran 5 to 20 ms behind its close. Ahead of the
	// menu the glass leaves it bare, and behind it the glass only shows a little more of itself, so it errs late.
	constexpr double CloseDelay = 24;
	// Search sets off later than Start: at most 66 and 100 ms after the close in the two that were logged. This is only
	// where the glass starts from, until the TAP sees the outline move.
	constexpr double SearchCloseDelay = 75;
	constexpr ULONGLONG UnparkedWait = 100;	// how long, in ms, an uncloaked Start may still park the menu it laid out

	// While the glass moves with a flyout, the cloak watcher asks every 4 ms.
	inline std::atomic<bool> g_watchFast{};
	// Set as the glass starts to hurry, so the resting cloak watcher asks at once.
	inline const HANDLE g_watchWake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
	// The cloak watcher sets this when a flyout cloaks or uncloaks, so the glass hears of an opening at once.
	inline const HANDLE g_cloakChanged = CreateEventW(nullptr, FALSE, FALSE, nullptr);

	// How far up Start's opening is, ms into it.
	inline double OpenShare(double ms)
	{
		const double at = ms / OpenStep;
		if (at <= 0) return 0;
		const size_t index = static_cast<size_t>(at);
		if (index + 1 >= std::size(OpenCurve)) return 1;
		return OpenCurve[index] + (at - index) * (OpenCurve[index + 1] - OpenCurve[index]);
	}

	// How many ms into Start's opening the menu is this far up.
	inline double OpenTime(double share)
	{
		if (share <= 0) return 0;
		for (size_t index = 1; index < std::size(OpenCurve); ++index)
			if (share <= OpenCurve[index])
				return (index - 1 + (share - OpenCurve[index - 1]) / (OpenCurve[index] - OpenCurve[index - 1])) * OpenStep;
		return (std::size(OpenCurve) - 1) * OpenStep;
	}

	struct Surface
	{
		const wchar_t* name;
		const wchar_t* exe;
		const wchar_t* share;
		const wchar_t* movedName;
		const wchar_t* wakeName;
		bool container;	// the exe runs in an app container, which holds the share
		DWORD pid{};
		HANDLE process{};	// tells when pid exits
		const StartShare* view{};
		HANDLE mapping{}, moved{}, wake{};
		ULONGLONG retry{};
		std::atomic<HWND> watched{};	// for WatchCloaks
		std::atomic<DWORD> cloakState{ 1 };
		DWORD cloaked = 1;
		HWND window{};
		RECT rect{};
		bool onScreen{}, visible{}, unparked{};
		RECT laidOut{};	// where a fresh Start laid its menu out, while unparked
		ULONGLONG uncloakedAt{};	// when an unparked Start uncloaked
		LONG closeAck{};
		LONG lensSeq{};	// incremented by starttap each frame it advances the open lens reveal
		LONG lensPhase{};	// 0..10000 (phase * 10000) directly from starttap's CompositionTarget::Rendering
	};

	DWORD FindProcess(const wchar_t* exe)
	{
		const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
		if (snapshot == INVALID_HANDLE_VALUE) return 0;
		PROCESSENTRY32W entry{ sizeof(entry) };
		DWORD pid{};
		for (BOOL more = Process32FirstW(snapshot, &entry); more && !pid; more = Process32NextW(snapshot, &entry))
		{
			if (_wcsicmp(entry.szExeFile, exe) == 0) pid = entry.th32ProcessID;
		}
		CloseHandle(snapshot);
		return pid;
	}

	// A TAP pins itself, so one loaded by an earlier run of the host is still there and still working.
	bool HasTap(DWORD pid)
	{
		const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, pid);
		if (snapshot == INVALID_HANDLE_VALUE) return false;
		MODULEENTRY32W entry{ sizeof(entry) };
		bool found{};
		for (BOOL more = Module32FirstW(snapshot, &entry); more && !found; more = Module32NextW(snapshot, &entry))
		{
			found = _wcsnicmp(entry.szModule, L"starttap", 8) == 0;
		}
		CloseHandle(snapshot);
		return found;
	}

	// App container processes read only files granted to ALL APPLICATION PACKAGES and ALL RESTRICTED APPLICATION PACKAGES.
	bool GrantAppContainers(const wchar_t* path)
	{
		PSID packages{}, restricted{};
		if (!ConvertStringSidToSidW(L"S-1-15-2-1", &packages) || !ConvertStringSidToSidW(L"S-1-15-2-2", &restricted))
		{
			LocalFree(packages);
			return false;
		}
		EXPLICIT_ACCESSW entries[2]{};
		const PSID sids[2] = { packages, restricted };
		for (int index = 0; index < 2; ++index)
		{
			entries[index].grfAccessPermissions = GENERIC_READ | GENERIC_EXECUTE;
			entries[index].grfAccessMode = GRANT_ACCESS;
			entries[index].Trustee.TrusteeForm = TRUSTEE_IS_SID;
			entries[index].Trustee.ptstrName = static_cast<LPWSTR>(sids[index]);
		}
		PACL current{}, merged{};
		PSECURITY_DESCRIPTOR descriptor{};
		const bool ok = GetNamedSecurityInfoW(path, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &current, nullptr, &descriptor) == ERROR_SUCCESS
			&& SetEntriesInAclW(2, entries, current, &merged) == ERROR_SUCCESS
			&& SetNamedSecurityInfoW(const_cast<LPWSTR>(path), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, merged, nullptr) == ERROR_SUCCESS;
		LocalFree(merged);
		LocalFree(descriptor);
		LocalFree(packages);
		LocalFree(restricted);
		return ok;
	}

	// Loads a fresh copy of starttap.dll, from the user's tap folder, the way Inject loads pilltap into explorer.
	// The TAP waits for the process's XAML itself, so this does not wait for anything.
	void LoadTap(const Surface& surface)
	{
		wchar_t folder[MAX_PATH], source[MAX_PATH], copy[MAX_PATH], line[160];
		HostFolder(folder);
		swprintf_s(source, L"%sstarttap.dll", folder);
		if (!TapFolder(folder)) return;
		swprintf_s(copy, L"%sstarttap-%lu-%llu.dll", folder, surface.pid, GetTickCount64());	// both loads can fall in one tick
		if (!CopyFileW(source, copy, FALSE) || !GrantAppContainers(copy))
		{
			swprintf_s(line, L"start glass: cannot stage starttap.dll for %s", surface.exe);
			Log(line);
			return;
		}
		const HANDLE process = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION | PROCESS_VM_WRITE, FALSE, surface.pid);
		if (!process) { swprintf_s(line, L"start glass: cannot open %s", surface.exe); Log(line); return; }
		const SIZE_T size = (wcslen(copy) + 1) * sizeof(wchar_t);
		void* remote = VirtualAllocEx(process, nullptr, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
		const auto load = reinterpret_cast<LPTHREAD_START_ROUTINE>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW"));
		HANDLE thread{};
		if (remote && WriteProcessMemory(process, remote, copy, size, nullptr)) thread = CreateRemoteThread(process, nullptr, 0, load, remote, 0, nullptr);
		swprintf_s(line, L"start glass: %s %s", thread ? L"loading the TAP into" : L"cannot start a thread in", surface.exe);
		Log(line);
		if (!thread)
		{
			if (remote) VirtualFreeEx(process, remote, 0, MEM_RELEASE);
			CloseHandle(process);
			return;
		}
		// The path stays readable until LoadLibraryW is done with it.
		std::thread([process, thread, remote]
		{
			if (WaitForSingleObject(thread, 30000) == WAIT_OBJECT_0) VirtualFreeEx(process, remote, 0, MEM_RELEASE);
			CloseHandle(thread);
			CloseHandle(process);
		}).detach();
	}

	// What SearchHost's TAP makes as Local\ lands in its app container's own namespace:
	// \Sessions\<session>\AppContainerNamedObjects\<container SID>\. Opened there through ntdll.
	HANDLE OpenContainerObject(DWORD pid, const wchar_t* object, bool event)
	{
		const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
		HANDLE token{};
		if (!process || !OpenProcessToken(process, TOKEN_QUERY, &token)) { if (process) CloseHandle(process); return nullptr; }
		CloseHandle(process);
		BYTE buffer[256];
		DWORD size{};
		wchar_t* sid{};
		const bool container = GetTokenInformation(token, TokenAppContainerSid, buffer, sizeof(buffer), &size)
			&& reinterpret_cast<TOKEN_APPCONTAINER_INFORMATION*>(buffer)->TokenAppContainer
			&& ConvertSidToStringSidW(reinterpret_cast<TOKEN_APPCONTAINER_INFORMATION*>(buffer)->TokenAppContainer, &sid);
		CloseHandle(token);
		if (!container) return nullptr;
		DWORD session{};
		ProcessIdToSessionId(pid, &session);
		wchar_t path[256];
		swprintf_s(path, L"\\Sessions\\%lu\\AppContainerNamedObjects\\%s\\%s", session, sid, wcschr(object, L'\\') + 1);
		LocalFree(sid);
		using NtOpen_t = LONG(NTAPI*)(HANDLE*, ACCESS_MASK, OBJECT_ATTRIBUTES*);
		const auto open = reinterpret_cast<NtOpen_t>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), event ? "NtOpenEvent" : "NtOpenSection"));
		UNICODE_STRING name{ static_cast<USHORT>(wcslen(path) * sizeof(wchar_t)), static_cast<USHORT>(sizeof(path)), path };
		OBJECT_ATTRIBUTES attributes{ sizeof(attributes), nullptr, &name, OBJ_CASE_INSENSITIVE };
		HANDLE handle{};
		return open && open(&handle, event ? SYNCHRONIZE | EVENT_MODIFY_STATE : SECTION_MAP_READ, &attributes) >= 0 ? handle : nullptr;
	}

	void Forget(Surface& surface)
	{
		if (surface.view) UnmapViewOfFile(surface.view);
		if (surface.mapping) CloseHandle(surface.mapping);
		if (surface.moved) CloseHandle(surface.moved);
		if (surface.wake) CloseHandle(surface.wake);
		surface.view = nullptr;
		surface.mapping = surface.moved = surface.wake = nullptr;
		surface.window = nullptr;
		surface.watched = nullptr;
		surface.rect = {};
	}

	// About once a second: notices a new process (Windows restarts both now and then), loads the TAP into it,
	// and opens what the TAP shares once it has found the flyout.
	void Connect(Surface& surface)
	{
		const ULONGLONG now = GetTickCount64();
		if (now < surface.retry) return;
		surface.retry = now + 1000;
		// A process snapshot each second cost a few percent of a core while nothing happened,
		// so the list is searched only once the process we follow has exited.
		const bool alive = surface.process && WaitForSingleObject(surface.process, 0) == WAIT_TIMEOUT;
		const DWORD pid = alive ? surface.pid : FindProcess(surface.exe);
		if (pid != surface.pid)
		{
			Forget(surface);
			if (surface.process) CloseHandle(surface.process);
			surface.process = pid ? OpenProcess(SYNCHRONIZE, FALSE, pid) : nullptr;
			surface.pid = pid;
			if (pid && !HasTap(pid)) LoadTap(surface);
		}
		if (!pid || surface.view) return;
		surface.mapping = surface.container ? OpenContainerObject(pid, surface.share, false) : OpenFileMappingW(FILE_MAP_READ, FALSE, surface.share);
		surface.view = surface.mapping ? static_cast<const StartShare*>(MapViewOfFile(surface.mapping, FILE_MAP_READ, 0, 0, sizeof(StartShare))) : nullptr;
		if (!surface.view) return;
		surface.moved = surface.container ? OpenContainerObject(pid, surface.movedName, true) : OpenEventW(SYNCHRONIZE, FALSE, surface.movedName);
		surface.wake = surface.container ? OpenContainerObject(pid, surface.wakeName, true) : OpenEventW(EVENT_MODIFY_STATE, FALSE, surface.wakeName);
		wchar_t line[96];
		swprintf_s(line, L"start glass: following %s%s", surface.name, surface.wake ? L"" : L", but cannot wake it");
		Log(line);
	}

	// Where the flyout is and whether it is on screen: above the bottom of the work area, as Start parks its menu
	// below the screen when closed, and Search its panel just below the work area (y 1044 on a 1032 work area).
	void Read(Surface& surface)
	{
		surface.visible = surface.onScreen = false;
		if (!surface.view) return;
		StartShare copy;
		LONG sequence;
		do { sequence = surface.view->sequence; copy = *surface.view; } while ((sequence & 1) || sequence != surface.view->sequence);
		surface.window = reinterpret_cast<HWND>(copy.window);
		surface.watched = surface.window;
		surface.rect = copy.menu;
		surface.closeAck = copy.closeAck;
		surface.lensSeq = copy.lensSeq;
		surface.lensPhase = copy.lensPhase;
		surface.cloaked = surface.window ? surface.cloakState.load() : 1;
		MONITORINFO monitor{ sizeof(monitor) };
		GetMonitorInfoW(MonitorFromRect(&copy.menu, MONITOR_DEFAULTTONEAREST), &monitor);
		// A menu Start has never parked counts, while cloaked, as parked where Start parks it (y 1104 on a 1080 screen).
		// Most first openings still park it, 70 to 90 ms after the uncloak, and the glass that went up from the uncloak
		// ran ahead of the menu and flashed where Search was. So it counts as parked for UnparkedWait after the uncloak too.
		surface.unparked = copy.unparked != 0;
		surface.laidOut = surface.unparked ? copy.menu : RECT{};
		const ULONGLONG tick = GetTickCount64();
		if (!surface.unparked || surface.cloaked) surface.uncloakedAt = 0;
		else if (!surface.uncloakedAt) surface.uncloakedAt = tick;
		if (surface.unparked && (surface.cloaked || tick - surface.uncloakedAt < UnparkedWait))
		{
			const UINT dpi = GetDpiForWindow(surface.window);
			OffsetRect(&surface.rect, 0, monitor.rcMonitor.bottom + MulDiv(24, dpi ? dpi : 96, 96) - copy.menu.top);
			copy.menu = surface.rect;
		}
		surface.onScreen = !IsRectEmpty(&copy.menu) && copy.menu.top < monitor.rcWork.bottom;
		surface.visible = !surface.cloaked && surface.onScreen;
	}

	// Asking DWM whether Start is cloaked sometimes blocks for two seconds while Start opens, and the glass waited with it.
	// So a thread of its own asks, and the glass goes by its last answer, and by XAML, meanwhile.
	// At rest it asked every 16 ms all the same, which woke it 32 times a second for nothing. Now it rests until a window
	// cloaks or uncloaks, or the glass starts to hurry, and asks four times a second meanwhile. Start takes the foreground
	// 80 to 100 ms before it uncloaks, which is what makes the glass hurry, so the watcher asks every 4 ms by then.
	// Measured against a 2 ms poll, the cloak event came as fast, once 5 ms late, so while hurrying the asking still leads.
	void WatchCloaks(Surface* surfaces, size_t count)
	{
		// The hook's message alone wakes the wait, so it does nothing itself.
		SetWinEventHook(EVENT_OBJECT_CLOAKED, EVENT_OBJECT_UNCLOAKED, nullptr, [](HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD) {}, 0, 0, WINEVENT_OUTOFCONTEXT);
		for (;;)
		{
			for (size_t index = 0; index < count; ++index)
			{
				const HWND window = surfaces[index].watched;
				DWORD cloaked = 1;
				if (window) DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
				if (surfaces[index].cloakState.exchange(cloaked) != cloaked) SetEvent(g_cloakChanged);
			}
			MsgWaitForMultipleObjects(1, &g_watchWake, FALSE, g_watchFast ? 4 : 250, QS_ALLINPUT);
			MSG message;
			while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
		}
	}

	// Another program can minimize the glass as it can a pill (computer use does, for every window of an app it was not
	// given). Parked uncloaked below the screen, the minimized glass then showed as a small glass bar at the bottom left,
	// above the taskbar. It is kept up the same way as a pill: GlassHook refuses what runs on this thread, GlassProc
	// undoes the rest before the next frame, and Run places it again.
	constexpr UINT GlassReturn = WM_APP + 3;	// posted by the glass to itself after another program minimized or maximized it
	HWND g_glassWindow{};	// the glass thread's own copy, for the hook
	HHOOK g_glassHook{};
	bool g_snapshotDirty{};	// Start's pictures no longer fit the screen or the theme
	bool g_snapshotAged{};	// only what shows through the glass may have changed
	bool g_glassReturned{};	// put back after a minimize, so Run places it again even where it already was

	LRESULT CALLBACK GlassProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
	{
		switch (message)
		{
		case WM_DISPLAYCHANGE:
		case WM_DPICHANGED:
		case WM_THEMECHANGED:
			g_snapshotDirty = true;
			break;
		case WM_SETTINGCHANGE:
		case WM_DWMCOLORIZATIONCOLORCHANGED:
			g_snapshotAged = true;
			break;
		case WM_PAINT:
		{
			PAINTSTRUCT ps{};
			if (HDC dc = BeginPaint(window, &ps))
			{
				FillRect(dc, &ps.rcPaint, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
				EndPaint(window, &ps);
				return 0;
			}
			break;
		}
		case WM_SIZE:
			if (wParam == SIZE_MINIMIZED || wParam == SIZE_MAXIMIZED)
			{
#ifdef FLUIDGLASS_LOGS
				const HWND front = GetForegroundWindow();
				wchar_t name[40]{}, line[160];
				GetClassNameW(front, name, ARRAYSIZE(name));
				DWORD pid{};
				GetWindowThreadProcessId(front, &pid);
				swprintf_s(line, L"start glass %s from outside, put back at once; foreground \"%s\" pid %lu",
					wParam == SIZE_MINIMIZED ? L"minimized" : L"maximized", name, pid);
				Log(line);
#endif
				// Not here: the minimize is still under way. Posted, it runs right after.
				PostMessageW(window, GlassReturn, 0, 0);
			}
			break;
		case GlassReturn:
			if (IsIconic(window) || IsZoomed(window))
			{
				ShowWindow(window, SW_SHOWNOACTIVATE);
				g_glassReturned = true;
			}
			return 0;
		}
		return DefWindowProcW(window, message, wParam, lParam);
	}

	LRESULT CALLBACK GlassHook(int code, WPARAM wParam, LPARAM lParam)
	{
		if (code == HCBT_MINMAX && g_glassWindow && reinterpret_cast<HWND>(wParam) == g_glassWindow)
		{
			switch (LOWORD(lParam))
			{
			case SW_SHOWMINIMIZED:
			case SW_MAXIMIZE:
			case SW_MINIMIZE:
			case SW_SHOWMINNOACTIVE:
			case SW_FORCEMINIMIZE:
				Log(L"start glass: a minimize or maximize from outside refused");
				return 1;
			}
		}
		return CallNextHookEx(g_glassHook, code, wParam, lParam);
	}

	// The corner radius DWM gives the glass, for the glass window's user data (startshare.h). Windows rounds it by 8 DIPs, and with Fluid Glass
	// on OpenGlass makes that the Corner radius setting, read where OpenGlass and its settings app keep it
	// (DwmSettings::g_keyPath, not Software\OpenGlass): the user's value, else the machine's.
	LONG_PTR GlassCornerRadius()
	{
		const auto read = [](PCWSTR name, DWORD fallback)
		{
			for (const HKEY root : { HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE })
			{
				DWORD value{}, size = sizeof(value);
				if (RegGetValueW(root, L"SOFTWARE\\Microsoft\\Windows\\DWM", name, RRF_RT_REG_DWORD, nullptr, &value, &size) == ERROR_SUCCESS) return value;
			}
			return fallback;
		};
		DWORD radius = 800;
		if (read(L"FluidGlass", 0)) radius = read(L"FluidGlassRadius", 800);
		if (radius > 20000) radius = 20000;
		return static_cast<LONG_PTR>(radius) + 1;
	}

	inline void SetGlassBorderless(HWND glass, bool borderless)
	{
		if (!glass) return;
		const DWMNCRENDERINGPOLICY policy = borderless ? DWMNCRP_DISABLED : DWMNCRP_ENABLED;
		DwmSetWindowAttribute(glass, DWMWA_NCRENDERING_POLICY, &policy, sizeof(policy));
		const DWM_WINDOW_CORNER_PREFERENCE corner = borderless ? DWMWCP_DONOTROUND : DWMWCP_ROUND;
		DwmSetWindowAttribute(glass, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));
		const COLORREF border = DWMWA_COLOR_NONE;
		DwmSetWindowAttribute(glass, DWMWA_BORDER_COLOR, &border, sizeof(border));
	}

	HWND MakeGlass(HINSTANCE instance)
	{
		const HWND glass = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST, StartGlassClass, L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, instance, nullptr);
		const auto setAttribute = reinterpret_cast<SetWindowCompositionAttribute_t>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetWindowCompositionAttribute"));
		// OpenGlass: light or dark by the Windows mode, like Start itself.
		ACCENT_POLICY accent{ 3, 0x40000000, 0, 0 };
		WINDOWCOMPOSITIONATTRIBDATA data{ 19, &accent, sizeof(accent) };
		if (setAttribute) setAttribute(glass, &data);
		// Start borderless (DWMWCP_DONOTROUND + DWMNCRP_DISABLED) so Windows 11's CWindowBorder
		// never draws an empty white 1px rectangle around StartGlass while StartLens expands.
		SetGlassBorderless(glass, true);
		const BOOL excluded = TRUE;
		DwmSetWindowAttribute(glass, DWMWA_EXCLUDED_FROM_PEEK, &excluded, sizeof(excluded));
		// Out for good and cloaked while no flyout needs it: shown from hidden, it came out two frames into the slide.
		// While Start's menu is parked below the screen, it waits there uncloaked too.
		const BOOL cloak = TRUE;
		DwmSetWindowAttribute(glass, DWMWA_CLOAK, &cloak, sizeof(cloak));
		ShowWindow(glass, SW_SHOWNOACTIVATE);
		return glass;
	}

	constexpr wchar_t LastStartRestValue[] = L"LastStartRest";
	struct SavedStartRest
	{
		RECT rest;
		RECT monitor;
		UINT dpi;
	};

	inline RECT LoadSavedStartRest()
	{
		SavedStartRest saved{};
		DWORD size = sizeof(saved);
		if (RegGetValueW(HKEY_CURRENT_USER, PillSettingsKey, LastStartRestValue, RRF_RT_REG_BINARY, nullptr, &saved, &size) != ERROR_SUCCESS || size != sizeof(saved))
			return {};
		if (IsRectEmpty(&saved.rest) || !saved.dpi) return {};
		MONITORINFO mi{ sizeof(mi) };
		const HMONITOR mon = MonitorFromRect(&saved.rest, MONITOR_DEFAULTTONEAREST);
		if (!mon || !GetMonitorInfoW(mon, &mi) || !EqualRect(&mi.rcMonitor, &saved.monitor)) return {};
		return saved.rest;
	}

	inline void SaveStartRest(const RECT& rest, UINT dpi)
	{
		if (IsRectEmpty(&rest) || !dpi) return;
		MONITORINFO mi{ sizeof(mi) };
		const HMONITOR mon = MonitorFromRect(&rest, MONITOR_DEFAULTTONEAREST);
		if (!mon || !GetMonitorInfoW(mon, &mi)) return;
		static SavedStartRest lastSaved{};
		const SavedStartRest current{ rest, mi.rcMonitor, dpi };
		if (!memcmp(&current, &lastSaved, sizeof(current))) return;
		if (RegSetKeyValueW(HKEY_CURRENT_USER, PillSettingsKey, LastStartRestValue, REG_BINARY, &current, sizeof(current)) == ERROR_SUCCESS)
			lastSaved = current;
	}

	// The menu stands below where it is known to rest, so it is still on its way up. Start's thread can stall there for
	// longer than any frame takes, and a stall is no arrival: an opening once started from the middle of the slide, where no
	// kept picture fits, so an empty plate stood over the taskbar.
	inline bool OnItsWay(const RECT& menu, const RECT& rest)
	{
		return !IsRectEmpty(&rest) && menu.left == rest.left && menu.right == rest.right
			&& menu.bottom - menu.top == rest.bottom - rest.top && menu.top > rest.top;
	}

	inline LONG StartButtonAnchorX(const RECT& area, float scale)
	{
		RECT pillRect{};
		if (g_pills[0] && IsWindowVisible(g_pills[0]) && GetWindowRect(g_pills[0], &pillRect) && pillRect.right > pillRect.left)
		{
			const LONG x = pillRect.left + static_cast<LONG>(std::lround((std::min)(0.5f * (pillRect.right - pillRect.left), 25.f * scale)));
			if (x >= area.left && x <= area.right) return x;
		}
		return (area.left + area.right) / 2;
	}

	// Pressing Start precedes the shell's dismissal. Only prepare the existing
	// snapshot on that edge. A drag, long press or cancelled click must give
	// the live visual back without playing an animation or a taskbar wave.
	struct StartPress
	{
		bool down{}, holding{};
		ULONGLONG pressedAt{}, releasedAt{};

		bool Update(ULONGLONG now, bool pressed, bool inside, bool ready, bool closing)
		{
			const bool edge = pressed && !down;
			down = pressed;
			if (closing) holding = false;
			if (holding)
			{
				if (!pressed && !releasedAt) releasedAt = now;
				if (!inside || now - pressedAt >= 300 || (releasedAt && now - releasedAt >= 96))
					holding = false;
				return false;
			}
			if (!closing && edge && inside && ready)
			{
				pressedAt = now;
				releasedAt = 0;
				holding = true;
				return true;
			}
			return false;
		}
	};

	// A coalesced shell update can jump straight from resting to parked.
	// Use a single edge for either kind of dismissal. Search owns its own handoff.
	inline bool StartDismissed(bool closing, bool wasClosing, bool armed, bool parked, bool searchVisible)
	{
		return !wasClosing && (closing || (armed && parked && !searchVisible));
	}

	inline bool OverStartButton(float scale)
	{
		RECT pill{};
		POINT cursor{};
		if (!g_pills[0] || !IsWindowVisible(g_pills[0]) || !GetWindowRect(g_pills[0], &pill) || !GetCursorPos(&cursor)) return false;
		pill.right = (std::min)(pill.right, pill.left + std::lround(50.f * scale));
		// The pill's window reaches above the pill, to give its waves room. A click up there is not on the button.
		const auto wave = OpenGlass::PillWave::Unpack(static_cast<std::uint64_t>(reinterpret_cast<ULONG_PTR>(GetPropW(g_pills[0], OpenGlass::PillWave::Property))));
		pill.top += std::lround(wave.topPad * scale);
		// The shell button extends through the gap under the rounded pill.
		MONITORINFO monitor{ sizeof(monitor) };
		if (GetMonitorInfoW(MonitorFromRect(&pill, MONITOR_DEFAULTTONEAREST), &monitor)
			&& pill.bottom >= monitor.rcMonitor.bottom - std::lround(12.f * scale))
			pill.bottom = monitor.rcMonitor.bottom;
		return PtInRect(&pill, cursor) != FALSE;
	}

	inline LONG_PTR PackGlassUserData(LONG_PTR radiusData, bool hideMenu, bool lensOpen, float anchorLogicalX)
	{
		LONG_PTR value = radiusData & StartGlassRadiusMask;
		if (hideMenu) value |= StartGlassHideBit;
		if (lensOpen) value |= StartGlassLensOpenBit;
		const auto ax = static_cast<int16_t>(std::clamp(std::lround(anchorLogicalX * 4.f), -32768l, 32767l));
		value |= static_cast<LONG_PTR>(static_cast<uint64_t>(static_cast<uint16_t>(ax)) << StartGlassAnchorShift);
		return value;
	}

	void Run(HINSTANCE instance)
	{
		SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
		WNDCLASSW type{};
		type.lpfnWndProc = GlassProc;
		type.hInstance = instance;
		type.lpszClassName = StartGlassClass;
		// Black is fully transparent under the accent, so only the glass shows.
		type.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
		RegisterClassW(&type);
		static Surface surfaces[] =
		{
			{ L"Start", L"StartMenuExperienceHost.exe", StartShareName, StartMovedName, StartWakeName, false },
			{ L"Search", L"SearchHost.exe", SearchShareName, SearchMovedName, SearchWakeName, true },
		};
		Surface& start = surfaces[0];
		Surface& search = surfaces[1];
		std::thread(WatchCloaks, surfaces, std::size(surfaces)).detach();

		HWND glass{};
		bool shown{}, focused{}, closing{}, met{}, startWasUp{}, hurried{}, searchWasOut{}, taskbarHeld{};
		DWORD startPid{}, searchPid{};
		RECT last{}, seen{}, parked{}, rest = LoadSavedStartRest(), slideFrom{}, slideTo{};
		bool slideOfStart{};	// the glass slides away with Start, not with Search
		LONG step{}, stepBefore{}, slideSeen{};
		bool fromBelow{};	// the last step came from below every screen
		MotionCue::Kind lastMotion = MotionCue::StartIdle;	// the last Start cue sent to the taskbar ripple
		bool seenStart{};	// what was last seen was Start's menu, not Search's
		bool openSeen{};	// the TAP has seen a frame of this opening
		double seenAt{}, gap{}, gapBefore{}, slideAt{}, anchorAt{}, openAt{};
		double frame = 1000.0 / 60;	// ms between two frames of the display
		ULONGLONG settingRead{}, wokeAt{};
		LONG_PTR radius = GlassCornerRadius();	// what the glass window's user data holds while the glass shows
		bool motionOn = StartLens::MotionEnabled();
		bool waitingForRest{};
		double lensOpenAt{};
		bool hideStartMenu{};
		LONG closeToken{};
		bool closeArmed{};
		StartPress press{};
		double nativeCloseAt{};
		RECT closeRect{};
		const auto armClose = [&]()
		{
			do
			{
				closeToken = (closeToken % StartCloseMask) + 1;
			}
			while (closeToken == start.closeAck || closeToken == -start.closeAck);
		};
		bool glassBorderless = true;
		bool keptThisOpen{};
		bool reachedRestThisOpen{};
		ULONGLONG keptAt{}, shotAt{};	// when the picture in hand was taken, and when the last one was asked for
		ULONGLONG busyAt{};	// since when input has come without a pause, 0 in a pause
		StartLens::Controller lensController;
		HWND snapshotOwner{};
		bool out{};	// uncloaked, on screen or parked below it
		int lastStirring{};
		const ULONGLONG began = GetTickCount64();
		// The glass checked the foreground every 8 ms, so it heard of a close up to 8 ms late. Now a change of foreground
		// wakes it at once. The hook's message alone wakes the wait, so it does nothing itself.
		SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, [](HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD) {}, 0, 0, WINEVENT_OUTOFCONTEXT);
		for (;;)
		{
			MSG message;
			while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
			// The setting is read live, like the pills' own. Without our window the TAPs give back the original acrylic.
			const ULONGLONG tick = GetTickCount64();
			if (tick - settingRead >= 500)
			{
				settingRead = tick;
				DWM_TIMING_INFO timing{ sizeof(timing) };
				if (SUCCEEDED(DwmGetCompositionTimingInfo(nullptr, &timing)) && timing.rateRefresh.uiNumerator) frame = 1000.0 * timing.rateRefresh.uiDenominator / timing.rateRefresh.uiNumerator;
				const bool enabled = ReadPillSetting(PillStartGlass) != 0;
				const bool switched = enabled != (glass != nullptr);
				if (enabled && !glass)
				{
					glass = g_glassWindow = MakeGlass(instance);
					if (!g_glassHook) g_glassHook = SetWindowsHookExW(WH_CBT, GlassHook, nullptr, GetCurrentThreadId());
					shown = out = false;
					glassBorderless = true;
					last = {};
					Log(L"start glass: on");
				}
				else if (!enabled && glass) { lensController.InvalidateSnapshot(); lensController.DestroyAll(); StartLens::ClearGlassLens(glass); DestroyWindow(glass); glass = g_glassWindow = nullptr; waitingForRest = false; hideStartMenu = false; Log(L"start glass: off"); }
				// Read live too, so the flyout's corners follow a change of the Corner radius setting at its next opening.
				radius = GlassCornerRadius();
				const bool wasMotionOn = motionOn;
				motionOn = StartLens::MotionEnabled();
				if (!motionOn && glass && (wasMotionOn || lensController.Active() || waitingForRest || hideStartMenu))
				{
					lensController.Stop();
					lensController.InvalidateSnapshot();
					waitingForRest = false;
					hideStartMenu = false;
					StartLens::ClearGlassLens(glass);
					if (start.wake) SetEvent(start.wake);
				}
				// Resting TAPs would only swap the acrylic the next time their flyout opens.
				if (switched) for (const auto& surface : surfaces) if (surface.wake) SetEvent(surface.wake);
			}
			if (!glass)
			{
				MsgWaitForMultipleObjects(0, nullptr, FALSE, 500, QS_ALLINPUT);
				continue;
			}
			// At sign-in, loading into Start and Search while explorer still builds the taskbar slowed explorer down.
			// So that waits for our TAP in explorer, or for half a minute in case it never gets in.
			if (g_shellReady || tick - began > ShellWaitLimit) for (auto& surface : surfaces) Connect(surface);
			Read(start);
			Read(search);
			const HWND now = GetForegroundWindow();
			// While Start is shown, the glass belongs to it alone, even before its slide brings it on screen:
			// Search already sits at the top then, and following it put the glass there before the menu arrived.
			// DWM sometimes still reports Start cloaked for seconds after it opened, so a Start that XAML has brought
			// on screen also counts while Start or Search holds the foreground, or nothing does, as happens while Start opens.
			const bool flyoutFocused = !now || now == start.window || now == search.window;
			// A fresh Start lays its menu out on screen before it parks it below, and at sign-in nothing holds the
			// foreground, so the glass showed there, empty. It waits until Start or Search has really had the foreground.
			if (g_snapshotAged)
			{
				g_snapshotAged = false;
				lensController.AgeSnapshot();
				keptThisOpen = false;
			}
			if (start.pid != startPid || start.window != snapshotOwner || g_snapshotDirty)
			{
				lensController.InvalidateSnapshot();
				keptThisOpen = false;
				g_snapshotDirty = false;
				snapshotOwner = start.window;
				if (lensController.Active() || (waitingForRest && (start.pid != startPid || !start.window)))
				{
					waitingForRest = false;
					lensController.Stop();
					hideStartMenu = false;
					if (start.wake) SetEvent(start.wake);
				}
			}
			if (start.pid != startPid || search.pid != searchPid) { startPid = start.pid; searchPid = search.pid; met = false; }
			if (now && (now == start.window || now == search.window)) met = true;
			// The TAPs only follow their flyout frame by frame while woken. Start opening gives Search the foreground
			// first and uncloaks both, so each of those wakes them, and every half second while it lasts.
			const int stirring = (now && now == start.window) | (now && now == search.window) << 1 | (start.cloaked == 0) << 2 | (search.cloaked == 0) << 3;
			if (stirring && (stirring != lastStirring || tick - wokeAt >= 500))
			{
				for (const auto& surface : surfaces) if (surface.wake) SetEvent(surface.wake);
				wokeAt = tick;
			}
			lastStirring = stirring;
			bool startShown = start.window && (start.cloaked == 0 || (start.onScreen && flyoutFocused));
			// Going over to Search, Start parks its menu a few frames before DWM reports it cloaked, and in that gap
			// the glass went away and came back. A Start that was up and has parked again has handed over to Search.
			// Some systems skip the parked frame. Check before updating startWasUp.
			const bool firstOnScreen = startShown && start.onScreen && !startWasUp && !shown;
			const bool wasUp = startWasUp;
			const ULONGLONG lastKept = keptAt;
			if (!startShown) { startWasUp = false; keptThisOpen = false; reachedRestThisOpen = false; keptAt = shotAt = 0; }
			else if (start.onScreen && !start.unparked) startWasUp = true;
			else if (startWasUp && search.visible) startShown = false;
			// Search draws its results over Start a moment before Start gives way, so a picture taken just then may hold them.
			if (wasUp && !startShown && search.visible && lastKept && tick - lastKept < 1000) lensController.DropRecent();
			const bool open = startShown ? start.onScreen : search.visible;
			// Focus moves between Start and Search, and through no window at all, on the way. Once another window has it,
			// the flyout is closing, and the glass goes, or for Start slides away with it (see below).
			const RECT& rect = startShown ? start.rect : search.rect;
			const bool wasClosing = closing;
			// A right click on the taskbar gives it the foreground while Start stays up under the taskbar's menu, and the
			// glass that went then left the menu bare for as long as that menu showed. So the taskbar holding the foreground
			// is not yet a close: a Start that does close from there hides Search 7 to 12 ms in, which the check below catches.
			// Nor is what follows: an item picked from that menu takes the foreground while Start stays up another 400 to
			// 600 ms, so once the taskbar has held it, only Search's cloak closes the glass, until Start has it back.
			const auto taskbarHolds = [now]
			{
				wchar_t name[32]{};
				return GetClassNameW(now, name, ARRAYSIZE(name)) && (!wcscmp(name, L"Shell_TrayWnd") || !wcscmp(name, L"Shell_SecondaryTrayWnd"));
			};
			if (!open) focused = closing = taskbarHeld = false;
			else if (flyoutFocused) focused = true, taskbarHeld = false;
			else if (focused && !closing)
			{
				if (taskbarHolds()) taskbarHeld = true;
				else if (!taskbarHeld) closing = true;
			}
			// Closed with the Windows key or the Start button, Start leaves the foreground with Search, so only Search's
			// cloak tells it is going, about 200 ms before Start's own, and the glass stood still while the menu slid down.
			if (open && startShown && (startWasUp || start.unparked) && start.onScreen && searchWasOut && search.cloaked) closing = true;
			searchWasOut = search.cloaked == 0;
			bool show = open && met && !closing;
			LARGE_INTEGER counter, frequency;
			QueryPerformanceFrequency(&frequency);
			QueryPerformanceCounter(&counter);
			const double ms = counter.QuadPart * 1000.0 / frequency.QuadPart;
			// The glass lands a frame after the menu, so while the menu slides it goes where the next frame should put it.
			// The slides ease in and out, so each step is about the last one times the ratio of the last two, never more
			// than the last one, both taken per frame, as a step that took two frames overshot. Start's opening always
			// goes 1104, 732, 575 on a 1080 screen, so its first step from below the screen is followed by one 0.42 as long.
			// Once no new frame has come for 20 ms, the glass goes where the menu is.
			// Before the slide the glass may still go by Search, so the first step is taken from where Start was parked.
			if (start.window && !start.onScreen && !IsRectEmpty(&start.rect)) parked = start.rect;
			const bool fresh = !EqualRect(&rect, &seen);
			if (fresh)
			{
				const auto alongside = [&](const RECT& other) { return rect.left == other.left && rect.right == other.right && rect.bottom - rect.top == other.bottom - other.top; };
				const bool along = alongside(seen) && seenStart == startShown;
				fromBelow = startShown && !IsRectEmpty(&parked) && rect.top < parked.top && alongside(parked) && (!along || EqualRect(&seen, &parked));
				stepBefore = along && !fromBelow ? step : 0;
				step = fromBelow ? rect.top - parked.top : along ? rect.top - seen.top : 0;
				gapBefore = gap;
				gap = fromBelow ? frame : ms - seenAt;
				seen = rect;
				seenStart = startShown;
				seenAt = ms;
			}
			// Detect the very first downward slide frame ONLY after Start has already finished opening and settled at rest
			// (step > 0 guarantees downward motion so an upward opening slide can NEVER trigger closing!).
			if (reachedRestThisOpen && !waitingForRest && (!lensController.Active() || press.holding)
				&& open && startShown && shown && !closing && start.onScreen && !start.unparked && !IsRectEmpty(&rest)
				&& fresh && step > 0
				&& start.rect.left == rest.left && start.rect.right == rest.right
				&& (start.rect.bottom - start.rect.top) == (rest.bottom - rest.top)
				&& start.rect.top > rest.top + 2)
			{
				closing = true;
				show = false;
			}
			bool resting = false;	// Start stands still, so a copy of it is a picture of the menu at rest
			// Where the menu rests can move down too, with a taller taskbar for one. Standing there for half a second tells it from a stall.
			if (startShown && start.onScreen && !closing && ms - seenAt > (OnItsWay(start.rect, rest) ? 500 : 100))
			{
				rest = start.rect;
				const UINT dpi = start.window ? GetDpiForWindow(start.window) : 96;
				const float scale = (std::max)(0.5f, (dpi ? dpi : 96) / 96.f);
				SaveStartRest(rest, dpi ? dpi : 96);
				if (motionOn && !waitingForRest && !lensController.Active())
				{
					if (shown && !hideStartMenu) reachedRestThisOpen = true;
					lensController.Prewarm(instance, rest, scale);
					// Search holds the foreground and stays uncloaked behind Start for as long as Start is open. Leaving
					// that case out meant no picture was ever kept, and every close had to start with the menu in view.
					resting = shown && !hideStartMenu && now && (now == start.window || now == search.window);
					if (resting && lensController.TakeShot(!keptThisOpen))
					{
						keptThisOpen = true;
						keptAt = shotAt;
					}
					// The menu changes with what the user does in it, and its fades end within 300 ms. The rest, a new
					// wallpaper for one, can wait 5 s, as each copy has DWM draw the whole screen once more.
					LASTINPUTINFO input{ sizeof(input) };
					const bool known = GetLastInputInfo(&input) != FALSE;
					const bool touched = !known || static_cast<LONG>(input.dwTime + 300 - static_cast<DWORD>(shotAt)) >= 0;
					// The click or key that closes Start is input too, and a copy begun just then would get in the way of the
					// animation. So a copy waits for a pause, or for input that has gone on longer than one click.
					if (!known || static_cast<LONG>(static_cast<DWORD>(tick) - input.dwTime) >= 150) busyAt = 0;
					else if (!busyAt) busyAt = tick;
					const bool calm = !busyAt || (tick - busyAt >= 400 && tick - shotAt >= 1000);
					if (resting && (!shotAt ? ms - seenAt > 120 : calm && tick - shotAt >= (touched ? 500u : 5000u)) && lensController.BeginShot(rest, scale))
						shotAt = tick;
				}
			}
			if (!resting) lensController.DropShot();
			// A fresh Start rests its menu where it laid it out, so its first opening goes by the uncloak like every other.
			if (start.unparked && IsRectEmpty(&rest)) rest = start.laidOut;
			RECT place = rect;
			if (show && step && ms - seenAt < 20)
			{
				double lead{};
				const auto perFrame = [&](LONG distance, double took) { return distance / (std::max)(1.0, std::round(took / frame)); };
				if (stepBefore && (step > 0) == (stepBefore > 0))
				{
					const double latest = perFrame(step, gap), earlier = perFrame(stepBefore, gapBefore);
					lead = latest * (std::min)(1.0, latest / earlier);
				}
				else if (fromBelow) lead = step * 0.42;
				OffsetRect(&place, 0, static_cast<LONG>(std::lround(lead)));
			}
			const auto sameSize = [](const RECT& one, const RECT& other) { return one.left == other.left && one.right == other.right && one.bottom - one.top == other.bottom - other.top; };
			// Uneven gaps between frames made that guess overshoot past where Start rests.
			if (startShown && !closing && !IsRectEmpty(&rest) && sameSize(place, rest) && place.top < rest.top && rect.top >= rest.top) OffsetRect(&place, 0, rest.top - place.top);
			// The TAP sees the first frame of an opening a frame late, and up to 100 ms late when the cloak watcher was slow,
			// so the glass came in 200 px behind. Now the opening's clock starts from the uncloak, which comes two frames
			// before the slide. Until the TAP sees the menu, the glass goes no further than four frames into the slide.
			const bool opening = startShown && !start.onScreen && !startWasUp && start.cloaked == 0 && met && flyoutFocused
				&& !IsRectEmpty(&parked) && !IsRectEmpty(&rest) && sameSize(rest, parked) && rest.top < parked.top;

			// Both directions use the same style and the same Start button anchor.
			const auto startScaleOf = [&]() -> float
			{
				const UINT dpi = start.window ? GetDpiForWindow(start.window) : GetDpiForWindow(glass);
				return (std::max)(0.5f, (dpi ? dpi : 96) / 96.f);
			};

			// Switching over to Search cancels any Start lens cleanly.
			if (!startShown && search.visible)
			{
				if (waitingForRest)
				{
					waitingForRest = false;
					StartLens::ClearGlassLens(glass);
				}
				if (lensController.Active()) lensController.Stop();
				hideStartMenu = false;
			}

			bool justBeganAnim = false;
			bool resumeSlide = false;
			if (closing && !wasClosing) nativeCloseAt = ms;
			// There may be no saved rectangle after installation. Keep the menu hidden only
			// until the TAP reports a stationary frame, with a bounded wait if it stops reporting.
			const bool entering = motionOn && startShown && met && !closing && !shown &&
				(opening || firstOnScreen || (start.unparked && !start.cloaked && open));
			if (!waitingForRest && !lensController.ActiveOpen() && entering)
			{
				if (lensController.ActiveClose()) lensController.StopClose();
				waitingForRest = true;
				lensOpenAt = ms;
				hideStartMenu = true;
				keptThisOpen = false;
				reachedRestThisOpen = false;
				keptAt = shotAt = 0;
				anchorAt = openAt = slideAt = 0;
				if (start.wake) SetEvent(start.wake);
			}

			if (waitingForRest)
			{
				const bool cancelled = !startShown || closing || (!open && start.cloaked);
				const bool onScreen = start.onScreen && !IsRectEmpty(&start.rect);
				const bool nearRest = onScreen && !IsRectEmpty(&rest) && sameSize(start.rect, rest) &&
					std::abs(start.rect.top - rest.top) <= 4;
				const bool onItsWay = OnItsWay(start.rect, rest);
				const bool settled = onScreen && (nearRest || (ms - seenAt >= 36.0 && !onItsWay));
				const bool timedOut = ms - lensOpenAt >= 220.0;
				if (cancelled || settled || timedOut)
				{
					waitingForRest = false;
					hideStartMenu = false;
					if (!cancelled && onScreen)
					{
						// If still sliding, or stalled on the way when the wait ran out, keep the known resting rectangle.
						if (!onItsWay && (!nearRest || ms - seenAt >= 36.0)) rest = start.rect;
						place = rest;
						const float scale = startScaleOf();
						const LONG btnX = StartButtonAnchorX(rest, scale);
						if (lensController.BeginOpen(instance, rest, btnX, scale))
						{
							hideStartMenu = true;
							show = false;
							justBeganAnim = true;
							Log(L"start motion: styled open playing");
						}
						else
						{
							show = true;
							Log(L"start motion: renderer unavailable, showing live Start");
						}
					}
					if (start.wake) SetEvent(start.wake);
				}
				else
				{
					show = false;
					hideStartMenu = true;
				}
			}

			// Keep the real glass visible while Start is processing the hide request.
			// Do not expose a screenshot until the matching commit arrives.
			const bool wasHolding = press.holding && lensController.ActiveClose();
			press.holding = wasHolding;
			const bool parkedNow = start.window && !start.onScreen && !IsRectEmpty(&start.rect);
			const bool dismiss = StartDismissed(closing, wasClosing, closeArmed || wasHolding, parkedNow, search.visible);
			const bool watchPress = motionOn && (closeArmed || wasHolding) && startShown && open;
			const bool pressed = watchPress && (GetAsyncKeyState(GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON) & 0x8000);
			const bool inside = watchPress && (pressed || wasHolding) && OverStartButton(startScaleOf());
			const bool prepare = press.Update(tick, pressed, inside,
				closeArmed && shown && !wasClosing && !lensController.Active() && EqualRect(&last, &rest), closing || dismiss);
			const bool cancelledPress = wasHolding && !press.holding && !closing && !dismiss;
			// Do not take a new screenshot once the shell has already moved the menu.
			// Once Start hides its menu, only the picture shows, so where that menu slides no longer matters.
			const bool hiding = closeArmed && (start.closeAck == closeToken || start.closeAck == -closeToken);
			const bool slid = reachedRestThisOpen && sameSize(start.rect, rest) && start.rect.top > rest.top + 2;
			const bool alreadySliding = parkedNow || (slid && !hiding);
			const bool canBeginClose = (prepare || dismiss) && (startShown || (parkedNow && !search.visible))
				&& motionOn && !lensController.ActiveClose()
				&& ((shown && !IsRectEmpty(&last)) || (lensController.ActiveOpen() && !IsRectEmpty(&rest)));
			if (canBeginClose)
			{
				closeRect = lensController.ActiveOpen() || ((alreadySliding || slid) && !IsRectEmpty(&rest)) ? rest : last;
				const RECT& targetRect = closeRect;
				const float scale = startScaleOf();
				const LONG btnX = StartButtonAnchorX(targetRect, scale);
				const auto hideImmediately = [&]()
				{
					if (!closeArmed) armClose();
					const LONG_PTR background = lensController.WaitingForHide() ? radius : 0;
					SetWindowLongPtrW(glass, GWLP_USERDATA, PackGlassUserData(background, true, false, 0) | StartCloseRequest(closeToken));
					if (start.wake) SetEvent(start.wake);
				};
				if (lensController.BeginClose(instance, targetRect, btnX, scale, 1.f, hideImmediately, alreadySliding, prepare))
				{
					hideStartMenu = true;
					show = lensController.WaitingForHide();
					slideAt = 0;
					// Render the very first slide frame in this iteration too.
					justBeganAnim = !alreadySliding;
					Log(L"start motion: styled close started");
				}
			}
			if (prepare && !lensController.ActiveClose()) press.holding = false;
			if (lensController.Active())
			{
				if (lensController.ActiveClose() && !press.holding && !closing && (cancelledPress || (startShown && now == start.window && start.cloaked == 0 && start.onScreen)))
				{
					lensController.Stop();
					hideStartMenu = false;
					if (start.wake) SetEvent(start.wake);
				}
				else if (lensController.ActiveOpen() && (!startShown || (!open && start.cloaked)))
				{
					lensController.Stop();
					hideStartMenu = false;
					if (start.wake) SetEvent(start.wake);
				}
				else
				{
					const auto revealLive = [&]()
					{
						hideStartMenu = false;
						show = true;
						place = rest;
						SetWindowLongPtrW(glass, GWLP_USERDATA, PackGlassUserData(radius, false, false, 0));
						if (start.wake) SetEvent(start.wake);
					};
					if (!justBeganAnim)
					{
						const bool pending = lensController.WaitingForHide();
						const bool committed = closeToken && start.closeAck == closeToken;
						const bool hidden = closeToken && (committed || start.closeAck == -closeToken);
						const bool departed = start.window && ((!start.onScreen && !IsRectEmpty(&start.rect))
							|| (!startShown && start.cloaked));
						const bool moved = !sameSize(start.rect, closeRect) || start.rect.top > closeRect.top + 2;
						lensController.Tick(revealLive, committed, departed, moved, press.holding, hidden);
						if (pending && !lensController.ActiveClose())
						{
							// Only a rendering failure should cede the animation to Windows.
							resumeSlide = closing && !departed;
							press.holding = false;
							hideStartMenu = false;
							if (start.wake) SetEvent(start.wake);
						}
					}
					if (lensController.ActiveOpen())
					{
						if (lensController.FinishingOpen())
						{
							hideStartMenu = false;
							show = true;
							place = rest;
						}
						else
						{
							hideStartMenu = true;
							show = false;
							place = rest;
						}
					}
					else if (lensController.ActiveClose())
					{
						show = lensController.WaitingForHide();
						if (show) place = closeRect;
						slideAt = 0;
					}
				}
			}
			else if (hideStartMenu && !waitingForRest && (!open || start.cloaked || !startShown || !closing))
			{
				hideStartMenu = false;
				if (start.wake) SetEvent(start.wake);
			}

			const bool startActiveCue = motionOn && startShown && met && (open || waitingForRest || lensController.ActiveOpen());
			const auto cue = startActiveCue ? (closing ? MotionCue::StartClose : MotionCue::StartOpen) : MotionCue::StartIdle;
			if (cue != lastMotion)
			{
#ifdef FLUIDGLASS_LOGS
				wchar_t cueLine[160];
				swprintf_s(cueLine, L"start wave cue %d -> %d (start %d open %d met %d closing %d, on screen %d, cloaked %lu)",
					static_cast<int>(lastMotion), static_cast<int>(cue), startShown, open, met, closing, start.onScreen, start.cloaked);
				Log(cueLine);
#endif
				if (motionOn && cue == MotionCue::StartIdle && lastMotion == MotionCue::StartOpen) MotionCue::Send(MotionCue::StartClose, 0);
				MotionCue::Send(cue, 0);
				lastMotion = cue;
			}

			if (!waitingForRest && !lensController.Active())
			{
				if (opening && !anchorAt) anchorAt = ms;
				if (opening && ms - anchorAt < OpeningWait)
				{
					show = true;
					const double share = (std::min)(OpenShare(ms + frame - anchorAt - UncloakEarly), OpenCurve[4]);
					place = parked;
					OffsetRect(&place, 0, -static_cast<LONG>(std::lround(share * (parked.top - rest.top))));
				}
				// The TAP misses frames of Start's opening while the compositor keeps sliding the menu, and the glass that went
				// back to the last frame the TAP saw dropped 50 to 100 px behind. So the opening has its own clock. The uncloak
				// starts it, and the first frame the TAP sees sets it right. The TAP is never early, so every later frame can only
				// set the clock earlier. The glass goes where the next frame should put the menu, never back down, never above
				// where it rests, never below the TAP.
				const bool rising = startShown && start.onScreen && !closing && !IsRectEmpty(&rest) && !IsRectEmpty(&parked)
					&& sameSize(rest, parked) && sameSize(rect, rest) && rest.top < parked.top;
				if (!rising) openAt = 0, openSeen = false;
				// A menu Start never parked slides up where the TAP cannot see it, so the glass goes by the uncloak alone.
				else if (start.unparked)
				{
					if (!openSeen) openAt = (anchorAt ? anchorAt : ms) + UncloakEarly, openSeen = true;
				}
				else
				{
					if (!openAt && anchorAt && ms - anchorAt < OpeningWait) openAt = anchorAt + UncloakEarly;
					if (fresh && rect.top < parked.top && (openAt || fromBelow))
					{
						const double at = seenAt - OpenTime(static_cast<double>(parked.top - rect.top) / (parked.top - rest.top));
						openAt = openSeen ? (std::min)(openAt, at) : at;
						openSeen = true;
					}
				}
				if (!opening) anchorAt = 0;
				if (openAt)
				{
					LONG top = parked.top - std::lround(OpenShare(ms + frame - openAt) * (parked.top - rest.top));
					if (!start.unparked) top = (std::min)(top, rect.top);
					if (sameSize(last, rest)) top = (std::min)(top, last.top);
					top = (std::max)(top, rest.top);
					place = rest;
					OffsetRect(&place, 0, top - rest.top);
					if ((rect.top <= rest.top && !start.unparked) || ms - openAt > 1000) openAt = 0;
				}
				// Start slides its menu away the moment it loses the foreground, mostly while its UI thread is too busy for the
				// TAP to see it, so the glass that went at once left the menu bare. Now the glass slides away on its own, the way
				// Start's close goes, a frame ahead, and every frame the TAP does see sets its clock right.
				// Search's outline goes the same way, within half a frame of a 30 fps recording, and it stood bare on the desktop
				// for all of it. (Its list moves twice as far as the outline. The glass belongs to the outline.)
				if (closing && (!wasClosing || resumeSlide) && shown)
				{
					RECT below = parked;
					if (!startShown && !IsRectEmpty(&last) && (IsRectEmpty(&parked) || !sameSize(last, parked)))
					{
						// Start has not shown yet where it parks its menu. Search goes just as far below the screen.
						MONITORINFO monitor{ sizeof(monitor) };
						const UINT dpi = GetDpiForWindow(search.window);
						below = last;
						if (GetMonitorInfoW(MonitorFromRect(&last, MONITOR_DEFAULTTONEAREST), &monitor))
							OffsetRect(&below, 0, monitor.rcMonitor.bottom + MulDiv(24, dpi ? dpi : 96, 96) - last.top);
					}
					if (!IsRectEmpty(&below) && sameSize(last, below) && last.top < below.top)
					{
						slideAt = nativeCloseAt + (startShown ? CloseDelay : SearchCloseDelay);
						slideFrom = last;
						slideTo = below;
						slideSeen = slideFrom.top;
						slideOfStart = startShown;
					}
				}
				if (slideAt)
				{
					const Surface& leaving = slideOfStart ? start : search;
					const double travel = slideTo.top - slideFrom.top;
					const double grows = std::exp(CloseLength / CloseEase) - 1;
					if (leaving.onScreen && leaving.rect.top != slideSeen && leaving.rect.top > slideFrom.top && sameSize(leaving.rect, slideFrom))
					{
						const double at = ms - CloseEase * std::log(1 + (leaving.rect.top - slideFrom.top) / travel * grows);
						// Search's TAP falls further behind the longer the slide lasts. Each late word set the glass back, until it
						// was 345 px behind the outline. A word can only come late, so after the first one the earliest counts.
						slideAt = slideOfStart || slideSeen == slideFrom.top ? at : (std::min)(slideAt, at);
						slideSeen = leaving.rect.top;
#ifdef FLUIDGLASS_LOGS
						if (!slideOfStart)
						{
							wchar_t line[160];
							swprintf_s(line, L"search slide: %.0f ms after the close seen %ld px down, glass %ld px, set off %.0f ms after the close",
								ms - nativeCloseAt, slideSeen - slideFrom.top, last.top - slideFrom.top, slideAt - nativeCloseAt);
							Log(line);
						}
#endif
					}
					const double progress = (std::exp((ms + frame - slideAt) / CloseEase) - 1) / grows;
					if ((now == leaving.window && !closing) || leaving.cloaked || !leaving.onScreen || progress >= 1) slideAt = 0;
					else
					{
						show = true;
						place = slideFrom;
						OffsetRect(&place, 0, static_cast<LONG>(std::lround(progress * travel)));
						// A late frame of the TAP sets the clock back, but the glass never goes back up.
						if (place.top < last.top) place = last;
					}
				}
			}
			// While cloaked, the glass waits where Start parks its menu, below the screen, so an opening only moves it.
			if (!show) place = start.window && !start.onScreen && !IsRectEmpty(&start.rect) ? start.rect : last;
			// The fallback for GlassProc. A move made while the glass was minimized does not reach the place it comes
			// back to, so after a return it is placed again even where it already was.
			if (IsIconic(glass) || IsZoomed(glass))
			{
				ShowWindow(glass, SW_SHOWNOACTIVATE);
				g_glassReturned = true;
			}
			// A minimize from outside waits on this thread halfway through. If the glass is put back in that gap, the
			// minimize still ends with its move, so the glass stays up as a normal window in the minimized slot,
			// bottom left. Nothing else told Run, so the real rectangle is checked too and any move not ours is undone.
			RECT actual{};
			if (!IsRectEmpty(&last) && !IsRectEmpty(&place) && GetWindowRect(glass, &actual) && !EqualRect(&actual, &last))
			{
#ifdef FLUIDGLASS_LOGS
				// Capped, so a window that keeps being moved cannot fill the log.
				static int movesLogged{};
				if (movesLogged < 50)
				{
					++movesLogged;
					wchar_t line[120];
					swprintf_s(line, L"start glass moved from outside to %ld,%ld %ldx%ld, placed again", actual.left, actual.top, actual.right - actual.left, actual.bottom - actual.top);
					Log(line);
				}
#endif
				g_glassReturned = true;
			}
			// While waiting for the menu to settle, keep StartGlass cloaked BEFORE moving it to rest so DWM never flashes an empty frame.
			// Keep StartGlass borderless (DWMWCP_DONOTROUND + DWMNCRP_DISABLED) while hidden or during StartLens so Windows 11
			// never draws a 1px white CWindowBorder around the unrevealed Start area; enable DWMWCP_ROUND only once open at rest.
			const bool cloakForWaiting = waitingForRest;
			const bool wantOut = !cloakForWaiting && (show || (!IsRectEmpty(&place) && !MonitorFromRect(&place, MONITOR_DEFAULTTONULL)));
			const bool wantBorderless = !show || waitingForRest || (lensController.Active() && !lensController.FinishingOpen() && !lensController.WaitingForHide());
			if (!wantOut && out)
			{
				const BOOL cloak = TRUE;
				DwmSetWindowAttribute(glass, DWMWA_CLOAK, &cloak, sizeof(cloak));
				out = false;
			}
			if (wantBorderless != glassBorderless)
			{
				SetGlassBorderless(glass, wantBorderless);
				glassBorderless = wantBorderless;
			}
			if (!IsRectEmpty(&place) && (!EqualRect(&place, &last) || g_glassReturned))
			{
				SetWindowPos(glass, lensController.Cover(), place.left, place.top, place.right - place.left, place.bottom - place.top, SWP_NOACTIVATE);
				last = place;
			}
			g_glassReturned = false;
			if (wantOut && !out)
			{
				const BOOL cloak = FALSE;
				DwmSetWindowAttribute(glass, DWMWA_CLOAK, &cloak, sizeof(cloak));
				out = true;
			}
			const bool readyForClose = motionOn && show && startShown && !closing && !hideStartMenu && !waitingForRest
				&& keptThisOpen && reachedRestThisOpen && lensController.ReadyForClose(place, startScaleOf());
			// Share the next token at rest so a XAML deactivation can commit the
			// hide immediately, without a second trip through the dispatcher.
			if (readyForClose && !closeArmed) armClose();
			closeArmed = readyForClose;
			const LONG_PTR packedUserData = PackGlassUserData(show ? radius : 0, hideStartMenu, false, 0)
				| (readyForClose ? StartGlassCloseReadyBit : 0)
				| (closeArmed || (hideStartMenu && lensController.ActiveClose()) ? StartCloseRequest(closeToken) : 0);
			const LONG_PTR prevUserData = GetWindowLongPtrW(glass, GWLP_USERDATA);
			if (show != shown || prevUserData != packedUserData)
			{
				// The TAPs read this to tell whether the glass shows, its corner radius, and Start lens hide/open flags.
				SetWindowLongPtrW(glass, GWLP_USERDATA, packedUserData);
				shown = show;
				if (((prevUserData ^ packedUserData) & (StartGlassHideBit | StartGlassLensOpenBit | StartGlassCloseReadyBit)) && start.wake)
					SetEvent(start.wake);
			}
#ifdef FLUIDGLASS_LOGS
			// Log builds only: each change in what the glass goes by, with where it is and who holds the foreground.
			{
				static wchar_t lastState[320];
				wchar_t holder[64] = L"nobody";
				if (now == start.window) wcscpy_s(holder, L"Start");
				else if (now == search.window) wcscpy_s(holder, L"Search");
				else if (now)
				{
					wchar_t name[40]{};
					GetClassNameW(now, name, ARRAYSIZE(name));
					DWORD pid{};
					GetWindowThreadProcessId(now, &pid);
					swprintf_s(holder, L"\"%s\" pid %lu", name, pid);
				}
				wchar_t state[320];
				swprintf_s(state, L"show %d open %d start %d (cloaked %lu, on %d, was up %d) search cloaked %lu on %d, focused %d closing %d met %d, fg %s",
					show, open, startShown, start.cloaked, start.onScreen, startWasUp, search.cloaked, search.onScreen, focused, closing, met, holder);
				if (wcscmp(state, lastState))
				{
					wcscpy_s(lastState, state);
					wchar_t line[480];
					swprintf_s(line, L"start glass: %s; start %ld,%ld %ldx%ld, search %ld,%ld %ldx%ld", state,
						start.rect.left, start.rect.top, start.rect.right - start.rect.left, start.rect.bottom - start.rect.top,
						search.rect.left, search.rect.top, search.rect.right - search.rect.left, search.rect.bottom - search.rect.top);
					Log(line);
				}
			}
#endif
			// Both TAPs say the moment their flyout moves, and the cloak watcher the moment one uncloaks, which is how an
			// opening shows up. While the glass is out, or Start or Search holds the foreground, the foreground is checked
			// every 8 ms, and every 4 ms while the glass moves. Windows wakes a process only every 16 ms unless it asks for
			// finer timing, so it asks then, and only then. Moving the glass up onto the screen asks for a paint each time,
			// which woke the wait at once and spun it, so paints wait for the next turn. At rest nothing needs the clock
			// sooner than every half second (the setting, the TAPs' wake, a new Start), so the wait lasts 250 ms then.
			const bool held = now && (now == start.window || now == search.window);
			const bool lensBusy = waitingForRest || lensController.Active();
			const bool hurry = shown || held || slideAt || anchorAt || openAt || lensBusy;
			if (hurry != hurried)
			{
				if (hurry) timeBeginPeriod(1);
				else timeEndPeriod(1);
				hurried = hurry;
				g_watchFast = hurry;
				if (hurry) SetEvent(g_watchWake);
			}
			if (lensController.Active() && !lensController.WaitingForHide())
			{
				// Exact 1:1 vblank pacing during Start Open and Close so every rendered frame hits one DWM composition
				// with zero dropped/stuttered backbuffers.
				if (FAILED(DwmFlush())) Sleep(8);
			}
			else
			{
				const bool moving = slideAt || anchorAt || openAt || lensBusy || ms - seenAt < 100;
				HANDLE moved[3];
				DWORD count{};
				for (const auto& surface : surfaces) if (surface.moved) moved[count++] = surface.moved;
				if (g_cloakChanged) moved[count++] = g_cloakChanged;
				MsgWaitForMultipleObjects(count, moved, FALSE, !hurry ? 250 : moving ? 4 : 8, QS_ALLINPUT & ~QS_PAINT);
			}
		}
	}
}
