#pragma once
#include "framework.hpp"
#include "cpprt.hpp"
#include "GlassEngine.hpp"
#include "Shared.hpp"

namespace OpenGlass::GlassKernel
{
	bool IsDrawGeometryCommand(UINT commandType, const DWM::span<const BYTE>* resources) noexcept;

	inline const uDWM::CTopLevelWindow* g_window{ nullptr };
	inline RECT g_roundedBounds{};
	inline int g_diameter{ 0 };
	inline std::optional<bool> g_redirectFirstCreateRectRgnCall{};
	inline wil::unique_hrgn g_combinedRgn{};

	// Window motion anchor (WindowMotionHandler). It has its own pattern, 0x3F00ss03 with the slot in bits 8-15, so no
	// glass path takes it for a frame marker. The value stays near 0.5: the brush is never opaque and never occludes.
	inline float MotionMarkerToFloat(unsigned slot) noexcept
	{
		const DWORD value = 0x3F000003u | ((slot & 255u) << 8);
		return *reinterpret_cast<float const*>(&value);
	}
	inline bool IsMotionMarker(float alpha, unsigned& slot) noexcept
	{
		const DWORD value = *reinterpret_cast<DWORD const*>(&alpha);
		if ((value & 0xFFFF00FFu) != 0x3F000003u)
		{
			return false;
		}
		slot = (value >> 8) & 255u;
		return true;
	}

	class AlphaChannelReinterpreter
	{
		std::bitset<16> m_flag{};
	public:
		bool GetIsValid() const
		{
			return m_flag.test(0);
		}
		bool GetIsActive() const
		{
			return m_flag.test(1);
		}
		bool GetIsMaximized() const
		{
			return m_flag.test(2);
		}
		void SetIsActive(bool value)
		{
			m_flag.set(1, value);
		}
		void SetIsMaximized(bool value)
		{
			m_flag.set(2, value);
		}
		// A pill: the glass is cut to its outline, rounded by half its height.
		bool GetIsPill() const
		{
			return m_flag.test(3);
		}
		void SetIsPill(bool value)
		{
			m_flag.set(3, value);
		}
		// Light glass: the window draws dark text (GlassKernel::IsLightWindow).
		bool GetIsLight() const
		{
			return m_flag.test(4);
		}
		void SetIsLight(bool value)
		{
			m_flag.set(4, value);
		}
		// Clear light glass: a light File Explorer window without the white lift (GlassKernel::IsClearLightWindow).
		bool GetIsClear() const
		{
			return m_flag.test(5);
		}
		bool UsesClearLightMaterial() const
		{
			return GetIsClear() || (GetIsPill() && Shared::g_useD3DRendering && Shared::g_fluidGlass.enabled && Shared::g_taskbarGlass.custom);
		}
		void SetIsClear(bool value)
		{
			m_flag.set(5, value);
		}

		unsigned PaneSlot() const { return static_cast<unsigned>((m_flag.to_ulong() >> 6) & 255u); }
		void SetPaneSlot(unsigned slot)
		{
			m_flag = (m_flag.to_ulong() & ~(255ul << 6)) | ((slot & 255ul) << 6);
		}
		// Square glass: Windows draws this window without rounded corners (GlassKernel::HasSquareCorners).
		bool GetIsSquare() const
		{
			return m_flag.test(14);
		}
		void SetIsSquare(bool value)
		{
			m_flag.set(14, value);
		}

		float ToFloat() const
		{
			const auto value = ((m_flag.to_ulong() << 8) | 0x3F000001);
			return *reinterpret_cast<float const*>(&value);
		}
		AlphaChannelReinterpreter(float value)
		{
			if ((*reinterpret_cast<DWORD const*>(&value) & 0xFF0000FF) == 0x3F000001)
			{
				m_flag = (*reinterpret_cast<DWORD const*>(&value) & 0x00FFFF00) >> 8;
				m_flag.set(0);
			}
		}
		AlphaChannelReinterpreter(
			bool active,
			bool maximized
		)
		{
			SetIsActive(active);
			SetIsMaximized(maximized && !Shared::g_fluidGlass.enabled);
		}
	};

	void RedrawAllTopLevelWindow(bool deepRedraw);
	float GetBlurExpansion();

	struct CRealizedGlassColorizationParameters
	{
		D2D1_COLOR_F color;
		D2D1_COLOR_F afterglow;
		float colorBalance;
		float afterglowBalance;
		float blurBalance;

		D2D1_COLOR_F GetEffectivescRGBBlendColor(float sdrBoost) const;
	};
	float GetColorizationOpacity(bool active, bool maximized);
	D2D1_COLOR_F GetBaseColor(bool opaque, bool maximized);
	unsigned ExplorerPaneSlot(const uDWM::CWindowData* data);
	unsigned PillSlot(const uDWM::CWindowData* data);
	// True when Fluid Glass is on and Windows draws the window without rounded corners.
	bool HasSquareCorners(uDWM::CTopLevelWindow* window);
	D2D1_VECTOR_4F ReadExplorerPane(unsigned slot);
	D2D1_VECTOR_4F ReadPillWave(unsigned slot);
	bool IsLightWindow(const uDWM::CWindowData* data);
	bool IsClearLightWindow(const uDWM::CWindowData* data);
	float GetLightLift(bool light, bool clear);
	D2D1_COLOR_F GetSourceColor(bool active, bool light, bool clear = false);
	CRealizedGlassColorizationParameters RealizeWindowColorization(
		const D2D1_COLOR_F& baseColor,
		const D2D1_COLOR_F& srcColor,
		float colorizationOpacity,
		bool opaque,
		bool livePreview,
		bool light,
		bool clear = false
	);
	float GetAdjustedReflectionIntensity(bool active, bool maximized);

	void Update(GlassEngine::UpdateType type);
	void Startup();
	void Shutdown();
	void Cleanup();
}
