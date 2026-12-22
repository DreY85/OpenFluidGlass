// Physical-pixel geometry, premultiplied source, pixel-aligned native end poses.
//   layer 1 (Fold):        Liquid Glass Droplet Minimize (0->1) & Restore (1->0) diving to/from taskbar anchor
//   layer 2 (Seam):        Chromatic Prism Sweep Close (0->1) from top-right X button with Snell RGB dispersion + optical bokeh melt
//   layer 8 (DropletOpen): Chromatic Prism Sweep Open (0->1) crystallizing window out of optical bokeh over live backdrop
//   layer 3 & 7 (Lens):    Start Menu elliptical lens
//   layer 4..6 (Dock*):    Taskbar liquid wave
cbuffer Motion : register(b0)
{
	float4 rect; // origin and extent (physical pixels relative to overlay bounds)
	float2 viewport; float2 anchor;
	float t; uint layer; float scale; uint grid;
	uint compositionAlpha;
};
Texture2D surface : register(t0);
Texture2D backdrop : register(t1);
SamplerState linearClamp : register(s0);
static const float pi = 3.14159265;
float bell(float x) { return exp(-x*x); }
float ease(float x) { return smoothstep(0,1,x); }
struct Vertex { float4 pos : SV_Position; float2 uv : TEXCOORD0; float2 local : TEXCOORD1; };

Vertex VS(uint id : SV_VertexID)
{
	uint columns=grid & 65535, rows=grid >> 16;
	float2 uv = float2(id % (columns+1), id / (columns+1)) / float2(columns,rows);
	float2 p = rect.xy + uv*rect.zw;
	float2 source = uv;
	if (layer==1 || layer==2 || layer==8 || (layer>=9 && layer<=56))
	{
		// Full-viewport quad so both Liquid Glass Droplet and Chromatic Prism Sweep render with subpixel precision anywhere inside bounds.
		p = uv * viewport;
		source = uv;
	}
	else if (layer>=4 && layer<=6)
	{
		float dx=(p.x-anchor.x)/scale;
		float shift;
		if (layer==4)
		{
			float pressure=ease(t/.36)*(1-ease((t-.39)/.41));
			float wave=ease((t-.38)/.18)*(1-ease((t-.76)/.24));
			shift=10*bell(dx/30)*pressure-4*bell((abs(dx)-9-170*max(0,t-.38))/13)*wave;
		}
		else if (layer==5)
			shift=-8*bell((abs(dx)-5-124*t)/14)*sin(pi*t);
		else
			shift=(-9*bell(dx/26)-4*bell((dx-8-140*t)/19))*sin(pi*t);
		float ends=smoothstep(0,12*scale,min(uv.x,1-uv.x)*rect.z);
		p.y+=shift*min(scale,rect.w/34)*pow(saturate(1-uv.y/.45),2)*ends;
	}
	Vertex v;
	v.pos=float4(2*p.x/viewport.x-1,1-2*p.y/viewport.y,0,1);
	v.uv=source; v.local=uv; return v;
}

// Overflow-proof superellipse p-norm distance (1.0 on boundary).
float SuperellipseR(float2 n, float expN)
{
	float2 an = abs(n);
	float m = max(an.x, an.y);
	if (m <= 1e-5) return 0.0;
	float2 q = an / m;
	return m * pow(pow(max(q.x, 0.0), expN) + pow(max(q.y, 0.0), expN), 1.0 / expN);
}

// Shared optical liquid-glass droplet renderer (premultiplied RGBA output).
float4 RenderGlassDroplet(
	float2 px, float2 c, float2 hs, float expN, float lensAmt, float rimEnv,
	float alphaMult, float specBoost, float diveVel, bool hasBackdrop, float2 bgUV)
{
	if (alphaMult <= 0.002 || hs.x < 1.5 || hs.y < 1.5) return float4(0, 0, 0, 0);
	float2 n = (px - c) / hs;
	if (diveVel > 0.01)
	{
		float tail = saturate(-n.y);
		n.x *= 1.0 + 0.22 * diveVel * tail * tail;
	}
	float r_se = SuperellipseR(n, expN);
	float pxScale = min(hs.x, hs.y);
	float edgePx = (1.0 - r_se) * pxScale;
	float bodyAlpha = saturate(edgePx + 0.5) * alphaMult;
	float outerGlow = exp(-max(r_se - 1.0, 0.0) * 5.8) * step(1.0, r_se) * 0.22 * lensAmt * alphaMult;

	float3 outRgb = float3(0.55, 0.74, 1.0) * outerGlow;
	float  outA   = outerGlow;

	if (bodyAlpha > 0.001)
	{
		float rc = saturate(r_se);
		float zSphere = sqrt(max(1.0 - rc * rc, 0.01));
		float bend = 1.0 - (0.42 * lensAmt) * (1.0 - zSphere);
		float2 suv = 0.5 + 0.5 * n * bend;

		// Snell chromatic RGB dispersion strongest near the curved glass bevel
		float disp = (0.042 * lensAmt + 0.016 * rimEnv) * pow(rc, 2.1);
		float2 duv = -n * disp;
		float4 cG = surface.SampleLevel(linearClamp, suv, 0);
		float  cR = surface.SampleLevel(linearClamp, suv - duv * 0.26, 0).r;
		float  cB = surface.SampleLevel(linearClamp, suv + duv * 0.34, 0).b;
		float3 col = float3(cR, cG.g, cB);
		float  srcA = cG.a;

		// When a live backdrop is bound (Open), refract background light through the curved glass rim
		if (hasBackdrop && lensAmt > 0.01)
		{
			float2 bgShift = -n * (14.0 * scale * lensAmt * rc) / viewport;
			float3 bgRefract = backdrop.SampleLevel(linearClamp, saturate(bgUV + bgShift), 0).rgb;
			float glassMix = 0.28 * lensAmt * rc * rc;
			col = lerp(col, bgRefract * srcA, glassMix);
		}

		float fresnel = pow(max(1.0 - zSphere, 0.0), 2.2) * (0.30 + 0.70 * lensAmt);
		float rimCore = bell((edgePx - 1.4 * scale) / (1.9 * scale)) * rimEnv;
		float rimHalo = bell((edgePx - 3.6 * scale) / (6.2 * scale)) * rimEnv;

		// Curved top-left specular reflection + subtle bottom caustic bounce inside crystal sphere
		float2 sp = float2((n.x + 0.35) / 0.34, (n.y + 0.37) / 0.20);
		float spec = exp(-dot(sp, sp) * 2.2) * lensAmt * 0.72 * specBoost;
		float2 ca = float2((n.x - 0.18) / 0.45, (n.y - 0.52) / 0.22);
		float caustic = exp(-dot(ca, ca) * 2.0) * lensAmt * 0.34 * specBoost;

		float3 addLight = rimHalo * float3(0.46, 0.66, 1.0) * 0.44
			+ (rimCore + fresnel * 0.46) * float3(0.90, 0.96, 1.0) * (0.72 * specBoost)
			+ spec * float3(0.97, 0.99, 1.0)
			+ caustic * float3(0.65, 0.86, 1.0);

		col = saturate(col + addLight * srcA);
		outRgb = col * bodyAlpha + outRgb * (1.0 - srcA * bodyAlpha);
		outA   = saturate(srcA * bodyAlpha + outA * (1.0 - srcA * bodyAlpha));
	}
	return float4(outRgb, outA);
}

// Translucent optical glass shockwave ring (for Droplet Close pop & Open initiation).
float4 RenderOpticalRing(float2 px, float2 c, float ringR, float ringW, float intensity)
{
	if (intensity <= 0.004 || ringR < 2.0) return float4(0, 0, 0, 0);
	float dist = length(px - c);
	float s1 = (dist - ringR) / max(ringW, 1.0);
	float band1 = exp(-s1 * s1);
	float s2 = (dist - ringR * 0.68) / max(ringW * 0.75, 1.0);
	float band2 = exp(-s2 * s2) * 0.38;
	float core = bell((dist - ringR) / max(ringW * 0.38, 1.0));

	float3 rgb = (band1 * float3(0.46, 0.70, 1.0) * 0.50
		+ core * float3(0.94, 0.98, 1.0) * 0.90
		+ band2 * float3(0.65, 0.82, 1.0) * 0.34) * intensity;
	float a = saturate((band1 * 0.44 + core * 0.85 + band2 * 0.24) * intensity);
	return float4(rgb, a);
}

