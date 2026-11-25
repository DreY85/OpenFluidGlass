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
// 10 Waves, 11 Frosted, 12 Bubbles, 13 Kaleidoscope, 14 Kaleidoscope with 12 large slices.
// Reeded and the shapes from Prism on keep the Squircle edge and add a pattern over the whole glass.
int LgProfile()
{
	return (int)(fgRim.w + 0.5f);
}
// Bevel, Lens, Concave and Fresnel run their curve from the outline to the middle line instead of across the bezel.
bool LgWhole(int profile)
{
	return profile == 3 || profile == 4 || profile == 6 || profile == 8;
}

// Depth inside the glass outline, in pixels; zero on the outline.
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
	float2 halfSize = (fgRect.zw - fgRect.xy) * 0.5f;
	float shortHalf = min(halfSize.x, halfSize.y);
	float r = min(fgTex.z, shortHalf);
	float2 offset = abs(p - (fgRect.xy + fgRect.zw) * 0.5f);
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

// Sideways shift in pixels for each channel, where n is the downhill direction on the glass, N the surface normal and
// depth how far the light travels through glass and gap. Dispersion bends red less and blue more.
void LgShift(float2 n, float2 N, float depth, out float2 pg, out float2 pr, out float2 pb)
{
	float ior = fgOptics.x;
	pg = -n * LgLateral(N, 1.0f / ior, depth) * fgOptics.w;
	pr = -n * LgLateral(N, 1.0f / max(ior - fgLook.x, 1.0001f), depth) * fgOptics.w;
	pb = -n * LgLateral(N, 1.0f / (ior + fgLook.x), depth) * fgOptics.w;
	// Only the redrawn region plus the blur expansion holds current pixels, so the shift stays inside it.
	pg = clamp(pg, -fgLimit.x, fgLimit.x);
	pr = clamp(pr, -fgLimit.x, fgLimit.x);
	pb = clamp(pb, -fgLimit.x, fgLimit.x);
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
	float4 sum = LgBlurAt(input, shift * fgTex.xy);
	float weight = 1.0f;
	[unroll] for (int i = 0; i < 6; ++i)
	{
		float r = sqrt((i + 0.5f) / 6.0f);
		float a = angle + i * 2.39996323f;
		float w = exp(-2.0f * r * r);
		sum += LgBlurAt(input, (shift + float2(cos(a), sin(a)) * r * LgFrostRadius) * fgTex.xy) * w;
		weight += w;
	}
	return sum / weight;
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
		float2 s = clamp(pg - 2.8f * b.o * b.r, -fgLimit.x, fgLimit.x);
		color = texture1.SampleLevel(sampler0, (p + s) * fgFull.xy, 0.0f);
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

// Only the file-view layout determines where the ordinary material yields to clear glass.
// Bezel width changes the optics of both materials, never the size of the empty space.
float LgPaneWeight(float2 p)
{
	float weight = 0.0f;
	[branch] if (fgLimit.w > 0.5f && all(fgClearPane.zw > fgClearPane.xy))
	{
		float2 extent = fgRect.zw - fgRect.xy;
		float2 start = fgRect.xy + fgClearPane.xy * extent;
		float2 end = fgRect.xy + fgClearPane.zw * extent;
		float side = min(p.x - start.x, end.x - p.x);
		float rowFade = clamp(extent.y * 0.14f, 32.0f, 96.0f);
		float edgeFade = clamp(extent.y * 0.065f, 16.0f, 48.0f);
		weight = smoothstep(0.0f, rowFade, p.y - start.y)
			* smoothstep(0.0f, edgeFade, side)
			* smoothstep(0.0f, edgeFade, end.y - p.y);
	}
	return weight;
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

	float2 p = input.pos.xy;
	// The bezel ends on the flat top at the latest where the glass is deepest. A wider bezel than
	// half of a short glass (a 48 px pill) left a slope at the middle, whose normal flips there,
	// so the refraction tore along a line at half height.
	float2 halfSize = (fgRect.zw - fgRect.xy) * 0.5f;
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
	float rise = profile == 3 ? fgOptics.z * span / bezel : fgOptics.z;
	float2 center = (fgRect.xy + fgRect.zw) * 0.5f;
	// Past the curve the glass is flat: the normal points straight up, nothing refracts and the rim catches no light.
	// Those are the values the optics below produce there, so skipping them leaves every output bit unchanged.
	float2 n = 0, N = float2(0.0f, 1.0f), pg = 0, pr = 0, pb = 0;
	float rimWeight = 1.0f;
	[branch] if (profile == 7)
	{
		// Cylinder: one glass rod along the long side of the glass, curved only across the short side. Near its sides
		// the rod turns steep and squeezes the backdrop, as a real one does. The steepest part is capped at 84 degrees.
		bool alongX = halfSize.y <= halfSize.x;
		float s = clamp((alongX ? p.y - center.y : p.x - center.x) / shortHalf, -0.995f, 0.995f);
		float h = sqrt(1.0f - s * s);
		float slope = fgOptics.z / shortHalf * abs(s) / h;
		n = alongX ? float2(0.0f, sign(s)) : float2(sign(s), 0.0f);
		N = normalize(float2(-slope, 1.0f));
		LgShift(n, N, fgOptics.z * h + fgLook.w, pg, pr, pb);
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
			// Fresnel: the lens folded into rings 40 px wide. Each ring keeps the lens slope but drops back to the base,
			// so the glass stays thin and every ring ends in a sharp step.
			depth = slope * 40.0f * frac(-d / 40.0f) + fgLook.w;
		}
		LgShift(n, N, depth, pg, pr, pb);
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
		pg = clamp(pg + qg, -fgLimit.x, fgLimit.x);
		pr = clamp(pr + qr, -fgLimit.x, fgLimit.x);
		pb = clamp(pb + qb, -fgLimit.x, fgLimit.x);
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
		pg = clamp(pg + shift, -fgLimit.x, fgLimit.x);
		pr = clamp(pr + shift, -fgLimit.x, fgLimit.x);
		pb = clamp(pb + shift, -fgLimit.x, fgLimit.x);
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
		pg = clamp(pg, -fgLimit.x, fgLimit.x) + shift;
		pr = clamp(pr, -fgLimit.x, fgLimit.x) + shift;
		pb = clamp(pb, -fgLimit.x, fgLimit.x) + shift;
	}
	// Frosted: a fine crinkled relief over the whole glass, bezel included. It bends the backdrop a little and catches
	// the light in small sparkles, and LgFrostAt blurs the backdrop so wide that only its colour comes through.
	// frost is the relief's slope, scaled so 1 is the steepest 1% of the grains.
	float2 frost = 0;
	[branch] if (profile == 11)
	{
		float2 q = p - fgRect.xy;
		frost = float2(LgFrostHeight(q + float2(1.0f, 0.0f)) - LgFrostHeight(q - float2(1.0f, 0.0f)),
			LgFrostHeight(q + float2(0.0f, 1.0f)) - LgFrostHeight(q - float2(0.0f, 1.0f))) * (0.5f / 0.6055f);
		float reach = max(fgLimit.x - LgFrostRadius, 0.0f);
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
		pane.backdrop = texture1.SampleLevel(sampler0, (p + pg) * fgFull.xy, 0.0f);
		[branch] if (split)
		{
			pane.backdrop.r = texture1.SampleLevel(sampler0, (p + pr) * fgFull.xy, 0.0f).r;
			pane.backdrop.b = texture1.SampleLevel(sampler0, (p + pb) * fgFull.xy, 0.0f).b;
		}
		pane.amount = paneWeight * saturate(pane.backdrop.a);
	}
	[branch] if (profile == 11)
	{
		background = LgFrostAt(input, pg, LgHash(int2(p - fgRect.xy), 9u) * 6.2831853f);
	}
	else
	{
		background = LgBlurAt(input, pg * fgTex.xy);
	}
	[branch] if (split)
	{
		background.r = LgBlurAt(input, pr * fgTex.xy).r;
		background.b = LgBlurAt(input, pb * fgTex.xy).b;
	}
	// Keep the broad backdrop colour for the shadow lift before mixing in sharp detail.
	float3 neighborhood = background.rgb;
	if (fgFull.z > 0.0f && profile != 11)
	{
		float2 uv = p * fgFull.xy;
		float3 sharp = LgSharpAt(uv + pg * fgFull.xy).rgb;
		[branch] if (split)
		{
			sharp.r = LgSharpAt(uv + pr * fgFull.xy).r;
			sharp.b = LgSharpAt(uv + pb * fgFull.xy).b;
		}
		background.rgb = lerp(background.rgb, sharp, fgFull.z);
	}

	// Bubbles: three layers of air bubbles inside the glass, back to front. The deep ones are small and out of focus,
	// so they only darken the glass a little in soft dots. The middle ones are a dense set of small sharp lenses. The
	// front ones are larger and sit at the surface, each with a soft shadow cast away from the light.
	// A front bubble shows the backdrop up to 2.8 radii away, so GetFluidGlassReach raises the reach to 80 px.
	float bubbleLight = 0.0f;
	[branch] if (profile == 12)
	{
		float2 q = p - fgRect.xy;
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

	// Rim light: how steep the bezel is and how much it faces the light.
	// The opposite edge catches a weaker reflection, like light leaving through the far side.
	float2 L = float2(cos(fgRim.z), sin(fgRim.z));
	// A rounded corner is the only place whose normal can face a diagonal light head-on, which made it a
	// hot spot. Cap the facing at what the best lit straight side gets, so the corner matches the sides.
	float sideFacing = max(abs(L.x), abs(L.y));
	// On the two corners side-on to the light the normal turns from the lit face to the far face. A low focus
	// (an exponent near 0.1) makes both terms jump there, so the corner showed a hard diagonal line. Near that
	// turn the lit and the far reflection now blend smoothly. Past it, both read what they did before.
	const float turn = 0.25f;
	float toLight = dot(n, L);
	float litFace = pow(clamp(max(toLight, turn), 0.0f, sideFacing), fgRim.y);
	float farFace = 0.4f * pow(clamp(max(-toLight, turn), 0.0f, sideFacing), fgRim.y);
	float facing = lerp(farFace, litFace, smoothstep(-turn, turn, toLight));
	rimLight = ((1.0f - N.y) * facing * fgRim.x * rimWeight).xxx;
	[branch] if (conv[0].w > 0.5f)
	{
		// The existing refracted sample carries the local backdrop colour.
		float peak = max(neighborhood.r, max(neighborhood.g, neighborhood.b));
		float low = min(neighborhood.r, min(neighborhood.g, neighborhood.b));
		float intensity = smoothstep(0.035f, 0.38f, peak - low);
		float lip = 1.0f - smoothstep(0.25f, min(3.5f, bezel), -d);
		rimLight += (neighborhood / max(peak, 0.1f)) * (0.38f * intensity * lip * saturate(background.a));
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
	// The light the bubbles catch stays as bright as the rim light, whatever the tint and readability do.
	rimLight += bubbleLight * saturate(background.a);
	pane.backdrop.rgb += rimLight * saturate(pane.backdrop.a);
}

#endif // BLUR_COMMON_HLSLI
