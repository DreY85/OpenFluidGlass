#pragma once

#include <windows.h>
#include <algorithm>
#include <cstdint>
#include <numeric>

namespace OpenGlass::WindowButton
{
	// Windows gives some windows a minimize rectangle 1 px wide that is not on their taskbar button (seen for windows run as
	// administrator), so uDWM's droplet and the taskbar ripple would land on another app. pillhost (appmotion.h) finds the
	// real button and publishes its centre as window properties on its hidden host window, where the window droplet in
	// dwm.exe reads it (WindowMotionHandler). Each slot holds one window; pillhost reuses them in turn.
	inline constexpr wchar_t HostClass[] = L"FluidGlassTaskbarHost";
	inline constexpr unsigned SlotCount{ 4 };
	inline constexpr const wchar_t* Slots[SlotCount]{
		L"OpenFluidGlass.WindowButton.v1.0",
		L"OpenFluidGlass.WindowButton.v1.1",
		L"OpenFluidGlass.WindowButton.v1.2",
		L"OpenFluidGlass.WindowButton.v1.3"
	};
	// A minimize rectangle narrower than this, in physical pixels, is not a taskbar button.
	inline constexpr LONG MinButtonWidth{ 8 };

	// Bits 0-31 the window handle (handles keep their meaning in 32 bits across processes), bits 32-47 the button's centre X in
	// screen pixels, bit 48 set so a published value is never 0.
	inline std::uint64_t Pack(HWND window, LONG x) noexcept
	{
		const auto handle = static_cast<std::uint64_t>(static_cast<std::uint32_t>(reinterpret_cast<ULONG_PTR>(window)));
		const auto position = static_cast<std::uint64_t>(static_cast<std::uint16_t>(static_cast<std::int16_t>(std::clamp<LONG>(x, -32768, 32767))));
		return handle | (position << 32) | (1ull << 48);
	}

	inline bool Unpack(std::uint64_t value, HWND window, LONG& x) noexcept
	{
		if (!((value >> 48) & 1ull) || static_cast<std::uint32_t>(value) != static_cast<std::uint32_t>(reinterpret_cast<ULONG_PTR>(window)))
		{
			return false;
		}
		x = static_cast<std::int16_t>(static_cast<std::uint16_t>((value >> 32) & 0xFFFFull));
		return true;
	}

	inline bool Read(HWND host, HWND window, LONG& x) noexcept
	{
		if (!host || !window)
		{
			return false;
		}
		for (const auto* name : Slots)
		{
			if (Unpack(static_cast<std::uint64_t>(reinterpret_cast<ULONG_PTR>(GetPropW(host, name))), window, x))
			{
				return true;
			}
		}
		return false;
	}

	// Resolve in physical desktop pixels. A one-pixel shell placeholder is not
	// an app button. Prefer the XAML match published for this particular HWND.
	inline bool Center(HWND window, POINT& point) noexcept
	{
		using MinimizeRect = BOOL(WINAPI*)(HWND, LPRECT);
		static const auto getRect = reinterpret_cast<MinimizeRect>(
			GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetWindowMinimizeRect"));
		if (!window || !getRect) return false;
		RECT rect{};
		if (!getRect(window, &rect) || IsRectEmpty(&rect)) return false;
		POINT candidate{ std::midpoint(rect.left, rect.right), std::midpoint(rect.top, rect.bottom) };
		if (rect.right - rect.left < MinButtonWidth && !Read(FindWindowW(HostClass, nullptr), window, candidate.x))
		{
			return false;
		}
		if (!MonitorFromPoint(candidate, MONITOR_DEFAULTTONULL)) return false;
		point = candidate;
		return true;
	}
}
