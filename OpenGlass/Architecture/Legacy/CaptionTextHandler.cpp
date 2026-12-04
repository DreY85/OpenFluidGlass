#include "pch.h"
#include "MsstyleInternals.hpp"
#include "CaptionTextHandler.hpp"
#include "Shared.hpp"
#include "GlassKernel.hpp"
#include "Util.hpp"
#include "uDwmProjection.hpp"
#include "dwmcoreProjection.hpp"
#include "dcompPrivates.hpp"
#include "CustomThemeAtlasLoader.hpp"
// Header only: the File Explorer labels and the window titles share the same engraving strengths.
#include "../../../OpenGlassTaskbar/engraving.h"

using namespace OpenGlass;
namespace OpenGlass::CaptionTextHandler
{
	int WINAPI MyDrawTextW(
		HDC hdc,
		LPCWSTR lpchText,
		int cchText,
		LPRECT lprc,
		UINT format
	);
	HBITMAP WINAPI MyCreateBitmap(
		int nWidth,
		int nHeight,
		UINT nPlanes,
		UINT nBitCount,
		const void* lpBits
	);
	HRESULT MyIWICImagingFactory2_CreateBitmapFromHBITMAP(
		IWICImagingFactory2* This,
		HBITMAP hBitmap,
		HPALETTE hPalette,
		WICBitmapAlphaChannelOption options,
		IWICBitmap** ppIBitmap
	);
	HRESULT MyCText_ValidateResources(uDWM::CText* This);
	HRESULT MyCText_InitializeVisualTreeClone(uDWM::CText* This, uDWM::CText* clonedVisual, UINT cloneOption);
	HRESULT MyCText_CloneVisualTree(uDWM::CText* This, uDWM::CText** clonedVisual, bool unknown1, bool unknown2, bool unknown3);
	HRESULT MyCText_scalar_deleting_destructor(uDWM::CText* This, BYTE flag);
	HRESULT MyCChannel_MatrixTransformUpdate(dwmcore::CChannel* This, UINT handleId, MilMatrix3x2D* matrix);

	void MyID2D1DeviceContext_DrawTextLayout(
		ID2D1DeviceContext* This,
		D2D1_POINT_2F origin,
		IDWriteTextLayout* textLayout,
		ID2D1Brush* defaultFillBrush,
		D2D1_DRAW_TEXT_OPTIONS options
	);
	HRESULT MyICompositionGraphicsDevice_CreateDrawingSurface(
		abi::ICompositionGraphicsDevice* This,
		abi::Size sizePixels,
		abi::DirectXPixelFormat pixelFormat,
		abi::DirectXAlphaMode alphaMode,
		abi::ICompositionDrawingSurface** result
	);
	HRESULT MyICompositionSurfaceBrush2_put_Offset(
		abi::ICompositionSurfaceBrush2* This,
		abi::Vector2 value
	);
	HRESULT MyCDWriteText_ValidateVisual(uDWM::CDWriteText* This);
	HRESULT MyCDWriteText_UpdateOffset(uDWM::CDWriteText* This);
	HRESULT MyCDWriteText_SetSize(uDWM::CDWriteText* This, const SIZE* size);
	HRESULT MyCDWriteText_InitializeVisualTreeClone(uDWM::CDWriteText* This, uDWM::CDWriteText* clonedVisual, UINT cloneOption);
	HRESULT MyCDWriteText_scalar_deleting_destructor(uDWM::CDWriteText* This, BYTE flag);

	decltype(&MyDrawTextW) g_DrawTextW_Org{ nullptr };
	decltype(&MyCreateBitmap) g_CreateBitmap_Org{ nullptr };
	HookHelper::ImportHook g_textImportHooks;
	decltype(&MyIWICImagingFactory2_CreateBitmapFromHBITMAP) g_IWICImagingFactory2_CreateBitmapFromHBITMAP_Org{ nullptr };
	Projection::Detour<uDWM::Symbol_CText_ValidateResources, &MyCText_ValidateResources> g_CText_ValidateResources_Org{};
	Projection::Detour<uDWM::Symbol_CText_InitializeVisualTreeClone, &MyCText_InitializeVisualTreeClone> g_CText_InitializeVisualTreeClone_Org{};
	Projection::Detour<uDWM::Symbol_CText_CloneVisualTree, &MyCText_CloneVisualTree> g_CText_CloneVisualTree_Org{};
	decltype(&MyCText_scalar_deleting_destructor) g_CText_scalar_deleting_destructor_Org{ nullptr };
	decltype(&MyCText_scalar_deleting_destructor)* g_CText_scalar_deleting_destructor_Org_Address{ nullptr };
	HookHelper::PointerHook<&MyCText_scalar_deleting_destructor> g_CText_scalar_deleting_destructor_Hook;
	Projection::Detour<dwmcore::Symbol_CChannel_MatrixTransformUpdate, &MyCChannel_MatrixTransformUpdate> g_CChannel_MatrixTransformUpdate_Org{};
	decltype(&MyIWICImagingFactory2_CreateBitmapFromHBITMAP)* g_IWICImagingFactory2_CreateBitmapFromHBITMAP_Org_Address{ nullptr };
	HookHelper::PointerHook<&MyIWICImagingFactory2_CreateBitmapFromHBITMAP> g_IWICImagingFactory2_CreateBitmapFromHBITMAP_Hook;

	decltype(&MyID2D1DeviceContext_DrawTextLayout) g_ID2D1DeviceContext_DrawTextLayout_Org{ nullptr };
	decltype(&MyID2D1DeviceContext_DrawTextLayout)* g_ID2D1DeviceContext_DrawTextLayout_Org_Address{ nullptr };
	HookHelper::PointerHook<&MyID2D1DeviceContext_DrawTextLayout> g_ID2D1DeviceContext_DrawTextLayout_Hook;
	decltype(&MyICompositionGraphicsDevice_CreateDrawingSurface) g_ICompositionGraphicsDevice_CreateDrawingSurface_Org{ nullptr };
	decltype(&MyICompositionGraphicsDevice_CreateDrawingSurface)* g_ICompositionGraphicsDevice_CreateDrawingSurface_Org_Address{ nullptr };
	HookHelper::PointerHook<&MyICompositionGraphicsDevice_CreateDrawingSurface> g_ICompositionGraphicsDevice_CreateDrawingSurface_Hook;
	decltype(&MyICompositionSurfaceBrush2_put_Offset) g_ICompositionSurfaceBrush2_put_Offset_Org{ nullptr };
	decltype(&MyICompositionSurfaceBrush2_put_Offset)* g_ICompositionSurfaceBrush2_put_Offset_Org_Address{ nullptr };
	HookHelper::PointerHook<&MyICompositionSurfaceBrush2_put_Offset> g_ICompositionSurfaceBrush2_put_Offset_Hook;
	Projection::Detour<uDWM::Symbol_CDWriteText_ValidateVisual, &MyCDWriteText_ValidateVisual> g_CDWriteText_ValidateVisual_Org{};
	decltype(&MyCDWriteText_UpdateOffset) g_CDWriteText_UpdateOffset_Org{ nullptr };
	decltype(&MyCDWriteText_UpdateOffset)* g_CDWriteText_UpdateOffset_Org_Address{ nullptr };
	HookHelper::PointerHook<&MyCDWriteText_UpdateOffset> g_CDWriteText_UpdateOffset_Hook;
	decltype(&MyCDWriteText_SetSize) g_CDWriteText_SetSize_Org{ nullptr };
	decltype(&MyCDWriteText_SetSize)* g_CDWriteText_SetSize_Org_Address{ nullptr };
	HookHelper::PointerHook<&MyCDWriteText_SetSize> g_CDWriteText_SetSize_Hook;
	Projection::Detour<uDWM::Symbol_CDWriteText_InitializeVisualTreeClone, &MyCDWriteText_InitializeVisualTreeClone> g_CDWriteText_InitializeVisualTreeClone_Org{};
	decltype(&MyCDWriteText_scalar_deleting_destructor) g_CDWriteText_scalar_deleting_destructor_Org{ nullptr };
	decltype(&MyCDWriteText_scalar_deleting_destructor)* g_CDWriteText_scalar_deleting_destructor_Org_Address{ nullptr };
	HookHelper::PointerHook<&MyCDWriteText_scalar_deleting_destructor> g_CDWriteText_scalar_deleting_destructor_Hook;


	static union
	{
		uDWM::CText* g_textVisual;
		uDWM::CDWriteText* g_dwriteTextVisual;
	};
	uDWM::CTopLevelWindow* g_window{ nullptr };

	bool g_isTrimmed{ false };
	// original sizes, no glow included
	static union
	{
		SIZE g_textSize;
		abi::Size g_textSizeF;
	};
	COLORREF g_captionActiveColor{};
	COLORREF g_captionInactiveColor{};
	COLORREF g_captionActiveColorMaximized{};
	COLORREF g_captionInactiveColorMaximized{};
	MARGINS g_contentMargins{}, g_sizingMargins{};

	struct CWindowState : Util::ComRefCounted<CWindowState>
	{
		uDWM::CVisual* sourceVisual{};
		bool active{};
		bool maximized{};
		bool light{ true };
		LONG windowRectLeft{};
	};
	using CWindowStatePtr = winrt::com_ptr<CWindowState>;
	std::unordered_map<uDWM::CVisual*, CWindowStatePtr> g_textVisualStateMap{};

	CWindowStatePtr GetOrCreateWindowState(uDWM::CVisual* visual)
	{
		auto& state = g_textVisualStateMap[visual];
		if (!state)
		{
			state = Util::make_com_ptr<CWindowState>();
			state->sourceVisual = visual;
		}

		return state;
	}

	const CWindowState& GetWindowState(uDWM::CVisual* visual)
	{
		static const CWindowState defaultState{};
		const auto it = g_textVisualStateMap.find(visual);
		return it == g_textVisualStateMap.end() || !it->second ? defaultState : *it->second;
	}

	void ShareWindowState(uDWM::CVisual* source, uDWM::CVisual* clone)
	{
		if (source && clone)
		{
			// The source remains authoritative; preview containers must not replace its active state.
			g_textVisualStateMap[clone] = GetOrCreateWindowState(source);
		}
	}
	winrt::com_ptr<ID2D1DCRenderTarget> g_textGlowRT{};
	winrt::com_ptr<ID2D1Bitmap1> g_textGlowD2DBitmap{};
	winrt::com_ptr<ID2D1Effect> g_textGlowEffect{};
	winrt::com_ptr<ID2D1Effect> g_textMorphologyEffect{};

	COLORREF g_textGlowColor{};

	int g_textGlowSize{};
	int g_textGlowIntensity{};
	int g_centerCaption{ 0 };
	bool g_boldCaption{ false };
	// Fluid Glass: the title text style (0 standard, 1 engraved, 2 etched) and the File Explorer text colour of each
	// mode, 0xFFFFFFFF while the user keeps the system colour.
	int g_titleTextStyle{ 0 };
	COLORREF g_titleColorLight{ 0xFFFFFFFF };
	COLORREF g_titleColorDark{ 0xFFFFFFFF };
	// Bold glyphs are a little wider than the regular ones uDWM measured the title with.
	constexpr float c_boldWidening{ 1.08f };

