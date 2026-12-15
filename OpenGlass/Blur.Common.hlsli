#ifndef BLUR_COMMON_HLSLI
#define BLUR_COMMON_HLSLI

#include "Common.hlsli"

cbuffer BlurVSConstants : register(b0)
{
	float2 viewportSize;
	float2 _vsPadding;
};

cbuffer BlurPSConstants : register(b0)
{
	float4 conv[8];
	float4 afterglow;
	float4 blurBalance;
	float4 color;
	float4 fallback;
	float4 fgRect;		// left, top, right, bottom of the glass, back-buffer pixels
	float4 fgTex;		// uv per pixel (x, y), corner radius in pixels, enabled
	float4 fgOptics;	// index of refraction, bezel width, glass thickness, refraction scale
	float4 fgLook;		// dispersion, saturation, readability, glass-to-background gap
	float4 fgRim;		// rim light strength, shine exponent, light angle in radians, bezel profile
	float4 fgFull;		// uv per pixel of the full-resolution copy (x, y), clarity, softness in pixels
	float4 fgClearPane;  // normalized empty part of the file view, or zeros
	float4 fgLimit;		// longest refraction shift in pixels, 1 for a pill cut to its rounded outline, grain strength,
						// 1 for the shadow lift in light mode
	float4 fgDpi;		// physical pixels per logical pixel (the monitor's DPI / 96), realistic glass (0 off, 1 with all
						// of its green, 2 with none of it), the direction toward the light (cos and sin of the light angle)
};

Texture2D<float4> texture0 : register(t0);
Texture2D<float4> texture1 : register(t1);	// Fluid Glass: full-resolution copy of the backdrop
SamplerState sampler0 : register(s0);

struct VS_INPUT
{
	float2 pos : POSITION;
	float2 tex0 : TEXCOORD0;
	float4 tex1 : TEXCOORD1; // (uv0.xy, uv1.xy)
	float4 tex2 : TEXCOORD2; // (uv2.xy, uv3.xy)
	float4 tex3 : TEXCOORD3; // (uv4.xy, uv5.xy)
	float4 tex4 : TEXCOORD4; // (uv6.xy, uv7.xy)
};

struct PS_INPUT
{
	float4 pos : SV_POSITION0;
	float2 tex0 : TEXCOORD0;
	float4 tex1 : TEXCOORD1;
	float4 tex2 : TEXCOORD2;
	float4 tex3 : TEXCOORD3;
	float4 tex4 : TEXCOORD4;
};

static const minfloat3 grayFactor = minfloat3(0.2126, 0.7152, 0.0722);

//----------------------------------------------------------------------------------
// Fluid Glass
//
// The edge of the glass is a convex bezel. A ray coming straight from the eye refracts
// where it enters the glass (Snell's law, air 1.0 to glass ~1.5) and travels down through
// the glass thickness. Where it lands on the background, compared with where it would have
// landed without glass, is the displacement. A convex bezel pulls rays inward, so the
// edge shows the background from further inside, compressed, as on Apple's glass design.
//----------------------------------------------------------------------------------

// Bezel shape: 0 Squircle, 1 Circle, 2 Lip, 3 Bevel, 4 Lens, 5 Reeded, 6 Concave, 7 Cylinder, 8 Fresnel, 9 Aurora,
// 10 Waves, 11 Frosted, 12 Bubbles, 13 Kaleidoscope, 14 Kaleidoscope with 12 large slices, 15 Cracked glass, 16 Fluted,
// 17 Ondulating, 18 Molten iridescent, 19 Starfield, 20 Winter.
// Lens, Reeded, Cylinder and the shapes from Aurora on keep the Squircle edge. Lens and Cylinder magnify the backdrop
// behind them, Aurora spreads bright parts of it into a spectrum, Starfield and Winter draw a sky behind the glass,
// Winter snow and frost on it, the others add a pattern over the whole glass.
int LgProfile()
{
	return (int)(fgRim.w + 0.5f);
}
// Bevel, Concave and Fresnel run their curve from the outline to the middle line instead of across the bezel.
// Past this half height Concave and Fresnel grow their rise with the glass, so they keep their slope.
static const float LgWholeSpan = 300.0f;
bool LgWhole(int profile)
{
	return profile == 3 || profile == 6 || profile == 8;
}
// Windows scales the desktop with its DPI. The optics run in logical pixels, the pixels at 100% scale that the settings
// and the pattern sizes are given in, so the glass looks the same at any scale. This is how many physical pixels make
// one logical pixel. fgRect, the corner radius in fgTex.z, fgLimit.x and the uv steps stay in physical pixels.
float LgK()
{
	return fgDpi.x;
}

// The direction toward the light, (cos, sin) of the light angle in fgRim.z. The CPU works it out once per draw, so no
// pixel computes it.
float2 LgLight()
{
	return fgDpi.zw;
}

// Liquid surface wave on a floating taskbar pill (fgLimit.y > 0.5 && fgClearPane.x > 0.5).
// fgClearPane carries { kind, phase, anchorLocalX, topPad } in logical pixels.
// Matches GlassMotion.hlsl's DockFold (1), DockSeam (2), DockLens Open (3) and Close (4).
void LgPillWave(float2 p, float4 rect, out float topPad, out float dy, out float light)
{
	topPad = 0.0f;
	dy = 0.0f;
	light = 0.0f;
	[branch] if (fgLimit.y > 0.5f && fgClearPane.x > 0.5f)
	{
		topPad = fgClearPane.w;
		int kind = (int)(fgClearPane.x + 0.5f);
		if (kind >= 1 && kind <= 4)
		{
			float t = saturate(fgClearPane.y);
			float dx = (p.x - rect.x) - fgClearPane.z;
			float pillH = max(rect.w - (rect.y + topPad), 12.0f);
			float hScale = min(1.0f, pillH / 34.0f);
			float ends = smoothstep(0.0f, 12.0f, min(p.x - rect.x, rect.z - p.x));
			float shift = 0.0f;
			float glow = 0.0f;
			if (kind == 1)
			{
				// Fold (minimize): dip under icon then twin outward crests.
				float pressure = smoothstep(0.0f, 1.0f, t / 0.36f) * (1.0f - smoothstep(0.0f, 1.0f, (t - 0.39f) / 0.41f));
				float release = smoothstep(0.0f, 1.0f, (t - 0.38f) / 0.18f) * (1.0f - smoothstep(0.0f, 1.0f, (t - 0.76f) / 0.24f));
				float d0 = dx / 30.0f;
				float d1 = dx / 28.0f;
				float df = (abs(dx) - 9.0f - 170.0f * max(0.0f, t - 0.38f)) / 13.0f;
				float front = exp(-df * df);
				shift = 10.0f * exp(-d0 * d0) * pressure - 5.0f * front * release;
				glow = exp(-d1 * d1) * pressure + front * release;
			}
			else if (kind == 2)
			{
				// Seam (close): twin outward crests from closed app's icon.
				float w = sin(3.14159265f * t);
				float df = (abs(dx) - 5.0f - 124.0f * t) / 14.0f;
				float crest = w * exp(-df * df);
				shift = -8.5f * crest;
				glow = crest;
			}
			else
			{
				// Start open (3) / close (4): bulge over Start button + travelling rightward crest.
				float pPhase = kind == 4 ? (1.0f - t) : t;
				float w = sin(3.14159265f * t);
				float d0 = dx / 26.0f;
				float df = (dx - 8.0f - 140.0f * pPhase) / 19.0f;
				float core = w * exp(-d0 * d0);
				float crest = w * exp(-df * df);
				shift = -9.0f * core - 4.5f * crest;
				glow = core + 0.75f * crest;
			}
			dy = shift * hScale * ends;
			light = glow * ends;
		}
	}
}

// Depth inside the glass outline in logical pixels, at a point p in logical pixels; zero on the outline.
// Each contour at depth t is the outline shrunk by t with its corner radius grown to r + t.
// Plain distance keeps the corner radius shrinking to zero, so with a bezel wider than the
// window's corner radius the contours meet at a sharp diagonal and the refraction tears along it.
// A pill's bezel reaches its middle, where a growing radius would outgrow the shrinking contour
// (r + t > shortHalf - t) and the top and bottom contours would meet in a crease along the middle line.
// So from that depth on its contours keep the radius they can hold, shortHalf - t: concentric round ends.
// The shapes that span the whole glass reach the middle of every glass, so a window takes the same contours.
// At that depth both kinds are one stadium.
float LgDepth(float2 p)
{
	float4 rect = fgRect / LgK();
	float topPad, waveDy, waveLight;
	LgPillWave(p, rect, topPad, waveDy, waveLight);
	rect.y += topPad;
	float baseH = max(rect.w - rect.y, 4.0f);
	float curH = max(baseH - waveDy, 4.0f);
	p.y = rect.w - (rect.w - p.y) * (baseH / curH);
	float2 halfSize = (rect.zw - rect.xy) * 0.5f;
	float shortHalf = min(halfSize.x, halfSize.y);
	float r = min(fgTex.z / LgK(), shortHalf);
	float2 offset = abs(p - (rect.xy + rect.zw) * 0.5f);
	float2 A = offset - halfSize + r;
	// Straight sides: the contour radius cancels out.
	float t = r - max(A.x, A.y);
	if (min(A.x, A.y) + 2.0f * t > 0.0f)
	{
		// Corner arc: |A + 2t| = r + t, a quadratic in t; the larger root is the one at zero on the outline.
		float qa = 7.0f;
		float qb = 4.0f * (A.x + A.y) - 2.0f * r;
		float qc = dot(A, A) - r * r;
		t = (-qb + sqrt(max(qb * qb - 4.0f * qa * qc, 0.0f))) / (2.0f * qa);
	}
	if ((fgLimit.y > 0.5f || LgWhole(LgProfile())) && t > (shortHalf - r) * 0.5f)
	{
		float2 B = offset - halfSize + shortHalf;
		t = shortHalf - (length(max(B, 0.0f)) + min(max(B.x, B.y), 0.0f));
	}
	return t;
}
// How much of the pixel lies inside a pill's rounded outline; 1 for any other glass.
// Windows draws the glass over the whole window rectangle, so a pill fades it out over
// one pixel outside its outline and the blend keeps the back buffer in the corners.
float LgMask(float2 p)
{
	float result = 1.0f;
	if (fgLimit.y < 0.5f)
	{
		// StartLens (kind == 5): expanding elliptical lens reveal on StartGlass.
		[branch] if (fgClearPane.x > 4.5f)
		{
			float k = LgK();
			float2 pl = p / k;
			float4 rect = fgRect / k;
			float t = saturate(fgClearPane.y);
			float2 a = float2(rect.x + fgClearPane.z, rect.w + 8.0f);
			float2 farC = float2(max(a.x - rect.x, rect.z - a.x), a.y - rect.y);
			float rad = (length(float2(farC.x * 0.82f, farC.y)) + 10.0f) * smoothstep(0.0f, 1.0f, t);
			float2 q = pl - a;
			q.x *= 0.82f;
			float ellipseMask = saturate((rad - length(q)) * k + 0.5f);
			// Keep StartGlass's rounded corners intact when blending with m_blendStatePill.
			float2 hs = (rect.zw - rect.xy) * 0.5f;
			float cr = min(fgTex.z / k, min(hs.x, hs.y));
			float2 rq = abs(pl - (rect.xy + rect.zw) * 0.5f) - hs + cr;
			float rectMask = saturate(0.5f - (length(max(rq, 0.0f)) + min(max(rq.x, rq.y), 0.0f) - cr) * k);
			result = ellipseMask * rectMask;
		}
		return result;
	}
	[branch] if (fgClearPane.x > 0.5f)
	{
		float k = LgK();
		float2 pl = p / k;
		float4 rect = fgRect / k;
		float topPad, waveDy, waveLight;
		LgPillWave(pl, rect, topPad, waveDy, waveLight);
		rect.y += topPad;
		float baseH = max(rect.w - rect.y, 4.0f);
		float curH = max(baseH - waveDy, 4.0f);
		float scaleY = baseH / curH;
		pl.y = rect.w - (rect.w - pl.y) * scaleY;
		float2 halfSize = (rect.zw - rect.xy) * 0.5f;
		float r = min(fgTex.z / k, min(halfSize.x, halfSize.y));
		float2 q = abs(pl - (rect.xy + rect.zw) * 0.5f) - halfSize + r;
		float outside = (length(max(q, 0.0f)) + min(max(q.x, q.y), 0.0f) - r) * k / max(scaleY, 1.0f);
		result = saturate(0.5f - outside);
	}
	else
	{
		float2 halfSize = (fgRect.zw - fgRect.xy) * 0.5f;
		float r = min(fgTex.z, min(halfSize.x, halfSize.y));
		float2 q = abs(p - (fgRect.xy + fgRect.zw) * 0.5f) - halfSize + r;
		float outside = length(max(q, 0.0f)) + min(max(q.x, q.y), 0.0f) - r;
		result = saturate(0.5f - outside);
	}
	return result;
}
// Bezel height from the outer edge (u = 0) to the flat top (u = 1).
float LgConvex(float u)
{
	float k = 1.0f - u;
	return LgProfile() == 1 ? sqrt(max(1.0f - k * k, 0.0f)) : pow(max(1.0f - k * k * k * k, 0.0f), 0.25f);
}
float LgHeight(float u)
{
	int profile = LgProfile();
	if (profile == 2)
	{
		float s = u * u * u * (u * (u * 6.0f - 15.0f) + 10.0f);
		return lerp(LgConvex(u), 1.0f - LgConvex(u), s);
	}
	if (profile == 3)
	{
		// Bevel: a straight slope from the outline up to the middle line, like a hip roof. Only the last 15% rounds off,
		// so the two halves meet level instead of in a sharp crease that would tear the backdrop along the middle.
		// The straight part rises one unit per unit, so LgCompose sets its steepness through the rise it scales this by.
		float over = max(u - 0.85f, 0.0f);
		return u - over * over / 0.3f;
	}
	if (profile == 8)
	{
		// Fresnel: rings cut from a lens that is thin at the outline and thickest along the middle line, where it is
		// level, so the halves meet smoothly.
		float k = 1.0f - u;
		return 1.0f - k * k;
	}
	if (profile == 6)
	{
		// Concave: thickest at the outline and thinnest along the middle line, where it is level. It bends the
		// backdrop outward, so the glass shows it smaller.
		float k = 1.0f - u;
		return k * k;
	}
	return LgConvex(u);
}

// How far, sideways, a vertical ray lands after refracting at a surface with normal N
// and travelling depth pixels down.
float LgLateral(float2 N, float eta, float depth)
{
	float2 r = refract(float2(0.0f, -1.0f), N, eta);
	return r.y < -1e-3f ? r.x / -r.y * depth : 0.0f;
}

// Sideways shift in logical pixels for each channel, where n is the downhill direction on the glass, N the surface normal and
// depth how far the light travels through glass and gap. Dispersion bends red less and blue more.
void LgShift(float2 n, float2 N, float depth, out float2 pg, out float2 pr, out float2 pb)
{
	float ior = fgOptics.x;
	pg = -n * LgLateral(N, 1.0f / ior, depth) * fgOptics.w;
	pr = -n * LgLateral(N, 1.0f / max(ior - fgLook.x, 1.0001f), depth) * fgOptics.w;
	pb = -n * LgLateral(N, 1.0f / (ior + fgLook.x), depth) * fgOptics.w;
	// Only the redrawn region plus the blur expansion holds current pixels, so the shift stays inside it.
	float limit = fgLimit.x / LgK();
	pg = clamp(pg, -limit, limit);
	pr = clamp(pr, -limit, limit);
	pb = clamp(pb, -limit, limit);
}

