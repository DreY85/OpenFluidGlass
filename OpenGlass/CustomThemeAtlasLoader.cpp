#include "pch.h"
#include "MsstyleInternals.hpp"
#include "Shared.hpp"
#include "../Common/MotionSettings.hpp"
#include "HookHelper.hpp"
#include "uDwmProjection.hpp"
#include "CustomThemeAtlasLoader.hpp"
#include "PngAssetValidation.hpp"
#include "ThemeAtlasLayout.hpp"

using namespace OpenGlass;
namespace OpenGlass::CustomThemeAtlasLoader
{
	namespace
	{
		std::atomic<ULONGLONG> g_motionReadAt{};
	}

	decltype(&MyGetThemeStream) g_GetThemeStream_Org{};
	decltype(&MyGetThemeMargins) g_GetThemeMargins_Org{};
	decltype(&MyGetThemeRect) g_GetThemeRect_Org{};
	decltype(&MyGetThemeInt) g_GetThemeInt_Org{};
	decltype(&MyGetThemeColor) g_GetThemeColor_Org{};

	constexpr size_t make_theme_atlas_layout_key(
		int iPartId,
		int iStateId,
		int iPropId
	)
	{
		const auto u1 = static_cast<size_t>(static_cast<uint16_t>(iPartId));
		const auto u2 = static_cast<size_t>(static_cast<uint16_t>(iStateId));
		const auto ui = static_cast<size_t>(static_cast<uint32_t>(iPropId));
		return (u1 << 48) | (u2 << 32) | ui;
	}
	HRESULT LoadThemeAtlas(LPCWSTR themeAtlasPath);
	HRESULT LoadThemeAtlasLayout(LPCWSTR themeAtlasLayoutPath);
	HRESULT LoadTextGlowFromThemeAtlas();
	void LoadTheme(
		LPCWSTR themeAtlasPath,
		LPCWSTR themeAtlasLayoutPath
	);

	enum class CompatibilityQuirk
	{
		None,
		RS1
	};
	auto g_themeAtlasLayoutQuirk = CompatibilityQuirk::None;
	std::unordered_map<size_t, MARGINS> g_themeAtlasLayoutMap{};
	std::unique_ptr<BYTE[]> g_themeAtlasStream{};
	UINT g_themeAtlasStreamSize{};
	std::optional<PngAssetValidation::ImageInfo> g_themeAtlasInfo;
	wil::unique_htheme g_themeHandle{};
	HookHelper::ImportHook g_themeImportHook;
	void UnloadTheme()
	{
		Shared::g_textGlowBitmap.reset();

		g_themeAtlasStream.reset();
		g_themeAtlasStreamSize = 0;
		g_themeAtlasInfo.reset();
		g_themeAtlasLayoutMap.clear();
		g_themeAtlasLayoutQuirk = CompatibilityQuirk::None;
		Shared::g_dontDeflateInactiveFrameGeometry = true;
		Shared::g_captionHeight = std::nullopt;

		g_themeHandle.reset();
	}
}

HRESULT CustomThemeAtlasLoader::MyGetThemeStream(
	HTHEME hTheme,
	int iPartId,
	int iStateId,
	int iPropId,
	VOID** ppvStream,
	DWORD* pcbStream,
	HINSTANCE hInst
)
{
	if (
		hTheme != g_themeHandle.get() ||
		iPartId ||
		iStateId ||
		iPropId != TMT_DISKSTREAM ||
		!g_themeAtlasStreamSize
	)
	{
		return g_GetThemeStream_Org(hTheme, iPartId, iStateId, iPropId, ppvStream, pcbStream, hInst);
	}

	*ppvStream = g_themeAtlasStream.get();
	*pcbStream = g_themeAtlasStreamSize;
	return S_OK;
}

HRESULT CustomThemeAtlasLoader::MyGetThemeMargins(
	HTHEME hTheme,
	HDC hdc,
	int iPartId,
	int iStateId,
	int iPropId,
	LPCRECT prc,
	MARGINS* pMargins
)
{
	decltype(g_themeAtlasLayoutMap)::iterator it;
	if (
		hTheme != g_themeHandle.get() ||
		(
			it = g_themeAtlasLayoutMap.find(
				make_theme_atlas_layout_key(
					iPartId,
					iStateId,
					iPropId
				)
			)
		) == g_themeAtlasLayoutMap.end()
	)
	{
		return g_GetThemeMargins_Org(hTheme, hdc, iPartId, iStateId, iPropId, prc, pMargins);
	}

	*pMargins = it->second;
	return S_OK;
}

HRESULT CustomThemeAtlasLoader::MyGetThemeRect(
	HTHEME hTheme,
	int iPartId,
	int iStateId,
	int iPropId,
	LPRECT pRect
)
{
	decltype(g_themeAtlasLayoutMap)::iterator it;
	if (
		hTheme != g_themeHandle.get() ||
		(
			it = g_themeAtlasLayoutMap.find(
				make_theme_atlas_layout_key(
					iPartId,
					iStateId,
					iPropId
				)
			)
		) == g_themeAtlasLayoutMap.end()
	)
	{
		return g_GetThemeRect_Org(hTheme, iPartId, iStateId, iPropId, pRect);
	}

	memcpy_s(
		pRect,
		sizeof(*pRect),
		&it->second,
		sizeof(it->second)
	);
	return S_OK;
}

// openglass exclusive
HRESULT CustomThemeAtlasLoader::MyGetThemeInt(
	HTHEME hTheme,
	int iPartId,
	int iStateId,
	int iPropId,
	int* piVal
)
{
	decltype(g_themeAtlasLayoutMap)::iterator it;
	if (
		hTheme != g_themeHandle.get() ||
		(
			it = g_themeAtlasLayoutMap.find(
				make_theme_atlas_layout_key(
					iPartId,
					iStateId,
					iPropId
				)
			)
		) == g_themeAtlasLayoutMap.end()
	)
	{
		return g_GetThemeInt_Org(hTheme, iPartId, iStateId, iPropId, piVal);
	}

	*piVal = it->second.cxLeftWidth;
	return S_OK;
}

HRESULT CustomThemeAtlasLoader::MyGetThemeColor(
	HTHEME hTheme,
	int iPartId,
	int iStateId,
	int iPropId,
	COLORREF* pColor
)
{
	decltype(g_themeAtlasLayoutMap)::iterator it;
	if (
		hTheme != g_themeHandle.get() ||
		(
			it = g_themeAtlasLayoutMap.find(
				make_theme_atlas_layout_key(
					iPartId,
					iStateId,
					iPropId
				)
			)
		) == g_themeAtlasLayoutMap.end()
	)
	{
		return g_GetThemeColor_Org(hTheme, iPartId, iStateId, iPropId, pColor);
	}

	*pColor = RGB(it->second.cxLeftWidth, it->second.cxRightWidth, it->second.cyTopHeight);
	return S_OK;
}
HTHEME CustomThemeAtlasLoader::GetThemeHandle()
{
	return g_themeHandle.get();
}