	bool IsLightColor(COLORREF color)
	{
		return 0.2126 * GetRValue(color) + 0.7152 * GetGValue(color) + 0.0722 * GetBValue(color) > 140.0;
	}

	// Windows dark or light mode for apps, read from the user's Personalize key that the service hands DWM.
	bool AppsUseDarkMode()
	{
		DWORD value{ 1 }, size{ sizeof(value) };
		RegGetValueW(GlassEngine::GetPersonalizeKey(), nullptr, L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &value, &size);
		return value == 0;
	}
	int CaptionCenterOffset(double visualWidth, double textWidth, double visualX, double parentWidth, double scale)
	{
		const int localOffset = std::max(
			static_cast<int>((visualWidth - textWidth) / 2.0),
			0
		);
		if (g_centerCaption <= 0 || g_isTrimmed)
			return 0;

		if (g_centerCaption == 1)
			return localOffset;

		// Win8 centers against the parent visual and uses a small scale-adjusted
		// guard band before falling back to the local visual width.
		int parentOffset = static_cast<int>((parentWidth - textWidth) / 2.0) - static_cast<int>(visualX);
		if (static_cast<double>(parentOffset + static_cast<int>(textWidth)) + scale * 5.0 > visualWidth)
			parentOffset = localOffset;

		return std::max(parentOffset, 0);
	}


	void CalculateRealizedTextGlowParams(int textGlowMode);
}

int WINAPI CaptionTextHandler::MyDrawTextW(
	HDC hdc,
	LPCWSTR lpchText,
	int cchText,
	LPRECT lprc,
	UINT format
)
{
	int result{ 0 };
	auto drawTextCallback = [](HDC hdc, LPWSTR pszText, int cchText, LPRECT prc, UINT dwFlags, LPARAM lParam) static -> int
	{
		return *reinterpret_cast<int*>(lParam) = g_DrawTextW_Org(hdc, pszText, cchText, prc, dwFlags);
	};

	if ((format & DT_CALCRECT))
	{
		result = g_DrawTextW_Org(hdc, lpchText, cchText, lprc, format);

		if ((format & DT_END_ELLIPSIS) != 0)
		{
			RECT rawTextRect{};
			g_DrawTextW_Org(hdc, lpchText, cchText, &rawTextRect, DT_CALCRECT | DT_NOPREFIX | DT_SINGLELINE);
			g_isTrimmed = wil::rect_width(*lprc) < wil::rect_width(rawTextRect);
		}

		return result;
	}
	// clear the background, so the text can be shown transparent
	// with this hack, we don't need to hook FillRect any more
	BITMAP bmp{};
	if (GetObjectW(GetCurrentObject(hdc, OBJ_BITMAP), sizeof(bmp), &bmp) && bmp.bmBits)
	{
		memset(bmp.bmBits, 0, 4 * bmp.bmWidth * bmp.bmHeight);
	}

	OffsetRect(lprc, g_textGlowSize, g_textGlowSize);

	const auto& windowState = GetWindowState(g_textVisual);
	const auto textColor = GetTextColor(hdc);
	const auto textColorOverride = windowState.active ? (windowState.maximized ? g_captionActiveColorMaximized : g_captionActiveColor) : (windowState.maximized ? g_captionInactiveColorMaximized : g_captionInactiveColor);
	DTTOPTS options
	{
		sizeof(DTTOPTS),
		DTT_TEXTCOLOR | DTT_COMPOSITED | DTT_CALLBACK | DTT_GLOWSIZE,
		textColorOverride != 0xFFFFFFFF ? textColorOverride : textColor,
		0,
		0,
		0,
		{},
		0,
		0,
		0,
		0,
		FALSE,
		0,
		drawTextCallback,
		(LPARAM)&result
	};

	auto glowDrawRect = *lprc;

	if (Shared::g_textGlowMode == 1 || Shared::g_textGlowMode == 2)
	{
		glowDrawRect.left -= g_contentMargins.cxLeftWidth;
		glowDrawRect.top -= g_contentMargins.cyTopHeight;
		glowDrawRect.right += g_contentMargins.cxRightWidth;
		glowDrawRect.bottom += g_contentMargins.cyBottomHeight;
	}
	else if (LOWORD(Shared::g_textGlowMode) == 3)
	{
		options.iGlowSize = g_textGlowSize;
		glowDrawRect.left -= g_textGlowSize;
		glowDrawRect.top -= g_textGlowSize;
		glowDrawRect.right += g_textGlowSize;
		glowDrawRect.bottom += g_textGlowSize;
	}

	const auto calcGlowClipRect = [&windowState](LPCRECT lprc, RECT& glowClipRect, bool mirrored)
	{
		LONG offset = 0;
		offset += windowState.windowRectLeft;
		offset -= g_textVisual->GetX();
		// Keep the glow clip rect aligned with the same centering offset as the text.
		offset -= CaptionCenterOffset(
			static_cast<DOUBLE>(g_textVisual->GetWidth()),
			static_cast<DOUBLE>(g_textSize.cx),
			static_cast<DOUBLE>(g_textVisual->GetX()),
			static_cast<DOUBLE>(g_textVisual->GetTransformParent()->GetWidth()),
			g_textVisual->GetScale().width
		);
		if (!mirrored)
		{
			glowClipRect.left = std::max(
				glowClipRect.left,
				lprc->left +
				offset
			);
		}
		else
		{
			glowClipRect.right = std::min(
				glowClipRect.right,
				lprc->right -
				offset
			);
		}
	};

	auto glowClipRect = glowDrawRect;
	calcGlowClipRect(lprc, glowClipRect, g_textVisual->IsRTLMirrored());

	SaveDC(hdc);
	const auto dcPaintScope = wil::scope_exit([hdc]
	{
		RestoreDC(hdc, -1);
	});
	IntersectClipRect(hdc, glowClipRect.left, glowClipRect.top, glowClipRect.right, glowClipRect.bottom);

	// The theme's light glow would wash out light text, so it only goes behind dark text.
	if (!IsLightColor(options.crText) && (Shared::g_textGlowMode == 1 || Shared::g_textGlowMode == 2))
	{
		if (!g_textGlowRT)
		{
			winrt::com_ptr<ID2D1Factory> factory{};
			uDWM::CDesktopManager::GetInstance()->GetD2DDevice()->GetFactory(factory.put());
			D2D1_RENDER_TARGET_PROPERTIES properties = D2D1::RenderTargetProperties(
				D2D1_RENDER_TARGET_TYPE_SOFTWARE,
				D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)
			);
			THROW_IF_FAILED(
				factory->CreateDCRenderTarget(
					&properties,
					g_textGlowRT.put()
				)
			);
		}
		winrt::com_ptr<ID2D1DeviceContext> context{};
		THROW_IF_FAILED(g_textGlowRT->QueryInterface(context.put()));
		if (!g_textGlowD2DBitmap)
		{
			THROW_IF_FAILED(
				context->CreateBitmap(
					D2D1::SizeU(
						Shared::g_textGlowBitmapInfo.bmiHeader.biWidth,
						-Shared::g_textGlowBitmapInfo.bmiHeader.biHeight
					),
					Shared::g_textGlowBitmapPixels,
					Shared::g_textGlowBitmapInfo.bmiHeader.biWidth * 4,
					D2D1::BitmapProperties1(
						D2D1_BITMAP_OPTIONS_NONE,
						D2D1::PixelFormat(
							DXGI_FORMAT_B8G8R8A8_UNORM,
							D2D1_ALPHA_MODE_PREMULTIPLIED
						)
					),
					g_textGlowD2DBitmap.put()
				)
			);
		}

		RECT targetRect
		{
			lprc->left - g_textGlowSize,
			lprc->top - g_textGlowSize,
			lprc->right + g_textGlowSize,
			lprc->bottom + g_textGlowSize
		};
		g_textGlowRT->BindDC(hdc, &targetRect);
		g_textGlowRT->BeginDraw();
		Util::DrawNineGridBitmap(
			context.get(),
			g_textGlowD2DBitmap.get(),
			D2D1::RectF(
				static_cast<float>(glowDrawRect.left),
				static_cast<float>(glowDrawRect.top),
				static_cast<float>(glowDrawRect.right),
				static_cast<float>(glowDrawRect.bottom)
			),
			g_sizingMargins,
			Shared::g_textGlowMode == 2 ? (windowState.active ? (windowState.maximized ? Shared::g_glowOpacityMaximized : Shared::g_glowOpacity) : (windowState.maximized ? Shared::g_glowOpacityInactiveMaximized : Shared::g_glowOpacityInactive)) : 1.f
		);
		LOG_IF_FAILED(g_textGlowRT->EndDraw());
		/*{
			FrameRect(
				hdc,
				&glowClipRect,
				GetStockBrush(WHITE_BRUSH)
			);
		}*/
	}

	wil::unique_htheme hTheme{ OpenThemeData(nullptr, L"CompositedWindow::Window") };
	if (hTheme)
	{
		THROW_IF_FAILED(
			DrawThemeTextEx(
				hTheme.get(),
				hdc,
				0,
				0,
				lpchText,
				cchText,
				format,
				lprc,
				&options
			)
		);
	}
	else
	{
		THROW_HR_IF_NULL(E_FAIL, hTheme);
		result = g_DrawTextW_Org(hdc, lpchText, cchText, lprc, format);
	}

	// override that so we can use the correct param in CDrawImageInstruction::Create
	lprc->left -= g_textGlowSize;
	lprc->top -= g_textGlowSize;
	lprc->right += g_textGlowSize;
	lprc->bottom += g_textGlowSize;

	return result;
}
HBITMAP WINAPI CaptionTextHandler::MyCreateBitmap(
	int nWidth,
	int nHeight,
	[[maybe_unused]] UINT nPlanes,
	[[maybe_unused]] UINT nBitCount,
	[[maybe_unused]] const void* lpBits
)
{
	if (!g_textVisual)
	{
		return g_CreateBitmap_Org(nWidth, nHeight, nPlanes, nBitCount, lpBits);
	}

	g_textSize = { nWidth, nHeight };
	nWidth += g_textGlowSize * 2;
	nHeight += g_textGlowSize * 2;

	PVOID bits{ nullptr };
	BITMAPINFO bitmapInfo{ {sizeof(bitmapInfo.bmiHeader), nWidth, -nHeight, 1, 32, BI_RGB} };
	HBITMAP bitmap{ CreateDIBSection(nullptr, &bitmapInfo, DIB_RGB_COLORS, &bits, nullptr, 0) };
	memset(bits, 0, sizeof(nWidth * nHeight * 4));

	return bitmap;
}
HRESULT CaptionTextHandler::MyIWICImagingFactory2_CreateBitmapFromHBITMAP(
	IWICImagingFactory2* This,
	HBITMAP hBitmap,
	HPALETTE hPalette,
	[[maybe_unused]] WICBitmapAlphaChannelOption options,
	IWICBitmap** ppIBitmap
)
{
	return g_IWICImagingFactory2_CreateBitmapFromHBITMAP_Org(
		This,
		hBitmap,
		hPalette,
		WICBitmapAlphaChannelOption::WICBitmapUsePremultipliedAlpha,
		ppIBitmap
	);
}

