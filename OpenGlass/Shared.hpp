#pragma once
#include "framework.hpp"
#include "cpprt.hpp"
#include "DwmSettings.hpp"
#include "TaskbarGlass.hpp"


namespace OpenGlass::Shared
{
	inline bool g_energySaverActive{ false };
	inline bool g_transparencyEnabled{ true };

	inline enum class GlassType : UINT
	{
		Blur,
		Aero,

		Invalid = 0xFFFFFFFF
	} g_type{ 0 };
	inline enum ReflectionPolicy : UINT
	{
		NonClient = 1 << 0,
		LivePreview = 1 << 2,
		AnimatedGlassSheet = 1 << 3,
	} g_reflectionPolicy{ 0 };

	inline bool g_disableOnBattery{ true };
	inline bool g_overrideAccent{ false };
	inline bool g_disableModernBorders{ false };
	inline int g_roundRectRadius{};
	inline float g_blurAmount{};
	inline D2D1_GAUSSIANBLUR_OPTIMIZATION g_blurOptimization{};
	inline float g_glassOpacity{};
	inline float g_glassOpacityInactive{};
	inline bool g_useD3DRendering{};
	// Fluid Glass parameters for the Direct3D renderer. Lengths are in back-buffer pixels.
	inline struct FluidGlassSettings
	{
		bool enabled{ false };
		float ior{ 1.5f }, bezel{ 26.f }, thickness{ 26.f }, gap{ 0.f }, scale{ 1.f };
		float chroma{ 0.03f }, saturation{ 1.4f }, readability{ 0.5f }, readabilityLight{ 0.8f };
		float rim{ 1.f }, shine{ 2.f }, lightDegrees{ -135.f }, radius{ 8.f };
		float pillRadius{ 1000.f };	// corners of pill-marked glass (the floating taskbar); beyond half its height it is fully round
		float clarity{ 0.75f }, softness{ 1.5f };
		UINT profile{ 0 };
		bool clearLight{ false };	// light File Explorer windows keep the glass colour of dark ones, without the milky white lift
		float lightTint{ 0.9f };	// how far the glass of other light windows is lifted toward white, 0 to 0.9
		float grain{ 0.f };		// strength of the static noise over the glass, 0 to 1
		float grainLight{ 0.f };	// the same for windows in light mode
		bool explorerClearPane{ false };
		bool shadowLift{ false };	// light mode readability lifts only dark backdrops, tinted toward the wallpaper
		// Physical pixels per logical pixel, the system DPI / 96. The settings above are logical pixels, as at 100% scale.
		// A monitor can have a scale of its own (GetMonitorScale below). This one stands in until the monitors are read.
		float dpiScale{ 1.f };
		// A tooltip or a small popup: under 60 logical pixels on its short side and 640 on its long one. Its glass stays
		// plain, without refraction or rim, and the window keeps the corners Windows gives it. Fluid Glass turned a 25 px
		// tooltip into a pill with a bright rim. Width and height are physical pixels, monitorScale is the scale of the
		// monitor the glass is on.
		bool IsSmallGlass(float width, float height, float monitorScale) const
		{
			const float shortSide = width < height ? width : height;
			const float longSide = width < height ? height : width;
			return shortSide < 60.f * monitorScale && longSide < 640.f * monitorScale;
		}
	} g_fluidGlass{};
	// Each monitor can have its own scale, 150% on a laptop panel and 100% on an external screen for one. The glass
	// takes the scale of the monitor it is drawn on, and the band DWM redraws around a change takes the largest. Points
	// are physical desktop pixels. Until RefreshMonitorScales has read the monitors, both give g_fluidGlass.dpiScale.
	// RefreshMonitorScales asks Windows, so it runs where DWM already asks about windows and monitors, never while
	// the glass is drawn. The other two only read what it stored.
	void RefreshMonitorScales(bool force);
	float GetMonitorScale(float x, float y);
	float GetLargestMonitorScale();
	inline bool g_explorerGlint{};
	// Realistic glass: the green of the glass toward its edge, the Fresnel reflection and slow swells, on every shape.
	inline bool g_realisticGlass{ true };
	// How much of that green realistic glass takes, 0 to 1. 0 keeps the reflection and the swells without the green.
	inline float g_realisticGreen{ 1.f };
	inline TaskbarGlass::Settings g_taskbarGlass{};
	// Window droplets (FluidGlassWindowDroplet). WindowMotionHandler draws them and CustomThemeAtlasLoader keeps DWM's
	// own animation running under them, so both take the lengths from here. FluidGlassWindowDropletMs is the open; the
	// others keep the proportions approved in the live preview: open 500, close 515, minimize 545, restore 515.
	// The default open is 400 ms (close and restore 412, minimize 436).
	// animationType is CTopLevelWindow3D::WindowAnimationType: 1 open, 3 minimize, 5 restore, 6 close.
	constexpr DWORD c_windowDropletDefaultMs{ 400 };
	inline DWORD GetWindowDropletMs(int animationType, DWORD openMs) noexcept
	{
		DWORD share{ 500 };
		if (animationType == 3)
		{
			share = 545;
		}
		else if (animationType == 5 || animationType == 6)
		{
			share = 515;
		}
		return static_cast<DWORD>((static_cast<ULONGLONG>(openMs) * share + 250) / 500);
	}

