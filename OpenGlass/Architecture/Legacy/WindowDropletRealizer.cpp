#include "pch.h"
#include "resource.h"
#include "MotionAtlas.hpp"
#include "MotionSettings.hpp"
#include "Util.hpp"
#include "WindowDropletRealizer.hpp"

using namespace OpenGlass;

namespace
{
	// WindowDroplet.PS.hlsl, cbuffer Droplet.
	struct CDropletConstants
	{
		D2D1_VECTOR_4F windowRect;	// left, top, width, height
		D2D1_VECTOR_4F surfaceRect;	// left, top, width, height
		D2D1_VECTOR_4F region;		// left, top, width, height
		D2D1_VECTOR_2F texelSize;
		D2D1_VECTOR_2F anchor;
		float t;
		float scale;
		UINT kind;
		UINT style;
	};
	static_assert(sizeof(CDropletConstants) == 80);

	D2D1_VECTOR_4F ToVector(const D2D1_RECT_F& rect) noexcept
	{
		return { rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top };
	}

}

// The shader's look is made for 8-bit colour. Other targets keep DWM's own drawing.
bool CWindowDropletRealizer::IsSupportedFormat(DXGI_FORMAT format) noexcept
{
	return format == DXGI_FORMAT_B8G8R8A8_UNORM || format == DXGI_FORMAT_R8G8B8A8_UNORM;
}

void CWindowDropletRealizer::TrimIdleCopies() noexcept
{
	// On the owning render thread, never between the two markers of an active frame.
	if (!m_lastLargeUse || GetTickCount64() - m_lastLargeUse < 30000)
	{
		return;
	}
	m_lastLargeUse = 0;
	m_haveBackdrop = false;
	m_backdropTarget = nullptr;
	m_backdropView = nullptr;
	m_compositeView = nullptr;
	m_backdrop = nullptr;
	m_composite = nullptr;
}

HRESULT CWindowDropletRealizer::Initialize(ID3D11Device* device)
{
	RETURN_IF_FAILED(MotionAtlas::Create(device, m_motionAtlas.put()));
	RETURN_IF_FAILED(MotionAtlas::Create(device, m_cinematicAtlas.put(), true));
	std::span<const UCHAR> vsBytes{};
	RETURN_IF_FAILED(Util::GetResDataView(vsBytes, IDR_RCDATA_WINDOWDROPLET_VS));
	RETURN_IF_FAILED(device->CreateVertexShader(vsBytes.data(), vsBytes.size_bytes(), nullptr, m_vertexShader.put()));

	std::span<const UCHAR> psBytes{};
	RETURN_IF_FAILED(Util::GetResDataView(psBytes, IDR_RCDATA_WINDOWDROPLET_PS));
	RETURN_IF_FAILED(device->CreatePixelShader(psBytes.data(), psBytes.size_bytes(), nullptr, m_pixelShader.put()));

	D3D11_BUFFER_DESC bufferDesc{};
	bufferDesc.ByteWidth = sizeof(CDropletConstants);
	bufferDesc.Usage = D3D11_USAGE_DEFAULT;
	bufferDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	RETURN_IF_FAILED(device->CreateBuffer(&bufferDesc, nullptr, m_constantBuffer.put()));

	D3D11_SAMPLER_DESC samplerDesc{};
	samplerDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
	samplerDesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
	samplerDesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
	samplerDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
	samplerDesc.ComparisonFunc = D3D11_COMPARISON_NEVER;
	samplerDesc.MaxLOD = D3D11_FLOAT32_MAX;
	RETURN_IF_FAILED(device->CreateSamplerState(&samplerDesc, m_samplerLinearClamp.put()));

	D3D11_RASTERIZER_DESC rasterizerDesc{};
	rasterizerDesc.FillMode = D3D11_FILL_SOLID;
	rasterizerDesc.CullMode = D3D11_CULL_NONE;
	rasterizerDesc.DepthClipEnable = TRUE;
	rasterizerDesc.ScissorEnable = TRUE;
	RETURN_IF_FAILED(device->CreateRasterizerState(&rasterizerDesc, m_rasterizerStateScissor.put()));

	D3D11_BLEND_DESC blendDesc{};
	blendDesc.RenderTarget[0].BlendEnable = FALSE;
	blendDesc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
	RETURN_IF_FAILED(device->CreateBlendState(&blendDesc, m_blendStateOpaque.put()));

	m_initialized = true;
	return S_OK;
}