HRESULT CaptionTextHandler::MyCText_ValidateResources(uDWM::CText* This)
{
	if (g_centerCaption)
	{
		// update alignment transform
		This->SetDirtyFlags(0x8000);
		// redraw the text to get the width and height
		This->SetDirtyFlags(0x1000);
	}
	if (!g_CText_scalar_deleting_destructor_Org)
	{
		g_CText_scalar_deleting_destructor_Org_Address = HookHelper::get_vftable_from<decltype(g_CText_scalar_deleting_destructor_Org)>(This);
		g_CText_scalar_deleting_destructor_Hook.AttachOnce(g_CText_scalar_deleting_destructor_Org_Address, &g_CText_scalar_deleting_destructor_Org);
	}
	if (g_window = uDWM::TryGetWindowFromVisual(This); g_window && g_window->GetData())
	{
		const auto windowState = GetOrCreateWindowState(This);
		if (windowState->sourceVisual == This)
		{
			windowState->active = g_window->TreatAsActiveWindow();
			windowState->maximized = g_window->TreatAsMaximized();
			windowState->light = GlassKernel::IsLightWindow(g_window->GetData());

			RECT windowRect{};
			g_window->GetActualWindowRect(&windowRect, true, false, true);
			windowState->windowRectLeft = windowRect.left;
		}
	}
	g_textVisual = This;
	const auto hr = g_CText_ValidateResources_Org(This);
	g_textVisual = nullptr;
	g_window = nullptr;

	return hr;
}
HRESULT CaptionTextHandler::MyCText_InitializeVisualTreeClone(uDWM::CText* This, uDWM::CText* clonedVisual, UINT cloneOption)
{
	ShareWindowState(This, clonedVisual);
	const auto result = g_CText_InitializeVisualTreeClone_Org(This, clonedVisual, cloneOption);
	if (FAILED(result))
	{
		g_textVisualStateMap.erase(clonedVisual);
	}
	return result;
}
HRESULT CaptionTextHandler::MyCText_CloneVisualTree(uDWM::CText* This, uDWM::CText** clonedVisual, bool unknown1, bool unknown2, bool unknown3)
{
	const auto result = g_CText_CloneVisualTree_Org(This, clonedVisual, unknown1, unknown2, unknown3);
	if (SUCCEEDED(result) && clonedVisual && *clonedVisual)
	{
		ShareWindowState(This, *clonedVisual);
	}
	return result;
}
HRESULT CaptionTextHandler::MyCText_scalar_deleting_destructor(uDWM::CText* This, BYTE flag)
{
	g_textVisualStateMap.erase(This);
	return g_CText_scalar_deleting_destructor_Org(This, flag);
}
HRESULT CaptionTextHandler::MyCChannel_MatrixTransformUpdate(dwmcore::CChannel* This, UINT handleId, MilMatrix3x2D* matrix)
{
	if (g_textVisual)
	{
		matrix->DX -= static_cast<DOUBLE>(g_textGlowSize);
		matrix->DY -= static_cast<DOUBLE>(g_textGlowSize);

		// Apply the same CenterCaption offset to the legacy text transform.
		const DOUBLE offset = static_cast<DOUBLE>(CaptionCenterOffset(
			static_cast<DOUBLE>(g_textVisual->GetWidth()),
			static_cast<DOUBLE>(g_textSize.cx),
			static_cast<DOUBLE>(g_textVisual->GetX()),
			static_cast<DOUBLE>(g_textVisual->GetTransformParent()->GetWidth()),
			g_textVisual->GetScale().width
		));
		if (offset > 0.0)
		{
			matrix->DX += g_textVisual->IsRTLMirrored() ? -offset : offset;
		}
	}

	return g_CChannel_MatrixTransformUpdate_Org(This, handleId, matrix);
}

namespace
{
	static_assert(sizeof(DWRITE_MATRIX) == sizeof(D2D1_MATRIX_3X2_F));

	// One glyph run of a title, placed and snapped the way DrawTextLayout places it. The edges of a title are made from
	// these runs alone, so equal runs drawn the same way get equal edges.
	struct PlacedGlyphRun
	{
		winrt::com_ptr<IDWriteFontFace> face{};
		float emSize{};
		BOOL sideways{};
		UINT32 bidiLevel{};
		D2D1_POINT_2F baseline{};
		std::vector<UINT16> indices{};
		std::vector<float> advances{};
		std::vector<DWRITE_GLYPH_OFFSET> offsets{};

		// Kept runs stand relative to the first run of their title, so a thousandth of a pixel is float rounding.
		bool SameAs(const PlacedGlyphRun& other) const
		{
			return std::abs(baseline.x - other.baseline.x) <= 1e-3f && std::abs(baseline.y - other.baseline.y) <= 1e-3f && SameGlyphs(other);
		}
		// The same letters, wherever they stand.
		bool SameGlyphs(const PlacedGlyphRun& other) const
		{
			if (
				emSize != other.emSize || sideways != other.sideways || bidiLevel != other.bidiLevel ||
				indices != other.indices || advances != other.advances || offsets.size() != other.offsets.size()
			)
			{
				return false;
			}
			for (size_t i = 0; i < offsets.size(); i++)
			{
				if (offsets[i].advanceOffset != other.offsets[i].advanceOffset || offsets[i].ascenderOffset != other.offsets[i].ascenderOffset)
				{
					return false;
				}
			}
			if (face.get() == other.face.get())
			{
				return true;
			}
			// DirectWrite may hand out the same font as two objects.
			winrt::com_ptr<IDWriteFontFace5> face5{};
			return SUCCEEDED(face->QueryInterface(face5.put())) && face5->Equals(other.face.get());
		}
	};

	// Records the glyph runs of a text layout, placed and snapped the way DrawTextLayout places the glyphs. It lives on
	// the stack for one IDWriteTextLayout::Draw call, so it does not count references.
	class GlyphRunRecorder final : public IDWriteTextRenderer
	{
	public:
		GlyphRunRecorder(ID2D1DeviceContext* context, D2D1_DRAW_TEXT_OPTIONS options) :
			m_context{ context }, m_options{ options }
		{
		}

		std::vector<PlacedGlyphRun> runs{};

		IFACEMETHODIMP QueryInterface(REFIID riid, void** object) override
		{
			if (riid == __uuidof(IUnknown) || riid == __uuidof(IDWritePixelSnapping) || riid == __uuidof(IDWriteTextRenderer))
			{
				*object = static_cast<IDWriteTextRenderer*>(this);
				return S_OK;
			}
			*object = nullptr;
			return E_NOINTERFACE;
		}
		IFACEMETHODIMP_(ULONG) AddRef() override { return 1; }
		IFACEMETHODIMP_(ULONG) Release() override { return 1; }

		IFACEMETHODIMP IsPixelSnappingDisabled(void*, BOOL* isDisabled) override
		{
			*isDisabled = (m_options & D2D1_DRAW_TEXT_OPTIONS_NO_SNAP) != 0;
			return S_OK;
		}
		IFACEMETHODIMP GetCurrentTransform(void*, DWRITE_MATRIX* transform) override
		{
			m_context->GetTransform(reinterpret_cast<D2D1_MATRIX_3X2_F*>(transform));
			return S_OK;
		}
		IFACEMETHODIMP GetPixelsPerDip(void*, FLOAT* pixelsPerDip) override
		{
			float dpiX{ 96.f }, dpiY{ 96.f };
			m_context->GetDpi(&dpiX, &dpiY);
			*pixelsPerDip = dpiX > 0.f ? dpiX / 96.f : 1.f;
			return S_OK;
		}

		IFACEMETHODIMP DrawGlyphRun(void*, FLOAT baselineOriginX, FLOAT baselineOriginY, DWRITE_MEASURING_MODE, const DWRITE_GLYPH_RUN* glyphRun, const DWRITE_GLYPH_RUN_DESCRIPTION*, IUnknown*) override
		{
			if (!glyphRun->glyphCount)
			{
				return S_OK;
			}
			// Colour glyphs such as emoji keep their own pictures, without a wall inside them.
			winrt::com_ptr<IDWriteFontFace2> colorFace{};
			if (SUCCEEDED(glyphRun->fontFace->QueryInterface(colorFace.put())) && colorFace->IsColorFont())
			{
				return S_OK;
			}
			PlacedGlyphRun run{};
			run.face.copy_from(glyphRun->fontFace);
			run.emSize = glyphRun->fontEmSize;
			run.sideways = glyphRun->isSideways;
			run.bidiLevel = glyphRun->bidiLevel;
			run.baseline = D2D1::Point2F(baselineOriginX, baselineOriginY);
			run.indices.assign(glyphRun->glyphIndices, glyphRun->glyphIndices + glyphRun->glyphCount);
			if (glyphRun->glyphAdvances)
			{
				run.advances.assign(glyphRun->glyphAdvances, glyphRun->glyphAdvances + glyphRun->glyphCount);
			}
			if (glyphRun->glyphOffsets)
			{
				run.offsets.assign(glyphRun->glyphOffsets, glyphRun->glyphOffsets + glyphRun->glyphCount);
			}
			runs.emplace_back(std::move(run));
			return S_OK;
		}
		IFACEMETHODIMP DrawUnderline(void*, FLOAT, FLOAT, const DWRITE_UNDERLINE*, IUnknown*) override { return S_OK; }
		IFACEMETHODIMP DrawStrikethrough(void*, FLOAT, FLOAT, const DWRITE_STRIKETHROUGH*, IUnknown*) override { return S_OK; }
		// The ellipsis of a trimmed title is an inline object that draws its glyphs through this renderer.
		IFACEMETHODIMP DrawInlineObject(void* context, FLOAT originX, FLOAT originY, IDWriteInlineObject* inlineObject, BOOL isSideways, BOOL isRightToLeft, IUnknown* effect) override
		{
			return inlineObject ? inlineObject->Draw(context, this, originX, originY, isSideways, isRightToLeft, effect) : S_OK;
		}

	private:
		ID2D1DeviceContext* m_context;
		D2D1_DRAW_TEXT_OPTIONS m_options;
	};

