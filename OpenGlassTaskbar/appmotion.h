// System-wide "Liquid Glass Droplet" animations for all non-Explorer application windows
// (Open, Minimize, Restore, Close), running on a dedicated low-overhead thread inside pillhost.exe.
// File Explorer (CabinetWClass) continues to be animated in-process by explorermotion.cpp.
// Zero DLL injection into third-party apps; zero idle CPU when the user is not interacting.
#pragma once
#include <windows.h>
#include <dwmapi.h>
#include <d3d11.h>
#include <dxgi1_3.h>
#include <dcomp.h>
#include <wrl/client.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <memory>
#include <set>
#include <vector>
#include "GlassMotion.h"
#include "pilllog.h"
#include "motioncue.h"
#include "startlens.h"
#include "taskbaranchor.h"
#include "../Common/PillWave.hpp"
#include "../Common/WindowButton.hpp"
#include "../Common/MotionSettings.hpp"

namespace AppMotion
{
	using Microsoft::WRL::ComPtr;
	using Clock = std::chrono::steady_clock;

	inline constexpr wchar_t kOverlayClass[] = L"FluidGlassAppMotion";
	inline constexpr float kMinimizeMs = 436.f;
	inline constexpr float kRestoreMs  = 412.f;
	inline constexpr float kCloseMs    = 412.f;
	inline constexpr float kOpenMs     = 400.f;
	inline constexpr size_t kMaxCache  = 5;
	inline constexpr size_t kMaxKept   = 5;
	inline constexpr UINT_PTR kRefreshTimer = 0x414D5246;	// 'AMRF'

	inline DWORD ReadMotionValue(PCWSTR name, DWORD fallback)
	{
		for (const HKEY root : { HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE })
		{
			DWORD value{}, size = sizeof(value);
			if (RegGetValueW(root, L"Software\\Microsoft\\Windows\\DWM", name, RRF_RT_REG_DWORD, nullptr, &value, &size) == ERROR_SUCCESS)
				return value;
		}
		return fallback;
	}

	// Sends a cue the cue-only mode held back (Engine::QueueCue). Defined after the thread's engine.
	inline void CALLBACK CueTimerProc(HWND, UINT, UINT_PTR id, DWORD);

	enum class Kind { Minimize, Restore, Close, Open };

	struct Picture
	{
		std::vector<UINT32> pixels;	// premultiplied BGRA, top down
		int width{}, height{};
		RECT frame{};	// physical pixels on screen
		POINT anchor{};	// cached exact taskbar icon position
		bool hasAnchor{};
		float scale{ 1.f };
		ULONGLONG at{};
		// The picture already on the GPU, made once and kept with it. Uploading it when the animation started took
		// 2 to 30 ms on the test laptop, and the window had changed on screen by then.
		mutable ComPtr<ID3D11ShaderResourceView> view;
		mutable UINT viewDevice{};
	};

	struct ScreenBackdrop
	{
		std::vector<UINT32> pixels;
		int width{}, height{};
		RECT rect{};
		ULONGLONG at{};	// zero once the scene changed, so it is no longer offered
		ULONGLONG capturedAt{};	// stays, so a crop taken before the change can still find its pixels
		ComPtr<ID3D11Texture2D> texture;	// the same capture on the GPU, so a crop is a GPU copy
		UINT textureDevice{};
		bool held{};	// taken with the cursor on a taskbar: a restore may use it for longer, until the cursor leaves
	};

	// A ready overlay for one monitor: its window, swap chain and composition target are made in advance and kept
	// hidden, so an animation only draws, moves the window over its bounds and shows it. Making them when the animation
	// started cost one or two frames, and in that gap Windows had already shown or hidden the app's window.
	struct Slot
	{
		HWND overlay{};
		RECT rect{};	// the monitor its swap chain covers, physical pixels
		bool busy{};
		ComPtr<IDXGISwapChain1> chain;
		ComPtr<ID3D11RenderTargetView> target;
		ComPtr<IDCompositionTarget> compositionTarget;
		ComPtr<IDCompositionVisual> visual;
	};

	struct Job
	{
		DWORD style{};
		Kind kind{};
		HWND window{};
		Slot* slot{};	// the ready overlay this job borrowed, or null when it made its own
		// For the -dev log: how late Windows' event arrived, how long the start took, how often the app rose above us.
		wchar_t className[48]{};
		DWORD lagMs{};
		float startMs{};
		int frames{}, raised{};
		int pictureAgeMs{ -1 }, coverAgeMs{ -1 };	// -1 when the job has none
		bool coverHeld{};	// the cover came from a capture taken while the cursor was on a taskbar
		RECT place{};	// where the overlay window goes on screen; bounds turn into the slot's monitor rect
		std::shared_ptr<const Picture> picture;
		std::shared_ptr<Picture> backdrop;	// not const: its pixels may be filled in after the overlay is up
		POINT anchor{};
		Clock::time_point queued{}, began{};
		bool playing{}, finishing{}, done{}, cueSent{};
		int settle{};
		RECT bounds{};
		RECT frame{};
		HWND overlay{};
		ComPtr<IDXGISwapChain1> chain;
		ComPtr<ID3D11RenderTargetView> target;
		ComPtr<ID3D11ShaderResourceView> texture;
		ComPtr<ID3D11ShaderResourceView> backdropTexture;
		ComPtr<IDCompositionTarget> compositionTarget;
		ComPtr<IDCompositionVisual> visual;
	};

	// Windows' own window animations ("Animate windows when minimizing and maximizing") played next to ours and showed
	// as a fading ghost of the window before the glass. While our motion is on they are paused for this session only.
	// Nothing goes to the user's profile, so they come back by themselves at the next sign-in if Fluid Glass is stopped
	// or removed, and the uninstaller brings them back at once.
	struct WindowAnimations
	{
		bool paused{};
		void Pause()
		{
			if (paused) return;
			ANIMATIONINFO info{ sizeof(info) };
			if (!SystemParametersInfoW(SPI_GETANIMATION, sizeof(info), &info, 0)) return;
			paused = true;
			Note(info.iMinAnimate ? L"window animations of Windows paused for the session" : L"window animations of Windows were already off");
			if (!info.iMinAnimate) return;
			info.iMinAnimate = 0;
			SystemParametersInfoW(SPI_SETANIMATION, sizeof(info), &info, SPIF_SENDCHANGE);
		}
		// Back to the user's own choice, which their profile still holds. Windows has them on when the value is missing.
		void Resume()
		{
			if (!paused) return;
			paused = false;
			wchar_t saved[8]{};
			DWORD size = sizeof(saved);
			const bool read = RegGetValueW(HKEY_CURRENT_USER, L"Control Panel\\Desktop\\WindowMetrics", L"MinAnimate",
				RRF_RT_REG_SZ, nullptr, saved, &size) == ERROR_SUCCESS;
			if (read && !wcscmp(saved, L"0")) { Note(L"window animations of Windows stay off, as the user set them"); return; }
			ANIMATIONINFO info{ sizeof(info), 1 };
			SystemParametersInfoW(SPI_SETANIMATION, sizeof(info), &info, SPIF_SENDCHANGE);
			Note(L"window animations of Windows back on");
		}
		// A helper stopped without Resume, by an update or a crash, left them paused for the rest of the sign-in. When
		// app motion is off they go back to the user's own choice. A user who turned them off keeps them off.
		void RestoreLeftover()
		{
			ANIMATIONINFO info{ sizeof(info) };
			if (paused || !SystemParametersInfoW(SPI_GETANIMATION, sizeof(info), &info, 0) || info.iMinAnimate) return;
			paused = true;
			Resume();
		}
		static void Note([[maybe_unused]] const wchar_t* line)
		{
#ifdef FLUIDGLASS_LOGS
			SYSTEMTIME now{};
			GetLocalTime(&now);
			if (FILE* file = OpenLog(L"appmotion.txt"))
			{
				fwprintf(file, L"%02u:%02u:%02u.%03u %s\n", now.wHour, now.wMinute, now.wSecond, now.wMilliseconds, line);
				fclose(file);
			}
#endif
		}
	};

	struct Engine
	{
		HINSTANCE instance{};
		ComPtr<ID3D11Device> device;
		ComPtr<ID3D11DeviceContext> context;
		ComPtr<IDXGIFactory2> factory;
		ComPtr<IDCompositionDevice> composition;
		GlassMotion::Renderer motion;
		bool deviceOk{};
		UINT deviceGeneration{};	// textures made on an older device are made again
		bool enabled{};
		ULONGLONG enabledRead{};
		ULONGLONG lastSceneChangeAt{};	// invalidates older monitorBackdrop captures after any Close/Minimize/Open
		ULONGLONG jobsEndedAt{};	// when the last animation ended, so a capture never catches its overlay
		// How long a capture taken at a taskbar stays usable for a restore. The cursor leaving the taskbar or an app
		// taking the foreground ends it sooner. Before, a restore took only captures younger than 450 ms, and a click
		// on an already active taskbar or over an open thumbnail made none, so the app showed through the animation.
		static constexpr ULONGLONG kHeldBackdropMs = 15000;
		DWORD lastInputTime{};
		HWND lastForeground{};
		HWND pendingRefreshHwnd{};
		ULONGLONG pendingRefreshAt{};	// delays foreground snapshot by 180 ms so layered/Electron apps finish repainting first

		std::map<HWND, std::shared_ptr<Picture>> cache;	// live foreground snapshots for Close/Minimize
		std::map<HWND, std::shared_ptr<Picture>> kept;	// minimized snapshots for Restore
		std::map<HWND, ULONGLONG> recentMinimize;	// prevents HIDE right after MINIMIZESTART triggering Close
		std::map<HWND, ULONGLONG> createdAt;	// recent top-level CREATE timestamps for Open detection
		std::set<HWND> knownVisible;	// already-seen visible app windows so re-focus never replays Open
		ScreenBackdrop monitorBackdrop;
		std::vector<std::unique_ptr<Job>> jobs;
		std::vector<std::unique_ptr<Slot>> slots;	// at most two ready overlays
		DWORD eventTime{};	// when Windows raised the event being handled, GetTickCount time
		// Cue-only mode, for the window droplet: no overlays and no pause of Windows' animations, only the ripple cues.
		bool cueOnly{};
		DWORD dropletMs{ 400 };	// the droplet's open length; DWM scales minimize and close from it
		std::map<HWND, LONG> buttonX;	// each app window's taskbar button centre, noted while the window is still there
		struct PendingCue
		{
			HWND window;
			MotionCue::Kind kind;
			LONG x;
			ULONGLONG due;
		};
		std::map<UINT_PTR, PendingCue> pendingCues;	// thread timer id to the cue it sends
		std::map<HWND, ULONGLONG> recentSeam;	// a close is reported twice (hidden, then destroyed): one Seam per window
		std::map<HWND, ULONGLONG> recentRestore;	// deduplicates taskbar restore ripples per window
		std::set<HWND> minimized;	// app windows between MINIMIZESTART and MINIMIZEEND; they close without a droplet
		// App windows seen on screen. A window destroyed without ever being shown gets no droplet from DWM, so no Seam:
		// ESET's GUI starts a hidden 100x100 app window every 20 s for minutes at a time, and WhatsApp a hidden media
		// window while it plays a voice message.
		std::set<HWND> shown;
		unsigned nextButtonSlot{};	// the WindowButton slot the next published window takes
		std::set<HWND> published;	// windows whose button may still be published on the host window