float4 LgBlurAt(PS_INPUT input, float2 duv)
{
	float4 s = 0;
	s += conv[0].x * texture0.SampleLevel(sampler0, input.tex1.xy + duv, 0.0f);
	s += conv[1].x * texture0.SampleLevel(sampler0, input.tex1.zw + duv, 0.0f);
	s += conv[2].x * texture0.SampleLevel(sampler0, input.tex2.xy + duv, 0.0f);
	s += conv[3].x * texture0.SampleLevel(sampler0, input.tex2.zw + duv, 0.0f);
	s += conv[4].x * texture0.SampleLevel(sampler0, input.tex3.xy + duv, 0.0f);
	s += conv[5].x * texture0.SampleLevel(sampler0, input.tex3.zw + duv, 0.0f);
	s += conv[6].x * texture0.SampleLevel(sampler0, input.tex4.xy + duv, 0.0f);
	s += conv[7].x * texture0.SampleLevel(sampler0, input.tex4.zw + duv, 0.0f);
	return s;
}

// The full-resolution backdrop, blurred with a radius of fgFull.w pixels.
// Twelve taps on a golden-angle spiral with Gaussian weights cover the disc evenly.
float4 LgSharpAt(float2 uv)
{
	float4 center = texture1.SampleLevel(sampler0, uv, 0.0f);
	// Below the threshold only the center is used. Branch before the 12 taps so they are not
	// fetched and thrown away, which the compiler did with the old select at the end.
	[branch] if (fgFull.w < 0.05f)
	{
		return center;
	}
	float4 sum = center;
	float weight = 1.0f;
	[unroll] for (int i = 0; i < 12; ++i)
	{
		float r = sqrt((i + 0.5f) / 12.0f);
		float a = i * 2.39996323f;
		float w = exp(-2.0f * r * r);
		sum += texture1.SampleLevel(sampler0, uv + float2(cos(a), sin(a)) * r * fgFull.w * fgFull.xy, 0.0f) * w;
		weight += w;
	}
	return sum / weight;
}

// The blurred background seen through the glass, plus the light caught by the rim.
// Grain: a fine static noise, like frosted glass. It is tied to the glass, not to the screen, so it moves with the
// window instead of the window sliding over a fixed pattern. Returns a signed brightness offset, 0 when grain is off.
float LgGrain(float2 p)
{
	uint2 q = uint2(max(p - fgRect.xy, 0.0f));
	uint h = q.x * 1973u + q.y * 9277u + 0x68E31DA4u;
	h = (h ^ (h >> 15)) * 0x2C1B3C6Du;
	h = (h ^ (h >> 12)) * 0x297A2D39u;
	h ^= h >> 15;
	return ((h & 0xFFFFu) / 65535.0f - 0.5f) * 0.16f * fgLimit.z;
}

// A random value 0..1 for a lattice point and a seed. The textured profiles hash window-local coordinates, so their
// pattern stays on the glass when the window moves.
float LgHash(int2 c, uint seed)
{
	uint h = asuint(c.x) * 374761393u + asuint(c.y) * 668265263u + seed * 2654435761u;
	h = (h ^ (h >> 13)) * 1274126177u;
	h ^= h >> 16;
	return (h >> 8) / 16777216.0f;
}
// Smooth value noise on a lattice of cell pixels, 0..1.
float LgValueNoise(float2 x, float cell, uint seed)
{
	float2 f = x / cell;
	float2 i = floor(f);
	float2 t = f - i;
	t = t * t * (3.0f - 2.0f * t);
	int2 c = int2(i);
	return lerp(lerp(LgHash(c, seed), LgHash(c + int2(1, 0), seed), t.x),
		lerp(LgHash(c + int2(0, 1), seed), LgHash(c + int2(1, 1), seed), t.x), t.y);
}
// Frosted glass relief: fine crinkled grains about 2 px across, warped ridges with a finer octave on top, and a slight
// common flow (turned 34 degrees, stretched 1.3 times) like etched shower glass.
float LgFrostHeight(float2 q)
{
	const float cell = 2.0f;
	float2 uv = float2(dot(q, float2(0.825336f, 0.564642f)) / 1.3f, dot(q, float2(-0.564642f, 0.825336f)));
	float2 w = uv + cell * 1.5f * (float2(LgValueNoise(uv, cell * 3.0f, 3u), LgValueNoise(uv, cell * 3.0f, 4u)) - 0.5f);
	float ridge = 1.0f - abs(2.0f * LgValueNoise(w, cell, 5u) - 1.0f);
	return ridge * ridge + 0.5f * LgValueNoise(w, cell * 0.5f, 6u) + 0.2f * LgValueNoise(uv, cell * 2.5f, 7u);
}
// How far LgFrostAt reaches around its centre, in pixels. GetFluidGlassReach adds it for the Frosted profile.
static const float LgFrostRadius = 36.0f;
// The backdrop blurred wide, about 13 px, so frosted glass shows only soft colour. Seven blurred samples on a spiral
// LgFrostRadius wide, turned by a different angle at every pixel, so they leave a fine noise instead of seven copies
// of every edge behind the glass.
float4 LgFrostAt(PS_INPUT input, float2 shift, float angle)
{
	float2 px = fgTex.xy * LgK();	// uv of one logical pixel
	float4 sum = LgBlurAt(input, shift * px);
	float weight = 1.0f;
	[unroll] for (int i = 0; i < 6; ++i)
	{
		float r = sqrt((i + 0.5f) / 6.0f);
		float a = angle + i * 2.39996323f;
		float w = exp(-2.0f * r * r);
		sum += LgBlurAt(input, (shift + float2(cos(a), sin(a)) * r * LgFrostRadius) * px) * w;
		weight += w;
	}
	return sum / weight;
}

// Fluted glass with a rough face (the user's pick, 2026-11-29): the backdrop blurred wide, much more across the strips
// than along them. A strip squeezes the backdrop about 6 times across, so only a wide blur there still shows on the
// screen. LgFlutedTaps blurred samples spread evenly over an ellipse LgFlutedBlur wide, turned by a different angle at
// every pixel as in LgFrostAt, so they leave a fine noise instead of copies of every edge. Even weights over an
// ellipse spread half its radius on each axis: 38 px across (the preview's 36 px and 12 px together) and 12 px along.
// Twelve taps leave about the noise of LgFrostAt (offline check, 2026-11-29).
static const float2 LgFlutedBlur = float2(76.0f, 24.0f);
static const int LgFlutedTaps = 12;
float4 LgFlutedAt(PS_INPUT input, float2 shift, float angle)
{
	float2 px = fgTex.xy * LgK();	// uv of one logical pixel
	float4 sum = 0;
	[unroll] for (int i = 0; i < LgFlutedTaps; ++i)
	{
		float r = sqrt((i + 0.5f) / LgFlutedTaps);
		float a = angle + i * 2.39996323f;
		sum += LgBlurAt(input, (shift + float2(cos(a), sin(a)) * r * LgFlutedBlur) * px);
	}
	return sum / LgFlutedTaps;
}

// One bubble at most in each cell of a square lattice, kept inside its cell together with margin radii of room for a
// shadow. o is the pixel's offset from the bubble's centre in radii, t its length, c the centre in window pixels.
struct LgBubble
{
	float2 o;
	float2 c;
	float t;
	float r;
	bool has;
};
LgBubble LgBubbleAt(float2 q, int2 k, float cell, float chance, float rmin, float rmax, uint seed, float margin)
{
	LgBubble b;
	b.has = LgHash(k, seed) < chance;
	b.r = rmin + (rmax - rmin) * pow(LgHash(k, seed + 1u), 2.5f);
	float m = 1.0f + margin * b.r;
	float room = max(cell - 2.0f * b.r - 2.0f * m, 0.0f);
	b.c = float2(k) * cell + b.r + m + float2(LgHash(k, seed + 2u), LgHash(k, seed + 3u)) * room;
	b.o = (q - b.c) / b.r;
	b.t = length(b.o);
	return b;
}
// A bubble is a small lens: it shows the backdrop around it upside down and squeezed, darker toward its rim. The
// sample comes from the full-resolution copy, so the small image stays sharp. alpha is the bubble's antialiased
// coverage, light what it catches: a highlight toward the light, a weaker caustic opposite it and a thin lit edge.
float4 LgBubbleColor(float2 p, float2 pg, LgBubble b, float2 L, out float alpha, out float light)
{
	alpha = b.has ? saturate((1.0f - b.t) * b.r) : 0.0f;
	light = 0.0f;
	float4 color = 0;
	[branch] if (alpha > 0.0f)
	{
		float limit = fgLimit.x / LgK();
		float2 s = clamp(pg - 2.8f * b.o * b.r, -limit, limit);
		color = texture1.SampleLevel(sampler0, (p + s) * (fgFull.xy * LgK()), 0.0f);
		color.rgb *= 0.82f * (1.0f - 0.6f * smoothstep(0.72f, 0.98f, b.t));
		float2 toSpot = b.o - L * 0.48f;
		float2 toCaustic = b.o + L * 0.58f;
		float spot = 0.95f * exp(-dot(toSpot, toSpot) / (2.0f * 0.13f * 0.13f));
		float caustic = b.t < 0.95f ? 0.3f * exp(-dot(toCaustic, toCaustic) / (2.0f * 0.22f * 0.22f)) : 0.0f;
		float edge = (b.t - 0.93f) / 0.035f;
		light = spot + caustic + 0.5f * exp(-edge * edge) * saturate(dot(b.o, L) / max(b.t, 1e-4f));
	}
	return color;
}

struct LgPaneSample
{
	float4 backdrop;
	float amount;
};

// Fluted glass: narrow vertical strips 21 px wide, measured on a reference picture of real fluted glass. Inside a strip
// the backdrop runs backwards and squeezed about six times, so neighbouring strips show nearly the same picture a little
// moved on, which bends the shapes behind into waves. On the lit shoulder, the first quarter of the strip, the picture
// turns round fast. Each strip also adds its own light and shadow, measured on the same picture at each of its 21 px:
// the glass shows LgFlutedS times the backdrop plus LgFlutedH, a highlight on the lit shoulder and a shadow at the seam.
// Light added rather than only multiplied keeps the relief on dark backdrops too, which gives the strips their round look.
static const float LgFlutedWidth = 21.0f;
static const float LgFlutedS[22] = { 0.91f, 0.91f, 0.91f, 1.08f, 1.11f, 1.01f, 0.90f, 0.91f, 0.93f, 0.96f, 0.99f, 1.02f,
	1.04f, 1.07f, 1.08f, 1.09f, 1.08f, 1.07f, 1.05f, 1.02f, 0.97f, 0.91f };
static const float LgFlutedH[22] = { -0.16f, -0.15f, -0.08f, -0.03f, 0.04f, 0.12f, 0.19f, 0.18f, 0.16f, 0.13f, 0.10f,
	0.07f, 0.04f, 0.01f, -0.02f, -0.05f, -0.07f, -0.10f, -0.12f, -0.13f, -0.15f, -0.16f };
// Where a pixel lies across its strip, 0 to 21 px: 0 at the dark seam, then the lit shoulder, whichever side the light
// comes from.
float LgFlutedPhase(float2 p, float2 center)
{
	float x = (p.x - center.x) / LgFlutedWidth;
	float f = x - floor(x);
	return (LgLight().x < 0.0f ? f : 1.0f - f) * LgFlutedWidth;
}

// Cracked glass: a web of cracks like a broken pane, after a close photo of one. The cracks run along the edges of
// Voronoi cells about 80 by 165 px, bent by a slow warp and a shorter curl, so the cells do not look like a honeycomb.
// Only these big pieces are drawn. A second, finer web inside half of them looked too busy and cost as much again,
// enough to drop frames on a GTX 980M. LgHash and LgValueNoise match the preview tool, so the pattern here is the one
// that was previewed.

// Value noise with its slope: x the value, y and z how much it changes per pixel along x and y.
float3 LgValueNoiseSlope(float2 x, float cell, uint seed)
{
	float2 f = x / cell;
	float2 i = floor(f);
	float2 t = f - i;
	float2 s = t * t * (3.0f - 2.0f * t);
	float2 ds = 6.0f * t * (1.0f - t) / cell;
	int2 c = int2(i);
	float a = LgHash(c, seed), b = LgHash(c + int2(1, 0), seed);
	float e = LgHash(c + int2(0, 1), seed), g = LgHash(c + int2(1, 1), seed);
	return float3(lerp(lerp(a, b, s.x), lerp(e, g, s.x), s.y), ds.x * lerp(b - a, g - e, s.y), ds.y * lerp(e - a, g - b, s.x));
}
// The point of a Voronoi cell, kept off the cell's border.
float2 LgWebPoint(int2 c, uint seed)
{
	c += 4096;
	return 0.05f + 0.9f * float2(LgHash(c, seed + 7u), LgHash(c, seed + 8u));
}
struct LgWeb
{
	float d;		// signed distance to the nearest crack, px
	float2 n;		// its unit normal, from the cell with the lower id toward the higher
	int lo;			// the two cells the crack lies between
	int hi;
	float next;		// distance to the second nearest crack, small where cracks meet
	int own;		// the pixel's own cell
};
// The nearest crack of a web whose cells are size px. The distance is found in cell space, where the cells are round,
// and turned into pixels by the slope of the warp, so a crack keeps its width wherever the warp stretches it.
LgWeb LgWebAt(float2 x, float2 size, uint seed, float curl)
{
	float3 a = LgValueNoiseSlope(x, 230.0f, seed), b = LgValueNoiseSlope(x, 1.3f * size.x, seed + 2u);
	float3 c = LgValueNoiseSlope(x, 230.0f, seed + 1u), e = LgValueNoiseSlope(x, 1.3f * size.x, seed + 3u);
	float3 wx = 0.9f * a + curl * b, wy = 0.9f * c + curl * e;
	float2 S = x / size + float2(wx.x, wy.x) - 0.5f * (0.9f + curl);
	// How cell space changes per pixel along x and along y.
	float2 Jx = float2(1.0f / size.x + wx.y, wy.y);
	float2 Jy = float2(wx.z, 1.0f / size.y + wy.z);
	float2 cellPos = floor(S);
	float2 f = S - cellPos;
	int2 base = int2(cellPos);
	float best = 1e9f;
	int2 mg = 0;
	float2 mr = 0;
	[unroll] for (int j = -1; j <= 1; ++j)
	{
		[unroll] for (int i = -1; i <= 1; ++i)
		{
			int2 g = int2(i, j);
			float2 r = float2(g) + LgWebPoint(base + g, seed) - f;
			float dd = dot(r, r);
			[flatten] if (dd < best)
			{
				best = dd;
				mg = g;
				mr = r;
			}
		}
	}
	float e1 = 1e9f, e2 = 1e9f;
	float2 en = float2(1.0f, 0.0f);
	int2 other = base + mg;
	[unroll] for (int k = -2; k <= 2; ++k)
	{
		[unroll] for (int l = -2; l <= 2; ++l)
		{
			int2 g = mg + int2(l, k);
			float2 r = float2(g) + LgWebPoint(base + g, seed) - f;
			// The distance to the edge between the two cells, in px: how far it lies along dr in cell space, over how
			// fast cell space changes along dr. The length of dr cancels, so dr is not normalised.
			float2 dr = r - mr;
			float2 m = float2(dot(dr, Jx), dot(dr, Jy));
			float inv = rsqrt(max(dot(m, m), 1e-24f));
			float ed = dot(dr, dr) > 1e-8f ? dot(0.5f * (mr + r), dr) * inv : 1e9f;
			[flatten] if (ed < e1)
			{
				e2 = e1;
				e1 = ed;
				en = m * inv;
				other = base + g;
			}
			else
			{
				e2 = min(e2, ed);
			}
		}
	}
	int2 mine = base + mg;
	int idA = (mine.x + 4096) * 8192 + mine.y + 4096;
	int idB = (other.x + 4096) * 8192 + other.y + 4096;
	bool low = idA < idB;
	LgWeb w;
	w.n = low ? en : -en;
	// A slight jag, the same on both sides of the crack.
	w.d = (low ? -e1 : e1) + (LgValueNoise(x, 19.0f, seed + 5u) - 0.5f) * 1.6f;
	w.lo = min(idA, idB);
	w.hi = max(idA, idB);
	w.next = e2;
	w.own = idA;
	return w;
}
// A crack runs right through the glass and it slants, so from the front it shows twice: where it leaves the front face
// and, a few px aside, where it reaches the back face. Between the two lines lies the fracture face. It is a mirror
// (total internal reflection) that shows the backdrop from beyond the back line, so the crack refracts. Each piece also
// leans 1 to 2 degrees its own way, about half of them, and the others lie nearly flat.
struct LgCrack
{
	float2 shift;	// how far the backdrop moves: 4 to 8 px for the piece, more at a crack, px
	float2 lean;	// the tangent of the piece's tilt, along the way it falls
	float2 n;		// the crack's unit normal
	float2 across;	// the same, pointing from the front line over the face
	float d;		// signed distance to the crack, px
	float e;		// distance from the front line over the face, px
	float width;	// how far the back line lies from the front line, px
	float face;		// 1 on the fracture face, antialiased
	float bright;	// how bright this crack is, 0 to 1
	float taper;	// 0.75 to 1, how strong this crack is
	float junction;	// distance to the second nearest crack, small where cracks meet
};
LgCrack LgCrackAt(float2 q)
{
	LgCrack c = (LgCrack)0;
	LgWeb web = LgWebAt(q, float2(80.0f, 165.0f), 401u, 0.28f);
	int2 id = int2(web.lo, web.hi);
	float h1 = LgHash(id, 411u), h2 = LgHash(id, 412u);
	c.bright = LgHash(id, 413u);
	c.taper = 0.75f + 0.25f * LgHash(id, 414u);
	float h4 = LgHash(id, 415u);
	c.d = web.d;
	c.n = web.n;
	c.junction = web.next;
	int piece = web.own;
	float tilt = radians(LgHash(int2(piece, 1), 221u) < 0.55f ? 1.0f + LgHash(int2(piece, 2), 221u) : 0.3f * LgHash(int2(piece, 3), 221u));
	float turn = 6.2831853f * LgHash(int2(piece, 4), 221u);
	c.lean = tan(tilt) * float2(cos(turn), sin(turn));
	float s = h1 > 0.5f ? 1.0f : -1.0f;
	c.e = c.d * s;
	c.across = c.n * s;
	// Each piece moves the backdrop 4 to 8 px its own way, like a slightly bent laminated piece.
	c.shift = -(4.0f + 4.0f * LgHash(int2(piece, 5), 221u)) * float2(cos(turn), sin(turn));
	[branch] if (abs(c.d) < 14.0f)
	{
		// The slant changes along the crack, so the face widens to 6 or 7 px and narrows until the two lines merge.
		c.width = (2.0f + 4.5f * h2) * (0.4f + 0.9f * LgValueNoise(q, 48.0f, 311u)) * c.taper;
		float t = saturate(c.e / max(c.width, 0.3f));
		c.face = saturate(c.e + 0.5f) * saturate(c.width - c.e + 0.5f);
		// Mirrored: the front of the face shows what lies furthest beyond it.
		c.shift += c.across * (c.face * (1.6f * c.width * (1.0f - t) + 0.8f));
		// A fracture face is curved (conchoidal), so it bends the backdrop 6 to 10 px on both sides of the crack, one way
		// on one side and the other way on the other: a line behind kinks as it crosses. It curves one way or the other.
		float bend = (6.0f + 4.0f * abs(2.0f * h4 - 1.0f)) * (h4 > 0.5f ? 1.0f : -1.0f) * min(c.taper * 1.4f, 1.0f);
		float z = (c.e - 0.5f * c.width) / (1.0f + 0.2f * c.width);
		c.shift += c.across * (bend * z * exp(0.5f - 0.5f * z * z));
	}
	return c;
}
// The green of ordinary glass, for Cracked. Its iron absorbs red most and blue a little, so light that runs a long way
// through the glass turns green (Beer-Lambert, absorption 1, 0.22 and 0.55 per unit of path). Face on, the glass looks
// clear. Toward the edge the light crosses more of it, and on a fracture face the backdrop was mirrored inside it. Every
// edge, the outer one and each crack, also glows green with the light it collects along the pane. The preview's
// glass_green at strength 1, tried on 2026-11-30.
static const float3 LgGlassAbsorb = float3(1.0f, 0.22f, 0.55f);
static const float3 LgGreenFace = float3(0.4066f, 0.8204f, 0.6096f);	// what a fracture face lets through, 0.9 units
static const float3 LgGreenFaceHue = float3(0.4956f, 1.0f, 0.743f);	// the same hue at full brightness
static const float3 LgGreenEdgeHue = float3(0.5358f, 1.0f, 0.768f);	// 0.8 units, at full brightness