	inline D2D1_COLOR_F g_color{};
	inline D2D1_COLOR_F g_colorInactive{};
	// Apps in light mode: glass behind a window that did not ask for dark mode turns light (GlassKernel::IsLightWindow).
	inline bool g_appsUseLightTheme{ false };
	// Windows in light mode: the taskbar and Start draw dark text by this one, not by the apps' mode.
	inline bool g_systemUsesLightTheme{ false };

	// vista: 1.f
	// w7: 1.f
	inline float g_colorizationOpacity{};
	// vista: 0.55f
	// w7: 0.4f
	inline float g_colorizationOpacityInactive{};
	// vista: 0.75f
	// w7: 1.f
	inline float g_colorizationOpacityMaximized{};
	// vista: 0.75f
	// w7: 0.4f
	inline float g_colorizationOpacityInactiveMaximized{};

	inline float g_glowOpacity{};
	inline float g_glowOpacityInactive{};
	inline float g_glowOpacityMaximized{};
	inline float g_glowOpacityInactiveMaximized{};

	inline enum OpaqueBlendPriority : UINT
	{
		Vista,
		Win7
	} g_opaqueBlendPriority{ 0 };
	inline bool g_opaqueBlend{};
	inline D2D1_COLOR_F g_colorizationBaseTransparent{};
	inline D2D1_COLOR_F g_colorizationBaseOpaque{};
	inline D2D1_COLOR_F g_colorizationBaseMaximized{};

	inline float g_colorBalance{};
	inline float g_afterglowBalance{};
	inline float g_blurBalance{};
	inline D2D1_COLOR_F g_afterglow{};

	inline BITMAPINFO g_textGlowBitmapInfo{};
	inline PVOID g_textGlowBitmapPixels{};
	inline wil::unique_hbitmap g_textGlowBitmap{};
	inline int g_textGlowMode{};
	inline bool g_dontDeflateInactiveFrameGeometry{ true };
	inline std::optional<LONG> g_captionHeight{};

	inline float g_reflectionIntensity{};
	inline float g_reflectionOpacity{};
	inline float g_reflectionOpacityInactive{};
	inline float g_reflectionOpacityMaximized{};
	inline float g_reflectionOpacityInactiveMaximized{};

	inline float g_reflectionParallaxIntensity{};
	inline std::wstring g_reflectionTexturePath{};

	inline float g_materialIntensity{};
	inline std::wstring g_materialTexturePath{};

	enum DisabledHooks : UINT
	{
		DisabledHooks_CaptionTextHandler,
		DisabledHooks_AccentOverrider,
		DisabledHooks_GlassFrameHandler,
		DisabledHooks_GlassReflectionHandler,
		DisabledHooks_CaptionMetricsTweaker,
	};
	inline std::bitset<8> g_disabledHooks{};

	FORCEINLINE bool IsTransparencyDisabled()
	{
		return DwmSettings::IsTransparencyDisabled(g_opaqueBlend, g_transparencyEnabled, g_energySaverActive, g_disableOnBattery);
	}
	FORCEINLINE bool IsGlassFullyOpaque(
		float alpha,
		float blurBalance,
		float afterglowBalance
	)
	{
		if (
			g_type == GlassType::Blur &&
			alpha == 1.f
		)
		{
			return true;
		}
		// uDWM!CCapturedGlassColorizationParameters::IsGlassFullyOpaque (Windows 7)
		if (
			g_type == GlassType::Aero &&
			blurBalance == 0.f &&
			afterglowBalance == 0.f
		)
		{
			return true;
		}

		return false;
	}
}
