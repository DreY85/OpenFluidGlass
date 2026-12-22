#pragma once
#include "framework.hpp"
#include "cpprt.hpp"
#include "WindowMotionHandler.hpp"

namespace OpenGlass
{
	// Draws a window's droplet (WindowDroplet.PS.hlsl) at the motion markers WindowMotionHandler puts before and after
	// the window's picture. At the first marker it copies the area the markers cover, which then holds what is behind
	// the window. At the second it copies the same area again, now with the window as DWM drew it, and draws the
	// droplet over the area, opaque. Both copies happen while DWM renders that one window, so one pair is enough.
	class CWindowDropletRealizer
	{
		bool m_initialized{ false };
		winrt::com_ptr<ID3D11VertexShader> m_vertexShader{ nullptr };
		winrt::com_ptr<ID3D11ShaderResourceView> m_motionAtlas{ nullptr }, m_cinematicAtlas{ nullptr };
		winrt::com_ptr<ID3D11PixelShader> m_pixelShader{ nullptr };
		winrt::com_ptr<ID3D11Buffer> m_constantBuffer{ nullptr };
		winrt::com_ptr<ID3D11SamplerState> m_samplerLinearClamp{ nullptr };
		winrt::com_ptr<ID3D11RasterizerState> m_rasterizerStateScissor{ nullptr };
		winrt::com_ptr<ID3D11BlendState> m_blendStateOpaque{ nullptr };

		// The two copies, always the same size and format, grown when an area does not fit.
		winrt::com_ptr<ID3D11Texture2D> m_backdrop{ nullptr };
		winrt::com_ptr<ID3D11Texture2D> m_composite{ nullptr };
		winrt::com_ptr<ID3D11ShaderResourceView> m_backdropView{ nullptr };
		winrt::com_ptr<ID3D11ShaderResourceView> m_compositeView{ nullptr };

		// The area the first marker copied, waiting for the second.
		ULONGLONG m_lastLargeUse{};
		bool m_haveBackdrop{ false };
		unsigned m_backdropAnchor{};
		ID3D11Texture2D* m_backdropTarget{ nullptr };	// only compared
		D3D11_BOX m_box{};

		HRESULT Initialize(ID3D11Device* device);
		HRESULT EnsureCopies(ID3D11Device* device, DXGI_FORMAT format, UINT width, UINT height);
		static bool GetArea(const D3D11_TEXTURE2D_DESC& target, const D2D1_RECT_F& picture, D3D11_BOX& box) noexcept;
	public:
		static bool IsSupportedFormat(DXGI_FORMAT format) noexcept;
		void TrimIdleCopies() noexcept;
		// The marker before the window. S_FALSE when the droplet cannot be drawn on this target.
		HRESULT CaptureBackdrop(
			ID3D11Device* device,
			ID3D11DeviceContext* context,
			ID3D11Texture2D* target,
			unsigned anchor,
			const D2D1_RECT_F& picture
		);
		// The marker after the window. frame says where the window is and how far the droplet is, clip is the part of
		// the target DWM redraws now, both in target pixels. scale is physical pixels per logical pixel.
		HRESULT Draw(
			ID3D11DeviceContext* context,
			ID3D11Texture2D* target,
			ID3D11RenderTargetView* targetView,
			unsigned anchor,
			const WindowMotionHandler::DropletFrame& frame,
			const D2D1_RECT_F& clip,
			float scale
		);
	};
}