// Chromatic RGB sample of `surface` along dispersion vector `dUV` (Snell dispersion: R < G < B).
float4 SamplePrismChromatic(float2 uv, float2 dUV)
{
	float4 g = surface.SampleLevel(linearClamp, uv, 0);
	float  r = surface.SampleLevel(linearClamp, uv - dUV * 0.25, 0).r;
	float  b = surface.SampleLevel(linearClamp, uv + dUV * 0.32, 0).b;
	return float4(r, g.g, b, g.a);
}

// Shared "Unda de Prisma & Dispersie Optica" (Chromatic Prism Sweep) renderer.
// tWave = 0: 100% crisp intact window; tWave = 1: completely dissolved behind the prism wavefront.
// Originates from top-right X close button (0.97, 0.05) and sweeps diagonally to bottom-left.
float4 RenderPrismSweep(float2 px, float tWave)
{
	// Smooth 1 px clip to window rect so outer overlay margin never smears clamped edge texels.
	float2 inMin = saturate((px - rect.xy) + 0.5);
	float2 inMax = saturate((rect.xy + rect.zw - px) + 0.5);
	float rectMask = min(min(inMin.x, inMin.y), min(inMax.x, inMax.y));
	if (rectMask <= 0.001) return float4(0, 0, 0, 0);

	float2 u0 = (px - rect.xy) / max(rect.zw, float2(1.0, 1.0));
	float aspect = rect.z / max(rect.w, 1.0);
	float invAspect = 1.0 / max(aspect, 0.25);

	// Aspect-corrected radial distance from X close button (u=0.97, v=0.05) to bottom-left corner (0, 1).
	float2 dBtn = float2((u0.x - 0.97) * aspect, u0.y - 0.05);
	float dist = length(dBtn);
	float maxDist = length(float2(0.97 * aspect, 0.95));
	float distN = dist / max(maxDist, 1e-4);
	float2 dir = dBtn / max(dist, 1e-4);

	// Wavefront sweeps smoothly from -0.06 to 1.24.
	// s > 0: intact ahead of wave; s ~ 0: refracting prism crest; s < 0: melting optical bokeh wake.
	float front = -0.06 + 1.30 * smoothstep(0.0, 1.0, saturate(tWave));
	float s = distN - front;
	const float widthFront = 0.13;
	const float widthWake  = 0.18;

	float alpha = smoothstep(-widthWake, 0.03, s) * rectMask;
	if (alpha <= 0.002) return float4(0, 0, 0, 0);

	// Cylindrical glass lens compression ridge along the wavefront.
	float ridge = bell((s + 0.01) / (widthFront * 0.65));
	float bendAmt = 0.055 * ridge * (1.0 - 0.25 * tWave);
	float2 uvBent = u0 - float2(dir.x * invAspect, dir.y) * bendAmt;

	// Optical Snell chromatic dispersion across the prism wavefront.
	float dispAmt = 0.075 * ridge;
	float2 dUV = -float2(dir.x * invAspect, dir.y) * dispAmt;

	float4 sharp = SamplePrismChromatic(uvBent, dUV);
	float3 col = sharp.rgb;
	float  srcA = sharp.a;

	// Behind the prism crest (s < 0), melt smoothly into soft 8-tap optical bokeh with enhanced RGB spread.
	float melt = smoothstep(-0.02, widthWake * 0.85, -s);
	[branch] if (melt > 0.01)
	{
		float2 blurRad = (8.5 * scale * melt) / max(rect.zw, float2(1.0, 1.0));
		static const float2 kBokeh[8] = {
			float2( 1.000,  0.000), float2( 0.707,  0.707),
			float2( 0.000,  1.000), float2(-0.707,  0.707),
			float2(-1.000,  0.000), float2(-0.707, -0.707),
			float2( 0.000, -1.000), float2( 0.707, -0.707),
		};
		float4 acc = SamplePrismChromatic(uvBent, dUV * 1.35);
		[unroll] for (int i = 0; i < 8; ++i)
		{
			float rScale = (i & 1) ? 0.58 : 1.0;
			acc += SamplePrismChromatic(uvBent + kBokeh[i] * blurRad * rScale, dUV * 1.35);
		}
		acc /= 9.0;
		col = lerp(col, acc.rgb, melt);
		srcA = lerp(srcA, acc.a, melt * 0.5);
	}

	// Tri-band prismatic spectral sheen along the crest (cyan-white core + azure tail + warm amber leading edge).
	float core     = bell((s - 0.005) / 0.022);
	float blueEdge = bell((s + 0.025) / 0.038);
	float warmEdge = bell((s - 0.032) / 0.032);
	float fadeEnd  = pow(max(sin(pi * saturate(tWave)), 0.0), 0.55);

	// Subtle caustic sparkle glints riding inside the refracting prism ridge.
	float2 lp = (px - rect.xy) / max(scale, 0.5);
	float shimmer = 0.5 + 0.5 * sin(lp.x * 0.18 + lp.y * 0.14 - tWave * 14.0) * cos(lp.x * 0.11 - lp.y * 0.21 + tWave * 9.0);
	float glint = pow(saturate(shimmer), 6.0) * ridge * 0.45;

	float3 sheen = (core * float3(0.92, 0.97, 1.00) * 0.85
		+ blueEdge * float3(0.45, 0.68, 1.00) * 0.58
		+ warmEdge * float3(1.00, 0.72, 0.52) * 0.32
		+ glint    * float3(0.85, 0.94, 1.00)) * fadeEnd;

	col = saturate(col + sheen * srcA);
	return float4(col * alpha, srcA * alpha);
}

// ---- STYLE 2: Cracked Glass Shatter (layers 12 = Fold, 13 = Close, 14 = Open) ----

float CrackHash(int2 p, uint seed)
{
	uint h = (uint(p.x + 17) * 374761393u) ^ (uint(p.y + 31) * 668265263u) ^ (seed * 1442695041u);
	h = (h ^ (h >> 13)) * 1274126177u;
	h ^= (h >> 16);
	return float(h & 0x00FFFFFFu) * (1.0 / 16777216.0);
}

float2 ShardSeedUV(int2 id)
{
	float2 jitter = float2(CrackHash(id, 1u), CrackHash(id, 2u));
	return (float2(id) + 0.22 + 0.56 * jitter) / float2(5.0, 4.0);
}

float EvalShardPolygon(int2 id, float2 pRest, float2 winSize, out float crackDist, out float2 edgeN)
{
	float2 hs = 0.5 * winSize;
	float cr = min(8.0 * scale, min(hs.x, hs.y));
	float2 rq = abs(pRest - hs) - hs + cr;
	float winSdf = -(length(max(rq, 0.0)) + min(max(rq.x, rq.y), 0.0) - cr);

	float edgePx = winSdf;
	crackDist = 1e5;
	edgeN = float2(0.0, -1.0);
	if (edgePx < -1.5) return edgePx;

	float2 sK = ShardSeedUV(id) * winSize;
	int idA = id.y * 5 + id.x;

	[unroll] for (int dy = -1; dy <= 1; ++dy)
	{
		[unroll] for (int dx = -1; dx <= 1; ++dx)
		{
			if (dx == 0 && dy == 0) continue;
			int2 nb = id + int2(dx, dy);
			if (nb.x < 0 || nb.x >= 5 || nb.y < 0 || nb.y >= 4) continue;

			float2 sN = ShardSeedUV(nb) * winSize;
			float2 diff = sN - sK;
			float len = max(length(diff), 1e-4);
			float2 nOut = diff / len;
			float2 mid = 0.5 * (sK + sN);

			int idB = nb.y * 5 + nb.x;
			float signAB = (idA < idB) ? 1.0 : -1.0;
			float2 nCanon = nOut * signAB;
			float2 tCanon = float2(-nCanon.y, nCanon.x);
			float along = dot(pRest - mid, tCanon) / max(scale, 0.5);
			float phaseAB = CrackHash(int2(min(idA, idB), max(idA, idB)), 9u) * 6.2831853;
			float jag = signAB * (1.75 * sin(along * 0.092 + phaseAB) + 0.85 * sin(along * 0.22 - phaseAB * 1.7)) * scale;

			float dCrack = dot(mid - pRest, nOut) + jag;
			if (dCrack < crackDist) crackDist = dCrack;
			if (dCrack < edgePx) { edgePx = dCrack; edgeN = -nOut; }
		}
	}
	return edgePx;
}