HRESULT CustomThemeAtlasLoader::LoadThemeAtlas(LPCWSTR themeAtlasPath)
{
	if (
		wcslen(themeAtlasPath) != 0 &&
		!PathIsRelativeW(themeAtlasPath) &&
		!PathIsNetworkPathW(themeAtlasPath) &&
		PathFileExistsW(themeAtlasPath)
	)
	{
		wil::unique_hfile file{ CreateFileW(themeAtlasPath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, 0) };
		RETURN_LAST_ERROR_IF(!file.is_valid());

		LARGE_INTEGER fileSize{};
		RETURN_IF_WIN32_BOOL_FALSE(GetFileSizeEx(file.get(), &fileSize));

		RETURN_HR_IF(HRESULT_FROM_WIN32(ERROR_FILE_TOO_LARGE), fileSize.QuadPart <= 0 || fileSize.QuadPart > PngAssetValidation::MaximumFileSize);
		const UINT candidateSize = static_cast<UINT>(fileSize.QuadPart);
		auto candidate = std::make_unique<BYTE[]>(candidateSize);
		DWORD bytesRead{};
		RETURN_IF_WIN32_BOOL_FALSE(ReadFile(file.get(), candidate.get(), candidateSize, &bytesRead, nullptr));
		RETURN_HR_IF(HRESULT_FROM_WIN32(ERROR_HANDLE_EOF), bytesRead != candidateSize);

		PngAssetValidation::ImageInfo candidateInfo{};
		RETURN_IF_FAILED(PngAssetValidation::ValidateStructure(
			{ reinterpret_cast<const std::byte*>(candidate.get()), candidateSize },
			candidateInfo
		));
		winrt::com_ptr<IStream> stream{ SHCreateMemStream(candidate.get(), candidateSize), winrt::take_ownership_from_abi };
		RETURN_HR_IF_NULL(E_OUTOFMEMORY, stream);
		winrt::com_ptr<IWICImagingFactory> factory{ nullptr };
		factory.copy_from(uDWM::CDesktopManager::GetInstance()->GetWICFactory());
		winrt::com_ptr<IWICFormatConverter> converter{ nullptr };
		RETURN_IF_FAILED(PngAssetValidation::CreateValidatedWicSource(
			factory.get(),
			stream.get(),
			&candidateInfo,
			converter.put()
		));

		g_themeAtlasStreamSize = candidateSize;
		g_themeAtlasStream = std::move(candidate);
		g_themeAtlasInfo = candidateInfo;
	}
	else
	{
		WCHAR themeFileName[MAX_PATH]{};
		RETURN_IF_FAILED(
			GetCurrentThemeName(
				themeFileName,
				std::size(themeFileName),
				nullptr,
				0,
				nullptr,
				0
			)
		);

		wil::unique_hmodule themeResource{ LoadLibraryExW(themeFileName, nullptr, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_SEARCH_SYSTEM32) };
		RETURN_LAST_ERROR_IF_NULL(themeResource);

		PVOID streamAddress;
		DWORD streamSize;
		RETURN_IF_FAILED(
			GetThemeStream(
				g_themeHandle.get(),
				static_cast<int>(DWM_WINDOW_THEME_PART::COMMON),
				0,
				TMT_DISKSTREAM,
				&streamAddress,
				&streamSize,
				themeResource.get()
			)
		);

		g_themeAtlasStreamSize = streamSize;
		g_themeAtlasStream = std::make_unique<BYTE[]>(g_themeAtlasStreamSize);
		g_themeAtlasInfo.reset();
		memcpy_s(
			g_themeAtlasStream.get(),
			g_themeAtlasStreamSize,
			streamAddress,
			streamSize
		);
	}

	return S_OK;
}

HRESULT CustomThemeAtlasLoader::LoadThemeAtlasLayout(LPCWSTR themeAtlasLayoutPath) try
{
	if (!PathFileExistsW(themeAtlasLayoutPath)) return S_FALSE;

	wil::unique_hfile file{ CreateFileW(themeAtlasLayoutPath, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr) };
	RETURN_LAST_ERROR_IF(!file.is_valid());
	LARGE_INTEGER fileSize{};
	RETURN_IF_WIN32_BOOL_FALSE(GetFileSizeEx(file.get(), &fileSize));
	RETURN_HR_IF(
		HRESULT_FROM_WIN32(ERROR_FILE_TOO_LARGE),
		fileSize.QuadPart < 0 || fileSize.QuadPart > ThemeAtlasLayout::MaximumFileSize
	);

	std::vector<std::byte> bytes(static_cast<std::size_t>(fileSize.QuadPart));
	if (!bytes.empty())
	{
		DWORD bytesRead{};
		RETURN_IF_WIN32_BOOL_FALSE(ReadFile(file.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &bytesRead, nullptr));
		RETURN_HR_IF(HRESULT_FROM_WIN32(ERROR_HANDLE_EOF), bytesRead != static_cast<DWORD>(bytes.size()));
	}

	ThemeAtlasLayout::Document document;
	RETURN_IF_FAILED(ThemeAtlasLayout::Parse(bytes, document));

	auto layoutMap = g_themeAtlasLayoutMap;
	auto quirk = g_themeAtlasLayoutQuirk;
	auto dontDeflateInactiveFrameGeometry = Shared::g_dontDeflateInactiveFrameGeometry;
	auto captionHeight = Shared::g_captionHeight;
	for (const auto& record : document.records)
	{
		if (const auto mapping = std::get_if<ThemeAtlasLayout::Mapping>(&record))
		{
			auto part = mapping->part;
			if (quirk == CompatibilityQuirk::RS1 && part > 10) --part;
			layoutMap.try_emplace(
				make_theme_atlas_layout_key(part, mapping->state, mapping->property),
				MARGINS
				{
					mapping->value[0],
					mapping->value[1],
					mapping->value[2],
					mapping->value[3]
				}
			);
			continue;
		}

		const auto& property = std::get<ThemeAtlasLayout::Property>(record);
		if (property.name == "DontDeflateInactiveFrameGeometry")
		{
			dontDeflateInactiveFrameGeometry = property.value != 0;
		}
		else if (property.name == "RS1Compatibility")
		{
			if (property.value) quirk = CompatibilityQuirk::RS1;
		}
		else if (property.name == "CaptionHeight")
		{
			captionHeight = static_cast<DWORD>(property.value);
		}
	}

	g_themeAtlasLayoutMap = std::move(layoutMap);
	g_themeAtlasLayoutQuirk = quirk;
	Shared::g_dontDeflateInactiveFrameGeometry = dontDeflateInactiveFrameGeometry;
	Shared::g_captionHeight = captionHeight;
	return S_OK;
}
CATCH_RETURN()

HRESULT CustomThemeAtlasLoader::LoadTextGlowFromThemeAtlas()
{
	RECT textGlowAtlasRect{};
	RETURN_IF_FAILED(
		MyGetThemeRect(
			g_themeHandle.get(),
			static_cast<int>(DWM_WINDOW_THEME_PART::TEXTGLOW),
			0,
			TMT_ATLASRECT,
			&textGlowAtlasRect
		)
	);
	RETURN_IF_WIN32_BOOL_FALSE(InflateRect(&textGlowAtlasRect, -1, -1));
	winrt::com_ptr<IStream> stream{ SHCreateMemStream(g_themeAtlasStream.get(), g_themeAtlasStreamSize), winrt::take_ownership_from_abi };
	RETURN_HR_IF_NULL(E_OUTOFMEMORY, stream);
	winrt::com_ptr<IWICImagingFactory> wicFactory{ nullptr };
	wicFactory.copy_from(uDWM::CDesktopManager::GetInstance()->GetWICFactory());
	winrt::com_ptr<IWICFormatConverter> wicConverter{ nullptr };
	RETURN_IF_FAILED(PngAssetValidation::CreateValidatedWicSource(
		wicFactory.get(),
		stream.get(),
		g_themeAtlasInfo ? &*g_themeAtlasInfo : nullptr,
		wicConverter.put()
	));

	Shared::g_textGlowBitmapInfo =
	{
		{
			sizeof(Shared::g_textGlowBitmapInfo.bmiHeader),
			wil::rect_width(textGlowAtlasRect),
			-wil::rect_height(textGlowAtlasRect),
			1,
			32,
			BI_RGB
		}
	};
	Shared::g_textGlowBitmap.reset(
		CreateDIBSection(
			nullptr,
			&Shared::g_textGlowBitmapInfo,
			DIB_RGB_COLORS,
			&Shared::g_textGlowBitmapPixels,
			nullptr,
			0
		)
	);
	RETURN_LAST_ERROR_IF_NULL(Shared::g_textGlowBitmap);

	WICRect copyRect{ textGlowAtlasRect.left, textGlowAtlasRect.top, Shared::g_textGlowBitmapInfo.bmiHeader.biWidth, -Shared::g_textGlowBitmapInfo.bmiHeader.biHeight };
	RETURN_IF_FAILED(
		wicConverter->CopyPixels(
			&copyRect,
			Shared::g_textGlowBitmapInfo.bmiHeader.biWidth * 4,
			Shared::g_textGlowBitmapInfo.bmiHeader.biWidth * std::abs(Shared::g_textGlowBitmapInfo.bmiHeader.biHeight) * 4,
			reinterpret_cast<BYTE*>(Shared::g_textGlowBitmapPixels)
		)
	);

	return S_OK;
}