// Ondulating glass: horizontal ribs 28 px tall whose middle line waves up and down 12 px every 280 px. Each rib is a
// cylinder lens that magnifies the backdrop about 3 times across it, as a fluted strip does, and it moves the backdrop
// sideways by a wave over the ribs, 14 px every 140 px, so an edge behind breaks into steps with scalloped ends.
// q is window-local. s runs -1 to 1 across the rib, top to bottom. v is the distance below the rib's upper seam, px.
struct LgRib
{
	float2 shift;
	float s;
	float v;
};
LgRib LgRibAt(float2 q, float halfHeight)
{
	const float W = 28.0f, A = 12.0f, k = 6.2831853f / 280.0f;
	float yw = q.y - A * sin(k * q.x);	// straightens the waving ribs
	float yc = halfHeight + round((yw - halfHeight) / W) * W;
	LgRib r;
	r.s = clamp((yw - yc) / (0.5f * W), -1.0f, 1.0f);
	// Across the rib: 0.7 times the distance from its middle, and toward its seams the steep sides fold the picture.
	float o = -0.35f * W * r.s - 0.051f * W * (r.s * rsqrt(1.0f - 0.96f * r.s * r.s) - r.s);
	float ty = A * k * cos(k * q.x);
	r.shift = o * float2(-ty, 1.0f) * rsqrt(1.0f + ty * ty) + float2(14.0f * sin(6.2831853f * yc / 140.0f + 0.7f), 0.0f);
	r.v = yw - (yc - 0.5f * W);
	return r;
}

// Molten iridescent glass: soft melted swells over the whole glass, value noise in three octaves along a slow flow.
// Window-local, so the swells move with the window. The raw height runs about 0.09 to 1.61. fine is a small ripple
// that only tilts the surface for the glints.
float LgMoltenHeight(float2 q, out float fine)
{
	float2 w = q + 70.0f * (float2(LgValueNoise(q, 260.0f, 501u), LgValueNoise(q, 260.0f, 502u)) - 0.5f);
	fine = LgValueNoise(w, 24.0f, 514u);
	return LgValueNoise(w, 210.0f, 511u) + 0.5f * LgValueNoise(w, 105.0f, 512u) + 0.22f * LgValueNoise(w, 52.0f, 513u);
}
struct LgMolten
{
	float2 shift;	// px: a swell magnifies what lies under it, its steepest slopes bend the backdrop 24 px
	float3 normal;	// the surface with its fine ripples, for the glints
	float film;		// 0 to 1, the thickness of the iridescent film
	float slope;	// 1 at about the steepest 0.5% of the slopes
};
LgMolten LgMoltenAt(float2 q)
{
	const float steep = 0.0095f;	// the slope of the raw height that bends the backdrop the full 24 px
	float f, fl, fr, fu, fd;
	float h = LgMoltenHeight(q, f);
	float2 g = 0.5f * float2(LgMoltenHeight(q + float2(1.0f, 0.0f), fr) - LgMoltenHeight(q - float2(1.0f, 0.0f), fl),
		LgMoltenHeight(q + float2(0.0f, 1.0f), fd) - LgMoltenHeight(q - float2(0.0f, 1.0f), fu));
	float2 gf = 0.5f * float2(fr - fl, fd - fu);
	LgMolten m;
	float2 s = g / steep;
	m.slope = length(s);
	m.shift = 24.0f * s / max(m.slope, 1.0f);
	m.normal = normalize(float3(-0.75f * (g + 0.076f * gf) / steep, 1.0f));
	m.film = (h - 0.09f) / 1.52f;
	return m;
}

// Only the file-view layout determines where the ordinary material yields to clear glass.
// Bezel width changes the optics of both materials, never the size of the empty space.
float LgPaneWeight(float2 p)
{
	float weight = 0.0f;
	[branch] if (fgLimit.y < 0.5f && fgLimit.w > 0.5f && all(fgClearPane.zw > fgClearPane.xy))
	{
		float4 rect = fgRect / LgK();
		float2 extent = rect.zw - rect.xy;
		float2 start = rect.xy + fgClearPane.xy * extent;
		float2 end = rect.xy + fgClearPane.zw * extent;
		float side = min(p.x - start.x, end.x - p.x);
		float rowFade = clamp(extent.y * 0.14f, 32.0f, 96.0f);
		float edgeFade = clamp(extent.y * 0.065f, 16.0f, 48.0f);
		weight = smoothstep(0.0f, rowFade, p.y - start.y)
			* smoothstep(0.0f, edgeFade, side)
			* smoothstep(0.0f, edgeFade, end.y - p.y);
	}
	return weight;
}

// How much rim light an edge catches for its lean toward the light, t = dot(normal, light): the lit face, or a weaker
// reflection on the far face. A rounded corner is the only place whose normal can face a diagonal light head-on, which
// made it a hot spot, so the facing is capped at what the best lit straight side gets (side). On the corners side-on
// to the light the normal turns from the lit face to the far face. A low focus (an exponent near 0.1) makes both terms
// jump there, so the corner showed a hard diagonal line. Near that turn the two now blend smoothly.
// A rainbow across t = 0..1, red to violet, fading out at both ends: the colours of the Aurora glow.
float3 LgSpectrum(float t)
{
	float hue = 0.78f * saturate(t);
	float3 rgb = saturate(float3(abs(hue * 6.0f - 3.0f) - 1.0f, 2.0f - abs(hue * 6.0f - 2.0f), 2.0f - abs(hue * 6.0f - 4.0f)));
	return rgb * pow(max(sin(3.14159265f * saturate(t)), 0.0f), 1.5f);
}

float LgRimFacing(float t, float side)
{
	const float turn = 0.25f;
	float litFace = pow(clamp(max(t, turn), 0.0f, side), fgRim.y);
	float farFace = 0.4f * pow(clamp(max(-t, turn), 0.0f, side), fgRim.y);
	return lerp(farFace, litFace, smoothstep(-turn, turn, t));
}

//----------------------------------------------------------------------------------
// Starfield (19) and Winter (20)
//
// Both draw a sky behind the glass, stars or snowflakes, on three layers at three depths. The far layer stays on the
// screen like the wallpaper, the middle one travels with the window by 30% of its move and the near one by 60%, so
// dragging a window slides them over each other. Seen through the bezel a layer bends as the backdrop does, a nearer
// one, closer to the glass, by less. Nothing changes while a window stands still, so the glass stays idle.
// Winter adds snow lying on the top edge, snow drifted into the bottom corners with glitter in it, and three ice
// crystals stuck on the glass. Starfield's far layer also holds a nebula, Andromeda and a black hole. Previewed in
// fluid-glass-tools\preview: starfield-plus, starfield-sky-2, winter, winter-frost and winter-snow-rime.
//----------------------------------------------------------------------------------

// Where a layer at depth k shows at p (logical screen pixels), with the bezel's shift pg there.
float2 LgSkyPoint(float2 p, float2 pg, float k)
{
	return p - k * fgRect.xy / LgK() + (1.0f - k) * pg;
}

// How the bezel maps the screen onto a layer near a pixel. A star is drawn by its offset on the layer, turned back into
// an offset on the screen. Where the bezel magnifies, that stretched a star into a dash 20 px long, so the stretch is
// clamped to maxMag either way. Where the bezel folds the view, the layer point stays nearly still over many pixels and
// a star smears whatever the clamp, as the backdrop does there, so it fades out with the stretch before the clamp.
struct LgSkyMap
{
	float2 e;	// the direction of the stronger stretch
	float2 s;	// screen pixels per layer pixel along e and across it, clamped
	float fade;
};
// dgx, dgy: how the bezel's shift changes per logical pixel along x and along y.
LgSkyMap LgSkyMapOf(float2 dgx, float2 dgy, float k, float maxMag)
{
	// The layer's change per logical pixel along x and along y, and the eigenvalues of J J^T, the squared stretches.
	float2 jx = float2(1.0f, 0.0f) + (1.0f - k) * dgx;
	float2 jy = float2(0.0f, 1.0f) + (1.0f - k) * dgy;
	float g11 = jx.x * jx.x + jy.x * jy.x, g12 = jx.x * jx.y + jy.x * jy.y, g22 = jx.y * jx.y + jy.y * jy.y;
	float root = sqrt((g11 - g22) * (g11 - g22) + 4.0f * g12 * g12);
	float2 l = max(0.5f * float2(g11 + g22 + root, g11 + g22 - root), 1e-9f);
	LgSkyMap m;
	sincos(0.5f * atan2(2.0f * g12, g11 - g22 + 1e-9f), m.e.y, m.e.x);
	m.s = rsqrt(clamp(l, 1.0f / (maxMag * maxMag), maxMag * maxMag));
	m.fade = 1.0f - smoothstep(1.6f, 4.0f, rsqrt(l.y));
	return m;
}
float2 LgSkyOffset(float2 d, LgSkyMap m)
{
	float2 across = float2(-m.e.y, m.e.x);
	return m.e * (dot(d, m.e) * m.s.x) + across * (dot(d, across) * m.s.y);
}
float LgFbm(float2 x, float cell, uint seed)
{
	return (LgValueNoise(x, cell, seed) + 0.5f * LgValueNoise(x, cell * 0.5f, seed + 1u)
		+ 0.25f * LgValueNoise(x, cell * 0.25f, seed + 2u)) / 1.75f;
}

// One star at most in each cell of a layer, its place, brightness and colour hashed from the cell. Most are faint, a
// few bright. The colour follows the spectral class: B blue, A blue-white, F white, G yellow, K orange, M red. Faint
// stars lean to red dwarfs, drawn a little smaller, bright ones to blue giants and a few orange and red giants. The light
// is capped below white, so a bright star keeps its colour. The bright ones of the near layer get a cross of light along
// the light angle and across it. Stars keep away from their cell's border, so the cell under the pixel is the only one
// to look at.
static const float3 c_lgStarColour[6] = { float3(0.50f, 0.65f, 1.00f), float3(0.75f, 0.84f, 1.00f), float3(1.00f, 0.97f, 0.90f),
	float3(1.00f, 0.86f, 0.58f), float3(1.00f, 0.68f, 0.38f), float3(1.00f, 0.45f, 0.28f) };
static const float c_lgFaintShare[5] = { 0.06f, 0.12f, 0.12f, 0.15f, 0.20f };	// B A F G K among faint stars, M the rest
static const float c_lgBrightShare[5] = { 0.30f, 0.25f, 0.12f, 0.10f, 0.15f };	// the same among bright ones
float3 LgStar(float2 q, LgSkyMap m, float cell, float density, uint seed, float rmax, bool spikes, float2 L)
{
	int2 c = int2(floor(q / cell));
	[branch] if (LgHash(c, seed) >= density)
	{
		return 0;
	}
	float margin = spikes ? 0.3f : 0.2f;
	float2 at = (float2(c) + margin + (1.0f - 2.0f * margin) * float2(LgHash(c, seed + 1u), LgHash(c, seed + 2u))) * cell;
	float b = LgHash(c, seed + 3u);
	b = b * b * b;
	float pick = LgHash(c, seed + 4u), share = 0.0f;
	float3 tint = c_lgStarColour[0];
	[unroll] for (int i = 0; i < 5; i++)
	{
		share += lerp(c_lgFaintShare[i], c_lgBrightShare[i], b);
		tint = pick > share ? c_lgStarColour[i + 1] : tint;
	}
	float r = (0.45f + rmax * b) * (pick > share && b < 0.3f ? 0.8f : 1.0f);	// red dwarfs are small
	float2 d = LgSkyOffset(q - at, m);
	float d2 = dot(d, d);
	float light = (0.25f + 0.85f * b) * (exp(-d2 / (r * r)) + 0.12f * exp(-sqrt(d2) / (2.5f * r)));
	[branch] if (spikes && b > 0.3f)
	{
		float a = dot(d, L), s = d.y * L.x - d.x * L.y;
		light += 0.55f * b * (exp(-abs(a) / (7.0f * r) - s * s / 0.3025f) + exp(-abs(s) / (7.0f * r) - a * a / 0.3025f));
	}
	return min(light, 0.95f) * m.fade * tint;
}

