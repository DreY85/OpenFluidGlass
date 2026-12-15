#include "pch.h"
#include "MsstyleInternals.hpp"
#include "GlassKernel.hpp"
#include "ExplorerPaneRect.hpp"
#include "PillWave.hpp"
#include <atomic>
#include "uDwmProjection.hpp"
#include "Shared.hpp"
#include "dwmcoreProjection.hpp"
#include "GlassEffectBrush.hpp"
#include "GlassReflectionBrush.hpp"
#include "GlassRenderer.hpp"
#include "GlassIntegrity.hpp"
#include "CaptionTextHandler.hpp"
#include "CustomThemeAtlasLoader.hpp"
#include "GlassRealizer.hpp"
#include "D3DGlassRealizer.hpp"
#include "BlurSettings.hpp"
#include "SystemSettings.hpp"
#include "DetourChains.hpp"

using namespace OpenGlass;
namespace OpenGlass::GlassKernel
{
	HRGN WINAPI MyCreateRoundRectRgn(int x1, int y1, int x2, int y2, int w, int h);
	HRGN WINAPI MyCreateRectRgn(int x1, int y1, int x2, int y2);
	HRGN WINAPI MyExtCreateRegion(const XFORM* lpx, DWORD nCount, const RGNDATA* lpData);
	HRESULT MyResourceHelper_CreateGeometryFromHRGN(HRGN hrgn, uDWM::CRgnGeometryProxy** geometry);

	HRESULT MyIDCompositionDesktopDevice_WaitForCommitCompletion(IDCompositionDesktopDevice* This);
	HRESULT MyCD2DContext_DestroyDeviceResources(dwmcore::CD2DContext* This);
	HRESULT MyCDesktopManager_ReleaseDXGIAdapter(uDWM::CDesktopManager* This);
	HRESULT MyCGraphicsDeviceManager_ReleaseGraphicsDevice(PVOID This);
	HRESULT MyCTopLevelWindow_EnsureImages_Pre_W10_1903(uDWM::IDwmChannel* channel);
	HRESULT MyCTopLevelWindow_EnsureImages_At_Least_W10_1903();
	float MyCTopLevelWindow_GetRadiusFromCornerStyle(uDWM::CTopLevelWindow* This);

	decltype(&MyCreateRoundRectRgn) g_CreateRoundRectRgn_Org{ nullptr };
	decltype(&MyCreateRectRgn) g_CreateRectRgn_Org{ nullptr };
	decltype(&MyExtCreateRegion) g_ExtCreateRegion_Org{ nullptr };
	HookHelper::ImportHook g_gdiImportHooks;

	decltype(&MyIDCompositionDesktopDevice_WaitForCommitCompletion) g_IDCompositionDesktopDevice_WaitForCommitCompletion_Org{ nullptr };
	decltype(&MyIDCompositionDesktopDevice_WaitForCommitCompletion)* g_IDCompositionDesktopDevice_WaitForCommitCompletion_Org_Address{ nullptr };
	HookHelper::PointerHook<&MyIDCompositionDesktopDevice_WaitForCommitCompletion> g_IDCompositionDesktopDevice_WaitForCommitCompletion_Hook;
	// Rounded frame collection is required even when GlassFrameHandler is disabled.
	Projection::Detour<uDWM::Symbol_ResourceHelper_CreateGeometryFromHRGN, &MyResourceHelper_CreateGeometryFromHRGN> g_ResourceHelper_CreateGeometryFromHRGN_Org{};
	DetourChains::TopLevelWindowUpdateNCAreaBackgroundKernelNode g_CTopLevelWindow_UpdateNCAreaBackground_Org{};
	Projection::Detour<dwmcore::Symbol_CD2DContext_DestroyDeviceResources, &MyCD2DContext_DestroyDeviceResources> g_CD2DContext_DestroyDeviceResources_Org{};
	Projection::Detour<uDWM::Symbol_CDesktopManager_ReleaseDXGIAdapter, &MyCDesktopManager_ReleaseDXGIAdapter> g_CDesktopManager_ReleaseDXGIAdapter_Org{};
	Projection::Detour<uDWM::Symbol_CGraphicsDeviceManager_ReleaseGraphicsDevice, &MyCGraphicsDeviceManager_ReleaseGraphicsDevice> g_CGraphicsDeviceManager_ReleaseGraphicsDevice_Org{};
	Projection::Detour<uDWM::Symbol_CTopLevelWindow_EnsureImages_Pre_18362, &MyCTopLevelWindow_EnsureImages_Pre_W10_1903> g_CTopLevelWindow_EnsureImages_Pre_W10_1903_Org{};
	Projection::Detour<uDWM::Symbol_CTopLevelWindow_EnsureImages_18362, &MyCTopLevelWindow_EnsureImages_At_Least_W10_1903> g_CTopLevelWindow_EnsureImages_At_Least_W10_1903_Org{};
	// Optional: from 24H2 the window frames no longer hold the corner radius ApplyCornerRadiusToWindowFrames writes.
	Projection::Detour<uDWM::Symbol_CTopLevelWindow_GetRadiusFromCornerStyle, &MyCTopLevelWindow_GetRadiusFromCornerStyle> g_CTopLevelWindow_GetRadiusFromCornerStyle_Org{};

	UINT g_drawGeometryCommandType{};

	// True when the window covers the whole monitor it is on, as a full-screen window does.
	bool CoversItsMonitor(uDWM::CTopLevelWindow* window)
	{
		const auto data = window ? window->GetData() : nullptr;
		if (!data)
		{
			return false;
		}
		const RECT rect = data->GetWindowRect();
		const HMONITOR monitor = MonitorFromRect(&rect, MONITOR_DEFAULTTONULL);
		MONITORINFO info{ sizeof(info) };
		if (!monitor || !GetMonitorInfoW(monitor, &info))
		{
			return false;
		}
		return rect.left <= info.rcMonitor.left && rect.top <= info.rcMonitor.top &&
			rect.right >= info.rcMonitor.right && rect.bottom >= info.rcMonitor.bottom;
	}