void CustomThemeAtlasLoader::LoadTheme(LPCWSTR themeAtlasPath, LPCWSTR themeAtlasLayoutPath)
{
	g_themeHandle.reset(OpenThemeData(nullptr, L"DWMWindow"));

	if (SUCCEEDED(LoadThemeAtlas(themeAtlasPath)))
	{
		LOG_IF_FAILED(LoadThemeAtlasLayout(themeAtlasLayoutPath));
		LOG_IF_FAILED(LoadTextGlowFromThemeAtlas());
	}
}

void CustomThemeAtlasLoader::Update(GlassEngine::UpdateType type)
{
	if (type & GlassEngine::UpdateType::Theme)
	{
		WCHAR themeAtlasPath[MAX_PATH]{}, themeAtlasLayoutPath[MAX_PATH]{};
		GlassEngine::GetStringFromRegistry(
			L"CustomThemeAtlas",
			themeAtlasPath
		);
		PathUnquoteSpacesW(themeAtlasPath);
		wcscpy_s(themeAtlasLayoutPath, themeAtlasPath);
		wcscat_s(themeAtlasLayoutPath, L".layout");

		UnloadTheme();
		LoadTheme(
			themeAtlasPath,
			themeAtlasLayoutPath
		);
	}
	if (type & GlassEngine::UpdateType::Backdrop || type & GlassEngine::UpdateType::Theme)
	{
		// A GUI notification invalidates the polling interval before the next gesture.
		g_motionReadAt.store(0, std::memory_order_relaxed);
		DWORD active = 0, inactive = 0, maximized = 0, inactiveMaximized = 0, transparent = 0, opaque = 0;
		const auto themeHandle = CustomThemeAtlasLoader::GetThemeHandle();

		active = GlassEngine::GetDwordFromRegistry(L"ColorizationGlassReflectionOpacity", 0xFFFFFFFE);
		inactive = GlassEngine::GetDwordFromRegistry(L"ColorizationGlassReflectionOpacityInactive", active);
		maximized = GlassEngine::GetDwordFromRegistry(L"ColorizationGlassReflectionOpacityMaximized", active);
		inactiveMaximized = GlassEngine::GetDwordFromRegistry(L"ColorizationGlassReflectionOpacityInactiveMaximized", inactive);

		if (active == 0xFFFFFFFE)
		{
			if (Shared::g_type == Shared::GlassType::Blur)
			{
				active = 90;
			}
			else if (Shared::g_type == Shared::GlassType::Aero)
			{
				active = 90;
			}
		}
		else if (active == 0xFFFFFFFF)
		{
			if (themeHandle)
			{
				active = 90;
				CustomThemeAtlasLoader::MyGetThemeInt(themeHandle, static_cast<int>(DWM_WINDOW_THEME_PART::SQUEEGEREFLECTIONMAP), 1, TMT_OPACITY, reinterpret_cast<int*>(&active));
			}
		}
		if (inactive == 0xFFFFFFFE)
		{
			if (Shared::g_type == Shared::GlassType::Blur)
			{
				inactive = 40;
			}
			else if (Shared::g_type == Shared::GlassType::Aero)
			{
				inactive = 75;
			}
		}
		else if (inactive == 0xFFFFFFFF)
		{
			if (themeHandle)
			{
				inactive = 75;
				CustomThemeAtlasLoader::MyGetThemeInt(themeHandle, static_cast<int>(DWM_WINDOW_THEME_PART::SQUEEGEREFLECTIONMAP), 2, TMT_OPACITY, reinterpret_cast<int*>(&inactive));
			}
		}
		if (maximized == 0xFFFFFFFE)
		{
			if (Shared::g_type == Shared::GlassType::Blur)
			{
				maximized = 50;
			}
			else if (Shared::g_type == Shared::GlassType::Aero)
			{
				maximized = 90;
			}
		}
		else if (maximized == 0xFFFFFFFF)
		{
			if (themeHandle)
			{
				maximized = 90;
				CustomThemeAtlasLoader::MyGetThemeInt(themeHandle, static_cast<int>(DWM_WINDOW_THEME_PART::SQUEEGEREFLECTIONMAP), 3, TMT_OPACITY, reinterpret_cast<int*>(&maximized));
			}
		}
		if (inactiveMaximized == 0xFFFFFFFE)
		{
			if (Shared::g_type == Shared::GlassType::Blur)
			{
				inactiveMaximized = 20;
			}
			else if (Shared::g_type == Shared::GlassType::Aero)
			{
				inactiveMaximized = 75;
			}
		}
		else if (inactiveMaximized == 0xFFFFFFFF)
		{
			if (themeHandle)
			{
				inactiveMaximized = 75;
				CustomThemeAtlasLoader::MyGetThemeInt(themeHandle, static_cast<int>(DWM_WINDOW_THEME_PART::SQUEEGEREFLECTIONMAP), 4, TMT_OPACITY, reinterpret_cast<int*>(&inactiveMaximized));
			}
		}

		Shared::g_reflectionOpacity = std::clamp(static_cast<float>(active) / 100.f, 0.f, 1.f);
		Shared::g_reflectionOpacityInactive = std::clamp(static_cast<float>(inactive) / 100.f, 0.f, 1.f);
		Shared::g_reflectionOpacityMaximized = std::clamp(static_cast<float>(maximized) / 100.f, 0.f, 1.f);
		Shared::g_reflectionOpacityInactiveMaximized = std::clamp(static_cast<float>(inactiveMaximized) / 100.f, 0.f, 1.f);

		active = 0, inactive = 0, maximized = 0, inactiveMaximized = 0;
		active = GlassEngine::GetDwordFromRegistry(L"ColorizationOpacity", 0xFFFFFFFE);
		inactive = GlassEngine::GetDwordFromRegistry(L"ColorizationOpacityInactive", active);
		maximized = GlassEngine::GetDwordFromRegistry(L"ColorizationOpacityMaximized", active);
		inactiveMaximized = GlassEngine::GetDwordFromRegistry(L"ColorizationOpacityInactiveMaximized", inactive);

		if (active == 0xFFFFFFFE)
		{
			if (Shared::g_type == Shared::GlassType::Blur)
			{
				active = 100;
			}
			else if (Shared::g_type == Shared::GlassType::Aero)
			{
				active = 100;
			}
		}
		else if (active == 0xFFFFFFFF)
		{
			if (themeHandle)
			{
				active = 100;
				CustomThemeAtlasLoader::MyGetThemeInt(themeHandle, static_cast<int>(DWM_WINDOW_THEME_PART::TOPFRAME), 1, TMT_COLORIZATIONOPACITY, reinterpret_cast<int*>(&active));
			}
		}
		if (inactive == 0xFFFFFFFE)
		{
			if (Shared::g_type == Shared::GlassType::Blur)
			{
				inactive = 55;
			}
			else if (Shared::g_type == Shared::GlassType::Aero)
			{
				inactive = 40;
			}
		}
		else if (inactive == 0xFFFFFFFF)
		{
			if (themeHandle)
			{
				inactive = 40;
				CustomThemeAtlasLoader::MyGetThemeInt(themeHandle, static_cast<int>(DWM_WINDOW_THEME_PART::TOPFRAME), 2, TMT_COLORIZATIONOPACITY, reinterpret_cast<int*>(&inactive));
			}
		}
		if (maximized == 0xFFFFFFFE)
		{
			if (Shared::g_type == Shared::GlassType::Blur)
			{
				maximized = 75;
			}
			else if (Shared::g_type == Shared::GlassType::Aero)
			{
				maximized = 100;
			}
		}
		else if (maximized == 0xFFFFFFFF)
		{
			if (themeHandle)
			{
				maximized = 100;
				CustomThemeAtlasLoader::MyGetThemeInt(themeHandle, static_cast<int>(DWM_WINDOW_THEME_PART::TOPFRAME), 3, TMT_COLORIZATIONOPACITY, reinterpret_cast<int*>(&maximized));
			}
		}
		if (inactiveMaximized == 0xFFFFFFFE)
		{
			if (Shared::g_type == Shared::GlassType::Blur)
			{
				inactiveMaximized = 75;
			}
			else if (Shared::g_type == Shared::GlassType::Aero)
			{
				inactiveMaximized = 40;
			}
		}
		else if (inactiveMaximized == 0xFFFFFFFF)
		{
			if (themeHandle)
			{
				inactiveMaximized = 40;
				CustomThemeAtlasLoader::MyGetThemeInt(themeHandle, static_cast<int>(DWM_WINDOW_THEME_PART::TOPFRAME), 4, TMT_COLORIZATIONOPACITY, reinterpret_cast<int*>(&inactiveMaximized));
			}
		}

		Shared::g_colorizationOpacity = std::clamp(static_cast<float>(active) / 100.f, 0.f, 1.f);
		Shared::g_colorizationOpacityInactive = std::clamp(static_cast<float>(inactive) / 100.f, 0.f, 1.f);
		Shared::g_colorizationOpacityMaximized = std::clamp(static_cast<float>(maximized) / 100.f, 0.f, 1.f);
		Shared::g_colorizationOpacityInactiveMaximized = std::clamp(static_cast<float>(inactiveMaximized) / 100.f, 0.f, 1.f);

		active = 0, inactive = 0, maximized = 0, inactiveMaximized = 0;
		transparent = GlassEngine::GetDwordFromRegistry(L"ColorizationBaseTransparent", 0xFFFFFFFE);
		maximized = GlassEngine::GetDwordFromRegistry(L"ColorizationBaseMaximized", 0xFFFFFFFE);
		opaque = GlassEngine::GetDwordFromRegistry(L"ColorizationBaseOpaque", 0xFFFFFFFE);

		if (transparent == 0xFFFFFFFE)
		{
			if (Shared::g_type == Shared::GlassType::Blur)
			{
				transparent = 0x00000000;
			}
			else if (Shared::g_type == Shared::GlassType::Aero)
			{
				transparent = 0x00000000;
			}
		}
		else if (transparent == 0xFFFFFFFF)
		{
			if (themeHandle)
			{
				transparent = 0x00000000;
				CustomThemeAtlasLoader::MyGetThemeInt(themeHandle, static_cast<int>(DWM_WINDOW_THEME_PART::TOPFRAME), 1, TMT_COLORIZATIONCOLOR, reinterpret_cast<int*>(&transparent));
			}
		}
		if (maximized == 0xFFFFFFFE)
		{
			if (Shared::g_type == Shared::GlassType::Blur)
			{
				maximized = 0xFF000000;
			}
			else if (Shared::g_type == Shared::GlassType::Aero)
			{
				maximized = 0x00000000;
			}
		}
		else if (maximized == 0xFFFFFFFF)
		{
			if (themeHandle)
			{
				maximized = 0x00000000;
				CustomThemeAtlasLoader::MyGetThemeInt(themeHandle, static_cast<int>(DWM_WINDOW_THEME_PART::TOPFRAME), 3, TMT_COLORIZATIONCOLOR, reinterpret_cast<int*>(&maximized));
			}
		}
		if (opaque == 0xFFFFFFFE)
		{
			if (Shared::g_type == Shared::GlassType::Blur)
			{
				opaque = 0xFFDFDFDF;
			}
			else if (Shared::g_type == Shared::GlassType::Aero)
			{
				opaque = 0xFFDFDFDF;
			}
		}
		else if (opaque == 0xFFFFFFFF)
		{
			if (themeHandle)
			{
				opaque = 0xFFDFDFDF;
				CustomThemeAtlasLoader::MyGetThemeInt(themeHandle, static_cast<int>(DWM_WINDOW_THEME_PART::COMMON), 0, TMT_COLORIZATIONCOLOR, reinterpret_cast<int*>(&opaque));
			}
		}

		Shared::g_colorizationBaseTransparent = Color::FromArgb(transparent, false);
		Shared::g_colorizationBaseMaximized = Color::FromArgb(maximized, false);
		Shared::g_colorizationBaseOpaque = Color::FromArgb(opaque, false);
	}
}

