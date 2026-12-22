#include "pch.h"
#include "WindowMotionHandler.hpp"
#include "GlassEngine.hpp"
#include "HookHelper.hpp"
#include "uDwmProjection.hpp"
#include "Shared.hpp"
#include "CustomThemeAtlasLoader.hpp"
#include "GlassKernel.hpp"
#include "WindowButton.hpp"
#include "MotionSettings.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>

using namespace OpenGlass;

namespace OpenGlass::WindowMotionHandler
{
	HRESULT MyCTopLevelWindow3D_EnsureRenderData(uDWM::CTopLevelWindow3D* This);

	Projection::Detour<uDWM::Symbol_CTopLevelWindow3D_EnsureRenderData, &MyCTopLevelWindow3D_EnsureRenderData> g_CTopLevelWindow3D_EnsureRenderData_Org{};

	// The CTopLevelWindow3D::WindowAnimationType values that get a droplet.
	constexpr int c_openAnimation{ 1 };		// ShowWindow, an animated show
	constexpr int c_minimizeAnimation{ 3 };	// OnWindowStyleUpdated
	constexpr int c_restoreAnimation{ 5 };	// ValidateVisual, after OnWindowStyleUpdated
	constexpr int c_closeAnimation{ 6 };	// BeginDestroySprite
	// EnsureRenderData builds [PushTransform matrix, PushTransform scale, DrawBitmap, Pop, Pop], or without the scale
	// [PushTransform matrix, DrawBitmap, Pop]. Any other list is left alone.
	constexpr UINT c_listWithScale{ 5 };
	constexpr UINT c_listWithoutScale{ 3 };
	constexpr unsigned c_anchorIndexMask{ 63 };	// the marker's slot field has 8 bits: index << 2 | role
	constexpr UINT c_logLinesPerSecond{ 300 };
	// DWM sometimes builds the list twice as a window opens, on two threads, a frame apart. The second anchor keeps
	// the first one's start, so the droplet does not start over.
	constexpr double c_restartSeconds{ 0.250 };
	// Where Windows parks a minimized window, its left and top.
	constexpr LONG c_iconicPosition{ -32000 };
	// A close or a minimize keeps drawing its last frame, the backdrop alone, until DWM ends its own animation. This
	// long after the droplet's end it stops anyway.
	constexpr double c_holdSeconds{ 1.0 };
	// How far the droplet reaches past the window, in logical pixels, times the monitor's scale. Seam: its ring grows
	// to 116 (plus its width) around a centre that drifts 26 right and 15 up. Fold: the orb, radius up to 60 and
	// stretched up to 1.32 times, around the taskbar button, and a little past a small window.
	constexpr float c_seamReach{ 150.f };
	constexpr float c_foldButtonReach{ 100.f };
	constexpr float c_foldWindowReach{ 40.f };
	// Half a taskbar button, logical pixels, for a button known only by its centre (WindowButton.hpp).
	constexpr float c_buttonHalfWidth{ 22.f };
	// A Fold whose button pillhost publishes keeps reading it until this far into the droplet. The Fold turns toward the
	// taskbar at 0.36, and a restore that learns it late moves only in its first frames.
	constexpr float c_buttonSeekUntil{ 0.3f };

	// Two uDWM threads run EnsureRenderData, and the renderer reads the anchors on its own thread.
	std::atomic<unsigned> g_nextIndex{};

	// What the renderer needs to know about an anchor. Written when the anchor is made, before DWM sends the list with
	// its markers to the compositor. After that only the render thread writes: the start and the surface.
	struct AnchorRecord
	{
		std::atomic<ULONG_PTR> window{};	// the CTopLevelWindow3D, only compared, never followed
		std::atomic<DWORD> openMs{ Shared::c_windowDropletDefaultMs };
		std::atomic<DWORD> style{};
		std::atomic<LONGLONG> createdAt{};	// QueryPerformanceCounter when the markers were made, 0 for none
		std::atomic<LONGLONG> startedAt{};	// QueryPerformanceCounter at the first frame drawn, 0 before it
		std::atomic<LONGLONG> lastMarkerAt{};	// QueryPerformanceCounter of the last frame a CTopLevelWindow3D marker ran
		std::atomic<int> kind{};
		// A restore starts while the window is still minimized, so DWM first builds the list on the picture of the
		// minimized window, parked off screen, and builds it again on the window's own picture once the window has its
		// size back, 20 to 100 ms later. A droplet on the first one is never seen: it is not drawn and its clock does not
		// start, or the restore would lose its beginning, or all of it if the window took longer than the droplet.
		std::atomic<bool> iconic{};
		// Fractions of the rectangle of the markers before and after the window: the window without its shadow (left,
		// top, right, bottom) and the middle of the taskbar button (x, y).
		std::array<std::atomic<float>, 4> window01{};
		std::array<std::atomic<float>, 2> anchor01{};
		// The window without its shadow as fractions of its picture, to place it in the surface marker's bounds.
		std::array<std::atomic<float>, 4> inPicture01{};
		// The surface marker's last bounds, render target pixels.
		std::array<std::atomic<float>, 4> surface{};
		std::atomic<bool> haveSurface{};
		// A Fold whose minimize rectangle from Windows was too narrow to be a button: the window and pillhost's host window,
		// where pillhost publishes the real button (WindowButton.hpp), 0 when not needed. With the markers' left edge and
		// width, desktop pixels, so the renderer can move anchor01 to it.
		std::atomic<ULONG_PTR> seekWindow{};
		std::atomic<ULONG_PTR> seekHost{};
		std::atomic<float> areaLeft{};
		std::atomic<float> areaWidth{};
		// The picture's size and the window without its shadow inside it, in the picture's pixels, to know the window's
		// glass in the cached picture (ClaimPictureGlass).
		std::atomic<LONG> pictureWidth{};
		std::atomic<LONG> pictureHeight{};
		std::array<std::atomic<LONG>, 4> bodyInPicture{};
		// The window's HWND, or the CTopLevelWindow3D when it has none, for the glass a restore inherits (g_pictureGlass).
		std::atomic<ULONG_PTR> glassKey{};
		// The glass left out of the cached picture: its brush alpha and its place as fractions of the picture, drawn under
		// the picture (GetGlassUnder).
		std::atomic<float> glassAlpha{};
		std::array<std::atomic<float>, 4> glassInPicture01{};
		std::atomic<bool> haveGlass{};
		std::atomic<bool> glassLogged{};
	};
	std::array<AnchorRecord, c_anchorIndexMask + 1> g_anchors{};

