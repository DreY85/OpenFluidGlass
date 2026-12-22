#pragma once
#include <d2d1.h>
#include <cmath>

namespace OpenGlass::PillGeometry
{
	// A maximized window can cover the entire wave strip. Using the remaining
	// rectangle for fgRect would subtract that strip a second time in LgMask.
	// Keep clipping and sampling on the visible geometry. Only the optical
	// coordinate system (including wave anchors and round caps) uses the full pill.
	[[nodiscard]] inline D2D1_RECT_F OpticalBounds(bool pill, const D2D1_RECT_F& full, const D2D1_RECT_F& visible) noexcept
	{
		constexpr float tolerance = 0.5f; // subpixel rounding of the occlusion rectangles
		if (pill && full.right > full.left && full.bottom > full.top &&
			std::isfinite(full.right - full.left) && std::isfinite(full.bottom - full.top) &&
			full.left <= visible.left + tolerance && full.top <= visible.top + tolerance &&
			full.right >= visible.right - tolerance && full.bottom >= visible.bottom - tolerance)
		{
			return full;
		}
		return visible;
	}
}
