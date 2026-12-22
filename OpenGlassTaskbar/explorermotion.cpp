// Glass animations for File Explorer windows. See explorermotion.h.
//
// Minimize: the window is captured as it is on screen, the system's minimize transition is turned off for it
// (DWMWA_TRANSITIONS_FORCEDISABLED), and a topmost overlay that already shows the same picture covers the switch. Once
// the window is iconic the overlay folds the picture into the taskbar button (GetWindowMinimizeRect). The picture is
// kept for the restore.
// Restore: WM_QUERYOPEN comes before the window moves. The window is cloaked, restores unseen, and the overlay unfolds
// the kept picture from the button onto the window's new frame. Then the window is uncloaked under the overlay's last
// frame and the overlay goes. A timer on the window's own thread uncloaks it after a second whatever happens here.
// Close: captured the same way, and the overlay draws the picture together into a seam once the window is gone.
// Open: a folder window about to show for the first time is cloaked, and a timer on its thread waits until it has
// painted (up to kOpenWaitMs). Then an overlay that shows what was behind the window covers its place, the window is
// uncloaked under it, copied from the screen with its glass (the overlay is excluded from screen copies), and the
// overlay opens that picture out of a seam.
//
// Anything unexpected (no picture, the overlay not shown in time, the window not changing state) leaves the window to
// the system's own transition.
#define NOMINMAX
#include <windows.h>
#include <dwmapi.h>
#include <d3d11.h>
#include <dxgi1_3.h>
#include <dcomp.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <vector>
#include "GlassMotion.h"
#include "explorermotion.h"
#include "motioncue.h"
#include "taskbaranchor.h"
#include "../Common/PillWave.hpp"

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "dcomp.lib")
#pragma comment(lib, "dwmapi.lib")

namespace
{
	using Microsoft::WRL::ComPtr;
	using Clock = std::chrono::steady_clock;

	constexpr wchar_t kOverlayClass[] = L"FluidGlassMotion";
	constexpr wchar_t kTransitionsOff[] = L"FluidGlassMotionOff";	// we turned the window's system transitions off
	constexpr wchar_t kCloaked[] = L"FluidGlassMotionCloaked";	// we cloaked the window for a restore
	constexpr UINT_PTR kWatchdogTimer = 0x464D4F54;	// 'FMOT'
	constexpr UINT kWatchdogMs = 1500;
	constexpr DWORD kShownWaitMs = 150;	// the caller waits this long for the overlay before it leaves the window to the system
	constexpr float kMinimizeMs = 436, kRestoreMs = 412, kCloseMs = 412;
	constexpr int kMinimizeStartMs = 300, kRestoreStartMs = 400, kCloseStartMs = 600;	// the window must change state by then
	constexpr size_t kKeptPictures = 4;
	constexpr float kOpenMs = 400;
	constexpr ULONGLONG kOpenMinMs = 48, kOpenWaitMs = 550;	// WinUI 3 File Explorer + Fluid Glass can take ~250-450 ms to initialize & paint
	constexpr UINT_PTR kOpenTimer = 0x464D4F50;	// 'FMOP'

	enum class Kind { Minimize, Restore, Close, Open };

	struct Picture
	{
		std::vector<UINT32> pixels;	// premultiplied BGRA, top down
		int width{}, height{};
		RECT frame{};	// screen, physical pixels
		float scale{ 1 };
	};

	// Shared by the caller and the animation thread. The caller waits for Shown; on a timeout it moves Pending to
	// Abandoned and the animation thread drops the job.
	struct Ticket
	{
		enum State { Pending, Shown, Abandoned };
		std::atomic<int> state{ Pending };
		HANDLE event{ CreateEventW(nullptr, TRUE, FALSE, nullptr) };
		~Ticket() { if (event) CloseHandle(event); }
	};

	struct Job
	{
		DWORD style{};
		Kind kind{};
		HWND window{};
		UINT64 id{};
		std::shared_ptr<const Picture> picture;
		std::shared_ptr<Ticket> ticket;
		POINT anchor{};
		Clock::time_point queued{}, began{};
		bool playing{}, finishing{}, done{}, cueSent{};
		int finishFrames{};
		RECT bounds{};	// the overlay, screen
		RECT frame{};	// where the window is drawn, screen
		HWND overlay{};
		ComPtr<IDXGISwapChain1> chain;
		ComPtr<ID3D11RenderTargetView> target;
		ComPtr<ID3D11ShaderResourceView> texture;
		ComPtr<IDCompositionTarget> compositionTarget;
		ComPtr<IDCompositionVisual> visual;
		// Open: what was behind the window, drawn under it while it opens.
		std::shared_ptr<const Picture> backdrop;
		ComPtr<ID3D11ShaderResourceView> backdropTexture;
		int settle{};
	};

	HMODULE g_module{};
	void (*g_log)(const wchar_t*) {};
	std::atomic<bool> g_enabled{};
	std::atomic<bool> g_ready{};
	std::once_flag g_started;
	HANDLE g_wake{};

	std::mutex g_lock;	// everything below
	std::deque<std::unique_ptr<Job>> g_queue;
	std::map<HWND, UINT64> g_latest;	// the newest job id per window; an older job for the same window is dropped
	std::map<HWND, std::pair<UINT64, std::shared_ptr<const Picture>>> g_kept;	// minimized windows' pictures, by age
	std::map<HWND, Kind> g_active;	// windows with a job running, and its kind
	struct Opening { ULONGLONG since{}; bool painted{}; bool explorerReady{}; ULONGLONG readyAt{}; };
	std::map<HWND, Opening> g_opening;	// new windows waiting to be painted, cloaked
	UINT64 g_nextId{ 1 };

	thread_local bool t_minimizing{};

	void Log(const wchar_t* format, ...)
	{
		if (!g_log) return;
		wchar_t line[256];
		va_list args;
		va_start(args, format);
		vswprintf_s(line, format, args);
		va_end(args);
		g_log(line);
	}

	void SetTransitions(HWND window, bool on)
	{
		const BOOL disabled = on ? FALSE : TRUE;
		DwmSetWindowAttribute(window, DWMWA_TRANSITIONS_FORCEDISABLED, &disabled, sizeof(disabled));
		if (on) RemovePropW(window, kTransitionsOff);
		else SetPropW(window, kTransitionsOff, reinterpret_cast<HANDLE>(1));
	}

	void Uncloak(HWND window)
	{
		if (!GetPropW(window, kCloaked)) return;
		RemovePropW(window, kCloaked);	// first: Explorer's uncloak is held only while this is set
		const BOOL cloak = FALSE;
		DwmSetWindowAttribute(window, DWMWA_CLOAK, &cloak, sizeof(cloak));
	}