	// The last glass left out of each window's cached picture, with the droplet it was left out for. A restore may draw
	// the picture the minimize cached, without rendering it again: that picture has no glass either.
	struct PictureGlass
	{
		std::atomic<ULONG_PTR> window{};	// AnchorRecord::glassKey, written last
		std::atomic<float> glassAlpha{};
		std::array<std::atomic<float>, 4> glassInPicture01{};
		std::atomic<int> kind{};
	};
	std::array<PictureGlass, 16> g_pictureGlass{};
	std::atomic<unsigned> g_pictureGlassNext{};
	std::atomic<LONGLONG> g_pictureGlassMissLoggedAt{};
	// A glass this many pixels off the window's size is still the window's.
	constexpr float c_glassSizeSlack{ 3.f };
	// Or up to this many pixels smaller: Windows 11 sizes a window with resize borders it does not draw, on the left, the
	// right and the bottom, and the window's glass may leave them out.
	constexpr float c_glassInsetLimit{ 32.f };
	// An anchor claims glass this long after it was made, past the droplet's own length, as DWM keeps animating.
	constexpr double c_glassClaimSeconds{ 1.0 };

	LONGLONG QpcFrequency() noexcept
	{
		static const LONGLONG frequency = []
		{
			LARGE_INTEGER value{};
			QueryPerformanceFrequency(&value);
			return value.QuadPart > 0 ? value.QuadPart : 1;
		}();
		return frequency;
	}

	LONGLONG QpcNow() noexcept
	{
		LARGE_INTEGER value{};
		QueryPerformanceCounter(&value);
		return value.QuadPart;
	}

	std::atomic<ULONGLONG> g_logWindowStart{};
	std::atomic<UINT> g_logWindowCount{};
	std::atomic<UINT> g_logSuppressed{};

	HRESULT CreateMarker(unsigned slot, const RECT& rect, winrt::com_ptr<uDWM::CDrawGeometryInstruction>& instruction)
	{
		winrt::com_ptr<uDWM::CSolidColorLegacyMilBrushProxy> brush{ nullptr };
		RETURN_IF_FAILED(uDWM::CDesktopManager::GetInstance()->GetCompositor()->CreateSolidColorLegacyMilBrushProxy(brush.put()));
		const D2D1_COLOR_F color{ 0.f, 0.f, 0.f, GlassKernel::MotionMarkerToFloat(slot) };
		RETURN_IF_FAILED(brush->Update(1.0, color));

		wil::unique_hrgn region{ CreateRectRgnIndirect(&rect) };
		RETURN_LAST_ERROR_IF_NULL(region);
		winrt::com_ptr<uDWM::CRgnGeometryProxy> geometry{ nullptr };
		RETURN_IF_FAILED(uDWM::ResourceHelper::CreateGeometryFromHRGN(region.get(), geometry.put()));

		RETURN_IF_FAILED(uDWM::CDrawGeometryInstruction::Create(brush.get(), geometry.get(), instruction.put()));
		return S_OK;
	}

	// The open's two markers were appended after the list EnsureRenderData built. Move the first one just before the
	// window picture and the second one just after it, so both stay inside the transforms. Only pointers move: every
	// entry keeps the reference AddInstruction took, and nothing has been sent to the compositor yet.
	void PlaceInnerMarkers(std::span<uDWM::CRenderDataInstruction*> list, UINT bitmap, UINT built) noexcept
	{
		std::rotate(list.begin() + bitmap, list.begin() + built, list.begin() + built + 1);
		std::rotate(list.begin() + bitmap + 2, list.begin() + built + 1, list.begin() + built + 2);
	}

	// The other droplets appended [before, glass, surface, after]. The marker before goes to the top of the list and the
	// one after stays at its end, both outside the transforms. Inside them the glass marker goes right before the picture
	// and the surface marker right after it.
	void PlaceOuterMarkers(std::span<uDWM::CRenderDataInstruction*> list, UINT bitmap, UINT built) noexcept
	{
		// [before, list, glass, surface, after], the picture now at bitmap + 1
		std::rotate(list.begin(), list.begin() + built, list.begin() + built + 1);
		// [before, ..., glass, picture, ..., surface, after]
		std::rotate(list.begin() + bitmap + 1, list.begin() + built + 1, list.begin() + built + 2);
		// [before, ..., glass, picture, surface, ..., after]
		std::rotate(list.begin() + bitmap + 3, list.begin() + built + 2, list.begin() + built + 3);
	}

	RECT UnionOf(const RECT& a, const RECT& b) noexcept
	{
		return { (std::min)(a.left, b.left), (std::min)(a.top, b.top), (std::max)(a.right, b.right), (std::max)(a.bottom, b.bottom) };
	}

	RECT Around(float x, float y, float reach) noexcept
	{
		return { std::lround(x - reach), std::lround(y - reach), std::lround(x + reach), std::lround(y + reach) };
	}

	RECT Inflated(const RECT& rect, float reach) noexcept
	{
		const LONG by = std::lround(reach);
		return { rect.left - by, rect.top - by, rect.right + by, rect.bottom + by };
	}

	// Where the window sits for the droplet, all in one space: the rectangle the markers before and after cover, the
	// picture (shadow included) and the window without its shadow inside it, and the point the Fold dives to.
	struct AnchorGeometry
	{
		RECT area{};
		RECT picture{};
		RECT body{};
		POINT anchor{};
		HWND seekWindow{};
		HWND seekHost{};
		HWND hwnd{};
	};