// Window animation hooks. DWM animates window open, close, minimize and maximize itself and reads the motion from
// the theme class "Animations" through three uxtheme imports. Each detour calls the real function first. It changes
// the result only for storyboards 94, 95, 100 and 101, and only while Fluid window motion or the droplets are on
// (RefreshWindowMotion). Every other read passes through unchanged. The diagnostic log (ProbeLog) stays silent
// unless FluidGlassMotionDiagnostics = 1 in the DWM key. FluidGlassAnimProbe = 0 there turns these hooks off, and
// with them the DWM-native window animations.
namespace OpenGlass::CustomThemeAtlasLoader
{
	namespace
	{
		constexpr LPCSTR c_animationThemeDll{ "ext-ms-win-uxtheme-themes-l1-1-0.dll" };
		HookHelper::ImportHook g_animationProbeHook;

		HRESULT MyGetThemeAnimationProperty(
			HTHEME hTheme,
			int iStoryboardId,
			int iTargetId,
			TA_PROPERTY eProperty,
			VOID* pvProperty,
			DWORD cbSize,
			DWORD* pcbSizeOut
		);
		HRESULT MyGetThemeAnimationTransform(
			HTHEME hTheme,
			int iStoryboardId,
			int iTargetId,
			DWORD dwTransformIndex,
			TA_TRANSFORM* pTransform,
			DWORD cbSize,
			DWORD* pcbSizeOut
		);
		HRESULT MyGetThemeTimingFunction(
			HTHEME hTheme,
			int iTimingFunctionId,
			TA_TIMINGFUNCTION* pTimingFunction,
			DWORD cbSize,
			DWORD* pcbSizeOut
		);
		decltype(&MyGetThemeAnimationProperty) g_GetThemeAnimationProperty_Org{};
		decltype(&MyGetThemeAnimationTransform) g_GetThemeAnimationTransform_Org{};
		decltype(&MyGetThemeTimingFunction) g_GetThemeTimingFunction_Org{};

		// At most this many lines per second, so a storm of reads cannot slow DWM down.
		constexpr UINT c_probeLinesPerSecond{ 300 };
		std::atomic<ULONGLONG> g_probeWindowStart{};
		std::atomic<UINT> g_probeWindowCount{};
		std::atomic<UINT> g_probeSuppressed{};

		std::atomic<bool> g_motionDiagnostics{};
		std::atomic<bool> g_nativeAvailable{};
		std::atomic<bool> g_probeReady{};
		std::atomic<DWORD> g_motionSelection{};
		std::atomic<ULONGLONG> g_unsupportedUntil{};