	// The user's "Animation effects" and "Animate windows when minimizing and maximizing". The second is read from
	// their profile: pillhost turns the live value off for the session, so the system's own animation does not play
	// under its glass, and the live value then no longer says what the user chose. Windows treats a missing value as on.
	bool SystemAnimates()
	{
		BOOL client = TRUE;
		SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &client, 0);
		wchar_t saved[8]{};
		DWORD size = sizeof(saved);
		const bool read = RegGetValueW(HKEY_CURRENT_USER, L"Control Panel\\Desktop\\WindowMetrics", L"MinAnimate",
			RRF_RT_REG_SZ, nullptr, saved, &size) == ERROR_SUCCESS;
		const bool minAnimate = !read || wcscmp(saved, L"0") != 0;
		return client && minAnimate;
	}

	bool IsFolderWindow(HWND window)
	{
		DWORD pid{};
		if (!window || !GetWindowThreadProcessId(window, &pid) || pid != GetCurrentProcessId()) return false;
		wchar_t name[32]{};
		return GetClassNameW(window, name, ARRAYSIZE(name)) && !wcscmp(name, L"CabinetWClass");
	}

	bool IsCloakedBySomeone(HWND window)
	{
		DWORD cloaked{};
		return SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked;
	}

	// Physical pixels for the screen copy and the hit tests, whatever the calling thread was set to.
	struct PhysicalPixels
	{
		DPI_AWARENESS_CONTEXT old{ SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) };
		~PhysicalPixels() { if (old) SetThreadDpiAwarenessContext(old); }
	};

	bool FrameOf(HWND window, RECT& frame)
	{
		return SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &frame, sizeof(frame)))
			&& frame.right > frame.left && frame.bottom > frame.top;
	}

	// Nothing covers the window where we look: its middle and four points near its corners.
	bool Unoccluded(HWND window, const RECT& frame)
	{
		const LONG inset = 16;
		const LONG cx = (frame.left + frame.right) / 2, cy = (frame.top + frame.bottom) / 2;
		const POINT points[]{ { cx, cy }, { frame.left + inset, frame.top + inset }, { frame.right - inset, frame.top + inset },
			{ frame.left + inset, frame.bottom - inset }, { frame.right - inset, frame.bottom - inset } };
		for (const POINT& point : points)
		{
			const HWND hit = WindowFromPoint(point);
			if (!hit || GetAncestor(hit, GA_ROOT) != window) return false;
		}
		return true;
	}

	// Alpha 255 everywhere, then the window's rounded corners cut out with a soft edge (premultiplied).
	void Finish(Picture& picture, bool rounded)
	{
		for (UINT32& pixel : picture.pixels) pixel |= 0xFF000000u;
		if (!rounded) return;
		const int radius = std::min({ static_cast<int>(std::lround(8 * picture.scale)), picture.width / 2, picture.height / 2 });
		if (radius < 1) return;
		for (int y = 0; y < radius; ++y)
		{
			for (int x = 0; x < radius; ++x)
			{
				const float dx = radius - (x + 0.5f), dy = radius - (y + 0.5f);
				const float cover = std::clamp(radius - std::sqrt(dx * dx + dy * dy) + 0.5f, 0.f, 1.f);
				if (cover >= 1) continue;
				const int xs[]{ x, picture.width - 1 - x }, ys[]{ y, picture.height - 1 - y };
				for (int row : ys)
				{
					for (int column : xs)
					{
						UINT32& pixel = picture.pixels[static_cast<size_t>(row) * picture.width + column];
						const UINT32 a = static_cast<UINT32>(std::lround(255 * cover));
						const UINT32 b = (pixel & 0xFF) * a / 255, g = ((pixel >> 8) & 0xFF) * a / 255, r = ((pixel >> 16) & 0xFF) * a / 255;
						pixel = (a << 24) | (r << 16) | (g << 8) | b;
					}
				}
			}
		}
	}

	// The window as the user sees it, glass included, copied from the screen when nothing covers it. Otherwise the
	// window draws itself (PrintWindow), only from its own thread, so a hung window cannot hang the caller.
	std::shared_ptr<Picture> Capture(HWND window, bool ownThread)
	{
		PhysicalPixels physical;
		auto picture = std::make_shared<Picture>();
		RECT& frame = picture->frame;
		if (!FrameOf(window, frame)) return nullptr;
		const int width = frame.right - frame.left, height = frame.bottom - frame.top;
		if (width < 32 || height < 32 || width > 8192 || height > 8192) return nullptr;
		MONITORINFO monitor{ sizeof(monitor) };
		if (!GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor)) return nullptr;
		const RECT& screen = monitor.rcMonitor;
		const bool inside = frame.left >= screen.left && frame.top >= screen.top && frame.right <= screen.right && frame.bottom <= screen.bottom;
		const bool fromScreen = inside && Unoccluded(window, frame);
		if (!fromScreen && !ownThread) return nullptr;
		picture->width = width;
		picture->height = height;
		picture->scale = GetDpiForWindow(window) / 96.f;
		if (!(picture->scale > 0)) picture->scale = 1;

		RECT source = frame;
		if (!fromScreen && !GetWindowRect(window, &source)) return nullptr;
		const int sourceWidth = source.right - source.left, sourceHeight = source.bottom - source.top;
		BITMAPINFO info{};
		info.bmiHeader.biSize = sizeof(info.bmiHeader);
		info.bmiHeader.biWidth = sourceWidth;
		info.bmiHeader.biHeight = -sourceHeight;
		info.bmiHeader.biPlanes = 1;
		info.bmiHeader.biBitCount = 32;
		info.bmiHeader.biCompression = BI_RGB;
		const HDC screenDc = GetDC(nullptr);
		if (!screenDc) return nullptr;
		void* bits{};
		const HBITMAP bitmap = CreateDIBSection(screenDc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
		const HDC memory = bitmap ? CreateCompatibleDC(screenDc) : nullptr;
		bool ok{};
		if (memory)
		{
			const HGDIOBJ old = SelectObject(memory, bitmap);
			ok = fromScreen ? BitBlt(memory, 0, 0, sourceWidth, sourceHeight, screenDc, source.left, source.top, SRCCOPY | CAPTUREBLT) != FALSE
				: PrintWindow(window, memory, PW_RENDERFULLCONTENT) != FALSE;
			GdiFlush();
			SelectObject(memory, old);
			DeleteDC(memory);
		}
		ReleaseDC(nullptr, screenDc);
		if (ok && bits)
		{
			picture->pixels.resize(static_cast<size_t>(width) * height);
			const LONG offsetX = frame.left - source.left, offsetY = frame.top - source.top;
			ok = offsetX >= 0 && offsetY >= 0 && offsetX + width <= sourceWidth && offsetY + height <= sourceHeight;
			for (int y = 0; ok && y < height; ++y)
			{
				const UINT32* row = static_cast<const UINT32*>(bits) + static_cast<size_t>(y + offsetY) * sourceWidth + offsetX;
				std::copy(row, row + width, picture->pixels.begin() + static_cast<size_t>(y) * width);
			}
		}
		if (bitmap) DeleteObject(bitmap);
		if (!ok) return nullptr;
		WINDOWPLACEMENT placement{ sizeof(placement) };
		const bool maximized = GetWindowPlacement(window, &placement) && placement.showCmd == SW_SHOWMAXIMIZED;
		Finish(*picture, !maximized && !IsZoomed(window));
		return picture;
	}

	// Where the window goes when it minimizes: its exact Windows 11 taskbar button on the floating pill.
	POINT AnchorOf(HWND window, const RECT& frame)
	{
		PhysicalPixels physical;
		return TaskbarAnchor::Find(window, frame, true);
	}

	// Waits for the animation thread to show the overlay, still answering messages sent to this thread.
	bool WaitShown(const std::shared_ptr<Ticket>& ticket)
	{
		const ULONGLONG deadline = GetTickCount64() + kShownWaitMs;
		for (;;)
		{
			const ULONGLONG now = GetTickCount64();
			const DWORD left = now < deadline ? static_cast<DWORD>(deadline - now) : 0;
			const DWORD result = MsgWaitForMultipleObjects(1, &ticket->event, FALSE, left, QS_SENDMESSAGE);
			if (result == WAIT_OBJECT_0) break;
			if (result == WAIT_OBJECT_0 + 1 && left)
			{
				MSG message;
				PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
				continue;
			}
			break;
		}
		int expected = Ticket::Pending;
		if (ticket->state.compare_exchange_strong(expected, Ticket::Abandoned)) return false;
		return expected == Ticket::Shown;
	}

	UINT64 Queue(std::unique_ptr<Job> job)
	{
		job->style = GlassMotion::ChooseStyle(job->window, job->kind);
		std::lock_guard guard{ g_lock };
		job->id = g_nextId++;
		job->queued = Clock::now();
		g_latest[job->window] = job->id;
		const UINT64 id = job->id;
		g_queue.push_back(std::move(job));
		SetEvent(g_wake);
		return id;
	}

	// Any job running for the window is dropped, and the window is left to the system.
	void Supersede(HWND window)
	{
		std::lock_guard guard{ g_lock };
		if (g_active.count(window) || g_latest.count(window)) g_latest[window] = g_nextId++;
		SetEvent(g_wake);
	}

	void Keep(HWND window, std::shared_ptr<const Picture> picture)
	{
		HWND evicted{};
		{
			std::lock_guard guard{ g_lock };
			g_kept[window] = { g_nextId++, std::move(picture) };
			if (g_kept.size() > kKeptPictures)
			{
				auto oldest = g_kept.begin();
				for (auto it = g_kept.begin(); it != g_kept.end(); ++it)
					if (it->second.first < oldest->second.first) oldest = it;
				evicted = oldest->first;
				g_kept.erase(oldest);
			}
		}
		// Without its picture that window restores the system's way.
		if (evicted && IsWindow(evicted)) SetTransitions(evicted, true);
	}

	std::shared_ptr<const Picture> TakeKept(HWND window)
	{
		std::lock_guard guard{ g_lock };
		const auto it = g_kept.find(window);
		if (it == g_kept.end()) return nullptr;
		auto picture = std::move(it->second.second);
		g_kept.erase(it);
		return picture;
	}

	bool Active(HWND window, Kind* kind = nullptr)
	{
		std::lock_guard guard{ g_lock };
		const auto it = g_active.find(window);
		if (it == g_active.end()) return false;
		if (kind) *kind = it->second;
		return true;
	}

	VOID CALLBACK Watchdog(HWND window, UINT, UINT_PTR id, DWORD)
	{
		KillTimer(window, id);
		if (!GetPropW(window, kCloaked)) return;
		Uncloak(window);
		if (!IsIconic(window)) SetTransitions(window, true);
		Log(L"motion: watchdog uncloaked %p", window);
	}

	// ---- The animation thread ----

	struct Renderer
	{
		ComPtr<ID3D11Device> device;
		ComPtr<ID3D11DeviceContext> context;
		ComPtr<IDXGIFactory2> factory;
		ComPtr<IDCompositionDevice> composition;
		GlassMotion::Renderer motion;
		bool ok{};

		bool Create()
		{
			*this = {};
			const D3D_FEATURE_LEVEL levels[]{ D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
			HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
				levels, ARRAYSIZE(levels), D3D11_SDK_VERSION, &device, nullptr, &context);
			if (FAILED(hr)) { Log(L"motion: no Direct3D 11 device, 0x%08lX", static_cast<unsigned long>(hr)); return false; }
			ComPtr<IDXGIDevice> dxgi;
			ComPtr<IDXGIAdapter> adapter;
			if (FAILED(hr = device.As(&dxgi)) || FAILED(hr = dxgi->GetAdapter(&adapter)) ||
				FAILED(hr = adapter->GetParent(IID_PPV_ARGS(&factory))) ||
				FAILED(hr = DCompositionCreateDevice(dxgi.Get(), IID_PPV_ARGS(&composition))) ||
				FAILED(hr = motion.Initialize(device.Get())))
			{
				Log(L"motion: setup failed, 0x%08lX", static_cast<unsigned long>(hr));
				*this = {};
				return false;
			}
			ok = true;
			return true;
		}
	} g_renderer;

	LRESULT CALLBACK OverlayProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
	{
		switch (message)
		{
		case WM_NCHITTEST: return HTTRANSPARENT;
		case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
		}
		return DefWindowProcW(window, message, wParam, lParam);
	}

	void Release(Job& job)
	{
		job.visual.Reset();
		job.compositionTarget.Reset();
		job.target.Reset();
		job.chain.Reset();
		job.texture.Reset();
		job.backdropTexture.Reset();
		if (job.overlay) DestroyWindow(job.overlay);
		job.overlay = nullptr;
	}

	// The overlay covers what the animation draws over: the window, droplet glow / optical ring margin,
	// and for Minimize/Restore the curved dive trajectory down to its taskbar button.
	RECT BoundsOf(const Job& job)
	{
		RECT bounds = job.frame;
		const UINT dpi = IsWindow(job.window) ? GetDpiForWindow(job.window) : 96;
		const int pad = MulDiv(36, dpi ? dpi : 96, 96);
		if (job.style < OpenGlass::MotionSettings::Portal && (job.kind == Kind::Open || job.kind == Kind::Close))
		{
			InflateRect(&bounds, pad, pad);
		}
		else
		{
			const LONG sway = std::max(static_cast<LONG>(std::ceil(0.08f * (job.frame.right - job.frame.left))) + 8, static_cast<LONG>(pad));
			bounds.left = std::min(bounds.left, job.anchor.x) - sway;
			bounds.right = std::max(bounds.right, job.anchor.x) + sway;
			bounds.top = std::min(bounds.top, job.anchor.y) - pad;
			bounds.bottom = std::max(bounds.bottom, job.anchor.y) + MulDiv(12, dpi ? dpi : 96, 96);
		}
		MONITORINFO monitor{ sizeof(monitor) };
		if (GetMonitorInfoW(MonitorFromRect(&job.frame, MONITOR_DEFAULTTONEAREST), &monitor))
		{
			IntersectRect(&bounds, &bounds, &monitor.rcMonitor);
			// A window exactly the size of its monitor would count as a full screen app for the shell.
			if (EqualRect(&bounds, &monitor.rcMonitor)) bounds.top += 1;
		}
		return bounds;
	}

	bool Open(Job& job)
	{
		job.bounds = BoundsOf(job);
		const int width = job.bounds.right - job.bounds.left, height = job.bounds.bottom - job.bounds.top;
		if (width <= 0 || height <= 0) return false;
		job.overlay = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
			kOverlayClass, L"", WS_POPUP, job.bounds.left, job.bounds.top, width, height, nullptr, nullptr, g_module, nullptr);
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
		desc.Width = width;
		desc.Height = height;
		desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
		desc.SampleDesc.Count = 1;
		desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
		desc.BufferCount = 2;
		desc.Scaling = DXGI_SCALING_STRETCH;
		desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
		desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
		ComPtr<ID3D11Texture2D> buffer;
		HRESULT hr = g_renderer.factory->CreateSwapChainForComposition(g_renderer.device.Get(), &desc, nullptr, &job.chain);
		if (SUCCEEDED(hr)) hr = job.chain->GetBuffer(0, IID_PPV_ARGS(&buffer));
		if (SUCCEEDED(hr)) hr = g_renderer.device->CreateRenderTargetView(buffer.Get(), nullptr, &job.target);
		if (SUCCEEDED(hr)) hr = g_renderer.composition->CreateTargetForHwnd(job.overlay, TRUE, &job.compositionTarget);
		if (SUCCEEDED(hr)) hr = g_renderer.composition->CreateVisual(&job.visual);
		if (SUCCEEDED(hr)) hr = job.visual->SetContent(job.chain.Get());
		if (SUCCEEDED(hr)) hr = job.compositionTarget->SetRoot(job.visual.Get());

		if (!job.picture)
		{
			if (FAILED(hr)) Log(L"motion: overlay setup failed, 0x%08lX", static_cast<unsigned long>(hr));
			return SUCCEEDED(hr);
		}
		const Picture& picture = *job.picture;
		D3D11_TEXTURE2D_DESC texture{};
		texture.Width = picture.width;
		texture.Height = picture.height;
		texture.MipLevels = texture.ArraySize = 1;
		texture.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
		texture.SampleDesc.Count = 1;
		texture.Usage = D3D11_USAGE_IMMUTABLE;
		texture.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		const D3D11_SUBRESOURCE_DATA data{ picture.pixels.data(), static_cast<UINT>(picture.width * 4), 0 };
		ComPtr<ID3D11Texture2D> source;
		if (SUCCEEDED(hr)) hr = g_renderer.device->CreateTexture2D(&texture, &data, &source);
		if (SUCCEEDED(hr)) hr = g_renderer.device->CreateShaderResourceView(source.Get(), nullptr, &job.texture);
		if (FAILED(hr))
		{
			Log(L"motion: overlay setup failed, 0x%08lX", static_cast<unsigned long>(hr));
			return false;
		}
		return true;
	}

	bool MakeTexture(const Picture& picture, ComPtr<ID3D11ShaderResourceView>& view)
	{
		D3D11_TEXTURE2D_DESC texture{};
		texture.Width = picture.width;
		texture.Height = picture.height;
		texture.MipLevels = texture.ArraySize = 1;
		texture.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
		texture.SampleDesc.Count = 1;
		texture.Usage = D3D11_USAGE_IMMUTABLE;
		texture.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		const D3D11_SUBRESOURCE_DATA data{ picture.pixels.data(), static_cast<UINT>(picture.width * 4), 0 };
		ComPtr<ID3D11Texture2D> source;
		return SUCCEEDED(g_renderer.device->CreateTexture2D(&texture, &data, &source)) &&
			SUCCEEDED(g_renderer.device->CreateShaderResourceView(source.Get(), nullptr, &view));
	}

	// A plain copy of the screen over rect, opaque. Windows excluded from capture do not show in it.
	std::shared_ptr<Picture> CopyScreen(const RECT& rect, float scale)
	{
		PhysicalPixels physical;
		const int width = rect.right - rect.left, height = rect.bottom - rect.top;
		if (width < 1 || height < 1 || width > 8192 || height > 8192) return nullptr;
		auto picture = std::make_shared<Picture>();
		picture->frame = rect;
		picture->width = width;
		picture->height = height;
		picture->scale = scale;
		BITMAPINFO info{};
		info.bmiHeader.biSize = sizeof(info.bmiHeader);
		info.bmiHeader.biWidth = width;
		info.bmiHeader.biHeight = -height;
		info.bmiHeader.biPlanes = 1;
		info.bmiHeader.biBitCount = 32;
		info.bmiHeader.biCompression = BI_RGB;
		const HDC screenDc = GetDC(nullptr);
		if (!screenDc) return nullptr;
		void* bits{};
		const HBITMAP bitmap = CreateDIBSection(screenDc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
		const HDC memory = bitmap ? CreateCompatibleDC(screenDc) : nullptr;
		bool ok{};
		if (memory)
		{
			const HGDIOBJ old = SelectObject(memory, bitmap);
			ok = BitBlt(memory, 0, 0, width, height, screenDc, rect.left, rect.top, SRCCOPY | CAPTUREBLT) != FALSE;
			GdiFlush();
			SelectObject(memory, old);
			DeleteDC(memory);
		}
		ReleaseDC(nullptr, screenDc);
		if (ok && bits)
		{
			const UINT32* source = static_cast<const UINT32*>(bits);
			picture->pixels.assign(source, source + static_cast<size_t>(width) * height);
			for (UINT32& pixel : picture->pixels) pixel |= 0xFF000000u;
		}
		if (bitmap) DeleteObject(bitmap);
		return ok ? picture : nullptr;
	}

	// The window copied over the backdrop shows hardly anything of its own: the overlay was not left out of the copy.
	bool LooksLikeBackdrop(const Picture& window, const Picture& backdrop)
	{
		const LONG dx = window.frame.left - backdrop.frame.left, dy = window.frame.top - backdrop.frame.top;
		int samples{}, different{};
		for (int y = 4; y < window.height; y += 12)
		{
			for (int x = 4; x < window.width; x += 12)
			{
				const LONG bx = x + dx, by = y + dy;
				if (bx < 0 || by < 0 || bx >= backdrop.width || by >= backdrop.height) continue;
				const UINT32 a = window.pixels[static_cast<size_t>(y) * window.width + x];
				const UINT32 b = backdrop.pixels[static_cast<size_t>(by) * backdrop.width + bx];
				int delta{};
				for (int c = 0; c < 24; c += 8) delta += std::abs(static_cast<int>((a >> c) & 0xFF) - static_cast<int>((b >> c) & 0xFF));
				++samples;
				if (delta > 24) ++different;
			}
		}
		return samples && different * 50 < samples;	// under 2% changed
	}

	// An opening frame: live backdrop + active motion style (phase 0: backdrop only, 1: full crisp window).
	bool DrawOpen(Job& job, float phase)
	{
		const float clear[4]{};
		g_renderer.context->ClearRenderTargetView(job.target.Get(), clear);
		const int width = job.bounds.right - job.bounds.left, height = job.bounds.bottom - job.bounds.top;
		const GlassMotion::Rect all{ static_cast<float>(job.backdrop->frame.left - job.bounds.left), static_cast<float>(job.backdrop->frame.top - job.bounds.top),
			static_cast<float>(job.backdrop->width), static_cast<float>(job.backdrop->height) };
		g_renderer.motion.Draw(g_renderer.context.Get(), job.target.Get(), width, height, job.backdropTexture.Get(), all, {}, GlassMotion::Layer::Flat, 0, job.backdrop->scale);
		if (job.texture && phase > 0.f)
		{
			const GlassMotion::Rect rect{ static_cast<float>(job.frame.left - job.bounds.left), static_cast<float>(job.frame.top - job.bounds.top),
				static_cast<float>(job.frame.right - job.frame.left), static_cast<float>(job.frame.bottom - job.frame.top) };
			g_renderer.motion.Draw(g_renderer.context.Get(), job.target.Get(), width, height, job.texture.Get(), rect,
				{ static_cast<float>(job.anchor.x - job.bounds.left), static_cast<float>(job.anchor.y - job.bounds.top) },
				GlassMotion::OpenLayer(job.style), phase, job.picture->scale, job.backdropTexture.Get());
		}
		const HRESULT hr = job.chain->Present(0, 0);
		return hr != DXGI_ERROR_DEVICE_REMOVED && hr != DXGI_ERROR_DEVICE_RESET;
	}

	// The new window has painted: cover its place with what is behind it, then uncloak it under that cover.
	bool PrepareOpen(Job& job)
	{
		RECT frame{};
		if (!FrameOf(job.window, frame)) return false;
		job.frame = frame;
		if (job.style >= OpenGlass::MotionSettings::Portal) job.anchor = TaskbarAnchor::Cinematic(job.window, frame);
		job.bounds = BoundsOf(job);
		const UINT dpi = GetDpiForWindow(job.window);
		const float scale = dpi ? dpi / 96.f : 1.f;
		job.backdrop = CopyScreen(job.bounds, scale);
		if (!job.backdrop || !Open(job) || !MakeTexture(*job.backdrop, job.backdropTexture)) return false;
		if (!SetWindowDisplayAffinity(job.overlay, WDA_EXCLUDEFROMCAPTURE)) { Log(L"motion: overlay not excluded from capture"); return false; }
		if (!DrawOpen(job, 0)) return false;
		g_renderer.composition->Commit();
		SetWindowPos(job.overlay, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
		DwmFlush();
		Uncloak(job.window);
		return true;
	}

	// Draws the job's frame. False when the device is gone.
	bool Draw(Job& job, GlassMotion::Layer layer, float phase)
	{
		const float clear[4]{};
		g_renderer.context->ClearRenderTargetView(job.target.Get(), clear);
		const GlassMotion::Rect rect{ static_cast<float>(job.frame.left - job.bounds.left), static_cast<float>(job.frame.top - job.bounds.top),
			static_cast<float>(job.frame.right - job.frame.left), static_cast<float>(job.frame.bottom - job.frame.top) };
		const GlassMotion::Point anchor{ static_cast<float>(job.anchor.x - job.bounds.left), static_cast<float>(job.anchor.y - job.bounds.top) };
		g_renderer.motion.Draw(g_renderer.context.Get(), job.target.Get(), job.bounds.right - job.bounds.left, job.bounds.bottom - job.bounds.top,
			job.texture.Get(), rect, anchor, layer, phase, job.picture->scale);
		const HRESULT hr = job.chain->Present(0, 0);
		return hr != DXGI_ERROR_DEVICE_REMOVED && hr != DXGI_ERROR_DEVICE_RESET;
	}

	// First frame of a job that covers a visible window: shown before the caller lets the window change.
	bool Show(Job& job)
	{
		if (!Open(job)) return false;
		if (!Draw(job, GlassMotion::Layer::Flat, 0)) return false;
		g_renderer.composition->Commit();
		SetWindowPos(job.overlay, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
		DwmFlush();
		return true;
	}

	// Ends a job: what the window needs back from us, then the overlay.
	void End(Job& job, bool completed)
	{
		switch (job.kind)
		{
		case Kind::Minimize:
			if (!completed)
			{
				{
					std::lock_guard guard{ g_lock };
					g_kept.erase(job.window);
				}
				if (IsWindow(job.window) && !IsIconic(job.window)) SetTransitions(job.window, true);
			}
			break;
		case Kind::Restore:
			if (IsWindow(job.window))
			{
				Uncloak(job.window);
				SetTransitions(job.window, true);
			}
			break;
		case Kind::Close:
			if (!completed && IsWindow(job.window) && IsWindowVisible(job.window)) SetTransitions(job.window, true);
			break;
		case Kind::Open:
			if (IsWindow(job.window))
			{
				Uncloak(job.window);
				SetTransitions(job.window, true);
			}
			break;
		}
		Release(job);
		job.done = true;
	}

	// One frame of a running job. False when the device is gone.
	bool Step(Job& job, Clock::time_point now)
	{
		const float waited = std::chrono::duration<float, std::milli>(now - job.queued).count();
		const float elapsed = job.playing ? std::chrono::duration<float, std::milli>(now - job.began).count() : 0.f;
		switch (job.kind)
		{
		case Kind::Minimize:
			if (!job.playing)
			{
				if (IsIconic(job.window)) { job.playing = true; job.began = now; }
				else if (!IsWindow(job.window) || waited > kMinimizeStartMs) { End(job, false); return true; }
				return Draw(job, GlassMotion::Layer::Flat, 0);
			}
			// Splash the taskbar pill right as the liquid glass droplet plunges toward the Explorer icon.
			if (!job.cueSent && elapsed >= kMinimizeMs * 0.50f)
			{
				job.cueSent = true;
				MotionCue::Send(MotionCue::Fold, job.anchor.x);
			}
			if (elapsed >= kMinimizeMs)
			{
				if (!job.cueSent) { job.cueSent = true; MotionCue::Send(MotionCue::Fold, job.anchor.x); }
				End(job, true);
				return true;
			}
			return Draw(job, GlassMotion::FoldLayer(job.style), elapsed / kMinimizeMs);
		case Kind::Close:
			if (!job.playing)
			{
				if (!IsWindow(job.window) || !IsWindowVisible(job.window) || IsCloakedBySomeone(job.window)) { job.playing = true; job.began = now; }
				else if (waited > kCloseStartMs) { End(job, false); return true; }
				return Draw(job, GlassMotion::Layer::Flat, 0);
			}
			// Sync outward twin crests on the taskbar pill as the chromatic prism sweep crosses the window.
			if (!job.cueSent && elapsed >= kCloseMs * 0.40f)
			{
				job.cueSent = true;
				MotionCue::Send(MotionCue::Seam, job.anchor.x);
			}
			if (elapsed >= kCloseMs)
			{
				if (!job.cueSent) { job.cueSent = true; MotionCue::Send(MotionCue::Seam, job.anchor.x); }
				End(job, true);
				return true;
			}
			return Draw(job, GlassMotion::CloseLayer(job.style), elapsed / kCloseMs);
		case Kind::Open:
			if (job.finishing) { End(job, true); return true; }
			if (!job.overlay)
			{
				if (!IsWindow(job.window) || IsIconic(job.window)) { End(job, false); return true; }
				bool ready{};
				{
					std::lock_guard guard{ g_lock };
					const auto it = g_opening.find(job.window);
					if (it != g_opening.end())
					{
						const ULONGLONG nowTick = GetTickCount64();
						// Either WinUI 3 signaled ready-to-show (and had 40 ms to paint) or OpenTick saw all children painted.
						ready = it->second.painted
							|| (it->second.explorerReady && nowTick - it->second.readyAt >= 40);
					}
				}
				if (ready || waited >= 360.f)
				{
					if (!PrepareOpen(job)) { Log(L"motion: open setup failed, %p left to the system", job.window); End(job, false); }
					return true;
				}
				if (waited > kOpenWaitMs) { Log(L"motion: open not painted in %d ms, %p left to the system", static_cast<int>(kOpenWaitMs), job.window); End(job, false); }
				return true;
			}
			if (!job.playing)
			{
				// Uncloaked under the cover: copied once DWM has drawn it with its glass (retry up to ~260 ms for WinUI 3).
				if (++job.settle < 3) return true;
				auto picture = CopyScreen(job.frame, job.backdrop->scale);
				if (!picture || LooksLikeBackdrop(*picture, *job.backdrop))
				{
					if (job.settle < 20) return true;
					Log(L"motion: open copy failed, %p shown as it is", job.window);
					End(job, false);
					return true;
				}
				Finish(*picture, !IsZoomed(job.window));
				job.picture = picture;
				if (!MakeTexture(*picture, job.texture)) { End(job, false); return true; }
				// Copied: from here screen recordings may show the opening too.
				SetWindowDisplayAffinity(job.overlay, WDA_NONE);
				job.playing = true;
				job.began = now;
				job.anchor = job.style >= OpenGlass::MotionSettings::Portal ? TaskbarAnchor::Cinematic(job.window, job.frame) : AnchorOf(job.window, job.frame);
				MotionCue::Send(MotionCue::Seam, job.anchor.x);
				Log(L"motion: open %p after %d ms", job.window, static_cast<int>(waited));
				return DrawOpen(job, 0.02f);
			}
			if (elapsed >= kOpenMs)
			{
				// The last frame is the window itself: the overlay goes a composition later.
				job.finishing = true;
				return DrawOpen(job, 1.f);
			}
			return DrawOpen(job, elapsed / kOpenMs);
		case Kind::Restore:
			if (job.finishing)
			{
				// The window was uncloaked under the last frame one composition ago: the overlay can go.
				End(job, true);
				return true;
			}
			if (!job.playing)
			{
				if (!IsWindow(job.window)) { End(job, false); return true; }
				RECT frame{};
				if (!IsIconic(job.window) && IsWindowVisible(job.window) && FrameOf(job.window, frame))
				{
					const Picture& picture = *job.picture;
					const long width = frame.right - frame.left, height = frame.bottom - frame.top;
					// A window that comes back at another size than it left gets the system's restore instead.
					if (std::abs(width - picture.width) > 4 || std::abs(height - picture.height) > 4)
					{
						// Right after WM_QUERYOPEN the window is no longer iconic but still holds its minimized stub (146x28 at
						// 100%, parked off screen) for a few milliseconds. That is not a new size: wait for the real one.
						const bool stub = frame.left <= -30000 || frame.top <= -30000 || (width < picture.width / 2 && height < picture.height / 2);
						if (stub && waited <= kRestoreStartMs) return true;
						// Just after the restore DWM can report the frame with its bottom border (7 px at 100%). Such a size gets a
						// few frames to settle, then plays as it is.
						const long slack = std::max(4L, std::lround(12 * picture.scale));
						const bool nearly = !stub && std::abs(width - picture.width) <= slack && std::abs(height - picture.height) <= slack;
						if (nearly && ++job.settle < 4 && waited <= kRestoreStartMs) return true;
						if (!nearly)
						{
							Log(L"motion: restore size changed, %ldx%ld at %ld,%ld was %dx%d", width, height, frame.left, frame.top, picture.width, picture.height);
							End(job, false);
							return true;
						}
						Log(L"motion: restore plays at %ldx%ld, picture %dx%d", width, height, picture.width, picture.height);
					}
					job.frame = frame;
					if (job.style >= OpenGlass::MotionSettings::Portal) job.anchor = TaskbarAnchor::Cinematic(job.window, frame);
					if (!Open(job)) { End(job, false); return true; }
					job.playing = true;
					job.began = now;
					MotionCue::Send(MotionCue::Seam, job.anchor.x);
					if (!Draw(job, GlassMotion::FoldLayer(job.style), 1)) return false;
					g_renderer.composition->Commit();
					SetWindowPos(job.overlay, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
					return true;
				}
				if (waited > kRestoreStartMs) { End(job, false); return true; }
				return true;
			}
			if (elapsed >= kRestoreMs)
			{
				if (!Draw(job, GlassMotion::Layer::Flat, 0)) return false;
				Uncloak(job.window);
				job.finishing = true;
				return true;
			}
			return Draw(job, GlassMotion::FoldLayer(job.style), 1 - elapsed / kRestoreMs);
		}
		return true;
	}

	DWORD WINAPI Animate(void*)
	{
		SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
		SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
		WNDCLASSEXW overlayClass{ sizeof(overlayClass) };
		overlayClass.lpfnWndProc = OverlayProc;
		overlayClass.hInstance = g_module;
		overlayClass.lpszClassName = kOverlayClass;
		overlayClass.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));	// IDC_ARROW
		RegisterClassExW(&overlayClass);
		std::vector<std::unique_ptr<Job>> jobs;
		for (;;)
		{
			if (g_enabled && !g_renderer.ok)
			{
				g_ready = g_renderer.Create();
				if (g_ready) Log(L"motion: ready");
			}
			if (jobs.empty()) MsgWaitForMultipleObjects(1, &g_wake, FALSE, INFINITE, QS_ALLINPUT);
			MSG message;
			while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);

			// New jobs. One that covers a visible window shows its overlay before the caller goes on.
			std::vector<std::unique_ptr<Job>> fresh;
			{
				std::lock_guard guard{ g_lock };
				while (!g_queue.empty()) { fresh.push_back(std::move(g_queue.front())); g_queue.pop_front(); }
			}
			for (auto& job : fresh)
			{
				if (!g_renderer.ok)
				{
					if (job->ticket) SetEvent(job->ticket->event);
					End(*job, false);
					continue;
				}
				if (job->kind != Kind::Open)
				{
					const RECT& refFrame = !IsRectEmpty(&job->frame) ? job->frame : (job->picture ? job->picture->frame : RECT{});
					if (!IsRectEmpty(&refFrame)) job->anchor = job->style >= OpenGlass::MotionSettings::Portal ?
						TaskbarAnchor::Cinematic(job->window, refFrame) : AnchorOf(job->window, refFrame);
				}
				if (job->kind != Kind::Restore && job->kind != Kind::Open)
				{
					const bool shown = Show(*job);
					int expected = Ticket::Pending;
					const bool taken = shown && job->ticket->state.compare_exchange_strong(expected, Ticket::Shown);
					SetEvent(job->ticket->event);
					if (!taken)
					{
						// Too late or failed: the window was left to the system. Only drop the overlay.
						Release(*job);
						continue;
					}
				}
				{
					std::lock_guard guard{ g_lock };
					g_active[job->window] = job->kind;
				}
				jobs.push_back(std::move(job));
			}

			// Jobs a newer one for the same window replaced.
			{
				std::lock_guard guard{ g_lock };
				for (auto& job : jobs)
				{
					const auto it = g_latest.find(job->window);
					if (it != g_latest.end() && it->second != job->id) job->done = true;
				}
			}
			for (auto& job : jobs)
				if (job->done && job->overlay)
				{
					if ((job->kind == Kind::Restore || job->kind == Kind::Open) && IsWindow(job->window)) Uncloak(job->window);
					Release(*job);
				}

			bool deviceLost{};
			const auto now = Clock::now();
			for (auto& job : jobs)
				if (!job->done && !Step(*job, now)) deviceLost = true;
			if (deviceLost)
			{
				Log(L"motion: device lost");
				for (auto& job : jobs) if (!job->done) End(*job, false);
				g_renderer = {};
				g_ready = false;
			}

			{
				std::lock_guard guard{ g_lock };
				for (auto& job : jobs)
				{
					if (!job->done) continue;
					const auto active = g_active.find(job->window);
					if (active != g_active.end() && active->second == job->kind) g_active.erase(active);
					const auto latest = g_latest.find(job->window);
					if (latest != g_latest.end() && latest->second == job->id) g_latest.erase(latest);
					if (job->kind == Kind::Open) g_opening.erase(job->window);
				}
			}
			jobs.erase(std::remove_if(jobs.begin(), jobs.end(), [](const auto& job) { return job->done; }), jobs.end());
			if (!jobs.empty() && FAILED(DwmFlush())) Sleep(8);
		}
	}

	bool Ready(HWND window)
	{
		return g_enabled && g_ready && IsFolderWindow(window) && SystemAnimates();
	}

	BOOL CALLBACK FindUnpainted(HWND child, LPARAM found)
	{
		if (!IsWindowVisible(child) || !GetUpdateRect(child, nullptr, FALSE)) return TRUE;
		*reinterpret_cast<bool*>(found) = true;
		return FALSE;
	}

	// On the new window's thread. WM_TIMER only comes once no paint is pending, so the first tick after kOpenMinMs
	// with nothing left to paint marks the window painted.
	VOID CALLBACK OpenTick(HWND window, UINT, UINT_PTR id, DWORD)
	{
		ULONGLONG since{};
		bool waiting{};
		{
			std::lock_guard guard{ g_lock };
			const auto it = g_opening.find(window);
			waiting = it != g_opening.end() && !it->second.painted;
			if (waiting) since = it->second.since;
		}
		const ULONGLONG waited = GetTickCount64() - since;
		if (!waiting || waited > kOpenWaitMs) { KillTimer(window, id); return; }
		if (waited < kOpenMinMs) return;
		bool unpainted = GetUpdateRect(window, nullptr, FALSE) != FALSE;
		if (!unpainted) EnumChildWindows(window, FindUnpainted, reinterpret_cast<LPARAM>(&unpainted));
		if (unpainted) return;
		KillTimer(window, id);
		{
			std::lock_guard guard{ g_lock };
			const auto it = g_opening.find(window);
			if (it != g_opening.end()) it->second.painted = true;
		}
		SetEvent(g_wake);
	}
}

