#pragma once
#include "motioncue.h"
#include "../Common/PillWave.hpp"
#include <algorithm>
#include <cmath>
#include <cwchar>

namespace DockMotion
{
	constexpr UINT_PTR Timer = 0x4D43;
	// Logical pixels of permanent transparent headroom above each bottom taskbar pill so upward crests
	// (up to ~13.5 logical px for Start open/close) deform the real Fluid Glass inside OpenGlass.dll
	// with ZERO HWND resize on wave start/end (completely eliminating the tall-pill flash).
	constexpr float TopPadLogical = 16.f;

	inline const wchar_t* NameOf(MotionCue::Kind kind)
	{
		return kind == MotionCue::Fold ? L"fold" : kind == MotionCue::Seam ? L"seam" : kind == MotionCue::StartOpen ? L"start open" : L"start close";
	}

	inline std::uint64_t PackIdlePad()
	{
		OpenGlass::PillWave::State s{};
		s.kind = OpenGlass::PillWave::IdlePad;
		s.phase = 0.f;
		s.anchorX = 0.f;
		s.topPad = TopPadLogical;
		return OpenGlass::PillWave::Pack(s);
	}

	// Drives the taskbar pill's liquid top-edge wave directly inside OpenGlass.dll's DWM shader via
	// the OpenFluidGlass.PillWave.v1 window property. No overlay window, no BitBlt, no z-order fight,
	// no taskbar icon distortion, and zero HWND resize race.
	class Rim
	{
	public:
		// Where each ripple's lines go, for the -dev log. Left empty, nothing is measured.
		void (*note)(const wchar_t*) = nullptr;

		bool Active() const { return m_active; }
		bool IsWaving(HWND pill) const { return m_active && pill && pill == m_pill; }

		// Keeps IdlePad installed on a pill with permanent headroom so DWM never renders topPad=0
		// on a taller pill HWND. Called by Follow() before SetWindowPos.
		void EnsureIdlePad(HWND pill, bool keepHeadroom)
		{
			if (!pill || !IsWindow(pill) || IsWaving(pill)) return;
			const auto want = keepHeadroom
				? reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(PackIdlePad()))
				: nullptr;
			if (GetPropW(pill, OpenGlass::PillWave::Property) == want) return;
			if (want) SetPropW(pill, OpenGlass::PillWave::Property, want);
			else RemovePropW(pill, OpenGlass::PillWave::Property);
			RedrawWindow(pill, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME);
		}