	void RecordAnchor(unsigned index, const uDWM::CTopLevelWindow3D* window, int kind, const AnchorGeometry& geometry, DWORD gestureStyle) noexcept
	{
		const float areaWidth = static_cast<float>(geometry.area.right - geometry.area.left);
		const float areaHeight = static_cast<float>(geometry.area.bottom - geometry.area.top);
		const float pictureWidth = static_cast<float>(geometry.picture.right - geometry.picture.left);
		const float pictureHeight = static_cast<float>(geometry.picture.bottom - geometry.picture.top);
		const float window01[4]{
			static_cast<float>(geometry.body.left - geometry.area.left) / areaWidth,
			static_cast<float>(geometry.body.top - geometry.area.top) / areaHeight,
			static_cast<float>(geometry.body.right - geometry.area.left) / areaWidth,
			static_cast<float>(geometry.body.bottom - geometry.area.top) / areaHeight
		};
		const float anchor01[2]{
			static_cast<float>(geometry.anchor.x - geometry.area.left) / areaWidth,
			static_cast<float>(geometry.anchor.y - geometry.area.top) / areaHeight
		};
		const float inPicture01[4]{
			static_cast<float>(geometry.body.left - geometry.picture.left) / pictureWidth,
			static_cast<float>(geometry.body.top - geometry.picture.top) / pictureHeight,
			static_cast<float>(geometry.body.right - geometry.picture.left) / pictureWidth,
			static_cast<float>(geometry.body.bottom - geometry.picture.top) / pictureHeight
		};

		const auto key = reinterpret_cast<ULONG_PTR>(window);
		const LONGLONG now = QpcNow();
		const auto restartTicks = static_cast<LONGLONG>(c_restartSeconds * static_cast<double>(QpcFrequency()));
		const bool iconic = geometry.body.left <= c_iconicPosition && geometry.body.top <= c_iconicPosition;
		DWORD openMs = CustomThemeAtlasLoader::WindowMotionDuration();
		DWORD style = gestureStyle;
		LONGLONG startedAt{};
		LONGLONG iconicCreated{};
		for (const auto& other : g_anchors)
		{
			if (other.window.load(std::memory_order_relaxed) != key || other.kind.load(std::memory_order_relaxed) != kind)
			{
				continue;
			}
			const LONGLONG otherCreated = other.createdAt.load(std::memory_order_relaxed);
			if (other.iconic.load(std::memory_order_relaxed))
			{
				if (otherCreated && now - otherCreated < QpcFrequency() * 2 && otherCreated > iconicCreated)
				{
					iconicCreated = otherCreated;
				}
				continue;
			}
			const LONGLONG otherStart = other.startedAt.load(std::memory_order_relaxed);
			if (otherCreated && now - otherCreated < restartTicks && otherStart && (!startedAt || otherStart < startedAt))
			{
				startedAt = otherStart;
				openMs = other.openMs.load(std::memory_order_relaxed);
				style = other.style.load(std::memory_order_relaxed);
			}
		}

		auto& anchor = g_anchors[index];
		anchor.createdAt.store(0, std::memory_order_relaxed);
		anchor.openMs.store(openMs, std::memory_order_relaxed);
		anchor.style.store(style, std::memory_order_relaxed);
		anchor.window.store(key, std::memory_order_relaxed);
		anchor.kind.store(kind, std::memory_order_relaxed);
		anchor.iconic.store(iconic, std::memory_order_relaxed);
		anchor.startedAt.store(startedAt, std::memory_order_relaxed);
		anchor.lastMarkerAt.store(0, std::memory_order_relaxed);
		anchor.haveSurface.store(false, std::memory_order_relaxed);
		for (size_t i = 0; i < 4; ++i)
		{
			anchor.window01[i].store(window01[i], std::memory_order_relaxed);
			anchor.inPicture01[i].store(inPicture01[i], std::memory_order_relaxed);
		}
		anchor.anchor01[0].store(anchor01[0], std::memory_order_relaxed);
		anchor.anchor01[1].store(anchor01[1], std::memory_order_relaxed);
		anchor.seekWindow.store(reinterpret_cast<ULONG_PTR>(geometry.seekWindow), std::memory_order_relaxed);
		anchor.seekHost.store(reinterpret_cast<ULONG_PTR>(geometry.seekHost), std::memory_order_relaxed);
		anchor.areaLeft.store(static_cast<float>(geometry.area.left), std::memory_order_relaxed);
		anchor.areaWidth.store(areaWidth, std::memory_order_relaxed);
		anchor.pictureWidth.store(geometry.picture.right - geometry.picture.left, std::memory_order_relaxed);
		anchor.pictureHeight.store(geometry.picture.bottom - geometry.picture.top, std::memory_order_relaxed);
		anchor.bodyInPicture[0].store(geometry.body.left - geometry.picture.left, std::memory_order_relaxed);
		anchor.bodyInPicture[1].store(geometry.body.top - geometry.picture.top, std::memory_order_relaxed);
		anchor.bodyInPicture[2].store(geometry.body.right - geometry.picture.left, std::memory_order_relaxed);
		anchor.bodyInPicture[3].store(geometry.body.bottom - geometry.picture.top, std::memory_order_relaxed);
		// The HWND stays the window's while it exists, even if DWM makes its CTopLevelWindow3D again.
		const ULONG_PTR glassKey = geometry.hwnd ? reinterpret_cast<ULONG_PTR>(geometry.hwnd) : key;
		anchor.glassKey.store(glassKey, std::memory_order_relaxed);
		// A restore may show the picture its minimize cached, whose glass was already left out.
		bool haveGlass{ false };
		float glassAlpha{};
		std::array<float, 4> glassInPicture01{};
		for (auto& remembered : g_pictureGlass)
		{
			if (remembered.window.load(std::memory_order_acquire) != glassKey)
			{
				continue;
			}
			if (kind == c_restoreAnimation)
			{
				if (remembered.kind.load(std::memory_order_relaxed) == c_minimizeAnimation)
				{
					glassAlpha = remembered.glassAlpha.load(std::memory_order_relaxed);
					for (size_t i = 0; i < 4; ++i)
					{
						glassInPicture01[i] = remembered.glassInPicture01[i].load(std::memory_order_relaxed);
					}
					haveGlass = true;
				}
			}
			else
			{
				// Any other droplet renders a new picture: only what it claims itself counts.
				remembered.window.store(0, std::memory_order_relaxed);
			}
		}
		anchor.glassAlpha.store(glassAlpha, std::memory_order_relaxed);
		for (size_t i = 0; i < 4; ++i)
		{
			anchor.glassInPicture01[i].store(glassInPicture01[i], std::memory_order_relaxed);
		}
		anchor.haveGlass.store(haveGlass, std::memory_order_relaxed);
		anchor.glassLogged.store(false, std::memory_order_relaxed);
		// Last, so a reader that sees it sees the rest.
		anchor.createdAt.store(now, std::memory_order_release);
		if (!iconic && iconicCreated && !startedAt)
		{
			// How long the window took to get its size back: longer than the droplet, and the restore had no droplet.
			Log(
				L"D restore picture idx=%u came %.0f ms after the minimized one\n", index,
				static_cast<double>(now - iconicCreated) * 1000.0 / static_cast<double>(QpcFrequency())
			);
		}
	}

