#pragma once
#include <d3d11.h>
#include <wrl/client.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include "../Common/MotionSettings.hpp"

namespace GlassMotion
{
	using Clock = std::chrono::steady_clock;
	enum class Gesture { Minimize, Close, Start };
	enum class Layer : uint32_t
	{
		Flat, Fold, Seam, Lens, DockFold, DockSeam, DockLens, LensOverBackdrop, DropletOpen,
		PrismFold, PrismClose, PrismOpen,
		CrackedFold, CrackedClose, CrackedOpen,
		BirefringentFold, BirefringentClose, BirefringentOpen,
		SoapFold, SoapClose, SoapOpen,
		OrigamiFold, OrigamiClose, OrigamiOpen,
		DiamondFold, DiamondClose, DiamondOpen,
		TidalFold, TidalClose, TidalOpen,
		SilkFold, SilkClose, SilkOpen,
		FrostFold, FrostClose, FrostOpen,
		AmberFold, AmberClose, AmberOpen,
		OpalFold, OpalClose, OpalOpen,
		GyroFold, GyroClose, GyroOpen,
		PearlFold, PearlClose, PearlOpen,
		GoldFold, GoldClose, GoldOpen,
		PortalFold, PortalClose, PortalOpen,
		IncursionFold, IncursionClose, IncursionOpen
	};

	inline constexpr Layer FoldLayer(DWORD style) noexcept
	{
		return OpenGlass::MotionSettings::Style(style) ? static_cast<Layer>(6 + 3 * style) : Layer::Fold;
	}
	inline constexpr Layer CloseLayer(DWORD style) noexcept
	{
		return OpenGlass::MotionSettings::Style(style) ? static_cast<Layer>(7 + 3 * style) : Layer::Seam;
	}
	inline constexpr Layer OpenLayer(DWORD style) noexcept
	{
		return OpenGlass::MotionSettings::Style(style) ? static_cast<Layer>(8 + 3 * style) : Layer::DropletOpen;
	}
	static_assert(OpenLayer(OpenGlass::MotionSettings::StyleCount - 1) == Layer::IncursionOpen);

	inline constexpr bool IsOpenLayer(Layer layer) noexcept
	{
		return layer >= Layer::DropletOpen && (static_cast<UINT>(layer) - 8) % 3 == 0;
	}

	inline DWORD ReadSelection() noexcept
	{
		return OpenGlass::MotionSettings::Selection([](PCWSTR name, DWORD fallback)
		{
			for (const HKEY root : { HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE })
			{
				DWORD value{}, size = sizeof(value);
				if (RegGetValueW(root, L"Software\\Microsoft\\Windows\\DWM", name, RRF_RT_REG_DWORD, nullptr, &value, &size) == ERROR_SUCCESS)
				{
					return value;
				}
			}
			return fallback;
		});
	}

	template<typename Kind>
	DWORD ChooseStyle(HWND window, Kind kind) noexcept
	{
		return OpenGlass::MotionSettings::ForGesture(ReadSelection(), window,
			kind == Kind::Minimize || kind == Kind::Restore, kind == Kind::Open || kind == Kind::Minimize);
	}
	struct Rect { float x, y, width, height; };
	struct Point { float x, y; };
	struct Frame
	{
		Layer panel, dock;
		float phase, response;
		bool showPanel, active;
	};

	// Instance per surface. All timestamps for panel and dock come from this clock.
	class Timeline
	{
	public:
		explicit Timeline(Gesture gesture, bool initiallyOpen = false) : m_gesture(gesture),
			m_from(initiallyOpen ? 1.f : 0.f), m_open(initiallyOpen) {}
		void Play(Clock::time_point now)
		{
			if (m_gesture != Gesture::Start)
			{
				m_running = true;
				m_begin = now;
			}
		}
		void SetOpen(bool open, Clock::time_point now)
		{
			if (m_gesture != Gesture::Start || open == m_open) return;
			m_from = Sample(now).phase;
			m_open = open;
			m_begin = now;
		}
		Frame Sample(Clock::time_point now) const
		{
			const float ms = (std::max)(0.f, std::chrono::duration<float, std::milli>(now - m_begin).count());
			if (m_gesture == Gesture::Start)
			{
				const float p = m_open ? (std::min)(1.f, m_from + ms / 240.f)
					: (std::max)(0.f, m_from - ms / 180.f);
				return { Layer::Lens, Layer::DockLens, p, p, p > 0.f, m_open ? p < 1.f : p > 0.f };
			}
			const bool fold = m_gesture == Gesture::Minimize;
			const float elapsed = m_running ? ms : 0.f;
			const float duration = fold ? 230.f : 190.f;
			const float delay = fold ? 112.f : duration;
			const float tail = fold ? 195.f : 130.f;
			const float p = std::clamp(elapsed / duration, 0.f, 1.f);
			const float q = std::clamp((elapsed - delay) / tail, 0.f, 1.f);
			return { fold ? Layer::Fold : Layer::Seam, fold ? Layer::DockFold : Layer::DockSeam,
				p, q, p < 1.f, m_running && elapsed < delay + tail };
		}
	private:
		Gesture m_gesture;
		Clock::time_point m_begin{};
		float m_from{};
		bool m_open{}, m_running{};
	};

	// PT coordinates are physical pixels relative to the render target. Textures
	// contain premultiplied RGBA in the same color space as the target.
	// An opacity below 1 fades the result, on a target that holds nothing else.
	class Renderer
	{
	public:
		HRESULT Initialize(ID3D11Device* device);
		HRESULT Draw(ID3D11DeviceContext* immediate, ID3D11RenderTargetView* target,
			UINT width, UINT height, ID3D11ShaderResourceView* texture, Rect rect,
			Point anchor, Layer layer, float phase, float dpiScale = 1.f,
			ID3D11ShaderResourceView* backdrop = nullptr, bool compositionAlpha = false, float opacity = 1.f);
	private:
		template<typename T> using Ptr = Microsoft::WRL::ComPtr<T>;
		Ptr<ID3D11DeviceContext> m_commands;
		Ptr<ID3D11VertexShader> m_vs;
		Ptr<ID3D11PixelShader> m_ps;
		Ptr<ID3D11ShaderResourceView> m_motionAtlas, m_cinematicAtlas;
		Ptr<ID3D11Buffer> m_parameters, m_indices;
		Ptr<ID3D11SamplerState> m_sampler;
		Ptr<ID3D11BlendState> m_blend;
		Ptr<ID3D11RasterizerState> m_raster;
	};
}
