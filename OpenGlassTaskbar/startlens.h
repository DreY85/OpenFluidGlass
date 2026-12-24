// Direct3D 11 + DirectComposition optical animation overlay for Start Menu Open & Close,
// All motion collections share the same fold timeline, paced with DwmFlush.
// A cold open animates the glass itself until the live Start menu is ready.
// Included by pillhost.cpp before startglass.h.
#pragma once
#include <d3d11.h>
#include <new>
#include <dxgi1_3.h>
#include <dcomp.h>
#include <wrl/client.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <exception>
#include <future>
#include <vector>
#include "GlassMotion.h"
#include "../Common/PillWave.hpp"
#include "../Common/MotionSettings.hpp"

namespace StartLens
{
	using Microsoft::WRL::ComPtr;
	using Clock = std::chrono::steady_clock;

	inline constexpr wchar_t kOverlayClass[] = L"FluidGlassStartLens";
	inline constexpr float kOpenDurationMs = 360.f;
	inline constexpr float kCloseDurationMs = 340.f;
	inline constexpr float kShortCloseMs = 180.f;	// the least a fold that had to wait for the menu still gets
	inline constexpr float kStillMenuMs = 24.f;	// after a dismissal the menu has not visibly moved for this long
	// A picture put up at a dismissal goes again if Start has not said by then that it hides its menu: the menu slides 8 px in this time.
	inline constexpr float kPictureFirstMs = 50.f;
	inline constexpr float kHiddenGoneMs = 100.f;	// from Start hiding its menu on, it is gone by now even without the compositor's word
	// Windows slides its menu out within 140 ms of the dismissal (measured on a recording). Past this it is gone even if Start never replied.
	inline constexpr float kNativeGoneMs = 160.f;
	// Room around the menu for what the styles throw past it. Measured over all of them: 167 px sideways, 150 below, 116
	// above. The surface used to end 56 px out and right at the menu's bottom, which cut their light off in a straight line.
	inline constexpr float kOverlayPadLogical = 176.f;

	inline LRESULT CALLBACK OverlayProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
	{
		switch (message)
		{
		case WM_NCHITTEST: return HTTRANSPARENT;
		case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
		}
		return DefWindowProcW(window, message, wParam, lParam);
	}

