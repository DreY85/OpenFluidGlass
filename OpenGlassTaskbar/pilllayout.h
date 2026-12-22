#pragma once
#include "pillshare.h"
#include <algorithm>
#include <cmath>

// The glass and the XAML hover must round the height, padding and gap in
// physical pixels in the same order, including at fractional DPI.
namespace TaskbarLayout
{
	inline RECT Transposed(const RECT& r)
	{
		return { r.top, r.left, r.bottom, r.right };
	}

	// Turns the groups the TAP reports into pill rectangles, relative to the taskbar. On a side of the screen
	// the taskbar is a tall band: there the layout runs on the groups turned on their side, then turns the pills back,
	// so "height" is the pill's thickness across the band and padding and gap run along it.
	template<typename Style>
	inline void Layout(const RECT (&reported)[PillCount], int barWidth, int barHeight, double scale, const Style& style, RECT (&pills)[PillCount])
	{
		const bool vertical = barHeight > barWidth;
		RECT groups[PillCount];
		for (UINT i = 0; i < PillCount; ++i) groups[i] = vertical ? Transposed(reported[i]) : reported[i];
		if (vertical) barWidth = barHeight;
		const auto px = [scale](int value) { return static_cast<LONG>(std::lround(value * scale)); };
		const LONG padding = px(style.padding), halfGap = px(style.gap) / 2;
		const auto make = [&](const RECT& group, LONG left, LONG right) -> RECT
		{
			if (group.right <= group.left) return {};
			const LONG height = std::min<LONG>(px(style.height), group.bottom - group.top);
			const LONG top = (group.top + group.bottom - height) / 2;
			return { std::max<LONG>(left, 0), top, std::min<LONG>(right, barWidth), top + height };
		};
		const RECT& apps = groups[0];
		const RECT& tray = groups[1];
		const RECT& clock = groups[2];
		pills[0] = make(apps, apps.left - padding, apps.right + padding);
		if (style.join || tray.right <= tray.left || clock.right <= clock.left)
		{
			RECT both{};
			UnionRect(&both, &tray, &clock);
			pills[1] = make(both, both.left - padding, both.right + padding / 2);
			pills[2] = {};
		}
		else
		{
			// The tray and the clock touch, so each gives up half the gap.
			pills[1] = make(tray, tray.left - padding, tray.right - halfGap);
			pills[2] = make(clock, clock.left + halfGap, clock.right + padding / 2);
		}
		if (vertical)
		{
			for (auto& pill : pills) pill = Transposed(pill);
		}
	}
}