	HRESULT Anchor(uDWM::CTopLevelWindow3D* window, int kind)
	{
		const UINT built = window->GetCount();
		UINT bitmap{};
		if (built == c_listWithScale)
		{
			bitmap = 2;
		}
		else if (built == c_listWithoutScale)
		{
			bitmap = 1;
		}
		else
		{
			Log(L"D skip window=%p kind=%d list=%u\n", static_cast<void*>(window), kind, built);
			return S_FALSE;
		}

		const auto representation = window->GetSecondaryWindowRepresentation();
		if (!representation)
		{
			Log(L"D skip window=%p kind=%d no representation\n", static_cast<void*>(window), kind);
			return S_FALSE;
		}
		const auto windowData = window->GetWindowData();
		const HWND hwnd = windowData ? windowData->GetHwnd() : nullptr;
		RECT relative{};
		uDWM::Symbol_CSecondaryWindowRepresentation_GetRelativeWindowRect(representation, &relative);
		const LONG width = relative.right - relative.left;
		const LONG height = relative.bottom - relative.top;
		if (width <= 0 || height <= 0)
		{
			Log(L"D skip window=%p kind=%d size=%ld,%ld\n", static_cast<void*>(window), kind, width, height);
			return S_FALSE;
		}
		// The picture covers `relative`; the window itself covers 0, 0 to windowSize in the same coordinates
		// (CSecondaryWindowRepresentation::s_GetRelativeWindowRect).
		const SIZE windowSize = uDWM::CSecondaryWindowRepresentation_WindowSize.read(representation);
		RECT body{ 0, 0, windowSize.cx, windowSize.cy };
		if (!(body.left >= relative.left && body.top >= relative.top && body.right <= relative.right && body.bottom <= relative.bottom && body.right > 0 && body.bottom > 0))
		{
			Log(L"D window outside its picture size=%ld,%ld, using the whole picture\n", windowSize.cx, windowSize.cy);
			body = relative;
		}

		// EnsureRenderData scales the picture by 1 / width, 1 / height before the animated matrix, so a rectangle of
		// the picture's size in the same place covers exactly what the picture covers on screen, frame by frame.
		const RECT inner{ 0, 0, width, height };
		AnchorGeometry geometry{};
		geometry.hwnd = hwnd;
		if (kind == c_openAnimation)
		{
			geometry.area = inner;
			geometry.picture = inner;
			geometry.body = { body.left - relative.left, body.top - relative.top, body.right - relative.left, body.bottom - relative.top };
			geometry.anchor = { width / 2, height / 2 };
		}
		else
		{
			// Outside the transforms the render data draws in desktop coordinates, the picture at the window's position
			// plus `relative` (CTopLevelWindow3D::UpdateAnimatedResources).
			const auto data = window->GetWindowData();
			if (!data)
			{
				Log(L"D skip window=%p kind=%d no window data\n", static_cast<void*>(window), kind);
				return S_FALSE;
			}
			const RECT& position = data->GetWindowRect();
			geometry.picture = { position.left + relative.left, position.top + relative.top, position.left + relative.right, position.top + relative.bottom };
			geometry.body = { position.left + body.left, position.top + body.top, position.left + body.right, position.top + body.bottom };
			const float middleX = static_cast<float>(geometry.body.left + geometry.body.right) * 0.5f;
			const float middleY = static_cast<float>(geometry.body.top + geometry.body.bottom) * 0.5f;
			const float scale = std::clamp(Shared::GetMonitorScale(middleX, middleY), 1.f, 5.f);
			if (kind == c_closeAnimation)
			{
				const float seamX = middleX + 26.f * scale;
				const float seamY = middleY - 15.f * scale;
				geometry.area = UnionOf(geometry.picture, Around(seamX, seamY, c_seamReach * scale));
				if (CustomThemeAtlasLoader::WindowMotionSelection() >= 2)
				{
					// Cracked Glass, Birefringent RGB, Origami and Diamond styles can expand/shift outside body bounds on Close.
					geometry.area = UnionOf(geometry.area, Inflated(geometry.body, 82.f * scale));
				}
				geometry.anchor = { std::lround(seamX), std::lround(seamY) };
			}
			else
			{
				// StartAnimation filled it with GetWindowMinimizeRect just before. The theme hook changes DWM's timing
				// only when that rectangle is not empty either.
				RECT button = window->GetMinimizeRect();
				if (button.right <= button.left || button.bottom <= button.top)
				{
					Log(L"D skip window=%p kind=%d no taskbar button\n", static_cast<void*>(window), kind);
					return S_FALSE;
				}
				RECT band{};
				if (button.right - button.left < WindowButton::MinButtonWidth)
				{
					// Windows gives some windows a rectangle 1 px wide that is not on their button (seen for windows run as
					// administrator). pillhost publishes where the button really is, perhaps only after this, so the markers
					// cover the taskbar across the monitor and the renderer keeps looking (GetDropletFrame).
					const HWND host = FindWindowW(WindowButton::HostClass, nullptr);
					if (hwnd && host)
					{
						geometry.seekWindow = hwnd;
						geometry.seekHost = host;
						MONITORINFO monitor{ sizeof(monitor) };
						const HMONITOR handle = MonitorFromRect(&button, MONITOR_DEFAULTTONEAREST);
						if (handle && GetMonitorInfoW(handle, &monitor))
						{
							band = { monitor.rcMonitor.left, button.top, monitor.rcMonitor.right, button.bottom };
						}
						LONG x{};
						const bool published = WindowButton::Read(host, hwnd, x);
						Log(
							L"D button window=%p kind=%d hwnd=%p narrow=%ld..%ld published=%d x=%ld\n",
							static_cast<void*>(window), kind, static_cast<void*>(hwnd), button.left, button.right, published ? 1 : 0, x
						);
						if (published)
						{
							const LONG half = std::lround(c_buttonHalfWidth * scale);
							button.left = x - half;
							button.right = x + half;
						}
					}
				}
				geometry.area = UnionOf(
					UnionOf(geometry.picture, Inflated(geometry.body, c_foldWindowReach * scale)),
					Inflated(button, c_foldButtonReach * scale)
				);
				if (band.right > band.left)
				{
					const LONG reach = std::lround(c_foldButtonReach * scale);
					geometry.area = UnionOf(geometry.area, RECT{ band.left, band.top - reach, band.right, band.bottom + reach });
				}
				geometry.anchor = { (button.left + button.right) / 2, (button.top + button.bottom) / 2 };
			}
		}

		const DWORD gestureStyle = MotionSettings::ForGesture(CustomThemeAtlasLoader::WindowMotionSelection(), geometry.hwnd,
			kind == c_minimizeAnimation || kind == c_restoreAnimation, kind == c_openAnimation || kind == c_minimizeAnimation);
		if (gestureStyle >= MotionSettings::Portal && (kind == c_openAnimation || kind == c_closeAnimation))
		{
			// Open markers are in picture space, close markers are in screen space.
			// Expand the copy only for a resolved button. Keep the image and body
			// unchanged so all existing window UV and glass matching stays valid.
			geometry.anchor = { std::midpoint(geometry.body.left, geometry.body.right),
				std::midpoint(geometry.body.top, geometry.body.bottom) };
			POINT button{};
			if (windowData && WindowButton::Center(hwnd, button))
			{
				const RECT& screen = windowData->GetWindowRect();
				if (MonitorFromRect(&screen, MONITOR_DEFAULTTONEAREST) == MonitorFromPoint(button, MONITOR_DEFAULTTONULL))
				{
					if (kind == c_openAnimation)
					{
						button.x -= screen.left + relative.left;
						button.y -= screen.top + relative.top;
					}
					geometry.anchor = button;
					geometry.area = UnionOf(geometry.area, Around(static_cast<float>(button.x), static_cast<float>(button.y), 68.f));
				}
			}
		}

		const unsigned index = g_nextIndex.fetch_add(1, std::memory_order_relaxed) & c_anchorIndexMask;
		const bool outer = kind != c_openAnimation;
		winrt::com_ptr<uDWM::CDrawGeometryInstruction> before{ nullptr };
		winrt::com_ptr<uDWM::CDrawGeometryInstruction> glass{ nullptr };
		winrt::com_ptr<uDWM::CDrawGeometryInstruction> surface{ nullptr };
		winrt::com_ptr<uDWM::CDrawGeometryInstruction> after{ nullptr };
		RETURN_IF_FAILED(CreateMarker((index << 2) | c_markerBefore, geometry.area, before));
		if (outer)
		{
			RETURN_IF_FAILED(CreateMarker((index << 2) | c_markerGlass, inner, glass));
			RETURN_IF_FAILED(CreateMarker((index << 2) | c_markerSurface, inner, surface));
		}
		RETURN_IF_FAILED(CreateMarker((index << 2) | c_markerAfter, geometry.area, after));

		// Before the markers go into the list, so the renderer never meets a marker without its anchor.
		RecordAnchor(index, window, kind, geometry, gestureStyle);

		UINT added{};
		HRESULT hr = window->AddInstruction(before.get());
		if (SUCCEEDED(hr))
		{
			++added;
			if (outer)
			{
				hr = window->AddInstruction(glass.get());
				added += SUCCEEDED(hr) ? 1u : 0u;
				if (SUCCEEDED(hr))
				{
					hr = window->AddInstruction(surface.get());
					added += SUCCEEDED(hr) ? 1u : 0u;
				}
			}
		}
		if (SUCCEEDED(hr))
		{
			hr = window->AddInstruction(after.get());
			added += SUCCEEDED(hr) ? 1u : 0u;
		}
		const UINT wanted = outer ? 4u : 2u;
		const auto list = window->GetInstructions().views();
		if (FAILED(hr) || added != wanted || list.size() != built + added)
		{
			// Without its anchor every marker draws nothing, wherever it is in the list.
			g_anchors[index].createdAt.store(0, std::memory_order_release);
			Log(
				L"D unexpected window=%p kind=%d list=%zu built=%u added=%u hr=%08lX\n",
				static_cast<void*>(window), kind, list.size(), built, added, static_cast<unsigned long>(hr)
			);
			return FAILED(hr) ? hr : E_UNEXPECTED;
		}
		if (outer)
		{
			PlaceOuterMarkers(list, bitmap, built);
		}
		else
		{
			PlaceInnerMarkers(list, bitmap, built);
		}
		Log(
			L"D anchored window=%p kind=%d idx=%u list=%u+%u rel=%ld,%ld,%ld,%ld window=%ld,%ld area=%ld,%ld,%ld,%ld anchor=%ld,%ld\n",
			static_cast<void*>(window), kind, index, built, added, relative.left, relative.top, relative.right, relative.bottom,
			windowSize.cx, windowSize.cy, geometry.area.left, geometry.area.top, geometry.area.right, geometry.area.bottom,
			geometry.anchor.x, geometry.anchor.y
		);
		return S_OK;
	}