		void ProbeLog(PCWSTR format, ...) noexcept
		{
			if (!g_motionDiagnostics.load(std::memory_order_relaxed))
			{
				return;
			}
			const ULONGLONG now = GetTickCount64();
			ULONGLONG start = g_probeWindowStart.load(std::memory_order_relaxed);
			if (now - start >= 1000 && g_probeWindowStart.compare_exchange_strong(start, now, std::memory_order_relaxed))
			{
				g_probeWindowCount.store(0, std::memory_order_relaxed);
				if (const UINT suppressed = g_probeSuppressed.exchange(0, std::memory_order_relaxed))
				{
					wchar_t note[96]{};
					_snwprintf_s(note, std::size(note), _TRUNCATE, L"[OpenGlass] AnimProbe t=%llu suppressed=%u\n", now, suppressed);
					OutputDebugStringW(note);
				}
			}
			if (g_probeWindowCount.fetch_add(1, std::memory_order_relaxed) >= c_probeLinesPerSecond)
			{
				g_probeSuppressed.fetch_add(1, std::memory_order_relaxed);
				return;
			}

			// _TRUNCATE: a long line is cut instead of reaching the invalid parameter handler inside DWM.
			wchar_t buffer[384]{};
			const int prefix = _snwprintf_s(buffer, std::size(buffer), _TRUNCATE, L"[OpenGlass] AnimProbe t=%llu tid=%lu ", now, GetCurrentThreadId());
			if (prefix < 0)
			{
				return;
			}
			va_list args;
			va_start(args, format);
			_vsnwprintf_s(buffer + prefix, std::size(buffer) - prefix, _TRUNCATE, format, args);
			va_end(args);
			OutputDebugStringW(buffer);
		}

		bool IsDropletOn() noexcept;

		HRESULT MyGetThemeAnimationProperty(
			HTHEME hTheme,
			int iStoryboardId,
			int iTargetId,
			TA_PROPERTY eProperty,
			VOID* pvProperty,
			DWORD cbSize,
			DWORD* pcbSizeOut
		)
		{
			const HRESULT hr = g_GetThemeAnimationProperty_Org(hTheme, iStoryboardId, iTargetId, eProperty, pvProperty, cbSize, pcbSizeOut);
			DWORD value{};
			if (SUCCEEDED(hr) && pvProperty && cbSize >= sizeof(value))
			{
				memcpy(&value, pvProperty, sizeof(value));
				// The droplet is the whole open and close (ApplyDropletInPlace), but DWM supplies the target of the
				// theme's opacity transform itself (TATF_TARGETVALUES_USER), so the 1 written there does not hold and the
				// window still fades. A fading window is drawn through a layer of its own: the droplet's first marker
				// then copies that empty layer instead of what is behind the window, the area turns black and fades, and
				// File Explorer's glass has nothing to show. Only the scale stays, as for the minimize and the restore.
				if (
					eProperty == TAP_TRANSFORMCOUNT &&
					iTargetId == 1 &&
					(iStoryboardId == 100 || iStoryboardId == 101) &&
					value > 1 &&
					IsDropletOn()
				)
				{
					value = 1;
					memcpy(pvProperty, &value, sizeof(value));
				}
			}
			ProbeLog(
				L"P sb=%d tg=%d prop=%d hr=%08lX v=0x%08lX\n",
				iStoryboardId, iTargetId, static_cast<int>(eProperty), static_cast<unsigned long>(hr), static_cast<unsigned long>(value)
			);
			return hr;
		}

		// Step 3: Fluid window motion. Off unless FluidGlassWindowMotion = 1 in the DWM key. Both values are read again
		// at most twice a second, so the motion can be switched and tuned while windows animate. Only storyboards 94,
		// 95, 100 and 101 change, and only the curves 71 to 74, which the theme uses for these four alone.
		std::atomic<bool> g_motionEnabled{};
		std::atomic<DWORD> g_motionSpeed{ 100 };
		// FluidGlassWindowDroplet: WindowMotionHandler draws the open, the close, the minimize and the restore as droplets
		// (storyboards 100, 101, 94 and 95).
		std::atomic<bool> g_dropletEnabled{};
		// FluidGlassWindowDropletMs, the open's length. Shared::GetWindowDropletMs gives the others (WindowMotionHandler
		// reads the same values).
		std::atomic<DWORD> g_dropletMs{ Shared::c_windowDropletDefaultMs };
		// DWM's own animation runs this much longer than the droplet. WindowMotionHandler starts the droplet's clock at
		// the first frame it draws, a few tens of ms after the animation starts, and the markers must outlive it.
		constexpr DWORD c_dropletTailMs{ 150 };

		// The minimize and restore droplets change storyboards 94 and 95 only for an animation that asked user32 for
		// its taskbar button and got one. CTopLevelWindow3D::StartAnimation calls GetWindowMinimizeRect for those two
		// types only (it is the only call in uDWM), right before it reads the storyboard on the same thread.
		// WindowMotionHandler skips a window without a button the same way.
		BOOL WINAPI MyGetWindowMinimizeRect(HWND hwnd, LPRECT rect);
		decltype(&MyGetWindowMinimizeRect) g_GetWindowMinimizeRect_Org{};
		HookHelper::ImportHook g_minimizeRectHook;
		std::atomic<DWORD> g_minimizeRectThread{};
		std::atomic<LONGLONG> g_minimizeRectAt{};

		BOOL WINAPI MyGetWindowMinimizeRect(HWND hwnd, LPRECT rect)
		{
			// uDWM ignores the result and reads the rectangle.
			const BOOL result = g_GetWindowMinimizeRect_Org(hwnd, rect);
			if (rect && rect->right > rect->left && rect->bottom > rect->top)
			{
				LARGE_INTEGER now{};
				QueryPerformanceCounter(&now);
				g_minimizeRectAt.store(now.QuadPart, std::memory_order_relaxed);
				g_minimizeRectThread.store(GetCurrentThreadId(), std::memory_order_relaxed);
				ProbeLog(L"M button=%ld,%ld,%ld,%ld\n", rect->left, rect->top, rect->right, rect->bottom);
			}
			else
			{
				ProbeLog(L"M no button\n");
			}
			return result;
		}

		// True while this thread reads the storyboard of a minimize or restore that just got its taskbar button.
		bool IsMinimizeWithButton() noexcept
		{
			if (g_minimizeRectThread.load(std::memory_order_relaxed) != GetCurrentThreadId())
			{
				return false;
			}
			LARGE_INTEGER now{};
			LARGE_INTEGER frequency{};
			QueryPerformanceCounter(&now);
			QueryPerformanceFrequency(&frequency);
			return now.QuadPart - g_minimizeRectAt.load(std::memory_order_relaxed) < frequency.QuadPart / 20;
		}

		void RefreshWindowMotion() noexcept
		{
			const ULONGLONG now = GetTickCount64();
			ULONGLONG last = g_motionReadAt.load(std::memory_order_relaxed);
			if (last && now - last < 500)
			{
				return;
			}
			if (!g_motionReadAt.compare_exchange_strong(last, now, std::memory_order_relaxed))
			{
				return;
			}
			const bool master = GlassEngine::GetDwordFromRegistry(L"FluidGlassMotion", 1) && MotionSettings::SystemAllowsMotion();
			g_motionDiagnostics.store(GlassEngine::GetDwordFromRegistry(L"FluidGlassMotionDiagnostics", 0) != 0, std::memory_order_relaxed);
			g_motionEnabled.store(master && GlassEngine::GetDwordFromRegistry(L"FluidGlassWindowMotion", 0), std::memory_order_relaxed);
			g_motionSelection.store(MotionSettings::Selection(GlassEngine::GetDwordFromRegistry), std::memory_order_relaxed);
			g_dropletEnabled.store(master && MotionSettings::NativeBuild() && MotionSettings::AppWindows(GlassEngine::GetDwordFromRegistry), std::memory_order_relaxed);
			g_dropletMs.store(
				std::clamp<DWORD>(GlassEngine::GetDwordFromRegistry(L"FluidGlassWindowDropletMs", Shared::c_windowDropletDefaultMs), 200, 2000),
				std::memory_order_relaxed
			);
			g_motionSpeed.store(
				std::clamp<DWORD>(GlassEngine::GetDwordFromRegistry(L"FluidGlassWindowMotionSpeed", 100), 50, 300),
				std::memory_order_relaxed
			);
		}