	// The outlines of recorded runs as one geometry. The run geometries stay next to the group, which only refers to them.
	struct LetterOutlines
	{
		std::vector<winrt::com_ptr<ID2D1TransformedGeometry>> runs{};
		winrt::com_ptr<ID2D1GeometryGroup> group{};
	};
	LetterOutlines BuildLetterOutlines(ID2D1Factory* factory, const std::vector<PlacedGlyphRun>& runs)
	{
		LetterOutlines outlines{};
		for (const auto& run : runs)
		{
			winrt::com_ptr<ID2D1PathGeometry> outline{};
			winrt::com_ptr<ID2D1GeometrySink> sink{};
			winrt::com_ptr<ID2D1TransformedGeometry> placed{};
			if (FAILED(factory->CreatePathGeometry(outline.put())) || FAILED(outline->Open(sink.put())))
			{
				return {};
			}
			sink->SetFillMode(D2D1_FILL_MODE_WINDING);
			if (
				FAILED(run.face->GetGlyphRunOutline(
					run.emSize,
					run.indices.data(),
					run.advances.empty() ? nullptr : run.advances.data(),
					run.offsets.empty() ? nullptr : run.offsets.data(),
					static_cast<UINT32>(run.indices.size()),
					run.sideways,
					run.bidiLevel % 2,
					sink.get()
				)) ||
				FAILED(sink->Close()) ||
				FAILED(factory->CreateTransformedGeometry(outline.get(), D2D1::Matrix3x2F::Translation(run.baseline.x, run.baseline.y), placed.put()))
			)
			{
				return {};
			}
			outlines.runs.emplace_back(std::move(placed));
		}
		std::vector<ID2D1Geometry*> geometries{};
		for (const auto& run : outlines.runs)
		{
			geometries.push_back(run.get());
		}
		if (geometries.empty() || FAILED(factory->CreateGeometryGroup(D2D1_FILL_MODE_WINDING, geometries.data(), static_cast<UINT32>(geometries.size()), outlines.group.put())))
		{
			outlines.group = nullptr;
		}
		return outlines;
	}

	// The rim (style 4) and the inner wall (style 3) take a widen and a boolean combine of every letter outline. That is
	// too slow to redo on each draw: uDWM redraws a title on every focus, size or state change, and with the rim DWM
	// showed no new frame for 80-300 ms after each change. So every finished edge stays here as a geometry realization,
	// found again by its glyph runs and by the drawing state it was made for. The most recently drawn come first.
	// uDWM draws the same title at many places (one atlas row after another), so an edge is made around the baseline of
	// its first run and drawn moved to where the title stands. The runs are kept relative to that baseline, and only the
	// scale part of the transform counts.
	struct TitleEdge
	{
		int style{};
		std::vector<PlacedGlyphRun> runs{};
		D2D1_MATRIX_3X2_F transform{};
		float dpiX{}, dpiY{};
		D2D1_POINT_2F step{};
		// Held, so that no later device can take its address while an edge made on it is kept.
		winrt::com_ptr<ID2D1Device> device{};
		winrt::com_ptr<ID2D1GeometryRealization> realization{};
	};
	constexpr size_t c_titleEdgeCount{ 32 };
	std::mutex g_titleEdgeLock{};
	std::list<TitleEdge> g_titleEdges{};

	bool SameRuns(const std::vector<PlacedGlyphRun>& a, const std::vector<PlacedGlyphRun>& b)
	{
		if (a.size() != b.size())
		{
			return false;
		}
		for (size_t i = 0; i < a.size(); i++)
		{
			if (!a[i].SameAs(b[i]))
			{
				return false;
			}
		}
		return true;
	}
	// Call with g_titleEdgeLock held.
	winrt::com_ptr<ID2D1GeometryRealization> FindTitleEdge(const TitleEdge& wanted)
	{
		const auto& m = wanted.transform;
		for (auto it = g_titleEdges.begin(); it != g_titleEdges.end(); ++it)
		{
			const auto& t = it->transform;
			if (
				it->style == wanted.style && it->device.get() == wanted.device.get() &&
				it->dpiX == wanted.dpiX && it->dpiY == wanted.dpiY &&
				it->step.x == wanted.step.x && it->step.y == wanted.step.y &&
				t._11 == m._11 && t._12 == m._12 && t._21 == m._21 && t._22 == m._22 &&
				SameRuns(it->runs, wanted.runs)
			)
			{
				g_titleEdges.splice(g_titleEdges.begin(), g_titleEdges, it);
				return g_titleEdges.front().realization;
			}
		}
		return nullptr;
	}

	// Temporary diagnostics for the minimize pause of 2026-12-03, remove before the release: how often a kept edge was
	// found, and what differs between a new edge and the nearest kept one with the same letters.
	size_t g_titleEdgeHits{};
	void DescribeNearestTitleEdge(const TitleEdge& wanted, wchar_t* text, size_t size)
	{
		for (const auto& kept : g_titleEdges)
		{
			if (kept.style != wanted.style || kept.runs.size() != wanted.runs.size())
			{
				continue;
			}
			bool sameLetters = true;
			for (size_t i = 0; i < kept.runs.size() && sameLetters; i++)
			{
				sameLetters = kept.runs[i].SameGlyphs(wanted.runs[i]);
			}
			if (!sameLetters)
			{
				continue;
			}
			const float dx = wanted.runs.front().baseline.x - kept.runs.front().baseline.x;
			const float dy = wanted.runs.front().baseline.y - kept.runs.front().baseline.y;
			float spread{};
			for (size_t i = 0; i < kept.runs.size(); i++)
			{
				spread = (std::max)(spread, std::abs(wanted.runs[i].baseline.x - kept.runs[i].baseline.x - dx));
				spread = (std::max)(spread, std::abs(wanted.runs[i].baseline.y - kept.runs[i].baseline.y - dy));
			}
			const auto& t = kept.transform;
			swprintf_s(
				text, size,
				L"same letters kept, moved by (%.3f, %.3f) with spread %.3f, kept transform [%.3f %.3f %.3f %.3f %.2f %.2f], kept dpi %.0f/%.0f, kept step (%.2f, %.2f), device %s",
				dx, dy, spread, t._11, t._12, t._21, t._22, t._31, t._32, kept.dpiX, kept.dpiY, kept.step.x, kept.step.y,
				kept.device.get() == wanted.device.get() ? L"same" : L"other"
			);
			return;
		}
		swprintf_s(text, size, L"no kept edge with the same letters");
	}
}