	// A tooltip or a small popup (Shared::FluidGlassSettings::IsSmallGlass). The taskbar pill, marked by
	// AccentOverrider's own accent flag 0x80000000, never is one.
	bool IsSmallWindow(uDWM::CTopLevelWindow* window)
	{
		const auto data = window ? window->GetData() : nullptr;
		if (!data || (data->GetAccentPolicy()->AccentFlags & 0x80000000))
		{
			return false;
		}
		const RECT rect = data->GetWindowRect();
		// DWM asks about this window here anyway, so this is where the monitor scales are read again, at most every 2 s.
		Shared::RefreshMonitorScales(false);
		const float scale = Shared::GetMonitorScale(static_cast<float>(rect.left + rect.right) * 0.5f, static_cast<float>(rect.top + rect.bottom) * 0.5f);
		return Shared::g_fluidGlass.IsSmallGlass(static_cast<float>(rect.right - rect.left), static_cast<float>(rect.bottom - rect.top), scale);
	}

	void RedrawTopLevelWindow(uDWM::CTopLevelWindow* window, bool deepRedraw)
	{
		if (window)
		{
			if (uDWM::g_versionInfo.build >= os::build_w11_22h2)
			{
				if (const auto dwriteTextVisual = window->GetDWriteTextVisual(); dwriteTextVisual)
				{
					// update text offset
					dwriteTextVisual->SetDirtyFlags(8);
					// update text color
					dwriteTextVisual->SetDirtyFlags(0x1000);
				}
			}
			else
			{
				// update text
				window->SetDirtyFlags(0x10000u);
			}
			if (deepRedraw)
			{
				// clear extra reflection draw geometry command
				if (const auto legacyVisual = window->GetLegacyVisual(); legacyVisual)
				{
					legacyVisual->ClearInstructions();
				}
			}
			// update accent
			window->OnAccentPolicyUpdated();
			// update nc background
			window->SetDirtyFlags(0x100000u);
			// update window visuals
			window->SetDirtyFlags(0x1000000u);
			// update blur behind
			window->OnBlurBehindUpdated();
			// update system backdrop
			if (uDWM::g_versionInfo.build >= os::build_w11_21h2)
			{
				window->SetDirtyFlags(0x4000u);
			}
		}
	}

	void ApplyCornerRadiusToWindowFrames(int radius)
	{
		if (uDWM::g_versionInfo.build >= os::build_w11_24h2)
		{
			return;
		}
		if (radius == -1)
		{
			return;
		}

		for (int i = 0; i < 6; i++)
		{
			// tool window frames should always have square corners
			if (i == 4 || i == 5)
			{
				uDWM::CTopLevelWindow::GetWindowFrames()[i]->GetCornerRadius() = 0;
			}
			else
			{
				uDWM::CTopLevelWindow::GetWindowFrames()[i]->GetCornerRadius() = radius;
			}
		}
	}
}

bool GlassKernel::IsDrawGeometryCommand(UINT commandType, const DWM::span<const BYTE>* resources) noexcept
{
	return
		commandType == g_drawGeometryCommandType &&
		resources->length == sizeof(dwmcore::CDrawGeometryCommand);
}

HRESULT GlassKernel::MyResourceHelper_CreateGeometryFromHRGN(HRGN hrgn, uDWM::CRgnGeometryProxy** geometry)
{
	if (g_combinedRgn)
	{
		CombineRgn(
			g_combinedRgn.get(),
			g_combinedRgn.get(),
			hrgn,
			RGN_OR
		);
	}

	return g_ResourceHelper_CreateGeometryFromHRGN_Org(
		hrgn,
		geometry
	);
}

HRESULT GlassKernel::MyCTopLevelWindow_UpdateNCAreaBackground(uDWM::CTopLevelWindow* This)
{
	g_redirectFirstCreateRectRgnCall = true;
	g_combinedRgn.reset(CreateRectRgn(0, 0, 0, 0));
	const auto combinedRgnScope = wil::scope_exit([]
	{
		g_redirectFirstCreateRectRgnCall = std::nullopt;
		g_combinedRgn.reset();
	});
	return g_CTopLevelWindow_UpdateNCAreaBackground_Org(This);
}

HRGN WINAPI GlassKernel::MyCreateRoundRectRgn(int x1, int y1, int x2, int y2, int w, int h)
{
	if (Shared::g_roundRectRadius == -1)
	{
		return g_CreateRoundRectRgn_Org(x1, y1, x2, y2, w, h);
	}

	g_diameter = w;
	g_roundedBounds = { x1, y1, x2, y2 };

	if (uDWM::g_versionInfo.build >= os::build_w11_24h2)
	{
		g_diameter = g_window && g_window->IsToolWindow() ? 0 : Shared::g_roundRectRadius * 2;
		// windows 11 25h2 gdi bug mitigation
		if (g_diameter)
		{
			return g_CreateRoundRectRgn_Org(x1, y1, x2, y2, g_diameter, g_diameter);
		}
		else
		{
			return g_CreateRectRgn_Org(x1, y1, x2, y2);
		}
	}
	return g_CreateRoundRectRgn_Org(x1, y1, x2, y2, w, h);
}
HRGN WINAPI GlassKernel::MyCreateRectRgn(int x1, int y1, int x2, int y2)
{
	if (x1 == 0 && y1 == 0 && x2 == 0 && y2 == 0)
	{
		return g_CreateRectRgn_Org(x1, y1, x2, y2);
	}

	if (g_redirectFirstCreateRectRgnCall)
	{
		if (g_redirectFirstCreateRectRgnCall.value() == true)
		{
			g_redirectFirstCreateRectRgnCall = false;
			return MyCreateRoundRectRgn(x1, y1, x2, y2, 0, 0);
		}
	}
	else
	{
		return MyCreateRoundRectRgn(x1, y1, x2, y2, 0, 0);
	}

	return g_CreateRectRgn_Org(x1, y1, x2, y2);
}

