// Exact Windows 11 taskbar button locator using UI Automation (single cached RPC call)
// + live FluidGlassTaskbarPill top-edge query. Shared by explorermotion.cpp and appmotion.h.
#pragma once
#include <windows.h>
#include <uiautomation.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cwctype>
#include <string>
#include <vector>
#include "pillshare.h"
#include "../Common/WindowButton.hpp"
#include "../Common/PillWave.hpp"

namespace TaskbarAnchor
{
	using Microsoft::WRL::ComPtr;

	struct ButtonInfo
	{
		std::wstring nameLower;
		std::wstring cleanNameLower;
		std::wstring autoIdLower;
		RECT rect{};
		bool running{};
	};

	inline std::wstring ToLower(const std::wstring& s)
	{
		std::wstring out = s;
		for (wchar_t& c : out) c = static_cast<wchar_t>(towlower(c));
		return out;
	}

	inline std::wstring StripRunningSuffix(const std::wstring& name)
	{
		// Windows 11 taskbar names look like "File Explorer - 1 running window" or "Notepad - 2 running windows"
		const size_t pos = name.rfind(L" - ");
		if (pos != std::wstring::npos && name.find(L"running", pos) != std::wstring::npos)
			return name.substr(0, pos);
		return name;
	}

	inline bool GetProcessExeLower(HWND window, std::wstring& fullLower, std::wstring& stemLower)
	{
		DWORD pid{};
		if (!window || !GetWindowThreadProcessId(window, &pid) || !pid) return false;
		const HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
		if (!proc) return false;
		wchar_t path[MAX_PATH * 2]{};
		DWORD len = ARRAYSIZE(path);
		const bool ok = QueryFullProcessImageNameW(proc, 0, path, &len) != FALSE && len > 0;
		CloseHandle(proc);
		if (!ok) return false;
		fullLower = ToLower(std::wstring(path, len));
		const size_t slash = fullLower.rfind(L'\\');
		std::wstring base = (slash != std::wstring::npos) ? fullLower.substr(slash + 1) : fullLower;
		const size_t dot = base.rfind(L'.');
		stemLower = (dot != std::wstring::npos) ? base.substr(0, dot) : base;
		return !stemLower.empty();
	}

	// Finds the floating apps pill rect and its visual top edge (compensating for IdlePad transparent headroom).
	inline bool FindAppsPill(const MONITORINFO& mi, RECT& outPillRect, LONG& outPillTop)
	{
		RECT best{};
		LONG bestTop{};
		int bestWidth = 0;
		for (HWND pill = FindWindowExW(nullptr, nullptr, L"FluidGlassTaskbarPill", nullptr); pill;
			pill = FindWindowExW(nullptr, pill, L"FluidGlassTaskbarPill", nullptr))
		{
			RECT pr{};
			if (!IsWindowVisible(pill) || !GetWindowRect(pill, &pr)) continue;
			const POINT mid{ (pr.left + pr.right) / 2, (pr.top + pr.bottom) / 2 };
			if (!PtInRect(&mi.rcMonitor, mid)) continue;
			const int w = pr.right - pr.left;
			// The apps pill is the widest pill on the monitor (tray & clock pills are narrower on the right).
			if (w > bestWidth && pr.bottom > pr.top + 8)
			{
				LONG top = pr.top;
				if (const auto packed = static_cast<std::uint64_t>(reinterpret_cast<ULONG_PTR>(GetPropW(pill, OpenGlass::PillWave::Property))))
				{
					const auto wave = OpenGlass::PillWave::Unpack(packed);
					if (wave.topPad > 0.f)
					{
						const float s = (std::max)(0.5f, GetDpiForWindow(pill) / 96.f);
						top += static_cast<LONG>(std::lround(wave.topPad * s));
					}
				}
				best = pr;
				bestTop = top;
				bestWidth = w;
			}
		}
		if (bestWidth <= 0) return false;
		outPillRect = best;
		outPillTop = bestTop;
		return true;
	}

	inline HWND FindTrayForMonitor(HMONITOR mon)
	{
		const HWND primary = FindWindowW(L"Shell_TrayWnd", nullptr);
		if (primary && MonitorFromWindow(primary, MONITOR_DEFAULTTONEAREST) == mon) return primary;
		for (HWND sec = FindWindowExW(nullptr, nullptr, L"Shell_SecondaryTrayWnd", nullptr); sec;
			sec = FindWindowExW(nullptr, sec, L"Shell_SecondaryTrayWnd", nullptr))
		{
			if (MonitorFromWindow(sec, MONITOR_DEFAULTTONEAREST) == mon) return sec;
		}
		return primary;
	}