float LgFbm4(float2 x, float cell, uint seed)
{
	return (LgValueNoise(x, cell, seed) + 0.5f * LgValueNoise(x, cell * 0.5f, seed + 1u)
		+ 0.25f * LgValueNoise(x, cell * 0.25f, seed + 2u) + 0.125f * LgValueNoise(x, cell * 0.125f, seed + 3u)) / 1.875f;
}

// An emission nebula in the Milky Way at the far layer's point f, centred at at: hydrogen glowing pink-red in warped
// wisps, a teal core of oxygen, dark dust globules and six young blue stars that light the gas. L runs along the band.
// Returns its light and how much its dust hides of the stars behind.
float3 LgNebula(float2 f, float2 at, float2 L, out float dust)
{
	dust = 0.0f;
	float2 perp = float2(-L.y, L.x);
	float u = dot(f - at, L), v = dot(f - at, perp);
	[branch] if (abs(u) > 600.0f || abs(v) > 350.0f)
	{
		return 0;
	}
	float warp = 70.0f * (LgFbm(f, 140.0f, 301u) - 0.5f);
	float su = (u + warp) / 175.0f, sv = (v + 0.6f * warp) / 100.0f;
	float shape = exp(-(su * su + sv * sv));
	float wisps = smoothstep(0.42f, 0.78f, LgFbm4(f, 55.0f, 311u));
	float cu = (u - 20.0f) / 70.0f, cv = (v + 10.0f) / 45.0f;
	float core = exp(-(cu * cu + cv * cv)) * smoothstep(0.35f, 0.7f, LgFbm(f, 40.0f, 321u));
	float3 rgb = 0.32f * pow(shape, 0.8f) * (0.25f + 0.75f * wisps) * float3(1.0f, 0.32f, 0.42f)
		+ 0.20f * core * float3(0.35f, 0.85f, 0.80f);
	dust = shape * smoothstep(0.6f, 0.78f, LgFbm(f, 30.0f, 331u));
	rgb *= 1.0f - 0.8f * dust;
	static const float3 young[6] = { float3(-30.0f, -8.0f, 1.0f), float3(12.0f, 6.0f, 0.8f), float3(35.0f, -20.0f, 0.7f),
		float3(-8.0f, 22.0f, 0.6f), float3(52.0f, 14.0f, 0.5f), float3(-55.0f, 4.0f, 0.5f) };
	[unroll] for (int i = 0; i < 6; i++)
	{
		float2 d = f - (at + young[i].x * L + young[i].y * perp);
		float d2 = dot(d, d);
		rgb += young[i].z * (exp(-d2 / 1.6f) + 0.10f * exp(-sqrt(d2) / 4.0f)) * float3(0.70f, 0.80f, 1.0f);
	}
	return rgb;
}

// Andromeda (M31) where it sits in the real sky seen from inside the Milky Way. The band stands for the galactic plane
// at about 19 px per degree, so M31, 21.57 degrees off it, lies 410 px from the band's axis (mid is the screen's middle,
// L runs along the band). Drawn twice its real size: a warm bulge, a bluish disk about 120 x 38 px, the dust lane on its
// near side and its companions M32 and M110. It bends through the bezel like a star (m). Returns its light and how much
// its dust lane dims what lies behind.
float3 LgAndromeda(float2 f, float2 mid, float2 L, LgSkyMap m, out float absorb)
{
	absorb = 0.0f;
	float2 perp = float2(-L.y, L.x);
	float2 d = LgSkyOffset(f - (mid - 409.83f * perp), m);
	[branch] if (dot(d, d) > 160.0f * 160.0f)
	{
		return 0;
	}
	const float semi = 60.8f;	// the semi-major axis, px
	float2 major = 0.76604444f * perp + 0.64278761f * L;	// galactic position angle 40
	float2 nearSide = 0.64278761f * perp - 0.76604444f * L;	// 310
	float u = dot(d, major) / semi, v = dot(d, nearSide) / semi;
	float r = length(float2(u, v / 0.31f));
	float rb = length(float2(u, v / 0.6f)) * semi;
	float core = exp(-(rb / 2.6f) * (rb / 2.6f)) + 0.45f * exp(-rb / 8.0f);
	float disk = 1.5f * (0.45f * exp(-r / 0.45f) + 0.18f * exp(-r) * (1.0f - smoothstep(1.0f, 1.35f, r)));
	float3 rgb = core * float3(1.0f, 0.90f, 0.74f)
		+ disk * lerp(float3(1.0f, 0.84f, 0.70f), float3(0.66f, 0.78f, 1.0f), smoothstep(0.1f, 0.9f, r));
	float laneAt = (r - 0.55f) / 0.09f;
	float lane = exp(-laneAt * laneAt) * smoothstep(0.0f, 0.5f, v / 0.31f) * (1.0f - smoothstep(0.75f, 1.0f, abs(u)));
	rgb *= 1.0f - 0.55f * lane * float3(0.8f, 0.9f, 1.0f);
	float d32 = length(d - 38.0f * (-0.023f * L - 0.403f * perp)) / 2.2f;
	float d110 = length(d - 38.0f * (-0.426f * L + 0.434f * perp)) / 5.2f;
	rgb += (0.35f * exp(-d32 * d32) + 0.07f * exp(-d110 * d110)) * float3(1.0f, 0.93f, 0.85f);
	absorb = 0.135f * lane;
	return 0.30f * rgb;
}

// A black hole at at, out on the right of the screen in dark sky, found by moving a window there. Its light is traced
// through the Schwarzschild metric (G = c = M = 1, 8 logical px per M). A ray stays in one plane, so its path is u(phi)
// with u = 1/r: u'' = 3u^2 - u, started at the viewer with u = 0 and u' = 1/b, b being the impact parameter. A thin
// accretion disk from r = 6 (the innermost stable orbit) to 20 lies almost edge-on, the viewer 7 degrees above its plane,
// turned 60 degrees on the screen. A ray meets that plane at phi0, phi0 + pi and phi0 + 2 pi, and the first crossing
// between the radii is what the pixel shows: the near side across the shadow, the far side bent over and under it, thin
// rings closer in. Rays that fall below r = 2, or still circle after 3 pi, are black. The others show the far sky where
// they were bent from, as if it lay 16 M behind the hole, so the stars around it swing into arcs. Past b = 24 the bend
// follows its series in 1/b and fades out between 240 and 480 px. No Doppler brightening, as in the film's look.
// Returns where to look up the far sky, how much of it shows (0 in the shadow and on the disk) and the disk's light.
float2 LgBlackHole(float2 f, float2 at, out float open, out float3 disk)
{
	const float scale = 8.0f, rin = 6.0f, rout = 20.0f, behind = 16.0f, pi = 3.14159265f;
	const float sinEps = 0.12186934f, cosEps = 0.99254615f;
	open = 1.0f;
	disk = 0;
	float b = length(f - at) / scale;
	[branch] if (b >= 60.0f)
	{
		return f;
	}
	float bend;
	[branch] if (b >= 24.0f)
	{
		float ib = 1.0f / b;
		bend = (4.0f + (11.780972f + 42.666667f * ib) * ib) * ib * (1.0f - smoothstep(30.0f, 60.0f, b));
	}
	else
	{
		// The ray's direction on the screen in the disk's frame: along the disk and across it, up on the screen.
		float2 d = (f - at) / scale;
		float ca = (d.x * 0.5f + d.y * 0.8660254f) / max(b, 1e-6f), sa = (d.x * 0.8660254f - d.y * 0.5f) / max(b, 1e-6f);
		const float h = 0.025f;
		float u = 0.0f, w = 1.0f / max(b, 1e-3f), phi = 0.0f;
		float target = atan2(-sinEps, sa * cosEps) + pi;	// the first crossing of the disk's plane, in (0, pi)
		int order = 0;
		bool hit = false, fell = true;
		float hitR = 0.0f, hitPhi = 0.0f;
		bend = 0.0f;
		[loop] for (int i = 0; i < 380; i++)
		{
			float k1w = 3.0f * u * u - u;
			float u2 = u + 0.5f * h * w, w2 = w + 0.5f * h * k1w;
			float k2w = 3.0f * u2 * u2 - u2;
			float u3 = u + 0.5f * h * w2, w3 = w + 0.5f * h * k2w;
			float k3w = 3.0f * u3 * u3 - u3;
			float u4 = u + h * w3, w4 = w + h * k3w;
			float k4w = 3.0f * u4 * u4 - u4;
			float un = u + h / 6.0f * (w + 2.0f * w2 + 2.0f * w3 + w4);
			float wn = w + h / 6.0f * (k1w + 2.0f * k2w + 2.0f * k3w + k4w);
			if (un > 0.5f)
			{
				break;
			}
			if (un < 0.0f)
			{
				bend = phi + h * u / (u - un) - pi;
				fell = false;
				break;
			}
			if (order < 3 && target <= phi + h)
			{
				float r = 1.0f / max(lerp(u, un, (target - phi) / h), 1e-9f);
				if (r >= rin && r <= rout)
				{
					hit = true;
					hitR = r;
					hitPhi = target;
					break;
				}
				target += pi;
				order++;
			}
			u = un;
			w = wn;
			phi += h;
		}
		[branch] if (hit)
		{
			// Where on the disk: its azimuth, for streaks that run around it, long along it and fine across.
			float s, c;
			sincos(hitPhi, s, c);
			float az = atan2(hitR * s * sa * sinEps - hitR * c * cosEps, hitR * s * ca);
			az = az < 0.0f ? az + 2.0f * pi : az;
			float rr = clamp(hitR, rin, rout);
			float radial = (rin / rr) * (rin / rr) * sqrt(saturate(1.0f - 0.85f * sqrt(rin / rr)));
			float outer = saturate((rr - (rout - 4.0f)) / 4.0f);
			float streak = 0.55f + 0.45f * LgFbm(float2(az * 9.0f * pow(rr / rout, 0.3f), rr * 2.2f) * 40.0f, 40.0f, 401u);
			float heat = saturate((rr - rin) / (rout - rin));
			float3 tint = heat < 0.35f ? lerp(float3(1.0f, 1.0f, 0.95f), float3(0.97f, 0.80f, 0.58f), heat / 0.35f)
				: lerp(float3(0.97f, 0.80f, 0.58f), float3(0.90f, 0.50f, 0.22f), (heat - 0.35f) / 0.65f);
			float emit = 1.25f * radial * (1.0f - outer * outer) * streak * (order > 0 ? 0.85f : 1.0f);
			disk = (1.0f - exp(-7.0f * emit)) * tint;	// soft saturation: the hot inner edge goes warm white
			open = 0.0f;
			return f;
		}
		[branch] if (fell)
		{
			open = 0.0f;
			return f;
		}
	}
	float land = b - behind * tan(clamp(bend, -1.4f, 1.4f));
	return at + (f - at) * (land / max(b, 1e-6f));
}

// Starfield: three layers of stars and, in the far layer, the Milky Way, a band through the middle of the screen along
// the light angle, its edge warped and clumpy, with a dark dust lane near its middle and many tiny stars in it. Also in
// the far layer: an emission nebula in the band, Andromeda off it and, out on the right, a black hole that bends the far
// sky around it. Returns the light to add over the glass and how much the dust lane darkens the glass. dark is 1 on a
// dark glass and gates the stars and the band. soft is a gentler gate for the nebula, Andromeda and the disk, which
// still show on mid-tone glass. Previewed in fluid-glass-tools\preview: starfield-sky-2.
float3 LgStarfield(float2 p, float2 pg, float2 dgx, float2 dgy, float2 L, float dark, float soft, out float dust)
{
	LgSkyMap distant = LgSkyMapOf(dgx, dgy, 0.0f, 2.0f);
	float2 screen = 1.0f / (fgFull.xy * LgK());	// the back buffer in logical pixels
	float2 mid = 0.5f * screen, perp = float2(-L.y, L.x);
	float open;
	float3 light;
	float2 f = LgBlackHole(LgSkyPoint(p, pg, 0.0f), float2(0.865f, 0.305f) * screen, open, light);
	float3 glow = 0, far = 0;
	dust = 0.0f;
	[branch] if (open > 0.0f)
	{
		float nebulaDust, absorb;
		light += LgNebula(f, mid + 330.0f * L + 40.0f * perp, L, nebulaDust) + LgAndromeda(f, mid, L, distant, absorb);
		float u = dot(f - mid, perp) + 140.0f * (LgFbm(f, 520.0f, 71u) - 0.5f);
		float band = exp(-(u / 230.0f) * (u / 230.0f));
		float clump = 0.0f, lane = 0.0f;
		[branch] if (abs(u) < 700.0f)
		{
			clump = smoothstep(0.3f, 0.75f, LgFbm(f, 150.0f, 81u));
			float laneAt = (u - 25.0f - 90.0f * (LgFbm(f, 300.0f, 91u) - 0.5f)) / 30.0f;
			lane = exp(-laneAt * laneAt) * smoothstep(0.35f, 0.6f, LgFbm(f, 400.0f, 95u));
			float w = saturate(abs(u) / 230.0f);
			float3 milk = w < 0.5f ? lerp(float3(1.0f, 0.92f, 0.80f), float3(0.92f, 0.92f, 0.95f), w * 2.0f)
				: lerp(float3(0.92f, 0.92f, 0.95f), float3(0.70f, 0.80f, 1.0f), w * 2.0f - 1.0f);
			glow = 0.13f * band * (0.3f + 0.7f * clump) * (1.0f - 0.85f * lane) * milk * (1.0f - absorb);
			dust = 0.25f * lane;
		}
		float3 tiny = 0.7f * LgStar(f, distant, 7.0f, 0.04f + 0.5f * band * (0.4f + 0.6f * clump), 31u, 0.5f, false, L);
		far = (0.8f * LgStar(f, distant, 20.0f, 0.45f, 21u, 0.9f, false, L) * (1.0f - 0.6f * lane) + tiny * (1.0f - 0.9f * lane))
			* ((1.0f - 0.7f * nebulaDust) * (1.0f - absorb));
	}
	// The two nearer layers lie in front of the far sky, its dust and the black hole.
	float3 nearer = LgStar(LgSkyPoint(p, pg, 0.3f), LgSkyMapOf(dgx, dgy, 0.3f, 2.0f), 46.0f, 0.5f, 22u, 1.4f, false, L)
		+ 1.25f * LgStar(LgSkyPoint(p, pg, 0.6f), LgSkyMapOf(dgx, dgy, 0.6f, 2.0f), 120.0f, 0.6f, 23u, 2.4f, true, L);
	return glow * dark + light * soft + (far + nearer) * (dark * sqrt(dark));	// dark to the power 1.5
}