float4 ShadeGlassShardOverlay(int2 id, float2 pRest, float2 winSize, float edgePx, float crackDist, float2 edgeN,
	float crackVis, float detachAmt, float weldFlash, float rotAngle)
{
	float2 sK = ShardSeedUV(id) * winSize;
	float h1 = CrackHash(id, 11u);
	float h2 = CrackHash(id, 12u);

	float2 tiltDir = float2(cos(h1 * 6.2831853), sin(h1 * 6.2831853));
	float2 tiltShift = tiltDir * ((2.6 + 2.8 * h2) * scale * saturate(crackVis * 0.65 + detachAmt)) / max(winSize, float2(1.0, 1.0));
	float2 uv = saturate(pRest / max(winSize, float2(1.0, 1.0)) + tiltShift);

	float edgeFactor = exp(-max(edgePx, 0.0) / max(4.8 * scale, 1.0));
	float dispAmt = (0.010 + 0.022 * detachAmt) * edgeFactor * crackVis;
	float4 sampleC = SamplePrismChromatic(uv, edgeN * dispAmt);
	float3 col = sampleC.rgb;
	float srcA = sampleC.a;

	float cs = cos(rotAngle), sn = sin(rotAngle);
	float2 worldN = float2(edgeN.x * cs - edgeN.y * sn, edgeN.x * sn + edgeN.y * cs);
	float litEdge = 0.34 + 0.66 * saturate(dot(worldN, float2(-0.62, -0.78)) * 0.5 + 0.5);

	float activeDist = lerp(crackDist, edgePx, saturate(detachAmt * 2.5));
	float bevelCore  = bell((activeDist - 0.85 * scale) / max(1.25 * scale, 0.5)) * crackVis;
	float bevelGlass = bell((activeDist - 2.60 * scale) / max(3.60 * scale, 1.0)) * crackVis;
	float weldGlow   = bell((crackDist  - 0.60 * scale) / max(2.20 * scale, 0.8)) * weldFlash;

	float diag = dot((pRest - sK) / max(min(winSize.x, winSize.y) * 0.22, 1.0), float2(0.72, 0.69));
	float faceSweep = bell((diag - (detachAmt * 1.9 - 0.55 + (h2 - 0.5) * 0.6)) / 0.42) * detachAmt * (0.26 + 0.24 * h1);

	float3 emeraldEdge = float3(0.46, 0.95, 0.79);
	float3 crystalWhite = float3(0.95, 0.99, 1.00);
	float3 addLight = bevelGlass * emeraldEdge * (0.52 * litEdge)
		+ bevelCore * crystalWhite * (0.95 * litEdge)
		+ weldGlow * lerp(emeraldEdge, crystalWhite, 0.68) * 1.15
		+ faceSweep * float3(0.86, 0.96, 1.00);

	return float4(saturate(col + addLight * srcA), srcA);
}

float RoundRectSdfOverlay(float2 pLocal, float2 hs, float r)
{
	float2 q = abs(pLocal - hs) - hs + r;
	return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;
}

void SampleBirefringentOverlay(float2 px, float ft, float chOffset, bool isOpen, bool isFold,
	out float4 rgba, out float rim)
{
	float2 ws = max(rect.zw, float2(1.0, 1.0));
	float2 hs = 0.5 * ws;
	float2 c0 = rect.xy + hs;
	float p = saturate(ft + chOffset * 0.085 * sin(pi * saturate(ft)));
	float2 center = c0;
	float2 sc = float2(1.0, 1.0);
	float rot = 0.0;
	if (isFold)
	{
		float dp = smoothstep(0.06, 0.94, p);
		float arc = sin(pi * dp);
		center.x = lerp(c0.x, anchor.x, pow(max(dp, 0.0), 1.25)) + chOffset * 42.0 * scale * arc;
		center.y = lerp(c0.y, anchor.y, pow(max(dp, 0.0), 1.55)) - (20.0 + chOffset * 10.0) * scale * arc;
		sc = lerp(float2(1.0, 1.0), float2(0.08, 0.14), pow(max(dp, 0.0), 1.35)) * float2(1.0 - 0.12 * arc, 1.0 + 0.18 * arc);
		rot = chOffset * 0.12 * arc;
	}
	else
	{
		float sp = smoothstep(0.0, 0.92, p);
		float env = sin(pi * sp);
		float maxShiftX = isOpen ? min(30.0 * scale, ws.x * 0.10) : 52.0 * scale;
		float maxShiftY = isOpen ? min(10.0 * scale, ws.y * 0.05) : 16.0 * scale;
		center += float2(chOffset * maxShiftX * env, (isOpen ? 8.0 * scale : -14.0 * scale) * sp + chOffset * maxShiftY * env);
		float sVal = lerp(1.0, isOpen ? 0.68 : 0.74, pow(max(sp, 0.0), 1.25));
		sc = float2(sVal, sVal);
		rot = chOffset * (isOpen ? 0.045 : 0.065) * env;
	}
	float2 d = px - center;
	float cs = cos(-rot), sn = sin(-rot);
	float2 q = float2(d.x * cs - d.y * sn, d.x * sn + d.y * cs) / max(sc, float2(0.02, 0.02));
	float2 pLocal = q + hs;
	float cr = min(8.0 * scale, min(hs.x, hs.y));
	float sdf = RoundRectSdfOverlay(pLocal, hs, cr);
	float alpha = saturate(0.5 - sdf * min(sc.x, sc.y)) * (1.0 - smoothstep(0.78, 0.98, p));
	rim = bell(abs(sdf + 1.2 * scale) / max(2.2 * scale, 1.0)) * alpha * sin(pi * p);
	if (alpha > 0.002)
	{
		float4 c = surface.SampleLevel(linearClamp, saturate(pLocal / ws), 0);
		rgba = float4(c.rgb * alpha, c.a * alpha);
	}
	else rgba = float4(0, 0, 0, 0);
}

#include "../Common/MotionLab.hlsli"

float4 CompositionColor(float4 color)
{
	// Start draws onto a transparent DirectComposition surface. Preserve
	// specular RGB while giving even the brightest highlights enough coverage.
	if (compositionAlpha != 0)
		color.a = max(color.a, max(color.r, max(color.g, color.b)));
	return color;
}