		bool IsDropletOn() noexcept
		{
			RefreshWindowMotion();
			return g_nativeAvailable.load(std::memory_order_relaxed) && g_probeReady.load(std::memory_order_relaxed) &&
				g_dropletEnabled.load(std::memory_order_relaxed) && GetTickCount64() >= g_unsupportedUntil.load(std::memory_order_relaxed);
		}

		// Speed is a percentage of the preset durations: 100 as designed, 150 slower, 75 faster.
		DWORD MotionMs(DWORD milliseconds) noexcept
		{
			return static_cast<DWORD>((static_cast<ULONGLONG>(milliseconds) * g_motionSpeed.load(std::memory_order_relaxed) + 50) / 100);
		}

		DWORD DropletDuration(int animationType) noexcept
		{
			return Shared::GetWindowDropletMs(animationType, g_dropletMs.load(std::memory_order_relaxed)) + c_dropletTailMs;
		}

		// A droplet (WindowMotionHandler) is the whole animation. DWM keeps the window in place and opaque longer than
		// the droplet, so the markers outlive it, and only scales it by 1 %, linearly (curves 71 and 72 below), so its
		// area changes and is redrawn on every frame while the droplet plays. The open grows from 0.99 to 1, the close
		// shrinks from 1 to 0.99 around the theme's origin.
		bool ApplyDropletInPlace(TA_TRANSFORM* transform, DWORD written, int animationType, float from, float to) noexcept
		{
			const DWORD duration = DropletDuration(animationType);
			if (transform->eTransformType == TATT_SCALE_2D && written >= sizeof(TA_TRANSFORM_2D))
			{
				auto& scale2d = *reinterpret_cast<TA_TRANSFORM_2D*>(transform);
				scale2d.rX = to;
				scale2d.rY = to;
				scale2d.rInitialX = from;
				scale2d.rInitialY = from;
				transform->dwStartTime = 0;
				transform->dwDurationTime = duration;
				return true;
			}
			if (transform->eTransformType == TATT_OPACITY && written >= sizeof(TA_TRANSFORM_OPACITY))
			{
				auto& opacity = *reinterpret_cast<TA_TRANSFORM_OPACITY*>(transform);
				opacity.rOpacity = 1.f;
				opacity.rInitialOpacity = 1.f;
				transform->dwStartTime = 0;
				transform->dwDurationTime = duration;
				return true;
			}
			return false;
		}

		// Minimize (storyboard 94: scale 1 to 0 and DWM's own move to the taskbar button). StartAnimation takes the move
		// from the button and fails the animation without the theme's user-target flag, so the move stays. It only
		// lasts as long as the droplet, and curve 73 below keeps the window near its place until the droplet has left
		// it. WindowMotionHandler draws over the whole way and takes the window's picture where DWM drew it.
		bool ApplyDropletMinimize(TA_TRANSFORM* transform) noexcept
		{
			transform->dwStartTime = 0;
			transform->dwDurationTime = DropletDuration(3);
			return true;
		}

		// Restore (storyboard 95: scale 0 to 1 and DWM's own move from the taskbar button). The move is over in 1 ms,
		// so the window is in place, with its picture, from the first frame. The scale goes from 0.99 to 1, linearly,
		// for as long as the droplet, so the window keeps being redrawn.
		bool ApplyDropletRestore(TA_TRANSFORM* transform, DWORD written) noexcept
		{
			transform->dwStartTime = 0;
			if (transform->eTransformType == TATT_TRANSLATE_2D)
			{
				transform->dwDurationTime = 1;
				return true;
			}
			if (transform->eTransformType == TATT_SCALE_2D && written >= sizeof(TA_TRANSFORM_2D))
			{
				auto& scale2d = *reinterpret_cast<TA_TRANSFORM_2D*>(transform);
				scale2d.rX = 1.f;
				scale2d.rY = 1.f;
				scale2d.rInitialX = 0.99f;
				scale2d.rInitialY = 0.99f;
			}
			transform->dwDurationTime = DropletDuration(5);
			return true;
		}

		bool ApplyWindowMotion(int storyboard, int target, TA_TRANSFORM* transform, DWORD written) noexcept
		{
			if (target != 1 || (storyboard != 94 && storyboard != 95 && storyboard != 100 && storyboard != 101))
			{
				return false;
			}
			if (IsDropletOn())
			{
				// CTopLevelWindow3D::GetAnimationIds: type 1 open reads 100, 6 close 101, 3 minimize 94, 5 restore 95.
				switch (storyboard)
				{
				case 100:
					return ApplyDropletInPlace(transform, written, 1, 0.99f, 1.f);
				case 101:
					return ApplyDropletInPlace(transform, written, 6, 1.f, 0.99f);
				case 94:
					if (IsMinimizeWithButton())
					{
						return ApplyDropletMinimize(transform);
					}
					break;
				default:
					if (IsMinimizeWithButton())
					{
						return ApplyDropletRestore(transform, written);
					}
					break;
				}
			}
			if (!g_motionEnabled.load(std::memory_order_relaxed))
			{
				return false;
			}
			const bool scale = transform->eTransformType == TATT_SCALE_2D && written >= sizeof(TA_TRANSFORM_2D);
			const bool opacity = transform->eTransformType == TATT_OPACITY;
			switch (storyboard)
			{
			case 100:	// Open. Windows: 0.8 to 1 in 250 ms, fade in over 83 ms.
				if (scale)
				{
					auto& scale2d = *reinterpret_cast<TA_TRANSFORM_2D*>(transform);
					scale2d.rInitialX = 0.88f;
					scale2d.rInitialY = 0.88f;
					transform->dwStartTime = 0;
					transform->dwDurationTime = MotionMs(320);
					return true;
				}
				if (opacity)
				{
					transform->dwStartTime = 0;
					transform->dwDurationTime = MotionMs(120);
					return true;
				}
				return false;
			case 101:	// Close. Windows: 1 to 0.95 in 175 ms, fade out from 25 ms over 150 ms.
				if (scale)
				{
					auto& scale2d = *reinterpret_cast<TA_TRANSFORM_2D*>(transform);
					scale2d.rX = 0.92f;
					scale2d.rY = 0.92f;
					transform->dwStartTime = 0;
					transform->dwDurationTime = MotionMs(240);
					return true;
				}
				if (opacity)
				{
					transform->dwStartTime = MotionMs(40);
					transform->dwDurationTime = MotionMs(200);
					return true;
				}
				return false;
			case 95:	// Grow: restore from the taskbar (animation type 5). Windows: 175 ms. DWM supplies the rectangles.
				transform->dwDurationTime = MotionMs(300);
				return true;
			default:	// 94, shrink: minimize (animation type 3). Windows: 167 ms.
				transform->dwDurationTime = MotionMs(280);
				return true;
			}
		}

		bool ApplyWindowMotionCurve(int timingFunction, TA_CUBIC_BEZIER& bezier) noexcept
		{
			if (IsDropletOn())
			{
				// Open, close and restore: linear, so the 1 % scale under the droplet changes on every frame until the
				// end. The restore's move is over in 1 ms anyway.
				if (timingFunction == 71 || timingFunction == 72 || (timingFunction == 74 && IsMinimizeWithButton()))
				{
					bezier.rX0 = 0.f; bezier.rY0 = 0.f; bezier.rX1 = 1.f; bezier.rY1 = 1.f;
					return true;
				}
				// Minimize: y = s^3 against x = 1 - (1 - s)^3. DWM's move to the button is under 0.1 % at the first frame
				// and about 10 % when the droplet ends, then DWM finishes it under the droplet's last frame.
				if (timingFunction == 73 && IsMinimizeWithButton())
				{
					bezier.rX0 = 1.f; bezier.rY0 = 0.f; bezier.rX1 = 1.f; bezier.rY1 = 0.f;
					return true;
				}
			}
			if (!g_motionEnabled.load(std::memory_order_relaxed))
			{
				return false;
			}
			switch (timingFunction)
			{
			case 71:	// Open. Windows: 0, 0, 0, 1.
				bezier.rX0 = 0.16f; bezier.rY0 = 1.f; bezier.rX1 = 0.3f; bezier.rY1 = 1.f;
				return true;
			case 72:	// Close. Windows: 1, 1, 0, 1.
				bezier.rX0 = 0.3f; bezier.rY0 = 0.f; bezier.rX1 = 0.8f; bezier.rY1 = 0.15f;
				return true;
			case 73:	// Shrink. Windows: 1, 0, 1, 1.
				bezier.rX0 = 0.4f; bezier.rY0 = 0.f; bezier.rX1 = 0.2f; bezier.rY1 = 1.f;
				return true;
			case 74:	// Grow. Windows: 0, 0, 0, 1.
				bezier.rX0 = 0.2f; bezier.rY0 = 0.9f; bezier.rX1 = 0.25f; bezier.rY1 = 1.f;
				return true;
			default:
				return false;
			}
		}