// A snowflake held still in the air, one at most in each cell of a layer. Far and middle ones are small, a little drawn
// out by their fall. The near ones are drawn by LgNearFlake.
float LgFlake(float2 q, LgSkyMap m, float cell, float density, uint seed, float size)
{
	int2 c = int2(floor(q / cell));
	[branch] if (LgHash(c, seed) >= density)
	{
		return 0.0f;
	}
	float2 at = (float2(c) + 0.25f + 0.5f * float2(LgHash(c, seed + 1u), LgHash(c, seed + 2u))) * cell;
	float b = LgHash(c, seed + 3u);
	float r = size * (0.6f + 0.8f * b);
	float2 d = LgSkyOffset(q - at, m);
	float light = exp(-(d.x * d.x + d.y * d.y / 1.5625f) / (r * r));
	return light * (0.6f + 0.4f * b) * m.fade;
}
// The near flakes, out of focus as in a photo of falling snow: a soft blob, flat in its middle and fading out from 0.15
// to 1.35 of its radius, without a rim. Each has a tone of its own, some white and more opaque, some grey and more
// see-through. Returns how opaque the flake is at q, its colour in tint.
float LgNearFlake(float2 q, LgSkyMap m, out float3 tint)
{
	const float cell = 120.0f, size = 6.5f;
	const uint seed = 503u;
	tint = 0;
	int2 c = int2(floor(q / cell));
	[branch] if (LgHash(c, seed) >= 0.30f)
	{
		return 0.0f;
	}
	float2 at = (float2(c) + 0.25f + 0.5f * float2(LgHash(c, seed + 1u), LgHash(c, seed + 2u))) * cell;
	float b = LgHash(c, seed + 3u);
	float r = size * (0.6f + 0.8f * b);
	float d = length(LgSkyOffset(q - at, m));
	float tone = LgHash(c, seed + 5u);
	tint = lerp(float3(0.62f, 0.66f, 0.74f), float3(0.95f, 0.96f, 1.0f), smoothstep(0.25f, 0.75f, tone));
	return (1.0f - smoothstep(0.15f * r, 1.35f * r, d)) * (0.30f + 0.35f * tone) * (0.6f + 0.4f * b) * m.fade;
}
// Winter's far and middle snowfall: how far a pixel turns snow white. Flakes are drawn out by their fall already, so the
// bezel may stretch them less than stars, or they turn into lines.
float LgSnowfall(float2 p, float2 pg, float2 dgx, float2 dgy)
{
	return 0.9f * LgFlake(LgSkyPoint(p, pg, 0.0f), LgSkyMapOf(dgx, dgy, 0.0f, 1.4f), 14.0f, 0.30f, 501u, 0.8f)
		+ LgFlake(LgSkyPoint(p, pg, 0.3f), LgSkyMapOf(dgx, dgy, 0.3f, 1.4f), 36.0f, 0.35f, 502u, 1.5f);
}

// Fine grains of ice: the nearest of the hashed points around, each grain a little brighter or darker, faint seams.
float LgIceGrain(float2 q, float cell, uint seed)
{
	int2 c0 = int2(floor(q / cell));
	float f1 = 1e9f, f2 = 1e9f, id = 0.0f;
	[unroll] for (int y = -1; y <= 1; ++y)
	{
		[unroll] for (int x = -1; x <= 1; ++x)
		{
			int2 c = c0 + int2(x, y);
			float dist = length(q - (float2(c) + float2(LgHash(c, seed), LgHash(c, seed + 1u))) * cell);
			bool closer = dist < f1;
			f2 = closer ? f1 : min(f2, dist);
			id = closer ? LgHash(c, seed + 2u) : id;
			f1 = closer ? dist : f1;
		}
	}
	return 0.78f + 0.14f * id + 0.06f * (1.0f - smoothstep(0.0f, 0.6f, f2 - f1));
}
// Winter's snow on the bottom edge, in the shape the rime had: thick in the bottom corners and along the very bottom,
// thinning out steadily up and inward (in a corner from 90% to 10% between 20 and 80 px), a thin trace up the sides,
// its reach ragged. As white as the snow on the top edge, with the same unevenness and a hint of icy grain. q: the
// point in the glass, size: the glass. Returns its colour, how much it covers (a) and how thick it is (deep), which
// sets how much glitter it holds.
float3 LgSnowBed(float2 q, float2 size, out float a, out float deep)
{
	a = 0.0f;
	deep = 0.0f;
	float side = min(q.x, size.x - q.x), below = size.y - q.y;
	float cold = max(max(exp(-below / 28.0f), 0.8f * exp(-side / 20.0f) * (0.3f + 0.7f * smoothstep(size.y * 0.25f, size.y, q.y))),
		exp(-length(float2(side, below)) / 75.0f));
	// The noise moves the reach by 0.15 at most, and the snow starts at 0.20.
	[branch] if (cold < 0.05f)
	{
		return 0;
	}
	float front = cold + 0.22f * (LgFbm(q, 36.0f, 601u) - 0.5f) + 0.08f * (LgValueNoise(q, 9.0f, 602u) - 0.5f);
	a = smoothstep(0.2f, 0.88f, front);
	[branch] if (a <= 0.0f)
	{
		return 0;
	}
	deep = smoothstep(0.5f, 0.85f, front);
	float grain = 1.0f - 0.2f * (1.0f - lerp(LgIceGrain(q, 2.6f, 611u), LgIceGrain(q, 4.2f, 621u), deep));
	return float3(0.95f, 0.96f, 1.0f) * ((0.9f + 0.1f * LgValueNoise(q, 4.0f, 708u)) * grain);
}
// Glitter in the snow: one grain at most in each 3 px cell catches the light, more where the snow is thick. Most are
// faint, the brightest get a tiny cross of light along the light angle L and across it, and about a third flash a hint
// of rainbow fire (blue, violet, gold or pink).
float3 LgSnowGlitter(float2 q, float a, float deep, float2 L)
{
	int2 c = int2(floor(q / 3.0f));
	[branch] if (a <= 0.0f || LgHash(c, 713u) >= 0.06f + 0.12f * deep)
	{
		return 0;
	}
	float2 d = q - (float2(c) + 0.2f + 0.6f * float2(LgHash(c, 711u), LgHash(c, 712u))) * 3.0f;
	float g = LgHash(c, 714u);
	g *= g;
	float along = dot(d, L), across = d.y * L.x - d.x * L.y;
	float cross = g > 0.45f ? exp(-abs(along) / 1.8f - across * across / 0.2025f) + exp(-abs(across) / 1.8f - along * along / 0.2025f) : 0.0f;
	float glint = (0.6f + 1.2f * g) * (exp(-dot(d, d) / 0.5f) + 0.6f * cross) * a;
	float3 tint = float3(0.92f, 0.96f, 1.0f);
	[branch] if (LgHash(c, 715u) < 0.35f)
	{
		float k = floor(LgHash(c, 716u) * 4.0f);
		tint = k < 1.0f ? float3(0.35f, 0.80f, 1.0f) : k < 2.0f ? float3(0.70f, 0.50f, 1.0f) : k < 3.0f ? float3(1.0f, 0.80f, 0.35f)
			: float3(1.0f, 0.55f, 0.80f);
	}
	return glint * tint;
}
// A six-armed ice crystal stuck on the glass, R px from its middle to an arm's tip, turned by turn radians: side
// branches at 60 degrees toward the tips and a small hexagonal plate in the middle.
float LgCrystal(float2 q, float2 center, float R, float turn)
{
	float2 d = q - center;
	float r = length(d);
	[branch] if (r > R + 3.0f)
	{
		return 0.0f;
	}
	const float sixth = 1.04719755f;
	float th = atan2(d.y, d.x) - turn;
	float a = th - floor(th / sixth) * sixth;
	a = min(a, sixth - a);	// the angle to the nearest arm
	float u = r * cos(a), v = r * sin(a);
	float lw = 0.7f + 0.02f * R;
	float f = u < R ? exp(-(v / lw) * (v / lw)) : 0.0f;
	const float4 from = float4(0.32f, 0.52f, 0.72f, 0.88f);
	const float4 reach = float4(0.30f, 0.26f, 0.18f, 0.09f);
	[unroll] for (int i = 0; i < 4; ++i)
	{
		float along = 0.5f * (u - from[i] * R) + 0.866f * v;
		float across = (-0.866f * (u - from[i] * R) + 0.5f * v) / lw;
		f = max(f, along > 0.0f && along < reach[i] * R ? exp(-across * across) : 0.0f);
	}
	float plate = (r * cos(0.5f * sixth - a) - 0.16f * R) / lw;
	f = max(f, max(plate < 0.0f ? 0.35f : 0.0f, exp(-plate * plate)));
	return saturate(f);
}
// The arm tip of that crystal that points most toward the light catches it as a star: a bright point with four rays,
// two along the light and two across it, a third of the arm long.
float LgCrystalStar(float2 q, float2 center, float R, float turn, float2 L)
{
	float2 d0 = q - center;
	[branch] if (dot(d0, d0) > 6.25f * R * R + 16.0f)
	{
		return 0.0f;
	}
	const float sixth = 1.04719755f;
	float k = round((atan2(L.y, L.x) - turn) / sixth);
	float2 arm = float2(cos(turn + k * sixth), sin(turn + k * sixth));
	float2 d = q - (center + R * arm);
	float along = dot(d, L), across = d.y * L.x - d.x * L.y;
	float ray = 0.33f * R;
	float core = exp(-dot(d, d) / (0.02f * R * R + 0.5f));
	float rays = exp(-abs(along) / ray - across * across / 0.3f) + exp(-abs(across) / ray - along * along / 0.3f);
	return saturate(dot(arm, L)) * (core + 0.8f * rays);
}
// Winter's snow on the top edge: how deep it lies at x, 9.5 px on average with drifts up to 14 px, thinning to nothing
// over the rounded corners it slid off.
float LgSnowDepth(float x, float width, float radius)
{
	float t = 9.5f + 4.5f * (2.0f * LgValueNoise(float2(x, 0.0f), 70.0f, 301u) - 1.0f)
		+ 2.4f * (2.0f * LgValueNoise(float2(x, 0.0f), 26.0f, 302u) - 1.0f)
		+ 1.1f * (2.0f * LgValueNoise(float2(x, 0.0f), 9.0f, 303u) - 1.0f);
	return max(t, 3.0f) * smoothstep(radius * 0.2f, radius * 2.8f, min(x, width - x));
}
// The snow at q in the glass: its colour, how much it covers, and how much it shades the glass just below it. It hangs a
// little over the front like a cornice, white on top and blue underneath, crumbly at its lower edge, a lump's flank
// toward the light a little brighter, and a few of its crystals sparkle. A short glass, the taskbar, gets less of it.
float3 LgSnowCap(float2 q, float2 size, float radius, float2 L, out float cover, out float shade)
{
	cover = 0.0f;
	shade = 0.0f;
	[branch] if (q.y > radius + 32.0f)
	{
		return 0;
	}
	float scale = saturate(size.y / 150.0f);
	float corner = max(radius, 4.0f);
	float t = LgSnowDepth(q.x, size.x, corner) * scale;
	float k = q.x < radius ? radius - q.x : q.x > size.x - radius ? q.x - (size.x - radius) : 0.0f;
	float depth = q.y - (radius - sqrt(max(radius * radius - k * k, 0.0f)));	// below the top outline
	float edge = t + 0.8f * (LgValueNoise(q, 3.0f, 304u) - 0.5f);
	float there = smoothstep(0.2f, 1.0f, t);
	cover = saturate(edge - depth + 0.5f) * there;
	shade = cover < 0.99f ? 0.25f * exp(-max(depth - edge, 0.0f) / 3.5f) * there : 0.0f;
	float s = saturate(depth / max(t, 0.5f));
	float slope = 0.5f * scale * (LgSnowDepth(q.x + 1.0f, size.x, corner) - LgSnowDepth(q.x - 1.0f, size.x, corner));
	float3 snow = lerp(float3(0.95f, 0.96f, 1.0f), float3(0.58f, 0.66f, 0.82f), pow(smoothstep(0.5f, 1.0f, s), 1.2f))
		* (0.9f + 0.1f * LgValueNoise(q, 4.0f, 305u)) * (1.0f + 0.10f * clamp(-slope * L.x, -1.0f, 1.0f));
	int2 c = int2(floor(q / 3.0f));
	float2 sd = q - ((float2(c) + 0.5f) * 3.0f + (float2(LgHash(c, 311u), LgHash(c, 312u)) - 0.5f) * 1.5f);
	float spark = LgHash(c, 313u) < 0.06f ? exp(-dot(sd, sd) / 0.35f) * (1.0f - smoothstep(0.4f, 0.8f, s)) * (0.6f + 0.6f * LgHash(c, 314u)) : 0.0f;
	return snow + spark * float3(0.9f, 0.95f, 1.0f);
}