HRESULT CWindowDropletRealizer::EnsureCopies(ID3D11Device* device, DXGI_FORMAT format, UINT width, UINT height)
{
	if (m_backdrop && m_composite)
	{
		D3D11_TEXTURE2D_DESC have{};
		m_backdrop->GetDesc(&have);
		if (have.Format == format && have.Width >= width && have.Height >= height)
		{
			return S_OK;
		}
		// Grow within a burst, so windows of different sizes do not make new copies on every frame.
		if (have.Format == format)
		{
			width = (std::max)(width, have.Width);
			height = (std::max)(height, have.Height);
		}
	}
	m_backdropView = nullptr;
	m_compositeView = nullptr;
	m_backdrop = nullptr;
	m_composite = nullptr;

	D3D11_TEXTURE2D_DESC desc{};
	desc.Width = width;
	desc.Height = height;
	desc.MipLevels = 1;
	desc.ArraySize = 1;
	desc.Format = format;
	desc.SampleDesc.Count = 1;
	desc.Usage = D3D11_USAGE_DEFAULT;
	desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	winrt::com_ptr<ID3D11Texture2D> backdrop{ nullptr };
	winrt::com_ptr<ID3D11Texture2D> composite{ nullptr };
	winrt::com_ptr<ID3D11ShaderResourceView> backdropView{ nullptr };
	winrt::com_ptr<ID3D11ShaderResourceView> compositeView{ nullptr };
	RETURN_IF_FAILED(device->CreateTexture2D(&desc, nullptr, backdrop.put()));
	RETURN_IF_FAILED(device->CreateTexture2D(&desc, nullptr, composite.put()));
	RETURN_IF_FAILED(device->CreateShaderResourceView(backdrop.get(), nullptr, backdropView.put()));
	RETURN_IF_FAILED(device->CreateShaderResourceView(composite.get(), nullptr, compositeView.put()));
	// Only reclaim pairs of at least 16 MiB. Keep smaller allocations warm.
	m_lastLargeUse = static_cast<ULONGLONG>(width) * height >= 2ull * 1024 * 1024 ? GetTickCount64() : 0;
	m_backdrop = std::move(backdrop);
	m_composite = std::move(composite);
	m_backdropView = std::move(backdropView);
	m_compositeView = std::move(compositeView);
	return S_OK;
}

bool CWindowDropletRealizer::GetArea(const D3D11_TEXTURE2D_DESC& target, const D2D1_RECT_F& picture, D3D11_BOX& box) noexcept
{
	// Whole pixels, inside the target.
	const float left = (std::max)(std::floor(picture.left), 0.f);
	const float top = (std::max)(std::floor(picture.top), 0.f);
	const float right = (std::min)(std::ceil(picture.right), static_cast<float>(target.Width));
	const float bottom = (std::min)(std::ceil(picture.bottom), static_cast<float>(target.Height));
	if (!(right - left >= 2.f && bottom - top >= 2.f))
	{
		return false;
	}
	box = { static_cast<UINT>(left), static_cast<UINT>(top), 0u, static_cast<UINT>(right), static_cast<UINT>(bottom), 1u };
	return true;
}

HRESULT CWindowDropletRealizer::CaptureBackdrop(
	ID3D11Device* device,
	ID3D11DeviceContext* context,
	ID3D11Texture2D* target,
	unsigned anchor,
	const D2D1_RECT_F& picture
)
{
	m_haveBackdrop = false;
	m_backdropTarget = nullptr;

	D3D11_TEXTURE2D_DESC targetDesc{};
	BOOL hwProtectionEnabled = FALSE;
	RETURN_IF_FAILED(Util::GetDescAndHwProtectionStateFromTexture(target, targetDesc, hwProtectionEnabled));
	// Protected content is never copied. A window over it opens with DWM's own drawing.
	if (hwProtectionEnabled || targetDesc.SampleDesc.Count != 1 || !IsSupportedFormat(targetDesc.Format))
	{
		return S_FALSE;
	}
	D3D11_BOX box{};
	if (!GetArea(targetDesc, picture, box))
	{
		return S_FALSE;
	}
	if (!m_initialized)
	{
		RETURN_IF_FAILED(Initialize(device));
	}
	RETURN_IF_FAILED(EnsureCopies(device, targetDesc.Format, box.right - box.left, box.bottom - box.top));

	if (m_lastLargeUse)
	{
		m_lastLargeUse = GetTickCount64();
	}
	context->CopySubresourceRegion(m_backdrop.get(), 0, 0, 0, 0, target, 0, &box);
	m_box = box;
	m_backdropAnchor = anchor;
	m_backdropTarget = target;
	m_haveBackdrop = true;
	return S_OK;
}