HRGN WINAPI GlassKernel::MyExtCreateRegion(const XFORM* lpx, DWORD nCount, const RGNDATA* lpData)
{
	const auto rectangles = reinterpret_cast<LPRECT>(const_cast<RGNDATA*>(lpData)->Buffer);
	if (lpData->rdh.nCount == 4)
	{
		// impl for glass8 .layout propertie DontDeflateInactiveFrameGeometry
		const auto dpi = static_cast<LONG>(uDWM::CDesktopManager::GetInstance()->GetDPIValue());
		if (
			Shared::g_dontDeflateInactiveFrameGeometry &&
			rectangles[0].top == dpi
		)
		{
			// top
			rectangles[0].top -= dpi;
			rectangles[0].left -= dpi;
			rectangles[0].right += dpi;
			// left
			rectangles[1].left -= dpi;
			// right
			rectangles[2].right += dpi;
			// bottom
			rectangles[3].bottom += dpi;
			rectangles[3].left -= dpi;
			rectangles[3].right += dpi;
		}
	}

	// glass8: KNOWN WIN10 LIMITATION: 
	//     - due to the way how Win10 composes windows frames, 
	//       it is not possible to fully apply corner radius
	// but i fixed it
	//
	// g_roundedBounds could be empty if window is maximized
	if (lpData->rdh.nCount == 1 && g_diameter && !IsRectEmpty(&g_roundedBounds))
	{
		const auto roundedRgnScope = wil::scope_exit([] { g_diameter = 0; g_roundedBounds = {}; });
		const HRGN captionRgn = g_ExtCreateRegion_Org(lpx, nCount, lpData);
		if (!captionRgn)
		{
			return captionRgn;
		}
		const wil::unique_hrgn roundedRgn{ g_CreateRoundRectRgn_Org(g_roundedBounds.left, g_roundedBounds.top, g_roundedBounds.right, g_roundedBounds.bottom, g_diameter, g_diameter) };
		if (!roundedRgn)
		{
			return captionRgn;
		}
		CombineRgn(captionRgn, captionRgn, roundedRgn.get(), RGN_AND);

		return captionRgn;
	}
	return g_ExtCreateRegion_Org(lpx, nCount, lpData);
}

HRESULT GlassKernel::MyIDCompositionDesktopDevice_WaitForCommitCompletion([[maybe_unused]] IDCompositionDesktopDevice* This)
{
	return S_OK;
}

HRESULT GlassKernel::MyCD2DContext_DestroyDeviceResources(dwmcore::CD2DContext* This)
{
	GlassRenderer::DestroyDeviceResources(This);
	GlassIntegrity::DestroyDeviceResources(This);
	return g_CD2DContext_DestroyDeviceResources_Org(This);
}

HRESULT GlassKernel::MyCDesktopManager_ReleaseDXGIAdapter(uDWM::CDesktopManager* This)
{
	CaptionTextHandler::DestroyDeviceResources();
	return g_CDesktopManager_ReleaseDXGIAdapter_Org(This);
}

HRESULT GlassKernel::MyCGraphicsDeviceManager_ReleaseGraphicsDevice(PVOID This)
{
	CaptionTextHandler::DestroyDeviceResources();
	return g_CGraphicsDeviceManager_ReleaseGraphicsDevice_Org(This);
}

HRESULT GlassKernel::MyCTopLevelWindow_EnsureImages_Pre_W10_1903(uDWM::IDwmChannel* channel)
{
	const auto result = g_CTopLevelWindow_EnsureImages_Pre_W10_1903_Org(channel);
	ApplyCornerRadiusToWindowFrames(Shared::g_roundRectRadius);
	return result;
}
HRESULT GlassKernel::MyCTopLevelWindow_EnsureImages_At_Least_W10_1903()
{
	const auto result = g_CTopLevelWindow_EnsureImages_At_Least_W10_1903_Org();
	ApplyCornerRadiusToWindowFrames(Shared::g_roundRectRadius);
	return result;
}
float GlassKernel::MyCTopLevelWindow_GetRadiusFromCornerStyle(uDWM::CTopLevelWindow* This)
{
	const float radius = g_CTopLevelWindow_GetRadiusFromCornerStyle_Org(This);
	// Windows rounds a window by 8 logical pixels and a small one by 4. With Fluid Glass on, a window takes the glass
	// Corner radius instead, small corners in proportion, so the window and its glass have the same outline. DWM scales
	// the result by the window DPI itself. Square corners (maximized windows, DWMWCP_DONOTROUND) stay square.
	const auto& fg = Shared::g_fluidGlass;
	if (!fg.enabled || !(radius > 0.f))
	{
		return radius;
	}
	// Windows keeps rounding a window that covers its whole monitor without being maximized, such as File Explorer
	// after F11, so the desktop shows in its corners. With Fluid Glass on, such a full-screen window is square like a
	// maximized one, and its glass follows.
	if (CoversItsMonitor(This))
	{
		return 0.f;
	}
	// A tooltip or a small popup keeps the corners Windows gives it, as its glass stays plain.
	if (IsSmallWindow(This))
	{
		return radius;
	}
	return radius * (fg.radius / 8.f);
}
bool GlassKernel::HasSquareCorners(uDWM::CTopLevelWindow* window)
{
	// Windows squares the corners of a maximized or snapped window, and of one that asks for square corners. The glass
	// follows, or its round corners would show as crescents over the window's square ones. Without DWM's own answer,
	// a maximized window is the case it can still tell.
	if (!window || !Shared::g_fluidGlass.enabled)
	{
		return false;
	}
	if (window->IsWindowMaximized())
	{
		return true;
	}
	const auto getRadius = uDWM::Symbol_CTopLevelWindow_GetFloatCornerRadiusForCurrentStyle.try_get();
	// It reads the window data without checking for null.
	return getRadius && window->GetData() && !(getRadius(window) > 0.f);
}

