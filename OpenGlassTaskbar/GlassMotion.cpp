#include "GlassMotion.h"
#include "GlassMotionVS.inc"
#include "GlassMotionPS.inc"
#include <array>
#include "../Common/MotionAtlas.hpp"

namespace GlassMotion
{
	struct Mesh { UINT columns, rows, first; constexpr UINT Count() const { return 6 * columns * rows; } };
	constexpr Mesh Fold{ 8, 48, 0 };
	constexpr Mesh Seam{ 64, 2, Fold.Count() };
	constexpr Mesh Dock{ 128, 6, Seam.first + Seam.Count() };
	constexpr Mesh Quad{ 1, 1, 0 };
	constexpr UINT IndexCount = Dock.first + Dock.Count();
	struct Parameters
	{
		Rect rect;
		float width, height;
		Point anchor;
		float phase;
		UINT layer;
		float scale;
		UINT grid;
		UINT compositionAlpha;
		UINT padding[3];
	};
	static_assert(sizeof(Parameters) == 64);

	HRESULT Renderer::Initialize(ID3D11Device* device)
	{
		if (!device) return E_POINTER;
		Renderer next;
		HRESULT hr = device->CreateDeferredContext(0, &next.m_commands);
		if (FAILED(hr)) return hr;
		hr = device->CreateVertexShader(MotionVS, sizeof(MotionVS), nullptr, &next.m_vs);
		if (FAILED(hr)) return hr;
		hr = device->CreatePixelShader(MotionPS, sizeof(MotionPS), nullptr, &next.m_ps);
		if (FAILED(hr)) return hr;
		hr = OpenGlass::MotionAtlas::Create(device, &next.m_motionAtlas);
		if (FAILED(hr)) return hr;
		hr = OpenGlass::MotionAtlas::Create(device, &next.m_cinematicAtlas, true);
		if (FAILED(hr)) return hr;
		std::array<uint16_t, IndexCount> indices{};
		size_t index = 0;
		for (const auto mesh : { Fold, Seam, Dock })
		{
			for (UINT y = 0; y < mesh.rows; ++y)
			{
				for (UINT x = 0; x < mesh.columns; ++x)
				{
					const auto a = static_cast<uint16_t>(y * (mesh.columns + 1) + x);
					const auto b = static_cast<uint16_t>(a + mesh.columns + 1);
					for (uint16_t v : { a, uint16_t(a + 1), b, b, uint16_t(a + 1), uint16_t(b + 1) })
						indices[index++] = v;
				}
			}
		}
		D3D11_BUFFER_DESC buffer{};
		buffer.ByteWidth = sizeof(indices);
		buffer.BindFlags = D3D11_BIND_INDEX_BUFFER;
		buffer.Usage = D3D11_USAGE_IMMUTABLE;
		D3D11_SUBRESOURCE_DATA data{ indices.data() };
		hr = device->CreateBuffer(&buffer, &data, &next.m_indices);
		if (FAILED(hr)) return hr;
		buffer.ByteWidth = sizeof(Parameters);
		buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
		buffer.Usage = D3D11_USAGE_DYNAMIC;
		buffer.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		hr = device->CreateBuffer(&buffer, nullptr, &next.m_parameters);
		if (FAILED(hr)) return hr;
		D3D11_SAMPLER_DESC sampler{};
		sampler.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
		sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
		sampler.ComparisonFunc = D3D11_COMPARISON_NEVER;
		sampler.MaxLOD = D3D11_FLOAT32_MAX;
		hr = device->CreateSamplerState(&sampler, &next.m_sampler);
		if (FAILED(hr)) return hr;
		D3D11_BLEND_DESC blend{};
		auto& rt = blend.RenderTarget[0];
		rt.BlendEnable = TRUE;
		rt.SrcBlend = rt.SrcBlendAlpha = D3D11_BLEND_BLEND_FACTOR;
		rt.DestBlend = rt.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
		rt.BlendOp = rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
		rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
		hr = device->CreateBlendState(&blend, &next.m_blend);
		if (FAILED(hr)) return hr;
		D3D11_RASTERIZER_DESC raster{};
		raster.FillMode = D3D11_FILL_SOLID;
		raster.CullMode = D3D11_CULL_NONE;
		raster.DepthClipEnable = TRUE;
		hr = device->CreateRasterizerState(&raster, &next.m_raster);
		if (FAILED(hr)) return hr;
		*this = std::move(next);
		return S_OK;
	}

