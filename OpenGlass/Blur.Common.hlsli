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
	float4 fgDpi;		// physical pixels per logical pixel (the system DPI / 96), unused, unused, unused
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

// Bezel shape: 0 Squircle, 1 Circle, 2 Lip, 3 Bevel, 4 Lens, 5 Reeded, 6 Concave, 7 Cylinder, 8 Fresnel, 9 Prism,
// 10 Waves, 11 Frosted, 12 Bubbles, 13 Kaleidoscope, 14 Kaleidoscope with 12 large slices, 15 Cracked glass, 16 Fluted,
// 17 Ondulating, 18 Molten iridescent.
// Reeded and the shapes from Prism on keep the Squircle edge and add a pattern over the whole glass.
int LgProfile()
{
	return (int)(fgRim.w + 0.5f);
}
// Bevel, Lens, Concave and Fresnel run their curve from the outline to the middle line instead of across the bezel.
// Past this half height Lens, Concave, Fresnel and Cylinder grow their rise with the glass, so they keep their slope.
static const float LgWholeSpan = 300.0f;
bool LgWhole(int profile)
{
	return profile == 3 || profile == 4 || profile == 6 || profile == 8;
}
// Windows scales the desktop with its DPI. The optics run in logical pixels, the pixels at 100% scale that the settings
// and the pattern sizes are given in, so the glass looks the same at any scale. This is how many physical pixels make
// one logical pixel. fgRect, the corner radius in fgTex.z, fgLimit.x and the uv steps stay in physical pixels.
float LgK()
{
	return fgDpi.x;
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
	if (fgLimit.y < 0.5f)
	{
		return 1.0f;
	}
	float2 halfSize = (fgRect.zw - fgRect.xy) * 0.5f;
	float r = min(fgTex.z, min(halfSize.x, halfSize.y));
	float2 q = abs(p - (fgRect.xy + fgRect.zw) * 0.5f) - halfSize + r;
	float outside = length(max(q, 0.0f)) + min(max(q.x, q.y), 0.0f) - r;
	return saturate(0.5f - outside);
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
	if (profile == 4 || profile == 8)
	{
		// Lens, and the Fresnel rings cut from it: thin at the outline and thickest along the middle line, where it is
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
	return (cos(fgRim.z) < 0.0f ? f : 1.0f - f) * LgFlutedWidth;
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
	[branch] if (fgLimit.w > 0.5f && all(fgClearPane.zw > fgClearPane.xy))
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
float LgRimFacing(float t, float side)
{
	const float turn = 0.25f;
	float litFace = pow(clamp(max(t, turn), 0.0f, side), fgRim.y);
	float farFace = 0.4f * pow(clamp(max(-t, turn), 0.0f, side), fgRim.y);
	return lerp(farFace, litFace, smoothstep(-turn, turn, t));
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
	float2 halfSize = (rect.zw - rect.xy) * 0.5f;
	float shortHalf = max(min(halfSize.x, halfSize.y), 1.0f);
	float bezel = clamp(fgOptics.y, 1.0f, shortHalf);
	float d = -max(LgDepth(p), 0.0f);
	float u = saturate(-d / bezel);
	// The curve runs across the bezel. Bevel, Lens, Concave and Fresnel run it across the whole glass, up to the middle
	// line. The shadow lift and the glint keep following the bezel either way.
	int profile = LgProfile();
	float span = LgWhole(profile) ? shortHalf : bezel;
	float v = saturate(-d / span);
	// How high the curve rises over its span. Bevel keeps the steepness that Bezel and Thickness set, one thickness of
	// rise per bezel width, and carries that slope on to the middle line. Spread over the whole glass, the thickness
	// alone made the slope several times flatter on a large window and the bevel hardly bent anything.
	// Lens, Concave and Fresnel follow the same rule with 300 px in place of the bezel: from a glass 600 px high on they
	// keep the slope they have there. Smaller glass, the taskbar too, keeps one thickness of rise.
	float rise = fgOptics.z * (profile == 3 ? span / bezel : max(span / LgWholeSpan, 1.0f));
	float2 center = (rect.xy + rect.zw) * 0.5f;
	// Past the curve the glass is flat: the normal points straight up, nothing refracts and the rim catches no light.
	// Those are the values the optics below produce there, so skipping them leaves every output bit unchanged.
	float2 n = 0, N = float2(0.0f, 1.0f), pg = 0, pr = 0, pb = 0;
	float rimWeight = 1.0f;
	float ring = 0.0f;	// Fresnel: where the pixel lies across its ring, 0 at the outer step to 1 at the inner one
	[branch] if (profile == 7)
	{
		// Cylinder: one glass rod along the long side of the glass, curved only across the short side. Near its sides
		// the rod turns steep and squeezes the backdrop, as a real one does. The steepest part is capped at 84 degrees.
		bool alongX = halfSize.y <= halfSize.x;
		float s = clamp((alongX ? p.y - center.y : p.x - center.x) / shortHalf, -0.995f, 0.995f);
		float h = sqrt(1.0f - s * s);
		float rod = fgOptics.z * max(shortHalf / LgWholeSpan, 1.0f);
		float slope = rod / shortHalf * abs(s) / h;
		n = alongX ? float2(0.0f, sign(s)) : float2(sign(s), 0.0f);
		N = normalize(float2(-slope, 1.0f));
		LgShift(n, N, rod * h + fgLook.w, pg, pr, pb);
	}
	else [branch] if (v < 1.0f)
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
	// Reeded, Prism and Waves add a pattern over the whole glass, bezel included, on top of the edge.
	[branch] if (profile == 5 || profile == 9 || profile == 10)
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
		else if (profile == 9)
		{
			// Prism: the whole glass is a wedge, thickest on the side facing the light. The backdrop shifts the same
			// way everywhere and, with dispersion, every edge behind the glass splits into a rainbow.
			m = -float2(cos(fgRim.z), sin(fgRim.z));
			slope = 0.35f;
			depth = fgOptics.z + fgLook.w;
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
		// On the flat top the ribs and the ripples catch the light at half the rim strength. A prism's even tilt would
		// only brighten the whole glass, so it leaves the rim light to the edge.
		[flatten] if (v >= 1.0f && profile != 9)
		{
			n = m;
			N = M;
			rimWeight = 0.5f;
		}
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
		dx *= cos(fgRim.z) < 0.0f ? 1.0f : -1.0f;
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

	// The three channels bend alike on the flat top and without dispersion. There one set of taps serves them all.
	// The taps use SampleLevel to stay legal inside the branch. The textures have a single mip, so they read the same.
	// Frosted glass blurs too wide for dispersion to show, and it covers the clear pane as well.
	bool split = profile != 11 && (any(pr != pg) || any(pb != pg));
	float paneWeight = profile == 11 ? 0.0f : LgPaneWeight(p);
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
	bool green = realistic || profile == 15;
	float3 glassShade = 1.0f;
	[branch] if (green)
	{
		float path = 0.5f * (1.0f - N.y) + 0.35f * (1.0f - u) * (1.0f - u) * (1.0f - u);
		glassShade = exp(-LgGlassAbsorb * path);
	}
	[branch] if (profile == 15)
	{
		float2 q = p - rect.xy;
		float2 Lc = float2(cos(fgRim.z), sin(fgRim.z));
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
		float2 toLight = float2(cos(fgRim.z), sin(fgRim.z));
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
		float sl = sin(fgRim.z) < 0.0f ? 1.0f : -1.0f;	// +1: the light comes from above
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
		float lit = smoothstep(-0.25f, 0.25f, dot(n, float2(cos(fgRim.z), sin(fgRim.z))));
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
	float2 L = float2(cos(fgRim.z), sin(fgRim.z));
	float sideFacing = max(abs(L.x), abs(L.y));
	// On the two corners side-on to the light, dot(n, L) crosses 0 halfway round the curve, so the facing fell to
	// its floor there and left a dark wedge across the whole depth of the bezel. A corner now takes the light of its
	// two sides, weighted by how much its edge points to each. On a straight side this reads exactly what it did
	// before, and with the light on a diagonal so do the corner facing it and the one facing away. The normals the
	// ribs and ripples set on the flat top keep their plain lean toward the light.
	float facing;
	[branch] if (rimWeight < 1.0f)
	{
		facing = LgRimFacing(dot(n, L), sideFacing);
	}
	else
	{
		facing = n.x * n.x * LgRimFacing(sign(n.x) * L.x, sideFacing)
			+ n.y * n.y * LgRimFacing(sign(n.y) * L.y, sideFacing);
	}
	rimLight = ((1.0f - N.y) * facing * fgRim.x * rimWeight).xxx;
	[branch] if (conv[0].w > 0.5f)
	{
		// The existing refracted sample carries the local backdrop colour.
		float peak = max(neighborhood.r, max(neighborhood.g, neighborhood.b));
		float low = min(neighborhood.r, min(neighborhood.g, neighborhood.b));
		float intensity = smoothstep(0.035f, 0.38f, peak - low);
		float lip = 1.0f - smoothstep(0.25f, min(3.5f, bezel), -d);
		// With the green of the glass the glint comes through its edge, so it takes that green.
		float3 hue = green ? float3(0.6286f, 1.0f, 0.8144f) : float3(1.0f, 1.0f, 1.0f);
		rimLight += (neighborhood / max(peak, 0.1f)) * (0.38f * intensity * lip * saturate(background.a)) * hue;
	}
	[branch] if (green)
	{
		// The edge glows green with the light it collects along the pane, brighter over a bright backdrop, and the glow
		// fades into the glass over about 8 px, as in a thick slab seen near its edge.
		float hl = dot(neighborhood, float3(0.2126f, 0.7152f, 0.0722f));
		float edgeLip = 1.0f - smoothstep(0.5f, 3.5f, -d);
		rimLight += ((0.10f + 0.45f * hl) * edgeLip + (0.04f + 0.20f * hl) * exp(d / 8.0f)) * LgGreenEdgeHue * saturate(background.a);
	}
	[branch] if (realistic)
	{
		// The Fresnel reflection lies on the surface, above the tint: the room in front of the screen, a cool white,
		// brighter on the side toward the light, as the rim light falls. toward is 0.5 on the flat top, where n is 0.
		float toward = 0.5f + 0.5f * dot(n, L);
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
	// The light the bubbles, the cracks, the ribs, the rings and the film catch stays as bright as the rim light, whatever
	// the tint and readability do.
	rimLight += (bubbleLight + crackLight + ribLight + fresnelLight + moltenLight) * saturate(background.a);
	pane.backdrop.rgb += rimLight * saturate(pane.backdrop.a);
}

#endif // BLUR_COMMON_HLSLI