void GlassKernel::RedrawAllTopLevelWindow(bool deepRedraw)
{
	ULONG_PTR desktopID{ 0 };
	Util::GetDesktopID(1, &desktopID);
	const auto windowList = uDWM::CDesktopManager::GetInstance()->GetWindowList()->GetWindowListForDesktop(desktopID);
	for (auto i = windowList->Blink; i != windowList; i = i->Blink)
	{
		RedrawTopLevelWindow(
			reinterpret_cast<uDWM::CWindowData*>(i)->GetWindow(),
			deepRedraw
		);
	}
}

float GlassKernel::GetBlurExpansion()
{
	if (Shared::IsTransparencyDisabled())
	{
		return 0.f;
	}
	if (Shared::g_useD3DRendering)
	{
		return CD3DGlassRealizer::GetBlurExpansion();
	}

	return CGlassRealizer::GetBlurExpansion(Shared::g_blurAmount);
}

float GlassKernel::GetColorizationOpacity(bool active, bool maximized)
{
	// Fluid Glass stays clear while a window is maximized; the Vista transition turns glass opaque black.
	if (Shared::g_fluidGlass.enabled)
	{
		maximized = false;
	}
	if (active && !maximized)
	{
		return Shared::g_colorizationOpacity;
	}
	else if (active && maximized)
	{
		return Shared::g_colorizationOpacityMaximized;
	}
	else if (!active && !maximized)
	{
		return Shared::g_colorizationOpacityInactive;
	}
	else if (!active && maximized)
	{
		return Shared::g_colorizationOpacityInactiveMaximized;
	}

	return 0.f;
}
D2D1_COLOR_F GlassKernel::GetBaseColor(bool opaque, bool maximized)
{
	if (Shared::g_fluidGlass.enabled)
	{
		maximized = false;
	}
	D2D1_COLOR_F color{};

	if (Shared::g_opaqueBlendPriority == Shared::OpaqueBlendPriority::Vista)
	{
		if (maximized)
		{
			color = Shared::g_colorizationBaseMaximized;
		}
		else if (opaque)
		{
			color = Shared::g_colorizationBaseOpaque;
		}
		else
		{
			color = Shared::g_colorizationBaseTransparent;
		}
	}
	else
	{
		if (opaque)
		{
			color = Shared::g_colorizationBaseOpaque;
		}
		else if (maximized)
		{
			color = Shared::g_colorizationBaseMaximized;
		}
		else
		{
			color = Shared::g_colorizationBaseTransparent;
		}
	}

	return color;
}
namespace
{
	// The material brush carries a small window token. No accessibility calls on the render path.
	// Bit 15 of the marker would push the encoded alpha above 1.0, and bit 14 marks square glass, so slots take bits 6 to 13.
	std::atomic<HWND> s_paneWindows[256]{};
	std::atomic<HWND> s_pillWindows[16]{};
	SRWLOCK s_paneLock = SRWLOCK_INIT;
}
unsigned GlassKernel::PillSlot(const uDWM::CWindowData* data)
{
	if (!data) return 0;
	const HWND window = data->GetHwnd();
	if (!window) return 0;
	AcquireSRWLockExclusive(&s_paneLock);
	auto unlock = wil::scope_exit([] { ReleaseSRWLockExclusive(&s_paneLock); });
	unsigned freeSlot = 0;
	// Reserve slots 240..254 in PaneSlot() for taskbar pills and StartGlass (15 slots).
	for (unsigned i = 1; i < ARRAYSIZE(s_pillWindows); ++i)
	{
		const HWND old = s_pillWindows[i].load(std::memory_order_relaxed);
		if (old == window) return 239u + i;
		if (!old) { if (!freeSlot) freeSlot = i; break; }
		if (!freeSlot && !IsWindow(old)) freeSlot = i;
	}
	if (freeSlot) s_pillWindows[freeSlot].store(window);
	return freeSlot ? (239u + freeSlot) : 0u;
}
D2D1_VECTOR_4F GlassKernel::ReadPillWave(unsigned slot)
{
	if (slot < 240u || slot >= 240u + ARRAYSIZE(s_pillWindows) - 1u) return {};
	const auto window = s_pillWindows[slot - 239u].load();
	if (!window) return {};
	const auto packed = static_cast<std::uint64_t>(reinterpret_cast<ULONG_PTR>(GetPropW(window, PillWave::Property)));
	if (!packed) return {};
	const auto s = PillWave::Unpack(packed);
	if (s.kind == PillWave::None) return {};
	return { static_cast<float>(s.kind), s.phase, s.anchorX, s.topPad };
}
unsigned GlassKernel::ExplorerPaneSlot(const uDWM::CWindowData* data)
{
	const bool trackPane = Shared::g_fluidGlass.explorerClearPane && Shared::g_fluidGlass.shadowLift;
	if (!data || (!trackPane && !Shared::g_explorerGlint)) return 0;
	const HWND window = data->GetHwnd();
	wchar_t name[32]{};
	if (!window || !GetClassNameW(window, name, ARRAYSIZE(name)) || wcscmp(name, L"CabinetWClass")) return 0;
	// A glint only needs the window class. Reserve the final token for this case.
	if (!trackPane || !IsLightWindow(data)) return ARRAYSIZE(s_paneWindows) - 1;
	AcquireSRWLockExclusive(&s_paneLock);
	auto unlock = wil::scope_exit([] { ReleaseSRWLockExclusive(&s_paneLock); });
	unsigned freeSlot = 0;
	for (unsigned i = 1; i < 240u; ++i)
	{
		const HWND old = s_paneWindows[i].load(std::memory_order_relaxed);
		if (old == window) return i;
		if (!old) { if (!freeSlot) freeSlot = i; break; }
		if (!freeSlot && !IsWindow(old)) freeSlot = i;
	}
	if (freeSlot) s_paneWindows[freeSlot].store(window);
	return freeSlot;
}
D2D1_VECTOR_4F GlassKernel::ReadExplorerPane(unsigned slot)
{
	if (!slot || slot >= 240u || !Shared::g_fluidGlass.explorerClearPane || !Shared::g_fluidGlass.shadowLift) return {};
	const auto window = s_paneWindows[slot].load();
	if (!window) return {};
	const auto packed = static_cast<std::uint32_t>(reinterpret_cast<ULONG_PTR>(GetPropW(window, ExplorerPane::Property)));
	const auto r = ExplorerPane::Unpack(packed);
	return { r.left, r.top, r.right, r.bottom };
}
bool GlassKernel::IsLightWindow(const uDWM::CWindowData* data)
{
	return Shared::g_appsUseLightTheme && !(data && data->UsesDarkModeColors());
}
// File Explorer draws its own halo, outline and text colours on the glass, so with Clear glass for File Explorer its
// light windows can skip the white lift. Other apps and the shell (Start) keep it, because their dark text has no halo.
bool GlassKernel::IsClearLightWindow(const uDWM::CWindowData* data)
{
	if (!Shared::g_fluidGlass.clearLight || !data || !data->GetHwnd())
	{
		return false;
	}
	WCHAR className[16]{};
	return GetClassNameW(data->GetHwnd(), className, ARRAYSIZE(className)) && !wcscmp(className, L"CabinetWClass");
}
float GlassKernel::GetLightLift(bool light, bool clear)
{
	return light ? (clear ? 0.f : Shared::g_fluidGlass.lightTint) : 0.f;
}
D2D1_COLOR_F GlassKernel::GetSourceColor(bool active, bool light, bool clear)
{
	if (Shared::g_type == Shared::GlassType::Blur)
	{
		const auto color = GlassEngine::ForLightWindow(active ? Shared::g_color : Shared::g_colorInactive, GetLightLift(light, clear));
		return
		{
			color.r,
			color.g,
			color.b,
			active ? Shared::g_glassOpacity : Shared::g_glassOpacityInactive
		};
	}
	else if (Shared::g_type == Shared::GlassType::Aero)
	{
		const auto color = GlassEngine::ForLightWindow(Shared::g_color, GetLightLift(light, clear));
		return
		{
			color.r,
			color.g,
			color.b,
			1.f
		};
	}

	return {};
}