namespace ExplorerMotion
{
	void Start(HMODULE module, void (*log)(const wchar_t*))
	{
		std::call_once(g_started, [&]
		{
			g_module = module;
			g_log = log;
			g_wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
			if (const HANDLE thread = g_wake ? CreateThread(nullptr, 0, Animate, nullptr, 0, nullptr) : nullptr) CloseHandle(thread);
		});
	}

	void SetEnabled(bool enabled)
	{
		if (g_enabled.exchange(enabled) != enabled && g_wake) SetEvent(g_wake);
	}

	void BeforeMinimize(HWND window)
	{
		if (t_minimizing || !Ready(window) || !IsWindowVisible(window) || IsIconic(window)) return;
		Kind kind{};
		if (Active(window, &kind))
		{
			if (kind == Kind::Minimize) return;	// the same minimize seen twice, from the subclass and from ShowWindow
			// A restore still playing: give the window back at once and let the system minimize it.
			Supersede(window);
			Uncloak(window);
			SetTransitions(window, true);
			return;
		}
		if (IsCloakedBySomeone(window)) return;
		const bool ownThread = GetWindowThreadProcessId(window, nullptr) == GetCurrentThreadId();
		auto picture = Capture(window, ownThread);
		if (!picture) return;
		auto job = std::make_unique<Job>();
		job->kind = Kind::Minimize;
		job->window = window;
		job->frame = picture->frame;
		job->picture = picture;
		job->ticket = std::make_shared<Ticket>();
		const auto ticket = job->ticket;
		if (!ticket->event) return;
		Queue(std::move(job));
		if (!WaitShown(ticket))
		{
			Log(L"motion: minimize overlay late, %p left to the system", window);
			return;
		}
		Keep(window, picture);
		SetTransitions(window, false);
	}

