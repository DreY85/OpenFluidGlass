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
	// Temporary diagnostics for the F11 corners (LISTA 13), remove before release. Writes to OutputDebugString when a
	// window's corner state changes (site 0) or a glass path writes a different square marker (site 1 frame, 2 client
	// blur, 3 accent).
	void LogCorners(uDWM::CTopLevelWindow* window, int site, bool square);
}