D2D1_COLOR_F GlassKernel::CRealizedGlassColorizationParameters::GetEffectivescRGBBlendColor(float sdrBoost) const
{
	const auto scRGBColor = Color::sRGBToscRGB(color, 0.f);
	const auto scRGBAfterglow = Color::sRGBToscRGB(afterglow, 0.f);

	if (Shared::g_type == Shared::GlassType::Aero)
	{
		// dwmcore!CCapturedGlassColorizationParameters::GetEffectivescRGBBlendColor (Windows 7)
		D2D1_COLOR_F effectiveBlendColor = {};
		if (Shared::IsGlassFullyOpaque(0.f, blurBalance, afterglowBalance))
		{
			effectiveBlendColor.r = scRGBColor.r * colorBalance;
			effectiveBlendColor.g = scRGBColor.g * colorBalance;
			effectiveBlendColor.b = scRGBColor.b * colorBalance;
			effectiveBlendColor.a = 1.f;
		}
		else
		{
			const auto alpha = std::max(1.f - blurBalance, 0.1f);
			effectiveBlendColor =
			{
				std::clamp(scRGBColor.r * colorBalance + scRGBAfterglow.r * afterglowBalance * 0.6f, 0.f, 1.f),
				std::clamp(scRGBColor.g * colorBalance + scRGBAfterglow.g * afterglowBalance * 0.6f, 0.f, 1.f),
				std::clamp(scRGBColor.b * colorBalance + scRGBAfterglow.b * afterglowBalance * 0.6f, 0.f, 1.f),
				alpha
			};
		}

		if (sdrBoost > 1.f)
		{
			effectiveBlendColor.r *= sdrBoost;
			effectiveBlendColor.g *= sdrBoost;
			effectiveBlendColor.b *= sdrBoost;
		}
		return effectiveBlendColor;
	}

	if (sdrBoost > 1.f)
	{
		return D2D1::ColorF(
			scRGBColor.r * sdrBoost,
			scRGBColor.g * sdrBoost,
			scRGBColor.b * sdrBoost,
			scRGBColor.a
		);
	}
	return scRGBColor;
}
GlassKernel::CRealizedGlassColorizationParameters GlassKernel::RealizeWindowColorization(
	const D2D1_COLOR_F& baseColor,
	const D2D1_COLOR_F& srcColor,
	float colorizationOpacity,
	bool opaque,
	bool livePreview,
	bool light,
	bool clear
)
{
	CRealizedGlassColorizationParameters parameters{};

	if (Shared::g_type == Shared::GlassType::Blur)
	{
		parameters.color = srcColor;
		parameters.color.a *= colorizationOpacity;

		parameters.color.r = (1.f - parameters.color.a) * baseColor.r * baseColor.a + parameters.color.r * parameters.color.a;
		parameters.color.g = (1.f - parameters.color.a) * baseColor.g * baseColor.a + parameters.color.g * parameters.color.a;
		parameters.color.b = (1.f - parameters.color.a) * baseColor.b * baseColor.a + parameters.color.b * parameters.color.a;
		parameters.color.a = (1.f - parameters.color.a) * baseColor.a + parameters.color.a;
		if (parameters.color.a)
		{
			parameters.color.r /= parameters.color.a;
			parameters.color.g /= parameters.color.a;
			parameters.color.b /= parameters.color.a;
		}
	}
	else if (Shared::g_type == Shared::GlassType::Aero)
	{
		// uDWM!CGlassColorizationParameters::AdjustWindowColorization (Windows 7)
		parameters.afterglowBalance = Shared::g_afterglowBalance * (1.f - baseColor.a);
		parameters.blurBalance = Shared::g_blurBalance * (1.f - baseColor.a);

		parameters.afterglow = GlassEngine::ForLightWindow(Shared::g_afterglow, GetLightLift(light, clear));
		parameters.color = srcColor;

		float colorBalance = Shared::g_colorBalance * colorizationOpacity;

		parameters.color.r = (1.f - colorBalance) * baseColor.r * baseColor.a + parameters.color.r * colorBalance;
		parameters.color.g = (1.f - colorBalance) * baseColor.g * baseColor.a + parameters.color.g * colorBalance;
		parameters.color.b = (1.f - colorBalance) * baseColor.b * baseColor.a + parameters.color.b * colorBalance;
		parameters.color.a = (1.f - colorBalance) * baseColor.a + parameters.color.a * colorBalance;
		if (parameters.color.a)
		{
			parameters.color.r /= parameters.color.a;
			parameters.color.g /= parameters.color.a;
			parameters.color.b /= parameters.color.a;
		}

		if (opaque)
		{
			parameters.blurBalance = 0.f;
		}
		else if (!livePreview)
		{
			parameters.blurBalance = 1.f - (1.f - parameters.blurBalance) * colorizationOpacity;
		}

		parameters.colorBalance = parameters.color.a;
	}

	return parameters;
}

