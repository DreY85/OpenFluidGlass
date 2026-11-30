#include "pch.h"
#include "GlassEffectBrush.hpp"

using namespace OpenGlass;
namespace OpenGlass::GlassEffectBrush
{
	std::unordered_map<uDWM::CTopLevelWindow*, winrt::com_ptr<uDWM::CSolidColorLegacyMilBrushProxy>> g_glassEffectBrushMap{};
	std::unordered_map<uDWM::CTopLevelWindow*, bool> g_squareMap{};

	// Temporary diagnostics for the F11 corners (LISTA 13), remove before release.
	struct CornerLog
	{
		float radius{ -1.f };
		LONG width{ -1 };
		LONG height{ -1 };
		bool maximized{};
		bool square{};
		int marker[4]{ -1, -1, -1, -1 };
	};
	std::unordered_map<uDWM::CTopLevelWindow*, CornerLog> g_cornerLogMap{};
	unsigned g_cornerLines{};
}

winrt::com_ptr<uDWM::CSolidColorLegacyMilBrushProxy> GlassEffectBrush::GetOrCreate(uDWM::CTopLevelWindow* window, bool createIfNecessary)
{
	if (createIfNecessary)
	{
		auto& glassBrush = g_glassEffectBrushMap[window];
		if (!glassBrush)
		{
			THROW_IF_FAILED(
				uDWM::CDesktopManager::GetInstance()->GetCompositor()->CreateSolidColorLegacyMilBrushProxy(
					glassBrush.put()
				)
			);
		}

		return glassBrush;
	}

	const auto it = g_glassEffectBrushMap.find(window);
	return it == g_glassEffectBrushMap.end() ? nullptr : it->second;
}

void GlassEffectBrush::Remove(uDWM::CTopLevelWindow* window)
{
	g_glassEffectBrushMap.erase(window);
	g_squareMap.erase(window);
	g_cornerLogMap.erase(window);
}

void GlassEffectBrush::RemoveAll()
{
	g_glassEffectBrushMap.clear();
	g_squareMap.clear();
	g_cornerLogMap.clear();
}

bool GlassEffectBrush::SquareChanged(uDWM::CTopLevelWindow* window, bool square)
{
	const auto [it, inserted] = g_squareMap.try_emplace(window, square);
	if (inserted || it->second == square)
	{
		return false;
	}
	it->second = square;
	return true;
}

void GlassEffectBrush::LogCorners(uDWM::CTopLevelWindow* window, int site, bool square)
{
	const auto data = window ? window->GetData() : nullptr;
	if (!data || site < 0 || site > 3 || g_cornerLines >= 20000)
	{
		return;
	}
	auto& log = g_cornerLogMap[window];
	wchar_t line[256]{};
	if (site == 0)
	{
		const auto getRadius = uDWM::Symbol_CTopLevelWindow_GetFloatCornerRadiusForCurrentStyle.try_get();
		const float radius = getRadius ? getRadius(window) : -2.f;
		const auto& rect = data->GetWindowRect();
		const LONG width = rect.right - rect.left;
		const LONG height = rect.bottom - rect.top;
		const bool maximized = window->IsWindowMaximized();
		if (radius == log.radius && width == log.width && height == log.height && maximized == log.maximized && square == log.square)
		{
			return;
		}
		log.radius = radius;
		log.width = width;
		log.height = height;
		log.maximized = maximized;
		log.square = square;
		swprintf_s(
			line, L"[OpenGlass] corners: hwnd 0x%p state radius %.2f maximized %d size %ldx%ld at %ld,%ld square %d brush %d\n",
			data->GetHwnd(), radius, maximized ? 1 : 0, width, height, rect.left, rect.top, square ? 1 : 0, GetOrCreate(window) ? 1 : 0
		);
	}
	else
	{
		if (log.marker[site] == (square ? 1 : 0))
		{
			return;
		}
		log.marker[site] = square ? 1 : 0;
		static const wchar_t* const names[4]{ L"state", L"frame", L"client blur", L"accent" };
		swprintf_s(line, L"[OpenGlass] corners: hwnd 0x%p %s marker square %d\n", data->GetHwnd(), names[site], square ? 1 : 0);
	}
	++g_cornerLines;
	OutputDebugStringW(line);
}