		void Stop(HWND host, const wchar_t* why = nullptr, bool keepHeadroom = true)
		{
			if (!m_active) return;
			if (why) Say(L"wave %s ended: %s, %d frames", NameOf(m_kind), why, m_frames);
			KillTimer(host, Timer);
			if (m_periodSet)
			{
				timeEndPeriod(1);
				m_periodSet = false;
			}
			const HWND oldPill = m_pill;
			m_active = false;
			m_pill = nullptr;
			if (oldPill && IsWindow(oldPill))
			{
				if (keepHeadroom)
				{
					// Return straight to IdlePad (keeping topPad=16) so the pill height never flashes.
					const auto idle = reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(PackIdlePad()));
					SetPropW(oldPill, OpenGlass::PillWave::Property, idle);
				}
				else
				{
					RemovePropW(oldPill, OpenGlass::PillWave::Property);
				}
				RedrawWindow(oldPill, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_UPDATENOW | RDW_FRAME);
			}
		}

		bool Begin(HWND host, HWND pill, MotionCue::Kind kind, LONG x, bool hasHeadroom)
		{
			BOOL enabled = TRUE;
			DWORD flag = 1;
			const auto readFlag = [&](HKEY key)
			{
				DWORD n = sizeof(flag);
				return RegGetValueW(key, L"Software\\Microsoft\\Windows\\DWM", L"FluidGlassMotion", RRF_RT_REG_DWORD, nullptr, &flag, &n);
			};
			if (readFlag(HKEY_CURRENT_USER) != ERROR_SUCCESS && readFlag(HKEY_LOCAL_MACHINE) != ERROR_SUCCESS) flag = 1;
			if (!flag || (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0) && !enabled))
			{
				Say(L"wave %s skipped: motion is off", NameOf(kind));
				return false;
			}
			if (!hasHeadroom)
			{
				Say(L"wave %s skipped: no bottom headroom", NameOf(kind));
				return false;
			}
			RECT r{};
			if (!pill || !IsWindowVisible(pill) || !GetWindowRect(pill, &r))
			{
				Say(L"wave %s skipped: no pill shown", NameOf(kind));
				return false;
			}
			const float scale = (std::max)(0.5f, GetDpiForWindow(pill) / 96.f);
			const LONG padPx = static_cast<LONG>(std::lround(TopPadLogical * scale));
			const LONG baseH = (r.bottom - r.top) - padPx;
			if (r.right - r.left < baseH || baseH < 12)
			{
				Say(L"wave %s skipped: pill %ldx%ld", NameOf(kind), r.right - r.left, baseH);
				return false;
			}
			MONITORINFO monitor{ sizeof(monitor) };
			if (!GetMonitorInfoW(MonitorFromWindow(pill, MONITOR_DEFAULTTONEAREST), &monitor) || (r.top + padPx) < (monitor.rcMonitor.top + monitor.rcMonitor.bottom) / 2)
			{
				Say(L"wave %s skipped: the taskbar is not at the bottom", NameOf(kind));
				return false;
			}
			const bool startAnchor = kind == MotionCue::StartOpen || kind == MotionCue::StartClose;
			if (!startAnchor && (x < r.left - 32 || x > r.right + 32))
			{
				Say(L"wave %s skipped: x %ld is outside the pill, %ld to %ld", NameOf(kind), x, r.left, r.right);
				return false;
			}

			if (m_active && m_pill && m_pill != pill) Stop(host, L"switched pill", true);
			else if (m_active) Say(L"wave %s replaced by %s after %d frames", NameOf(m_kind), NameOf(kind), m_frames);

			m_pill = pill;
			m_kind = kind;
			m_scale = scale;
			m_startAnchor = startAnchor;
			m_screenX = x;
			m_begin = GetTickCount64();
			m_frames = 0;
			m_active = true;

			if (!m_periodSet)
			{
				timeBeginPeriod(1);
				m_periodSet = true;
			}
			if (!SetTimer(host, Timer, 10, nullptr))
			{
				Say(L"wave %s skipped: no timer", NameOf(kind));
				Stop(host, nullptr, true);
				return false;
			}
			Publish(r, 0.f);
			Say(L"wave %s started on pill %ld,%ld %ldx%ld (scale %.2f)", NameOf(kind), r.left, r.top, r.right - r.left, baseH, m_scale);
			return true;
		}

		void Frame(HWND host)
		{
			if (!m_active) return;
			RECT current{};
			if (!m_pill || !IsWindow(m_pill) || !IsWindowVisible(m_pill) || !GetWindowRect(m_pill, &current))
			{
				Stop(host, L"the pill hid", true);
				return;
			}
			const float elapsed = static_cast<float>(GetTickCount64() - m_begin);
			float t = 0.f;
			switch (m_kind)
			{
			case MotionCue::Fold:
				// Matches GIF 01: funnel reaches taskbar at ~45% of 340 ms minimize, then depresses and releases outward crests.
				t = (elapsed - 155.f) / 310.f;
				break;
			case MotionCue::Seam:
				// Fired halfway through close (t = 0.42 of 280 ms), matching GIF 02 twin outward crests.
				t = elapsed / 280.f;
				break;
			case MotionCue::StartOpen:
				// Covers anticipation swell + rightward travelling crest across Start lens open (GIF 03).
				t = elapsed / 340.f;
				break;
			case MotionCue::StartClose:
				// Reverse crest returning to Start button across Start lens close (GIF 03).
				t = elapsed / 280.f;
				break;
			default:
				Stop(host, L"unknown kind", true);
				return;
			}
			if (t >= 1.f)
			{
				Stop(host, L"done", true);
				return;
			}

			++m_frames;
			Publish(current, (std::max)(0.f, t));
		}

	private:
		void Publish(const RECT& r, float phase)
		{
			const float pillW = static_cast<float>(r.right - r.left) / m_scale;
			float anchorLogical = m_startAnchor
				? (std::min)(0.5f * pillW, 25.f)
				: static_cast<float>(m_screenX - r.left) / m_scale;
			anchorLogical = std::clamp(anchorLogical, 8.f, (std::max)(8.f, pillW - 8.f));

			OpenGlass::PillWave::State s{};
			s.kind = static_cast<unsigned>(m_kind);
			s.phase = std::clamp(phase, 0.f, 1.f);
			s.anchorX = anchorLogical;
			s.topPad = TopPadLogical;

			const auto packed = OpenGlass::PillWave::Pack(s);
			SetPropW(m_pill, OpenGlass::PillWave::Property, reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(packed)));
			RedrawWindow(m_pill, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_UPDATENOW | RDW_FRAME);
		}

		template <typename... Args> void Say(const wchar_t* format, Args... args) const
		{
			if (!note) return;
			wchar_t line[320];
			swprintf_s(line, format, args...);
			note(line);
		}

		HWND m_pill{};
		MotionCue::Kind m_kind{ MotionCue::Fold };
		LONG m_screenX{};
		float m_scale{ 1.f };
		ULONGLONG m_begin{};
		int m_frames{};
		bool m_active{};
		bool m_startAnchor{};
		bool m_periodSet{};
	};
}