float GlassKernel::GetAdjustedReflectionIntensity(bool active, bool maximized)
{
	if (Shared::g_fluidGlass.enabled)
	{
		maximized = false;
	}
	float baseOpacity = 0.f;

	if (active && !maximized)
	{
		baseOpacity = Shared::g_reflectionOpacity;
	}
	else if (active && maximized)
	{
		baseOpacity = Shared::g_reflectionOpacityMaximized;
	}
	else if (!active && !maximized)
	{
		baseOpacity = Shared::g_reflectionOpacityInactive;
	}
	else if (!active && maximized)
	{
		baseOpacity = Shared::g_reflectionOpacityInactiveMaximized;
	}

	return std::clamp(baseOpacity * Shared::g_reflectionIntensity / 0.5f, 0.f, 1.f);
}

void GlassKernel::Update(GlassEngine::UpdateType type)
{
	if (type & GlassEngine::UpdateType::Theme)
	{
		Shared::g_textGlowMode = GlassEngine::GetDwordFromRegistry(L"TextGlowMode", 1);

		WCHAR reflectionTexturePath[MAX_PATH]{};
		GlassEngine::GetStringFromRegistry(L"CustomThemeReflection", reflectionTexturePath);
		PathUnquoteSpacesW(reflectionTexturePath);
		Shared::g_reflectionTexturePath.assign(reflectionTexturePath);
	}
	if (type & (GlassEngine::UpdateType::Framework | GlassEngine::UpdateType::Backdrop))
	{
		Shared::g_disableOnBattery = static_cast<bool>(
			GlassEngine::GetDwordFromRegistry(
				L"DisableGlassOnBattery",
				1
			)
		);
		Shared::g_energySaverActive = Util::IsEnergySaverEnabled();
	}
	if (type & GlassEngine::UpdateType::Backdrop)
	{
		Shared::g_type = static_cast<Shared::GlassType>(std::clamp(GlassEngine::GetDwordFromRegistry(L"GlassType", 0), 0ul, 1ul));
		Shared::g_transparencyEnabled = GlassEngine::GetPersonalizeKey() ? Util::IsTransparencyEnabled(GlassEngine::GetPersonalizeKey()) : true;

		DWORD value = 0;
		Shared::g_reflectionIntensity = std::clamp(static_cast<float>(GlassEngine::GetDwordFromRegistry(L"ColorizationGlassReflectionIntensity")) / 100.f, 0.f, 1.f);

		Shared::g_reflectionParallaxIntensity = std::clamp(static_cast<float>(GlassEngine::GetDwordFromRegistry(L"ColorizationGlassReflectionParallaxIntensity", 13)) / 100.f, 0.f, 1.f);
		Shared::g_reflectionPolicy = static_cast<Shared::ReflectionPolicy>(GlassEngine::GetDwordFromRegistry(L"ColorizationGlassReflectionPolicy", 0xFFFFFFFF));
		Shared::g_blurAmount = BlurSettings::DecodeBlurAmount(GlassEngine::GetDwordFromRegistry(L"BlurDeviation", BlurSettings::DefaultEncodedDeviation));
		Shared::g_blurOptimization = static_cast<D2D1_GAUSSIANBLUR_OPTIMIZATION>(std::clamp(GlassEngine::GetDwordFromRegistry(L"BlurOptimization", 0), 0ul, 2ul));
		Shared::g_roundRectRadius = static_cast<int>(GlassEngine::GetDwordFromRegistry(L"RoundRectRadius"));
		ApplyCornerRadiusToWindowFrames(Shared::g_roundRectRadius);
		
		value = GlassEngine::GetOverridableDwordFromRegistry(L"ColorizationColor", L"ColorizationColorOverride", 0xFFFFFFFF);
		Shared::g_color = Color::FromArgb(value);
		Shared::g_colorInactive = Color::FromArgb(GlassEngine::GetDwordFromRegistry(L"ColorizationColorInactive", value));
		// The Windows theme switch sends ImmersiveColorSet, which rereads this.
		Shared::g_appsUseLightTheme = GlassEngine::AppsUseLightTheme();
		Shared::g_systemUsesLightTheme = GlassEngine::SystemUsesLightTheme();

		value = GlassEngine::GetDwordFromRegistry(L"ColorizationOpaqueBlendPriority", 0xFFFFFFFF);
		Shared::g_opaqueBlend = static_cast<int>(GlassEngine::GetDwordFromRegistry(L"ColorizationOpaqueBlend"));
		if (value == 0xFFFFFFFF)
		{
			if (Shared::g_type == Shared::GlassType::Blur)
			{
				value = 0;
			}
			else if (Shared::g_type == Shared::GlassType::Aero)
			{
				value = 1;
			}
		}
		Shared::g_opaqueBlendPriority = static_cast<Shared::OpaqueBlendPriority>(std::clamp(value, 0ul, 1ul));

		Shared::g_useD3DRendering = static_cast<bool>(GlassEngine::GetDwordFromRegistry(L"UseDirect3DRendering", 0));

		// Fluid Glass values are DWORDs holding the value times 100; the light angle is offset by 360 degrees.
		const auto fgValue = [](PCWSTR name, float defaultValue) noexcept
		{
			return static_cast<float>(GlassEngine::GetDwordFromRegistry(name, static_cast<DWORD>(std::lround(defaultValue * 100.f)))) / 100.f;
		};
		auto& fg = Shared::g_fluidGlass;
		fg.enabled = GlassEngine::GetDwordFromRegistry(L"FluidGlass", 0) != 0;
		fg.ior = std::clamp(fgValue(L"FluidGlassIor", 1.5f), 1.f, 3.f);
		fg.bezel = std::clamp(fgValue(L"FluidGlassBezel", 26.f), 1.f, 400.f);
		fg.thickness = std::clamp(fgValue(L"FluidGlassThickness", 26.f), 0.f, 400.f);
		fg.gap = std::clamp(fgValue(L"FluidGlassGap", 0.f), 0.f, 400.f);
		fg.scale = std::clamp(fgValue(L"FluidGlassScale", 1.f), 0.f, 5.f);
		fg.chroma = std::clamp(fgValue(L"FluidGlassChroma", 0.03f), 0.f, 0.5f);
		fg.saturation = std::clamp(fgValue(L"FluidGlassSaturation", 1.4f), 0.f, 4.f);
		fg.readability = std::clamp(fgValue(L"FluidGlassReadability", 0.5f), 0.f, 1.f);
		// Light windows have their own, stronger default: glass over a dark wallpaper stayed a dull grey at the dark
		// mode strength.
		fg.readabilityLight = std::clamp(fgValue(L"FluidGlassReadabilityLight", 0.8f), 0.f, 1.f);
		fg.rim = std::clamp(fgValue(L"FluidGlassRim", 1.f), 0.f, 5.f);
		fg.shine = std::clamp(fgValue(L"FluidGlassShine", 2.f), 0.1f, 16.f);
		fg.lightDegrees = fgValue(L"FluidGlassLight", 360.f - 135.f) - 360.f;
		fg.radius = std::clamp(fgValue(L"FluidGlassRadius", 8.f), 0.f, 200.f);
		fg.pillRadius = std::clamp(fgValue(L"FluidGlassPillRadius", 1000.f), 0.f, 1000.f);
		fg.profile = std::min(GlassEngine::GetDwordFromRegistry(L"FluidGlassProfile", 0), 20ul);
		fg.clarity = std::clamp(fgValue(L"FluidGlassClarity", 0.75f), 0.f, 1.f);
		fg.softness = std::clamp(fgValue(L"FluidGlassSoftness", 1.5f), 0.f, 20.f);
		fg.clearLight = GlassEngine::GetDwordFromRegistry(L"FluidGlassClearLight", 0) != 0;
		fg.lightTint = std::clamp(fgValue(L"FluidGlassLightTint", 0.9f), 0.f, 0.9f);
		fg.grain = std::clamp(fgValue(L"FluidGlassGrain", 0.f), 0.f, 1.f);
		fg.grainLight = std::clamp(fgValue(L"FluidGlassGrainLight", 0.f), 0.f, 1.f);
		Shared::g_explorerGlint = GlassEngine::GetDwordFromRegistry(L"FluidGlassExplorerGlint", 0) != 0;
		Shared::g_realisticGlass = GlassEngine::GetDwordFromRegistry(L"FluidGlassRealistic", 1) != 0;
		Shared::g_realisticGreen = std::clamp(fgValue(L"FluidGlassRealisticGreen", 1.f), 0.f, 1.f);
		fg.explorerClearPane = GlassEngine::GetDwordFromRegistry(L"FluidGlassExplorerClearPane", 0) != 0;
		fg.shadowLift = GlassEngine::GetDwordFromRegistry(L"FluidGlassShadowLift", 0) != 0;
		// The optics run in logical pixels (LgK in Blur.Common.hlsli). DWM keeps the system scale factor, 1 at 96 DPI.
		// Anything that cannot be a Windows scale (100% to 500%) keeps 1, which is the old behaviour.
		{
			const auto desktopManager = uDWM::CDesktopManager::s_pDesktopManagerInstance ? *uDWM::CDesktopManager::s_pDesktopManagerInstance : nullptr;
			const double dpiScale = desktopManager ? desktopManager->GetDPIValue() : 1.0;
			fg.dpiScale = dpiScale >= 1.0 && dpiScale <= 5.0 ? static_cast<float>(dpiScale) : 1.f;
		}
		Shared::RefreshMonitorScales(true);
		Shared::g_taskbarGlass = TaskbarGlass::Load([](PCWSTR name, DWORD fallback) {
			return GlassEngine::GetDwordFromRegistry(name, fallback);
		});
	}
}