	// The window without its shadow at a marker: where it rests (from the marker's rectangle) and where DWM drew it on
	// the last frame (from the surface marker), all in target pixels. An open's markers move with the window, so there
	// both are the same.
	void WindowRects(const AnchorRecord& anchor, int kind, const D2D1_RECT_F& picture, D2D1_RECT_F& window, D2D1_RECT_F& surface) noexcept
	{
		const float width = picture.right - picture.left;
		const float height = picture.bottom - picture.top;
		window = D2D1::RectF(
			picture.left + anchor.window01[0].load(std::memory_order_relaxed) * width,
			picture.top + anchor.window01[1].load(std::memory_order_relaxed) * height,
			picture.left + anchor.window01[2].load(std::memory_order_relaxed) * width,
			picture.top + anchor.window01[3].load(std::memory_order_relaxed) * height
		);
		surface = window;
		if (kind != c_openAnimation && anchor.haveSurface.load(std::memory_order_relaxed))
		{
			const float left = anchor.surface[0].load(std::memory_order_relaxed);
			const float top = anchor.surface[1].load(std::memory_order_relaxed);
			const float surfaceWidth = anchor.surface[2].load(std::memory_order_relaxed) - left;
			const float surfaceHeight = anchor.surface[3].load(std::memory_order_relaxed) - top;
			surface = D2D1::RectF(
				left + anchor.inPicture01[0].load(std::memory_order_relaxed) * surfaceWidth,
				top + anchor.inPicture01[1].load(std::memory_order_relaxed) * surfaceHeight,
				left + anchor.inPicture01[2].load(std::memory_order_relaxed) * surfaceWidth,
				top + anchor.inPicture01[3].load(std::memory_order_relaxed) * surfaceHeight
			);
		}
	}
}

