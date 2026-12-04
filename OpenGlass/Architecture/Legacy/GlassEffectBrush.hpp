#pragma once
#include "uDwmProjection.hpp"

namespace OpenGlass::GlassEffectBrush
{
	winrt::com_ptr<uDWM::CSolidColorLegacyMilBrushProxy> GetOrCreate(
		uDWM::CTopLevelWindow* window,
		bool createIfNecessary = false
	);
	void Remove(uDWM::CTopLevelWindow* window);
	void RemoveAll();
	// Remembers whether the window's glass has square corners. True when that changed since the last call for the
	// window, false the first time.
	bool SquareChanged(uDWM::CTopLevelWindow* window, bool square);
}