HRESULT CWindowDropletRealizer::Draw(
	ID3D11DeviceContext* context,
	ID3D11Texture2D* target,
	ID3D11RenderTargetView* targetView,
	unsigned anchor,
	const WindowMotionHandler::DropletFrame& frame,
	const D2D1_RECT_F& clip,
	float scale
)
{
	// Only right after the first marker of the same window on the same target.
	if (!m_haveBackdrop || m_backdropAnchor != anchor || m_backdropTarget != target)
	{
		m_haveBackdrop = false;
		return S_FALSE;
	}
	m_haveBackdrop = false;
	m_backdropTarget = nullptr;

	// The draw stays inside the part of the target DWM redraws now. Outside it the target keeps the last frame.
	const D3D11_RECT scissor{
		(std::max)(static_cast<LONG>(m_box.left), static_cast<LONG>(std::floor(clip.left))),
		(std::max)(static_cast<LONG>(m_box.top), static_cast<LONG>(std::floor(clip.top))),
		(std::min)(static_cast<LONG>(m_box.right), static_cast<LONG>(std::ceil(clip.right))),
		(std::min)(static_cast<LONG>(m_box.bottom), static_cast<LONG>(std::ceil(clip.bottom)))
	};
	if (scissor.right <= scissor.left || scissor.bottom <= scissor.top)
	{
		return S_FALSE;
	}

	context->CopySubresourceRegion(m_composite.get(), 0, 0, 0, 0, target, 0, &m_box);

	D3D11_TEXTURE2D_DESC copyDesc{};
	m_composite->GetDesc(&copyDesc);
	const float areaWidth = static_cast<float>(m_box.right - m_box.left);
	const float areaHeight = static_cast<float>(m_box.bottom - m_box.top);
	const CDropletConstants constants
	{
		ToVector(frame.window),
		ToVector(frame.surface),
		{ static_cast<float>(m_box.left), static_cast<float>(m_box.top), areaWidth, areaHeight },
		{ 1.f / static_cast<float>(copyDesc.Width), 1.f / static_cast<float>(copyDesc.Height) },
		{ frame.anchor.x, frame.anchor.y },
		std::clamp(frame.t, 0.f, 1.f),
		std::clamp(scale, 1.f, 5.f),
		static_cast<UINT>(frame.kind),
		frame.style
	};

	Util::D3D11ContextStateGuard contextStateGuard(context);
	{
		winrt::com_ptr<ID3D11DeviceContext3> context3{};
		RETURN_IF_FAILED(context->QueryInterface(context3.put()));
		context3->SetHardwareProtectionState(FALSE);
	}
	context->UpdateSubresource(m_constantBuffer.get(), 0, nullptr, &constants, 0, 0);

	const D3D11_VIEWPORT viewport{ static_cast<float>(m_box.left), static_cast<float>(m_box.top), areaWidth, areaHeight, 0.f, 1.f };
	ID3D11Buffer* const constantBuffers[]{ m_constantBuffer.get() };
	ID3D11ShaderResourceView* const views[]{ m_compositeView.get(), m_backdropView.get(),
		frame.style >= MotionSettings::Portal ? m_cinematicAtlas.get() : m_motionAtlas.get() };
	ID3D11SamplerState* const samplers[]{ m_samplerLinearClamp.get() };
	context->IASetInputLayout(nullptr);
	context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
	context->VSSetShader(m_vertexShader.get(), nullptr, 0);
	context->PSSetShader(m_pixelShader.get(), nullptr, 0);
	context->PSSetConstantBuffers(0, 1, constantBuffers);
	context->PSSetShaderResources(0, 3, views);
	context->PSSetSamplers(0, 1, samplers);
	context->RSSetState(m_rasterizerStateScissor.get());
	context->RSSetViewports(1, &viewport);
	context->RSSetScissorRects(1, &scissor);
	context->OMSetBlendState(m_blendStateOpaque.get(), nullptr, 0xFFFFFFFF);
	context->OMSetRenderTargets(1, &targetView, nullptr);
	context->Draw(4, 0);
	return S_OK;
}