void CaptionTextHandler::MyID2D1DeviceContext_DrawTextLayout(
	ID2D1DeviceContext* This,
	D2D1_POINT_2F origin,
	IDWriteTextLayout* textLayout,
	ID2D1Brush* defaultFillBrush,
	D2D1_DRAW_TEXT_OPTIONS options
)
{
	if (!g_dwriteTextVisual)
	{
		return g_ID2D1DeviceContext_DrawTextLayout_Org(
			This,
			origin,
			textLayout,
			defaultFillBrush,
			options
		);
	}

	winrt::com_ptr<ID2D1SolidColorBrush> solidColorBrush{};
	if (FAILED(defaultFillBrush->QueryInterface(solidColorBrush.put())))
	{
		return g_ID2D1DeviceContext_DrawTextLayout_Org(
			This,
			origin,
			textLayout,
			defaultFillBrush,
			options
		);
	}
	const auto color = solidColorBrush->GetColor();
	const auto cleanup = wil::scope_exit([&]
	{
		solidColorBrush->SetColor(color);
	});

	const auto& windowState = GetWindowState(g_dwriteTextVisual);
	const auto textColorOverride = windowState.active ? (windowState.maximized ? g_captionActiveColorMaximized : g_captionActiveColor) : (windowState.maximized ? g_captionInactiveColorMaximized : g_captionInactiveColor);
	if (textColorOverride != 0xFFFFFFFF)
	{
		solidColorBrush->SetColor(Color::FromAbgr(textColorOverride));
	}
	// Fluid Glass: the active window's title takes the File Explorer text colour of its mode. An inactive title keeps
	// the dimmed colour, so the active window stays easy to spot.
	const bool fluidGlass = Shared::g_fluidGlass.enabled;
	const COLORREF fluidGlassColor = windowState.light ? g_titleColorLight : g_titleColorDark;
	if (fluidGlass && windowState.active && fluidGlassColor != 0xFFFFFFFF)
	{
		solidColorBrush->SetColor(Color::FromAbgr(fluidGlassColor));
	}
	const auto drawnColor = solidColorBrush->GetColor();
	const bool lightText = 0.2126f * drawnColor.r + 0.7152f * drawnColor.g + 0.0722f * drawnColor.b > 0.55f;

	// Fluid Glass text style, drawn behind the letters one physical pixel away, like the File Explorer labels.
	// Engraved: one edge, under the letters in light mode and above them in dark mode, light under dark ink.
	// Etched: a dark edge above and a light edge under the letters.
	// Etched with rim (4): a one pixel rim all around the letters under one edge of the etched cut.
	const bool textStyle = fluidGlass && g_titleTextStyle;
	float dpiX{ 96.f }, dpiY{ 96.f };
	This->GetDpi(&dpiX, &dpiY);
	const float pixel = dpiY > 0.f ? 96.f / dpiY : 1.f;
	// The dimmed grey of an inactive title says little about its mode, so the window's mode decides there.
	const bool darkInk = windowState.active ?
		Engraving::LightEdge(static_cast<int>(drawnColor.r * 255.f), static_cast<int>(drawnColor.g * 255.f), static_cast<int>(drawnColor.b * 255.f)) :
		windowState.light;
	// A recessed face catches light on the wall opposite the frame light.
	D2D1_POINT_2F step{ 0.f, pixel };
	if (g_titleTextStyle == 3)
	{
		const float radians = Shared::g_fluidGlass.lightDegrees * 0.01745329252f;
		step = { -std::cos(radians) * (dpiX > 0.f ? 96.f / dpiX : 1.f), -std::sin(radians) * pixel };
	}
	// Directional incision with light ink, as in dark mode: white letters leave no room for a brighter wall beside
	// them, and a dark edge outside them vanishes on dark glass. The shadow wall goes inside the letters instead.
	const bool innerShadow = textStyle && g_titleTextStyle == 3 && !darkInk;
	// The edge of the letters drawn at at that a moved copy of the text cannot draw, ready to draw: the rim for style 4,
	// the inner wall for style 3. Taken from g_titleEdges when the same runs were drawn the same way before, else made
	// from the letter outlines and kept there.
	const auto titleEdge = [&](D2D1_POINT_2F at, int style, D2D1_POINT_2F& anchor)
	{
		winrt::com_ptr<ID2D1GeometryRealization> realization{};
		winrt::com_ptr<ID2D1Factory> factory{};
		winrt::com_ptr<ID2D1DeviceContext1> context1{};
		TitleEdge wanted{};
		This->GetFactory(factory.put());
		This->GetDevice(wanted.device.put());
		if (!factory || !wanted.device || FAILED(This->QueryInterface(context1.put())))
		{
			return realization;
		}
		GlyphRunRecorder recorder{ This, options };
		if (FAILED(textLayout->Draw(nullptr, &recorder, at.x, at.y)) || recorder.runs.empty())
		{
			return realization;
		}
		wanted.style = style;
		wanted.runs = std::move(recorder.runs);
		anchor = wanted.runs.front().baseline;
		for (auto& run : wanted.runs)
		{
			run.baseline.x -= anchor.x;
			run.baseline.y -= anchor.y;
		}
		This->GetTransform(&wanted.transform);
		wanted.dpiX = dpiX;
		wanted.dpiY = dpiY;
		wanted.step = style == 3 ? step : D2D1::Point2F();

		std::scoped_lock lock{ g_titleEdgeLock };
		realization = FindTitleEdge(wanted);
		if (realization)
		{
			g_titleEdgeHits++;
			return realization;
		}
		// Temporary diagnostics, remove before the release.
		auto mark = std::chrono::steady_clock::now();
		const auto lap = [&mark]()
		{
			const auto now = std::chrono::steady_clock::now();
			const double spent = std::chrono::duration<double, std::milli>(now - mark).count();
			mark = now;
			return spent;
		};
		double outlinesMs{}, widenMs{}, combineMs{}, realizationMs{};
		const auto outlines = BuildLetterOutlines(factory.get(), wanted.runs);
		outlinesMs = lap();
		const float tolerance = D2D1::ComputeFlatteningTolerance(wanted.transform, dpiX, dpiY);
		winrt::com_ptr<ID2D1PathGeometry> edge{};
		winrt::com_ptr<ID2D1GeometrySink> edgeSink{};
		if (
			!outlines.group ||
			FAILED(factory->CreatePathGeometry(edge.put())) ||
			FAILED(edge->Open(edgeSink.put()))
		)
		{
			return realization;
		}
		if (style == 4)
		{
			// The letters grow by one pixel with round joins, and the rim is the part they add.
			winrt::com_ptr<ID2D1StrokeStyle> round{};
			winrt::com_ptr<ID2D1PathGeometry> grown{};
			winrt::com_ptr<ID2D1GeometrySink> grownSink{};
			if (
				FAILED(factory->CreateStrokeStyle(
					D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND),
					nullptr, 0, round.put())) ||
				FAILED(factory->CreatePathGeometry(grown.put())) ||
				FAILED(grown->Open(grownSink.put()))
			)
			{
				return realization;
			}
			grownSink->SetFillMode(D2D1_FILL_MODE_WINDING);
			lap();
			if (
				FAILED(outlines.group->Widen(2.f * pixel, round.get(), nullptr, tolerance, grownSink.get())) ||
				FAILED(grownSink->Close())
			)
			{
				return realization;
			}
			widenMs = lap();
			if (FAILED(grown->CombineWithGeometry(outlines.group.get(), D2D1_COMBINE_MODE_EXCLUDE, nullptr, tolerance, edgeSink.get())))
			{
				return realization;
			}
			combineMs = lap();
		}
		else
		{
			// The part of the letters that the same letters, moved one pixel away from the light, leave uncovered.
			const auto shift = D2D1::Matrix3x2F::Translation(step.x, step.y);
			lap();
			if (FAILED(outlines.group->CombineWithGeometry(outlines.group.get(), D2D1_COMBINE_MODE_EXCLUDE, &shift, tolerance, edgeSink.get())))
			{
				return realization;
			}
			combineMs = lap();
		}
		if (
			FAILED(edgeSink->Close()) ||
			FAILED(context1->CreateFilledGeometryRealization(edge.get(), tolerance, realization.put()))
		)
		{
			return winrt::com_ptr<ID2D1GeometryRealization>{};
		}
		realizationMs = lap();
		{
			wchar_t nearest[400]{};
			DescribeNearestTitleEdge(wanted, nearest, std::size(nearest));
			UINT32 glyphs{};
			for (const auto& run : wanted.runs)
			{
				glyphs += static_cast<UINT32>(run.indices.size());
			}
			const auto& m = wanted.transform;
			wchar_t line[1024]{};
			swprintf_s(
				line,
				L"[OpenGlass] title edge new: style %d, visual %p, %s, %zu runs, %u glyphs, em %.2f, at (%.3f, %.3f), transform [%.3f %.3f %.3f %.3f %.2f %.2f], dpi %.0f/%.0f, %zu hits since the last new | %s | outlines %.1f ms, widen %.1f ms, combine %.1f ms, realization %.1f ms\n",
				style, static_cast<void*>(g_dwriteTextVisual), windowState.active ? L"active" : L"inactive",
				wanted.runs.size(), glyphs, wanted.runs.front().emSize, at.x, at.y,
				m._11, m._12, m._21, m._22, m._31, m._32, dpiX, dpiY, g_titleEdgeHits, nearest,
				outlinesMs, widenMs, combineMs, realizationMs
			);
			OutputDebugStringW(line);
			g_titleEdgeHits = 0;
		}
		wanted.realization = realization;
		g_titleEdges.emplace_front(std::move(wanted));
		if (g_titleEdges.size() > c_titleEdgeCount)
		{
			g_titleEdges.pop_back();
		}
		return realization;
	};
	// Never FillGeometry for these edges: GlassRenderer hooks it on every D2D context in this process and treats each
	// call as glass, with whatever glass state an earlier draw left behind. A geometry realization takes another entry.
	// The edge is drawn moved to the anchor it was made around.
	const auto drawEdge = [&](int style, D2D1_POINT_2F at, bool white, int percent)
	{
		D2D1_POINT_2F anchor{};
		const auto realization = titleEdge(at, style, anchor);
		winrt::com_ptr<ID2D1DeviceContext1> context1{};
		if (!realization || FAILED(This->QueryInterface(context1.put())))
		{
			return;
		}
		D2D1::Matrix3x2F transform{};
		This->GetTransform(&transform);
		This->SetTransform(D2D1::Matrix3x2F::Translation(anchor.x, anchor.y) * transform);
		const float value = white ? 1.f : 0.f;
		solidColorBrush->SetColor(D2D1::ColorF(value, value, value, drawnColor.a * static_cast<float>(percent) / 100.f));
		context1->DrawGeometryRealization(realization.get(), solidColorBrush.get());
		solidColorBrush->SetColor(drawnColor);
		This->SetTransform(transform);
	};
	// Etched with rim, as on the File Explorer labels: a one pixel rim all around the letters, light around dark ink and
	// a shadow around light ink.
	const auto drawRim = [&](D2D1_POINT_2F at)
	{
		drawEdge(4, at, darkInk, Engraving::RingStrength(darkInk));
	};
	const auto drawTextStyle = [&](D2D1_POINT_2F at)
	{
		if (!textStyle || innerShadow)
		{
			return;
		}
		// Colour fonts would draw their pictures again at the edge, so the edges use the plain glyph shapes.
		const auto edgeOptions = options & ~D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT;
		const auto edge = [&](float rows, bool white, int percent)
		{
			const float value = white ? 1.f : 0.f;
			solidColorBrush->SetColor(D2D1::ColorF(value, value, value, drawnColor.a * static_cast<float>(percent) / 100.f));
			g_ID2D1DeviceContext_DrawTextLayout_Org(This, D2D1::Point2F(at.x + rows * step.x, at.y + rows * step.y), textLayout, solidColorBrush.get(), edgeOptions);
			solidColorBrush->SetColor(drawnColor);
		};
		if (g_titleTextStyle == 4)
		{
			// The rim goes lowest. Over it stays the one edge of the cut that differs from the rim, the shadow above
			// dark ink or the light under light ink, as on the File Explorer labels.
			drawRim(at);
			if (darkInk)
			{
				edge(-1.f, false, Engraving::UpperStrength(true));
			}
			else
			{
				edge(1.f, true, Engraving::LowerStrength(false, windowState.light));
			}
		}
		else if (g_titleTextStyle >= 2)
		{
			edge(-1.f, false, Engraving::UpperStrength(darkInk));
			edge(1.f, true, Engraving::LowerStrength(darkInk, windowState.light));
		}
		else
		{
			edge(windowState.light ? 1.f : -1.f, darkInk, Engraving::Strength);
		}
	};
	// Drawn over the letters: the part of them that the same letters, moved one pixel away from the light, leave
	// uncovered. That is a thin band inside each stroke along the side that faces the light.
	const auto drawInnerShadow = [&](D2D1_POINT_2F at)
	{
		if (!innerShadow)
		{
			return;
		}
		drawEdge(3, at, false, Engraving::UpperStrength(false));
	};

	// uDWM may draw the same layout again; only widen it the first time it turns bold.
	DWRITE_FONT_WEIGHT weight{};
	if (g_boldCaption && SUCCEEDED(textLayout->GetFontWeight(0, &weight)) && weight < DWRITE_FONT_WEIGHT_SEMI_BOLD)
	{
		textLayout->SetMaxWidth(textLayout->GetMaxWidth() * c_boldWidening);
		textLayout->SetFontWeight(DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_RANGE{ 0, UINT32_MAX });
	}

	DWRITE_LINE_METRICS lineMetrics{};
	UINT32 lineCount{};
	THROW_IF_FAILED(
		textLayout->GetLineMetrics(
			&lineMetrics,
			1,
			&lineCount
		)
	);
	g_isTrimmed = lineMetrics.isTrimmed;

	if (!g_textGlowSize)
	{
		drawTextStyle(origin);
		g_ID2D1DeviceContext_DrawTextLayout_Org(
			This,
			origin,
			textLayout,
			defaultFillBrush,
			options
		);
		drawInnerShadow(origin);
		return;
	}

	origin.x += g_textGlowSize;
	origin.y += g_textGlowSize;

	DWRITE_TEXT_METRICS metrics{};
	THROW_IF_FAILED(
		textLayout->GetMetrics(
			&metrics
		)
	);

	if (!metrics.width || !metrics.height)
	{
		return g_ID2D1DeviceContext_DrawTextLayout_Org(
			This,
			origin,
			textLayout,
			defaultFillBrush,
			options
		);
	}

	if (LOWORD(Shared::g_textGlowMode) == 3 && g_textGlowIntensity)
	{
		winrt::com_ptr<ID2D1BitmapRenderTarget> bitmapRT{};
		THROW_IF_FAILED(
			This->CreateCompatibleRenderTarget(
				D2D1::SizeF(
					std::ceil(metrics.left + metrics.width) + static_cast<float>(g_textGlowSize * 2),
					std::ceil(metrics.top + metrics.height) + static_cast<float>(g_textGlowSize * 2)
				),
				bitmapRT.put()
			)
		);

		bitmapRT->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
		bitmapRT->BeginDraw();
		bitmapRT->Clear();
		bitmapRT->DrawTextLayout(
			D2D1::Point2F(),
			textLayout,
			defaultFillBrush,
			options
		);
		THROW_IF_FAILED(bitmapRT->EndDraw());

		winrt::com_ptr<ID2D1Bitmap> bitmap{};
		THROW_IF_FAILED(bitmapRT->GetBitmap(bitmap.put()));

		if (!g_textMorphologyEffect)
		{
			THROW_IF_FAILED(
				This->CreateEffect(
					CLSID_D2D1Morphology,
					g_textMorphologyEffect.put()
				)
			);
			THROW_IF_FAILED(
				g_textMorphologyEffect->SetValue(
					D2D1_MORPHOLOGY_PROP_MODE,
					D2D1_MORPHOLOGY_MODE_DILATE
				)
			);
			THROW_IF_FAILED(
				g_textMorphologyEffect->SetValue(
					D2D1_MORPHOLOGY_PROP_WIDTH,
					3 + g_textGlowSize / 12
				)
			);
			THROW_IF_FAILED(
				g_textMorphologyEffect->SetValue(
					D2D1_MORPHOLOGY_PROP_HEIGHT,
					3 + g_textGlowSize / 12
				)
			);
		}
		if (!g_textGlowEffect)
		{
			THROW_IF_FAILED(
				This->CreateEffect(
					CLSID_D2D1Shadow,
					g_textGlowEffect.put()
				)
			);
			THROW_IF_FAILED(
				g_textGlowEffect->SetValue(
					D2D1_SHADOW_PROP_OPTIMIZATION,
					D2D1_GAUSSIANBLUR_OPTIMIZATION_SPEED
				)
			);
			g_textGlowEffect->SetInputEffect(0, g_textMorphologyEffect.get());
		}
		THROW_IF_FAILED(
			g_textGlowEffect->SetValue(
				D2D1_SHADOW_PROP_COLOR,
				// Light text gets a dark halo instead of the theme's light one.
				Color::FromAbgr((lightText ? RGB(0, 0, 0) : g_textGlowColor) | (std::min(g_textGlowIntensity, 255) << 24), false)
			)
		);
		THROW_IF_FAILED(
			g_textGlowEffect->SetValue(
				D2D1_SHADOW_PROP_BLUR_STANDARD_DEVIATION,
				std::max(
					0.f,
					(static_cast<float>(g_textGlowSize)) / 3.f + 0.5f
				)
			)
		);
		g_textMorphologyEffect->SetInput(0, bitmap.get());

		This->DrawImage(
			g_textGlowEffect.get(),
			&origin,
			nullptr,
			D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR,
			D2D1_COMPOSITE_MODE_SOURCE_COPY
		);
		drawTextStyle(origin);
		This->DrawImage(
			bitmap.get(),
			&origin,
			nullptr,
			D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR
		);
		drawInnerShadow(origin);
		return;
	}
	// The theme's light glow would wash out light text, so it only goes behind dark text.
	if (!lightText && (Shared::g_textGlowMode == 1 || Shared::g_textGlowMode == 2))
	{
		if (!g_textGlowD2DBitmap)
		{
			THROW_IF_FAILED(
				This->CreateBitmap(
					D2D1::SizeU(
						Shared::g_textGlowBitmapInfo.bmiHeader.biWidth,
						-Shared::g_textGlowBitmapInfo.bmiHeader.biHeight
					),
					Shared::g_textGlowBitmapPixels,
					Shared::g_textGlowBitmapInfo.bmiHeader.biWidth * 4,
					D2D1::BitmapProperties1(
						D2D1_BITMAP_OPTIONS_NONE,
						D2D1::PixelFormat(
							DXGI_FORMAT_B8G8R8A8_UNORM,
							D2D1_ALPHA_MODE_PREMULTIPLIED
						)
					),
					g_textGlowD2DBitmap.put()
				)
			);
		}

		DWRITE_OVERHANG_METRICS overhangs{};
		THROW_IF_FAILED(
			textLayout->GetOverhangMetrics(
				&overhangs
			)
		);
		const D2D1_RECT_F textBoundingBox
		{
			origin.x + (std::floor(-overhangs.left) - 1.f),
			origin.y + std::floor(metrics.top) - 1.f,
			origin.x + (std::floor(-overhangs.left) - 1.f) + g_textSizeF.Width,
			origin.y + std::floor(metrics.top + metrics.height) + 1.f
		};
		D2D1_RECT_F glowRect
		{
			textBoundingBox.left - static_cast<float>(g_contentMargins.cxLeftWidth),
			textBoundingBox.top - static_cast<float>(g_contentMargins.cyTopHeight),
			textBoundingBox.right + static_cast<float>(g_contentMargins.cxRightWidth),
			textBoundingBox.bottom + static_cast<float>(g_contentMargins.cyBottomHeight)
		};

		const auto calcGlowClipRect = [&windowState](const D2D1_RECT_F& textRect, D2D1_RECT_F& glowClipRect, bool mirrored)
		{
			LONG offset = 0;
			offset += windowState.windowRectLeft;
			offset -= g_dwriteTextVisual->GetX();
			// DWrite glow clipping needs the same offset calculation as the text surface.
			offset -= CaptionCenterOffset(
				static_cast<double>(g_dwriteTextVisual->GetWidth()),
				static_cast<double>(g_textSizeF.Width),
				static_cast<double>(g_dwriteTextVisual->GetX()),
				static_cast<double>(g_dwriteTextVisual->GetTransformParent()->GetWidth()),
				g_dwriteTextVisual->GetScale().width
			);
			if (!mirrored)
			{
				glowClipRect.left = std::max(
					glowClipRect.left,
					textRect.left +
					offset
				);
			}
			else
			{
				glowClipRect.right = std::min(
					glowClipRect.right,
					textRect.right -
					offset
				);
			}
		};
		calcGlowClipRect(textBoundingBox, glowRect, g_dwriteTextVisual->IsRTLMirrored());

		THROW_IF_FAILED(
			Util::DrawNineGridBitmap(
				This,
				g_textGlowD2DBitmap.get(),
				glowRect,
				g_sizingMargins,
				Shared::g_textGlowMode == 2 ? (windowState.active ? (windowState.maximized ? Shared::g_glowOpacityMaximized : Shared::g_glowOpacity) : (windowState.maximized ? Shared::g_glowOpacityInactiveMaximized : Shared::g_glowOpacityInactive)) : 1.f
			)
		);
		/*{
			winrt::com_ptr<ID2D1SolidColorBrush> brush{};
			THROW_IF_FAILED(This->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::Red), brush.put()));
			This->DrawRectangle(
				glowRect,
				brush.get(),
				1.f,
				nullptr
			);
		}*/
	}

	drawTextStyle(origin);
	g_ID2D1DeviceContext_DrawTextLayout_Org(
		This,
		origin,
		textLayout,
		defaultFillBrush,
		options
	);
	drawInnerShadow(origin);
}