		HRESULT MyGetThemeAnimationTransform(
			HTHEME hTheme,
			int iStoryboardId,
			int iTargetId,
			DWORD dwTransformIndex,
			TA_TRANSFORM* pTransform,
			DWORD cbSize,
			DWORD* pcbSizeOut
		)
		{
			const HRESULT hr = g_GetThemeAnimationTransform_Org(hTheme, iStoryboardId, iTargetId, dwTransformIndex, pTransform, cbSize, pcbSizeOut);
			if (SUCCEEDED(hr) && pTransform && pcbSizeOut && cbSize >= sizeof(TA_TRANSFORM))
			{
				// Only the bytes uxtheme reports as written, at most eight floats after the header.
				const DWORD written = (std::min)(cbSize, *pcbSizeOut);
				const bool changed = ApplyWindowMotion(iStoryboardId, iTargetId, pTransform, written);
				if (!g_motionDiagnostics.load(std::memory_order_relaxed))
				{
					return hr;
				}
				float values[8]{};
				DWORD count{};
				if (written > sizeof(TA_TRANSFORM))
				{
					count = (std::min)(static_cast<DWORD>(std::size(values)), static_cast<DWORD>((written - sizeof(TA_TRANSFORM)) / sizeof(float)));
					memcpy(values, reinterpret_cast<const BYTE*>(pTransform) + sizeof(TA_TRANSFORM), count * sizeof(float));
				}
				ProbeLog(
					L"T sb=%d tg=%d i=%lu ov=%d type=%d tf=%lu start=%lu dur=%lu flags=%d n=%lu %g %g %g %g %g %g %g %g\n",
					iStoryboardId, iTargetId, dwTransformIndex, changed ? 1 : 0,
					static_cast<int>(pTransform->eTransformType), pTransform->dwTimingFunctionId,
					pTransform->dwStartTime, pTransform->dwDurationTime, static_cast<int>(pTransform->eFlags), count,
					values[0], values[1], values[2], values[3], values[4], values[5], values[6], values[7]
				);
			}
			else
			{
				ProbeLog(L"T sb=%d tg=%d i=%lu hr=%08lX\n", iStoryboardId, iTargetId, dwTransformIndex, static_cast<unsigned long>(hr));
			}
			return hr;
		}

		HRESULT MyGetThemeTimingFunction(
			HTHEME hTheme,
			int iTimingFunctionId,
			TA_TIMINGFUNCTION* pTimingFunction,
			DWORD cbSize,
			DWORD* pcbSizeOut
		)
		{
			const HRESULT hr = g_GetThemeTimingFunction_Org(hTheme, iTimingFunctionId, pTimingFunction, cbSize, pcbSizeOut);
			if (
				SUCCEEDED(hr) && pTimingFunction && pcbSizeOut &&
				cbSize >= sizeof(TA_CUBIC_BEZIER) && *pcbSizeOut >= sizeof(TA_CUBIC_BEZIER) &&
				pTimingFunction->eTimingFunctionType == TTFT_CUBIC_BEZIER
			)
			{
				auto& bezier = *reinterpret_cast<TA_CUBIC_BEZIER*>(pTimingFunction);
				const bool changed = ApplyWindowMotionCurve(iTimingFunctionId, bezier);
				ProbeLog(
					L"F id=%d ov=%d bezier %g %g %g %g\n",
					iTimingFunctionId, changed ? 1 : 0, bezier.rX0, bezier.rY0, bezier.rX1, bezier.rY1
				);
			}
			else
			{
				ProbeLog(L"F id=%d hr=%08lX\n", iTimingFunctionId, static_cast<unsigned long>(hr));
			}
			return hr;
		}

		bool IsInsideModule(HMODULE module, PVOID address) noexcept
		{
			const auto base = reinterpret_cast<ULONG_PTR>(module);
			const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module);
			const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
			const auto value = reinterpret_cast<ULONG_PTR>(address);
			return value >= base && value < base + nt->OptionalHeader.SizeOfImage;
		}

		// Same walk as HookHelper::ImportHook::Prepare, to read a delay import slot before hooking it.
		PVOID* FindDelayImportSlot(HMODULE module, LPCSTR dllName, LPCSTR functionName) noexcept
		{
			ULONG size{};
			auto descriptor = static_cast<PIMAGE_DELAYLOAD_DESCRIPTOR>(
				ImageDirectoryEntryToDataEx(module, TRUE, IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT, &size, nullptr)
			);
			if (!descriptor)
			{
				return nullptr;
			}
			const auto base = reinterpret_cast<PBYTE>(module);
			for (; descriptor->DllNameRVA; ++descriptor)
			{
				if (descriptor->Attributes.RvaBased != 1)
				{
					return nullptr;
				}
				if (_stricmp(reinterpret_cast<LPCSTR>(base + descriptor->DllNameRVA), dllName))
				{
					continue;
				}
				auto thunk = reinterpret_cast<PIMAGE_THUNK_DATA>(base + descriptor->ImportAddressTableRVA);
				auto nameThunk = reinterpret_cast<PIMAGE_THUNK_DATA>(base + descriptor->ImportNameTableRVA);
				for (; thunk->u1.Function; ++thunk, ++nameThunk)
				{
					if (IMAGE_SNAP_BY_ORDINAL(nameThunk->u1.Ordinal))
					{
						continue;
					}
					const auto importName = reinterpret_cast<PIMAGE_IMPORT_BY_NAME>(base + nameThunk->u1.AddressOfData)->Name;
					if (!strcmp(importName, functionName))
					{
						return reinterpret_cast<PVOID*>(&thunk->u1.Function);
					}
				}
			}
			return nullptr;
		}

		PVOID ReadSlot(PVOID* slot) noexcept
		{
			return ReadPointerAcquire(reinterpret_cast<PVOID volatile*>(slot));
		}