void WindowMotionHandler::Log(PCWSTR format, ...) noexcept
{
	if (!CustomThemeAtlasLoader::MotionDiagnosticsEnabled())
	{
		return;
	}
	// Same format and limit as the animation probe in CustomThemeAtlasLoader, so one listener reads both.
	const ULONGLONG now = GetTickCount64();
	ULONGLONG start = g_logWindowStart.load(std::memory_order_relaxed);
	if (now - start >= 1000 && g_logWindowStart.compare_exchange_strong(start, now, std::memory_order_relaxed))
	{
		g_logWindowCount.store(0, std::memory_order_relaxed);
		if (const UINT suppressed = g_logSuppressed.exchange(0, std::memory_order_relaxed))
		{
			wchar_t note[96]{};
			_snwprintf_s(note, std::size(note), _TRUNCATE, L"[OpenGlass] AnimProbe t=%llu D suppressed=%u\n", now, suppressed);
			OutputDebugStringW(note);
		}
	}
	if (g_logWindowCount.fetch_add(1, std::memory_order_relaxed) >= c_logLinesPerSecond)
	{
		g_logSuppressed.fetch_add(1, std::memory_order_relaxed);
		return;
	}

	// _TRUNCATE: a long line is cut instead of reaching the invalid parameter handler inside DWM.
	wchar_t buffer[384]{};
	const int prefix = _snwprintf_s(buffer, std::size(buffer), _TRUNCATE, L"[OpenGlass] AnimProbe t=%llu tid=%lu ", now, GetCurrentThreadId());
	if (prefix < 0)
	{
		return;
	}
	va_list args;
	va_start(args, format);
	_vsnwprintf_s(buffer + prefix, std::size(buffer) - prefix, _TRUNCATE, format, args);
	va_end(args);
	OutputDebugStringW(buffer);
}

HRESULT WindowMotionHandler::MyCTopLevelWindow3D_EnsureRenderData(uDWM::CTopLevelWindow3D* This)
{
	// The original builds the list only while it is empty, so a list that was empty before the call and is filled
	// after it was built just now. CTopLevelWindow3D::ValidateVisual sends it to the compositor after this returns.
	const bool wasEmpty = This->GetCount() == 0;
	const HRESULT hr = g_CTopLevelWindow3D_EnsureRenderData_Org(This);
	if (SUCCEEDED(hr) && wasEmpty && This->GetCount() != 0 && CustomThemeAtlasLoader::WindowMotionEnabled())
	{
		const int kind = This->GetAnimationType();
		if (kind != c_openAnimation && kind != c_minimizeAnimation && kind != c_restoreAnimation && kind != c_closeAnimation)
		{
			return hr;
		}
		try
		{
			if (const HRESULT anchorHr = Anchor(This, kind); FAILED(anchorHr))
			{
				Log(L"D anchor failed window=%p kind=%d hr=%08lX\n", static_cast<void*>(This), kind, static_cast<unsigned long>(anchorHr));
			}
		}
		catch (...)
		{
			Log(L"D anchor threw window=%p kind=%d\n", static_cast<void*>(This), kind);
		}
	}
	return hr;
}

bool WindowMotionHandler::GetDropletFrame(unsigned slot, const D2D1_RECT_F& picture, DropletFrame& frame) noexcept
{
	auto& anchor = g_anchors[(slot >> 2) & c_anchorIndexMask];
	if (!anchor.createdAt.load(std::memory_order_acquire) || anchor.iconic.load(std::memory_order_relaxed))
	{
		return false;
	}
	const float width = picture.right - picture.left;
	const float height = picture.bottom - picture.top;
	if (!(width > 0.f && height > 0.f))
	{
		return false;
	}
	const int kind = anchor.kind.load(std::memory_order_relaxed);
	const LONGLONG now = QpcNow();
	anchor.lastMarkerAt.store(now, std::memory_order_relaxed);
	LONGLONG startedAt = anchor.startedAt.load(std::memory_order_relaxed);
	if (!startedAt)
	{
		// The clock starts at the first frame drawn, a few tens of ms after DWM built the list, so the droplet's start
		// is seen. The theme hook keeps DWM's animation running long enough for that.
		LONGLONG expected{};
		startedAt = anchor.startedAt.compare_exchange_strong(expected, now, std::memory_order_relaxed) ? now : expected;
	}
	const double seconds = static_cast<double>(Shared::GetWindowDropletMs(kind, anchor.openMs.load(std::memory_order_relaxed))) / 1000.0;
	const double elapsed = static_cast<double>(now - startedAt) / static_cast<double>(QpcFrequency());
	double t = elapsed / seconds;
	if (!(t < 1.0))
	{
		// Open and restore end on the window as DWM draws it, so DWM's own frames take over. Close and minimize end on
		// the backdrop alone and keep it until DWM's animation ends, or the window would come back for a moment.
		if ((kind != c_closeAnimation && kind != c_minimizeAnimation) || !(elapsed < seconds + c_holdSeconds))
		{
			return false;
		}
		t = 1.0;
	}

	const auto seekWindow = anchor.seekWindow.load(std::memory_order_relaxed);
	if (seekWindow && t < c_buttonSeekUntil)
	{
		// pillhost may publish the real button after the markers were made, or a newer position (WindowButton.hpp).
		LONG x{};
		const float areaWidth = anchor.areaWidth.load(std::memory_order_relaxed);
		const auto host = reinterpret_cast<HWND>(anchor.seekHost.load(std::memory_order_relaxed));
		if (areaWidth > 0.f && WindowButton::Read(host, reinterpret_cast<HWND>(seekWindow), x))
		{
			const float to = std::clamp((static_cast<float>(x) - anchor.areaLeft.load(std::memory_order_relaxed)) / areaWidth, 0.f, 1.f);
			if (std::abs(to - anchor.anchor01[0].load(std::memory_order_relaxed)) * areaWidth >= 0.5f)
			{
				anchor.anchor01[0].store(to, std::memory_order_relaxed);
				Log(L"D button moved idx=%u x=%ld t=%.3f\n", (slot >> 2) & c_anchorIndexMask, x, t);
			}
		}
	}

	frame.kind = kind;
	frame.style = anchor.style.load(std::memory_order_relaxed);
	frame.t = static_cast<float>((std::max)(t, 0.0));
	frame.anchor = D2D1::Point2F(
		picture.left + anchor.anchor01[0].load(std::memory_order_relaxed) * width,
		picture.top + anchor.anchor01[1].load(std::memory_order_relaxed) * height
	);
	WindowRects(anchor, kind, picture, frame.window, frame.surface);
	return true;
}