HRESULT CaptionTextHandler::MyICompositionGraphicsDevice_CreateDrawingSurface(
	abi::ICompositionGraphicsDevice* This,
	abi::Size sizePixels,
	abi::DirectXPixelFormat pixelFormat,
	abi::DirectXAlphaMode alphaMode,
	abi::ICompositionDrawingSurface** result
)
{
	if (g_dwriteTextVisual)
	{
		if (g_boldCaption)
		{
			sizePixels.Width = std::ceil(sizePixels.Width * c_boldWidening);
		}
		g_textSizeF = sizePixels;
		sizePixels.Width += g_textGlowSize * 2;
		sizePixels.Height += g_textGlowSize * 2;
	}
	return g_ICompositionGraphicsDevice_CreateDrawingSurface_Org(
		This,
		sizePixels,
		pixelFormat,
		alphaMode,
		result
	);
}

HRESULT CaptionTextHandler::MyICompositionSurfaceBrush2_put_Offset(
	abi::ICompositionSurfaceBrush2* This,
	abi::Vector2 value
)
{
	if (g_dwriteTextVisual)
	{
		value.Y -= g_textGlowSize;
		value.X -= g_textGlowSize;

		// offset, glowSize
		// 40, 17
		// 11, 17
		// CDWriteVisual is rtl mirrored, but CSpriteVisual is not rtl mirrored
		if (const auto& offset = g_dwriteTextVisual->GetOffset(); g_dwriteTextVisual->IsRTLMirrored())
		{
			if (offset.x > g_textGlowSize)
			{
				value.X += g_textGlowSize;
			}
			else
			{
				value.X += g_textGlowSize + g_textGlowSize - offset.x;
			}
		}
		else
		{
			value.X += offset.x - std::max(offset.x - g_textGlowSize, 0l);
		}

		// Apply the same CenterCaption offset to the DWrite composition surface.
		const float offset = static_cast<float>(CaptionCenterOffset(
			static_cast<double>(g_dwriteTextVisual->GetWidth()),
			static_cast<double>(g_textSizeF.Width),
			static_cast<double>(g_dwriteTextVisual->GetX()),
			static_cast<double>(g_dwriteTextVisual->GetTransformParent()->GetWidth()),
			g_dwriteTextVisual->GetScale().width
		));
		if (offset > 0.0f)
		{
			value.X += g_dwriteTextVisual->IsRTLMirrored() ? -offset : offset;
		}
	}
	return g_ICompositionSurfaceBrush2_put_Offset_Org(
		This,
		value
	);
}

HRESULT CaptionTextHandler::MyCDWriteText_ValidateVisual(uDWM::CDWriteText* This)
{
	// 0x2 redraw text
	// 0x8 offset changed
	// 0x10 rtl mirrored changed
	if ((This->GetDirtyFlags() & (0x8 | 0x10)))
	{
		This->SetDirtyFlags(0x2);
	}
	if ((This->GetDirtyFlags() & 0x2))
	{
		This->SetDirtyFlags(0x8);
	}
	if (!g_CDWriteText_scalar_deleting_destructor_Org)
	{
		g_CDWriteText_scalar_deleting_destructor_Org_Address = HookHelper::get_vftable_from<decltype(g_CDWriteText_scalar_deleting_destructor_Org)>(This);
		g_CDWriteText_scalar_deleting_destructor_Hook.AttachOnce(g_CDWriteText_scalar_deleting_destructor_Org_Address, &g_CDWriteText_scalar_deleting_destructor_Org);
	}
	if (!g_CDWriteText_UpdateOffset_Org)
	{
		const auto CVisual_UpdateOffset_Org = uDWM::Symbol_CVisual_UpdateOffset.get();
		const auto CSpriteVisual_SetSize_Org = uDWM::Symbol_CSpriteVisual_SetSize.get();

		for (auto& vf : std::span{ HookHelper::get_vftable_from(This), 32})
		{
			if (vf == CVisual_UpdateOffset_Org)
			{
				g_CDWriteText_UpdateOffset_Org_Address = reinterpret_cast<decltype(g_CDWriteText_UpdateOffset_Org_Address)>(&vf);
				g_CDWriteText_UpdateOffset_Hook.AttachOnce(g_CDWriteText_UpdateOffset_Org_Address, &g_CDWriteText_UpdateOffset_Org);
			}
			if (vf == CSpriteVisual_SetSize_Org)
			{
				g_CDWriteText_SetSize_Org_Address = reinterpret_cast<decltype(g_CDWriteText_SetSize_Org_Address)>(&vf);
				g_CDWriteText_SetSize_Hook.AttachOnce(g_CDWriteText_SetSize_Org_Address, &g_CDWriteText_SetSize_Org);
			}
		}
	}
	if (g_window = uDWM::TryGetWindowFromVisual(This); g_window && g_window->GetData())
	{
		const auto windowState = GetOrCreateWindowState(This);
		if (windowState->sourceVisual == This)
		{
			windowState->active = g_window->TreatAsActiveWindow();
			windowState->maximized = g_window->TreatAsMaximized();
			windowState->light = GlassKernel::IsLightWindow(g_window->GetData());

			RECT windowRect{};
			g_window->GetActualWindowRect(&windowRect, true, false, true);
			windowState->windowRectLeft = windowRect.left;
		}
	}
	g_dwriteTextVisual = This;
	const auto hr = g_CDWriteText_ValidateVisual_Org(This);
	g_dwriteTextVisual = nullptr;
	g_window = nullptr;

	return hr;
}