void LgCompose(PS_INPUT input, out float4 background, out float3 rimLight, out LgPaneSample pane)
{
	background = 0;
	rimLight = 0;
	pane = (LgPaneSample)0;
	if (fgTex.w < 0.5f)
	{
		background = LgBlurAt(input, 0);
		return;
	}

	// From here on everything is in logical pixels (LgK). The samples turn the shifts back into physical uv.
	float2 p = input.pos.xy / LgK();
	float4 rect = fgRect / LgK();
	float limit = fgLimit.x / LgK();
	float2 texPx = fgTex.xy * LgK();	// uv of one logical pixel in the blurred backdrop
	float2 fullPx = fgFull.xy * LgK();	// and in the full-resolution copy
	// The bezel ends on the flat top at the latest where the glass is deepest. A wider bezel than
	// half of a short glass (a 48 px pill) left a slope at the middle, whose normal flips there,
	// so the refraction tore along a line at half height.
	float pillPad = (fgLimit.y > 0.5f && fgClearPane.x > 0.5f) ? fgClearPane.w : 0.0f;
	float2 halfSize = (rect.zw - float2(rect.x, rect.y + pillPad)) * 0.5f;
	float shortHalf = max(min(halfSize.x, halfSize.y), 1.0f);
	float bezel = clamp(fgOptics.y, 1.0f, shortHalf);
	float d = -max(LgDepth(p), 0.0f);
	float u = saturate(-d / bezel);
	// The curve runs across the bezel. Bevel, Concave and Fresnel run it across the whole glass, up to the middle
	// line. The shadow lift and the glint keep following the bezel either way.
	int profile = LgProfile();
	float span = LgWhole(profile) ? shortHalf : bezel;
	float v = saturate(-d / span);
	// How high the curve rises over its span. Bevel keeps the steepness that Bezel and Thickness set, one thickness of
	// rise per bezel width, and carries that slope on to the middle line. Spread over the whole glass, the thickness
	// alone made the slope several times flatter on a large window and the bevel hardly bent anything.
	// Concave and Fresnel follow the same rule with 300 px in place of the bezel: from a glass 600 px high on they
	// keep the slope they have there. Smaller glass, the taskbar too, keeps one thickness of rise.
	float rise = fgOptics.z * (profile == 3 ? span / bezel : max(span / LgWholeSpan, 1.0f));
	float2 center = (float2(rect.x, rect.y + pillPad) + rect.zw) * 0.5f;
	// Past the curve the glass is flat: the normal points straight up, nothing refracts and the rim catches no light.
	// Those are the values the optics below produce there, so skipping them leaves every output bit unchanged.
	float2 n = 0, N = float2(0.0f, 1.0f), pg = 0, pr = 0, pb = 0;
	float rimWeight = 1.0f;
	float ring = 0.0f;	// Fresnel: where the pixel lies across its ring, 0 at the outer step to 1 at the inner one
	[branch] if (v < 1.0f)
	{
		// Edge normal, pointing out of the glass.
		float2 e = float2(1.0f, 0.0f);
		n = normalize(float2(LgDepth(p - e.xy) - LgDepth(p + e.xy), LgDepth(p - e.yx) - LgDepth(p + e.yx)) + 1e-6f);

		float slope = rise / span * (LgHeight(min(v + 0.002f, 1.0f)) - LgHeight(max(v - 0.002f, 0.0f))) / 0.004f;
		// Cross-section through the edge: x points inward, y points up. The surface normal leans outward.
		N = normalize(float2(-slope, 1.0f));
		float depth = rise * LgHeight(v) + fgLook.w;
		[flatten] if (profile == 8)
		{
			// Fresnel: the lens folded into rings 40 px wide. Each ring keeps the lens slope and drops back at its inner
			// step. The light still crosses the whole thickness under the rings, so the lens bend shows through them.
			ring = frac(-d / 40.0f);
			depth = fgOptics.z + slope * 40.0f * ring + fgLook.w;
		}
		LgShift(n, N, depth, pg, pr, pb);
		[branch] if (profile == 8)
		{
			// Every ring is also a small lens across its width. It shows its own band of the backdrop magnified, pulled
			// toward the ring's middle and faster near the steps. Red and blue move 6% apart, a faint rainbow at the steps.
			float s = 2.0f * ring - 1.0f;
			float o = -5.0f * s - 1.4f * (s / sqrt(1.0f - 0.96f * s * s) - s);
			pg = clamp(pg - n * o, -limit, limit);
			pr = clamp(pr - n * (o * 0.94f), -limit, limit);
			pb = clamp(pb - n * (o * 1.06f), -limit, limit);
		}
	}
	// The optimized compile (fxc /O1) drops the v < 1 test above and keeps the edge normal of every pixel. On the flat top
	// n then pointed to the nearest side, and the realistic reflection lit the top half of the glass and dimmed the bottom
	// half, a seam across the middle. curve is 1 on the bezel and 0 on the flat top by plain arithmetic, which the
	// optimizer cannot fold into that test, so n is 0 past the curve again, as the code above means it.
	float curve = saturate((1.0f - v) * 4096.0f);
	n *= curve;
	// Reeded and Waves take their ribs' normal over the last fifth of the bezel (ribTop, set below), not in one pixel at
	// its inner edge, where the light the surface catches would step.
	float ribTop = 0.0f;
	// Realistic glass: drawn or float glass is never quite flat. Slow swells about 240 px apart, tied to the window, tilt
	// its surface a little, so straight lines behind it waver as the window moves. 180 turns the slope of the noise into
	// a shift of at most about 1.5 px on a window and 1.9 px over a whole screen, as previewed (real-glass.png).
	// GetFluidGlassReach makes room for it. The shapes below clamp again to their own reach.
	bool realistic = fgDpi.y > 0.5f;
	[branch] if (realistic)
	{
		float2 q = p - rect.xy;
		float2 swell = 180.0f * (LgValueNoiseSlope(q, 240.0f, 601u).yz + 0.5f * LgValueNoiseSlope(q, 110.0f, 602u).yz);
		pg = clamp(pg + swell, -limit, limit);
		pr = clamp(pr + swell, -limit, limit);
		pb = clamp(pb + swell, -limit, limit);
	}
	// Lens and Cylinder: a magnifier over the whole glass, inside the plain bezel. The middle shows the backdrop behind
	// it 2 times larger (Cylinder 1.7 times, across its short side only), and toward the outline the picture squeezes
	// back so it meets the bezel. A sample comes from r / M + (1 - 1 / M) r^4 of the way out, where r runs from 0 in
	// the middle to 1 at the outline: through a superellipse (n = 8) that fills the glass for the Lens, straight across
	// the rod for the Cylinder. Red magnifies a little less and blue a little more, by a quarter of the dispersion.
	// The largest shift is 0.4725 (1 - 1 / M) of the half size (of its diagonal for the Lens, to stay on the safe side).
	// A sample may move at most limit pixels, so a large window magnifies less, with no extra GPU work: at a reach of
	// 158 px the Lens shows about 1.8 times at 1200 x 800 and 1.4 times maximized on a 1920 x 1080 screen.
	[branch] if (profile == 4 || profile == 7)
	{
		float2 q = p - center;
		float r, extent;
		if (profile == 7)
		{
			// The rod lies along the long side.
			q = halfSize.y <= halfSize.x ? float2(0.0f, q.y) : float2(q.x, 0.0f);
			r = saturate(length(q) / shortHalf);
			extent = shortHalf;
		}
		else
		{
			float2 a = pow(abs(q) / max(halfSize, 1.0f), 8.0f);
			r = saturate(pow(a.x + a.y, 0.125f));
			extent = length(halfSize);
		}
		float ior = fgOptics.x;
		float3 grow = 1.0f + ((profile == 7 ? 1.7f : 2.0f) - 1.0f)
			* max(float3(ior - 0.25f * fgLook.x, ior, ior + 0.25f * fgLook.x) - 1.0f, 0.0f) / max(ior - 1.0f, 1e-3f);
		float3 k = 1.0f - 1.0f / grow;
		k *= min(1.0f, limit / (0.4725f * extent * max(k.z, 1e-3f)));
		float squeeze = 1.0f - r * r * r;
		pr = clamp(pr - q * (k.x * squeeze), -limit, limit);
		pg = clamp(pg - q * (k.y * squeeze), -limit, limit);
		pb = clamp(pb - q * (k.z * squeeze), -limit, limit);
	}
	// Reeded and Waves add a pattern over the whole glass, bezel included, on top of the edge.
	[branch] if (profile == 5 || profile == 10)
	{
		float2 m;
		float slope, depth;
		if (profile == 5)
		{
			// Reeded glass: vertical ribs 24 px wide, centred on the glass. Each rib is a shallow arc that bends the
			// backdrop toward its own middle, so it shows a narrow, squeezed strip. Width and depth are fixed, so the
			// ribs keep their look whatever the bezel and the thickness are.
			const float width = 24.0f;
			float s = frac((p.x - center.x) / width + 0.5f) * 2.0f - 1.0f;
			m = float2(sign(s), 0.0f);
			slope = 0.4f * abs(s);
			depth = 2.0f * width;
		}
		else
		{
			// Waves: soft round ripples 64 px apart, spreading from the middle of the glass like a drop on still water.
			float2 q = p - center;
			float r = length(q);
			m = q / max(r, 1e-3f);
			slope = 0.3f * sin(r * (6.2831853f / 64.0f));
			depth = min(fgOptics.z + fgLook.w, 96.0f);
		}
		float2 M = normalize(float2(-slope, 1.0f));
		float2 qg, qr, qb;
		LgShift(m, M, depth, qg, qr, qb);
		pg = clamp(pg + qg, -limit, limit);
		pr = clamp(pr + qr, -limit, limit);
		pb = clamp(pb + qb, -limit, limit);
		// On the flat top the ribs and the ripples catch the light at half the rim strength. The bezel hands over to them
		// across its last fifth, so the rim light and the reflection run on without a step. A blend, not a v >= 1 test:
		// the optimized compile lost that test as well and left the flat top without the ribs' light.
		ribTop = smoothstep(0.8f, 1.0f, v);
		n = lerp(n, m, ribTop);
		N = lerp(N, M, ribTop);
		rimWeight = lerp(rimWeight, 0.5f, ribTop);
	}
	// Kaleidoscope: hexagonal cells 68 px apart, one centred on the middle of the glass. Each cell repeats the backdrop
	// under a 30 degree wedge of itself twelve times around its centre, mirrored like the view down a kaleidoscope.
	// The cells stay small because a sample may move at most fgLimit.x pixels, which GetFluidGlassReach raises to 80.
	[branch] if (profile == 13)
	{
		const float2 cell = float2(1.0f, 1.7320508f) * 68.0f;
		float2 k = p - center + cell * 0.5f;
		float2 a = k - cell * floor(k / cell) - cell * 0.5f;
		float2 b = k - cell * 0.5f;
		b = b - cell * floor(b / cell) - cell * 0.5f;
		float2 o = dot(a, a) < dot(b, b) ? a : b;
		const float wedge = 1.0471976f;
		float angle = atan2(o.y, o.x);
		float folded = abs(angle - wedge * floor(angle / wedge) - wedge * 0.5f);
		float2 shift = float2(cos(folded), sin(folded)) * length(o) - o;
		pg = clamp(pg + shift, -limit, limit);
		pr = clamp(pr + shift, -limit, limit);
		pb = clamp(pb + shift, -limit, limit);
	}
	// Large kaleidoscope: one kaleidoscope as big as the glass, centred on its middle. A wedge of the glass along its long
	// side, 30 degrees wide, is mirrored around the centre into 12 slices. The wedge is shrunk until
	// it fits inside the glass, so every sample stays on the window's own backdrop. A sample moves up to about twice the
	// half diagonal of the glass, so this shift is not clamped to fgLimit.x. Instead, while this profile is
	// selected, pass 1, the full-resolution copy and the redraw band cover the whole glass (D3DGlassRealizer.cpp).
	[branch] if (profile == 14)
	{
		float slice = 0.5235988f;	// 30 degrees
		bool alongX = halfSize.y <= halfSize.x;
		float2 axis = alongX ? float2(1.0f, 0.0f) : float2(0.0f, 1.0f);
		float2 side = float2(-axis.y, axis.x);
		// The wedge reaches the short side at its outer corners, the long side at its tip.
		float edge = min(max(halfSize.x, halfSize.y) - 2.0f, (shortHalf - 2.0f) / sin(slice * 0.5f));
		float zoom = min(1.0f, edge / max(length(halfSize), 1.0f));
		float2 o = p - center;
		float angle = atan2(dot(o, side), dot(o, axis)) + slice * 0.5f;
		float folded = slice * 0.5f - abs(angle - 2.0f * slice * floor(angle / (2.0f * slice)) - slice);
		float r = length(o) * zoom;
		float2 shift = center + axis * (cos(folded) * r) + side * (sin(folded) * r) - p;
		pg = clamp(pg, -limit, limit) + shift;
		pr = clamp(pr, -limit, limit) + shift;
		pb = clamp(pb, -limit, limit) + shift;
	}
	// Fluted: the backdrop runs backwards inside each strip, squeezed into its width (see LgFlutedPhase). The shift
	// reaches 2.6 strips, and LgFlutedAt blurs up to LgFlutedBlur further, which GetFluidGlassReach makes room for.
	// The wide blur would hide any dispersion, so the three channels read alike.
	[branch] if (profile == 16)
	{
		float phase = LgFlutedPhase(p, center);
		const float squeeze = 2.6f * LgFlutedWidth, shoulder = 0.25f * LgFlutedWidth;
		float dx = phase < shoulder ? -squeeze + 2.0f * squeeze * smoothstep(0.0f, shoulder, phase)
			: squeeze - 2.0f * squeeze * (phase - shoulder) / (LgFlutedWidth - shoulder);
		dx *= LgLight().x < 0.0f ? 1.0f : -1.0f;
		float2 room = max(limit - LgFlutedBlur, 0.0f);
		pg = clamp(pg + float2(dx, 0.0f), -room, room);
		pr = pg;
		pb = pg;
	}
	// Cracked glass: every piece moves the backdrop its own way, a crack bends it on both sides, and across the fracture
	// face the backdrop comes from beyond the back line, mirrored (LgCrackAt). The light of the cracks follows after the
	// backdrop is read.
	LgCrack crack = (LgCrack)0;
	[branch] if (profile == 15)
	{
		crack = LgCrackAt(p - rect.xy);
		pg = clamp(pg + crack.shift, -limit, limit);
		pr = clamp(pr + crack.shift, -limit, limit);
		pb = clamp(pb + crack.shift, -limit, limit);
	}
	// Ondulating: waving horizontal ribs (LgRibAt). The shift reaches about 23 px, which GetFluidGlassReach makes room
	// for. Red and blue bend 6% apart.
	LgRib rib = (LgRib)0;
	[branch] if (profile == 17)
	{
		rib = LgRibAt(p - rect.xy, halfSize.y);
		pg = clamp(pg + rib.shift, -limit, limit);
		pr = clamp(pr + rib.shift * 0.94f, -limit, limit);
		pb = clamp(pb + rib.shift * 1.06f, -limit, limit);
	}
	// Molten iridescent: melted swells (LgMoltenAt). Green moves up to 24 px, red 22% less and blue 22% more, so the
	// edges behind split into a rainbow. GetFluidGlassReach makes room for the blue.
	LgMolten molten = (LgMolten)0;
	[branch] if (profile == 18)
	{
		molten = LgMoltenAt(p - rect.xy);
		pg = clamp(pg + molten.shift, -limit, limit);
		pr = clamp(pr + molten.shift * 0.78f, -limit, limit);
		pb = clamp(pb + molten.shift * 1.22f, -limit, limit);
	}
	// Frosted: a fine crinkled relief over the whole glass, bezel included. It bends the backdrop a little and catches
	// the light in small sparkles, and LgFrostAt blurs the backdrop so wide that only its colour comes through.
	// frost is the relief's slope, scaled so 1 is the steepest 1% of the grains.
	float2 frost = 0;
	[branch] if (profile == 11)
	{
		float2 q = p - rect.xy;
		frost = float2(LgFrostHeight(q + float2(1.0f, 0.0f)) - LgFrostHeight(q - float2(1.0f, 0.0f)),
			LgFrostHeight(q + float2(0.0f, 1.0f)) - LgFrostHeight(q - float2(0.0f, 1.0f))) * (0.5f / 0.6055f);
		float reach = max(limit - LgFrostRadius, 0.0f);
		pg = clamp(pg - frost * 1.75f, -reach, reach);
	}

	// StartLens (kind == 5): subtle radial lens refraction along the advancing elliptical arc.
	[branch] if (fgLimit.y < 0.5f && fgClearPane.x > 4.5f)
	{
		float t = saturate(fgClearPane.y);
		float2 a = float2(rect.x + fgClearPane.z, rect.w + 8.0f);
		float2 farC = float2(max(a.x - rect.x, rect.z - a.x), a.y - rect.y);
		float rad = (length(float2(farC.x * 0.82f, farC.y)) + 10.0f) * smoothstep(0.0f, 1.0f, t);
		float2 dVec = p - a;
		float2 q = float2(dVec.x * 0.82f, dVec.y);
		float e = length(q);
		float2 dir = dVec / max(length(dVec), 1.0f);
		float pulse = sin(3.14159265f * t);
		float band = exp(-pow((e - rad) / 22.0f, 2.0f)) * pulse;
		float2 shift = -dir * (11.0f * band);
		pg = clamp(pg + shift, -limit, limit);
		pr = clamp(pr + shift * 0.90f, -limit, limit);
		pb = clamp(pb + shift * 1.12f, -limit, limit);
	}

	// The three channels bend alike on the flat top and without dispersion. There one set of taps serves them all.
	// The taps use SampleLevel to stay legal inside the branch. The textures have a single mip, so they read the same.
	// Frosted glass blurs too wide for dispersion to show, and it covers the clear pane as well.
	bool split = profile != 11 && (any(pr != pg) || any(pb != pg));
	float paneWeight = (profile == 11 || fgLimit.y > 0.5f || fgClearPane.x > 1.5f) ? 0.0f : LgPaneWeight(p);
	[branch] if (paneWeight > 0.0f)
	{
		// Take the clear sample at the same refracted coordinates as the ordinary glass.
		pane.backdrop = texture1.SampleLevel(sampler0, (p + pg) * fullPx, 0.0f);
		[branch] if (split)
		{
			pane.backdrop.r = texture1.SampleLevel(sampler0, (p + pr) * fullPx, 0.0f).r;
			pane.backdrop.b = texture1.SampleLevel(sampler0, (p + pb) * fullPx, 0.0f).b;
		}
		pane.amount = paneWeight * saturate(pane.backdrop.a);
	}
	[branch] if (profile == 11)
	{
		background = LgFrostAt(input, pg, LgHash(int2(input.pos.xy - fgRect.xy), 9u) * 6.2831853f);
	}
	else
	{
		[branch] if (profile == 16)
		{
			background = LgFlutedAt(input, pg, LgHash(int2(input.pos.xy - fgRect.xy), 10u) * 6.2831853f);
		}
		else
		{
			background = LgBlurAt(input, pg * texPx);
		}
	}
	[branch] if (split)
	{
		background.r = LgBlurAt(input, pr * texPx).r;
		background.b = LgBlurAt(input, pb * texPx).b;
	}
	// Ondulating smears the backdrop along its ribs: four more reads 7 and 14 px to each side, weighted so the smear
	// and the first pass together come close to a Gaussian of 8 px. Red and blue keep their own centre read.
	[branch] if (profile == 17)
	{
		float4 at7 = LgBlurAt(input, (pg - float2(7.0f, 0.0f)) * texPx) + LgBlurAt(input, (pg + float2(7.0f, 0.0f)) * texPx);
		float4 at14 = LgBlurAt(input, (pg - float2(14.0f, 0.0f)) * texPx) + LgBlurAt(input, (pg + float2(14.0f, 0.0f)) * texPx);
		background = (background + 0.682f * at7 + 0.216f * at14) / 2.796f;
	}
	// Keep the broad backdrop colour for the shadow lift before mixing in sharp detail.
	float3 neighborhood = background.rgb;
	if (fgFull.z > 0.0f && profile != 11 && profile != 16 && profile != 17)
	{
		float2 uv = p * fullPx;
		float3 sharp = LgSharpAt(uv + pg * fullPx).rgb;
		[branch] if (split)
		{
			sharp.r = LgSharpAt(uv + pr * fullPx).r;
			sharp.b = LgSharpAt(uv + pb * fullPx).b;
		}
		background.rgb = lerp(background.rgb, sharp, fgFull.z);
	}

	// Cracked glass, after the backdrop is read. All its light joins the rim light, so the tint and readability leave it
	// as bright as it was previewed. There are no dark lines. Only a faint shade sits just outside the front line, where
	// the face sends the light away, and it goes on after readability, with the green of the glass.
	float3 crackLight = 0;
	// The green of the glass, with Realistic glass and always on Cracked: toward the edge the light crosses more glass,
	// most where the bezel is steep, so the backdrop turns green. It goes on after readability, with the cracks' shade.
	// Realistic glass takes the share of it set in Green of the glass (fgDpi.y: 1 all, 2 none). Cracked takes all of it.
	float greenShare = profile == 15 ? 1.0f : realistic ? saturate(2.0f - fgDpi.y) : 0.0f;
	bool green = greenShare > 0.0f;
	float3 glassShade = 1.0f;
	[branch] if (green)
	{
		float path = 0.5f * (1.0f - N.y) + 0.35f * (1.0f - u) * (1.0f - u) * (1.0f - u);
		glassShade = exp(-LgGlassAbsorb * path * greenShare);
	}
	[branch] if (profile == 15)
	{
		float2 q = p - rect.xy;
		float2 Lc = LgLight();
		// A soft glare, a reflection of the room: it stays put on the screen while the window moves under it. Each piece
		// reflects it from its own lean, so it breaks into facets that light up one by one as the window moves.
		float2 screenHalf = 0.5f / fullPx;
		float2 qn = (p - screenHalf) / length(screenHalf) + 9.0f * crack.lean;
		float along = dot(qn, Lc);
		float aside = qn.x * Lc.y - qn.y * Lc.x;
		float glare = (along - 0.15f) / 0.3f;
		crackLight = (0.07f * exp(-glare * glare) * (0.75f + 0.25f * cos(2.5f * aside)) + 0.02f * (along + 1.0f)).xxx;
		[branch] if (abs(crack.d) < 14.0f)
		{
			// The face is lit by the room: pale cyan with the green of the glass in it, and a little of the colour around.
			float peak = max(neighborhood.r, max(neighborhood.g, neighborhood.b));
			float3 tint = (0.82f + 0.18f * neighborhood / max(peak, 0.05f)) * float3(0.80f, 0.98f, 1.0f);
			float lit = 0.5f + 0.5f * clamp(dot(crack.across, Lc), -1.0f, 1.0f);
			lit *= lit;
			float vary = (0.6f + 0.5f * crack.bright) * (0.75f + 0.5f * LgValueNoise(q, 60.0f, 331u)) * (0.75f + 0.25f * (along + 1.0f));
			// Hackle marks: fine ripples over the face, about 3 px apart.
			float hackle = 0.5f + 0.5f * sin(6.2831853f * dot(q, float2(-crack.n.y, crack.n.x)) / 3.2f + 5.0f * LgValueNoise(q, 11.0f, 341u));
			float t = saturate(crack.e / max(crack.width, 0.3f));
			float fall = 1.0f - t;
			float shape = 0.5f + 0.5f * fall * sqrt(fall) + 0.2f * t * t * t * t;
			float fill = crack.face * (0.12f + 0.40f * lit) * vary * (0.65f + 0.35f * hackle) * shape;
			// Both lines are fine and bright, the back one dimmer and greener because it is seen through the glass.
			float atFront = crack.e / 0.45f;
			float atBack = (crack.e - crack.width) / 0.5f;
			float front = exp(-atFront * atFront) * (0.26f + 0.55f * lit) * vary * min(crack.taper * 1.5f, 1.0f);
			float back = exp(-atBack * atBack) * (0.12f + 0.30f * lit) * vary * saturate(crack.width - 0.8f);
			// Sparkles where a ripple catches the light.
			float sparkle = LgValueNoise(q, 4.5f, 351u);
			sparkle *= sparkle;
			sparkle *= sparkle;
			sparkle *= sparkle;
			float spot = (crack.e - 0.35f * crack.width) / (0.6f + 0.4f * crack.width);
			sparkle *= 1.3f * exp(-spot * spot) * (0.3f + 0.7f * lit);
			// Where cracks meet the glass chips: a bright speck.
			float fromJunction = crack.junction / 2.6f, fromCrack = crack.d / 2.6f;
			float chip = exp(-fromJunction * fromJunction) * exp(-fromCrack * fromCrack) * (0.25f + 0.5f * crack.bright);
			// The face's own light and the back line, seen through the glass, take its green. A crack is a new edge of
			// the glass, so it also glows green like the outer one.
			float glow = (0.06f + 0.30f * dot(neighborhood, float3(0.2126f, 0.7152f, 0.0722f))) * crack.face;
			crackLight += (front + sparkle) * (0.35f + 0.65f * tint) + chip * (0.4f + 0.6f * tint)
				+ (fill * tint + back * tint * float3(0.82f, 1.0f, 0.90f) + glow) * LgGreenFaceHue;
			float outside = (crack.e + 0.9f) / 0.5f;
			// The backdrop on the face was mirrored inside the glass, so it ran a long way through it.
			glassShade *= lerp(1.0f, LgGreenFace, crack.face) * (1.0f - 0.16f * min(crack.taper, 1.0f) * exp(-outside * outside));
		}
	}

	// Bubbles: three layers of air bubbles inside the glass, back to front. The deep ones are small and out of focus,
	// so they only darken the glass a little in soft dots. The middle ones are a dense set of small sharp lenses. The
	// front ones are larger and sit at the surface, each with a soft shadow cast away from the light.
	// A front bubble shows the backdrop up to 2.8 radii away, so GetFluidGlassReach raises the reach to 80 px.
	float bubbleLight = 0.0f;
	[branch] if (profile == 12)
	{
		float2 q = p - rect.xy;
		float2 toLight = LgLight();
		// A disc blurred by 2.5 px is close to a Gaussian dot of the same area. The four nearest cells hold every
		// dot that reaches this pixel.
		const float deepCell = 18.0f;
		int2 k0 = int2(floor(q / deepCell - 0.5f));
		float keep = 1.0f;
		[unroll] for (int i = 0; i < 4; ++i)
		{
			LgBubble deep = LgBubbleAt(q, k0 + int2(i & 1, i >> 1), deepCell, 0.6f, 1.2f, 4.0f, 71u, 0.0f);
			float spread = 6.25f + 0.25f * deep.r * deep.r;
			float2 d = q - deep.c;
			float blob = 0.5f * deep.r * deep.r / spread * exp(-dot(d, d) / (2.0f * spread));
			keep *= deep.has ? 1.0f - 0.12f * blob : 1.0f;
		}
		background.rgb *= keep;

		float alpha, light;
		LgBubble middle = LgBubbleAt(q, int2(floor(q / 40.0f)), 40.0f, 0.7f, 3.0f, 16.0f, 31u, 0.0f);
		float4 color = LgBubbleColor(p, pg, middle, toLight, alpha, light);
		color.rgb = lerp(color.rgb, background.rgb, 0.1f);
		background = lerp(background, color, alpha);
		bubbleLight = alpha * 0.72f * light;

		LgBubble front = LgBubbleAt(q, int2(floor(q / 96.0f)), 96.0f, 0.45f, 10.0f, 28.0f, 91u, 0.6f);
		float fromShadow = length(q - (front.c - toLight * 0.35f * front.r)) / front.r;
		background.rgb *= front.has ? 1.0f - 0.35f * saturate(1.15f - fromShadow) : 1.0f;
		color = LgBubbleColor(p, pg, front, toLight, alpha, light);
		background = lerp(background, color, alpha);
		bubbleLight = lerp(bubbleLight, light, alpha);
	}

	float luminance = dot(background.rgb, float3(0.2126f, 0.7152f, 0.0722f));
	background.rgb = max(lerp(luminance.xxx, background.rgb, fgLook.y), 0.0f);
	// Winter's snow on the bottom edge and its crystals: a glass under 200 px either way, the taskbar, a small popup, gets
	// neither. They go on with the snow on the top edge, after the tint and readability (see the end).
	float2 glassSize = rect.zw - rect.xy;
	bool winterFrost = profile == 20 && min(glassSize.x, glassSize.y) >= 200.0f;
	// Readability: where the background is too bright for white text, the glass darkens it. A negative value means
	// dark text (light mode): there the glass lightens a background that is too dark, the mirror of the same rule.
	luminance = dot(background.rgb, float3(0.2126f, 0.7152f, 0.0722f));
	if (fgLook.z >= 0.0f)
	{
		background.rgb *= lerp(1.0f, min(1.0f, 0.22f / max(luminance, 1e-3f)), fgLook.z);
	}
	else if (fgLimit.w > 0.5f)
	{
		// Shadow lift: only the dark parts of the backdrop get light, tinted toward the surrounding wallpaper, so the
		// glass stays clear over bright areas instead of turning milky. The lift fades across the curved bezel and
		// the flat interior receives its full strength.
		// The strength comes from Readability in light mode. Higher values lift more and reach further into the mid
		// tones: at 0.5 the lift is 0.4 on black, at 1 it reaches white on black and most of the way on mid tones.
		const float localTintStrength = 0.32f;
		float strength = saturate(-fgLook.z);
		float interior = smoothstep(0.0f, 1.0f, u);
		float coverage = saturate(background.a);
		float backdropLuma = luminance / max(coverage, 1e-4f);
		float shadow = saturate(1.0f - backdropLuma / 0.95f);
		float lift = strength * (0.6f + 0.4f * strength) * interior * pow(shadow, 1.5f - strength);

		// Steer the added light towards the surrounding wallpaper. On a grey the bias is zero.
		float localLuma = dot(neighborhood, float3(0.2126f, 0.7152f, 0.0722f));
		float localPeak = max(neighborhood.r, max(neighborhood.g, neighborhood.b));
		float3 localChroma = (neighborhood - localLuma) / max(localPeak, 0.12f);
		float3 addedLight = coverage * lift * (1.0f + localTintStrength * clamp(localChroma, -1.0f, 1.0f));

		// Limit only the addition: transparent pixels get no light, existing HDR highlights keep their range.
		background.rgb += min(addedLight, max(coverage - background.rgb, 0.0f));

		// Near the top of the slider the glass turns almost opaque: the backdrop fades into a light frost tinted
		// toward the wallpaper, up to 90% at 1. Below 0.6 nothing changes here.
		float frost = 0.9f * smoothstep(0.6f, 1.0f, strength) * interior;
		float3 frostColor = coverage * saturate(0.9f + 0.1f * clamp(localChroma, -1.0f, 1.0f));
		background.rgb = lerp(background.rgb, frostColor, frost);
	}
	else
	{
		// Only the luminance rises, up to a floor that grows with the setting, so mid tones keep their contrast.
		// The hue and as much of the color as fits stay, so the glass brightens instead of turning milky.
		float3 unlifted = background.rgb;
		float floorLuminance = 0.78f * -fgLook.z;
		float knee = 0.25f * floorLuminance;
		float lifted = min(0.5f * (luminance + floorLuminance + sqrt((luminance - floorLuminance) * (luminance - floorLuminance) + knee * knee)), 1.0f);
		float3 chroma = background.rgb - luminance;
		float peak = max(max(chroma.r, chroma.g), chroma.b);
		// Never above white, nor above a channel that was already brighter.
		float fit = min(1.0f, (max(1.0f, luminance + peak) - lifted) / max(peak, 1e-4f));
		background.rgb = max(lifted + chroma * fit, 0.0f);
		// The lift follows the background's coverage. Where nothing is behind the glass (alpha 0, as in a DWM
		// thumbnail or Alt+Tab), it used to add colour without alpha, which those views showed as a white sheet.
		background.rgb = lerp(unlifted, background.rgb, saturate(background.a));
	}

	// The green of the glass, the cracks' faint shade and the fluted strips' measured light and shadow go on after
	// readability, as they lay on the finished glass in the pictures they were measured on.
	background.rgb *= glassShade;
	// Realistic glass, Fresnel (Schlick): glass reflects 4% of the light face on, ((1.5 - 1) / (1.5 + 1)) squared, and
	// nearly all of it at a grazing angle. So the steep bezel turns into a mirror of the room and lets less of the
	// backdrop through. N.y is the cosine of the angle to the view. The reflection itself joins the rim light below.
	float reflectance = 0.0f;
	[branch] if (realistic)
	{
		float graze = 1.0f - saturate(N.y);
		float graze2 = graze * graze;
		reflectance = 0.04f + 0.96f * graze2 * graze2 * graze;
		background.rgb *= 1.0f - reflectance;
	}
	// Ondulating: each rib turns its lower side from the light and has a soft highlight on the upper one, with a thin
	// dark seam and a light line just below it (the fluted preview, turned on its side).
	float ribLight = 0.0f;
	[branch] if (profile == 17)
	{
		float sl = LgLight().y < 0.0f ? 1.0f : -1.0f;	// +1: the light comes from above
		float away = saturate(rib.s * sl);
		float seam = min(rib.v, 28.0f - rib.v) / 0.8f;
		background.rgb *= (1.0f - 0.10f * away * away) * (1.0f - 0.40f * exp(-seam * seam));
		float hi = (rib.s + 0.78f * sl) / 0.12f;
		float lit = ((sl > 0.0f ? rib.v : 28.0f - rib.v) - 1.6f) / 0.6f;
		ribLight = 0.07f * exp(-hi * hi) + 0.10f * exp(-lit * lit);
	}
	// Molten iridescent: a thin film like oil or soap. Its colour is the interference of the light it reflects from
	// its top and its bottom, so it follows the film's thickness and the slope, stronger where the surface turns.
	// On top, sharp glints from a light fixed to the screen, up and to the left, 900 px in front of it.
	// Fresnel: a thin dark step at the edge of every ring, with a light line just inside it where the step faces the
	// light. The inner side of each ring is a little darker and its outer shoulder catches a soft highlight.
	float fresnelLight = 0.0f;
	[branch] if (profile == 8 && v < 1.0f)
	{
		float lit = smoothstep(-0.25f, 0.25f, dot(n, LgLight()));
		float s = 2.0f * ring - 1.0f;
		float atStep = min(ring, 1.0f - ring) * 40.0f / 0.8f;
		float atLine = (ring * 40.0f - 1.6f) / 0.6f;
		float atShoulder = (s + 0.6f) / 0.15f;
		float inner = saturate(s);
		background.rgb *= (1.0f - 0.40f * exp(-atStep * atStep)) * (1.0f - 0.08f * inner * inner);
		fresnelLight = 0.11f * (0.35f + 0.65f * lit) * exp(-atLine * atLine) + 0.05f * lit * exp(-atShoulder * atShoulder);
	}
	float3 moltenLight = 0;
	[branch] if (profile == 18)
	{
		float edge = 0.35f + 0.65f * smoothstep(0.1f, 0.8f, molten.slope);
		float thickness = 260.0f + 460.0f * molten.film;	// nm
		float3 film = 0.5f - 0.5f * cos(4.0f * 3.14159265f * 1.33f * thickness * molten.normal.z / float3(650.0f, 540.0f, 450.0f));
		background.rgb *= 1.0f - 0.105f * edge;
		float3 toLight = normalize(float3(float2(0.3f, 0.1f) / fullPx - p, 900.0f));
		float nh = max(dot(molten.normal, normalize(toLight + float3(0.0f, 0.0f, 1.0f))), 1e-4f);
		// The glints at 35% of the first build, chosen by the user on 2026-11-29 (they read too strong).
		moltenLight = 0.35f * edge * film + 0.315f * pow(nh, 400.0f) + 0.021f * pow(nh, 20.0f);
	}
	[branch] if (profile == 16)
	{
		float phase = LgFlutedPhase(p, center);
		int i = min((int)phase, 20);
		float t = phase - i;
		background.rgb = max(background.rgb * lerp(LgFlutedS[i], LgFlutedS[i + 1], t)
			+ lerp(LgFlutedH[i], LgFlutedH[i + 1], t) * saturate(background.a), 0.0f);
	}

	// Rim light: how steep the bezel is and how much it faces the light.
	// The opposite edge catches a weaker reflection, like light leaving through the far side.
	float2 L = LgLight();
	float sideFacing = max(abs(L.x), abs(L.y));
	// On the two corners side-on to the light, dot(n, L) crosses 0 halfway round the curve, so the facing fell to
	// its floor there and left a dark wedge across the whole depth of the bezel. A corner now takes the light of its
	// two sides, weighted by how much its edge points to each. On a straight side this reads exactly what it did
	// before, and with the light on a diagonal so do the corner facing it and the one facing away. The normals the
	// ribs and ripples set on the flat top keep their plain lean toward the light.
	// A blend by rimWeight, not a rimWeight < 1 test: the optimized compile (fxc /O1) took that test as always true,
	// as it did with v < 1 above, and put the dark wedge back on the side-on corners.
	float plain = saturate(2.0f - 2.0f * rimWeight);
	float facing = lerp(n.x * n.x * LgRimFacing(sign(n.x) * L.x, sideFacing) + n.y * n.y * LgRimFacing(sign(n.y) * L.y, sideFacing),
		LgRimFacing(dot(n, L), sideFacing), plain);
	// On Lip and Waves the rim light keeps to a line along the outline, fading over about 6 px. Spread over their whole
	// slope it read as a milky band across a dark backdrop. Their ribs and ripples on the flat top keep theirs. The other
	// shapes keep it over the whole slope, where it gives the bezel its volume.
	bool lineOnly = profile == 2 || profile == 10;
	float rimLine = lineOnly ? max(exp(d / 6.0f), ribTop) : 1.0f;
	rimLight = ((1.0f - N.y) * facing * fgRim.x * rimWeight * rimLine).xxx;
	[branch] if (fgLimit.y > 0.5f && fgClearPane.x > 0.5f && fgClearPane.x < 4.5f)
	{
		float topPad, waveDy, waveLight;
		LgPillWave(p, rect, topPad, waveDy, waveLight);
		float topDist = (p.y - (rect.y + topPad + waveDy) - 1.6f) / 2.2f;
		float waveRim = exp(-topDist * topDist);
		rimLight += float3(0.74f, 0.87f, 1.0f) * (waveRim * waveLight * 0.85f) * saturate(background.a);
	}
	[branch] if (fgLimit.y < 0.5f && fgClearPane.x > 4.5f)
	{
		// StartLens: dual-lobe luminous chromatic glass rim along BOTH the expanding arc and the rounded outer edges.
		float t = saturate(fgClearPane.y);
		float2 a = float2(rect.x + fgClearPane.z, rect.w + 8.0f);
		float2 farC = float2(max(a.x - rect.x, rect.z - a.x), a.y - rect.y);
		float rad = (length(float2(farC.x * 0.82f, farC.y)) + 10.0f) * smoothstep(0.0f, 1.0f, t);
		float2 q = p - a;
		q.x *= 0.82f;
		float arcDist = max(rad - length(q), 0.0f);
		float2 hs = (rect.zw - rect.xy) * 0.5f;
		float cr = min(fgTex.z / LgK(), min(hs.x, hs.y));
		float2 rq = abs(p - (rect.xy + rect.zw) * 0.5f) - hs + cr;
		float rectDist = max(-(length(max(rq, 0.0f)) + min(max(rq.x, rq.y), 0.0f) - cr), 0.0f);
		float bd = min(arcDist, rectDist);
		float pulse = sin(3.14159265f * t);
		float core = exp(-pow(bd / 2.1f, 2.0f));
		float halo = exp(-pow(bd / 8.5f, 2.0f));
		rimLight += (float3(0.92f, 0.96f, 1.0f) * core * 0.88f + float3(0.50f, 0.66f, 1.0f) * halo * 0.48f) * pulse * saturate(background.a);
	}
	[branch] if (conv[0].w > 0.5f)
	{
		// The existing refracted sample carries the local backdrop colour.
		float peak = max(neighborhood.r, max(neighborhood.g, neighborhood.b));
		float low = min(neighborhood.r, min(neighborhood.g, neighborhood.b));
		float intensity = smoothstep(0.035f, 0.38f, peak - low);
		float lip = 1.0f - smoothstep(0.25f, min(3.5f, bezel), -d);
		// With the green of the glass the glint comes through its edge, so it takes that green.
		float3 hue = lerp(float3(1.0f, 1.0f, 1.0f), float3(0.6286f, 1.0f, 0.8144f), greenShare);
		rimLight += (neighborhood / max(peak, 0.1f)) * (0.38f * intensity * lip * saturate(background.a)) * hue;
	}
	[branch] if (green)
	{
		// The edge glows green with the light it collects along the pane, brighter over a bright backdrop, and the glow
		// fades into the glass over about 8 px, as in a thick slab seen near its edge.
		float hl = dot(neighborhood, float3(0.2126f, 0.7152f, 0.0722f));
		float edgeLip = 1.0f - smoothstep(0.5f, 3.5f, -d);
		rimLight += ((0.10f + 0.45f * hl) * edgeLip + (0.04f + 0.20f * hl) * exp(d / 8.0f)) * LgGreenEdgeHue * (greenShare * saturate(background.a));
	}
	[branch] if (realistic)
	{
		// The Fresnel reflection lies on the surface, above the tint: the room in front of the screen, a cool white,
		// brighter on the side toward the light, as the rim light falls. toward is 0.5 on the flat top, where n is 0.
		// How much it favours that side follows how far the surface leans, |N.x|, so it fades out where the glass turns
		// level at the inner edge of the bezel instead of stepping there, which drew a pill shape across the window.
		float lean = saturate(abs(N.x) * 16.0f);
		float toward = 0.5f + 0.5f * dot(n, L) * lean;
		rimLight += reflectance * (0.12f + 0.55f * toward * toward) * float3(0.92f, 0.96f, 1.0f) * saturate(background.a);
	}
	[branch] if (profile == 11)
	{
		// Frosted: grains facing the light turn a little brighter and those facing away a little darker. The steepest
		// grains toward the light sparkle, more over a bright backdrop.
		float3 grain = normalize(float3(-frost * 0.9f, 1.0f));
		float3 halfway = normalize(normalize(float3(L, 0.9f)) + float3(0.0f, 0.0f, 1.0f));
		float sparkle = pow(saturate(dot(grain, halfway)), 40.0f);
		float brightness = (background.r + background.g + background.b) / 3.0f;
		background.rgb *= 1.0f + 0.21f * dot(grain.xy, L) / 0.9f;
		rimLight += (0.056f + 0.42f * brightness) * sparkle * saturate(background.a);
	}
	// Aurora: a bright part of the backdrop spreads into a spectrum through itself along the light angle, red on the side
	// away from the light, green over the source and violet toward the light. 24 reads on each side, up to 80 px
	// away, find how much brighter the backdrop is there than under the pixel. Each read is one tap of the backdrop
	// at the middle of the blur kernel, blurred across only. With 12 reads 6.7 px apart its sharp edges showed as
	// separate stripes, one per colour. 3.3 px apart they blend into one band, as in the preview (prism-9).
	// GetFluidGlassReach keeps 80 px of current pixels around a change.
	// Over text the backdrop is blurred across only, so the rows stay sharp, and with the brightness under the pixel alone
	// the glow fell to nothing on each row and peaked between them: stripes. The brightness it is measured against is now
	// the reads nearest the pixel, 8 on each side and the pixel itself, weighted by a triangle, so the rows average out.
	// No extra reads. A soft cap on the glow keeps dense white text from saturating it and keeps its hue. The gain of 1.17
	// keeps the mean glow over the wallpaper as before (preview atmo-1: stripes 44% to 7% over text).
	float3 prismLight = 0;
	[branch] if (profile == 9)
	{
		float2 at = conv[0].x * input.tex1.xy + conv[1].x * input.tex1.zw + conv[2].x * input.tex2.xy
			+ conv[3].x * input.tex2.zw + conv[4].x * input.tex3.xy + conv[5].x * input.tex3.zw
			+ conv[6].x * input.tex4.xy + conv[7].x * input.tex4.zw;
		at /= max(conv[0].x + conv[1].x + conv[2].x + conv[3].x + conv[4].x + conv[5].x + conv[6].x + conv[7].x, 1e-4f);
		const float3 luma = float3(0.2126f, 0.7152f, 0.0722f);
		float2 stride = L * (min(80.0f, limit) / 24.0f) * texPx;
		// Only the 8 nearest reads on each side are held for the mean, the far ones are used as they come, so the shader
		// keeps few registers for every profile.
		float towardTap[8], awayTap[8];
		float bright = smoothstep(0.06f, 0.45f, dot(texture0.SampleLevel(sampler0, at, 0.0f).rgb, luma));
		float brightWeight = 1.0f;
		[unroll] for (int i = 1; i <= 8; ++i)
		{
			towardTap[i - 1] = smoothstep(0.06f, 0.45f, dot(texture0.SampleLevel(sampler0, at + stride * i, 0.0f).rgb, luma));
			awayTap[i - 1] = smoothstep(0.06f, 0.45f, dot(texture0.SampleLevel(sampler0, at - stride * i, 0.0f).rgb, luma));
			float w = 1.0f - i / 9.0f;
			bright += w * (towardTap[i - 1] + awayTap[i - 1]);
			brightWeight += 2.0f * w;
		}
		bright /= brightWeight;
		[unroll] for (int j = 1; j <= 8; ++j)
		{
			float f = (j - 0.5f) / 24.0f;
			prismLight += max(towardTap[j - 1] - bright, 0.0f) * LgSpectrum(0.5f - 0.5f * f)
				+ max(awayTap[j - 1] - bright, 0.0f) * LgSpectrum(0.5f + 0.5f * f);
		}
		[unroll] for (int k = 9; k <= 24; ++k)
		{
			float f = (k - 0.5f) / 24.0f;
			float toward = smoothstep(0.06f, 0.45f, dot(texture0.SampleLevel(sampler0, at + stride * k, 0.0f).rgb, luma));
			float away = smoothstep(0.06f, 0.45f, dot(texture0.SampleLevel(sampler0, at - stride * k, 0.0f).rgb, luma));
			prismLight += max(toward - bright, 0.0f) * LgSpectrum(0.5f - 0.5f * f) + max(away - bright, 0.0f) * LgSpectrum(0.5f + 0.5f * f);
		}
		prismLight *= 1.3f * 3.0f / 24.0f * 1.17f;
		float glow = dot(prismLight, luma) / 0.6f;
		prismLight /= sqrt(sqrt(1.0f + glow * glow * glow * glow));
	}
	// The light the bubbles, the cracks, the ribs, the rings, the film and the aurora catch stays as bright as the rim
	// light, whatever the tint and readability do.
	rimLight += (bubbleLight + crackLight + ribLight + fresnelLight + moltenLight + prismLight) * saturate(background.a);
	// Starfield and Winter lay their sky, crystals and snow over the finished glass. est is what the glass shows here: the
	// tint, the backdrop through it and the light on it. They blend into that, as on the previews, and the difference goes
	// on with the rim light, so neither the tint nor readability touches them. The bezel's shift changes per logical pixel
	// by dgx along x and dgy along y. The profile is the same for every pixel of a draw, and no branch around this one
	// differs from pixel to pixel, so they are taken inside it, and only the sky shapes pay for them.
	[branch] if (profile == 19 || profile == 20)
	{
		float2 dgx = ddx_fine(pg) * LgK(), dgy = ddy_fine(pg) * LgK();
		float2 skyLight = LgLight();
		float3 est0 = color.rgb + (1.0f - color.a) * background.rgb + rimLight;
		float shade0 = dot(saturate(est0), float3(0.2126f, 0.7152f, 0.0722f));
		float dark = 1.0f - smoothstep(0.12f, 0.6f, shade0);
		float3 est = est0;
		[branch] if (profile == 19)
		{
			float dust;
			float3 sky = LgStarfield(p, pg, dgx, dgy, skyLight, dark, 1.0f - smoothstep(0.25f, 0.8f, shade0), dust);
			est = est * (1.0f - dust * dark) + sky;
		}
		else
		{
			// Behind the glass the snowfall, which the snow on the bottom edge covers. On the glass that snow, as white as
			// the snow on top and like it not greyed by readability, its glitter, the crystals and, on top of all, the snow
			// on the top edge.
			float2 q = p - rect.xy;
			float bedCover = 0.0f, bedDeep = 0.0f;
			float3 bed = 0;
			[branch] if (winterFrost)
			{
				bed = LgSnowBed(q, glassSize, bedCover, bedDeep);
			}
			float gate = 0.3f + 0.7f * dark;
			float flakes = saturate(LgSnowfall(p, pg, dgx, dgy) * gate) * (1.0f - bedCover);
			est = lerp(est, float3(0.93f, 0.95f, 1.0f), flakes);
			// The near flakes lie over the others in their own colour, white or grey.
			float3 nearTint;
			float nearFlake = saturate(LgNearFlake(LgSkyPoint(p, pg, 0.6f), LgSkyMapOf(dgx, dgy, 0.6f, 1.4f), nearTint) * gate)
				* (1.0f - bedCover);
			est = lerp(est, nearTint, nearFlake);
			[branch] if (winterFrost)
			{
				est = lerp(est, bed, bedCover) + LgSnowGlitter(q, bedCover, bedDeep, skyLight);
				// Clear of where Explorer puts text: the status bar bottom left, the view buttons bottom right.
				float crystal = max(max(LgCrystal(q, float2(glassSize.x - 32.0f, glassSize.y - 52.0f), 20.0f, 0.30f),
					LgCrystal(q, float2(14.0f, glassSize.y - 48.0f), 11.0f, 1.10f)),
					LgCrystal(q, float2(glassSize.x - 72.0f, glassSize.y - 26.0f), 8.0f, 0.70f));
				// Ice in front of the glass, so the tint does not grey it: white along the arms, pale blue at their edges
				// and in the plate, which keeps them visible on the white drift. Over them the snow's glitter, a cell off
				// its own, and a star on the tip toward the light.
				[branch] if (crystal > 0.0f)
				{
					float3 ice = lerp(float3(0.62f, 0.78f, 0.96f), float3(0.97f, 0.99f, 1.0f), smoothstep(0.4f, 0.85f, crystal));
					est = lerp(est, ice, 0.9f * crystal) + LgSnowGlitter(q + 1.5f, crystal, 1.0f, skyLight);
				}
				float star = LgCrystalStar(q, float2(glassSize.x - 32.0f, glassSize.y - 52.0f), 20.0f, 0.30f, skyLight)
					+ LgCrystalStar(q, float2(14.0f, glassSize.y - 48.0f), 11.0f, 1.10f, skyLight)
					+ LgCrystalStar(q, float2(glassSize.x - 72.0f, glassSize.y - 26.0f), 8.0f, 0.70f, skyLight);
				est += 0.9f * star * float3(0.95f, 0.98f, 1.0f);
			}
			float cover, shade;
			float3 snow = LgSnowCap(q, glassSize, min(fgTex.z / LgK(), 0.5f * min(glassSize.x, glassSize.y)), skyLight, cover, shade);
			est = lerp(est * (1.0f - shade), snow, cover);
		}
		rimLight += (est - est0) * saturate(background.a);
	}
	pane.backdrop.rgb += rimLight * saturate(pane.backdrop.a);
}

#endif // BLUR_COMMON_HLSLI
