#pragma once
#include <d3d11.h>

extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace OpenGlass::MotionAtlas
{
	// RGB: wing fill, veins and highlights. A: frost branches. Read-only GPU data,
	// created once with the renderer, shared by all gestures on the same device.
	inline HRESULT Create(ID3D11Device* device, ID3D11ShaderResourceView** view, bool cinematic = false) noexcept
	{
		const auto module = reinterpret_cast<HMODULE>(&__ImageBase);
		const auto resource = FindResourceW(module, MAKEINTRESOURCEW(cinematic ? 4211 : 4210), MAKEINTRESOURCEW(10));
		if (!resource)
		{
			return HRESULT_FROM_WIN32(ERROR_RESOURCE_DATA_NOT_FOUND);
		}
		const auto bytes = static_cast<const BYTE*>(LockResource(LoadResource(module, resource)));
		const DWORD length = SizeofResource(module, resource);
		if (!bytes)
		{
			return E_FAIL;
		}
		D3D11_TEXTURE2D_DESC desc{};
		desc.Width = desc.Height = cinematic ? 2048 : 768;
		desc.MipLevels = 9;
		desc.ArraySize = 1;
		desc.Format = cinematic ? DXGI_FORMAT_BC1_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;
		desc.SampleDesc.Count = 1;
		desc.Usage = D3D11_USAGE_IMMUTABLE;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		D3D11_SUBRESOURCE_DATA levels[9]{};
		DWORD offset{};
		for (UINT i = 0; i < desc.MipLevels; ++i)
		{
			const UINT side = desc.Width >> i;
			// BC1 stores an eight-byte block for each group of four by four texels.
			const UINT pitch = cinematic ? ((side + 3) / 4) * 8 : side * 4;
			const UINT size = pitch * (cinematic ? (side + 3) / 4 : side);
			if (offset + size > length)
			{
				return E_INVALIDARG;
			}
			levels[i] = { bytes + offset, pitch, size };
			offset += size;
		}
		ID3D11Texture2D* texture{};
		const HRESULT result = device->CreateTexture2D(&desc, levels, &texture);
		if (FAILED(result))
		{
			return result;
		}
		const HRESULT created = device->CreateShaderResourceView(texture, nullptr, view);
		texture->Release();
		return created;
	}
}