	void BeforeRestore(HWND window)
	{
		if (!GetPropW(window, kTransitionsOff)) return;
		auto picture = TakeKept(window);
		if (!picture || !Ready(window))
		{
			SetTransitions(window, true);
			return;
		}
		Supersede(window);	// a fold still playing for this window
		auto job = std::make_unique<Job>();
		job->kind = Kind::Restore;
		job->window = window;
		job->picture = std::move(picture);
		SetPropW(window, kCloaked, reinterpret_cast<HANDLE>(1));
		const BOOL cloak = TRUE;
		if (FAILED(DwmSetWindowAttribute(window, DWMWA_CLOAK, &cloak, sizeof(cloak))))
		{
			RemovePropW(window, kCloaked);
			SetTransitions(window, true);
			return;
		}
		SetTimer(window, kWatchdogTimer, kWatchdogMs, Watchdog);
		Queue(std::move(job));
	}

	void BeforeClose(HWND window)
	{
		if (!Ready(window) || !IsWindowVisible(window) || IsIconic(window) || IsCloakedBySomeone(window) || Active(window)) return;
		auto picture = Capture(window, GetWindowThreadProcessId(window, nullptr) == GetCurrentThreadId());
		if (!picture) return;
		auto job = std::make_unique<Job>();
		job->kind = Kind::Close;
		job->window = window;
		job->frame = picture->frame;
		job->picture = std::move(picture);
		job->ticket = std::make_shared<Ticket>();
		const auto ticket = job->ticket;
		if (!ticket->event) return;
		Queue(std::move(job));
		if (!WaitShown(ticket))
		{
			Log(L"motion: close overlay late, %p left to the system", window);
			return;
		}
		SetTransitions(window, false);
	}

