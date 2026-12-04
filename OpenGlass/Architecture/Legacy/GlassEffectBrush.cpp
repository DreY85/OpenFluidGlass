#include "pch.h"
#include "GlassEffectBrush.hpp"

using namespace OpenGlass;
namespace OpenGlass::GlassEffectBrush
{
	std::unordered_map<uDWM::CTopLevelWindow*, winrt::com_ptr<uDWM::CSolidColorLegacyMilBrushProxy>> g_glassEffectBrushMap{};
	std::unordered_map<uDWM::CTopLevelWindow*, bool> g_squareMap{};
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
}

void GlassEffectBrush::RemoveAll()
{
	g_glassEffectBrushMap.clear();
	g_squareMap.clear();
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