		static double Now()
		{
			LARGE_INTEGER counter, frequency;
			QueryPerformanceCounter(&counter);
			QueryPerformanceFrequency(&frequency);
			return counter.QuadPart * 1000.0 / frequency.QuadPart;
		}

		bool EnsureDevice()
		{
			if (deviceOk) return true;
			DropSlots();
			DropTextures();
			device.Reset(); context.Reset(); factory.Reset(); composition.Reset();
			const D3D_FEATURE_LEVEL levels[]{ D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
			HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
				levels, ARRAYSIZE(levels), D3D11_SDK_VERSION, &device, nullptr, &context);
			if (FAILED(hr)) return false;
			ComPtr<IDXGIDevice> dxgi;
			ComPtr<IDXGIAdapter> adapter;
			if (FAILED(device.As(&dxgi)) || FAILED(dxgi->GetAdapter(&adapter)) ||
				FAILED(adapter->GetParent(IID_PPV_ARGS(&factory))) ||
				FAILED(DCompositionCreateDevice(dxgi.Get(), IID_PPV_ARGS(&composition))) ||
				FAILED(motion.Initialize(device.Get())))
			{
				device.Reset(); context.Reset(); factory.Reset(); composition.Reset();
				return false;
			}
			deviceOk = true;
			++deviceGeneration;
			return true;
		}

		// Lets go of every texture made on the device, when it was lost or motion was turned off.
		void DropTextures()
		{
			for (auto& entry : cache) entry.second->view.Reset();
			for (auto& entry : kept) entry.second->view.Reset();
			monitorBackdrop.texture.Reset();
		}