HRESULT CaptionTextHandler::MyCDWriteText_UpdateOffset(uDWM::CDWriteText* This)
{
	if (!g_textGlowSize)
	{
		return g_CDWriteText_UpdateOffset_Org(This);
	}

	// SpriteVisual will crop what exceeds its bounding rectangle,
	// here we make it offset x minus the size of the glow,
	// and add it back later in the ICompositionSurfaceBrush2::put_Offset method
	//
	// This gives us enough space to render the glow.
	auto& offset = This->GetMutableOffset();
	const auto actualOffsetX = offset.x;
	if (!This->IsRTLMirrored())
	{
		offset.x = std::max(offset.x - g_textGlowSize, 0l);
	}
	const auto hr = g_CDWriteText_UpdateOffset_Org(This);
	offset.x = actualOffsetX;

	return hr;
}

HRESULT CaptionTextHandler::MyCDWriteText_SetSize(uDWM::CDWriteText* This, const SIZE* size)
{
	if (!g_textGlowSize)
	{
		return g_CDWriteText_SetSize_Org(This, size);
	}

	const auto hr = g_CDWriteText_SetSize_Org(This, size);
	// SpriteVisual will crop what exceeds its bounding rectangle,
	// expand it to ensure enough space to render the glow.
	auto& offset = This->GetMutableOffset();
	if (This->IsRTLMirrored())
	{
		This->GetVisualProxy()->SetSize(
			static_cast<double>(size->cx + offset.x - std::max(offset.x - g_textGlowSize, 0l)),
			static_cast<double>(size->cy)
		);
	}
	else
	{
		This->GetVisualProxy()->SetSize(
			static_cast<double>(size->cx + offset.x - std::max(offset.x - g_textGlowSize, 0l) + g_textGlowSize),
			static_cast<double>(size->cy)
		);
	}

	return hr;
}

HRESULT CaptionTextHandler::MyCDWriteText_InitializeVisualTreeClone(uDWM::CDWriteText* This, uDWM::CDWriteText* clonedVisual, UINT cloneOption)
{
	ShareWindowState(This, clonedVisual);
	const auto result = g_CDWriteText_InitializeVisualTreeClone_Org(This, clonedVisual, cloneOption);
	if (FAILED(result))
	{
		g_textVisualStateMap.erase(clonedVisual);
	}
	return result;
}

HRESULT CaptionTextHandler::MyCDWriteText_scalar_deleting_destructor(uDWM::CDWriteText* This, BYTE flag)
{
	g_textVisualStateMap.erase(This);
	return g_CDWriteText_scalar_deleting_destructor_Org(This, flag);
}

void CaptionTextHandler::CalculateRealizedTextGlowParams(int textGlowMode)
{
	if (textGlowMode == 0)
	{
		g_textGlowSize = 0;
	}
	else if (textGlowMode == 1 || textGlowMode == 2)
	{
		const auto themeHandle = CustomThemeAtlasLoader::GetThemeHandle();

		CustomThemeAtlasLoader::MyGetThemeMargins(
			themeHandle,
			nullptr,
			static_cast<int>(DWM_WINDOW_THEME_PART::TEXTGLOW),
			0,
			TMT_SIZINGMARGINS,
			nullptr,
			&g_sizingMargins
		);
		CustomThemeAtlasLoader::MyGetThemeMargins(
			themeHandle,
			nullptr,
			static_cast<int>(DWM_WINDOW_THEME_PART::TEXTGLOW),
			0,
			TMT_CONTENTMARGINS,
			nullptr,
			&g_contentMargins
		);
		g_textGlowSize = std::max(
			{
				g_contentMargins.cxLeftWidth,
				g_contentMargins.cxRightWidth,
				g_contentMargins.cyTopHeight,
				g_contentMargins.cyBottomHeight
			}
		);
	}
	else
	{
		wil::unique_htheme themeHandle{ OpenThemeData(nullptr, L"CompositedWindow::Window") };

		if (g_textGlowSize = HIWORD(textGlowMode); !g_textGlowSize)
		{
			CustomThemeAtlasLoader::MyGetThemeInt(themeHandle.get(), static_cast<int>(DWM_WINDOW_THEME_PART::COMMON), 0, TMT_TEXTGLOWSIZE, &g_textGlowSize);
		}
		CustomThemeAtlasLoader::MyGetThemeInt(themeHandle.get(), static_cast<int>(DWM_WINDOW_THEME_PART::COMMON), 0, TMT_GLOWINTENSITY, &g_textGlowIntensity);
		GetThemeColor(themeHandle.get(), static_cast<int>(DWM_WINDOW_THEME_PART::COMMON), 0, TMT_GLOWCOLOR, &g_textGlowColor);

		// debug
		//g_textGlowIntensity = 305;
		//g_textGlowColor = 0xFFFFFF;
	}
}

void CaptionTextHandler::DestroyDeviceResources()
{
	// The kept title edges belong to the device that goes away.
	{
		std::scoped_lock lock{ g_titleEdgeLock };
		g_titleEdges.clear();
	}
	g_textGlowRT = nullptr;
	g_textGlowD2DBitmap = nullptr;

	if (uDWM::g_versionInfo.build < os::build_w11_22h2)
	{
		return;
	}
	g_textGlowEffect = nullptr;
	g_textMorphologyEffect = nullptr;
}

void CaptionTextHandler::Update(GlassEngine::UpdateType type)
{
	if (type & GlassEngine::UpdateType::Theme)
	{
		g_textGlowD2DBitmap = nullptr;
		CalculateRealizedTextGlowParams(Shared::g_textGlowMode);
	}
	if (type & GlassEngine::UpdateType::Backdrop || type & GlassEngine::UpdateType::Theme)
	{
		g_centerCaption = std::clamp(static_cast<int>(GlassEngine::GetDwordFromRegistry(L"CenterCaption", FALSE)), 0, 2);
		g_boldCaption = GlassEngine::GetDwordFromRegistry(L"CaptionTextBold", 0) != 0;
		g_titleTextStyle = std::clamp(static_cast<int>(GlassEngine::GetDwordFromRegistry(L"FluidGlassTitleTextStyle", 0)), 0, 4);
		// The GUI marks a colour the user picked with 0x01 in the top byte. 0 keeps the system colour.
		const auto fluidGlassColor = [](PCWSTR name)
		{
			const DWORD value = GlassEngine::GetDwordFromRegistry(name, 0);
			return (value & 0xFF000000) == 0x01000000 ? static_cast<COLORREF>(value & 0x00FFFFFF) : static_cast<COLORREF>(0xFFFFFFFF);
		};
		g_titleColorLight = fluidGlassColor(L"FluidGlassTextColorLight");
		g_titleColorDark = fluidGlassColor(L"FluidGlassTextColorDark");
		g_captionActiveColor = GlassEngine::GetDwordFromRegistry(L"ColorizationColorCaption", 0xFFFFFFFD);
		g_captionInactiveColor = GlassEngine::GetDwordFromRegistry(L"ColorizationColorCaptionInactive", g_captionActiveColor);
		g_captionActiveColorMaximized = GlassEngine::GetDwordFromRegistry(L"ColorizationColorCaptionMaximized", g_captionActiveColor);
		g_captionInactiveColorMaximized = GlassEngine::GetDwordFromRegistry(L"ColorizationColorCaptionInactiveMaximized", g_captionInactiveColor);

		// Auto follows the Windows app mode: light text on dark mode, black on light mode as in Windows 7.
		const bool darkMode = AppsUseDarkMode();
		const COLORREF autoActive = darkMode ? RGB(255, 255, 255) : RGB(0, 0, 0);
		const COLORREF autoInactive = darkMode ? RGB(190, 190, 190) : RGB(0, 0, 0);
		const auto themeHandle = CustomThemeAtlasLoader::GetThemeHandle();
		if (themeHandle)
		{
			if (g_captionActiveColor == 0xFFFFFFFE)
			{
				CustomThemeAtlasLoader::MyGetThemeColor(themeHandle, static_cast<int>(DWM_WINDOW_THEME_PART::TOPFRAME), 1, TMT_TEXTCOLOR, &g_captionActiveColor);
			}
			else if (g_captionActiveColor == 0xFFFFFFFD)
			{
				g_captionActiveColor = autoActive;
			}
			if (g_captionInactiveColor == 0xFFFFFFFE)
			{
				CustomThemeAtlasLoader::MyGetThemeColor(themeHandle, static_cast<int>(DWM_WINDOW_THEME_PART::TOPFRAME), 2, TMT_TEXTCOLOR, &g_captionInactiveColor);
			}
			else if (g_captionInactiveColor == 0xFFFFFFFD)
			{
				g_captionInactiveColor = autoInactive;
			}
			if (g_captionActiveColorMaximized == 0xFFFFFFFE)
			{
				CustomThemeAtlasLoader::MyGetThemeColor(themeHandle, static_cast<int>(DWM_WINDOW_THEME_PART::TOPFRAME), 3, TMT_TEXTCOLOR, &g_captionActiveColorMaximized);
			}
			else if (g_captionActiveColorMaximized == 0xFFFFFFFD)
			{
				if (Shared::g_type == Shared::GlassType::Aero)
				{
					g_captionActiveColorMaximized = autoActive;
				}
				else
				{
					g_captionActiveColorMaximized = RGB(255, 255, 255);
				}
			}
			if (g_captionInactiveColorMaximized == 0xFFFFFFFE)
			{
				CustomThemeAtlasLoader::MyGetThemeColor(themeHandle, static_cast<int>(DWM_WINDOW_THEME_PART::TOPFRAME), 4, TMT_TEXTCOLOR, &g_captionInactiveColorMaximized);
			}
			else if (g_captionInactiveColorMaximized == 0xFFFFFFFD)
			{
				if (Shared::g_type == Shared::GlassType::Aero)
				{
					g_captionInactiveColorMaximized = autoInactive;
				}
				else
				{
					g_captionInactiveColorMaximized = RGB(255, 255, 255);
				}
			}

			int value;

			value = 100;
			CustomThemeAtlasLoader::MyGetThemeInt(themeHandle, static_cast<int>(DWM_WINDOW_THEME_PART::TOPFRAME), 1, TMT_OPACITY, &value);
			Shared::g_glowOpacity = value / 100.f;

			value = 100;
			CustomThemeAtlasLoader::MyGetThemeInt(themeHandle, static_cast<int>(DWM_WINDOW_THEME_PART::TOPFRAME), 2, TMT_OPACITY, &value);
			Shared::g_glowOpacityInactive = value / 100.f;

			value = 100;
			CustomThemeAtlasLoader::MyGetThemeInt(themeHandle, static_cast<int>(DWM_WINDOW_THEME_PART::TOPFRAME), 3, TMT_OPACITY, &value);
			Shared::g_glowOpacityMaximized = value / 100.f;

			value = 100;
			CustomThemeAtlasLoader::MyGetThemeInt(themeHandle, static_cast<int>(DWM_WINDOW_THEME_PART::TOPFRAME), 4, TMT_OPACITY, &value);
			Shared::g_glowOpacityInactiveMaximized = value / 100.f;
		}
	}
}