	HRESULT Renderer::Draw(ID3D11DeviceContext* immediate, ID3D11RenderTargetView* target,
		UINT width, UINT height, ID3D11ShaderResourceView* texture, Rect rect,
		Point anchor, Layer layer, float phase, float dpiScale,
		ID3D11ShaderResourceView* backdrop, bool compositionAlpha, float opacity)
	{
		if (!m_commands || !immediate || !target || !texture) return E_POINTER;
		if (!width || !height || !(rect.width > 0) || !(rect.height > 0) || !(dpiScale > 0) ||
			!std::isfinite(rect.x + rect.y + rect.width + rect.height + anchor.x + anchor.y + phase + dpiScale + opacity) ||
			static_cast<UINT>(layer) > static_cast<UINT>(Layer::IncursionOpen)) return E_INVALIDARG;
		const bool isOpenStyle = IsOpenLayer(layer);
		const bool isFoldOrClose = layer == Layer::Fold || layer == Layer::Seam || (layer >= Layer::PrismFold && !isOpenStyle);
		if ((layer == Layer::LensOverBackdrop || isOpenStyle) && !backdrop) return E_POINTER;
		phase = std::clamp(phase, 0.f, 1.f);
		if ((layer == Layer::Lens && phase == 0) || (isFoldOrClose && phase == 1)) return S_FALSE;
		const bool isLens = layer == Layer::Lens || layer == Layer::LensOverBackdrop;
		const bool isFullQuad = isFoldOrClose || isOpenStyle;
		const bool flat = layer == Layer::Flat || (isLens && phase == 1) ||
			(isOpenStyle && phase == 1) || (isFoldOrClose && phase == 0) ||
			(layer >= Layer::DockFold && layer <= Layer::DockLens && phase == 1);
		if (flat) layer = Layer::Flat;
		const Mesh mesh = flat || isLens || isFullQuad ? Quad : Dock;
		const UINT grid = mesh.columns | (mesh.rows << 16);
		Parameters parameters{ rect, float(width), float(height), anchor, phase, UINT(layer), dpiScale, grid, compositionAlpha ? 1u : 0u, {} };
		auto* c = m_commands.Get();
		D3D11_MAPPED_SUBRESOURCE mapped{};
		HRESULT hr = c->Map(m_parameters.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
		if (FAILED(hr)) return hr;
		memcpy(mapped.pData, &parameters, sizeof(parameters));
		c->Unmap(m_parameters.Get(), 0);
		const D3D11_VIEWPORT viewport{ 0, 0, float(width), float(height), 0, 1 };
		c->RSSetViewports(1, &viewport);
		c->RSSetState(m_raster.Get());
		c->OMSetRenderTargets(1, &target, nullptr);
		opacity = std::clamp(opacity, 0.f, 1.f);
		const float factor[4]{ opacity, opacity, opacity, opacity };
		c->OMSetBlendState(m_blend.Get(), factor, UINT_MAX);
		c->VSSetShader(m_vs.Get(), nullptr, 0);
		c->PSSetShader(m_ps.Get(), nullptr, 0);
		c->VSSetConstantBuffers(0, 1, m_parameters.GetAddressOf());
		c->PSSetConstantBuffers(0, 1, m_parameters.GetAddressOf());
		ID3D11ShaderResourceView* srvs[3] = { texture, backdrop,
			layer >= Layer::PortalFold ? m_cinematicAtlas.Get() : m_motionAtlas.Get() };
		c->PSSetShaderResources(0, 3, srvs);
		c->PSSetSamplers(0, 1, m_sampler.GetAddressOf());
		if (mesh.columns == 1)
		{
			c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
			c->Draw(4, 0);
		}
		else
		{
			c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
			c->IASetIndexBuffer(m_indices.Get(), DXGI_FORMAT_R16_UINT, 0);
			c->DrawIndexed(mesh.Count(), mesh.first, 0);
		}
		Ptr<ID3D11CommandList> list;
		hr = c->FinishCommandList(FALSE, &list);
		if (FAILED(hr)) return hr;
		immediate->ExecuteCommandList(list.Get(), TRUE);
		return S_OK;
	}
}