		static bool FrameOf(HWND window, RECT& frame)
		{
			return SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &frame, sizeof(frame)))
				&& frame.right > frame.left && frame.bottom > frame.top;
		}

		static bool IsCloaked(HWND window)
		{
			DWORD cloaked{};
			return SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0;
		}

		static bool IsStartOrSearchOpen()
		{
			const HWND startGlass = FindWindowW(StartGlassClass, nullptr);
			if (!startGlass) return false;
			const LONG_PTR data = GetWindowLongPtrW(startGlass, GWLP_USERDATA);
			return (data & (StartGlassRadiusMask | StartGlassHideBit | StartGlassLensOpenBit)) != 0;
		}

		// A thumbnail, tooltip or other popup of the shell on screen, or with at, one under that point. Windows 11 hosts
		// them in XamlExplorerHostIslandWindow windows, which stay hidden while nothing is open. TaskListThumbnailWnd
		// is the older thumbnail window.
		static bool IsShellPopupOpen(const POINT* at = nullptr)
		{
			for (const wchar_t* cls : { L"TaskListThumbnailWnd", L"XamlExplorerHostIslandWindow" })
				for (HWND popup = FindWindowExW(nullptr, nullptr, cls, nullptr); popup; popup = FindWindowExW(nullptr, popup, cls, nullptr))
				{
					if (!IsWindowVisible(popup) || IsCloaked(popup)) continue;
					RECT r{};
					if (!at || (GetWindowRect(popup, &r) && PtInRect(&r, *at))) return true;
				}
			return false;
		}

		static bool IsTaskbarThumbnailOpen()
		{
			const HWND thumb = FindWindowW(L"TaskListThumbnailWnd", nullptr);
			return thumb && IsWindowVisible(thumb);
		}

		// Whether the point is on a taskbar, or with withPopups also on a thumbnail or popup the shell shows above it.
		static bool IsAtTaskbar(const POINT& pt, bool withPopups)
		{
			RECT r{};
			const HWND primary = FindWindowW(L"Shell_TrayWnd", nullptr);
			if (primary && IsWindowVisible(primary) && GetWindowRect(primary, &r) && PtInRect(&r, pt)) return true;
			for (HWND bar = FindWindowExW(nullptr, nullptr, L"Shell_SecondaryTrayWnd", nullptr); bar;
				bar = FindWindowExW(nullptr, bar, L"Shell_SecondaryTrayWnd", nullptr))
				if (IsWindowVisible(bar) && GetWindowRect(bar, &r) && PtInRect(&r, pt)) return true;
			return withPopups && IsShellPopupOpen(&pt);
		}

		void InvalidateBackdrop()
		{
			lastSceneChangeAt = GetTickCount64();
			monitorBackdrop.at = 0;
		}

		// includeExplorer: the window droplet's cue-only mode, where DWM animates File Explorer's windows too, since
		// explorermotion.cpp steps aside while FluidGlassWindowDroplet is on (itemglass.cpp).
		static bool IsExcludedClass(const wchar_t* cls, bool includeExplorer = false)
		{
			if (!cls || !cls[0]) return true;
			if (!wcsncmp(cls, L"FluidGlass", 10)) return true;
			if (includeExplorer && !wcscmp(cls, L"CabinetWClass")) return false;
			static constexpr const wchar_t* kSkip[] = {
				L"CabinetWClass",	// handled in-process by explorermotion.cpp, unless includeExplorer
				L"Shell_TrayWnd", L"Shell_SecondaryTrayWnd",
				L"Progman", L"WorkerW",
				L"Windows.UI.Core.CoreWindow",	// Start, Search, Action Center
				L"Xaml_WindowedPopupClass", L"PopupHost",
				L"MultitaskingViewFrame", L"ForegroundStaging",
				L"TaskListThumbnailWnd", L"NotifyIconOverflowWindow",
				L"TopLevelWindowForOverflowXamlIsland",
				L"EdgeUiInputTopWndClass", L"Windows.UI.Input.InputSite.WindowClass",
				L"#32768", L"tooltips_class32", L"SysShadow", L"IME", L"MSCTFIME UI",
			};
			for (const wchar_t* s : kSkip) if (!wcscmp(cls, s)) return true;
			return false;
		}

		static bool IsAppWindow(HWND window, bool requireVisible = true, bool includeExplorer = false)
		{
			if (!window || !IsWindow(window)) return false;
			if (requireVisible && !IsWindowVisible(window)) return false;
			if (GetAncestor(window, GA_ROOT) != window) return false;
			if (GetWindow(window, GW_OWNER) != nullptr) return false;
			DWORD pid{};
			if (!GetWindowThreadProcessId(window, &pid) || pid == GetCurrentProcessId()) return false;
			const LONG_PTR style = GetWindowLongPtrW(window, GWL_STYLE);
			const LONG_PTR ex = GetWindowLongPtrW(window, GWL_EXSTYLE);
			if (style & WS_CHILD) return false;
			if (ex & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) return false;
			if (!(style & (WS_CAPTION | WS_THICKFRAME)) && !(ex & WS_EX_APPWINDOW)) return false;
			wchar_t cls[64]{};
			if (!GetClassNameW(window, cls, ARRAYSIZE(cls)) || IsExcludedClass(cls, includeExplorer)) return false;
			return true;
		}

		static bool IsReasonableSize(HWND window, const RECT& frame)
		{
			const UINT dpi = GetDpiForWindow(window);
			const float s = (std::max)(0.5f, (dpi ? dpi : 96) / 96.f);
			const int w = frame.right - frame.left, h = frame.bottom - frame.top;
			if (w < static_cast<int>(260 * s) || h < static_cast<int>(180 * s) || w > 8192 || h > 8192) return false;
			// Skip fullscreen borderless games/video players (no caption + covers entire monitor)
			MONITORINFO mi{ sizeof(mi) };
			if (GetMonitorInfoW(MonitorFromRect(&frame, MONITOR_DEFAULTTONEAREST), &mi))
			{
				const LONG_PTR style = GetWindowLongPtrW(window, GWL_STYLE);
				if (!(style & WS_CAPTION)
					&& frame.left <= mi.rcMonitor.left && frame.top <= mi.rcMonitor.top
					&& frame.right >= mi.rcMonitor.right && frame.bottom >= mi.rcMonitor.bottom)
					return false;
			}
			return true;
		}

		static bool Unoccluded(HWND window, const RECT& frame)
		{
			// If this window is the active foreground window, check interior points well clear of rounded corners,
			// taskbar pills (+ IdlePad headroom), and UWP CoreWindow child hosts.
			const LONG w = frame.right - frame.left, h = frame.bottom - frame.top;
			const LONG insetX = (std::min)(64L, w / 4);
			const LONG insetTop = (std::min)(52L, h / 4);
			const LONG insetBot = (std::min)(84L, h / 3);
			const LONG cx = (frame.left + frame.right) / 2, cy = (frame.top + frame.bottom) / 2;
			const POINT pts[]{
				{ cx, cy },
				{ frame.left + insetX, frame.top + insetTop },
				{ frame.right - insetX, frame.top + insetTop },
				{ frame.left + insetX, frame.bottom - insetBot },
				{ frame.right - insetX, frame.bottom - insetBot },
			};
			wchar_t winCls[64]{};
			GetClassNameW(window, winCls, ARRAYSIZE(winCls));
			const bool isUwpFrame = wcscmp(winCls, L"ApplicationFrameWindow") == 0;
			int hits = 0;
			for (const POINT& pt : pts)
			{
				const HWND hit = WindowFromPoint(pt);
				if (!hit) continue;
				const HWND root = GetAncestor(hit, GA_ROOT);
				if (root == window || IsChild(window, hit) || GetAncestor(hit, GA_ROOTOWNER) == window)
				{
					++hits;
					continue;
				}
				if (isUwpFrame && window == GetForegroundWindow())
				{
					wchar_t hitCls[64]{};
					if (GetClassNameW(root, hitCls, ARRAYSIZE(hitCls)) && !wcscmp(hitCls, L"Windows.UI.Core.CoreWindow"))
						++hits;
				}
			}
			// Require at least 4 of 5 interior probes (allows a small PiP/recording toolbar over one corner)
			return hits >= 4;
		}

		static void FinishPicture(Picture& pic, bool rounded)
		{
			for (UINT32& px : pic.pixels) px |= 0xFF000000u;
			if (!rounded) return;
			const int radius = (std::min)({ static_cast<int>(std::lround(8 * pic.scale)), pic.width / 2, pic.height / 2 });
			if (radius < 1) return;
			for (int y = 0; y < radius; ++y)
			{
				for (int x = 0; x < radius; ++x)
				{
					const float dx = radius - (x + 0.5f), dy = radius - (y + 0.5f);
					const float cover = std::clamp(radius - std::sqrt(dx * dx + dy * dy) + 0.5f, 0.f, 1.f);
					if (cover >= 1.f) continue;
					const int xs[]{ x, pic.width - 1 - x }, ys[]{ y, pic.height - 1 - y };
					for (int row : ys)
					{
						for (int col : xs)
						{
							UINT32& px = pic.pixels[static_cast<size_t>(row) * pic.width + col];
							const UINT32 a = static_cast<UINT32>(std::lround(255.f * cover));
							const UINT32 b = (px & 0xFF) * a / 255, g = ((px >> 8) & 0xFF) * a / 255, r = ((px >> 16) & 0xFF) * a / 255;
							px = (a << 24) | (r << 16) | (g << 8) | b;
						}
					}
				}
			}
		}

		static std::shared_ptr<Picture> CopyRectFromScreen(const RECT& rect, float scale, bool rounded)
		{
			const int w = rect.right - rect.left, h = rect.bottom - rect.top;
			if (w < 16 || h < 16 || w > 8192 || h > 8192) return nullptr;
			auto pic = std::make_shared<Picture>();
			pic->frame = rect;
			pic->width = w;
			pic->height = h;
			pic->scale = scale;
			pic->at = GetTickCount64();
			BITMAPINFO info{};
			info.bmiHeader.biSize = sizeof(info.bmiHeader);
			info.bmiHeader.biWidth = w;
			info.bmiHeader.biHeight = -h;
			info.bmiHeader.biPlanes = 1;
			info.bmiHeader.biBitCount = 32;
			info.bmiHeader.biCompression = BI_RGB;
			const HDC screenDc = GetDC(nullptr);
			if (!screenDc) return nullptr;
			void* bits{};
			const HBITMAP bmp = CreateDIBSection(screenDc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
			const HDC mem = bmp ? CreateCompatibleDC(screenDc) : nullptr;
			bool ok{};
			if (mem)
			{
				const HGDIOBJ old = SelectObject(mem, bmp);
				ok = BitBlt(mem, 0, 0, w, h, screenDc, rect.left, rect.top, SRCCOPY | CAPTUREBLT) != FALSE;
				GdiFlush();
				SelectObject(mem, old);
				DeleteDC(mem);
			}
			ReleaseDC(nullptr, screenDc);
			if (ok && bits)
			{
				const UINT32* src = static_cast<const UINT32*>(bits);
				pic->pixels.assign(src, src + static_cast<size_t>(w) * h);
				FinishPicture(*pic, rounded);
			}
			if (bmp) DeleteObject(bmp);
			return ok ? pic : nullptr;
		}

		// clean: also refuse while any shell popup is open, as the captures kept for the taskbar must not hold one.
		void CaptureMonitorBackdrop(const POINT& nearPt, bool clean = false)
		{
			if (!enabled || !jobs.empty() || IsStartOrSearchOpen() || IsTaskbarThumbnailOpen()) return;
			if (clean && IsShellPopupOpen()) return;
			// A capture made at a click may hold a thumbnail. It must not replace a clean one held from the taskbar.
			if (!clean && monitorBackdrop.held && monitorBackdrop.at > lastSceneChangeAt
				&& GetTickCount64() - monitorBackdrop.at < kHeldBackdropMs) return;
			const ULONGLONG now = GetTickCount64();
			if (now - lastSceneChangeAt < 120) return;
			if (monitorBackdrop.at && now - monitorBackdrop.at < 260) return;
			[[maybe_unused]] const double began = Now();
			MONITORINFO mi{ sizeof(mi) };
			const HMONITOR mon = MonitorFromPoint(nearPt, MONITOR_DEFAULTTOPRIMARY);
			if (!mon || !GetMonitorInfoW(mon, &mi)) return;
			const RECT& r = mi.rcMonitor;
			const int w = r.right - r.left, h = r.bottom - r.top;
			if (w < 64 || h < 64 || w > 8192 || h > 8192) return;
			BITMAPINFO info{};
			info.bmiHeader.biSize = sizeof(info.bmiHeader);
			info.bmiHeader.biWidth = w;
			info.bmiHeader.biHeight = -h;
			info.bmiHeader.biPlanes = 1;
			info.bmiHeader.biBitCount = 32;
			info.bmiHeader.biCompression = BI_RGB;
			const HDC screenDc = GetDC(nullptr);
			if (!screenDc) return;
			void* bits{};
			const HBITMAP bmp = CreateDIBSection(screenDc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
			const HDC mem = bmp ? CreateCompatibleDC(screenDc) : nullptr;
			bool ok{};
			if (mem)
			{
				const HGDIOBJ old = SelectObject(mem, bmp);
				ok = BitBlt(mem, 0, 0, w, h, screenDc, r.left, r.top, SRCCOPY | CAPTUREBLT) != FALSE;
				GdiFlush();
				SelectObject(mem, old);
				DeleteDC(mem);
			}
			ReleaseDC(nullptr, screenDc);
			if (ok && bits)
			{
				const UINT32* src = static_cast<const UINT32*>(bits);
				monitorBackdrop.pixels.assign(src, src + static_cast<size_t>(w) * h);
				for (UINT32& px : monitorBackdrop.pixels) px |= 0xFF000000u;
				monitorBackdrop.width = w;
				monitorBackdrop.height = h;
				monitorBackdrop.rect = r;
				monitorBackdrop.at = now;
				monitorBackdrop.capturedAt = now;
				// Held longer only when no shell popup could be in it. A capture made at a click may hold a thumbnail,
				// so it keeps the short 450 ms life it always had.
				POINT cursor{};
				monitorBackdrop.held = GetCursorPos(&cursor) && IsAtTaskbar(cursor, false) && !IsShellPopupOpen();
				// On the GPU now, while the user is still clicking, so the animation later only copies a part of it.
				monitorBackdrop.texture.Reset();
				if (deviceOk)
				{
					D3D11_TEXTURE2D_DESC td{};
					td.Width = w;
					td.Height = h;
					td.MipLevels = td.ArraySize = 1;
					td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
					td.SampleDesc.Count = 1;
					td.Usage = D3D11_USAGE_DEFAULT;
					td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
					const D3D11_SUBRESOURCE_DATA sd{ monitorBackdrop.pixels.data(), static_cast<UINT>(w * 4), 0 };
					if (SUCCEEDED(device->CreateTexture2D(&td, &sd, &monitorBackdrop.texture)))
						monitorBackdrop.textureDevice = deviceGeneration;
				}
#ifdef FLUIDGLASS_LOGS
				SYSTEMTIME st{};
				GetLocalTime(&st);
				if (FILE* file = OpenLog(L"appmotion.txt"))
				{
					fwprintf(file, L"%02u:%02u:%02u.%03u backdrop taken in %.0f ms, cursor %s\n", st.wHour, st.wMinute, st.wSecond,
						st.wMilliseconds, Now() - began, monitorBackdrop.held ? L"on a taskbar" : L"elsewhere");
					fclose(file);
				}
#endif
			}
			if (bmp) DeleteObject(bmp);
		}

		// Without pixels the crop only says where it is: its texture is copied on the GPU, and the pixels, when a job
		// needs them, are filled in after the overlay is on screen. Copying them first cost 4 to 12 ms.
		std::shared_ptr<Picture> CropBackdrop(const RECT& bounds, float scale, ULONGLONG maxAgeMs, bool withPixels = true) const
		{
			const ULONGLONG now = GetTickCount64();
			if (monitorBackdrop.pixels.empty() || !monitorBackdrop.at
				|| monitorBackdrop.at <= lastSceneChangeAt
				|| now - monitorBackdrop.at > maxAgeMs) return nullptr;
			if (bounds.left < monitorBackdrop.rect.left || bounds.top < monitorBackdrop.rect.top ||
				bounds.right > monitorBackdrop.rect.right || bounds.bottom > monitorBackdrop.rect.bottom) return nullptr;
			const int w = bounds.right - bounds.left, h = bounds.bottom - bounds.top;
			if (w < 16 || h < 16) return nullptr;
			auto pic = std::make_shared<Picture>();
			pic->frame = bounds;
			pic->width = w;
			pic->height = h;
			pic->scale = scale;
			pic->at = monitorBackdrop.at;
			if (withPixels) FillBackdropPixels(*pic);
			return pic;
		}

		// The crop's pixels from the capture it was taken from, if that capture is still the one held.
		bool FillBackdropPixels(Picture& pic) const
		{
			if (!pic.pixels.empty()) return true;
			if (pic.at != monitorBackdrop.capturedAt || monitorBackdrop.pixels.empty()) return false;
			const int w = pic.width, h = pic.height;
			const int ox = pic.frame.left - monitorBackdrop.rect.left;
			const int oy = pic.frame.top - monitorBackdrop.rect.top;
			if (ox < 0 || oy < 0 || ox + w > monitorBackdrop.width || oy + h > monitorBackdrop.height) return false;
			pic.pixels.resize(static_cast<size_t>(w) * h);
			for (int y = 0; y < h; ++y)
			{
				const UINT32* srcRow = monitorBackdrop.pixels.data() + static_cast<size_t>(oy + y) * monitorBackdrop.width + ox;
				std::copy(srcRow, srcRow + w, pic.pixels.begin() + static_cast<size_t>(y) * w);
			}
			return true;
		}

		static bool LooksPainted(const Picture& win, const Picture& bg)
		{
			const LONG dx = win.frame.left - bg.frame.left, dy = win.frame.top - bg.frame.top;
			int samples{}, different{}, nonUniform{};
			const UINT32 refPx = win.pixels[static_cast<size_t>(win.height / 2) * win.width + (win.width / 2)];
			for (int y = 8; y < win.height - 8; y += 16)
			{
				for (int x = 8; x < win.width - 8; x += 16)
				{
					const LONG bx = x + dx, by = y + dy;
					if (bx < 0 || by < 0 || bx >= bg.width || by >= bg.height) continue;
					const UINT32 a = win.pixels[static_cast<size_t>(y) * win.width + x];
					const UINT32 b = bg.pixels[static_cast<size_t>(by) * bg.width + bx];
					int dBg{}, dRef{};
					for (int c = 0; c < 24; c += 8)
					{
						dBg += std::abs(static_cast<int>((a >> c) & 0xFF) - static_cast<int>((b >> c) & 0xFF));
						dRef += std::abs(static_cast<int>((a >> c) & 0xFF) - static_cast<int>((refPx >> c) & 0xFF));
					}
					++samples;
					if (dBg > 24) ++different;
					if (dRef > 18) ++nonUniform;
				}
			}
			return samples > 0 && different * 25 >= samples && nonUniform * 25 >= samples;
		}

		static POINT AnchorOf(HWND window, const RECT& frame, bool preferCursor = false)
		{
			return TaskbarAnchor::Find(window, frame, preferCursor);
		}

		static RECT BoundsOf(Kind kind, const RECT& frame, const POINT& anchor, float scale, DWORD style)
		{
			RECT b = frame;
			const int pad = static_cast<int>(std::lround(36.f * scale));
			if (style < OpenGlass::MotionSettings::Portal && (kind == Kind::Open || kind == Kind::Close))
			{
				InflateRect(&b, pad, pad);
			}
			else
			{
				const LONG sway = (std::max)(static_cast<LONG>(std::ceil(0.08f * (frame.right - frame.left))) + 8, static_cast<LONG>(pad));
				b.left = (std::min)(b.left, anchor.x) - sway;
				b.right = (std::max)(b.right, anchor.x) + sway;
				b.top = (std::min)(b.top, anchor.y) - pad;
				b.bottom = (std::max)(b.bottom, anchor.y) + static_cast<LONG>(std::lround(12.f * scale));
			}
			MONITORINFO mi{ sizeof(mi) };
			if (GetMonitorInfoW(MonitorFromRect(&frame, MONITOR_DEFAULTTONEAREST), &mi))
			{
				IntersectRect(&b, &b, &mi.rcMonitor);
				if (EqualRect(&b, &mi.rcMonitor)) b.top += 1;
			}
			return b;
		}

		bool MakeTexture(const Picture& pic, ComPtr<ID3D11ShaderResourceView>& view)
		{
			D3D11_TEXTURE2D_DESC td{};
			td.Width = pic.width;
			td.Height = pic.height;
			td.MipLevels = td.ArraySize = 1;
			td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
			td.SampleDesc.Count = 1;
			td.Usage = D3D11_USAGE_IMMUTABLE;
			td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
			const D3D11_SUBRESOURCE_DATA sd{ pic.pixels.data(), static_cast<UINT>(pic.width * 4), 0 };
			ComPtr<ID3D11Texture2D> tex;
			return SUCCEEDED(device->CreateTexture2D(&td, &sd, &tex))
				&& SUCCEEDED(device->CreateShaderResourceView(tex.Get(), nullptr, &view));
		}

		// The picture's texture, uploaded only the first time and kept with the picture after that.
		bool TextureOf(const Picture& pic, ComPtr<ID3D11ShaderResourceView>& view)
		{
			if (pic.view && pic.viewDevice == deviceGeneration) { view = pic.view; return true; }
			if (pic.pixels.empty() || !MakeTexture(pic, view)) return false;
			pic.view = view;
			pic.viewDevice = deviceGeneration;
			return true;
		}

		// A backdrop crop's texture, copied on the GPU from the monitor capture already there (well under a millisecond),
		// or uploaded from its pixels when that capture is gone.
		bool BackdropTexture(Picture& bg, ComPtr<ID3D11ShaderResourceView>& view)
		{
			const int w = bg.width, h = bg.height;
			const int ox = bg.frame.left - monitorBackdrop.rect.left;
			const int oy = bg.frame.top - monitorBackdrop.rect.top;
			if (monitorBackdrop.texture && monitorBackdrop.textureDevice == deviceGeneration && bg.at == monitorBackdrop.capturedAt
				&& ox >= 0 && oy >= 0 && ox + w <= monitorBackdrop.width && oy + h <= monitorBackdrop.height)
			{
				D3D11_TEXTURE2D_DESC td{};
				td.Width = w;
				td.Height = h;
				td.MipLevels = td.ArraySize = 1;
				td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
				td.SampleDesc.Count = 1;
				td.Usage = D3D11_USAGE_DEFAULT;
				td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
				ComPtr<ID3D11Texture2D> tex;
				if (SUCCEEDED(device->CreateTexture2D(&td, nullptr, &tex)))
				{
					const D3D11_BOX box{ static_cast<UINT>(ox), static_cast<UINT>(oy), 0, static_cast<UINT>(ox + w), static_cast<UINT>(oy + h), 1 };
					context->CopySubresourceRegion(tex.Get(), 0, 0, 0, 0, monitorBackdrop.texture.Get(), 0, &box);
					if (SUCCEEDED(device->CreateShaderResourceView(tex.Get(), nullptr, &view))) return true;
				}
			}
			return FillBackdropPixels(bg) && MakeTexture(bg, view);
		}

		// Moves the overlay over the job's place and shows it on top, in one call. Two calls cost a few more milliseconds.
		static void ShowOverlay(const Job& job)
		{
			SetWindowPos(job.overlay, HWND_TOPMOST, job.place.left, job.place.top,
				job.place.right - job.place.left, job.place.bottom - job.place.top, SWP_NOACTIVATE | SWP_SHOWWINDOW);
		}

		// A hidden overlay still took the clicks meant for WinUI and XAML app content where it last stood, and the taskbar
		// pills under it lost the top of their glass. So between animations it waits off every screen, one pixel small.
		// ShowOverlay gives it back its place and size.
		static constexpr int kParkedAt = -32000;
		static void ParkSlot(const Slot& slot)
		{
			SetWindowPos(slot.overlay, nullptr, kParkedAt, kParkedAt, 1, 1, SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER);
		}

		// Window, swap chain and composition target for a ready overlay for the monitor rect. Left hidden, clear and parked.
		bool MakeSlot(Slot& slot, const RECT& rect)
		{
			FreeSlot(slot);
			const int w = rect.right - rect.left, h = rect.bottom - rect.top;
			if (w <= 0 || h <= 0) return false;
			slot.overlay = CreateWindowExW(
				WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
				kOverlayClass, L"", WS_POPUP, kParkedAt, kParkedAt, 1, 1, nullptr, nullptr, instance, nullptr);
			if (!slot.overlay) return false;
			const BOOL on = TRUE;
			DwmSetWindowAttribute(slot.overlay, DWMWA_TRANSITIONS_FORCEDISABLED, &on, sizeof(on));
			const DWMNCRENDERINGPOLICY policy = DWMNCRP_DISABLED;
			DwmSetWindowAttribute(slot.overlay, DWMWA_NCRENDERING_POLICY, &policy, sizeof(policy));
			const DWM_WINDOW_CORNER_PREFERENCE corner = DWMWCP_DONOTROUND;
			DwmSetWindowAttribute(slot.overlay, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));
			const COLORREF border = DWMWA_COLOR_NONE;
			DwmSetWindowAttribute(slot.overlay, DWMWA_BORDER_COLOR, &border, sizeof(border));
			DXGI_SWAP_CHAIN_DESC1 desc{};
			desc.Width = w;
			desc.Height = h;
			desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
			desc.SampleDesc.Count = 1;
			desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
			desc.BufferCount = 2;
			desc.Scaling = DXGI_SCALING_STRETCH;
			desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
			desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
			ComPtr<ID3D11Texture2D> buf;
			HRESULT hr = factory->CreateSwapChainForComposition(device.Get(), &desc, nullptr, &slot.chain);
			if (SUCCEEDED(hr)) hr = slot.chain->GetBuffer(0, IID_PPV_ARGS(&buf));
			if (SUCCEEDED(hr)) hr = device->CreateRenderTargetView(buf.Get(), nullptr, &slot.target);
			if (SUCCEEDED(hr)) hr = composition->CreateTargetForHwnd(slot.overlay, TRUE, &slot.compositionTarget);
			if (SUCCEEDED(hr)) hr = composition->CreateVisual(&slot.visual);
			if (SUCCEEDED(hr)) hr = slot.visual->SetContent(slot.chain.Get());
			if (SUCCEEDED(hr)) hr = slot.compositionTarget->SetRoot(slot.visual.Get());
			if (FAILED(hr)) { FreeSlot(slot); return false; }
			const float clear[4]{};
			context->ClearRenderTargetView(slot.target.Get(), clear);
			slot.chain->Present(0, 0);
			composition->Commit();
			slot.rect = rect;
			return true;
		}

		void FreeSlot(Slot& slot)
		{
			slot.visual.Reset();
			slot.compositionTarget.Reset();
			slot.target.Reset();
			slot.chain.Reset();
			if (slot.overlay) DestroyWindow(slot.overlay);
			slot.overlay = nullptr;
			slot.rect = {};
			slot.busy = false;
		}

		void DropSlots()
		{
			for (auto& slot : slots) if (!slot->busy) FreeSlot(*slot);
			slots.erase(std::remove_if(slots.begin(), slots.end(), [](const auto& s) { return !s->overlay; }), slots.end());
		}

		// A free ready overlay for the monitor holding these bounds, made now if there is room for one more.
		// Bounds that leave the monitor get an overlay of their own, as before.
		Slot* SlotFor(const RECT& bounds)
		{
			MONITORINFO mi{ sizeof(mi) };
			if (!GetMonitorInfoW(MonitorFromRect(&bounds, MONITOR_DEFAULTTONEAREST), &mi)) return nullptr;
			const RECT& m = mi.rcMonitor;
			if (bounds.left < m.left || bounds.top < m.top || bounds.right > m.right || bounds.bottom > m.bottom) return nullptr;
			for (auto& slot : slots)
				if (!slot->busy && slot->overlay && EqualRect(&slot->rect, &m)) return slot.get();
			// A free one made for another monitor or an older resolution is made again for this one.
			for (auto& slot : slots)
				if (!slot->busy) return MakeSlot(*slot, m) ? slot.get() : nullptr;
			if (slots.size() >= 2) return nullptr;
			auto slot = std::make_unique<Slot>();
			if (!MakeSlot(*slot, m)) return nullptr;
			slots.push_back(std::move(slot));
			return slots.back().get();
		}

		// Made when motion starts, so even the first animation finds its overlay ready.
		void PrepareSlot()
		{
			if (!enabled || !EnsureDevice() || !slots.empty()) return;
			POINT origin{};
			MONITORINFO mi{ sizeof(mi) };
			if (!GetMonitorInfoW(MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY), &mi)) return;
			auto slot = std::make_unique<Slot>();
			if (MakeSlot(*slot, mi.rcMonitor)) slots.push_back(std::move(slot));
		}

		bool CreateOverlay(Job& job)
		{
			const int w = job.bounds.right - job.bounds.left, h = job.bounds.bottom - job.bounds.top;
			if (w <= 0 || h <= 0) return false;
			if (Slot* slot = SlotFor(job.bounds))
			{
				// The window covers only the bounds, so clicks elsewhere still reach the desktop. The monitor-sized
				// swap chain sits under it at the monitor's origin, and the job draws in monitor coordinates.
				slot->busy = true;
				job.slot = slot;
				job.overlay = slot->overlay;
				job.chain = slot->chain;
				job.target = slot->target;
				job.compositionTarget = slot->compositionTarget;
				job.visual = slot->visual;
				job.visual->SetOffsetX(static_cast<float>(slot->rect.left - job.bounds.left));
				job.visual->SetOffsetY(static_cast<float>(slot->rect.top - job.bounds.top));
				job.place = job.bounds;	// ShowOverlay moves the window there
				job.bounds = slot->rect;
				if (job.picture && !TextureOf(*job.picture, job.texture)) return false;
				if (job.backdrop && !BackdropTexture(*job.backdrop, job.backdropTexture)) return false;
				return true;
			}
			job.place = job.bounds;
			job.overlay = CreateWindowExW(
				WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
				kOverlayClass, L"", WS_POPUP,
				job.bounds.left, job.bounds.top, w, h,
				nullptr, nullptr, instance, nullptr);
			if (!job.overlay) return false;
			const BOOL on = TRUE;
			DwmSetWindowAttribute(job.overlay, DWMWA_TRANSITIONS_FORCEDISABLED, &on, sizeof(on));
			const DWMNCRENDERINGPOLICY policy = DWMNCRP_DISABLED;
			DwmSetWindowAttribute(job.overlay, DWMWA_NCRENDERING_POLICY, &policy, sizeof(policy));
			const DWM_WINDOW_CORNER_PREFERENCE corner = DWMWCP_DONOTROUND;
			DwmSetWindowAttribute(job.overlay, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));
			const COLORREF border = DWMWA_COLOR_NONE;
			DwmSetWindowAttribute(job.overlay, DWMWA_BORDER_COLOR, &border, sizeof(border));

			DXGI_SWAP_CHAIN_DESC1 desc{};
			desc.Width = w;
			desc.Height = h;
			desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
			desc.SampleDesc.Count = 1;
			desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
			desc.BufferCount = 2;
			desc.Scaling = DXGI_SCALING_STRETCH;
			desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
			desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
			ComPtr<ID3D11Texture2D> buf;
			HRESULT hr = factory->CreateSwapChainForComposition(device.Get(), &desc, nullptr, &job.chain);
			if (SUCCEEDED(hr)) hr = job.chain->GetBuffer(0, IID_PPV_ARGS(&buf));
			if (SUCCEEDED(hr)) hr = device->CreateRenderTargetView(buf.Get(), nullptr, &job.target);
			if (SUCCEEDED(hr)) hr = composition->CreateTargetForHwnd(job.overlay, TRUE, &job.compositionTarget);
			if (SUCCEEDED(hr)) hr = composition->CreateVisual(&job.visual);
			if (SUCCEEDED(hr)) hr = job.visual->SetContent(job.chain.Get());
			if (SUCCEEDED(hr)) hr = job.compositionTarget->SetRoot(job.visual.Get());
			if (FAILED(hr)) return false;
			if (job.picture && !TextureOf(*job.picture, job.texture)) return false;
			if (job.backdrop && !BackdropTexture(*job.backdrop, job.backdropTexture)) return false;
			return true;
		}

		void ReleaseJob(Job& job)
		{
			if (!job.done) NoteJob(job);
			job.visual.Reset();
			job.compositionTarget.Reset();
			job.target.Reset();
			job.chain.Reset();
			job.texture.Reset();
			job.backdropTexture.Reset();
			if (Slot* slot = job.slot)
			{
				// Hidden first, then cleared, so the next animation never shows this one's last frame.
				ShowWindow(slot->overlay, SW_HIDE);
				ParkSlot(*slot);
				SetWindowDisplayAffinity(slot->overlay, WDA_NONE);
				const float clear[4]{};
				context->ClearRenderTargetView(slot->target.Get(), clear);
				slot->chain->Present(0, 0);
				composition->Commit();
				slot->busy = false;
				job.slot = nullptr;
			}
			else if (job.overlay) DestroyWindow(job.overlay);
			job.overlay = nullptr;
			job.done = true;
		}

		// Some apps bring themselves to the front while they open, and one frame of the real window showed through the
		// middle of the animation. If the job's app has risen above the overlay, the overlay goes back on top.
		void KeepOnTop(Job& job)
		{
			if (!job.overlay || !job.window || !IsWindow(job.window)) return;
			DWORD pid{};
			GetWindowThreadProcessId(job.window, &pid);
			int steps{};
			for (HWND above = GetWindow(job.overlay, GW_HWNDPREV); above && steps < 24; above = GetWindow(above, GW_HWNDPREV), ++steps)
			{
				DWORD abovePid{};
				if (above == job.window || (pid && GetWindowThreadProcessId(above, &abovePid) && abovePid == pid))
				{
					SetWindowPos(job.overlay, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
					++job.raised;
					return;
				}
			}
		}

		// One line per animation in %TEMP%\appmotion.txt, -dev builds only.
		void NoteJob([[maybe_unused]] const Job& job)
		{
#ifdef FLUIDGLASS_LOGS
			static constexpr const wchar_t* names[]{ L"minimize", L"restore", L"close", L"open" };
			SYSTEMTIME now{};
			GetLocalTime(&now);
			const float total = std::chrono::duration<float, std::milli>(Clock::now() - job.queued).count();
			wchar_t picture[32], cover[48];
			if (job.pictureAgeMs >= 0) swprintf_s(picture, L"%d ms old", job.pictureAgeMs); else wcscpy_s(picture, L"none");
			if (job.coverAgeMs >= 0) swprintf_s(cover, L"%d ms old%s", job.coverAgeMs, job.coverHeld ? L" (taskbar)" : L"");
			else wcscpy_s(cover, L"none");
			if (FILE* file = OpenLog(L"appmotion.txt"))
			{
				fwprintf(file, L"%02u:%02u:%02u.%03u %s %s: event %lu ms late (start included), start %.1f ms, %s overlay, picture %s, backdrop %s, %d frames, %.0f ms, rose above us %d, %s\n",
					now.wHour, now.wMinute, now.wSecond, now.wMilliseconds, names[static_cast<int>(job.kind)], job.className,
					job.lagMs, job.startMs, job.slot ? L"ready" : L"new", picture, cover, job.frames, total, job.raised,
					job.playing ? L"played" : L"never played");
				fclose(file);
			}
#endif
		}

		// One line when a window qualified but its animation did not start, and why.
		static void NoteSkip([[maybe_unused]] const wchar_t* kind, [[maybe_unused]] HWND window, [[maybe_unused]] const wchar_t* why)
		{
#ifdef FLUIDGLASS_LOGS
			SYSTEMTIME now{};
			GetLocalTime(&now);
			wchar_t cls[48]{};
			if (!GetClassNameW(window, cls, ARRAYSIZE(cls))) wcscpy_s(cls, L"?");
			if (FILE* file = OpenLog(L"appmotion.txt"))
			{
				fwprintf(file, L"%02u:%02u:%02u.%03u %s %s: skipped, %s\n", now.wHour, now.wMinute, now.wSecond, now.wMilliseconds, kind, cls, why);
				fclose(file);
			}
#endif
		}

		void CancelWindow(HWND window)
		{
			for (auto& j : jobs) if (!j->done && j->window == window) ReleaseJob(*j);
		}

		bool DrawJob(Job& job, GlassMotion::Layer layer, float phase, bool drawBackdropFirst = false)
		{
			const float clear[4]{};
			context->ClearRenderTargetView(job.target.Get(), clear);
			const int w = job.bounds.right - job.bounds.left, h = job.bounds.bottom - job.bounds.top;
			if (drawBackdropFirst && job.backdropTexture && job.backdrop)
			{
				const GlassMotion::Rect bgRect{
					static_cast<float>(job.backdrop->frame.left - job.bounds.left),
					static_cast<float>(job.backdrop->frame.top - job.bounds.top),
					static_cast<float>(job.backdrop->width),
					static_cast<float>(job.backdrop->height),
				};
				motion.Draw(context.Get(), job.target.Get(), w, h, job.backdropTexture.Get(), bgRect, {}, GlassMotion::Layer::Flat, 0.f, job.backdrop->scale);
			}
			if (job.texture)
			{
				const GlassMotion::Rect rect{
					static_cast<float>(job.frame.left - job.bounds.left),
					static_cast<float>(job.frame.top - job.bounds.top),
					static_cast<float>(job.frame.right - job.frame.left),
					static_cast<float>(job.frame.bottom - job.frame.top),
				};
				const GlassMotion::Point anchor{
					static_cast<float>(job.anchor.x - job.bounds.left),
					static_cast<float>(job.anchor.y - job.bounds.top),
				};
				motion.Draw(context.Get(), job.target.Get(), w, h, job.texture.Get(), rect, anchor,
					layer, phase, job.picture->scale,
					GlassMotion::IsOpenLayer(layer) ? job.backdropTexture.Get() : nullptr);
			}
			const HRESULT hr = job.chain->Present(0, 0);
			return hr != DXGI_ERROR_DEVICE_REMOVED && hr != DXGI_ERROR_DEVICE_RESET;
		}

		void PruneMaps()
		{
			while (cache.size() > kMaxCache)
			{
				auto oldest = cache.begin();
				for (auto it = cache.begin(); it != cache.end(); ++it)
					if (it->second->at < oldest->second->at) oldest = it;
				cache.erase(oldest);
			}
			while (kept.size() > kMaxKept)
			{
				auto oldest = kept.begin();
				for (auto it = kept.begin(); it != kept.end(); ++it)
					if (it->second->at < oldest->second->at) oldest = it;
				kept.erase(oldest);
			}
			const ULONGLONG now = GetTickCount64();
			for (auto it = recentMinimize.begin(); it != recentMinimize.end(); )
				it = (now - it->second > 2000) ? recentMinimize.erase(it) : std::next(it);
			for (auto it = createdAt.begin(); it != createdAt.end(); )
				it = (now - it->second > 3000) ? createdAt.erase(it) : std::next(it);
		}

		void RefreshSnapshot(HWND window, bool refreshAnchor = false)
		{
			if (!enabled || !jobs.empty() || !IsAppWindow(window) || IsIconic(window) || IsCloaked(window)) return;
			RECT frame{};
			if (!FrameOf(window, frame) || !IsReasonableSize(window, frame) || !Unoccluded(window, frame)) return;
			const UINT dpi = GetDpiForWindow(window);
			const float scale = (std::max)(0.5f, (dpi ? dpi : 96) / 96.f);
			if (auto pic = CopyRectFromScreen(frame, scale, !IsZoomed(window)))
			{
				const auto prev = cache.find(window);
				if (refreshAnchor || prev == cache.end() || !prev->second->hasAnchor)
				{
					pic->anchor = AnchorOf(window, frame, false);
					pic->hasAnchor = true;
				}
				else
				{
					pic->anchor = prev->second->anchor;
					pic->hasAnchor = true;
				}
				// Uploaded now, while nothing is waiting, so a minimize only has to draw it.
				ComPtr<ID3D11ShaderResourceView> view;
				if (EnsureDevice()) TextureOf(*pic, view);
				cache[window] = std::move(pic);
				PruneMaps();
			}
		}

		void StartCloseOrMinimize(HWND window, Kind kind)
		{
			const double started = Now();
			if (!enabled || !EnsureDevice()) return;
			std::shared_ptr<Picture> pic;
			POINT cachedAnchor{};
			bool hasCachedAnchor{};
			if (const auto it = cache.find(window); it != cache.end())
			{
				hasCachedAnchor = it->second->hasAnchor;
				cachedAnchor = it->second->anchor;
				pic = it->second;
			}
			// A snapshot from the last two seconds at the same place is used as it is. Grabbing the screen again took 30 to
			// 90 ms on the test laptop, and the desktop showed where the window had been until the glass came.
			RECT live{};
			const bool recent = pic && GetTickCount64() - pic->at < 2000 && FrameOf(window, live)
				&& std::abs(live.left - pic->frame.left) <= 4 && std::abs(live.top - pic->frame.top) <= 4
				&& std::abs(live.right - pic->frame.right) <= 4 && std::abs(live.bottom - pic->frame.bottom) <= 4;
			if (kind == Kind::Minimize && !recent && IsWindow(window) && IsWindowVisible(window) && !IsIconic(window) && !IsCloaked(window))
			{
				RECT frame{};
				if (FrameOf(window, frame) && IsReasonableSize(window, frame) && Unoccluded(window, frame))
				{
					const UINT dpi = GetDpiForWindow(window);
					const float scale = (std::max)(0.5f, (dpi ? dpi : 96) / 96.f);
					if (auto fresh = CopyRectFromScreen(frame, scale, !IsZoomed(window)))
						pic = std::move(fresh);
				}
			}
			if (!pic) return;
			POINT anchor{};
			if (kind == Kind::Minimize)
			{
				anchor = AnchorOf(window, pic->frame, true);
				pic->anchor = anchor;
				pic->hasAnchor = true;
			}
			else
			{
				// On Close, the HWND may already be gone — prefer exact cached anchor captured while alive.
				anchor = hasCachedAnchor ? cachedAnchor : AnchorOf(window, pic->frame, false);
			}
			InvalidateBackdrop();
			CancelWindow(window);
			auto job = std::make_unique<Job>();
			job->kind = kind;
			job->window = window;
			job->style = GlassMotion::ChooseStyle(window, job->kind);
			job->picture = pic;
			job->frame = pic->frame;
			job->anchor = anchor;
			if (job->style >= OpenGlass::MotionSettings::Portal && IsWindow(window))
			{
				job->anchor = TaskbarAnchor::Cinematic(window, pic->frame);
				pic->anchor = job->anchor;
			}
			job->bounds = BoundsOf(kind, job->frame, job->anchor, pic->scale, job->style);
			if (!CreateOverlay(*job)) { ReleaseJob(*job); return; }
			job->queued = job->began = Clock::now();
			job->playing = true;
			if (!DrawJob(*job, kind == Kind::Minimize ? GlassMotion::FoldLayer(job->style) : GlassMotion::CloseLayer(job->style), 0.02f))
			{
				ReleaseJob(*job);
				return;
			}
			composition->Commit();
			ShowOverlay(*job);
			Started(*job, started);
			if (kind == Kind::Minimize)
			{
				kept[window] = pic;
				recentMinimize[window] = GetTickCount64();
			}
			else
			{
				cache.erase(window);
				kept.erase(window);
				knownVisible.erase(window);
			}
			PruneMaps();
			jobs.push_back(std::move(job));
		}

		void StartRestore(HWND window)
		{
			const double started = Now();
			if (!enabled || !EnsureDevice()) return;
			const auto it = kept.find(window);
			if (it == kept.end()) return;
			auto pic = it->second;
			kept.erase(it);
			RECT frame = pic->frame;
			RECT live{};
			if (FrameOf(window, live) && live.left > -30000 && live.top > -30000)
			{
				const int lw = live.right - live.left, lh = live.bottom - live.top;
				if (std::abs(lw - pic->width) <= 24 && std::abs(lh - pic->height) <= 24) frame = live;
			}
			const DWORD style = GlassMotion::ChooseStyle(window, Kind::Restore);
			const POINT anchor = style >= OpenGlass::MotionSettings::Portal ? TaskbarAnchor::Cinematic(window, frame) : AnchorOf(window, frame, true);
			const RECT bounds = BoundsOf(Kind::Restore, frame, anchor, pic->scale, style);
			// Crop backdrop strictly to `frame` (never down over the taskbar thumbnail strip!), and only if freshly captured
			// (< 450 ms) or held from the taskbar the user is still on.
			const bool held = monitorBackdrop.held;
			auto bg = CropBackdrop(frame, pic->scale, held ? kHeldBackdropMs : 450, false);
			InvalidateBackdrop();
			CancelWindow(window);
			auto job = std::make_unique<Job>();
			job->kind = Kind::Restore;
			job->window = window;
			job->style = style;
			job->picture = pic;
			job->backdrop = bg;	// may be null -> clean transparent droplet restore with zero stale ghost!
			job->coverHeld = bg && held;
			job->frame = frame;
			job->anchor = anchor;
			job->bounds = bounds;
			if (!CreateOverlay(*job)) { ReleaseJob(*job); return; }
			job->queued = job->began = Clock::now();
			job->playing = true;
			MotionCue::Send(MotionCue::Seam, job->anchor.x);
			if (!DrawJob(*job, GlassMotion::FoldLayer(job->style), 0.98f, bg != nullptr)) { ReleaseJob(*job); return; }
			composition->Commit();
			ShowOverlay(*job);
			Started(*job, started);
			jobs.push_back(std::move(job));
		}

		void StartOpen(HWND window)
		{
			const double started = Now();
			if (!enabled || !EnsureDevice() || !IsAppWindow(window) || IsIconic(window) || IsCloaked(window)) return;
			if (knownVisible.count(window)) return;
			knownVisible.insert(window);
			RECT frame{};
			if (!FrameOf(window, frame) || !IsReasonableSize(window, frame)) return;
			const UINT dpi = GetDpiForWindow(window);
			const float scale = (std::max)(0.5f, (dpi ? dpi : 96) / 96.f);
			const DWORD style = GlassMotion::ChooseStyle(window, Kind::Open);
			const POINT anchor = style >= OpenGlass::MotionSettings::Portal ? TaskbarAnchor::Cinematic(window, frame) : AnchorOf(window, frame, false);
			const RECT bounds = BoundsOf(Kind::Open, frame, anchor, scale, style);
			auto bg = CropBackdrop(bounds, scale, monitorBackdrop.held ? kHeldBackdropMs : 600, false);
			InvalidateBackdrop();
			if (!bg)	// no fresh clean pre-launch backdrop -> let Windows show normally with zero glitch
			{
				NoteSkip(L"open", window, L"no desktop capture from the last 600 ms to cover it with");
				return;
			}
			CancelWindow(window);
			auto job = std::make_unique<Job>();
			job->kind = Kind::Open;
			job->window = window;
			job->style = style;
			job->backdrop = bg;
			job->frame = frame;
			job->anchor = anchor;
			job->bounds = bounds;
			if (!CreateOverlay(*job)) { ReleaseJob(*job); return; }
			if (!SetWindowDisplayAffinity(job->overlay, WDA_EXCLUDEFROMCAPTURE)) { ReleaseJob(*job); return; }
			job->queued = Clock::now();
			// Cover the newly appearing window immediately with the clean pre-launch backdrop while it paints
			if (!DrawJob(*job, GlassMotion::Layer::Flat, 0.f, true)) { ReleaseJob(*job); return; }
			composition->Commit();
			ShowOverlay(*job);
			Started(*job, started);
			// The pixels are needed only later, to see when the new window has painted. Filled in now the cover is up.
			if (!FillBackdropPixels(*bg)) { ReleaseJob(*job); return; }
			jobs.push_back(std::move(job));
		}

		// Notes, for the -dev log, how late the event came and how long the job took to get on screen.
		void Started(Job& job, double started)
		{
			job.startMs = static_cast<float>(Now() - started);
			job.lagMs = eventTime ? GetTickCount() - eventTime : 0;
			const ULONGLONG tick = GetTickCount64();
			job.pictureAgeMs = job.picture ? static_cast<int>(tick - job.picture->at) : -1;
			job.coverAgeMs = job.backdrop ? static_cast<int>(tick - job.backdrop->at) : -1;
			if (!GetClassNameW(job.window, job.className, ARRAYSIZE(job.className))) wcscpy_s(job.className, L"?");
		}

		// The centre of the window's taskbar button, where DWM's Fold lands: GetWindowMinimizeRect, the call uDWM makes for a
		// minimize. A rect that is not on a taskbar does not count (a window without a button). Where the call itself fails,
		// and only if search is allowed, the button is looked up the way AppMotion's own Fold finds it. A rect narrower than a
		// button (WindowButton::MinButtonWidth) is not on the window's button: the button is looked up then too, and if none
		// matches the window the rect stays, since DWM's droplet goes there as well.
		// 0: no button, 1: from GetWindowMinimizeRect, 2: from the taskbar search, 3: from the taskbar search after a rect
		// too narrow, a position DWM learns only from Publish.
		static int ButtonX(HWND window, LONG& x, bool search)
		{
			using GetWindowMinimizeRectFn = BOOL(WINAPI*)(HWND, LPRECT);
			static const auto getRect = reinterpret_cast<GetWindowMinimizeRectFn>(
				GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetWindowMinimizeRect"));
			if (!window || !IsWindow(window)) return 0;
			RECT button{};
			if (getRect && getRect(window, &button))
			{
				if (IsRectEmpty(&button)) return 0;
				const POINT centre{ (button.left + button.right) / 2, (button.top + button.bottom) / 2 };
				const HMONITOR monitor = MonitorFromPoint(centre, MONITOR_DEFAULTTONULL);
				const HWND tray = monitor ? TaskbarAnchor::FindTrayForMonitor(monitor) : nullptr;
				RECT bar{};
				if (!tray || !GetWindowRect(tray, &bar) || !PtInRect(&bar, centre)) return 0;
				x = centre.x;
				if (button.right - button.left >= OpenGlass::WindowButton::MinButtonWidth) return 1;
				RECT frame{};
				bool matched{};
				if (!FrameOf(window, frame)) return 1;
				const LONG found = TaskbarAnchor::Find(window, frame, false, &matched).x;
				if (!matched) return 1;
				x = found;
				return 3;
			}
			RECT frame{};
			if (!search || !FrameOf(window, frame)) return 0;
			bool matched{};
			x = TaskbarAnchor::Find(window, frame, false, &matched).x;
			return matched ? 2 : 0;
		}

		// Tells DWM's droplet where the button of a window with a too narrow minimize rect really is (WindowButton.hpp): on the
		// host window, in the slot that already holds the window, else in the next one in turn.
		void PublishButton(HWND window, LONG x)
		{
			const HWND host = FindWindowW(OpenGlass::WindowButton::HostClass, nullptr);
			if (!host) return;
			unsigned slot = OpenGlass::WindowButton::SlotCount;
			for (unsigned i = 0; i < OpenGlass::WindowButton::SlotCount; ++i)
			{
				LONG old{};
				const auto value = static_cast<std::uint64_t>(reinterpret_cast<ULONG_PTR>(GetPropW(host, OpenGlass::WindowButton::Slots[i])));
				if (OpenGlass::WindowButton::Unpack(value, window, old))
				{
					if (old == x) return;
					slot = i;
					break;
				}
			}
			if (slot == OpenGlass::WindowButton::SlotCount) slot = nextButtonSlot++ % OpenGlass::WindowButton::SlotCount;
			published.insert(window);
			if (published.size() > 64)
				for (auto it = published.begin(); it != published.end(); )
					it = IsWindow(*it) ? std::next(it) : published.erase(it);
			SetPropW(host, OpenGlass::WindowButton::Slots[slot], reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(OpenGlass::WindowButton::Pack(window, x))));
#ifdef FLUIDGLASS_LOGS
			wchar_t line[120];
			swprintf_s(line, L"droplet button hwnd=%p x=%ld slot=%u", window, x, slot);
			WindowAnimations::Note(line);
#endif
		}

		void ForgetButton(HWND window)
		{
			published.erase(window);
			const HWND host = FindWindowW(OpenGlass::WindowButton::HostClass, nullptr);
			if (!host) return;
			for (const auto* name : OpenGlass::WindowButton::Slots)
			{
				LONG x{};
				if (OpenGlass::WindowButton::Unpack(static_cast<std::uint64_t>(reinterpret_cast<ULONG_PTR>(GetPropW(host, name))), window, x))
					RemovePropW(host, name);
			}
		}

		// Holds a cue back until the droplet gets there. Thread timers with a callback run from DispatchMessage, which this
		// thread's loop calls while it waits for events.
		void CancelCues(HWND window)
		{
			for (auto it = pendingCues.begin(); it != pendingCues.end(); )
			{
				if (!window || it->second.window == window)
				{
					KillTimer(nullptr, it->first);
					it = pendingCues.erase(it);
				}
				else ++it;
			}
		}

		void ReadMotionMode()
		{
			const bool active = StartLens::MotionEnabled() && OpenGlass::MotionSettings::AppWindows(ReadMotionValue);
			enabled = active && !OpenGlass::MotionSettings::NativeBuild();
			const bool native = active && !enabled && ReadMotionValue(L"FluidGlassAnimProbe", 1);
			dropletMs = std::clamp<DWORD>(ReadMotionValue(L"FluidGlassWindowDropletMs", 400), 200, 2000);
			if (cueOnly && !native)
			{
				CancelCues(nullptr);
				while (!published.empty()) ForgetButton(*published.begin());
				buttonX.clear();
				recentMinimize.clear();
				recentRestore.clear();
				recentSeam.clear();
				minimized.clear();
				shown.clear();
			}
			cueOnly = native;
		}

		void QueueCue(HWND window, MotionCue::Kind kind, LONG x, float delayMs)
		{
			const UINT delay = static_cast<UINT>((std::max)(0.f, delayMs));
			const UINT_PTR id = delay >= USER_TIMER_MINIMUM ? SetTimer(nullptr, 0, delay, CueTimerProc) : 0;
			if (!id)
			{
				MotionCue::Send(kind, x);
				return;
			}
			pendingCues[id] = { window, kind, x, GetTickCount64() + delay };
		}

		void FireCue(UINT_PTR id)
		{
			const auto it = pendingCues.find(id);
			// A canceled timer can still have a WM_TIMER queued with a recycled ID.
			if (it == pendingCues.end() || GetTickCount64() + 1 < it->second.due) return;
			KillTimer(nullptr, id);
			const auto cue = it->second;
			pendingCues.erase(it);
			if (cueOnly) MotionCue::Send(cue.kind, cue.x);
		}

		void NoteCue([[maybe_unused]] const wchar_t* what, [[maybe_unused]] HWND window, [[maybe_unused]] LONG x,
			[[maybe_unused]] int source, [[maybe_unused]] float delayMs, [[maybe_unused]] DWORD lag)
		{
#ifdef FLUIDGLASS_LOGS
			wchar_t line[200];
			swprintf_s(line, L"droplet cue %s hwnd=%p x=%ld from %s in %.0f ms (event lag %lu ms)", what, window, x,
				source == 1 ? L"minimize rect" : source == 2 ? L"taskbar search" : source == 3 ? L"taskbar search, narrow rect" : L"noted button",
				(std::max)(0.f, delayMs), lag);
			WindowAnimations::Note(line);
#endif
		}

		// Cue-only mode. A minimize sends Fold so the ripple dips as the droplet sinks into the button, a close sends Seam
		// just before the pearl pops. Both follow the droplet's length the way DWM scales it (Shared::GetWindowDropletMs:
		// minimize 545/500, close 515/500 of the open).
		void OnDropletEvent(DWORD event, HWND hwnd)
		{
			// Measured when the cue is queued, so a slow button lookup counts too.
			const auto lagNow = [this]() -> DWORD { return eventTime ? GetTickCount() - eventTime : 0; };
			const ULONGLONG now = GetTickCount64();
			for (auto it = recentMinimize.begin(); it != recentMinimize.end(); )
				it = (now - it->second > 2000) ? recentMinimize.erase(it) : std::next(it);
			for (auto it = recentSeam.begin(); it != recentSeam.end(); )
				it = (now - it->second > 2000) ? recentSeam.erase(it) : std::next(it);
			for (auto it = recentRestore.begin(); it != recentRestore.end(); )
				it = (now - it->second > 2000) ? recentRestore.erase(it) : std::next(it);
			if (shown.size() > 256)
				for (auto it = shown.begin(); it != shown.end(); )
					it = IsWindow(*it) ? std::next(it) : shown.erase(it);
			switch (event)
			{
			case EVENT_OBJECT_SHOW:
			{
				if (IsAppWindow(hwnd, true, true))
				{
					shown.insert(hwnd);
					if (!IsIconic(hwnd) && !minimized.count(hwnd)) CancelCues(hwnd);
				}
				break;
			}
			case EVENT_SYSTEM_FOREGROUND:
			case EVENT_SYSTEM_MINIMIZEEND:
			{
				const bool isRestore = (event == EVENT_SYSTEM_MINIMIZEEND);
				const bool wasMinimized = isRestore && (minimized.erase(hwnd) != 0);
				if (isRestore)
				{
					CancelCues(hwnd);
					recentMinimize.erase(hwnd);
				}
				if (IsWindowVisible(hwnd)) shown.insert(hwnd);
				// A close is often seen only after the window has gone, so its button is noted while it is here. A button DWM
				// cannot learn from Windows is published now, so a restore or the next minimize starts from it.
				LONG x{};
				int source = IsAppWindow(hwnd, !isRestore, true) ? ButtonX(hwnd, x, isRestore) : 0;
				if (source) buttonX[hwnd] = x;
				if (source == 3) PublishButton(hwnd, x);
				if (isRestore)
				{
					// Send an outward upward Seam ripple on the taskbar right as the window launches out of its button.
					ANIMATIONINFO info{ sizeof(info) };
					const bool sysAnim = !SystemParametersInfoW(SPI_GETANIMATION, sizeof(info), &info, 0) || info.iMinAnimate;
					const auto prevRestore = recentRestore.find(hwnd);
					const bool cool = prevRestore == recentRestore.end() || now - prevRestore->second >= 400;
					if (sysAnim && cool)
					{
						if (!source)
						{
							const auto noted = buttonX.find(hwnd);
							if (noted != buttonX.end() && (wasMinimized || IsAppWindow(hwnd, false, true)))
								x = noted->second;
							else
								source = -1;
						}
						if (source >= 0)
						{
							const DWORD lag = lagNow();
							NoteCue(L"restore-seam", hwnd, x, source, 0.f, lag);
							QueueCue(hwnd, MotionCue::Seam, x, 0.f);
							recentRestore[hwnd] = now;
						}
					}
				}
				if (buttonX.size() > 64)
					for (auto it = buttonX.begin(); it != buttonX.end(); )
						it = IsWindow(it->first) ? std::next(it) : buttonX.erase(it);
				if (minimized.size() > 64)
					for (auto it = minimized.begin(); it != minimized.end(); )
						it = IsWindow(*it) ? std::next(it) : minimized.erase(it);
				break;
			}
			case EVENT_SYSTEM_MINIMIZESTART:
			{
				if (!IsAppWindow(hwnd, false, true)) break;
				CancelCues(hwnd);
				recentRestore.erase(hwnd);
				minimized.insert(hwnd);
				// Without Windows' minimize animation DWM plays no droplet.
				ANIMATIONINFO info{ sizeof(info) };
				if (SystemParametersInfoW(SPI_GETANIMATION, sizeof(info), &info, 0) && !info.iMinAnimate) break;
				LONG x{};
				const int source = ButtonX(hwnd, x, true);
				if (!source) break;
				// First, since DWM's droplet is already on its way and reads it until it turns toward the taskbar.
				if (source == 3) PublishButton(hwnd, x);
				buttonX[hwnd] = x;
				recentMinimize[hwnd] = now;
				// The droplet sinks into the button from 0.78 of its length, and the Fold ripple dips 155 ms after its cue.
				const DWORD lag = lagNow();
				const float delay = 0.78f * static_cast<float>(dropletMs) * 545.f / 500.f - 155.f - static_cast<float>(lag);
				NoteCue(L"fold", hwnd, x, source, delay, lag);
				QueueCue(hwnd, MotionCue::Fold, x, delay);
				break;
			}
			case EVENT_OBJECT_HIDE:
			case EVENT_OBJECT_DESTROY:
			{
				const bool alive = IsWindow(hwnd) != FALSE;
				if (event == EVENT_OBJECT_DESTROY && published.count(hwnd)) ForgetButton(hwnd);
				// Windows hides a visible window before it destroys it, so a destroy is a close only for a window shown and
				// not hidden since. A hide is one by itself: only a window on screen can be hidden.
				const bool wasShown = shown.erase(hwnd) != 0;
				if (event == EVENT_OBJECT_DESTROY && !wasShown)
				{
					minimized.erase(hwnd);
					buttonX.erase(hwnd);
					break;
				}
				// A window that goes while minimized gets no droplet from DWM, so it gets no ripple either. One that left the
				// minimized state without a MINIMIZEEND seen here closes as usual.
				const auto wasMinimized = minimized.find(hwnd);
				if (wasMinimized != minimized.end())
				{
					if (!alive || IsIconic(hwnd))
					{
						if (event == EVENT_OBJECT_DESTROY)
						{
							minimized.erase(wasMinimized);
							buttonX.erase(hwnd);
						}
						break;
					}
					minimized.erase(wasMinimized);
				}
				const auto recent = recentMinimize.find(hwnd);
				if (recent != recentMinimize.end() && now - recent->second < 600) break;
				// Windows reports a close twice, hidden and then destroyed. The second report comes after the button has gone.
				const auto seam = recentSeam.find(hwnd);
				if (seam != recentSeam.end() && now - seam->second < 1000) break;
				if (event == EVENT_OBJECT_HIDE && alive && (IsIconic(hwnd) || IsCloaked(hwnd))) break;
				const auto noted = buttonX.find(hwnd);
				LONG x{};
				int source = alive && IsAppWindow(hwnd, false, true) ? ButtonX(hwnd, x, false) : 0;
				if (!source)
				{
					if (noted == buttonX.end()) break;
					x = noted->second;
				}
				if (noted != buttonX.end()) buttonX.erase(noted);
				// The pearl pops at 0.63 of the close. The Seam ripple starts on its cue, 60 ms ahead, as AppMotion times it.
				const DWORD lag = lagNow();
				const float delay = 0.63f * static_cast<float>(dropletMs) * 515.f / 500.f - 60.f - static_cast<float>(lag);
				NoteCue(L"seam", hwnd, x, source, delay, lag);
				QueueCue(hwnd, MotionCue::Seam, x, delay);
				recentSeam[hwnd] = now;
				break;
			}
			}
		}

		void OnEvent(DWORD event, HWND hwnd, LONG idObject, LONG idChild)
		{
			if (!hwnd || idObject != OBJID_WINDOW || idChild != CHILDID_SELF) return;
			if (!enabled)
			{
				if (cueOnly) OnDropletEvent(event, hwnd);
				return;
			}
			switch (event)
			{
			case EVENT_OBJECT_CREATE:
			{
				if (GetAncestor(hwnd, GA_ROOT) == hwnd && !GetWindow(hwnd, GW_OWNER))
				{
					DWORD pid{};
					if (GetWindowThreadProcessId(hwnd, &pid) && pid != GetCurrentProcessId())
					{
						wchar_t cls[64]{};
						if (GetClassNameW(hwnd, cls, ARRAYSIZE(cls)) && !IsExcludedClass(cls))
						{
							createdAt[hwnd] = GetTickCount64();
							POINT pt{};
							GetCursorPos(&pt);
							CaptureMonitorBackdrop(pt);
						}
					}
				}
				break;
			}
			case EVENT_OBJECT_SHOW:
			{
				const auto it = createdAt.find(hwnd);
				if (it != createdAt.end() && GetTickCount64() - it->second < 2500)
				{
					createdAt.erase(it);
					StartOpen(hwnd);
				}
				else if (GetAncestor(hwnd, GA_ROOT) == hwnd && IsWindowVisible(hwnd))
				{
					// A window that comes back without an Open of ours, or a folder window, changes what a capture shows.
					wchar_t cls[64]{};
					if (IsAppWindow(hwnd) || (GetClassNameW(hwnd, cls, ARRAYSIZE(cls)) && !wcscmp(cls, L"CabinetWClass")))
						InvalidateBackdrop();
				}
				break;
			}
			case EVENT_SYSTEM_FOREGROUND:
			{
				lastForeground = hwnd;
				wchar_t cls[64]{};
				if (GetClassNameW(hwnd, cls, ARRAYSIZE(cls)))
				{
					if (!wcscmp(cls, L"Shell_TrayWnd") || !wcscmp(cls, L"Shell_SecondaryTrayWnd")
						|| !wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW"))
					{
						POINT pt{};
						GetCursorPos(&pt);
						CaptureMonitorBackdrop(pt);
						break;
					}
				}
				const auto it = createdAt.find(hwnd);
				if (it != createdAt.end() && GetTickCount64() - it->second < 2500 && !knownVisible.count(hwnd))
				{
					createdAt.erase(it);
					StartOpen(hwnd);
				}
				else if (IsAppWindow(hwnd))
				{
					// The user works in an app now, so a capture held from the taskbar may grow old. Not for a window being
					// restored: its restore may come right after this and needs that capture.
					if (!kept.count(hwnd)) monitorBackdrop.held = false;
					knownVisible.insert(hwnd);
					// Delay snapshot by 180 ms so layered/wxWidgets/Electron apps finish repainting after restore/focus.
					pendingRefreshHwnd = hwnd;
					pendingRefreshAt = GetTickCount64() + 180;
				}
				break;
			}
			case EVENT_SYSTEM_MINIMIZESTART:
			{
				if (IsAppWindow(hwnd, false) || cache.count(hwnd))
					StartCloseOrMinimize(hwnd, Kind::Minimize);
				else
					InvalidateBackdrop();	// a folder or other window leaves on its own animation
				break;
			}
			case EVENT_SYSTEM_MINIMIZEEND:
			{
				if (kept.count(hwnd))
					StartRestore(hwnd);
				else
					InvalidateBackdrop();	// a folder or other window came back on its own animation
				break;
			}
			case EVENT_OBJECT_HIDE:
			case EVENT_OBJECT_DESTROY:
			{
				// Any closing/hiding top-level window (including File Explorer!) invalidates any cached desktop backdrop
				// so a closed window can never appear as a stale ghost behind the next restoring app.
				wchar_t cls[64]{};
				if (GetClassNameW(hwnd, cls, ARRAYSIZE(cls)) && !wcscmp(cls, L"CabinetWClass"))
				{
					InvalidateBackdrop();
					break;
				}
				// An app window that goes away without an animation of ours, for example one closed from its thumbnail
				// before it was ever active, must not stay in a capture a later restore may still use.
				if (!cache.count(hwnd) && knownVisible.count(hwnd)) InvalidateBackdrop();
				if (!cache.count(hwnd)) break;
				const auto mit = recentMinimize.find(hwnd);
				if (mit != recentMinimize.end() && GetTickCount64() - mit->second < 600) break;
				if (event == EVENT_OBJECT_HIDE && IsWindow(hwnd) && (IsIconic(hwnd) || IsCloaked(hwnd))) break;
				StartCloseOrMinimize(hwnd, Kind::Close);
				break;
			}
			case EVENT_SYSTEM_MOVESIZEEND:
			{
				if (hwnd == GetForegroundWindow()) RefreshSnapshot(hwnd);
				break;
			}
			}
		}

		bool StepJob(Job& job, Clock::time_point now)
		{
			const float waited = std::chrono::duration<float, std::milli>(now - job.queued).count();
			const float elapsed = job.playing ? std::chrono::duration<float, std::milli>(now - job.began).count() : 0.f;
			// Hard safety cap so an overlay can never linger on screen
			if (waited > 700.f) { ReleaseJob(job); return true; }
			KeepOnTop(job);
			++job.frames;

			switch (job.kind)
			{
			case Kind::Minimize:
				if (!job.cueSent && elapsed >= kMinimizeMs * 0.50f)
				{
					job.cueSent = true;
					MotionCue::Send(MotionCue::Fold, job.anchor.x);
				}
				if (elapsed >= kMinimizeMs)
				{
					if (!job.cueSent) { job.cueSent = true; MotionCue::Send(MotionCue::Fold, job.anchor.x); }
					ReleaseJob(job);
					return true;
				}
				return DrawJob(job, GlassMotion::FoldLayer(job.style), elapsed / kMinimizeMs);

			case Kind::Close:
				if (!job.cueSent && elapsed >= kCloseMs * 0.40f)
				{
					job.cueSent = true;
					MotionCue::Send(MotionCue::Seam, job.anchor.x);
				}
				if (elapsed >= kCloseMs)
				{
					if (!job.cueSent) { job.cueSent = true; MotionCue::Send(MotionCue::Seam, job.anchor.x); }
					ReleaseJob(job);
					return true;
				}
				return DrawJob(job, GlassMotion::CloseLayer(job.style), elapsed / kCloseMs);

			case Kind::Restore:
				if (job.finishing) { ReleaseJob(job); return true; }
				if (elapsed >= kRestoreMs)
				{
					job.finishing = true;
					return DrawJob(job, GlassMotion::Layer::Flat, 0.f, job.backdropTexture != nullptr);
				}
				return DrawJob(job, GlassMotion::FoldLayer(job.style), 1.f - elapsed / kRestoreMs, job.backdropTexture != nullptr);

			case Kind::Open:
				if (job.finishing) { ReleaseJob(job); return true; }
				if (!job.playing)
				{
					if (!IsWindow(job.window) || IsIconic(job.window)) { ReleaseJob(job); return true; }
					if (++job.settle < 4) return true;	// give the new window ~50-65 ms to finish first paint
					RECT curFrame{};
					if (FrameOf(job.window, curFrame))
					{
						if (std::abs((curFrame.right - curFrame.left) - (job.frame.right - job.frame.left)) > 16
							|| std::abs((curFrame.bottom - curFrame.top) - (job.frame.bottom - job.frame.top)) > 16)
						{
							ReleaseJob(job);
							return true;
						}
					}
					auto pic = CopyRectFromScreen(job.frame, job.backdrop->scale, !IsZoomed(job.window));
					if (pic && LooksPainted(*pic, *job.backdrop))
					{
						job.picture = pic;
						if (!TextureOf(*pic, job.texture)) { ReleaseJob(job); return true; }
						SetWindowDisplayAffinity(job.overlay, WDA_NONE);
						job.playing = true;
						job.began = now;
						job.anchor = job.style >= OpenGlass::MotionSettings::Portal ? TaskbarAnchor::Cinematic(job.window, job.frame) : AnchorOf(job.window, job.frame, false);
						pic->anchor = job.anchor;
						pic->hasAnchor = true;
						MotionCue::Send(MotionCue::Seam, job.anchor.x);
						cache[job.window] = pic;
						return DrawJob(job, GlassMotion::OpenLayer(job.style), 0.02f, true);
					}
					if (waited >= 180.f) { ReleaseJob(job); return true; }
					return true;
				}
				if (elapsed >= kOpenMs)
				{
					job.finishing = true;
					return DrawJob(job, GlassMotion::OpenLayer(job.style), 1.f, true);
				}
				return DrawJob(job, GlassMotion::OpenLayer(job.style), elapsed / kOpenMs, true);
			}
			return true;
		}
	};

	inline thread_local Engine* t_engine{};

	inline LRESULT CALLBACK OverlayProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
	{
		switch (message)
		{
		case WM_NCHITTEST: return HTTRANSPARENT;
		case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
		}
		return DefWindowProcW(window, message, wParam, lParam);
	}

	inline void CALLBACK WinEventProc(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG idObject, LONG idChild, DWORD, DWORD time)
	{
		if (!t_engine) return;
		t_engine->eventTime = time;
		t_engine->OnEvent(event, hwnd, idObject, idChild);
		t_engine->eventTime = 0;
	}

	inline void CALLBACK CueTimerProc(HWND, UINT, UINT_PTR id, DWORD)
	{
		if (t_engine) t_engine->FireCue(id);
	}

	inline void Run(HINSTANCE instance)
	{
		SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
		// Windows' events wait in this thread's queue, so it is woken ahead of ordinary work.
		SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
		WNDCLASSEXW wc{ sizeof(wc) };
		wc.lpfnWndProc = OverlayProc;
		wc.hInstance = instance;
		wc.lpszClassName = kOverlayClass;
		wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
		RegisterClassExW(&wc);

		Engine engine;
		engine.instance = instance;
		engine.ReadMotionMode();
		t_engine = &engine;
		if (engine.enabled) engine.PrepareSlot();
		WindowAnimations animations;
		if (engine.enabled) animations.Pause();
		else animations.RestoreLeftover();

		// Seed already-open windows so they don't replay Open on first focus.
		EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL
		{
			auto* eng = reinterpret_cast<Engine*>(lp);
			if (Engine::IsAppWindow(hwnd)) eng->knownVisible.insert(hwnd);
			return TRUE;
		}, reinterpret_cast<LPARAM>(&engine));

		const HWINEVENTHOOK hooks[]{
			SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, WinEventProc, 0, 0, WINEVENT_OUTOFCONTEXT),
			SetWinEventHook(EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND, nullptr, WinEventProc, 0, 0, WINEVENT_OUTOFCONTEXT),
			SetWinEventHook(EVENT_SYSTEM_MOVESIZEEND, EVENT_SYSTEM_MOVESIZEEND, nullptr, WinEventProc, 0, 0, WINEVENT_OUTOFCONTEXT),
			SetWinEventHook(EVENT_OBJECT_CREATE, EVENT_OBJECT_HIDE, nullptr, WinEventProc, 0, 0, WINEVENT_OUTOFCONTEXT),
		};

		SetTimer(nullptr, kRefreshTimer, 180, nullptr);

		for (;;)
		{
			const ULONGLONG nowTick = GetTickCount64();
			if (nowTick - engine.enabledRead >= 1000)
			{
				engine.enabledRead = nowTick;
				engine.ReadMotionMode();
				if (!engine.enabled)
				{
					for (auto& j : engine.jobs) engine.ReleaseJob(*j);
					engine.jobs.clear();
					engine.cache.clear();
					engine.kept.clear();
					engine.monitorBackdrop.pixels.clear();
					engine.monitorBackdrop.texture.Reset();
					engine.DropSlots();
					animations.Resume();
				}
				else
				{
					engine.PrepareSlot();
					animations.Pause();
				}
			}

			MSG msg{};
			if (engine.jobs.empty())
			{
				if (GetMessageW(&msg, nullptr, 0, 0) <= 0) break;
				do
				{
					if (msg.message == WM_TIMER && engine.enabled && engine.jobs.empty())
					{
						const ULONGLONG tick = GetTickCount64();
						if (engine.pendingRefreshHwnd && tick >= engine.pendingRefreshAt)
						{
							const HWND target = engine.pendingRefreshHwnd;
							engine.pendingRefreshHwnd = nullptr;
							if (target == GetForegroundWindow()) engine.RefreshSnapshot(target, true);
						}
						// With the cursor on a taskbar, keep a capture of the screen taken before any click and before a
						// thumbnail opens, so a window restored from there is hidden until the glass reaches it.
						POINT cursor{};
						if (GetCursorPos(&cursor))
						{
							auto& backdrop = engine.monitorBackdrop;
							if (Engine::IsAtTaskbar(cursor, false))
							{
								const bool current = backdrop.at && backdrop.at > engine.lastSceneChangeAt
									&& tick - backdrop.at < Engine::kHeldBackdropMs;
								if ((!current || !backdrop.held) && tick - engine.jobsEndedAt >= 60) engine.CaptureMonitorBackdrop(cursor, true);
							}
							else if (backdrop.held && !Engine::IsAtTaskbar(cursor, true)) backdrop.held = false;
						}
						LASTINPUTINFO lii{ sizeof(lii) };
						static ULONGLONG lastPeriodic{};
						if (tick - lastPeriodic >= 500 && GetLastInputInfo(&lii) && lii.dwTime != engine.lastInputTime)
						{
							lastPeriodic = tick;
							engine.lastInputTime = lii.dwTime;
							const HWND fg = GetForegroundWindow();
							if (Engine::IsAppWindow(fg)) engine.RefreshSnapshot(fg);
						}
					}
					DispatchMessageW(&msg);
				} while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE));
			}
			else
			{
				while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
			}

			if (!engine.jobs.empty())
			{
				bool deviceLost{};
				const auto now = Clock::now();
				for (auto& j : engine.jobs)
					if (!j->done && !engine.StepJob(*j, now)) deviceLost = true;
				if (deviceLost)
				{
					for (auto& j : engine.jobs) if (!j->done) engine.ReleaseJob(*j);
					engine.DropSlots();
					engine.DropTextures();
					engine.deviceOk = false;
				}
				engine.jobs.erase(
					std::remove_if(engine.jobs.begin(), engine.jobs.end(), [](const auto& j) { return j->done; }),
					engine.jobs.end());
				if (engine.jobs.empty()) engine.jobsEndedAt = GetTickCount64();
				if (!engine.jobs.empty() && FAILED(DwmFlush())) Sleep(8);
			}
		}

		for (HWINEVENTHOOK h : hooks) if (h) UnhookWinEvent(h);
		engine.CancelCues(nullptr);
		animations.Resume();
		t_engine = nullptr;
	}
}