	// Single-RPC cached UIA scan of all taskbar buttons on the monitor's tray.
	inline std::vector<ButtonInfo> ScanTaskbarButtons(HWND tray, const RECT& appsBounds)
	{
		std::vector<ButtonInfo> out;
		if (!tray || !IsWindow(tray)) return out;

		thread_local ComPtr<IUIAutomation> tl_uia;
		thread_local bool tl_comInit{};
		if (!tl_comInit)
		{
			CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
			tl_comInit = true;
		}
		if (!tl_uia)
		{
			if (FAILED(CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&tl_uia))) || !tl_uia)
				return out;
		}

		ComPtr<IUIAutomationElement> root;
		if (FAILED(tl_uia->ElementFromHandle(tray, &root)) || !root) return out;

		VARIANT varBtn{};
		varBtn.vt = VT_I4;
		varBtn.lVal = UIA_ButtonControlTypeId;
		ComPtr<IUIAutomationCondition> cond;
		if (FAILED(tl_uia->CreatePropertyCondition(UIA_ControlTypePropertyId, varBtn, &cond)) || !cond) return out;

		ComPtr<IUIAutomationCacheRequest> req;
		if (FAILED(tl_uia->CreateCacheRequest(&req)) || !req) return out;
		req->AddProperty(UIA_NamePropertyId);
		req->AddProperty(UIA_AutomationIdPropertyId);
		req->AddProperty(UIA_BoundingRectanglePropertyId);

		ComPtr<IUIAutomationElementArray> elems;
		if (FAILED(root->FindAllBuildCache(TreeScope_Descendants, cond.Get(), req.Get(), &elems)) || !elems) return out;

		int count = 0;
		elems->get_Length(&count);
		for (int i = 0; i < count; ++i)
		{
			ComPtr<IUIAutomationElement> el;
			if (FAILED(elems->GetElement(i, &el)) || !el) continue;
			RECT rc{};
			if (FAILED(el->get_CachedBoundingRectangle(&rc))) continue;
			if (rc.right <= rc.left + 8 || rc.bottom <= rc.top + 8) continue;
			const LONG midX = (rc.left + rc.right) / 2;
			if (!IsRectEmpty(&appsBounds) && (midX < appsBounds.left - 8 || midX > appsBounds.right + 8)) continue;

			BSTR bName{}, bAuto{};
			el->get_CachedName(&bName);
			el->get_CachedAutomationId(&bAuto);
			std::wstring name = bName ? std::wstring(bName) : L"";
			std::wstring autoId = bAuto ? std::wstring(bAuto) : L"";
			if (bName) SysFreeString(bName);
			if (bAuto) SysFreeString(bAuto);

			std::wstring nameL = ToLower(name);
			std::wstring autoL = ToLower(autoId);
			// Skip system shell chrome buttons (Start, Search, Task View, Widgets)
			if (nameL == L"start" || nameL == L"search" || nameL == L"task view" || nameL == L"widgets"
				|| autoL == L"startbutton" || autoL == L"searchbutton" || autoL == L"taskviewbutton")
				continue;

			ButtonInfo bi;
			bi.nameLower = nameL;
			bi.cleanNameLower = StripRunningSuffix(nameL);
			bi.autoIdLower = autoL;
			bi.rect = rc;
			bi.running = (nameL.find(L"running") != std::wstring::npos) || (nameL.find(L" - ") != std::wstring::npos);
			out.push_back(std::move(bi));
		}
		return out;
	}

	// The process decides first: File Explorer, or the window's exe in the button's AppID or name. A window title can
	// name another app ("Open Fluid Glass notes" in a text editor is not Open Fluid Glass), so the title only chooses
	// between buttons of the same process (a Chrome web app next to Chrome), or finds the button when no AppID names
	// the process.
	inline int ScoreButton(const ButtonInfo& b, const std::wstring& titleL, const std::wstring& exeFullL,
		const std::wstring& exeStemL, bool isExplorer)
	{
		int identity = 0;
		if (isExplorer)
		{
			if (b.autoIdLower.find(L"windows.explorer") != std::wstring::npos
				|| b.cleanNameLower == L"file explorer"
				|| b.cleanNameLower.find(L"explorer") != std::wstring::npos)
				identity = (std::max)(identity, 130);
		}
		if (!exeFullL.empty() && b.autoIdLower.find(exeFullL) != std::wstring::npos)
			identity = (std::max)(identity, 120);
		if (!exeStemL.empty() && exeStemL.size() >= 3)
		{
			const std::wstring needleExe = L"\\" + exeStemL + L".exe";
			if (b.autoIdLower.find(needleExe) != std::wstring::npos)
				identity = (std::max)(identity, 115);
			else if (b.autoIdLower.find(exeStemL) != std::wstring::npos)
				identity = (std::max)(identity, 90);
			if (b.cleanNameLower.find(exeStemL) != std::wstring::npos)
				identity = (std::max)(identity, 80);
		}
		int score = 0;
		if (!titleL.empty() && !b.cleanNameLower.empty())
		{
			if (titleL == b.cleanNameLower)
				score = (std::max)(score, 110);
			else if (titleL.size() > b.cleanNameLower.size() + 3
				&& titleL.compare(titleL.size() - b.cleanNameLower.size(), b.cleanNameLower.size(), b.cleanNameLower) == 0)
				score = (std::max)(score, 100);
			else if (titleL.rfind(b.cleanNameLower, 0) == 0 || b.cleanNameLower.rfind(titleL, 0) == 0)
				score = (std::max)(score, 95);
			else if (b.cleanNameLower.size() >= 4 && titleL.find(b.cleanNameLower) != std::wstring::npos)
				score = (std::max)(score, 75);
			else if (titleL.size() >= 4 && b.cleanNameLower.find(titleL) != std::wstring::npos)
				score = (std::max)(score, 70);
			else
			{
				// Word overlap (e.g. "Open Fluid Glass (Beta)" vs "Open Fluid Glass" or "Fluid Glass")
				int matchedWords = 0;
				size_t i = 0;
				while (i < b.cleanNameLower.size())
				{
					while (i < b.cleanNameLower.size() && !iswalnum(b.cleanNameLower[i])) ++i;
					size_t j = i;
					while (j < b.cleanNameLower.size() && iswalnum(b.cleanNameLower[j])) ++j;
					if (j - i >= 4)
					{
						const std::wstring word = b.cleanNameLower.substr(i, j - i);
						if (titleL.find(word) != std::wstring::npos || exeStemL.find(word) != std::wstring::npos)
							++matchedWords;
					}
					i = j;
				}
				if (matchedWords >= 2) score = (std::max)(score, 85);
				else if (matchedWords == 1) score = (std::max)(score, 50);
			}
		}
		if (identity == 0 && score == 0) return 0;
		// Title and running add at most 125, less than one step of identity.
		return identity * 1000 + score + (b.running ? 15 : 0);
	}

	// Reads the live taskbar button list published directly by pilltap.dll inside explorer.exe (0.001 ms, zero UIA RPC).
	inline std::vector<ButtonInfo> ReadPillShareButtons(const RECT& trayRect)
	{
		std::vector<ButtonInfo> out;
		thread_local HANDLE tl_map{};
		thread_local const PillShare* tl_view{};
		if (!tl_view)
		{
			tl_map = OpenFileMappingW(FILE_MAP_READ, FALSE, PillShareName);
			if (tl_map) tl_view = static_cast<const PillShare*>(MapViewOfFile(tl_map, FILE_MAP_READ, 0, 0, sizeof(PillShare)));
			if (!tl_view && tl_map) { CloseHandle(tl_map); tl_map = nullptr; }
		}
		if (!tl_view) return out;
		PillShare copy{};
		for (int attempt = 0; attempt < 4; ++attempt)
		{
			const LONG before = tl_view->sequence;
			if (before & 1) continue;
			copy = *tl_view;
			if (tl_view->sequence == before) break;
		}
		const LONG count = std::clamp<LONG>(copy.buttonCount, 0, static_cast<LONG>(PillMaxButtons));
		for (LONG i = 0; i < count; ++i)
		{
			const PillButton& b = copy.buttons[i];
			std::wstring nameL(b.name);
			std::wstring autoL(b.autoId);
			if (nameL == L"start" || nameL == L"search" || nameL == L"task view" || nameL == L"widgets"
				|| autoL == L"startbutton" || autoL == L"searchbutton" || autoL == L"taskviewbutton")
				continue;
			ButtonInfo bi;
			bi.nameLower = nameL;
			bi.cleanNameLower = StripRunningSuffix(nameL);
			bi.autoIdLower = autoL;
			const LONG sx = trayRect.left + b.centerX;
			bi.rect = { sx - 20, trayRect.top, sx + 20, trayRect.bottom };
			bi.running = (nameL.find(L"running") != std::wstring::npos) || (nameL.find(L" - ") != std::wstring::npos);
			out.push_back(std::move(bi));
		}
		return out;
	}

	// Computes the exact physical-pixel anchor point on the floating taskbar pill for `window`.
	// If `preferCursor` is true and the cursor is currently on the apps pill, uses the cursor X immediately (0 ms).
	// `matched`, when given, tells whether a taskbar button was matched to the window (not the cursor or the pill's middle).
	inline POINT Find(HWND window, const RECT& frame, bool preferCursor = false, bool* matched = nullptr)
	{
		if (matched) *matched = false;
		const HMONITOR mon = MonitorFromRect(&frame, MONITOR_DEFAULTTONEAREST);
		MONITORINFO mi{ sizeof(mi) };
		if (!mon || !GetMonitorInfoW(mon, &mi))
			return { (frame.left + frame.right) / 2, frame.bottom };

		RECT pillRect{};
		LONG pillTop = mi.rcWork.bottom;
		const bool hasPill = FindAppsPill(mi, pillRect, pillTop);
		const LONG fallbackX = hasPill ? (pillRect.left + pillRect.right) / 2 : (mi.rcWork.left + mi.rcWork.right) / 2;

		const HWND tray = FindTrayForMonitor(mon);
		RECT trayRect{};
		const bool hasTray = tray && GetWindowRect(tray, &trayRect);

		if (preferCursor)
		{
			POINT cur{};
			if (GetCursorPos(&cur) && PtInRect(&mi.rcMonitor, cur))
			{
				const bool onTray = hasTray && cur.y >= (std::min)(trayRect.top, pillTop) - 10 && cur.y <= trayRect.bottom + 4;
				const bool onPillX = !hasPill || (cur.x >= pillRect.left && cur.x <= pillRect.right);
				if (onTray && onPillX)
					return { cur.x, pillTop };
			}
		}

		if (window && IsWindow(window) && hasTray)
		{
			wchar_t titleBuf[256]{};
			GetWindowTextW(window, titleBuf, ARRAYSIZE(titleBuf));
			wchar_t clsBuf[64]{};
			GetClassNameW(window, clsBuf, ARRAYSIZE(clsBuf));
			const bool isExplorer = wcscmp(clsBuf, L"CabinetWClass") == 0;
			const std::wstring titleL = ToLower(titleBuf);
			std::wstring exeFullL, exeStemL;
			GetProcessExeLower(window, exeFullL, exeStemL);

			// Primary source: live XAML repeater buttons published by pilltap.dll inside explorer.exe (0.001 ms!)
			auto buttons = ReadPillShareButtons(trayRect);
			// Fallback: UIA scan only if PillShare had no buttons yet
			if (buttons.empty()) buttons = ScanTaskbarButtons(tray, hasPill ? pillRect : RECT{});

			int bestScore = 0;
			LONG bestX = fallbackX;
			for (const auto& b : buttons)
			{
				const int sc = ScoreButton(b, titleL, exeFullL, exeStemL, isExplorer);
				if (sc > bestScore)
				{
					bestScore = sc;
					bestX = (b.rect.left + b.rect.right) / 2;
				}
			}
			if (bestScore >= 45)
			{
				if (matched) *matched = true;
				return { bestX, pillTop };
			}
		}

		return { fallbackX, pillTop };
	}

	// Do not steer a cinematic effect to an arbitrary cursor or pill centre.
	inline POINT Cinematic(HWND window, const RECT& frame)
	{
		POINT center{};
		const HMONITOR monitor = MonitorFromRect(&frame, MONITOR_DEFAULTTONEAREST);
		if (OpenGlass::WindowButton::Center(window, center) && MonitorFromPoint(center, MONITOR_DEFAULTTONULL) == monitor)
		{
			return center;
		}
		bool matched{};
		POINT button = Find(window, frame, false, &matched);
		if (matched)
		{
			RECT bar{};
			if (auto tray = FindTrayForMonitor(monitor); tray && GetWindowRect(tray, &bar))
			{
				button.y = std::midpoint(bar.top, bar.bottom);
			}
			return button;
		}
		return { std::midpoint(frame.left, frame.right), std::midpoint(frame.top, frame.bottom) };
	}
}