bool WindowMotionHandler::ClaimPictureGlass(const D2D1_RECT_F& bounds, float glassAlpha, bool inPicture, D2D1_SIZE_U targetSize) noexcept
{
	const float width = bounds.right - bounds.left;
	const float height = bounds.bottom - bounds.top;
	if (!(width > 0.f && height > 0.f))
	{
		return false;
	}
	const LONGLONG now = QpcNow();
	const LONGLONG freq = QpcFrequency();
	// Geometry alone cannot identify two same-size windows. Defer all writes until we know the
	// owner. Multiple representations of one HWND still receive their own local coordinates.
	struct Match
	{
		size_t index;
		LONGLONG createdAt;
		std::array<float, 4> glass;
		int space;
	};
	std::array<Match, c_anchorIndexMask + 1> matches;
	size_t count{};
	ULONG_PTR owner{};
	const auto maxAge = static_cast<LONGLONG>((2.18 + c_glassClaimSeconds) * static_cast<double>(freq));
	const LONGLONG staleMarkerTicks = freq / 25;	// 40 ms (~2-3 frames without any CTopLevelWindow3D marker)
	bool claimed{ false };
	bool live{ false };
	for (size_t index = 0; index < g_anchors.size(); ++index)
	{
		auto& anchor = g_anchors[index];
		const LONGLONG createdAt = anchor.createdAt.load(std::memory_order_acquire);
		if (!createdAt || now < createdAt || now - createdAt > maxAge)
		{
			continue;
		}
		// The minimized window's picture is not drawn, and its sizes would overwrite the window's own in g_pictureGlass.
		if (anchor.iconic.load(std::memory_order_relaxed))
		{
			continue;
		}
		const DWORD dropletMs = anchor.openMs.load(std::memory_order_relaxed);
		const double seconds = static_cast<double>(Shared::GetWindowDropletMs(c_minimizeAnimation, dropletMs)) / 1000.0;
		if (now - createdAt > static_cast<LONGLONG>((seconds + c_glassClaimSeconds) * static_cast<double>(freq)))
		{
			continue;
		}
		const int anchorKind = anchor.kind.load(std::memory_order_relaxed);
		const LONGLONG startedAt = anchor.startedAt.load(std::memory_order_relaxed);
		if (startedAt && (anchorKind == c_openAnimation || anchorKind == c_restoreAnimation))
		{
			const double animSec = static_cast<double>(Shared::GetWindowDropletMs(anchorKind, dropletMs)) / 1000.0;
			const double elapsed = static_cast<double>(now - startedAt) / static_cast<double>(freq);
			const LONGLONG lastMarker = anchor.lastMarkerAt.load(std::memory_order_relaxed);
			// Once the open/restore droplet finished and CTopLevelWindow3D stopped drawing markers, DWM has switched
			// back to the live CTopLevelWindow: never suppress live window glass in capture or non-desktop visual trees.
			if (elapsed >= animSec && lastMarker && (now - lastMarker > staleMarkerTicks))
			{
				continue;
			}
		}
		live = true;
		const float bodyLeft = static_cast<float>(anchor.bodyInPicture[0].load(std::memory_order_relaxed));
		const float bodyTop = static_cast<float>(anchor.bodyInPicture[1].load(std::memory_order_relaxed));
		const float bodyRight = static_cast<float>(anchor.bodyInPicture[2].load(std::memory_order_relaxed));
		const float bodyBottom = static_cast<float>(anchor.bodyInPicture[3].load(std::memory_order_relaxed));
		const float narrower = (bodyRight - bodyLeft) - width;
		const float shorter = (bodyBottom - bodyTop) - height;
		if (narrower < -c_glassSizeSlack || narrower > c_glassInsetLimit || shorter < -c_glassSizeSlack || shorter > c_glassInsetLimit)
		{
			continue;
		}
		const float pictureWidth = static_cast<float>(anchor.pictureWidth.load(std::memory_order_relaxed));
		const float pictureHeight = static_cast<float>(anchor.pictureHeight.load(std::memory_order_relaxed));
		if (!(pictureWidth > 0.f && pictureHeight > 0.f))
		{
			continue;
		}
		// A CCachedVisualImage renders into an offscreen surface sized to the window's picture (with small alignment),
		// never into a full desktop/capture target much larger than the window itself.
		if (targetSize.width > 0 && targetSize.height > 0 &&
			(static_cast<float>(targetSize.width) > pictureWidth + 160.f || static_cast<float>(targetSize.height) > pictureHeight + 160.f))
		{
			continue;
		}

		// Where the glass sits in the picture. The cached picture has its own pixels, starting at the picture's corner or
		// at the window's: only match when bounds actually sit inside the picture's local coordinate space, never when
		// bounds are in live desktop coordinates (e.g. a screen-capture visual tree drawing the live window).
		const auto onWindow = [&](const D2D1_RECT_F& rect)
		{
			return
				rect.left >= bodyLeft - c_glassSizeSlack && rect.top >= bodyTop - c_glassSizeSlack &&
				rect.right <= bodyRight + c_glassSizeSlack && rect.bottom <= bodyBottom + c_glassSizeSlack;
		};
		const D2D1_RECT_F fromWindow{ bounds.left + bodyLeft, bounds.top + bodyTop, bounds.right + bodyLeft, bounds.bottom + bodyTop };
		D2D1_RECT_F glass{};
		int space{};
		if (onWindow(bounds))
		{
			glass = bounds;
			space = 1;
		}
		else if (onWindow(fromWindow))
		{
			glass = fromWindow;
			space = 2;
		}
		else
		{
			continue;
		}
		const auto key = anchor.glassKey.load(std::memory_order_relaxed);
		if (!key || (owner && owner != key) || anchor.createdAt.load(std::memory_order_acquire) != createdAt)
		{
			return false;
		}
		owner = key;
		matches[count++] = { index, createdAt, { glass.left / pictureWidth, glass.top / pictureHeight, glass.right / pictureWidth, glass.bottom / pictureHeight }, space };
	}

	LONGLONG newest{};
	for (size_t n = 0; n < count; ++n)
	{
		const auto& [index, createdAt, glass01, space] = matches[n];
		auto& anchor = g_anchors[index];
		if (anchor.createdAt.load(std::memory_order_acquire) != createdAt || anchor.glassKey.load(std::memory_order_relaxed) != owner)
		{
			continue;
		}
		for (size_t i = 0; i < 4; ++i)
		{
			anchor.glassInPicture01[i].store(glass01[i], std::memory_order_relaxed);
		}
		anchor.glassAlpha.store(glassAlpha, std::memory_order_relaxed);
		anchor.haveGlass.store(true, std::memory_order_release);
		claimed = true;

		// Remember it for the window, in its own entry or the oldest one.
		if (createdAt < newest)
		{
			continue;
		}
		newest = createdAt;
		const ULONG_PTR key = owner;
		const int kind = anchor.kind.load(std::memory_order_relaxed);
		PictureGlass* entry{ nullptr };
		for (auto& remembered : g_pictureGlass)
		{
			if (remembered.window.load(std::memory_order_relaxed) == key)
			{
				entry = &remembered;
				break;
			}
		}
		if (!entry)
		{
			entry = &g_pictureGlass[g_pictureGlassNext.fetch_add(1, std::memory_order_relaxed) % g_pictureGlass.size()];
		}
		entry->window.store(0, std::memory_order_relaxed);
		entry->glassAlpha.store(glassAlpha, std::memory_order_relaxed);
		for (size_t i = 0; i < 4; ++i)
		{
			entry->glassInPicture01[i].store(glass01[i], std::memory_order_relaxed);
		}
		entry->kind.store(kind, std::memory_order_relaxed);
		entry->window.store(key, std::memory_order_release);

		if (!anchor.glassLogged.exchange(true, std::memory_order_relaxed))
		{
			Log(
				L"G picture glass idx=%zu kind=%d picture=%d space=%d bounds=%.0f,%.0f,%.0f,%.0f alpha=%.7f left out\n",
				index, kind, inPicture ? 1 : 0, space, bounds.left, bounds.top, bounds.right, bounds.bottom, glassAlpha
			);
		}
	}
	if (!claimed && (live || inPicture) && CustomThemeAtlasLoader::MotionDiagnosticsEnabled())
	{
		// A glass in a cached picture, or without a coverage set while a droplet runs, that no droplet claimed: a
		// thumbnail, a picture rendered before or after its droplet, or a size this code does not expect. A few lines a
		// second at most.
		LONGLONG loggedAt = g_pictureGlassMissLoggedAt.load(std::memory_order_relaxed);
		if (now - loggedAt > QpcFrequency() / 4 && g_pictureGlassMissLoggedAt.compare_exchange_strong(loggedAt, now, std::memory_order_relaxed))
		{
			Log(
				L"G picture glass picture=%d live=%d bounds=%.0f,%.0f,%.0f,%.0f alpha=%.7f matched no droplet\n",
				inPicture ? 1 : 0, live ? 1 : 0, bounds.left, bounds.top, bounds.right, bounds.bottom, glassAlpha
			);
		}
	}
	return claimed;
}

