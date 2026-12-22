// From an x64 Developer Command Prompt at the project root, after building the taskbar:
// cl /nologo /std:c++20 /EHsc /O2 Scripts\verify_motion_colors.cpp Build\taskbar\obj\MotionAtlas.res d3d11.lib
// verify_motion_colors.exe Build\x64\Release\legacy\OpenGlass.dll
// Maps the DLL only as resource data. No shell, window capture, service or registry required.
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <algorithm>
#include <cstdio>
#include <span>
#include <vector>
#include "../Common/MotionAtlas.hpp"
#include "../Common/MotionSettings.hpp"
#include "../OpenGlass/resource.h"

using Microsoft::WRL::ComPtr;
#define CHECK(call) do { HRESULT hr = (call); if (FAILED(hr)) { printf("line %d HRESULT %08x\n", __LINE__, unsigned(hr)); return 1; } } while (0)

static std::span<const BYTE> Shader(HMODULE module, UINT id)
{
	auto resource = FindResourceW(module, MAKEINTRESOURCEW(id), MAKEINTRESOURCEW(10));
	if (!resource) return {};
	auto data = static_cast<const BYTE*>(LockResource(LoadResource(module, resource)));
	if (!data) return {};
	return { data, SizeofResource(module, resource) };
}

constexpr UINT W = 600, H = 312;
struct Droplet
{
	float rect[4]{114, 27, 372, 220}, surface[4]{114, 27, 372, 220}, area[4]{0, 0, W, H};
	float texel[2]{1.f/W, 1.f/H}, anchor[2]{256, 289}, t{}, scale{1};
	UINT kind{}, style{};
};
static_assert(sizeof(Droplet) == 80);