	inline bool MotionEnabled()
	{
		DWORD flag = 1;
		const auto read = [&](HKEY key)
		{
			DWORD n = sizeof(flag);
			return RegGetValueW(key, L"Software\\Microsoft\\Windows\\DWM", L"FluidGlassMotion", RRF_RT_REG_DWORD, nullptr, &flag, &n);
		};
		if (read(HKEY_CURRENT_USER) != ERROR_SUCCESS && read(HKEY_LOCAL_MACHINE) != ERROR_SUCCESS) flag = 1;
		BOOL animate = TRUE;
		if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animate, 0) && !animate) return false;
		return flag != 0;
	}

	inline void ApplyGlassLens(HWND glass, float phase, float anchorLogicalX)
	{
		if (!glass || !IsWindow(glass)) return;
		OpenGlass::PillWave::State s{};
		s.kind = OpenGlass::PillWave::StartLens;
		s.phase = std::clamp(phase, 0.f, 1.f);
		s.anchorX = anchorLogicalX;
		s.topPad = 0.f;
		const auto packed = OpenGlass::PillWave::Pack(s);
		SetPropW(glass, OpenGlass::PillWave::Property, reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(packed)));
		RedrawWindow(glass, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_UPDATENOW | RDW_FRAME);
	}

	inline void ClearGlassLens(HWND glass)
	{
		if (!glass || !IsWindow(glass)) return;
		if (GetPropW(glass, OpenGlass::PillWave::Property))
		{
			RemovePropW(glass, OpenGlass::PillWave::Property);
			RedrawWindow(glass, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_UPDATENOW | RDW_FRAME);
		}
	}

	class Controller
	{
	public:
		bool ActiveClose() const { return m_mode == Mode::Closing; }
		bool WaitingForHide() const { return ActiveClose() && m_waitForHide; }
		bool ActiveOpen() const { return m_mode == Mode::Opening; }
		bool Active() const { return m_mode != Mode::Idle; }
		bool FinishingOpen() const { return m_mode == Mode::Opening && m_finishing; }
		// What Start's glass goes under. On top of the picture it blurred and darkened it for the last frames of an opening.
		HWND Cover() const { return m_overlay && IsWindowVisible(m_overlay) ? m_overlay : HWND_TOPMOST; }

		// A picture recent enough to stand in for the menu: what shows through its glass has hardly changed since.
		bool HasKept(const RECT& rest, float scale) const
		{
			return !m_keptPixels.empty() && EqualRect(&rest, &m_keptRect) && scale == m_keptScale
				&& m_keptAt && GetTickCount64() - m_keptAt <= 15000;
		}

		// What an opening starts with, whatever its age. An empty plate flew in instead whenever Start had been closed for
		// 15 s. Start opens on its first page, so the first picture of a visit suits it best, not the last one, which may
		// have been scrolled. Null without a picture of this size and mode.
		const std::vector<UINT32>* OpeningPicture(const RECT& rest, float scale) const
		{
			const bool light = LightMode();
			const bool kept = !m_keptPixels.empty() && EqualRect(&rest, &m_keptRect) && scale == m_keptScale && light == m_keptLight;
			const bool first = !m_firstPixels.empty() && EqualRect(&rest, &m_firstRect) && scale == m_firstScale && light == m_firstLight;
			return kept && (m_keptFirst || !first) ? &m_keptPixels : first ? &m_firstPixels : nullptr;
		}

		bool ReadyForClose(const RECT& rest, float scale) const
		{
			return m_mode == Mode::Idle && m_overlay && m_chain && m_target && m_tex2d && m_texture
				&& m_texW == rest.right - rest.left && m_texH == rest.bottom - rest.top && HasKept(rest, scale);
		}

		void InvalidateSnapshot()
		{
			m_firstPixels = {};
			DropRecent();
		}

		// Only the last picture goes, as it may show Search. The first one of the visit was taken well before.
		void DropRecent()
		{
			m_keptPixels = {};
			m_keptAt = 0;
			DropShot();
		}

		// A new wallpaper or accent colour only shows through the glass. The menu itself is still right for the next opening.
		void AgeSnapshot()
		{
			m_keptAt = 0;
			DropShot();
		}

		// A copy under way was meant for a menu at rest. Once the menu moves, hides or is pressed, it no longer counts.
		void DropShot() { m_shotStale = true; }

		// Hides the reusable overlay without tearing down the SwapChain/DComp target, eliminating
		// the 20-45 ms cold-creation hitch on subsequent Start opens/closes.
		void Stop()
		{
			m_mode = Mode::Idle;
			m_frosted = false;
			m_landing = false;
			m_finishing = false;
			m_finishFrames = 0;
			if (m_overlay && IsWindow(m_overlay))
			{
				ShowWindow(m_overlay, SW_HIDE);
			}
		}

		void StopClose() { if (m_mode == Mode::Closing) Stop(); }

		// Full teardown when Start glass is turned off or device is lost.
		void DestroyAll()
		{
			m_mode = Mode::Idle;
			m_frosted = false;
			m_landing = false;
			m_finishing = false;
			m_finishFrames = 0;
			m_drawn.Reset();
			m_visual.Reset();
			m_compTarget.Reset();
			m_target.Reset();
			m_chain.Reset();
			m_texture.Reset();
			m_frostedView.Reset();
			m_frostedPixels.Reset();
			m_tex2d.Reset();
			m_surfW = m_surfH = 0;
			m_texW = m_texH = 0;
			if (m_overlay)
			{
				DestroyWindow(m_overlay);
				m_overlay = nullptr;
			}
		}

		// Pre-warms D3D11 + reusable padded overlay/SwapChain while Start rests open so Open/Close take <2 ms.
		void Prewarm(HINSTANCE instance, const RECT& rest, float scale)
		{
			if (m_mode != Mode::Idle) return;
			const int w = rest.right - rest.left;
			const int h = rest.bottom - rest.top;
			if (w < 64 || h < 64 || w > 4096 || h > 4096) return;
			const RECT bounds = ComputeBounds(rest, scale);
			const int bw = bounds.right - bounds.left;
			const int bh = bounds.bottom - bounds.top;
			if (m_overlay && m_chain && m_surfW == bw && m_surfH == bh && m_texW == w && m_texH == h) return;
			if (!EnsureDevice(instance)) return;
			EnsureSurface(instance, bounds, w, h);
		}

		// Copies Start with its glass while it rests on screen, for the next close and open. The copy takes DWM about
		// 75 ms, so it is made on another thread and picked up by TakeShot.
		bool BeginShot(const RECT& rest, float scale)
		{
			if (m_mode != Mode::Idle || m_shot.valid()) return false;
			const int w = rest.right - rest.left;
			const int h = rest.bottom - rest.top;
			if (w < 64 || h < 64 || w > 4096 || h > 4096) return false;
			try
			{
				m_shot = std::async(std::launch::async, [rest, scale]
				{
					std::vector<UINT32> pixels;
					if (!CaptureRect(rest, scale, pixels)) pixels.clear();
					return pixels;
				});
			}
			catch (const std::exception&) { return false; }
			m_shotRect = rest;
			m_shotScale = scale;
			m_shotLight = LightMode();
			m_shotAt = GetTickCount64();
			m_shotStale = false;
			return true;
		}

		// Keeps the finished copy, if the menu has stood still since it was asked for. first: none was kept yet this visit.
		bool TakeShot(bool first)
		{
			if (!m_shot.valid() || m_shot.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
			std::vector<UINT32> pixels;
			try { pixels = m_shot.get(); }
			catch (const std::exception&) { return false; }
			if (m_shotStale || pixels.empty()) return false;
			Keep(pixels, first);
			return true;
		}

		void Keep(std::vector<UINT32>& pixels, bool first)
		{
			if (m_keptFirst && !m_keptPixels.empty())
			{
				m_firstPixels.swap(m_keptPixels);
				m_firstRect = m_keptRect;
				m_firstScale = m_keptScale;
				m_firstLight = m_keptLight;
			}
			m_keptPixels.swap(pixels);
			m_keptRect = m_shotRect;
			m_keptScale = m_shotScale;
			m_keptLight = m_shotLight;
			m_keptAt = m_shotAt;
			m_keptFirst = first;
		}

		// Starts the matching style Open animation (phase 1 -> 0, erupting/unfolding from the Start button)
		// Never capture the desktop while the menu is hidden. Without a matching snapshot the
		// same shader animates a glass surface and dissolves into the live menu at the handoff.
		bool BeginOpen(HINSTANCE instance, const RECT& rest, LONG startButtonX, float scale)
		{
			Stop();
			const int w = rest.right - rest.left;
			const int h = rest.bottom - rest.top;
			if (w < 64 || h < 64 || w > 4096 || h > 4096 || !EnsureDevice(instance)) return false;
			const RECT bounds = ComputeBounds(rest, scale);
			if (!EnsureSurface(instance, bounds, w, h)) return false;

			m_rest = rest;
			m_bounds = bounds;
			m_scale = (std::max)(0.5f, scale);
			m_anchorX = static_cast<float>(std::clamp(startButtonX, rest.left, rest.right) - bounds.left);
			const DWORD selection = GlassMotion::ReadSelection();
			const DWORD previous = m_sequence ? m_style : OpenGlass::MotionSettings::StyleCount;
			m_style = OpenGlass::MotionSettings::Pick(selection, static_cast<DWORD>(GetTickCount64()) ^ (++m_sequence * 0x9e3779b9u), previous);
			m_hasStyle = true;
			m_layer = GlassMotion::FoldLayer(m_style);
			// The film has already disappeared beyond the bottom of the overlay at high
			// fold phases. Spend the same 360 ms on the visible part of its return.
			m_fromPhase = m_layer == GlassMotion::Layer::SoapFold ? 0.68f : 0.98f;
			m_curPhase = m_fromPhase;
			m_durationMs = kOpenDurationMs;
			m_landing = false;
			m_finishing = false;
			m_finishFrames = 0;

			const auto* picture = OpeningPicture(rest, scale);
			// An older picture shows what was behind Start back then, so it dissolves into the live menu, as the plate does.
			m_dissolve = picture != &m_keptPixels || !HasKept(rest, scale);
			const bool ready = picture ? UploadPixels(*picture, w, h) : UploadIntroGlass(w, h);
			if (!ready || !DrawPhase(m_fromPhase, false))
			{
				ResetDevice();
				return false;
			}
			if (!ShowOverlay()) return false;

			m_begin = Clock::now();
			m_mode = Mode::Opening;
			return true;
		}

		// Prepare the snapshot off screen. A topmost app window is not guaranteed
		// to cover Start, so its icons go up only while the native menu still stands
		// in the same place. A reversal already owns the visible overlay.
		template <typename Fn>
		bool BeginClose(HINSTANCE instance, const RECT& rest, LONG startButtonX, float scale, float startProgress, Fn&& onCaptured, bool sliding = false, bool preparing = false)
		{
			const int w = rest.right - rest.left;
			const int h = rest.bottom - rest.top;
			if (w < 64 || h < 64 || w > 4096 || h > 4096) return false;
			if (!EnsureDevice(instance)) return false;

			// If reversing mid-open, reuse the already-uploaded texture & current phase with zero recapture hitch!
			if (m_mode == Mode::Opening && !m_finishing && m_overlay && m_chain && EqualRect(&m_rest, &rest) && m_scale == scale)
			{
				m_waitForHide = false;	// the opening already owns the visible image
				m_landing = false;
				m_fromPhase = m_curPhase;
				m_durationMs = (std::max)(90.f, kCloseDurationMs * (1.f - m_fromPhase));
				m_begin = Clock::now();
				m_mode = Mode::Closing;
				m_finishing = false;
				onCaptured();
				return true;
			}

			Stop();
			const std::vector<UINT32>* uploadSrc = nullptr;
			std::vector<UINT32> freshPixels;
			const bool kept = HasKept(rest, scale);
			if (kept)
			{
				// Reuse the stationary snapshot captured while Start rested open: starts in <1 ms with zero
				// BitBlt hitch and never captures a half-slid-down or already-pre-hidden Start menu.
				uploadSrc = &m_keptPixels;
			}
			else if (!sliding)
			{
				if (!CaptureRect(rest, scale, freshPixels)) return false;
				uploadSrc = &freshPixels;
			}

			const RECT bounds = ComputeBounds(rest, scale);
			if (!EnsureSurface(instance, bounds, w, h)) return false;

			m_rest = rest;
			m_bounds = bounds;
			m_scale = (std::max)(0.5f, scale);
			m_anchorX = static_cast<float>(std::clamp(startButtonX, rest.left, rest.right) - bounds.left);
			const DWORD selection = GlassMotion::ReadSelection();
			if (!m_hasStyle || !((selection >> 8) & (1u << m_style)))
			{
				m_style = OpenGlass::MotionSettings::Pick(selection, static_cast<DWORD>(GetTickCount64()));
			}
			m_layer = GlassMotion::FoldLayer(m_style);
			m_hasStyle = true; // A cancelled button press still belongs to this opening.
			// A styled frame can already rotate or shrink at phase 0.02. Keep an
			// exact, full-size copy while XAML commits the visibility change.
			m_fromPhase = std::clamp(1.f - startProgress, 0.f, 0.92f);
			m_curPhase = m_fromPhase;
			m_durationMs = (std::max)(90.f, kCloseDurationMs * (1.f - m_fromPhase));
			m_finishing = false;
			m_finishFrames = 0;

			// Do not capture a moving or already departed menu. Without a usable
			// still, use the same material as a cold open.
			m_glassOnly = !uploadSrc;
			if (!(uploadSrc ? UploadPixels(*uploadSrc, w, h) : UploadIntroGlass(w, h))
				|| !DrawPhase(m_fromPhase, m_fromPhase == 0.f))
			{
				ResetDevice();
				return false;
			}
			m_waitForHide = true;
			m_previewVisible = false;
			m_preparing = preparing;
			m_slideStarted = sliding;
			// Dismissed any other way, the menu is about to slide, so there is no time to wait for the picture. It goes up
			// together with the request, and about when the icons go. It used to wait for Start's word, two frames of bare glass.
			m_pictureFirst = !preparing && !sliding && kept && m_fromPhase == 0.f;
			// At a press the menu stands still, and Start is asked to hide it only once its picture is on screen under it.
			// Asked first, Start was sometimes the quicker one, and the icons blinked out for up to 67 ms.
			if (preparing && !sliding)
			{
				if (!ShowOverlay()) return false;
				m_previewVisible = true;
				WaitShown();
			}
			else if (m_pictureFirst)
			{
				if (!ShowOverlay()) return false;
				m_previewVisible = true;
			}
			m_begin = Clock::now();
			m_mode = Mode::Closing;
			onCaptured();
			return true;
		}

		// Advances Open or Close by one vblank-locked frame. On Open completion, invokes onRevealLive once the crisp
		// final frame is on screen, so the caller unhides StartMenu + uncloaks StartGlass underneath while the overlay
		// holds that frame for 2 more vblanks (zero blank gap, zero flash).
		template <typename Fn>
		bool Tick(Fn&& onRevealLive, bool committed, bool departed = false, bool moved = false, bool hold = false, bool hidden = false)
		{
			if (m_mode == Mode::Idle) return false;

			if (m_mode == Mode::Opening)
			{
				if (m_finishing)
				{
					if (++m_finishFrames >= 2)
					{
						if (m_dissolve)
						{
							const float elapsed = std::chrono::duration<float, std::milli>(Clock::now() - m_revealAt).count();
							const float t = std::clamp(elapsed / 80.f, 0.f, 1.f);
							if (t < 1.f && DrawPhase(0.f, true, 1.f - t * t * (3.f - 2.f * t))) return true;
						}
						Stop();
						return false;
					}
					return true;
				}
				const float elapsed = std::chrono::duration<float, std::milli>(Clock::now() - m_begin).count();
				const float frac = elapsed / m_durationMs;
				if (frac >= 1.f)
				{
					m_curPhase = 0.f;
					if (!m_landing)
					{
						if (!DrawPhase(0.f, true))
						{
							DestroyAll();
							ResetDevice();
							onRevealLive();
							return false;
						}
						MarkFrame();
						m_landing = true;
						return true;
					}
					// A busy GPU can be frames late with this one, and DWM needs one more to show it. The live menu came up
					// meanwhile, and stood over a picture that was still turned.
					if (!FrameDone(150) || ++m_finishFrames < 2) return true;
					m_landing = false;
					m_revealAt = Clock::now();
					m_finishing = true;
					m_finishFrames = 0;
					onRevealLive();
					return true;
				}
				m_curPhase = m_fromPhase * (1.f - frac);
				if (!DrawPhase(m_curPhase, false))
				{
					DestroyAll();
					ResetDevice();
					onRevealLive();
					return false;
				}
				return true;
			}

			// The shell can start sliding before XAML reports the hide. That changes when
			// the fold may start and the texture we may safely show, never whether the style plays.
			if (m_waitForHide)
			{
				// Once Start hides its menu, where that menu goes no longer shows.
				if (!m_previewVisible || !hidden) m_slideStarted |= moved || departed;
				if (m_preparing && !hold)
				{
					m_preparing = false;
					m_begin = Clock::now();
				}
				if (hold)
				{
					// A mouse-down alone is not a dismissal. The menu stands still, with its picture under it since BeginClose.
					return true;
				}
				const float waited = std::chrono::duration<float, std::milli>(Clock::now() - m_begin).count();
				if (m_previewVisible && !committed && !departed)
				{
					// The picture stays as long as Start's icons are on their way out, or still stand over it.
					if (hidden ? waited < kHiddenGoneMs : m_pictureFirst && !m_slideStarted && waited < kPictureFirstMs) return true;
					if (!hidden)
					{
						// The menu is about to slide, so its picture goes from under it.
						HideOverlay();
						m_previewVisible = false;
					}
				}
				if (m_previewVisible)
				{
					// The picture has stood in for the menu since the dismissal. It folds from there, in the time that is left.
					m_durationMs = (std::max)(kShortCloseMs, m_durationMs - waited);
					m_begin = Clock::now();
				}
				if (!m_previewVisible)
				{
					// Start draws above this overlay. Nothing may show here while its own icons can still be seen:
					// they slid across the fold as a second menu. The glass stays where it is meanwhile.
					if (waited >= m_durationMs)
					{
						Stop();
						return false;
					}
					if (!committed && !departed && waited < kNativeGoneMs) return true;
					if (m_slideStarted || waited > kStillMenuMs)
					{
						// The icons were already on their way, so they do not come back sharp.
						// Once chosen, keep this surface for the entire fold.
						if (!m_glassOnly && !UseFrostedSurface())
						{
							Stop();
							return false;
						}
						// Fold from the glass as it stands, in the time that is left, so its shape never jumps.
						m_durationMs = (std::max)(kShortCloseMs, m_durationMs - waited);
						m_begin = Clock::now();
						m_curPhase = m_fromPhase;
						if (!DrawPhase(m_curPhase, false)) { Stop(); return false; }
					}
					if (!ShowOverlay()) { Stop(); return false; }
				}
				m_waitForHide = false;
				return true;
			}
			const float elapsed = std::chrono::duration<float, std::milli>(Clock::now() - m_begin).count();
			const float frac = elapsed / m_durationMs;
			if (frac >= 1.f)
			{
				Stop();
				return false;
			}
			m_curPhase = m_fromPhase + (1.f - m_fromPhase) * frac;
			if (!DrawPhase(m_curPhase, false))
			{
				DestroyAll();
				ResetDevice();
				return false;
			}
			return true;
		}

	private:
		enum class Mode { Idle, Opening, Closing };

		static RECT ComputeBounds(const RECT& rest, float scale)
		{
			const LONG pad = static_cast<LONG>(std::lround(kOverlayPadLogical * (std::max)(0.5f, scale)));
			RECT b{ rest.left - pad, rest.top - pad, rest.right + pad, rest.bottom + pad };
			MONITORINFO mi{ sizeof(mi) };
			if (GetMonitorInfoW(MonitorFromRect(&rest, MONITOR_DEFAULTTONEAREST), &mi))
			{
				b.left = (std::max)(b.left, mi.rcMonitor.left);
				// Never the whole monitor, or Explorer could take the overlay for a full-screen app and lower the taskbar.
				b.top = (std::max)(b.top, mi.rcMonitor.top + 1);
				b.right = (std::min)(b.right, mi.rcMonitor.right);
				b.bottom = (std::min)(b.bottom, mi.rcMonitor.bottom);
			}
			return b;
		}

		static bool LightMode()
		{
			DWORD light{}, bytes = sizeof(light);
			RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
				L"SystemUsesLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &bytes);
			return light != 0;
		}

		// Cold opens use no screenshot or guessed menu content. Fill the existing GPU texture
		// in place with a tinted sheet, a diagonal reflection and antialiased corners.
		bool UploadIntroGlass(int width, int height)
		{
			DWORD accent = 0xff5489cc;
			BOOL opaque{};
			if (FAILED(DwmGetColorizationColor(&accent, &opaque))) accent = 0xff5489cc;
			const unsigned base = LightMode() ? 152 : 14;
			const unsigned red = base + ((accent >> 16) & 255) / 5;
			const unsigned green = base + ((accent >> 8) & 255) / 5;
			const unsigned blue = base + (accent & 255) / 5;
			const int radius = (std::min)({ static_cast<int>(std::lround(8.f * m_scale)), width / 2, height / 2 });
			D3D11_MAPPED_SUBRESOURCE mapped{};
			if (FAILED(m_context->Map(m_tex2d.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return false;
			const float dx = 1.f / width;
			for (int y = 0; y < height; ++y)
			{
				auto* row = reinterpret_cast<UINT32*>(static_cast<BYTE*>(mapped.pData) + y * mapped.RowPitch);
				const float v = static_cast<float>(y) / height;
				const int edgeY = (std::min)(y, height - 1 - y);
				for (int x = 0; x < width; ++x)
				{
					const float d = x * dx + v * 0.62f - 0.48f;
					const unsigned shine = static_cast<unsigned>(17.f * (1.f - v) + 22.f / (1.f + 45.f * d * d));
					const int edgeX = (std::min)(x, width - 1 - x);
					const unsigned r = red + shine, g = green + shine, b = blue + shine;
					if (edgeX < radius && edgeY < radius)
					{
						const float a = radius - 0.5f - edgeX, c = radius - 0.5f - edgeY;
						const unsigned alpha = static_cast<unsigned>(255.f * std::clamp(radius + 0.5f - std::sqrt(a*a + c*c), 0.f, 1.f));
						row[x] = (alpha << 24) | ((r * alpha / 255) << 16) | ((g * alpha / 255) << 8) | (b * alpha / 255);
					}
					else
					{
						row[x] = 0xff000000u | (r << 16) | (g << 8) | b;
					}
				}
			}
			m_context->Unmap(m_tex2d.Get(), 0);
			return true;
		}

		// A miniature color field of the resting glass, sampled with the renderer's
		// bilinear filter. No screen read or full-resolution blur in the close path.
		static constexpr UINT FrostSize = 20;
		static void FrostColors(const UINT32* src, UINT width, UINT height, UINT32* dest)
		{
			constexpr UINT samples = 8;
			constexpr UINT grid = FrostSize * samples;
			for (UINT y = 0; y < FrostSize; ++y)
			{
				for (UINT x = 0; x < FrostSize; ++x)
				{
					UINT rb{}, g{};
					for (UINT j = 0; j < samples; ++j)
					{
						const UINT row = ((y * samples + j) * 2 + 1) * height / (2 * grid);
						for (UINT i = 0; i < samples; ++i)
						{
							const UINT col = ((x * samples + i) * 2 + 1) * width / (2 * grid);
							const auto px = src[row * width + col];
							rb += px & 0x00ff00ff;
							g += px & 0x0000ff00;
						}
					}
					// Premultiplied BGRA, 75% opacity. Each channel sums 64 samples.
					*dest++ = 0xc0000000 | (((rb * 3) >> 8) & 0x00ff00ff) | (((g * 3) >> 8) & 0x0000ff00);
				}
			}
		}

		bool UseFrostedSurface()
		{
			if (HasKept(m_rest, m_scale) && m_keptPixels.size() == static_cast<size_t>(m_texW) * m_texH)
			{
				if (!m_frostedView)
				{
					const D3D11_TEXTURE2D_DESC desc{ FrostSize, FrostSize, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM,
						{ 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE };
					if (SUCCEEDED(m_device->CreateTexture2D(&desc, nullptr, m_frostedPixels.ReleaseAndGetAddressOf())))
						m_device->CreateShaderResourceView(m_frostedPixels.Get(), nullptr, m_frostedView.ReleaseAndGetAddressOf());
				}
				if (m_frostedView)
				{
					UINT32 colors[FrostSize * FrostSize];
					FrostColors(m_keptPixels.data(), m_texW, m_texH, colors);
					m_context->UpdateSubresource(m_frostedPixels.Get(), 0, nullptr, colors, FrostSize * sizeof(UINT32), 0);
					m_frosted = true;
					return true;
				}
			}
			return UploadIntroGlass(m_texW, m_texH);
		}

		bool UploadPixels(const std::vector<UINT32>& pixels, int width, int height)
		{
			if (!m_tex2d || pixels.size() < static_cast<size_t>(width) * height) return false;
			D3D11_MAPPED_SUBRESOURCE mapped{};
			HRESULT hr = m_context->Map(m_tex2d.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
			if (FAILED(hr))
			{
				if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) ResetDevice();
				return false;
			}
			const UINT rowBytes = static_cast<UINT>(width) * 4u;
			auto* dst = static_cast<BYTE*>(mapped.pData);
			const auto* src = reinterpret_cast<const BYTE*>(pixels.data());
			if (mapped.RowPitch == rowBytes)
			{
				memcpy(dst, src, static_cast<size_t>(rowBytes) * height);
			}
			else
			{
				for (int y = 0; y < height; ++y)
					memcpy(dst + static_cast<size_t>(y) * mapped.RowPitch, src + static_cast<size_t>(y) * rowBytes, rowBytes);
			}
			m_context->Unmap(m_tex2d.Get(), 0);
			return true;
		}

		bool EnsureSurface(HINSTANCE instance, const RECT& bounds, int texW, int texH)
		{
			const int surfW = bounds.right - bounds.left;
			const int surfH = bounds.bottom - bounds.top;
			if (m_overlay && IsWindow(m_overlay) && m_chain && m_target && m_tex2d && m_texture
				&& m_surfW == surfW && m_surfH == surfH && m_texW == texW && m_texH == texH)
				return true;
			DestroyAll();
			m_overlay = CreateWindowExW(
				// It reaches over the taskbar, so the mouse goes through it to whatever is below.
				WS_EX_NOREDIRECTIONBITMAP | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
				kOverlayClass, L"", WS_POPUP,
				bounds.left, bounds.top, surfW, surfH,
				nullptr, nullptr, instance, nullptr);
			if (!m_overlay) return false;

			const BOOL on = TRUE;
			DwmSetWindowAttribute(m_overlay, DWMWA_TRANSITIONS_FORCEDISABLED, &on, sizeof(on));
			const DWMNCRENDERINGPOLICY policy = DWMNCRP_DISABLED;
			DwmSetWindowAttribute(m_overlay, DWMWA_NCRENDERING_POLICY, &policy, sizeof(policy));
			const DWM_WINDOW_CORNER_PREFERENCE corner = DWMWCP_DONOTROUND;
			DwmSetWindowAttribute(m_overlay, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));
			const COLORREF border = DWMWA_COLOR_NONE;
			DwmSetWindowAttribute(m_overlay, DWMWA_BORDER_COLOR, &border, sizeof(border));

			DXGI_SWAP_CHAIN_DESC1 desc{};
			desc.Width = static_cast<UINT>(surfW);
			desc.Height = static_cast<UINT>(surfH);
			desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
			desc.SampleDesc.Count = 1;
			desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
			desc.BufferCount = 2;
			desc.Scaling = DXGI_SCALING_STRETCH;
			desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
			desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;

			ComPtr<ID3D11Texture2D> backBuffer;
			HRESULT hr = m_factory->CreateSwapChainForComposition(m_device.Get(), &desc, nullptr, &m_chain);
			if (SUCCEEDED(hr)) hr = m_chain->GetBuffer(0, IID_PPV_ARGS(&backBuffer));
			if (SUCCEEDED(hr)) hr = m_device->CreateRenderTargetView(backBuffer.Get(), nullptr, &m_target);
			if (SUCCEEDED(hr)) hr = m_composition->CreateTargetForHwnd(m_overlay, TRUE, &m_compTarget);
			if (SUCCEEDED(hr)) hr = m_composition->CreateVisual(&m_visual);
			if (SUCCEEDED(hr)) hr = m_visual->SetContent(m_chain.Get());
			if (SUCCEEDED(hr)) hr = m_compTarget->SetRoot(m_visual.Get());

			D3D11_TEXTURE2D_DESC texDesc{};
			texDesc.Width = static_cast<UINT>(texW);
			texDesc.Height = static_cast<UINT>(texH);
			texDesc.MipLevels = texDesc.ArraySize = 1;
			texDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
			texDesc.SampleDesc.Count = 1;
			texDesc.Usage = D3D11_USAGE_DYNAMIC;
			texDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
			texDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
			if (SUCCEEDED(hr)) hr = m_device->CreateTexture2D(&texDesc, nullptr, &m_tex2d);
			if (SUCCEEDED(hr)) hr = m_device->CreateShaderResourceView(m_tex2d.Get(), nullptr, &m_texture);
			if (FAILED(hr))
			{
				DestroyAll();
				if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) ResetDevice();
				return false;
			}
			m_surfW = surfW;
			m_surfH = surfH;
			m_texW = texW;
			m_texH = texH;
			return true;
		}

		void ResetDevice()
		{
			DestroyAll();
			m_composition.Reset();
			m_factory.Reset();
			m_context.Reset();
			m_device.Reset();
			m_motion = {};
			m_deviceOk = false;
		}

		bool EnsureDevice(HINSTANCE instance)
		{
			if (!m_classRegistered)
			{
				WNDCLASSEXW wc{ sizeof(wc) };
				wc.lpfnWndProc = OverlayProc;
				wc.hInstance = instance;
				wc.lpszClassName = kOverlayClass;
				if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
				m_classRegistered = true;
			}
			if (m_deviceOk) return true;
			ResetDevice();
			const D3D_FEATURE_LEVEL levels[]{ D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
			HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
				levels, ARRAYSIZE(levels), D3D11_SDK_VERSION, &m_device, nullptr, &m_context);
			ComPtr<IDXGIDevice> dxgi;
			ComPtr<IDXGIAdapter> adapter;
			if (SUCCEEDED(hr)) hr = m_device.As(&dxgi);
			if (SUCCEEDED(hr)) hr = dxgi->GetAdapter(&adapter);
			if (SUCCEEDED(hr)) hr = adapter->GetParent(IID_PPV_ARGS(&m_factory));
			if (SUCCEEDED(hr)) hr = DCompositionCreateDevice(dxgi.Get(), IID_PPV_ARGS(&m_composition));
			if (SUCCEEDED(hr)) hr = m_motion.Initialize(m_device.Get());
			if (FAILED(hr))
			{
				ResetDevice();
				return false;
			}
			m_deviceOk = true;
			return true;
		}

		static bool CaptureRect(const RECT& rect, float scale, std::vector<UINT32>& pixels)
		{
			const int width = rect.right - rect.left;
			const int height = rect.bottom - rect.top;
			// DWM draws a copy of the screen into a surface as large as the part asked for, and some of the glass looks lay
			// out what they show by the size of that surface. Asked for the menu alone, its glass came back with other stars
			// and the black hole inside the menu. So the whole monitor is copied and the menu cut out of it.
			MONITORINFO monitor{ sizeof(monitor) };
			RECT common{};
			const bool whole = GetMonitorInfoW(MonitorFromRect(&rect, MONITOR_DEFAULTTONEAREST), &monitor)
				&& IntersectRect(&common, &rect, &monitor.rcMonitor) && EqualRect(&common, &rect);
			const RECT area = whole ? monitor.rcMonitor : rect;
			const int areaWidth = area.right - area.left, areaHeight = area.bottom - area.top;
			BITMAPINFO info{};
			info.bmiHeader.biSize = sizeof(info.bmiHeader);
			info.bmiHeader.biWidth = areaWidth;
			info.bmiHeader.biHeight = -areaHeight;
			info.bmiHeader.biPlanes = 1;
			info.bmiHeader.biBitCount = 32;
			info.bmiHeader.biCompression = BI_RGB;
			const HDC screenDc = GetDC(nullptr);
			if (!screenDc) return false;
			void* bits{};
			const HBITMAP bitmap = CreateDIBSection(screenDc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
			const HDC memory = bitmap ? CreateCompatibleDC(screenDc) : nullptr;
			bool ok{};
			if (memory)
			{
				const HGDIOBJ old = SelectObject(memory, bitmap);
				// Taken again and again while Start rests open, so without CAPTUREBLT, which can make the pointer blink. The
				// screen DC holds the composed picture either way (compared pixel by pixel, layered windows included).
				ok = old && old != HGDI_ERROR && BitBlt(memory, 0, 0, areaWidth, areaHeight, screenDc, area.left, area.top, SRCCOPY) != FALSE;
				ok = ok && GdiFlush();
				if (old && old != HGDI_ERROR) SelectObject(memory, old);
				DeleteDC(memory);
			}
			ReleaseDC(nullptr, screenDc);
			if (ok && bits)
			{
				const auto* src = static_cast<const UINT32*>(bits) + static_cast<size_t>(rect.top - area.top) * areaWidth + (rect.left - area.left);
				try
				{
					pixels.resize(static_cast<size_t>(width) * height);
					for (int y = 0; y < height; ++y)
						std::copy_n(src + static_cast<size_t>(y) * areaWidth, width, pixels.data() + static_cast<size_t>(y) * width);
				}
				catch (const std::bad_alloc&)
				{
					DeleteObject(bitmap);
					return false;
				}
				for (UINT32& px : pixels) px |= 0xFF000000u;
				// Soft anti-aliased rounded corners (matching Windows 11 Start's 8 DIP corners).
				const int r = (std::min)({ static_cast<int>(std::lround(8.f * scale)), width / 2, height / 2 });
				for (int y = 0; y < r; ++y)
				{
					for (int x = 0; x < r; ++x)
					{
						const float dx = r - (x + 0.5f), dy = r - (y + 0.5f);
						const float cover = std::clamp(r - std::sqrt(dx * dx + dy * dy) + 0.5f, 0.f, 1.f);
						if (cover >= 1.f) continue;
						const int xs[]{ x, width - 1 - x }, ys[]{ y, height - 1 - y };
						for (int row : ys)
							for (int col : xs)
							{
								UINT32& px = pixels[static_cast<size_t>(row) * width + col];
								const UINT32 a = static_cast<UINT32>(std::lround(255.f * cover));
								const UINT32 b = (px & 0xFF) * a / 255, g = ((px >> 8) & 0xFF) * a / 255, red = ((px >> 16) & 0xFF) * a / 255;
								px = (a << 24) | (red << 16) | (g << 8) | b;
							}
					}
				}
			}
			if (bitmap) DeleteObject(bitmap);
			return ok && bits;
		}

		bool ShowOverlay()
		{
			if (FAILED(m_composition->Commit()) || !SetWindowPos(m_overlay, HWND_TOPMOST,
				m_bounds.left, m_bounds.top, m_surfW, m_surfH, SWP_NOACTIVATE | SWP_SHOWWINDOW))
			{
				ResetDevice();
				return false;
			}
			return true;
		}

		// FrameDone tells when the GPU has finished the frame just presented. DWM shows it no sooner. Past the limit it is
		// taken as done, so a stuck GPU never holds Start back.
		void MarkFrame()
		{
			m_markedAt = Clock::now();
			const D3D11_QUERY_DESC desc{ D3D11_QUERY_EVENT };
			if (!m_drawn && FAILED(m_device->CreateQuery(&desc, &m_drawn))) return;
			m_context->End(m_drawn.Get());
			m_context->Flush();
		}

		bool FrameDone(int limitMs)
		{
			return !m_drawn || m_context->GetData(m_drawn.Get(), nullptr, 0, 0) != S_FALSE
				|| Clock::now() - m_markedAt >= std::chrono::milliseconds(limitMs);
		}

		// Returns once the frame just presented can be seen: the GPU has drawn it, and DWM has taken in the window and
		// composed again. A window shown for the first time may otherwise come up a few frames after it was asked for.
		void WaitShown()
		{
			MarkFrame();
			while (!FrameDone(50)) Sleep(1);
			m_composition->WaitForCommitCompletion();
			DwmFlush();
		}

		void HideOverlay()
		{
			if (m_overlay && IsWindow(m_overlay)) ShowWindow(m_overlay, SW_HIDE);
		}

		// The opacity is part of the frame. Set on the visual instead, it reached the screen before the frame it was meant
		// for, and the menu faded out while it was still turned.
		bool DrawPhase(float phase, bool flat, float opacity = 1.f)
		{
			const float clear[4]{};
			m_context->ClearRenderTargetView(m_target.Get(), clear);
			const int sw = m_bounds.right - m_bounds.left;
			const int sh = m_bounds.bottom - m_bounds.top;
			const GlassMotion::Rect rect{
				static_cast<float>(m_rest.left - m_bounds.left),
				static_cast<float>(m_rest.top - m_bounds.top),
				static_cast<float>(m_rest.right - m_rest.left),
				static_cast<float>(m_rest.bottom - m_rest.top)
			};
			// Anchor right at the menu's bottom rim, directly over the Start button on the taskbar pill.
			const GlassMotion::Point anchor{ m_anchorX, rect.y + rect.height - 4.f * m_scale };
			const GlassMotion::Layer useLayer = flat ? GlassMotion::Layer::Flat : m_layer;
			const HRESULT draw = m_motion.Draw(m_context.Get(), m_target.Get(), static_cast<UINT>(sw), static_cast<UINT>(sh),
				m_frosted ? m_frostedView.Get() : m_texture.Get(), rect, anchor, useLayer, phase, m_scale, nullptr, true, opacity);
			return draw == S_OK && m_chain->Present(0, 0) == S_OK;
		}

		ComPtr<ID3D11Device> m_device;
		ComPtr<ID3D11DeviceContext> m_context;
		ComPtr<IDXGIFactory2> m_factory;
		ComPtr<IDCompositionDevice> m_composition;
		GlassMotion::Renderer m_motion;
		bool m_deviceOk{};
		bool m_classRegistered{};

		HWND m_overlay{};
		ComPtr<IDXGISwapChain1> m_chain;
		ComPtr<ID3D11RenderTargetView> m_target;
		ComPtr<ID3D11Texture2D> m_tex2d;
		ComPtr<ID3D11ShaderResourceView> m_texture;
		ComPtr<IDCompositionTarget> m_compTarget;
		ComPtr<IDCompositionVisual> m_visual;
		ComPtr<ID3D11Query> m_drawn;
		Clock::time_point m_markedAt{}, m_revealAt{};
		bool m_dissolve{};	// the opening ends by fading out over the live menu
		int m_surfW{}, m_surfH{};
		int m_texW{}, m_texH{};
		RECT m_rest{};
		RECT m_bounds{};
		float m_scale{ 1.f };
		float m_anchorX{};
		DWORD m_style{}, m_sequence{};
		bool m_hasStyle{};
		GlassMotion::Layer m_layer{ GlassMotion::Layer::Fold };
		float m_fromPhase{};
		float m_curPhase{};
		float m_durationMs{ kCloseDurationMs };
		Clock::time_point m_begin{};
		Mode m_mode{ Mode::Idle };
		bool m_landing{};	// the last frame of the opening is on its way to the screen
		bool m_finishing{};
		bool m_waitForHide{};
		bool m_previewVisible{};
		bool m_pictureFirst{};	// the picture went up at the dismissal, before Start's word
		bool m_preparing{}, m_slideStarted{}, m_glassOnly{}, m_frosted{};
		ComPtr<ID3D11Texture2D> m_frostedPixels;
		ComPtr<ID3D11ShaderResourceView> m_frostedView;
		int m_finishFrames{};

		std::vector<UINT32> m_keptPixels;
		RECT m_keptRect{};
		float m_keptScale{};
		ULONGLONG m_keptAt{};	// 0: too old to stand in for the menu
		bool m_keptLight{}, m_keptFirst{};
		std::vector<UINT32> m_firstPixels;	// the first picture of the visit, once a later one was kept
		RECT m_firstRect{};
		float m_firstScale{};
		bool m_firstLight{};
		std::future<std::vector<UINT32>> m_shot;	// the copy under way, if any
		RECT m_shotRect{};
		float m_shotScale{};
		bool m_shotLight{};
		ULONGLONG m_shotAt{};
		bool m_shotStale{};
	};
}
