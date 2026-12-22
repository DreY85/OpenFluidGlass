#pragma once
#include "WindowsBuild.hpp"
#include <atomic>
#include <array>
#include <bit>

namespace OpenGlass::MotionSettings
{
	inline bool NativeBuild() noexcept
	{
		const auto build = WindowsBuild();
		return build >= 19041 && build < 28000;
	}

	// Old installations only have AppMotion. An explicit native preference always wins on Legacy.
	template<typename Read>
	bool AppWindows(Read read) noexcept
	{
		const DWORD oldPreference = read(L"FluidGlassAppMotion", 0);
		return (NativeBuild() ? read(L"FluidGlassWindowDroplet", oldPreference) : oldPreference) != 0;
	}

	inline bool SystemAllowsMotion() noexcept
	{
		BOOL animate = TRUE;
		return !SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animate, 0) || animate;
	}

	inline constexpr DWORD StyleCount = 17;
	inline constexpr DWORD Portal = 15, Incursion = 16;
	static_assert(StyleCount <= 24); // selection reserves the low byte for the fixed ID
	inline constexpr DWORD AllStyles = (1u << StyleCount) - 1;
	inline constexpr DWORD Style(DWORD style) noexcept
	{
		return style < StyleCount ? style : 0;
	}

	// Publish one consistent selection to the animation thread. Only random mode has a pool.
	template<typename Read>
	DWORD Selection(Read read) noexcept
	{
		const DWORD fixed = Style(read(L"FluidGlassMotionStyle", 0));
		if (!read(L"FluidGlassMotionRandom", 0))
		{
			return fixed;
		}
		const DWORD favorites = read(L"FluidGlassMotionFavorites", 0) & AllStyles;
		const DWORD pool = favorites ? favorites : AllStyles;
		return fixed | (pool << 8);
	}

	inline DWORD Pick(DWORD selection, DWORD seed, DWORD previous = StyleCount) noexcept
	{
		DWORD pool = (selection >> 8) & AllStyles;
		if (!pool)
		{
			return Style(selection & 255);
		}
		if (previous < StyleCount && (pool & (pool - 1)))
		{
			pool &= ~(1u << previous);
		}
		seed ^= seed >> 16;
		seed *= 0x7feb352du;
		seed ^= seed >> 15;
		seed *= 0x846ca68bu;
		seed ^= seed >> 16;
		DWORD rank = seed % std::popcount(pool);
		while (rank)
		{
			pool &= pool - 1;
			--rank;
		}
		return std::countr_zero(pool);
	}

	// Two independent histories per HWND. A minimize/restore must not replace the style
	// chosen at open. Bounded storage, no heap, locks or external calls in the lookup.
	// Slot = 32-bit Windows handle, 5-bit style, direction, 26-bit millisecond stamp.
	class PairHistory
	{
		std::array<std::atomic<ULONGLONG>, 512> m_slots{};
		std::atomic<DWORD> m_last{ StyleCount };
	public:
		DWORD Resolve(DWORD key, DWORD selection, bool begin, DWORD now, DWORD seed) noexcept
		{
			const DWORD pool = (selection >> 8) & AllStyles;
			const DWORD fresh = Pick(selection, seed, m_last.load(std::memory_order_relaxed));
			if (!key)
			{
				m_last.store(fresh, std::memory_order_relaxed);
				return fresh;
			}
			const DWORD first = ((key ^ (key >> 16)) * 2654435761u) >> 23;
			for (DWORD probe = 0; probe < 16; ++probe)
			{
				auto& slot = m_slots[(first + probe) & 511];
				auto old = slot.load(std::memory_order_relaxed);
				for (int retry = 0; retry < 3; ++retry)
				{
					const bool matches = static_cast<DWORD>(old) == key;
					if (old && !matches && probe != 15)
					{
						break;
					}
					const DWORD previous = (old >> 32) & 31;
					const bool opening = ((old >> 37) & 1) != 0;
					const DWORD age = (now - static_cast<DWORD>(old >> 38)) & 0x3ffffff;
					const bool duplicate = opening == begin && age < 250;
					const bool reuse = matches && (pool & (1u << previous)) && (duplicate || (!begin && opening));
					const DWORD style = reuse ? previous : fresh;
					const ULONGLONG next = key | (ULONGLONG(style) << 32) | (ULONGLONG(begin) << 37) | (ULONGLONG(now) << 38);
					if (slot.compare_exchange_strong(old, next, std::memory_order_relaxed))
					{
						if (!reuse)
						{
							m_last.store(style, std::memory_order_relaxed);
						}
						return style;
					}
				}
			}
			return fresh;
		}
	};

	inline DWORD ForGesture(DWORD selection, HWND window, bool fold, bool begin) noexcept
	{
		if (!(selection >> 8))
		{
			return Style(selection & 255);
		}
		static PairHistory visibility, taskbar;
		static std::atomic<DWORD> counter{};
		const DWORD now = static_cast<DWORD>(GetTickCount64());
		const DWORD key = static_cast<DWORD>(reinterpret_cast<ULONG_PTR>(window));
		return (fold ? taskbar : visibility).Resolve(key, selection, begin, now,
			now ^ key ^ (counter.fetch_add(1, std::memory_order_relaxed) * 0x9e3779b9u));
	}
}