		// ImportHook saves the slot as the original. A delay import that DWM has not called yet still holds its delay
		// thunk, and calling that thunk from a hook can recurse or overwrite the hook, which fails fast at shutdown.
		// So each unresolved slot is resolved first the way DWM itself would, by one harmless call through it with a
		// theme handle we own. If a slot still points into uDWM afterwards, the probe stays off.
		bool ResolveAnimationImports() noexcept
		{
			const HMODULE module = uDWM::g_moduleHandle;
			PVOID* propertySlot = FindDelayImportSlot(module, c_animationThemeDll, "GetThemeAnimationProperty");
			PVOID* transformSlot = FindDelayImportSlot(module, c_animationThemeDll, "GetThemeAnimationTransform");
			PVOID* timingSlot = FindDelayImportSlot(module, c_animationThemeDll, "GetThemeTimingFunction");
			if (!propertySlot || !transformSlot || !timingSlot)
			{
				ProbeLog(L"off: import slots not found (%d %d %d)\n", propertySlot != nullptr, transformSlot != nullptr, timingSlot != nullptr);
				return false;
			}

			const bool propertyPending = IsInsideModule(module, ReadSlot(propertySlot));
			const bool transformPending = IsInsideModule(module, ReadSlot(transformSlot));
			const bool timingPending = IsInsideModule(module, ReadSlot(timingSlot));
			if (propertyPending || transformPending || timingPending)
			{
				const wil::unique_htheme animations{ OpenThemeData(nullptr, L"Animations") };
				const wil::unique_htheme timing{ OpenThemeData(nullptr, L"TimingFunction") };
				if (!animations || !timing)
				{
					ProbeLog(L"off: could not open the animation theme classes\n");
					return false;
				}
				DWORD written{};
				if (propertyPending)
				{
					DWORD value{};
					reinterpret_cast<decltype(&MyGetThemeAnimationProperty)>(ReadSlot(propertySlot))(
						animations.get(), 1, 1, TAP_FLAGS, &value, sizeof(value), &written
					);
				}
				if (transformPending)
				{
					alignas(8) BYTE transform[128]{};
					reinterpret_cast<decltype(&MyGetThemeAnimationTransform)>(ReadSlot(transformSlot))(
						animations.get(), 1, 1, 0, reinterpret_cast<TA_TRANSFORM*>(transform), sizeof(transform), &written
					);
				}
				if (timingPending)
				{
					alignas(8) BYTE function[64]{};
					reinterpret_cast<decltype(&MyGetThemeTimingFunction)>(ReadSlot(timingSlot))(
						timing.get(), 1, reinterpret_cast<TA_TIMINGFUNCTION*>(function), sizeof(function), &written
					);
				}
			}

			const bool stillPending =
				IsInsideModule(module, ReadSlot(propertySlot)) ||
				IsInsideModule(module, ReadSlot(transformSlot)) ||
				IsInsideModule(module, ReadSlot(timingSlot));
			ProbeLog(
				L"slots pending before=%d%d%d after=%d\n",
				propertyPending, transformPending, timingPending, stillPending
			);
			return !stillPending;
		}

		void StartAnimationProbe() noexcept
		{
			RefreshWindowMotion();
			if (!GlassEngine::GetDwordFromRegistry(L"FluidGlassAnimProbe", 1))
			{
				return;
			}
			if (!ResolveAnimationImports())
			{
				return;
			}
			const HRESULT hr = g_animationProbeHook.Prepare(
				uDWM::g_moduleHandle,
				std::initializer_list<HookHelper::ImportDllDetourInfo>
				{
					{
						c_animationThemeDll,
						std::initializer_list<HookHelper::ImportFunctionDetourInfo>
						{
							HookHelper::MakeImportDetour<&MyGetThemeAnimationProperty>("GetThemeAnimationProperty", &g_GetThemeAnimationProperty_Org),
							HookHelper::MakeImportDetour<&MyGetThemeAnimationTransform>("GetThemeAnimationTransform", &g_GetThemeAnimationTransform_Org),
							HookHelper::MakeImportDetour<&MyGetThemeTimingFunction>("GetThemeTimingFunction", &g_GetThemeTimingFunction_Org)
						}
					}
				},
				true
			);
			if (FAILED(hr))
			{
				ProbeLog(L"off: prepare failed hr=%08lX\n", static_cast<unsigned long>(hr));
				return;
			}
			HookHelper::GetCurrentHookTransaction().Apply(g_animationProbeHook);
			ProbeLog(L"on\n");

			// The minimize and restore droplets (IsMinimizeWithButton). A normal user32 import, no delay thunk.
			const HRESULT minimizeHr = g_minimizeRectHook.Prepare(
				uDWM::g_moduleHandle,
				std::initializer_list<HookHelper::ImportDllDetourInfo>
				{
					{
						"user32.dll",
						std::initializer_list<HookHelper::ImportFunctionDetourInfo>
						{
							HookHelper::MakeImportDetour<&MyGetWindowMinimizeRect>("GetWindowMinimizeRect", &g_GetWindowMinimizeRect_Org)
						}
					}
				}
			);
			if (FAILED(minimizeHr))
			{
				ProbeLog(L"minimize button hook off: prepare failed hr=%08lX\n", static_cast<unsigned long>(minimizeHr));
				return;
			}
			HookHelper::GetCurrentHookTransaction().Apply(g_minimizeRectHook);
			g_probeReady.store(true, std::memory_order_relaxed);
		}
	}
}

bool CustomThemeAtlasLoader::WindowMotionEnabled() noexcept
{
	return IsDropletOn();
}

bool CustomThemeAtlasLoader::MotionDiagnosticsEnabled() noexcept
{
	return g_motionDiagnostics.load(std::memory_order_relaxed);
}

DWORD CustomThemeAtlasLoader::WindowMotionDuration() noexcept
{
	return g_dropletMs.load(std::memory_order_relaxed);
}

DWORD CustomThemeAtlasLoader::WindowMotionSelection() noexcept
{
	return g_motionSelection.load(std::memory_order_relaxed);
}

void CustomThemeAtlasLoader::SetWindowMotionAvailable(bool available) noexcept
{
	g_nativeAvailable.store(available, std::memory_order_relaxed);
	g_motionReadAt.store(0, std::memory_order_relaxed);
}

void CustomThemeAtlasLoader::NoteUnsupportedMotionTarget() noexcept
{
	// Storyboards are process-wide. On mixed displays favour native colours over SDR clamping.
	// Keep the fallback briefly after the last incompatible desktop draw, including display changes.
	const auto now = GetTickCount64();
	if (g_unsupportedUntil.load(std::memory_order_relaxed) < now + 4000)
	{
		g_unsupportedUntil.store(now + 5000, std::memory_order_relaxed);
	}
}

void CustomThemeAtlasLoader::Startup()
{
	const auto build_before_w10_2004 = uDWM::g_versionInfo.build < os::build_w10_2004;
	FAIL_FAST_IF_FAILED(g_themeImportHook.Prepare(
		uDWM::g_moduleHandle,
		std::initializer_list<HookHelper::ImportDllDetourInfo>
		{
			{
				"ext-ms-win-uxtheme-themes-l1-1-0.dll",
				std::initializer_list<HookHelper::ImportFunctionDetourInfo>
				{
					HookHelper::MakeImportDetour<&MyGetThemeMargins>("GetThemeMargins", &g_GetThemeMargins_Org),
					HookHelper::MakeImportDetour<&MyGetThemeInt>("GetThemeInt", &g_GetThemeInt_Org),
					HookHelper::MakeImportDetour<&MyGetThemeColor>("GetThemeColor", &g_GetThemeColor_Org)
				}
			},
			{
				build_before_w10_2004 ? "UxTheme.dll" : "ext-ms-win-uxtheme-themes-l1-1-2.dll",
				std::initializer_list<HookHelper::ImportFunctionDetourInfo>
				{
					HookHelper::MakeImportDetour<&MyGetThemeStream>("GetThemeStream", &g_GetThemeStream_Org),
					HookHelper::MakeImportDetour<&MyGetThemeRect>("GetThemeRect", &g_GetThemeRect_Org)
				}
			}
		},
		true
	));
	HookHelper::GetCurrentHookTransaction().Apply(g_themeImportHook);
	StartAnimationProbe();
}
void CustomThemeAtlasLoader::Activate()
{
	PostMessageW(GlassEngine::GetDwmNotificationWindow(), WM_THEMECHANGED, 0, 0);
}
void CustomThemeAtlasLoader::Shutdown()
{
	g_probeReady.store(false, std::memory_order_relaxed);
	HookHelper::GetCurrentHookTransaction().Apply(g_themeImportHook);
	if (g_animationProbeHook.IsInstalled())
	{
		HookHelper::GetCurrentHookTransaction().Apply(g_animationProbeHook);
	}
	if (g_minimizeRectHook.IsInstalled())
	{
		HookHelper::GetCurrentHookTransaction().Apply(g_minimizeRectHook);
	}
}
void CustomThemeAtlasLoader::Deactivate()
{
	SendMessageW(GlassEngine::GetDwmNotificationWindow(), WM_THEMECHANGED, 0, 0);
	UnloadTheme();
}
