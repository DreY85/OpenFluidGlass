#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace OpenGlass::PillWave
{
	// Packed into a 64-bit window property on a FluidGlassTaskbarPill HWND so dwmcore
	// can deform the real Fluid Glass pill directly in Blur.Common.hlsli without any overlay.
	inline constexpr wchar_t Property[] = L"OpenFluidGlass.PillWave.v1";

	enum Kind : unsigned
	{
		None = 0,
		Fold = 1,       // Minimize: dip under icon then outward twin crests
		Seam = 2,       // Close: outward twin crests from icon
		StartOpen = 3,  // Start open: upward bulge at Start button + rightward crest
		StartClose = 4, // Start close: crest returning into Start button
		StartLens = 5,  // StartGlass: expanding elliptical glass lens reveal from Start button
		IdlePad = 6,    // Taskbar pill at rest with permanent transparent top headroom (zero resize flash)
	};

	struct State
	{
		unsigned kind{};
		float phase{};   // 0..1
		float anchorX{}; // logical px relative to pill.left
		float topPad{};  // logical px of transparent headroom above normal pill top
	};

	inline std::uint64_t Pack(const State& s) noexcept
	{
		if (s.kind == None || s.kind > IdlePad)
		{
			return 0;
		}
		const auto k = static_cast<std::uint64_t>(s.kind & 7u);
		const auto p = static_cast<std::uint64_t>(std::lround(std::clamp(s.phase, 0.f, 1.f) * 65535.f)) & 0xFFFFull;
		const auto ax = static_cast<std::int16_t>(std::clamp(std::lround(s.anchorX * 4.f), -32768l, 32767l));
		const auto au = static_cast<std::uint64_t>(static_cast<std::uint16_t>(ax));
		const auto pad = static_cast<std::uint64_t>(std::clamp(std::lround(s.topPad * 4.f), 0l, 4095l)) & 0xFFFull;
		return k | (p << 3) | (au << 19) | (pad << 35);
	}

	inline State Unpack(std::uint64_t v) noexcept
	{
		const unsigned k = static_cast<unsigned>(v & 7ull);
		if (k == None || k > IdlePad)
		{
			return {};
		}
		const float phase = static_cast<float>((v >> 3) & 0xFFFFull) / 65535.f;
		const auto ax = static_cast<std::int16_t>(static_cast<std::uint16_t>((v >> 19) & 0xFFFFull));
		const float anchorX = static_cast<float>(ax) * 0.25f;
		const float topPad = static_cast<float>((v >> 35) & 0xFFFull) * 0.25f;
		return { k, phase, anchorX, topPad };
	}
}