void GlassKernel::Startup()
{
	if (!g_drawGeometryCommandType)
	{
		switch (dwmcore::g_versionInfo.build)
		{
		case os::build_w10_1809:
		{
			g_drawGeometryCommandType = 460;
			break;
		}
		case os::build_w10_1903:
		{
			g_drawGeometryCommandType = 535;
			break;
		}
		case os::build_w10_2004:
		{
			g_drawGeometryCommandType = 461;
			break;
		}
		case os::build_w11_21h2:
		{
			g_drawGeometryCommandType = 456;
			break;
		}
		case os::build_w11_22h2:
		{
			g_drawGeometryCommandType = 444;
			break;
		}
		// Microsoft has been changing things so frequently since 24H2 that
		// the command types can be completely different under the same build number,
		// they are absolutely insane
		case os::build_w11_24h2:
		{
			break;
		}
		default:
			break;
		}
	}
	if (!g_drawGeometryCommandType)
	{
		auto CRenderDataBuilder_DrawGeometry_Instructions = static_cast<UCHAR*>(
			dwmcore::Symbol_CRenderDataBuilder_DrawGeometry.get()
		);

		UCHAR g_movDrawGeometryCommandType_Instructions[]
		{
			// mov dword ptr [rdx+rcx+4], ???
			0xC7, 0x44, 0x0A, 0x04, // 0x00, 0x00, 0x00, 0x00
		};
		auto i = 128;
		do
		{
			if (
				memcmp(
					CRenderDataBuilder_DrawGeometry_Instructions,
					g_movDrawGeometryCommandType_Instructions,
					sizeof(g_movDrawGeometryCommandType_Instructions)
				) == 0
			)
			{
				g_drawGeometryCommandType = *reinterpret_cast<UINT*>(CRenderDataBuilder_DrawGeometry_Instructions + sizeof(g_movDrawGeometryCommandType_Instructions));
				break;
			}

			CRenderDataBuilder_DrawGeometry_Instructions += 1;
			i--;
		} while (i);
	}

	winrt::com_ptr<IDCompositionDesktopDevice> dcompDevice{ nullptr };
	FAIL_FAST_IF_FAILED_MSG(uDWM::CDesktopManager::GetInstance()->GetInteropCompositorDCompDevicePartner()->QueryInterface(dcompDevice.put()), "Unable to obtain IDCompositionDesktopDevice");
	g_IDCompositionDesktopDevice_WaitForCommitCompletion_Org_Address = reinterpret_cast<decltype(g_IDCompositionDesktopDevice_WaitForCommitCompletion_Org_Address)>(&(HookHelper::get_vftable_from(dcompDevice.get())[4]));
	g_IDCompositionDesktopDevice_WaitForCommitCompletion_Hook.Prepare(
		g_IDCompositionDesktopDevice_WaitForCommitCompletion_Org_Address,
		&g_IDCompositionDesktopDevice_WaitForCommitCompletion_Org
	);
	HookHelper::GetCurrentHookTransaction().Apply(g_IDCompositionDesktopDevice_WaitForCommitCompletion_Hook);

	const auto build_before_w11_24h2 = uDWM::g_versionInfo.build < os::build_w11_24h2;
	const auto build_before_server_2022 = uDWM::g_versionInfo.build < os::build_server_2022;
	g_CreateRoundRectRgn_Org = CreateRoundRectRgn;
	FAIL_FAST_IF_FAILED(g_gdiImportHooks.Prepare(
		uDWM::g_moduleHandle,
		std::initializer_list<HookHelper::ImportDllDetourInfo>
		{
			{
				"gdi32.dll",
				std::initializer_list<HookHelper::ImportFunctionDetourInfo>
				{
					HookHelper::MakeImportDetour<&MyCreateRoundRectRgn>("CreateRoundRectRgn", &g_CreateRoundRectRgn_Org, build_before_w11_24h2),
					HookHelper::MakeImportDetour<&MyCreateRectRgn>("CreateRectRgn", &g_CreateRectRgn_Org, !build_before_w11_24h2),
					HookHelper::MakeImportDetour<&MyExtCreateRegion>("ExtCreateRegion", &g_ExtCreateRegion_Org)
				}
			}
		}
	));
	HookHelper::GetCurrentHookTransaction().Apply(g_gdiImportHooks);

	const auto build_before_w10_1903 = uDWM::g_versionInfo.build < os::build_w10_1903;
	HookHelper::ApplyInlineHooks(
		std::initializer_list<HookHelper::DetourInfo>
		{
			{ &g_CTopLevelWindow_UpdateNCAreaBackground_Org },
			{ &g_ResourceHelper_CreateGeometryFromHRGN_Org },
			{ &g_CD2DContext_DestroyDeviceResources_Org },
			{ &g_CDesktopManager_ReleaseDXGIAdapter_Org, build_before_server_2022 },
			{ &g_CGraphicsDeviceManager_ReleaseGraphicsDevice_Org, !build_before_server_2022 },
			{ &g_CTopLevelWindow_EnsureImages_Pre_W10_1903_Org, build_before_w10_1903 },
			{ &g_CTopLevelWindow_EnsureImages_At_Least_W10_1903_Org, build_before_w11_24h2 && !build_before_w10_1903 },
			{ &g_CTopLevelWindow_GetRadiusFromCornerStyle_Org, static_cast<bool>(g_CTopLevelWindow_GetRadiusFromCornerStyle_Org) }
		}
	);
}