float4 PS(Vertex v) : SV_Target
{
	float2 px = v.pos.xy;
	float2 uv = v.uv;
	float2 local = v.local;
	float2 c0 = rect.xy + 0.5 * rect.zw;
	float2 hs0 = 0.5 * rect.zw;

	[branch] if (layer >= 27 && layer <= 56)
	{
		uint action = (layer - 27) % 3;
		bool opening = action == 2;
		return MotionLab::Render(7 + (layer - 27) / 3, px, rect, action == 0 || layer >= 51 ? anchor : c0, opening ? 1. - t : t, opening);
	}

	// ---- LAYER 1: Liquid Glass Droplet Minimize (0->1) & Restore (1->0) ----
	if (layer == 1)
	{
		float pMorph = smoothstep(0.0, 0.54, t);
		float pDive  = smoothstep(0.36, 0.92, t);
		float pSink  = smoothstep(0.76, 0.96, t);

		float2 c;
		c.x = lerp(c0.x, anchor.x, pow(max(pDive, 0.0), 1.35));
		c.y = lerp(c0.y, anchor.y, pow(max(pDive, 0.0), 1.65)) - 20.0 * scale * sin(pi * pDive) * (1.0 - pSink);

		float orbR = clamp(min(hs0.x, hs0.y) * 0.34, 34.0 * scale, 60.0 * scale);
		float diveVel = 4.0 * pDive * (1.0 - pDive);
		float stretchY = 1.0 + 0.32 * diveVel * (1.0 - 0.5 * pSink);
		float stretchX = rsqrt(stretchY);

		float2 hs = lerp(hs0, float2(orbR, orbR), pMorph) * (1.0 - 0.80 * pSink) * float2(stretchX, stretchY);
		float expN = 2.0 + 20.0 * pow(max(1.0 - pMorph, 0.0), 2.4);
		float alphaMult = 1.0 - smoothstep(0.84, 0.98, t);
		float rimEnv = sin(pi * min(t / 0.96, 1.0));
		return CompositionColor(RenderGlassDroplet(px, c, hs, expN, pMorph, rimEnv, alphaMult, 1.0, diveVel, false, local));
	}

	// ---- LAYER 2: Liquid Glass Droplet Close (0->1) — In-Place Condensation + Optical Ring ----
	if (layer == 2)
	{
		float pCond = smoothstep(0.0, 0.58, t);
		float pPop  = smoothstep(0.56, 0.76, t);
		float pRing = smoothstep(0.56, 1.00, t);

		float2 c = c0 + float2(26.0 * scale, -15.0 * scale) * pow(max(pCond, 0.0), 1.2);
		float orbR = clamp(min(hs0.x, hs0.y) * 0.24, 24.0 * scale, 42.0 * scale);
		float prePop = bell((t - 0.56) / 0.08) * 0.14;
		float2 hs = lerp(hs0, float2(orbR, orbR), pCond) * (1.0 + prePop) * (1.0 - 0.88 * pPop);
		float expN = 2.0 + 20.0 * pow(max(1.0 - pCond, 0.0), 2.3);

		float alphaDrop = 1.0 - smoothstep(0.62, 0.76, t);
		float rimEnv = pow(max(sin(pi * min(t / 0.76, 1.0)), 0.0), 0.75);
		float specBoost = 1.0 + 0.65 * bell((t - 0.58) / 0.10);

		float4 outC = float4(0, 0, 0, 0);
		if (t < 0.78)
			outC = RenderGlassDroplet(px, c, hs, expN, pCond, rimEnv, alphaDrop, specBoost, 0.0, false, local);

		if (t > 0.55)
		{
			float ringR = (20.0 + 96.0 * pow(max(pRing, 0.0), 0.75)) * scale;
			float ringW = (5.0 + 7.5 * pRing) * scale;
			float ringInt = smoothstep(0.55, 0.63, t) * (1.0 - smoothstep(0.66, 1.0, t));
			float4 ringC = RenderOpticalRing(px, c, ringR, ringW, ringInt);

			float popGlow = bell((t - 0.63) / 0.075);
			float dCore = length(px - c) / (11.5 * scale);
			float gVal = exp(-dCore * dCore) * popGlow * 0.85;
			ringC.rgb = saturate(ringC.rgb + float3(0.88, 0.96, 1.0) * gVal);
			ringC.a   = saturate(ringC.a + gVal * 0.85);

			outC.rgb = saturate(ringC.rgb + outC.rgb * (1.0 - ringC.a));
			outC.a   = saturate(ringC.a + outC.a * (1.0 - ringC.a));
		}
		return outC;
	}

	// ---- LAYER 8: Liquid Glass Droplet Open (0->1) — Bloom from Crystal Droplet over Backdrop ----
	if (layer == 8)
	{
		float pSeed  = smoothstep(0.0, 0.22, t);
		float pBloom = smoothstep(0.14, 0.86, t);
		float overshoot = 0.024 * sin(pi * smoothstep(0.55, 1.0, t));

		float2 c = c0 + float2(0.0, 12.0 * scale * (1.0 - pBloom));
		float seedR = (15.0 + 18.0 * pSeed) * scale;
		float2 hs = lerp(float2(seedR, seedR), hs0, pBloom) * (1.0 + overshoot);
		float expN = 2.0 + 20.0 * pow(max(pBloom, 0.0), 2.1);
		float lensAmt = 1.0 - smoothstep(0.28, 0.94, t);
		float alphaDrop = smoothstep(0.02, 0.18, t);
		float rimEnv = pow(max(sin(pi * saturate(t)), 0.0), 0.70);

		float3 bgCol = backdrop.SampleLevel(linearClamp, local, 0).rgb;
		if (t < 0.48)
		{
			float pr = smoothstep(0.0, 0.48, t);
			float ringR = (14.0 + 82.0 * pow(max(pr, 0.0), 0.8)) * scale;
			float ringW = (5.0 + 6.0 * pr) * scale;
			float ringInt = smoothstep(0.0, 0.12, t) * (1.0 - smoothstep(0.18, 0.48, t)) * 0.85;
			float2 dvec = px - c;
			float dist = length(dvec);
			float2 dir = dvec / max(dist, 1e-4);
			float s1 = (dist - ringR) / max(ringW, 1.0);
			float band1 = exp(-s1 * s1);
			float shift = band1 * (-s1) * 8.5 * scale * ringInt;
			float2 uvG = saturate(local + dir * shift / viewport);
			float2 uvR = saturate(local + dir * shift * 0.82 / viewport);
			float2 uvB = saturate(local + dir * shift * 1.24 / viewport);
			float3 refBg = float3(
				backdrop.SampleLevel(linearClamp, uvR, 0).r,
				backdrop.SampleLevel(linearClamp, uvG, 0).g,
				backdrop.SampleLevel(linearClamp, uvB, 0).b);
			bgCol = lerp(bgCol, refBg, saturate(band1 * ringInt * 1.4));
			float4 ringC = RenderOpticalRing(px, c, ringR, ringW, ringInt);
			bgCol = saturate(bgCol * (1.0 - ringC.a) + ringC.rgb);
		}

		float4 dropC = float4(0, 0, 0, 0);
		if (t > 0.01)
			dropC = RenderGlassDroplet(px, c, hs, expN, lensAmt, rimEnv, alphaDrop, 1.05, 0.0, true, local);

		float3 finalRgb = saturate(bgCol * (1.0 - dropC.a) + dropC.rgb);
		return float4(finalRgb, 1.0);
	}

	// ---- LAYER 9: Chromatic Prism Sweep Minimize (0->1) & Restore (1->0) ----
	if (layer == 9)
	{
		float pBot = smoothstep(0.0, 0.72, t);
		float pTop = smoothstep(0.16, 0.96, t);
		float yTop = lerp(rect.y, anchor.y, pTop);
		float yBot = lerp(rect.y + rect.w, anchor.y, pBot);
		float hCur = max(yBot - yTop, 1.0);
		float v = (px.y - yTop) / hCur;

		if (px.y < yTop - 2.0 || px.y > yBot + 2.0 || t >= 0.99) return float4(0, 0, 0, 0);

		float vc = saturate(v);
		float rowPull = smoothstep(0.0, 1.0, saturate(1.55 * t - 0.55 * (1.0 - vc)));
		float halfW = max(0.5 * rect.z * pow(max(1.0 - rowPull, 0.0), 1.15), 2.0);
		float midX = lerp(c0.x, anchor.x, pow(max(rowPull, 0.0), 1.10));

		float dx = px.x - midX;
		float u = 0.5 + dx / (2.0 * halfW);
		float edgeX = halfW - abs(dx);
		float edgeY = min(px.y - yTop, yBot - px.y);
		float edgePx = min(edgeX, edgeY);
		float bodyAlpha = saturate(edgePx + 0.5) * (1.0 - smoothstep(0.86, 0.98, t));

		float outerGlow = exp(-max(-edgePx, 0.0) / (6.0 * scale)) * step(edgePx, 0.0) * 0.24 * sin(pi * saturate(t));
		float4 outC = float4(float3(0.48, 0.72, 1.0) * outerGlow, outerGlow);

		if (bodyAlpha > 0.002)
		{
			float front = -0.08 + 1.32 * smoothstep(0.0, 0.94, t);
			float s = (1.0 - vc) - front;
			float waveEnv = sin(pi * saturate(t));
			float ridge = bell(s / 0.14) * waveEnv;

			float edgeFactor = saturate(abs(u - 0.5) * 2.0);
			float2 uvSample = float2(u, vc - 0.045 * ridge);
			float disp = (0.055 * ridge + 0.032 * rowPull * edgeFactor * waveEnv);
			float2 dUV = float2((u - 0.5) * 0.65 * disp, disp);

			float4 sharp = SamplePrismChromatic(uvSample, dUV);
			float3 col = sharp.rgb;
			float srcA = sharp.a;

			float melt = smoothstep(0.58, 1.0, rowPull) * 0.65;
			[branch] if (melt > 0.02)
			{
				float2 br = (6.0 * scale * melt) / max(rect.zw, float2(1.0, 1.0));
				float4 acc = sharp
					+ SamplePrismChromatic(uvSample + float2( br.x, 0), dUV * 1.25)
					+ SamplePrismChromatic(uvSample + float2(-br.x, 0), dUV * 1.25)
					+ SamplePrismChromatic(uvSample + float2(0,  br.y), dUV * 1.25)
					+ SamplePrismChromatic(uvSample + float2(0, -br.y), dUV * 1.25);
				col = lerp(col, acc.rgb * 0.2, melt);
				srcA = lerp(srcA, acc.a * 0.2, melt * 0.5);
			}

			float waveCore = bell((s - 0.005) / 0.028) * waveEnv;
			float waveBlue = bell((s + 0.032) / 0.048) * waveEnv;
			float waveWarm = bell((s - 0.038) / 0.038) * waveEnv;

			float rimCore = bell((edgePx - 1.2 * scale) / (1.8 * scale)) * waveEnv;
			float rimBlue = bell((edgePx - 3.6 * scale) / (5.5 * scale)) * waveEnv;
			float rimWarm = bell((edgePx - 2.2 * scale) / (2.6 * scale)) * waveEnv * saturate(u - 0.35);

			float2 lp = (px - rect.xy) / max(scale, 0.5);
			float shimmer = 0.5 + 0.5 * sin(lp.x * 0.16 + lp.y * 0.15 - t * 14.0) * cos(lp.x * 0.10 - lp.y * 0.19 + t * 9.0);
			float glint = pow(saturate(shimmer), 6.0) * (ridge + rimCore * 0.5) * 0.42;

			float3 sheen = max(waveCore, rimCore) * float3(0.92, 0.97, 1.00) * 0.84
				+ max(waveBlue, rimBlue) * float3(0.45, 0.68, 1.00) * 0.56
				+ max(waveWarm, rimWarm) * float3(1.00, 0.72, 0.52) * 0.32
				+ glint * float3(0.85, 0.94, 1.00);

			col = saturate(col + sheen * srcA);
			outC.rgb = col * bodyAlpha + outC.rgb * (1.0 - srcA * bodyAlpha);
			outC.a   = saturate(srcA * bodyAlpha + outC.a * (1.0 - srcA * bodyAlpha));
		}
		return CompositionColor(outC);
	}

	// ---- LAYER 10: Chromatic Prism Sweep Close (0->1) — Sweep from X button + Optical Bokeh Melt ----
	if (layer == 10)
	{
		return RenderPrismSweep(px, t);
	}

	// ---- LAYER 11: Chromatic Prism Sweep Open (0->1) — Reverse Prism Crystallization over Live Backdrop ----
	if (layer == 11)
	{
		float tWave = 1.0 - saturate(t);
		float3 bgCol = backdrop.SampleLevel(linearClamp, local, 0).rgb;

		float2 u0 = (px - rect.xy) / max(rect.zw, float2(1.0, 1.0));
		float aspect = rect.z / max(rect.w, 1.0);
		float2 dBtn = float2((u0.x - 0.97) * aspect, u0.y - 0.05);
		float dist = length(dBtn);
		float distN = dist / max(length(float2(0.97 * aspect, 0.95)), 1e-4);
		float2 dir = dBtn / max(dist, 1e-4);
		float front = -0.06 + 1.30 * smoothstep(0.0, 1.0, tWave);
		float s = distN - front;
		float2 inMin = saturate((px - rect.xy) + 0.5);
		float2 inMax = saturate((rect.xy + rect.zw - px) + 0.5);
		float rectMask = min(min(inMin.x, inMin.y), min(inMax.x, inMax.y));
		float bgRidge = bell((s + 0.01) / 0.085) * rectMask * sin(pi * saturate(t));
		if (bgRidge > 0.01)
		{
			float2 shift = dir * (10.0 * scale * bgRidge) / max(viewport, float2(1.0, 1.0));
			float3 refBg = float3(
				backdrop.SampleLevel(linearClamp, saturate(local - shift * 0.80), 0).r,
				backdrop.SampleLevel(linearClamp, saturate(local - shift), 0).g,
				backdrop.SampleLevel(linearClamp, saturate(local - shift * 1.25), 0).b);
			bgCol = lerp(bgCol, refBg, saturate(bgRidge * 0.85));
		}

		float4 prismC = RenderPrismSweep(px, tWave);
		float3 finalRgb = saturate(bgCol * (1.0 - prismC.a) + prismC.rgb);
		return float4(finalRgb, 1.0);
	}

	// ---- LAYER 12: Cracked Glass Minimize (0->1) & Restore (1->0) ----
	if (layer == 12)
	{
		float2 winSize = max(rect.zw, float2(1.0, 1.0));
		float baseCellR = 0.86 * length(winSize / float2(5.0, 4.0));
		float4 outC = float4(0, 0, 0, 0);
		float bestDepth = -1e9;
		bool hit = false;

		[loop] for (int r = 0; r < 4; ++r)
		{
			[loop] for (int c = 0; c < 5; ++c)
			{
				int2 id = int2(c, r);
				float2 seedUV = ShardSeedUV(id);
				float2 restPos = rect.xy + seedUV * winSize;
				float hDist = saturate(abs(restPos.x - anchor.x) / max(winSize.x, 1.0));
				float order = saturate(0.74 * (1.0 - seedUV.y) + 0.26 * hDist);

				float hRot = CrackHash(id, 5u);
				float hSw  = CrackHash(id, 7u);
				float hDep = CrackHash(id, 6u);

				float crackAmt = smoothstep(order * 0.16, order * 0.16 + 0.11, t);
				float dive = smoothstep(0.08 + order * 0.28, 0.68 + order * 0.28, t);
				float alpha = 1.0 - smoothstep(0.78, 0.98, dive);
				if (alpha <= 0.004) continue;

				float sc = lerp(1.0, 0.18, pow(max(dive, 0.0), 1.25));
				float arc = sin(pi * saturate(dive));
				float2 pos;
				pos.x = lerp(restPos.x, anchor.x, pow(max(dive, 0.0), 1.25)) + (hSw - 0.5) * 42.0 * scale * arc;
				pos.y = lerp(restPos.y, anchor.y, pow(max(dive, 0.0), 1.55)) - 20.0 * scale * arc;

				float maxR = baseCellR * sc + 6.0 * scale;
				float2 dpx = px - pos;
				if (dot(dpx, dpx) > maxR * maxR) continue;

				float depth = (1.0 - order) * 0.4 + hDep * 0.6;
				if (hit && depth < bestDepth) continue;

				float rot = (hRot - 0.5) * 1.15 * sin(pi * min(dive * 0.85, 1.0));
				float cs = cos(-rot), sn = sin(-rot);
				float2 localP = float2(dpx.x * cs - dpx.y * sn, dpx.x * sn + dpx.y * cs) / max(sc, 0.05);
				float2 pRest = seedUV * winSize + localP;

				float crackDist = 0.0;
				float2 edgeN = float2(0.0, -1.0);
				float edgePx = EvalShardPolygon(id, pRest, winSize, crackDist, edgeN);
				float cov = saturate(edgePx * sc + 0.5) * alpha;
				if (cov <= 0.004) continue;

				float weld = bell((t - (order * 0.16 + 0.07)) / 0.075) * 0.7;
				float4 sh = ShadeGlassShardOverlay(id, pRest, winSize, edgePx, crackDist, edgeN,
					saturate(crackAmt + dive + weld * 0.6), dive, weld, rot);
				outC = float4(sh.rgb * cov, sh.a * cov);
				bestDepth = depth;
				hit = true;
			}
		}
		return CompositionColor(outC);
	}

	// ---- LAYER 13: Cracked Glass Close (0->1) ----
	if (layer == 13)
	{
		float2 winSize = max(rect.zw, float2(1.0, 1.0));
		float aspect = winSize.x / winSize.y;
		float maxD = length(float2(0.94 * aspect, 0.94));
		float baseCellR = 0.86 * length(winSize / float2(5.0, 4.0));
		float4 outC = float4(0, 0, 0, 0);
		float bestDepth = -1e9;
		bool hit = false;

		[loop] for (int r = 0; r < 4; ++r)
		{
			[loop] for (int c = 0; c < 5; ++c)
			{
				int2 id = int2(c, r);
				float2 seedUV = ShardSeedUV(id);
				float2 restPos = rect.xy + seedUV * winSize;

				float2 dImp = float2((seedUV.x - 0.94) * aspect, seedUV.y - 0.06);
				float dist = length(dImp);
				float dN = dist / max(maxD, 1e-4);
				float2 dirOut = dist > 1e-4 ? (dImp / dist) : float2(-0.7, 0.7);
				dirOut.x /= max(aspect, 0.25);
				dirOut = normalize(dirOut + float2(-0.08, 0.12));

				float hSpd = CrackHash(id, 3u);
				float hGrv = CrackHash(id, 4u);
				float hRot = CrackHash(id, 5u);
				float hDep = CrackHash(id, 6u);

				float crackAmt = smoothstep(dN * 0.24, dN * 0.24 + 0.11, t);
				float fly = smoothstep(0.14 + dN * 0.24, 0.96, t);
				float alpha = 1.0 - smoothstep(0.64, 0.98, fly);
				if (alpha <= 0.004) continue;

				float sc = lerp(1.0, 0.50 + 0.14 * hSpd, fly * fly);
				float2 kick = dirOut * ((16.0 + 28.0 * hSpd) * scale * pow(max(fly, 0.0), 0.85));
				float2 grav = float2(0.0, (32.0 + 38.0 * hGrv) * scale * fly * fly);
				float2 pos = restPos + kick + grav;

				float maxR = baseCellR * sc + 6.0 * scale;
				float2 dpx = px - pos;
				if (dot(dpx, dpx) > maxR * maxR) continue;

				float depth = hDep + 0.15 * fly;
				if (hit && depth < bestDepth) continue;

				float rot = (hRot - 0.5) * 0.92 * pow(max(fly, 0.0), 1.15);
				float cs = cos(-rot), sn = sin(-rot);
				float2 localP = float2(dpx.x * cs - dpx.y * sn, dpx.x * sn + dpx.y * cs) / max(sc, 0.05);
				float2 pRest = seedUV * winSize + localP;

				float crackDist = 0.0;
				float2 edgeN = float2(0.0, -1.0);
				float edgePx = EvalShardPolygon(id, pRest, winSize, crackDist, edgeN);
				float cov = saturate(edgePx * sc + 0.5) * alpha;
				if (cov <= 0.004) continue;

				float crackFlash = bell((t - (dN * 0.24 + 0.08)) / 0.075) * 0.85;
				float4 sh = ShadeGlassShardOverlay(id, pRest, winSize, edgePx, crackDist, edgeN,
					saturate(crackAmt + fly), fly, crackFlash, rot);
				outC = float4(sh.rgb * cov, sh.a * cov);
				bestDepth = depth;
				hit = true;
			}
		}
		if (t < 0.28)
		{
			float2 impPx = rect.xy + float2(0.94, 0.06) * winSize;
			float impEnv = bell((t - 0.05) / 0.085);
			float dI = length(px - impPx) / max(22.0 * scale, 1.0);
			float glow = exp(-dI * dI) * impEnv * 0.72;
			outC.rgb = saturate(outC.rgb + float3(0.75, 0.98, 0.92) * glow);
			outC.a = saturate(outC.a + glow * 0.75);
		}
		return outC;
	}

	// ---- LAYER 14: Cracked Glass Open (0->1) over Live Backdrop ----
	if (layer == 14)
	{
		float2 winSize = max(rect.zw, float2(1.0, 1.0));
		float baseCellR = 0.86 * length(winSize / float2(5.0, 4.0));
		float3 bgCol = backdrop.SampleLevel(linearClamp, local, 0).rgb;
		float4 shC = float4(0, 0, 0, 0);
		float bestDepth = -1e9;
		bool hit = false;

		[loop] for (int r = 0; r < 4; ++r)
		{
			[loop] for (int c = 0; c < 5; ++c)
			{
				int2 id = int2(c, r);
				float2 seedUV = ShardSeedUV(id);
				float2 restPos = rect.xy + seedUV * winSize;
				float dC = length((seedUV - 0.5) * 2.0) * 0.707;
				float hRot = CrackHash(id, 5u);
				float hSw  = CrackHash(id, 7u);
				float hDep = CrackHash(id, 6u);

				float arrive = smoothstep(dC * 0.14, 0.58 + dC * 0.14, t);
				float inv = 1.0 - arrive;
				float alpha = smoothstep(0.02, 0.22, t);
				if (alpha <= 0.004) continue;

				float sc = lerp(0.46, 1.0, pow(max(arrive, 0.0), 0.75));
				float2 radial = restPos - c0;
				float2 tang = float2(-radial.y, radial.x) * (0.14 * (hSw - 0.5) * inv * inv);
				float2 pos = c0 + radial * lerp(0.48, 1.0, pow(max(arrive, 0.0), 0.85)) + tang;

				float maxR = baseCellR * sc + 6.0 * scale;
				float2 dpx = px - pos;
				if (dot(dpx, dpx) > maxR * maxR) continue;

				float depth = hDep + 0.15 * inv;
				if (hit && depth < bestDepth) continue;

				float rot = (hRot - 0.5) * 0.80 * inv * inv;
				float cs = cos(-rot), sn = sin(-rot);
				float2 localP = float2(dpx.x * cs - dpx.y * sn, dpx.x * sn + dpx.y * cs) / max(sc, 0.05);
				float2 pRest = seedUV * winSize + localP;

				float crackDist = 0.0;
				float2 edgeN = float2(0.0, -1.0);
				float edgePx = EvalShardPolygon(id, pRest, winSize, crackDist, edgeN);
				float cov = saturate(edgePx * sc + 0.5) * alpha;
				if (cov <= 0.004) continue;

				float weld = bell((t - (0.63 + dC * 0.11)) / 0.085);
				float crackVis = saturate(inv * 1.35 + weld * 0.90) * (1.0 - smoothstep(0.76, 0.88, t));
				float4 sh = ShadeGlassShardOverlay(id, pRest, winSize, edgePx, crackDist, edgeN,
					crackVis, inv, weld, rot);
				shC = float4(sh.rgb * cov, sh.a * cov);
				bestDepth = depth;
				hit = true;
			}
		}
		float3 finalRgb = hit ? saturate(bgCol * (1.0 - shC.a) + shC.rgb) : bgCol;
		return float4(finalRgb, 1.0);
	}

	// ---- LAYERS 15..17: Birefringent RGB Split (15 Fold, 16 Close, 17 Open) ----
	if (layer >= 15 && layer <= 17)
	{
		bool isOpen = (layer == 17);
		bool isFold = (layer == 15);
		float ft = isOpen ? (1.0 - saturate(t)) : saturate(t);
		float4 rC, gC, bC; float rR, gR, bR;
		SampleBirefringentOverlay(px, ft, -1.0, isOpen, isFold, rC, rR);
		SampleBirefringentOverlay(px, ft,  0.0, isOpen, isFold, gC, gR);
		SampleBirefringentOverlay(px, ft,  1.0, isOpen, isFold, bC, bR);
		float3 rimCol = float3(1.0, 0.26, 0.38) * rR * 0.95 + float3(0.24, 1.0, 0.78) * gR * 0.85 + float3(0.32, 0.58, 1.0) * bR * 0.95;
		if (isOpen)
		{
			float3 bg = backdrop.SampleLevel(linearClamp, local, 0).rgb;
			float3 col = float3(lerp(bg.r, rC.r, rC.a), lerp(bg.g, gC.g, gC.a), lerp(bg.b, bC.b, bC.a));
			float snap = bell((t - 0.82) / 0.065) * gC.a * 0.34;
			return float4(saturate(col + rimCol + snap * float3(0.92, 0.97, 1.0)), 1.0);
		}
		float outA = saturate(max(rC.a, max(gC.a, bC.a)) + max(rR, max(gR, bR)) * 0.65);
		return CompositionColor(float4(saturate(float3(rC.r, gC.g, bC.b) + rimCol), outA));
	}

	// ---- LAYERS 18..20: Iridescent Film Unzip (18 Fold, 19 Close, 20 Open) ----
	if (layer >= 18 && layer <= 20)
	{
		bool isOpen = (layer == 20);
		bool isFold = (layer == 18);
		float ft = isOpen ? (1.0 - saturate(t)) : saturate(t);
		float2 ws = max(rect.zw, float2(1.0, 1.0));
		float2 hs = 0.5 * ws;
		float aspect = ws.x / ws.y;
		float2 pLocal = px - rect.xy;
		if (isFold)
		{
			float pPull = smoothstep(0.08, 0.94, ft);
			float vN = saturate((px.y - rect.y) / max(abs(anchor.y - rect.y), 1.0));
			float rowPull = smoothstep(0.0, 1.0, saturate(1.35 * pPull - 0.35 * (1.0 - vN)));
			float midX = lerp(c0.x, anchor.x, pow(max(rowPull, 0.0), 1.2));
			float scaleX = lerp(1.0, 0.14, pow(max(rowPull, 0.0), 1.25));
			pLocal.x = (px.x - midX) / max(scaleX, 0.04) + hs.x;
			float topY = lerp(rect.y, anchor.y - 12.0 * scale, smoothstep(0.18, 0.96, ft));
			pLocal.y = (px.y - topY) / max(lerp(1.0, 0.25, pPull), 0.1);
		}
		float cr = min(8.0 * scale, min(hs.x, hs.y));
		float winMask = saturate(0.5 - RoundRectSdfOverlay(pLocal, hs, cr));
		float4 outC = float4(0, 0, 0, 0);
		if (winMask > 0.004)
		{
			float2 u0 = pLocal / ws;
			float2 orig = isFold ? float2(0.5, 0.0) : (isOpen ? float2(0.5, 0.5) : float2(0.95, 0.06));
			float2 dv = (u0 - orig) * float2(aspect, 1.0);
			float dist = length(dv);
			float distN = dist / max(length(float2(aspect, 1.0)), 1e-4);
			float2 dir = dv / max(dist, 1e-4);
			float env = sin(pi * ft);
			float front = -0.05 + 1.26 * smoothstep(0.0, 0.96, ft) + 0.018 * sin(atan2(dv.y, dv.x) * 5.0 + ft * 12.0) * env;
			float s = distN - front;
			float filmAlpha = smoothstep(-0.015, 0.012, s) * winMask;
			float bead = bell((s - 0.022) / 0.036) * env;
			float beadCore = bell((s - 0.010) / 0.014) * env;
			float2 invDir = float2(dir.x / max(aspect, 0.25), dir.y);
			float4 sc = SamplePrismChromatic(saturate(u0 - invDir * (0.075 * bead)), invDir * (0.065 * bead));
			float3 irid = 0.56 + 0.44 * cos(6.28318 * (s * 6.5 - ft * 2.2 + 0.25 * sin(u0.x * 7.0 + u0.y * 5.0)) + float3(0.0, 2.094, 4.188));
			float filmSheen = bell((s - 0.08) / 0.14) * env * 0.28;
			float2 lp = px / max(scale, 0.5);
			float mist = pow(max(sin(lp.x * 0.37 + ft * 18.0) * cos(lp.y * 0.41 - ft * 14.0), 0.0), 10.0) * bell((s + 0.045) / 0.042) * env * winMask;
			float3 rgb = saturate(sc.rgb + (irid * (bead * 0.92 + filmSheen) + beadCore * float3(0.96, 0.99, 1.0) * 0.95) * sc.a);
			outC = float4(saturate(rgb * filmAlpha + mist * irid * 1.4), saturate(sc.a * filmAlpha + mist));
		}
		if (isOpen)
		{
			float3 bg = backdrop.SampleLevel(linearClamp, local, 0).rgb;
			return float4(saturate(bg * (1.0 - outC.a) + outC.rgb), 1.0);
		}
		return CompositionColor(outC);
	}

	// ---- LAYERS 21..23: Crystal Origami (21 Fold, 22 Close, 23 Open) ----
	if (layer >= 21 && layer <= 23)
	{
		bool isOpen = (layer == 23);
		bool isFold = (layer == 21);
		float ft = isOpen ? (1.0 - saturate(t)) : saturate(t);
		float2 ws = max(rect.zw, float2(1.0, 1.0));
		float2 center = c0;
		float gScale = 1.0;
		if (isFold)
		{
			float dp = smoothstep(0.28, 0.96, ft);
			center.x = lerp(c0.x, anchor.x, pow(max(dp, 0.0), 1.3));
			center.y = lerp(c0.y, anchor.y, pow(max(dp, 0.0), 1.55)) - 20.0 * scale * sin(pi * dp);
			gScale = lerp(1.0, 0.16, pow(max(dp, 0.0), 1.35));
		}
		else gScale = lerp(1.0, 0.22, pow(max(smoothstep(0.32, 0.96, ft), 0.0), 1.35));

		float2 n = ((px - center) / max(gScale, 0.03)) / max(hs0, float2(1.0, 1.0));
		float pFold1 = smoothstep(0.0, 0.52, ft);
		float pFold2 = smoothstep(0.36, 0.88, ft);
		float fadeOut = 1.0 - smoothstep(0.80, 0.98, ft);
		float env = sin(pi * ft);
		float2 n2 = float2(n.x / max(cos(pFold2 * pi * 0.48), 0.04), n.y / lerp(1.0, 0.65, pFold2));
		float pxScale = min(hs0.x, hs0.y);
		float dCrease = abs(n2.x) + abs(n2.y) - 1.0;
		float cosF1 = cos(pFold1 * pi * 0.96);
		float2 sgn = float2(n2.x >= 0.0 ? 1.0 : -1.0, n2.y >= 0.0 ? 1.0 : -1.0);

		float4 outC = float4(0, 0, 0, 0);
		float diaMask = saturate(0.5 - dCrease * pxScale * gScale) * fadeOut;
		if (diaMask > 0.004)
		{
			float4 c = SamplePrismChromatic(saturate(0.5 + 0.5 * n2), sgn * (0.025 * env));
			float3 rgb = saturate(c.rgb + (bell(abs(dCrease * pxScale) / max(3.0 * scale, 1.0)) * env * float3(0.70, 0.94, 1.0) * 0.95
				+ pow(max(sin(pFold2 * pi * 0.9), 0.0), 2.5) * 0.35 * float3(0.85, 0.96, 1.0)) * c.a);
			outC = float4(rgb * diaMask, c.a * diaMask);
		}
		bool onWing = (cosF1 > 0.01) ? (dCrease >= 0.0) : (dCrease <= 0.0);
		if (onWing && abs(cosF1) > 0.02)
		{
			float origExceed = dCrease / cosF1;
			float2 nOrig = n2 + sgn * (0.5 * (origExceed - dCrease));
			float cr = min(8.0 * scale, min(hs0.x, hs0.y));
			float wingMask = saturate(0.5 - RoundRectSdfOverlay((0.5 + 0.5 * nOrig) * ws, hs0, cr) * gScale) * step(0.0, origExceed) * fadeOut;
			if (wingMask > 0.004)
			{
				float foldAng = sin(pFold1 * pi);
				float4 wc = SamplePrismChromatic(saturate(0.5 + 0.5 * nOrig), sgn * (0.045 * foldAng));
				float ga = (cosF1 < 0.0) ? (0.76 * wingMask) : wingMask;
				float glint = foldAng * (0.45 + 0.45 * saturate(1.0 - origExceed * 1.4));
				float hinge = bell(abs(dCrease) * pxScale / max(2.6 * scale, 1.0)) * env;
				float3 wrgb = saturate(wc.rgb + (glint * float3(0.65, 0.90, 1.0) * 0.58 + hinge * float3(0.94, 0.99, 1.0) * 0.95) * wc.a);
				float wa = wc.a * ga;
				outC.rgb = saturate(wrgb * ga + outC.rgb * (1.0 - wa));
				outC.a = saturate(wa + outC.a * (1.0 - wa));
			}
		}
		if (isOpen)
		{
			float3 bg = backdrop.SampleLevel(linearClamp, local, 0).rgb;
			return float4(saturate(bg * (1.0 - outC.a) + outC.rgb), 1.0);
		}
		return CompositionColor(outC);
	}

	// ---- LAYERS 24..26: Diamond Cut (24 Fold, 25 Close, 26 Open) ----
	if (layer >= 24 && layer <= 26)
	{
		bool isOpen = (layer == 26);
		bool isFold = (layer == 24);
		float ft = isOpen ? (1.0 - saturate(t)) : saturate(t);
		float2 ws = max(rect.zw, float2(1.0, 1.0));
		float2 center = c0;
		if (isFold)
		{
			float dp = smoothstep(0.20, 0.95, ft);
			center.x = lerp(c0.x, anchor.x, pow(max(dp, 0.0), 1.3));
			center.y = lerp(c0.y, anchor.y, pow(max(dp, 0.0), 1.55)) - 20.0 * scale * sin(pi * dp);
		}
		float morph = smoothstep(0.0, 0.58, ft);
		float shrink = smoothstep(0.42, 0.98, ft);
		float spin = (isOpen ? -0.85 : 0.95) * pow(max(ft, 0.0), 1.35);
		float2 d = px - center;
		float cs = cos(-spin), sn = sin(-spin);
		float2 dr = float2(d.x * cs - d.y * sn, d.x * sn + d.y * cs);

		float startR = isOpen ? min(hs0.x, hs0.y) * 0.92 : length(hs0) * 0.90;
		float gemR = lerp(startR, 58.0 * scale, morph) * lerp(1.0, 0.14, shrink);
		float2 pHex = abs(dr);
		float hexDist = max(pHex.x * 0.866025 + pHex.y * 0.5, pHex.y) - gemR;
		float cr = min(8.0 * scale, min(hs0.x, hs0.y));
		float sdf = lerp(RoundRectSdfOverlay(dr + hs0, hs0, cr), hexDist, morph);
		float alpha = saturate(0.5 - sdf) * (1.0 - smoothstep(0.80, 0.98, ft));
		float4 outC = float4(0, 0, 0, 0);
		if (alpha > 0.004)
		{
			float aPos = atan2(dr.y, dr.x) + pi;
			float stepA = pi / 3.0;
			float sector = floor(aPos / stepA);
			float secAng = (sector + 0.5) * stepA - pi;
			float2 facetN = float2(cos(secAng), sin(secAng));
			float localA = abs((aPos - stepA * floor(aPos / stepA)) - pi / 6.0);
			float distR = length(dr) / max(gemR, 1.0);
			float env = sin(pi * ft);
			float crown = smoothstep(0.46, 0.54, distR) * morph;
			float2 uS = saturate(0.5 + (dr / max(lerp(ws, float2(2.0 * gemR, 2.0 * gemR), morph), float2(2.0, 2.0))) - facetN * (0.14 * crown * (distR - 0.45)));
			float ridgeLine = bell(localA / 0.055) * smoothstep(0.28, 0.55, distR) * morph;
			float tableRing = bell((distR - 0.52) / 0.032) * morph;
			float outerRim  = bell(abs(sdf + 1.2 * scale) / max(2.2 * scale, 1.0)) * env;
			float facetEdge = max(max(ridgeLine, tableRing), outerRim);
			float4 c = SamplePrismChromatic(uS, facetN * (0.065 * (crown * 0.6 + facetEdge)));
			float3 fire = 0.55 + 0.45 * cos(sector * 1.15 + spin * 4.5 + distR * 2.5 + float3(0.0, 2.094, 4.188));
			float facetGlint = pow(max(dot(facetN, normalize(float2(-0.6, -0.8))), 0.0), 3.0) * crown * env;
			float3 rgb = saturate(c.rgb + (fire * (facetEdge * 0.72 + facetGlint * 0.45) + (tableRing + outerRim) * float3(0.94, 0.98, 1.0) * 0.75) * c.a);
			outC = float4(rgb * alpha, c.a * alpha);
		}
		if (isOpen)
		{
			float3 bg = backdrop.SampleLevel(linearClamp, local, 0).rgb;
			return float4(saturate(bg * (1.0 - outC.a) + outC.rgb), 1.0);
		}
		return CompositionColor(outC);
	}

	// ---- EXISTING LAYERS: Flat (0), Start Lens (3, 7), Dock Waves (4..6) ----
	float core=0, halo=0, opacity=1;
	float waveFade = sin(pi*t);
	const bool isLens = (layer==3 || layer==7);
	if (isLens && t<1)
	{
		float2 origin=float2(clamp(anchor.x,rect.x,rect.x+rect.z),rect.y+rect.w+8*scale);
		float2 farthest=max(abs(rect.xy-origin),abs(rect.xy+rect.zw-origin));
		float radius=length(farthest*float2(.82,1))+8*scale;
		float2 delta=v.pos.xy-origin;
		float d=radius*ease(t)-length(delta*float2(.82,1));
		if (layer==3) clip(d+1);
		opacity=saturate(d+.5);
		float arcBend=bell((d-3*scale)/(6*scale))*waveFade;
		float arcCore=bell((d-1.4*scale)/(1.9*scale))*waveFade;
		float arcHalo=bell((d-3.2*scale)/(5.8*scale))*waveFade;
		uv-=delta/rect.zw*(.045*arcBend);
		float2 hs = rect.zw * 0.5;
		float cr = min(8.0 * scale, min(hs.x, hs.y));
		float2 rq = abs((v.pos.xy - rect.xy) - hs) - hs + cr;
		float edgePx = max(-(length(max(rq, 0.0)) + min(max(rq.x, rq.y), 0.0) - cr), 0.0);
		float boxCore=bell((edgePx-1.0*scale)/(1.45*scale))*waveFade;
		float boxHalo=bell((edgePx-2.6*scale)/(4.2*scale))*waveFade;
		core=max(arcCore,boxCore);
		halo=max(arcHalo,boxHalo);
	}
	else if (layer>=4 && layer<=6)
	{
		float dx=(v.pos.x-anchor.x)/scale;
		float rim=bell((local.y*rect.w/scale-2)/2.1);
		float light=0;
		if (layer==4)
			light=bell(dx/28)*ease(t/.36)*(1-ease((t-.39)/.41))
				+bell((abs(dx)-9-170*max(0,t-.38))/13)*ease((t-.38)/.18)*(1-ease((t-.76)/.24));
		else if (layer==5) light=bell((abs(dx)-5-124*t)/14)*waveFade;
		else light=(bell(dx/26)+.75*bell((dx-8-140*t)/19))*waveFade;
		core=rim*light;
		halo=rim*light*.5;
	}
	float4 color=surface.Sample(linearClamp,uv);
	float3 haloTint = color.a * float3(.56, .62, 1.0);
	float3 coreTint = color.a * float3(.86, .94, 1.0);
	color.rgb = lerp(color.rgb, haloTint, saturate(halo * .48));
	color.rgb = lerp(color.rgb, coreTint, saturate(core * .92));
	if (layer==7 && t<1)
	{
		float4 bg = backdrop.Sample(linearClamp, local);
		return lerp(bg, color, opacity);
	}
	return color*opacity;
}
