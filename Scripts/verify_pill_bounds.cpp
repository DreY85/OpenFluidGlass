// From the repo root in an x64 Developer Command Prompt:
// cl /std:c++20 /EHsc /O2 Scripts\verify_pill_bounds.cpp d3d11.lib d3dcompiler.lib
// Exercises the real glass mask on an off-screen target. No Explorer or DWM session required.
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <cstdio>
#include <vector>
#include <limits>
#include "../OpenGlass/PillGeometry.hpp"

using Microsoft::WRL::ComPtr;
#define CHECK(call) do { HRESULT hr = (call); if (FAILED(hr)) { printf("line %d HRESULT %08x\n", __LINE__, unsigned(hr)); return 1; } } while (0)

constexpr char shader[] = R"(
#include "Blur.Common.hlsli"
float4 VS(uint id : SV_VertexID) : SV_Position
{
	return float4(id == 1 ? 3 : -1, id == 2 ? -3 : 1, 0, 1);
}
float PS(float4 pos : SV_Position) : SV_Target
{
	return LgMask(pos.xy + conv[0].xy);
}
)";

int main()
{
	using OpenGlass::PillGeometry::OpticalBounds;
	if (!SetCurrentDirectoryW(L"OpenGlass")) return 1;
	const D2D1_RECT_F clipped{620, 1032, 1301, 1080};
	const D2D1_RECT_F full{620, 1016, 1301, 1080};
	const auto nan = std::numeric_limits<float>::quiet_NaN();
	if (OpticalBounds(false, full, clipped).top != clipped.top ||
		OpticalBounds(true, {}, clipped).top != clipped.top ||
		OpticalBounds(true, {0, 0, 80, 60}, clipped).top != clipped.top ||
		OpticalBounds(true, {620, nan, 1301, 1080}, clipped).top != clipped.top) return 2;

	ComPtr<ID3D11Device> device;
	ComPtr<ID3D11DeviceContext> context;
	CHECK(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
		D3D11_SDK_VERSION, &device, nullptr, &context));
	auto compile = [](const char* entry, const char* profile, ID3DBlob** code)
	{
		ComPtr<ID3DBlob> messages;
		const HRESULT hr = D3DCompile(shader, sizeof(shader)-1, nullptr, nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
			entry, profile, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, code, &messages);
		if (FAILED(hr) && messages) puts(static_cast<const char*>(messages->GetBufferPointer()));
		return hr;
	};
	ComPtr<ID3DBlob> v, p;
	CHECK(compile("VS", "vs_5_0", &v));
	CHECK(compile("PS", "ps_5_0", &p));
	ComPtr<ID3D11VertexShader> vs;
	ComPtr<ID3D11PixelShader> ps;
	CHECK(device->CreateVertexShader(v->GetBufferPointer(), v->GetBufferSize(), nullptr, &vs));
	CHECK(device->CreatePixelShader(p->GetBufferPointer(), p->GetBufferSize(), nullptr, &ps));
	constexpr UINT width = 704, height = 128;
	D3D11_TEXTURE2D_DESC desc{width, height, 1, 1, DXGI_FORMAT_R8_UNORM, {1, 0},
		D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET};
	ComPtr<ID3D11Texture2D> target, staging;
	ComPtr<ID3D11RenderTargetView> view;
	CHECK(device->CreateTexture2D(&desc, nullptr, &target));
	CHECK(device->CreateRenderTargetView(target.Get(), nullptr, &view));
	desc.BindFlags = 0;
	desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	desc.Usage = D3D11_USAGE_STAGING;
	CHECK(device->CreateTexture2D(&desc, nullptr, &staging));
	struct Constants
	{
		struct Float4 { float x, y, z, w; } conv[8], afterglow, blurBalance, color, fallback, rect, tex, optics, look, rim, full, wave, limit, dpi;
	};
	D3D11_BUFFER_DESC buffer{sizeof(Constants), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER};
	ComPtr<ID3D11Buffer> constants;
	CHECK(device->CreateBuffer(&buffer, nullptr, &constants));
	D3D11_VIEWPORT viewport{0, 0, width, height, 0, 1};
	context->RSSetViewports(1, &viewport);
	context->OMSetRenderTargets(1, view.GetAddressOf(), nullptr);
	context->VSSetShader(vs.Get(), nullptr, 0);
	context->PSSetShader(ps.Get(), nullptr, 0);
	context->PSSetConstantBuffers(0, 1, constants.GetAddressOf());
	context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	auto draw = [&](D2D1_RECT_F bounds, float scale, float kind, std::vector<BYTE>& pixels) -> HRESULT
	{
		Constants cb{};
		cb.conv[0] = {620, 1016, 0, 0};
		cb.rect = {bounds.left, bounds.top, bounds.right, bounds.bottom};
		cb.tex.z = 1000;
		cb.wave = {kind, .35f, 60, kind ? 16.f : 0.f};
		cb.limit.y = 1;
		cb.dpi.x = scale;
		context->UpdateSubresource(constants.Get(), 0, nullptr, &cb, 0, 0);
		context->Draw(3, 0);
		context->CopyResource(staging.Get(), target.Get());
		D3D11_MAPPED_SUBRESOURCE map{};
		HRESULT hr = context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map);
		if (FAILED(hr)) return hr;
		pixels.resize(width*height);
		for (UINT y = 0; y < height; ++y)
		{
			memcpy(pixels.data() + y*width, static_cast<BYTE*>(map.pData) + y*map.RowPitch, width);
		}
		context->Unmap(staging.Get(), 0);
		return S_OK;
	};
	std::vector<BYTE> reference, actual;
	CHECK(draw(clipped, 1, 6, reference));
	CHECK(draw(OpticalBounds(true, full, clipped), 1, 6, actual));
	auto thickness = [](const std::vector<BYTE>& pixels)
	{
		UINT count = 0;
		for (UINT y = 16; y < 64; ++y) count += pixels[y*width+340] >= 128;
		return count;
	};
	printf("Maximized: old %u px, fixed %u px\n", thickness(reference), thickness(actual));
	if (thickness(reference) != 32 || thickness(actual) != 48) return 3;
	UINT cases = 0;
	for (float scale : {1.f, 1.25f, 1.5f, 2.f})
	for (float w : {681.f, 174.f, 73.f})
	for (float h : {24.f, 42.f, 48.f})
	for (float kind : {0.f, 1.f, 2.f, 3.f, 4.f, 6.f})
	{
		const float pad = kind ? 16.f*scale : 0.f;
		const D2D1_RECT_F outline{620, 1016, 620+w, 1016+pad+std::round(h*scale)};
		CHECK(draw(outline, scale, kind, reference));
		for (D2D1_RECT_F part : {outline, D2D1_RECT_F{620, 1016+pad, 620+w, outline.bottom},
			D2D1_RECT_F{632, 1024+pad, 648, outline.bottom-5}})
		{
			CHECK(draw(OpticalBounds(true, outline, part), scale, kind, actual));
			if (actual != reference) return 4;
			++cases;
		}
	}
	printf("%u mask comparisons passed\n", cases);
}