void CaptionTextHandler::Startup()
{
	if (Shared::g_disabledHooks.test(Shared::DisabledHooks_CaptionTextHandler))
	{
		return;
	}

	if (uDWM::g_versionInfo.build < os::build_w11_22h2)
	{
		wil::unique_hmodule wincodecsMoudle{ LoadLibraryExW(L"WindowsCodecs.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32 | LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR) };
		FAIL_FAST_LAST_ERROR_IF_NULL_MSG(wincodecsMoudle, "Unable to load WindowsCodecs.dll");
		const auto WICCreateImagingFactory_Proxy_fn = reinterpret_cast<HRESULT(WINAPI*)(UINT, IWICImagingFactory2**)>(
			GetProcAddress(wincodecsMoudle.get(), "WICCreateImagingFactory_Proxy")
		);
		FAIL_FAST_LAST_ERROR_IF_NULL_MSG(WICCreateImagingFactory_Proxy_fn, "WICCreateImagingFactory_Proxy is unavailable");
		winrt::com_ptr<IWICImagingFactory2> wicFactory{ nullptr };
		FAIL_FAST_IF_FAILED_MSG(WICCreateImagingFactory_Proxy_fn(WINCODEC_SDK_VERSION2, wicFactory.put()), "Unable to create the WIC factory for caption hooks");
		g_IWICImagingFactory2_CreateBitmapFromHBITMAP_Org_Address = reinterpret_cast<decltype(g_IWICImagingFactory2_CreateBitmapFromHBITMAP_Org_Address)>(&HookHelper::get_vftable_from(wicFactory.get())[21]);
		g_IWICImagingFactory2_CreateBitmapFromHBITMAP_Hook.Prepare(g_IWICImagingFactory2_CreateBitmapFromHBITMAP_Org_Address, &g_IWICImagingFactory2_CreateBitmapFromHBITMAP_Org);
		HookHelper::GetCurrentHookTransaction().Apply(g_IWICImagingFactory2_CreateBitmapFromHBITMAP_Hook);
		FAIL_FAST_IF_FAILED(g_textImportHooks.Prepare(
			uDWM::g_moduleHandle,
			std::initializer_list<HookHelper::ImportDllDetourInfo>
			{
				{
					"user32.dll",
					std::initializer_list<HookHelper::ImportFunctionDetourInfo>
					{
						HookHelper::MakeImportDetour<&MyDrawTextW>("DrawTextW", &g_DrawTextW_Org)
					}
				},
				{
					"gdi32.dll",
					std::initializer_list<HookHelper::ImportFunctionDetourInfo>
					{
						HookHelper::MakeImportDetour<&MyCreateBitmap>("CreateBitmap", &g_CreateBitmap_Org)
					}
				}
			}
		));
		HookHelper::GetCurrentHookTransaction().Apply(g_textImportHooks);

		const auto build_before_w10_2004 = dwmcore::g_versionInfo.build < os::build_w10_2004;
	HookHelper::ApplyInlineHooks(
			std::initializer_list<HookHelper::DetourInfo>
			{
				{ &g_CChannel_MatrixTransformUpdate_Org },
				{ &g_CText_ValidateResources_Org },
				{ &g_CText_InitializeVisualTreeClone_Org, !build_before_w10_2004 },
				{ &g_CText_CloneVisualTree_Org, build_before_w10_2004 }
			}
		);
	}
	else
	{
		winrt::com_ptr<ID2D1DeviceContext> context{};
		FAIL_FAST_IF_FAILED_MSG(
			uDWM::CDesktopManager::GetInstance()->GetD2DDevice()->CreateDeviceContext(
				D2D1_DEVICE_CONTEXT_OPTIONS_NONE,
				context.put()
			),
			"Unable to create the caption D2D device context"
		);

		g_ID2D1DeviceContext_DrawTextLayout_Org_Address = &HookHelper::get_vftable_from<decltype(g_ID2D1DeviceContext_DrawTextLayout_Org)>(context.get())[28];
		g_ID2D1DeviceContext_DrawTextLayout_Hook.Prepare(g_ID2D1DeviceContext_DrawTextLayout_Org_Address, &g_ID2D1DeviceContext_DrawTextLayout_Org);
		HookHelper::GetCurrentHookTransaction().Apply(g_ID2D1DeviceContext_DrawTextLayout_Hook);

		winrt::com_ptr<IDCompositionDesktopDevicePartner> dcompDevicePartner{ nullptr };
		FAIL_FAST_IF_FAILED_MSG(uDWM::CDesktopManager::GetInstance()->GetInteropCompositorDCompDevicePartner()->QueryInterface(dcompDevicePartner.put()), "Unable to obtain IDCompositionDesktopDevicePartner");
		winrt::com_ptr<abi::ICompositionGraphicsDevice> graphicsDevice{ nullptr };

		winrt::com_ptr<abi::ICompositor> compositor{};
		FAIL_FAST_IF_FAILED_MSG(dcompDevicePartner->QueryInterface(compositor.put()), "Unable to obtain ICompositor");

		winrt::com_ptr<abi::ICompositorInterop> compositorInterop{};
		FAIL_FAST_IF_FAILED_MSG(compositor->QueryInterface(compositorInterop.put()), "Unable to obtain ICompositorInterop");
		FAIL_FAST_IF_FAILED_MSG(
			compositorInterop->CreateGraphicsDevice(
				uDWM::CDesktopManager::GetInstance()->GetD2DDevice(),
				graphicsDevice.put()
			),
			"Unable to create the caption composition graphics device"
		);

		g_ICompositionGraphicsDevice_CreateDrawingSurface_Org_Address = &HookHelper::get_vftable_from<decltype(g_ICompositionGraphicsDevice_CreateDrawingSurface_Org)>(graphicsDevice.get())[6];
		g_ICompositionGraphicsDevice_CreateDrawingSurface_Hook.Prepare(g_ICompositionGraphicsDevice_CreateDrawingSurface_Org_Address, &g_ICompositionGraphicsDevice_CreateDrawingSurface_Org);
		HookHelper::GetCurrentHookTransaction().Apply(g_ICompositionGraphicsDevice_CreateDrawingSurface_Hook);

		winrt::com_ptr<abi::ICompositionSurfaceBrush> surfaceBrush{ nullptr };
		FAIL_FAST_IF_FAILED_MSG(compositor->CreateSurfaceBrush(surfaceBrush.put()), "Unable to create the caption surface brush");

		winrt::com_ptr<abi::ICompositionSurfaceBrush2> surfaceBrush2{ nullptr };
		FAIL_FAST_IF_FAILED_MSG(surfaceBrush->QueryInterface(surfaceBrush2.put()), "Unable to obtain ICompositionSurfaceBrush2");
		g_ICompositionSurfaceBrush2_put_Offset_Org_Address = &HookHelper::get_vftable_from<decltype(g_ICompositionSurfaceBrush2_put_Offset_Org)>(surfaceBrush2.get())[11];
		g_ICompositionSurfaceBrush2_put_Offset_Hook.Prepare(g_ICompositionSurfaceBrush2_put_Offset_Org_Address, &g_ICompositionSurfaceBrush2_put_Offset_Org);
		HookHelper::GetCurrentHookTransaction().Apply(g_ICompositionSurfaceBrush2_put_Offset_Hook);

	HookHelper::ApplyInlineHooks(
			std::initializer_list<HookHelper::DetourInfo>
			{
				{ &g_CDWriteText_ValidateVisual_Org },
				{ &g_CDWriteText_InitializeVisualTreeClone_Org }
			}
		);
	}
}
void CaptionTextHandler::Shutdown()
{
	if (Shared::g_disabledHooks.test(Shared::DisabledHooks_CaptionTextHandler))
	{
		return;
	}

	if (uDWM::g_versionInfo.build < os::build_w11_22h2)
	{
		if (g_CText_scalar_deleting_destructor_Org)
		{
			HookHelper::GetCurrentHookTransaction().Apply(g_CText_scalar_deleting_destructor_Hook);
		}

		const auto build_before_w10_2004 = dwmcore::g_versionInfo.build < os::build_w10_2004;
		HookHelper::ApplyInlineHooks(
			std::initializer_list<HookHelper::DetourInfo>
			{
				{ &g_CChannel_MatrixTransformUpdate_Org },
				{ &g_CText_ValidateResources_Org },
				{ &g_CText_InitializeVisualTreeClone_Org, !build_before_w10_2004 },
				{ &g_CText_CloneVisualTree_Org, build_before_w10_2004 }
			}
		);

		HookHelper::GetCurrentHookTransaction().Apply(g_IWICImagingFactory2_CreateBitmapFromHBITMAP_Hook);
		HookHelper::GetCurrentHookTransaction().Apply(g_textImportHooks);

	}
	else
	{
		if (g_CDWriteText_scalar_deleting_destructor_Org)
		{
			HookHelper::GetCurrentHookTransaction().Apply(g_CDWriteText_scalar_deleting_destructor_Hook);
		}
		if (g_CDWriteText_UpdateOffset_Org)
		{
			HookHelper::GetCurrentHookTransaction().Apply(g_CDWriteText_UpdateOffset_Hook);
		}
		if (g_CDWriteText_SetSize_Org)
		{
			HookHelper::GetCurrentHookTransaction().Apply(g_CDWriteText_SetSize_Hook);
		}

		HookHelper::ApplyInlineHooks(
			std::initializer_list<HookHelper::DetourInfo>
			{
				{ &g_CDWriteText_ValidateVisual_Org },
				{ &g_CDWriteText_InitializeVisualTreeClone_Org }
			}
		);

		HookHelper::GetCurrentHookTransaction().Apply(g_ID2D1DeviceContext_DrawTextLayout_Hook);
		HookHelper::GetCurrentHookTransaction().Apply(g_ICompositionGraphicsDevice_CreateDrawingSurface_Hook);
		HookHelper::GetCurrentHookTransaction().Apply(g_ICompositionSurfaceBrush2_put_Offset_Hook);

	}
}

void CaptionTextHandler::Cleanup()
{
	g_textVisual = nullptr;
	g_dwriteTextVisual = nullptr;
	DestroyDeviceResources();
	g_textSize = {};
	g_textVisualStateMap.clear();
}