void GlassKernel::Shutdown()
{
	const auto build_before_w10_1903 = uDWM::g_versionInfo.build < os::build_w10_1903;
	const auto build_before_w11_24h2 = uDWM::g_versionInfo.build < os::build_w11_24h2;
	const auto build_before_server_2022 = uDWM::g_versionInfo.build < os::build_server_2022;
	HookHelper::ApplyInlineHooks(
		std::initializer_list<HookHelper::DetourInfo>
		{
			{ &g_CTopLevelWindow_UpdateNCAreaBackground_Org },
			{ &g_ResourceHelper_CreateGeometryFromHRGN_Org },
			{ &g_CD2DContext_DestroyDeviceResources_Org },
			{ &g_CDesktopManager_ReleaseDXGIAdapter_Org, build_before_server_2022 },
			{ &g_CGraphicsDeviceManager_ReleaseGraphicsDevice_Org, !build_before_server_2022 },
			{ &g_CTopLevelWindow_EnsureImages_Pre_W10_1903_Org, build_before_w10_1903 },
			{ &g_CTopLevelWindow_EnsureImages_At_Least_W10_1903_Org, build_before_w11_24h2 && !build_before_w10_1903 },
			{ &g_CTopLevelWindow_GetRadiusFromCornerStyle_Org, static_cast<bool>(g_CTopLevelWindow_GetRadiusFromCornerStyle_Org) }
		}
	);

	HookHelper::GetCurrentHookTransaction().Apply(g_gdiImportHooks);

	HookHelper::GetCurrentHookTransaction().Apply(g_IDCompositionDesktopDevice_WaitForCommitCompletion_Hook);
	
}

void GlassKernel::Cleanup()
{
	g_combinedRgn.reset();
	ApplyCornerRadiusToWindowFrames(0);
	GlassReflectionBrush::RemoveAll();
	GlassEffectBrush::RemoveAll();
}