bool WindowMotionHandler::GetGlassUnder(unsigned slot, const D2D1_RECT_F& picture, D2D1_RECT_F& rect, float& glassAlpha) noexcept
{
	auto& anchor = g_anchors[(slot >> 2) & c_anchorIndexMask];
	if (
		!anchor.createdAt.load(std::memory_order_acquire) ||
		anchor.iconic.load(std::memory_order_relaxed) ||
		!anchor.haveGlass.load(std::memory_order_acquire)
	)
	{
		return false;
	}
	const float width = picture.right - picture.left;
	const float height = picture.bottom - picture.top;
	if (!(width > 0.f && height > 0.f))
	{
		return false;
	}
	const int kind = anchor.kind.load(std::memory_order_relaxed);
	// Only right before DWM draws the picture, where the marker moves with it: an open's marker before, the other
	// droplets' glass marker.
	const unsigned role = slot & 3u;
	if (!(role == c_markerGlass || (role == c_markerBefore && kind == c_openAnimation)))
	{
		return false;
	}
	const LONGLONG now = QpcNow();
	anchor.lastMarkerAt.store(now, std::memory_order_relaxed);
	if (kind == c_closeAnimation || kind == c_minimizeAnimation)
	{
		// Once the droplet is over these draw the backdrop alone over the whole area.
		const LONGLONG startedAt = anchor.startedAt.load(std::memory_order_relaxed);
		const double seconds = static_cast<double>(Shared::GetWindowDropletMs(kind, anchor.openMs.load(std::memory_order_relaxed))) / 1000.0;
		if (startedAt && static_cast<double>(now - startedAt) / static_cast<double>(QpcFrequency()) >= seconds)
		{
			return false;
		}
	}
	rect = D2D1::RectF(
		picture.left + anchor.glassInPicture01[0].load(std::memory_order_relaxed) * width,
		picture.top + anchor.glassInPicture01[1].load(std::memory_order_relaxed) * height,
		picture.left + anchor.glassInPicture01[2].load(std::memory_order_relaxed) * width,
		picture.top + anchor.glassInPicture01[3].load(std::memory_order_relaxed) * height
	);
	glassAlpha = anchor.glassAlpha.load(std::memory_order_relaxed);
	return rect.right - rect.left > 1.f && rect.bottom - rect.top > 1.f;
}

void WindowMotionHandler::NoteSurface(unsigned slot, const D2D1_RECT_F& picture) noexcept
{
	auto& anchor = g_anchors[(slot >> 2) & c_anchorIndexMask];
	if (!anchor.createdAt.load(std::memory_order_acquire) || !(picture.right - picture.left > 1.f && picture.bottom - picture.top > 1.f))
	{
		return;
	}
	anchor.lastMarkerAt.store(QpcNow(), std::memory_order_relaxed);
	anchor.surface[0].store(picture.left, std::memory_order_relaxed);
	anchor.surface[1].store(picture.top, std::memory_order_relaxed);
	anchor.surface[2].store(picture.right, std::memory_order_relaxed);
	anchor.surface[3].store(picture.bottom, std::memory_order_relaxed);
	anchor.haveSurface.store(true, std::memory_order_relaxed);
}

void WindowMotionHandler::Startup()
{
	const bool available = static_cast<bool>(g_CTopLevelWindow3D_EnsureRenderData_Org) && static_cast<bool>(uDWM::Symbol_CSecondaryWindowRepresentation_GetRelativeWindowRect);
	// The marker size comes from GetRelativeWindowRect, so the hook goes in only when both bind.
	HookHelper::ApplyInlineHooks(
		std::initializer_list<HookHelper::DetourInfo>
		{
			{ &g_CTopLevelWindow3D_EnsureRenderData_Org, available }
		}
	);
	CustomThemeAtlasLoader::SetWindowMotionAvailable(available);
}

void WindowMotionHandler::Shutdown()
{
	CustomThemeAtlasLoader::SetWindowMotionAvailable(false);
	HookHelper::ApplyInlineHooks(
		std::initializer_list<HookHelper::DetourInfo>
		{
			{ &g_CTopLevelWindow3D_EnsureRenderData_Org, static_cast<bool>(g_CTopLevelWindow3D_EnsureRenderData_Org) && static_cast<bool>(uDWM::Symbol_CSecondaryWindowRepresentation_GetRelativeWindowRect) }
		}
	);
}