int wmain(int argc, wchar_t** argv)
{
	if (argc != 2) return 1;
	HMODULE module = LoadLibraryExW(argv[1], nullptr, LOAD_LIBRARY_AS_DATAFILE);
	if (!module) return 1;
	auto v = Shader(module, IDR_RCDATA_WINDOWDROPLET_VS);
	auto p = Shader(module, IDR_RCDATA_WINDOWDROPLET_PS);
	if (v.empty() || p.empty()) return 1;

	ComPtr<ID3D11Device> device;
	ComPtr<ID3D11DeviceContext> context;
	CHECK(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
		D3D11_SDK_VERSION, &device, nullptr, &context));
	ComPtr<ID3D11VertexShader> vs;
	ComPtr<ID3D11PixelShader> ps;
	CHECK(device->CreateVertexShader(v.data(), v.size(), nullptr, &vs));
	CHECK(device->CreatePixelShader(p.data(), p.size(), nullptr, &ps));
	FreeLibrary(module);

	ComPtr<ID3D11ShaderResourceView> atlas;
	CHECK(OpenGlass::MotionAtlas::Create(device.Get(), &atlas));
	ComPtr<ID3D11ShaderResourceView> cinematic;
	CHECK(OpenGlass::MotionAtlas::Create(device.Get(), &cinematic, true));
	ComPtr<ID3D11Texture2D> target, staging;
	ComPtr<ID3D11RenderTargetView> view;
	D3D11_TEXTURE2D_DESC desc{W, H, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET};
	CHECK(device->CreateTexture2D(&desc, nullptr, &target));
	CHECK(device->CreateRenderTargetView(target.Get(), nullptr, &view));
	desc.BindFlags = 0;
	desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	desc.Usage = D3D11_USAGE_STAGING;
	CHECK(device->CreateTexture2D(&desc, nullptr, &staging));

	ComPtr<ID3D11Buffer> constants;
	D3D11_BUFFER_DESC buffer{sizeof(Droplet), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER};
	CHECK(device->CreateBuffer(&buffer, nullptr, &constants));
	D3D11_SAMPLER_DESC filter{};
	filter.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
	filter.AddressU = filter.AddressV = filter.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
	filter.ComparisonFunc = D3D11_COMPARISON_NEVER;
	filter.MaxLOD = D3D11_FLOAT32_MAX;
	ComPtr<ID3D11SamplerState> sampler;
	CHECK(device->CreateSamplerState(&filter, &sampler));
	D3D11_VIEWPORT viewport{0, 0, W, H, 0, 1};
	context->RSSetViewports(1, &viewport);
	context->OMSetRenderTargets(1, view.GetAddressOf(), nullptr);
	context->VSSetShader(vs.Get(), nullptr, 0);
	context->PSSetShader(ps.Get(), nullptr, 0);
	context->PSSetSamplers(0, 1, sampler.GetAddressOf());
	context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
	context->PSSetConstantBuffers(0, 1, constants.GetAddressOf());

	desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	desc.Usage = D3D11_USAGE_IMMUTABLE;
	desc.CPUAccessFlags = 0;
	auto upload = [&](const std::vector<UINT>& pixels, ID3D11ShaderResourceView** srv) -> HRESULT
	{
		D3D11_SUBRESOURCE_DATA data{pixels.data(), W*4, 0};
		ComPtr<ID3D11Texture2D> texture;
		HRESULT hr = device->CreateTexture2D(&desc, &data, &texture);
		if (FAILED(hr)) return hr;
		return device->CreateShaderResourceView(texture.Get(), nullptr, srv);
	};

	UINT failures = 0, frames = 0;
	puts("scene style nearWhite colored errors");
	// Neutral sources cannot supply any color or near-white pixels of their own.
	// Light on light, dark on light, then dark on dark.
	for (UINT scene = 0; scene < 3; ++scene)
	{
		std::vector<UINT> bg(W*H), full(W*H);
		for (UINT y = 0; y < H; ++y)
		for (UINT x = 0; x < W; ++x)
		{
			UINT gray = scene == 2 ? 38 : 184 + x*44/W;
			bg[y*W+x] = 0xff000000u | gray*0x010101u;
			bool inside = x >= 114 && x < 486 && y >= 27 && y < 247;
			full[y*W+x] = inside ? (scene ? 0xff242424u : 0xffe6e6e6u) : bg[y*W+x];
		}
		ComPtr<ID3D11ShaderResourceView> composite, desktop;
		CHECK(upload(full, &composite));
		CHECK(upload(bg, &desktop));
		ID3D11ShaderResourceView* sources[]{composite.Get(), desktop.Get(), atlas.Get()};
		context->PSSetShaderResources(0, 3, sources);
		for (UINT id = 0; id < OpenGlass::MotionSettings::StyleCount; ++id)
		{
			sources[2] = id >= OpenGlass::MotionSettings::Portal ? cinematic.Get() : atlas.Get();
			context->PSSetShaderResources(0, 3, sources);
			UINT white = 0, colored = 0, errors = 0;
			for (float phase : {0.f, .08f, .25f, .40f, .60f, .80f, .94f, 1.f})
			for (UINT kind : {1u, 3u, 5u, 6u})
			{
				Droplet parameters;
				// Check the full ring after the external button stroke has faded.
				const bool portal = id == OpenGlass::MotionSettings::Portal && (phase == .40f || phase == .60f);
				const auto& pane = parameters.rect;
				parameters.style = id;
				parameters.kind = kind;
				parameters.t = (kind == 1 || kind == 5) ? 1.f - phase : phase;
				context->UpdateSubresource(constants.Get(), 0, nullptr, &parameters, 0, 0);
				context->Draw(4, 0);
				context->CopyResource(staging.Get(), target.Get());
				D3D11_MAPPED_SUBRESOURCE map{};
				CHECK(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map));
				for (UINT y = 0; y < H; ++y)
				{
					auto row = reinterpret_cast<const UINT*>(static_cast<BYTE*>(map.pData) + y*map.RowPitch);
					for (UINT x = 0; x < W; ++x)
					{
						UINT px = row[x];
						if (phase == 0.f || phase == 1.f)
						{
							errors += px != (phase == 0.f ? full : bg)[y*W+x];
							continue;
						}
						UINT r = px & 255, g = (px >> 8) & 255, b = (px >> 16) & 255;
						UINT lo = std::min({r, g, b}), hi = std::max({r, g, b});
						white += lo >= 250;
						colored += hi - lo >= 24 && hi >= 180;
						errors += (px >> 24) != 255;
						if (portal && (x <= pane[0] || x >= pane[0]+pane[2]-1 || y <= pane[1] || y >= pane[1]+pane[3]-1))
						{
							errors += px != bg[y*W+x];
						}
					}
				}
				context->Unmap(staging.Get(), 0);
				++frames;
			}
			printf("%u %u %u %u %u\n", scene, id, white, colored, errors);
			// In the bright scene, require more visible tint than white glare per style.
			if (errors || !colored || (scene == 0 && white >= colored)) ++failures;
		}
	}
	printf("%u frames, %u failures\n", frames, failures);
	return failures ? 2 : 0;
}