	void BeforeOpen(HWND window)
	{
		if (!Ready(window) || IsWindowVisible(window) || IsIconic(window) || Active(window)) return;
		{
			std::lock_guard guard{ g_lock };
			if (g_opening.count(window)) return;
		}
		SetPropW(window, kCloaked, reinterpret_cast<HANDLE>(1));
		const BOOL cloak = TRUE;
		if (FAILED(DwmSetWindowAttribute(window, DWMWA_CLOAK, &cloak, sizeof(cloak)))) { RemovePropW(window, kCloaked); return; }
		SetTransitions(window, false);
		SetTimer(window, kWatchdogTimer, kWatchdogMs, Watchdog);
		{
			std::lock_guard guard{ g_lock };
			g_opening[window] = { GetTickCount64(), false, false, 0 };
		}
		// Without the tick nothing marks it painted, and the wait limit gives it back.
		SetTimer(window, kOpenTimer, 16, OpenTick);
		auto job = std::make_unique<Job>();
		job->kind = Kind::Open;
		job->window = window;
		Queue(std::move(job));
	}

	void AfterResize(HWND window)
	{
		if (GetPropW(window, kTransitionsOff) && !GetPropW(window, kCloaked) && !IsIconic(window) && !Active(window))
		{
			{
				std::lock_guard guard{ g_lock };
				g_kept.erase(window);
			}
			SetTransitions(window, true);
		}
	}

	void Forget(HWND window)
	{
		KillTimer(window, kWatchdogTimer);
		KillTimer(window, kOpenTimer);
		RemovePropW(window, kTransitionsOff);
		RemovePropW(window, kCloaked);
		std::lock_guard guard{ g_lock };
		g_kept.erase(window);
		if (!g_active.count(window)) g_latest.erase(window);
	}

	bool HoldsCloak(HWND window)
	{
		return GetPropW(window, kCloaked) != nullptr;
	}

	void OnReadyToShow(HWND window)
	{
		bool wake{};
		{
			std::lock_guard guard{ g_lock };
			const auto it = g_opening.find(window);
			if (it != g_opening.end() && !it->second.explorerReady)
			{
				it->second.explorerReady = true;
				it->second.readyAt = GetTickCount64();
				wake = true;
			}
		}
		if (wake && g_wake) SetEvent(g_wake);
	}

	bool IsMinimizeCommand(int command)
	{
		return command == SW_MINIMIZE || command == SW_SHOWMINIMIZED || command == SW_SHOWMINNOACTIVE || command == SW_FORCEMINIMIZE;
	}

	void MinimizingInSubclass(bool on) { t_minimizing = on; }
}
