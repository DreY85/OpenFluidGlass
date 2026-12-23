// The droplets of a window, drawn inside DWM by CWindowDropletRealizer at the motion markers WindowMotionHandler adds
// to the window's animation. Ported from the Explorer motion shader (OpenGlassTaskbar\GlassMotion.hlsl) as the live
// preview approved them: the open (layer 8, DropletOpen) with the smooth end the preview settled on, the close (layer 2,
// Seam) and the minimize and restore (layer 1, Fold). Each draws opaque over the area the markers cover: what was
// behind the window, the droplet, and where it meets DWM's own frames, the frame DWM drew.
cbuffer Droplet : register(b0)
{
	float4 windowRect;	// left, top, width, height of the window without its shadow where it rests, render target pixels
	float4 surfaceRect;	// the same where DWM drew the window on this frame; the window's picture for the droplet
	float4 region;		// left, top, width, height of the copied area, render target pixels
	float2 texelSize;	// 1 / size of the two copies, which can be larger than the area
	float2 anchor;		// the middle of the taskbar button, for the minimize and the restore
	float t;			// 0 when the droplet starts, 1 when it is done
	float scale;		// physical pixels per logical pixel
	uint kind;			// CTopLevelWindow3D::WindowAnimationType: 1 open, 3 minimize, 5 restore, 6 close
	uint style;			// FluidGlassMotionStyle: 0..6 Classic, 7..10 Fluid, 11..16 Signature
};
Texture2D composite : register(t0);	// the area after DWM drew the window
Texture2D backdrop : register(t1);	// the same area before
SamplerState linearClamp : register(s0);

static const float pi = 3.14159265;
float bell(float x) { return exp(-x * x); }

// DWM already contains the desktop and window. On a bright surface the strongest
// reflected channel needs room before UNORM conversion, as on a premultiplied
// overlay. Attenuate only the underlying pixel, leaving the light's RGB ratios
// and white specular cores intact. No light means an exact pass-through.
float3 GlassLight(float3 base, float3 reflected)
{
	float peak = saturate(max(reflected.r, max(reflected.g, reflected.b)));
	float brightness = dot(base, float3(.2126, .7152, .0722));
	float overlap = peak * saturate((brightness - .16) * 1.65);
	return base * (1. - overlap) + reflected;
}

// What is left of the way back, 1 to 0, for an opening or a restore. The window slows down and lies still for the last
// 8%, and only there DWM's frame takes over. While the window still moved, that frame showed as a second window behind it.
static const float restFor = 0.08;
float EaseFromRest(float way, float still, float slows)
{
	const float span = slows - still;
	if (way >= slows) return way;
	float u = saturate((way - still) / span);
	return u * u * (3.0 * slows - span + u * (span - 2.0 * slows));
}
float ComeToRest(float left) { return EaseFromRest(left, restFor, 0.34); }
float RestMeet() { return smoothstep(1.0 - restFor, 1.0, t); }

// The same at the start of a minimize or a close: the window lies still for the first 5%, while DWM's frame hands over to
// it, then gathers speed. From 25% on it is where it would have been without the wait.
static const float leaveFor = 0.05;
float LeaveRest(float gone) { return EaseFromRest(gone, leaveFor, 0.25); }
float LeaveMeet() { return 1.0 - smoothstep(0.0, leaveFor, t); }

// Both copies hold the area at their top left. Reads stay inside it.
float4 CopyAt(Texture2D source, float2 p)
{
	float2 q = clamp(p - region.xy, 0.5, region.zw - 0.5);
	return source.SampleLevel(linearClamp, q * texelSize, 0);
}
float3 BackdropAt(float2 p) { return CopyAt(backdrop, p).rgb; }
float3 FrameAt(float2 p) { return CopyAt(composite, p).rgb; }

// The window as DWM drew it, uv 0 to 1 over the window rectangle, held at its edge like a texture of the window alone.
float3 WindowAt(float2 uv)
{
	float2 p = surfaceRect.xy + saturate(uv) * surfaceRect.zw;
	p = clamp(p, surfaceRect.xy + 0.5, surfaceRect.xy + surfaceRect.zw - 0.5);
	return FrameAt(p);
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

// The optical glass droplet holding the window (premultiplied RGBA output). The window is opaque. diveVel leans the
// droplet's tail while it dives, refractBackdrop bends the live backdrop through the rim (the open).
float4 RenderGlassDroplet(float2 px, float2 c, float2 hs, float expN, float lensAmt, float rimEnv, float alphaMult,
	float specBoost, float diveVel, bool refractBackdrop)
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
		float3 col = float3(WindowAt(suv - duv * 0.26).r, WindowAt(suv).g, WindowAt(suv + duv * 0.34).b);

		// Background light refracted through the curved glass rim
		if (refractBackdrop && lensAmt > 0.01)
		{
			float3 bgRefract = BackdropAt(px - n * (14.0 * scale * lensAmt * rc));
			float glassMix = 0.28 * lensAmt * rc * rc;
			col = lerp(col, bgRefract, glassMix);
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

		col = saturate(GlassLight(col, addLight));
		outRgb = col * bodyAlpha + outRgb * (1.0 - bodyAlpha);
		outA   = saturate(bodyAlpha + outA * (1.0 - bodyAlpha));
	}
	return float4(outRgb, outA);
}

// Translucent optical glass shockwave ring (the open's start, the close's pop).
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

// Open: the window blooms from a crystal droplet over the live backdrop. Size, place, bounce and lens are final at
// t 0.82, then what is left of the droplet fades into the frame DWM drew, so the last droplet frame and DWM's own frame
// are the same picture, shadow included.
float4 DropletOpen(float2 px)
{
	float2 c0 = windowRect.xy + 0.5 * windowRect.zw;
	float2 hs0 = 0.5 * windowRect.zw;

	float pSeed  = smoothstep(0.0, 0.22, t);
	float pBloom = smoothstep(0.14, 0.82, t);
	float overshoot = 0.024 * sin(pi * smoothstep(0.50, 0.82, t));

	float2 c = c0 + float2(0.0, 12.0 * scale * (1.0 - pBloom));
	float seedR = (15.0 + 18.0 * pSeed) * scale;
	float2 hs = lerp(float2(seedR, seedR), hs0, pBloom) * (1.0 + overshoot);
	float expN = 2.0 + 20.0 * pow(max(pBloom, 0.0), 2.1);
	float lensAmt = 1.0 - smoothstep(0.28, 0.82, t);
	float alphaDrop = smoothstep(0.02, 0.18, t);
	float rimEnv = pow(max(sin(pi * saturate(t)), 0.0), 0.70);

	// Live backdrop with a refracting optical ripple ring while the droplet starts (t < 0.48)
	float3 bgCol = BackdropAt(px);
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
		float3 refBg = float3(
			BackdropAt(px + dir * shift * 0.82).r,
			BackdropAt(px + dir * shift).g,
			BackdropAt(px + dir * shift * 1.24).b);
		bgCol = lerp(bgCol, refBg, saturate(band1 * ringInt * 1.4));
		float4 ringC = RenderOpticalRing(px, c, ringR, ringW, ringInt);
		bgCol = saturate(bgCol * (1.0 - ringC.a) + ringC.rgb);
	}

	float4 dropC = float4(0, 0, 0, 0);
	if (t > 0.01)
		dropC = RenderGlassDroplet(px, c, hs, expN, lensAmt, rimEnv, alphaDrop, 1.05, 0.0, true);

	float3 finalRgb = saturate(bgCol * (1.0 - dropC.a) + dropC.rgb);

	float settle = smoothstep(0.82, 1.0, t);
	if (settle > 0.0)
	{
		finalRgb = lerp(finalRgb, FrameAt(px), settle);
	}
	return float4(finalRgb, 1.0);
}

// Fold: on a minimize (t 0 to 1) the window folds into a droplet that dives into its taskbar button. A restore plays
// it backwards, out of the button. The first moments of a minimize and the end of a restore meet DWM's own frame.
float4 DropletFold(float2 px)
{
	float ft = kind == 5 ? ComeToRest(1.0 - t) : LeaveRest(t);
	float2 c0 = windowRect.xy + 0.5 * windowRect.zw;
	float2 hs0 = 0.5 * windowRect.zw;

	float pMorph = smoothstep(0.0, 0.54, ft);
	float pDive  = smoothstep(0.36, 0.92, ft);
	float pSink  = smoothstep(0.76, 0.96, ft);

	float2 c;
	c.x = lerp(c0.x, anchor.x, pow(max(pDive, 0.0), 1.35));
	c.y = lerp(c0.y, anchor.y, pow(max(pDive, 0.0), 1.65)) - 20.0 * scale * sin(pi * pDive) * (1.0 - pSink);

	float orbR = clamp(min(hs0.x, hs0.y) * 0.34, 34.0 * scale, 60.0 * scale);
	float diveVel = 4.0 * pDive * (1.0 - pDive);
	float stretchY = 1.0 + 0.32 * diveVel * (1.0 - 0.5 * pSink);
	float stretchX = rsqrt(stretchY);

	float2 hs = lerp(hs0, float2(orbR, orbR), pMorph) * (1.0 - 0.80 * pSink) * float2(stretchX, stretchY);
	float expN = 2.0 + 20.0 * pow(max(1.0 - pMorph, 0.0), 2.4);
	float alphaMult = 1.0 - smoothstep(0.84, 0.98, ft);
	float rimEnv = sin(pi * min(ft / 0.96, 1.0));
	float4 dropC = RenderGlassDroplet(px, c, hs, expN, pMorph, rimEnv, alphaMult, 1.0, diveVel, false);

	float3 finalRgb = saturate(BackdropAt(px) * (1.0 - dropC.a) + dropC.rgb);
	float meet = kind == 5 ? RestMeet() : LeaveMeet();
	if (meet > 0.0)
	{
		finalRgb = lerp(finalRgb, FrameAt(px), meet);
	}
	return float4(finalRgb, 1.0);
}

// Seam: on a close the window condenses in place into a pearl that pops into a ring of light.
float4 DropletSeam(float2 px)
{
	float2 c0 = windowRect.xy + 0.5 * windowRect.zw;
	float2 hs0 = 0.5 * windowRect.zw;

	float left = LeaveRest(t);
	float pCond = smoothstep(0.0, 0.58, left);
	float pPop  = smoothstep(0.56, 0.76, t);
	float pRing = smoothstep(0.56, 1.00, t);

	float2 c = c0 + float2(26.0 * scale, -15.0 * scale) * pow(max(pCond, 0.0), 1.2);
	float orbR = clamp(min(hs0.x, hs0.y) * 0.24, 24.0 * scale, 42.0 * scale);
	float prePop = bell((t - 0.56) / 0.08) * 0.14;
	float2 hs = lerp(hs0, float2(orbR, orbR), pCond) * (1.0 + prePop) * (1.0 - 0.88 * pPop);
	float expN = 2.0 + 20.0 * pow(max(1.0 - pCond, 0.0), 2.3);

	float alphaDrop = 1.0 - smoothstep(0.62, 0.76, t);
	float rimEnv = pow(max(sin(pi * min(left / 0.76, 1.0)), 0.0), 0.75);
	float specBoost = 1.0 + 0.65 * bell((t - 0.58) / 0.10);

	float4 outC = float4(0, 0, 0, 0);
	if (t < 0.78)
		outC = RenderGlassDroplet(px, c, hs, expN, pCond, rimEnv, alphaDrop, specBoost, 0.0, false);

	if (t > 0.55)
	{
		float ringR = (20.0 + 96.0 * pow(max(pRing, 0.0), 0.75)) * scale;
		float ringW = (5.0 + 7.5 * pRing) * scale;
		float ringInt = smoothstep(0.55, 0.63, t) * (1.0 - smoothstep(0.66, 1.0, t));
		float4 ringC = RenderOpticalRing(px, c, ringR, ringW, ringInt);

		// A small crystal flash right as the pearl goes
		float popGlow = bell((t - 0.63) / 0.075);
		float dCore = length(px - c) / (11.5 * scale);
		float gVal = exp(-dCore * dCore) * popGlow * 0.85;
		ringC.rgb = saturate(ringC.rgb + float3(0.88, 0.96, 1.0) * gVal);
		ringC.a   = saturate(ringC.a + gVal * 0.85);

		outC.rgb = saturate(ringC.rgb + outC.rgb * (1.0 - ringC.a));
		outC.a   = saturate(ringC.a + outC.a * (1.0 - ringC.a));
	}

	float3 finalRgb = saturate(BackdropAt(px) * (1.0 - outC.a) + outC.rgb);
	float meet = LeaveMeet();
	if (meet > 0.0)
	{
		finalRgb = lerp(finalRgb, FrameAt(px), meet);
	}
	return float4(finalRgb, 1.0);
}

// ---- STYLE 1: "Unda de Prisma & Dispersie Optica" (Chromatic Prism Sweep â€” Open, Close, Minimize, Restore) ----

float3 SampleWindowChromatic(float2 uv, float2 dUV)
{
	return float3(
		WindowAt(uv - dUV * 0.25).r,
		WindowAt(uv).g,
		WindowAt(uv + dUV * 0.32).b
	);
}

// Shared diagonal prism sweep originating from top-right X close button (0.97, 0.05) toward bottom-left.
// tWave = 0: crisp intact window; tWave = 1: completely dissolved behind the refracting prism wavefront.
float4 RenderPrismSweepBody(float2 px, float tWave)
{
	float2 inMin = saturate((px - windowRect.xy) + 0.5);
	float2 inMax = saturate((windowRect.xy + windowRect.zw - px) + 0.5);
	float rectMask = min(min(inMin.x, inMin.y), min(inMax.x, inMax.y));
	if (rectMask <= 0.001) return float4(0, 0, 0, 0);

	float2 u0 = (px - windowRect.xy) / max(windowRect.zw, float2(1.0, 1.0));
	float aspect = windowRect.z / max(windowRect.w, 1.0);
	float invAspect = 1.0 / max(aspect, 0.25);

	float2 dBtn = float2((u0.x - 0.97) * aspect, u0.y - 0.05);
	float dist = length(dBtn);
	float maxDist = length(float2(0.97 * aspect, 0.95));
	float distN = dist / max(maxDist, 1e-4);
	float2 dir = dBtn / max(dist, 1e-4);

	float front = -0.06 + 1.30 * smoothstep(0.0, 1.0, saturate(tWave));
	float s = distN - front;
	const float widthFront = 0.13;
	const float widthWake  = 0.18;

	// Soft rounded window corner mask matching Windows 11's 8 DIP radius
	float2 hs = 0.5 * windowRect.zw;
	float cr = min(8.0 * scale, min(hs.x, hs.y));
	float2 rq = abs((px - windowRect.xy) - hs) - hs + cr;
	float cornerAlpha = saturate(0.5 - (length(max(rq, 0.0)) + min(max(rq.x, rq.y), 0.0) - cr));

	float alpha = smoothstep(-widthWake, 0.03, s) * rectMask * cornerAlpha;
	if (alpha <= 0.002) return float4(0, 0, 0, 0);

	// Cylindrical glass lens compression ridge along the wavefront
	float ridge = bell((s + 0.01) / (widthFront * 0.65));
	float bendAmt = 0.055 * ridge * (1.0 - 0.25 * tWave);
	float2 uvBent = u0 - float2(dir.x * invAspect, dir.y) * bendAmt;

	// True optical Snell chromatic dispersion across the prism wavefront
	float dispAmt = 0.075 * ridge;
	float2 dUV = -float2(dir.x * invAspect, dir.y) * dispAmt;
	float3 col = SampleWindowChromatic(uvBent, dUV);

	// Behind the prism crest (s < 0), melt smoothly into 9-tap photographic optical bokeh
	float melt = smoothstep(-0.02, widthWake * 0.85, -s);
	[branch] if (melt > 0.01)
	{
		float2 blurRad = (8.5 * scale * melt) / max(windowRect.zw, float2(1.0, 1.0));
		static const float2 kBokeh[8] = {
			float2( 1.000,  0.000), float2( 0.707,  0.707),
			float2( 0.000,  1.000), float2(-0.707,  0.707),
			float2(-1.000,  0.000), float2(-0.707, -0.707),
			float2( 0.000, -1.000), float2( 0.707, -0.707),
		};
		float3 acc = SampleWindowChromatic(uvBent, dUV * 1.35);
		[unroll] for (int i = 0; i < 8; ++i)
		{
			float rScale = (i & 1) ? 0.58 : 1.0;
			acc += SampleWindowChromatic(uvBent + kBokeh[i] * blurRad * rScale, dUV * 1.35);
		}
		col = lerp(col, acc / 9.0, melt);
	}

	// Tri-band prismatic spectral sheen (icy cyan-white core + azure tail + warm amber leading edge)
	float core     = bell((s - 0.005) / 0.022);
	float blueEdge = bell((s + 0.025) / 0.038);
	float warmEdge = bell((s - 0.032) / 0.032);
	float fadeEnd  = pow(max(sin(pi * saturate(tWave)), 0.0), 0.55);

	float2 lp = (px - windowRect.xy) / max(scale, 0.5);
	float shimmer = 0.5 + 0.5 * sin(lp.x * 0.18 + lp.y * 0.14 - tWave * 14.0) * cos(lp.x * 0.11 - lp.y * 0.21 + tWave * 9.0);
	float glint = pow(saturate(shimmer), 6.0) * ridge * 0.45;

	float3 sheen = (core * float3(0.92, 0.97, 1.00) * 0.85
		+ blueEdge * float3(0.45, 0.68, 1.00) * 0.58
		+ warmEdge * float3(1.00, 0.72, 0.52) * 0.32
		+ glint    * float3(0.85, 0.94, 1.00)) * fadeEnd;

	col = saturate(GlassLight(col, sheen));
	return float4(col * alpha, alpha);
}

// Prism Open (kind == 1): reverse prism crystallization over live refracting backdrop, settling cleanly into DWM's frame.
float4 PrismOpen(float2 px)
{
	float tProg = smoothstep(0.0, 0.84, t);
	float tWave = 1.0 - tProg;
	float3 bgCol = BackdropAt(px);

	float2 inMin = saturate((px - windowRect.xy) + 0.5);
	float2 inMax = saturate((windowRect.xy + windowRect.zw - px) + 0.5);
	float rectMask = min(min(inMin.x, inMin.y), min(inMax.x, inMax.y));
	if (rectMask > 0.001 && tProg > 0.01 && tProg < 0.99)
	{
		float2 u0 = (px - windowRect.xy) / max(windowRect.zw, float2(1.0, 1.0));
		float aspect = windowRect.z / max(windowRect.w, 1.0);
		float2 dBtn = float2((u0.x - 0.97) * aspect, u0.y - 0.05);
		float dist = length(dBtn);
		float distN = dist / max(length(float2(0.97 * aspect, 0.95)), 1e-4);
		float2 dir = dBtn / max(dist, 1e-4);
		float front = -0.06 + 1.30 * smoothstep(0.0, 1.0, tWave);
		float s = distN - front;
		float bgRidge = bell((s + 0.01) / 0.085) * rectMask * sin(pi * tProg);
		if (bgRidge > 0.01)
		{
			float2 shift = dir * (10.0 * scale * bgRidge);
			float3 refBg = float3(
				BackdropAt(px - shift * 0.80).r,
				BackdropAt(px - shift).g,
				BackdropAt(px - shift * 1.25).b);
			bgCol = lerp(bgCol, refBg, saturate(bgRidge * 0.85));
		}
	}

	float4 prismC = RenderPrismSweepBody(px, tWave);
	float3 finalRgb = saturate(bgCol * (1.0 - prismC.a) + prismC.rgb);
	float settle = smoothstep(0.84, 1.0, t);
	if (settle > 0.0) finalRgb = lerp(finalRgb, FrameAt(px), settle);
	return float4(finalRgb, 1.0);
}

// Prism Close (kind == 6): diagonal chromatic prism sweep from X button -> bottom-left + optical bokeh dissolution.
float4 PrismSeam(float2 px)
{
	float4 prismC = RenderPrismSweepBody(px, LeaveRest(t));
	float3 finalRgb = saturate(BackdropAt(px) * (1.0 - prismC.a) + prismC.rgb);
	float meet = LeaveMeet();
	if (meet > 0.0) finalRgb = lerp(finalRgb, FrameAt(px), meet);
	return float4(finalRgb, 1.0);
}

// Prism Minimize (kind == 3) & Restore (kind == 5):
// Analytical refracting chromatic prism funnel streaming straight into/out of the app's taskbar button,
// with a sweeping prismatic wavefront, Snell RGB dispersion, tri-band spectral edges and tip bokeh melt.
float4 PrismFold(float2 px)
{
	float ft = kind == 5 ? ComeToRest(1.0 - t) : LeaveRest(t);
	float2 c0 = windowRect.xy + 0.5 * windowRect.zw;

	float pBot = smoothstep(0.0, 0.72, ft);
	float pTop = smoothstep(0.16, 0.96, ft);
	float yTop = lerp(windowRect.y, anchor.y, pTop);
	float yBot = lerp(windowRect.y + windowRect.w, anchor.y, pBot);
	float hCur = max(yBot - yTop, 1.0);
	float v = (px.y - yTop) / hCur;

	float3 bgCol = BackdropAt(px);
	float4 outC = float4(0, 0, 0, 0);

	if (px.y >= yTop - 2.0 && px.y <= yBot + 2.0 && ft < 0.99)
	{
		float vc = saturate(v);
		float rowPull = smoothstep(0.0, 1.0, saturate(1.55 * ft - 0.55 * (1.0 - vc)));
		float halfW = max(0.5 * windowRect.z * pow(max(1.0 - rowPull, 0.0), 1.15), 2.0);
		float midX = lerp(c0.x, anchor.x, pow(max(rowPull, 0.0), 1.10));

		float dx = px.x - midX;
		float u = 0.5 + dx / (2.0 * halfW);
		float edgeX = halfW - abs(dx);
		float edgeY = min(px.y - yTop, yBot - px.y);
		float edgePx = min(edgeX, edgeY);
		float bodyAlpha = saturate(edgePx + 0.5) * (1.0 - smoothstep(0.86, 0.98, ft));

		// Soft outer prismatic halo just outside the curved funnel edges
		float outerGlow = exp(-max(-edgePx, 0.0) / (6.0 * scale)) * step(edgePx, 0.0) * 0.24 * sin(pi * saturate(ft));
		outC = float4(float3(0.48, 0.72, 1.0) * outerGlow, outerGlow);

		if (bodyAlpha > 0.002)
		{
			// Directional prismatic wavefront riding across the funnel toward the taskbar button
			float front = -0.08 + 1.32 * smoothstep(0.0, 0.94, ft);
			float s = (1.0 - vc) - front;
			float waveEnv = sin(pi * saturate(ft));
			float ridge = bell(s / 0.14) * waveEnv;

			// Cylindrical refraction + Snell RGB dispersion strongest along the prism wave crest & curved funnel sides
			float edgeFactor = saturate(abs(u - 0.5) * 2.0);
			float bendY = -0.045 * ridge;
			float2 uvSample = float2(u, vc + bendY);
			float disp = (0.055 * ridge + 0.032 * rowPull * edgeFactor * waveEnv);
			float2 dUV = float2((u - 0.5) * 0.65 * disp, disp);

			float3 col = SampleWindowChromatic(uvSample, dUV);

			// Subtle optical bokeh melt right at the entering tip as the ribbon plunges into the taskbar icon
			float melt = smoothstep(0.58, 1.0, rowPull) * 0.65;
			[branch] if (melt > 0.02)
			{
				float2 br = (6.0 * scale * melt) / max(windowRect.zw, float2(1.0, 1.0));
				float3 acc = col
					+ SampleWindowChromatic(uvSample + float2( br.x, 0), dUV * 1.25)
					+ SampleWindowChromatic(uvSample + float2(-br.x, 0), dUV * 1.25)
					+ SampleWindowChromatic(uvSample + float2(0,  br.y), dUV * 1.25)
					+ SampleWindowChromatic(uvSample + float2(0, -br.y), dUV * 1.25);
				col = lerp(col, acc * 0.2, melt);
			}

			// Tri-band spectral sheen along BOTH the sweeping wavefront and the curved funnel border
			float waveCore = bell((s - 0.005) / 0.028) * waveEnv;
			float waveBlue = bell((s + 0.032) / 0.048) * waveEnv;
			float waveWarm = bell((s - 0.038) / 0.038) * waveEnv;

			float rimCore = bell((edgePx - 1.2 * scale) / (1.8 * scale)) * waveEnv;
			float rimBlue = bell((edgePx - 3.6 * scale) / (5.5 * scale)) * waveEnv;
			float rimWarm = bell((edgePx - 2.2 * scale) / (2.6 * scale)) * waveEnv * saturate(u - 0.35);

			float2 lp = (px - windowRect.xy) / max(scale, 0.5);
			float shimmer = 0.5 + 0.5 * sin(lp.x * 0.16 + lp.y * 0.15 - ft * 14.0) * cos(lp.x * 0.10 - lp.y * 0.19 + ft * 9.0);
			float glint = pow(saturate(shimmer), 6.0) * (ridge + rimCore * 0.5) * 0.42;

			float3 sheen = max(waveCore, rimCore) * float3(0.92, 0.97, 1.00) * 0.84
				+ max(waveBlue, rimBlue) * float3(0.45, 0.68, 1.00) * 0.56
				+ max(waveWarm, rimWarm) * float3(1.00, 0.72, 0.52) * 0.32
				+ glint * float3(0.85, 0.94, 1.00);

			col = saturate(GlassLight(col, sheen));
			outC.rgb = col * bodyAlpha + outC.rgb * (1.0 - bodyAlpha);
			outC.a   = saturate(bodyAlpha + outC.a * (1.0 - bodyAlpha));
		}
	}

	float3 finalRgb = saturate(bgCol * (1.0 - outC.a) + outC.rgb);
	float meet = kind == 5 ? RestMeet() : LeaveMeet();
	if (meet > 0.0) finalRgb = lerp(finalRgb, FrameAt(px), meet);
	return float4(finalRgb, 1.0);
}

// ---- STYLE 2: "Sticla Crapata" (Cracked Glass Shatter â€” Open, Close, Minimize, Restore) ----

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
	// Seeds stay inside [0.22, 0.78] of each cell so the 3x3 Voronoi neighborhood is mathematically complete.
	return (float2(id) + 0.22 + 0.56 * jitter) / float2(5.0, 4.0);
}

// Evaluates exact signed distance (px, positive inside) from rest-space point `pRest` (0..winSize) to shard `id`'s
// jagged interlocking Voronoi polygon + rounded window border. Returns crackDist (distance to nearest internal crack)
// and unit inward edge normal `edgeN`.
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

			// Antisymmetric conchoidal glass jag: identical curve on both sides -> zero gap at rest, interlocking teeth in flight.
			int idB = nb.y * 5 + nb.x;
			float signAB = (idA < idB) ? 1.0 : -1.0;
			float2 nCanon = nOut * signAB;
			float2 tCanon = float2(-nCanon.y, nCanon.x);
			float along = dot(pRest - mid, tCanon) / max(scale, 0.5);
			float phaseAB = CrackHash(int2(min(idA, idB), max(idA, idB)), 9u) * 6.2831853;
			float jag = signAB * (1.75 * sin(along * 0.092 + phaseAB) + 0.85 * sin(along * 0.22 - phaseAB * 1.7)) * scale;

			float dCrack = dot(mid - pRest, nOut) + jag;
			if (dCrack < crackDist)
			{
				crackDist = dCrack;
			}
			if (dCrack < edgePx)
			{
				edgePx = dCrack;
				edgeN = -nOut;
			}
		}
	}
	return edgePx;
}

// Shades a single beveled crystal glass shard with Beer-Lambert emerald-cyan fracture bevels,
// Snell RGB dispersion along the cut edges, and 3D tumbling specular glints.
float3 ShadeGlassShard(int2 id, float2 pRest, float2 winSize, float edgePx, float crackDist, float2 edgeN,
	float crackVis, float detachAmt, float weldFlash, float rotAngle)
{
	float2 sK = ShardSeedUV(id) * winSize;
	float h1 = CrackHash(id, 11u);
	float h2 = CrackHash(id, 12u);

	// Subtle per-shard glass tilt refractive offset (like laminated broken glass)
	float2 tiltDir = float2(cos(h1 * 6.2831853), sin(h1 * 6.2831853));
	float2 tiltShift = tiltDir * ((2.6 + 2.8 * h2) * scale * saturate(crackVis * 0.65 + detachAmt)) / max(winSize, float2(1.0, 1.0));
	float2 uv = pRest / max(winSize, float2(1.0, 1.0)) + tiltShift;

	// Chromatic RGB dispersion concentrated on slanted fracture faces
	float edgeFactor = exp(-max(edgePx, 0.0) / max(4.8 * scale, 1.0));
	float dispAmt = (0.010 + 0.022 * detachAmt) * edgeFactor * crackVis;
	float3 col = SampleWindowChromatic(uv, edgeN * dispAmt);

	// Rotate edge normal by shard's flight angle so specular highlights respond naturally to tumbling!
	float cs = cos(rotAngle), sn = sin(rotAngle);
	float2 worldN = float2(edgeN.x * cs - edgeN.y * sn, edgeN.x * sn + edgeN.y * cs);
	float litEdge = 0.34 + 0.66 * saturate(dot(worldN, float2(-0.62, -0.78)) * 0.5 + 0.5);

	// Internal cracks glow while intact/cracking; once detached all edges of the shard catch bevel light.
	float activeDist = lerp(crackDist, edgePx, saturate(detachAmt * 2.5));
	float bevelCore  = bell((activeDist - 0.85 * scale) / max(1.25 * scale, 0.5)) * crackVis;
	float bevelGlass = bell((activeDist - 2.60 * scale) / max(3.60 * scale, 1.0)) * crackVis;
	float weldGlow   = bell((crackDist  - 0.60 * scale) / max(2.20 * scale, 0.8)) * weldFlash;

	// Diagonal 3D glass face reflection sweep across tumbling shard
	float diag = dot((pRest - sK) / max(min(winSize.x, winSize.y) * 0.22, 1.0), float2(0.72, 0.69));
	float faceSweep = bell((diag - (detachAmt * 1.9 - 0.55 + (h2 - 0.5) * 0.6)) / 0.42) * detachAmt * (0.26 + 0.24 * h1);

	float3 emeraldEdge = float3(0.46, 0.95, 0.79);
	float3 crystalWhite = float3(0.95, 0.99, 1.00);
	float3 addLight = bevelGlass * emeraldEdge * (0.52 * litEdge)
		+ bevelCore * crystalWhite * (0.95 * litEdge)
		+ weldGlow * lerp(emeraldEdge, crystalWhite, 0.68) * 1.15
		+ faceSweep * float3(0.86, 0.96, 1.00);

	return saturate(GlassLight(col, addLight));
}

// Cracked Close (kind == 6): impact near top-right X button -> diagonal crack propagation -> 3D shattering shards with gravity.
float4 CrackedSeam(float2 px)
{
	float2 winSize = max(windowRect.zw, float2(1.0, 1.0));
	float aspect = winSize.x / winSize.y;
	float maxD = length(float2(0.94 * aspect, 0.94));
	float baseCellR = 0.86 * length(winSize / float2(5.0, 4.0));

	float3 bgCol = BackdropAt(px);
	float4 accum = float4(0, 0, 0, 0);
	float bestDepth = -1e9;
	bool hit = false;

	[loop] for (int r = 0; r < 4; ++r)
	{
		[loop] for (int c = 0; c < 5; ++c)
		{
			int2 id = int2(c, r);
			float2 seedUV = ShardSeedUV(id);
			float2 restPos = windowRect.xy + seedUV * winSize;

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
			float2 local = float2(dpx.x * cs - dpx.y * sn, dpx.x * sn + dpx.y * cs) / max(sc, 0.05);
			float2 pRest = seedUV * winSize + local;

			float crackDist = 0.0;
			float2 edgeN = float2(0.0, -1.0);
			float edgePx = EvalShardPolygon(id, pRest, winSize, crackDist, edgeN);
			float cov = saturate(edgePx * sc + 0.5) * alpha;
			if (cov <= 0.004) continue;

			float crackFlash = bell((t - (dN * 0.24 + 0.08)) / 0.075) * 0.85;
			float3 shardRgb = ShadeGlassShard(id, pRest, winSize, edgePx, crackDist, edgeN,
				saturate(crackAmt + fly), fly, crackFlash, rot);
			accum = float4(shardRgb, cov);
			bestDepth = depth;
			hit = true;
		}
	}

	float3 finalRgb = hit ? saturate(lerp(bgCol, accum.rgb, accum.a)) : bgCol;

	// Crisp brief crystal impact star flash at top-right X button as fracture begins
	if (t < 0.28)
	{
		float2 impPx = windowRect.xy + float2(0.94, 0.06) * winSize;
		float impEnv = bell((t - 0.05) / 0.085);
		float dI = length(px - impPx) / max(22.0 * scale, 1.0);
		float glow = exp(-dI * dI) * impEnv * 0.72;
		finalRgb = saturate(GlassLight(finalRgb, float3(0.75, 0.98, 0.92) * glow));
	}

	float meet = 1.0 - smoothstep(0.0, 0.05, t);
	if (meet > 0.0) finalRgb = lerp(finalRgb, FrameAt(px), meet);
	return float4(finalRgb, 1.0);
}

// Cracked Open (kind == 1): beveled crystal shards swirl outward inside windowRect, snap flush, flash along healing seams.
float4 CrackedOpen(float2 px)
{
	float2 winSize = max(windowRect.zw, float2(1.0, 1.0));
	float2 c0 = windowRect.xy + 0.5 * winSize;
	float baseCellR = 0.86 * length(winSize / float2(5.0, 4.0));

	float3 bgCol = BackdropAt(px);
	float4 accum = float4(0, 0, 0, 0);
	float bestDepth = -1e9;
	bool hit = false;

	[loop] for (int r = 0; r < 4; ++r)
	{
		[loop] for (int c = 0; c < 5; ++c)
		{
			int2 id = int2(c, r);
			float2 seedUV = ShardSeedUV(id);
			float2 restPos = windowRect.xy + seedUV * winSize;

			float dC = length((seedUV - 0.5) * 2.0) * 0.707;
			float hRot = CrackHash(id, 5u);
			float hSw  = CrackHash(id, 7u);
			float hDep = CrackHash(id, 6u);

			float arrive = smoothstep(dC * 0.14, 0.58 + dC * 0.14, t);
			float inv = 1.0 - arrive;
			float alpha = smoothstep(0.02, 0.22, t);
			if (alpha <= 0.004) continue;

			// Shards stay strictly inside windowRect while swirling outward from a compact constellation into formation!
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
			float2 local = float2(dpx.x * cs - dpx.y * sn, dpx.x * sn + dpx.y * cs) / max(sc, 0.05);
			float2 pRest = seedUV * winSize + local;

			float crackDist = 0.0;
			float2 edgeN = float2(0.0, -1.0);
			float edgePx = EvalShardPolygon(id, pRest, winSize, crackDist, edgeN);
			float cov = saturate(edgePx * sc + 0.5) * alpha;
			if (cov <= 0.004) continue;

			float weld = bell((t - (0.63 + dC * 0.11)) / 0.085);
			float crackVis = saturate(inv * 1.35 + weld * 0.90) * (1.0 - smoothstep(0.76, 0.88, t));
			float3 shardRgb = ShadeGlassShard(id, pRest, winSize, edgePx, crackDist, edgeN,
				crackVis, inv, weld, rot);
			accum = float4(shardRgb, cov);
			bestDepth = depth;
			hit = true;
		}
	}

	float3 finalRgb = hit ? saturate(lerp(bgCol, accum.rgb, accum.a)) : bgCol;
	float settle = smoothstep(0.84, 1.0, t);
	if (settle > 0.0) finalRgb = lerp(finalRgb, FrameAt(px), settle);
	return float4(finalRgb, 1.0);
}

// Cracked Minimize (kind == 3) & Restore (kind == 5): staggered crystalline cascade streaming into/out of the taskbar button!
float4 CrackedFold(float2 px)
{
	float ft = kind == 5 ? ComeToRest(1.0 - t) : LeaveRest(t);
	float2 winSize = max(windowRect.zw, float2(1.0, 1.0));
	float baseCellR = 0.86 * length(winSize / float2(5.0, 4.0));

	float3 bgCol = BackdropAt(px);
	float4 accum = float4(0, 0, 0, 0);
	float bestDepth = -1e9;
	bool hit = false;

	[loop] for (int r = 0; r < 4; ++r)
	{
		[loop] for (int c = 0; c < 5; ++c)
		{
			int2 id = int2(c, r);
			float2 seedUV = ShardSeedUV(id);
			float2 restPos = windowRect.xy + seedUV * winSize;

			// Bottom shards closest to taskbar button detach first; top shards trail in a staggered crystal stream.
			float hDist = saturate(abs(restPos.x - anchor.x) / max(winSize.x, 1.0));
			float order = saturate(0.74 * (1.0 - seedUV.y) + 0.26 * hDist);

			float hRot = CrackHash(id, 5u);
			float hSw  = CrackHash(id, 7u);
			float hDep = CrackHash(id, 6u);

			float crackAmt = smoothstep(order * 0.16, order * 0.16 + 0.11, ft);
			float dive = smoothstep(0.08 + order * 0.28, 0.68 + order * 0.28, ft);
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
			float2 local = float2(dpx.x * cs - dpx.y * sn, dpx.x * sn + dpx.y * cs) / max(sc, 0.05);
			float2 pRest = seedUV * winSize + local;

			float crackDist = 0.0;
			float2 edgeN = float2(0.0, -1.0);
			float edgePx = EvalShardPolygon(id, pRest, winSize, crackDist, edgeN);
			float cov = saturate(edgePx * sc + 0.5) * alpha;
			if (cov <= 0.004) continue;

			// Brief seam-weld glint right as restoring shards lock back into the window frame
			float weld = (kind == 5) ? bell((t - (0.70 + order * 0.08)) / 0.075) : bell((ft - (order * 0.16 + 0.07)) / 0.07) * 0.6;
			float crackVis = saturate(crackAmt + dive + weld * 0.75);
			if (kind == 5) crackVis *= (1.0 - smoothstep(0.76, 0.88, t));
			float3 shardRgb = ShadeGlassShard(id, pRest, winSize, edgePx, crackDist, edgeN,
				crackVis, dive, weld, rot);
			accum = float4(shardRgb, cov);
			bestDepth = depth;
			hit = true;
		}
	}

	float3 finalRgb = hit ? saturate(lerp(bgCol, accum.rgb, accum.a)) : bgCol;
	float meet = kind == 5 ? RestMeet() : LeaveMeet();
	if (meet > 0.0) finalRgb = lerp(finalRgb, FrameAt(px), meet);
	return float4(finalRgb, 1.0);
}

// ---- SHARED HELPER FOR STYLES 3..6 ----
float RoundRectSdf(float2 pLocal, float2 hs, float r)
{
	float2 q = abs(pLocal - hs) - hs + r;
	return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;
}

// ---- STYLE 3: "Birefringent RGB Split" (Calcite Crystal Tri-Wavelength Inertia) ----
void SampleBirefringentPlane(float2 px, float ft, float chOffset, bool isOpen, bool isFold,
	out float3 rgb, out float mask, out float rim)
{
	float2 ws = max(windowRect.zw, float2(1.0, 1.0));
	float2 hs = 0.5 * ws;
	float2 c0 = windowRect.xy + hs;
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
		sc = float2(lerp(1.0, isOpen ? 0.68 : 0.74, pow(max(sp, 0.0), 1.25)), lerp(1.0, isOpen ? 0.68 : 0.74, pow(max(sp, 0.0), 1.25)));
		rot = chOffset * (isOpen ? 0.045 : 0.065) * env;
	}

	float2 d = px - center;
	float cs = cos(-rot), sn = sin(-rot);
	float2 q = float2(d.x * cs - d.y * sn, d.x * sn + d.y * cs) / max(sc, float2(0.02, 0.02));
	float2 pLocal = q + hs;
	float cr = min(8.0 * scale, min(hs.x, hs.y));
	float sdf = RoundRectSdf(pLocal, hs, cr);
	float alpha = saturate(0.5 - sdf * min(sc.x, sc.y)) * (1.0 - smoothstep(0.78, 0.98, p));
	mask = alpha;
	rim = bell(abs(sdf + 1.2 * scale) / max(2.2 * scale, 1.0)) * alpha * sin(pi * p);
	rgb = (alpha > 0.002) ? WindowAt(pLocal / ws) : float3(0.0, 0.0, 0.0);
}

float4 RenderBirefringent(float2 px)
{
	bool isOpen = (kind == 1);
	bool isFold = (kind == 3 || kind == 5);
	float tUse = isOpen ? smoothstep(0.0, 0.84, t) : t;
	float ft = kind == 5 ? ComeToRest(1.0 - tUse) : isOpen ? (1.0 - tUse) : LeaveRest(tUse);

	float3 rC, gC, bC;
	float rM, gM, bM, rR, gR, bR;
	SampleBirefringentPlane(px, ft, -1.0, isOpen, isFold, rC, rM, rR);
	SampleBirefringentPlane(px, ft,  0.0, isOpen, isFold, gC, gM, gR);
	SampleBirefringentPlane(px, ft,  1.0, isOpen, isFold, bC, bM, bR);

	float3 bg = BackdropAt(px);
	float3 finalRgb = float3(lerp(bg.r, rC.r, rM), lerp(bg.g, gC.g, gM), lerp(bg.b, bC.b, bM));
	float3 spectralRim = float3(1.0, 0.26, 0.38) * rR * 0.95
		+ float3(0.24, 1.0, 0.78) * gR * 0.85
		+ float3(0.32, 0.58, 1.0) * bR * 0.95;
	float snap = (isOpen || kind == 5) ? bell((t - 0.80) / 0.065) * gM * 0.34 : 0.0;
	finalRgb = saturate(GlassLight(finalRgb, spectralRim + snap * float3(0.92, 0.97, 1.0)));

	float meet = isOpen ? smoothstep(0.84, 1.0, t) : (kind == 5 ? RestMeet() : LeaveMeet());
	if (meet > 0.0) finalRgb = lerp(finalRgb, FrameAt(px), meet);
	return float4(finalRgb, 1.0);
}

// ---- STYLE 4: "Iridescent Film Unzip" (Elastic Soap-Film Surface-Tension Retract) ----
float4 RenderSoapUnzip(float2 px)
{
	bool isOpen = (kind == 1);
	bool isFold = (kind == 3 || kind == 5);
	float tUse = isOpen ? smoothstep(0.0, 0.84, t) : t;
	float ft = kind == 5 ? ComeToRest(1.0 - tUse) : isOpen ? (1.0 - tUse) : LeaveRest(tUse);

	float2 ws = max(windowRect.zw, float2(1.0, 1.0));
	float2 hs = 0.5 * ws;
	float2 c0 = windowRect.xy + hs;
	float aspect = ws.x / ws.y;

	float2 pLocal = px - windowRect.xy;
	if (isFold)
	{
		float pPull = smoothstep(0.08, 0.94, ft);
		float denomY = max(abs(anchor.y - windowRect.y), 1.0);
		float vN = saturate((px.y - windowRect.y) / denomY);
		float rowPull = smoothstep(0.0, 1.0, saturate(1.35 * pPull - 0.35 * (1.0 - vN)));
		float midX = lerp(c0.x, anchor.x, pow(max(rowPull, 0.0), 1.2));
		float scaleX = lerp(1.0, 0.14, pow(max(rowPull, 0.0), 1.25));
		pLocal.x = (px.x - midX) / max(scaleX, 0.04) + hs.x;
		float topY = lerp(windowRect.y, anchor.y - 12.0 * scale, smoothstep(0.18, 0.96, ft));
		pLocal.y = (px.y - topY) / max(lerp(1.0, 0.25, pPull), 0.1);
	}

	float cr = min(8.0 * scale, min(hs.x, hs.y));
	float sdf = RoundRectSdf(pLocal, hs, cr);
	float winMask = saturate(0.5 - sdf);
	float3 bg = BackdropAt(px);
	float3 finalRgb = bg;

	if (winMask > 0.004)
	{
		float2 uv = pLocal / ws;
		float2 orig = isFold ? float2(0.5, 0.0) : (isOpen ? float2(0.5, 0.5) : float2(0.95, 0.06));
		float2 dv = (uv - orig) * float2(aspect, 1.0);
		float dist = length(dv);
		float maxD = length(float2(aspect, 1.0));
		float distN = dist / max(maxD, 1e-4);
		float2 dir = dv / max(dist, 1e-4);

		float ang = atan2(dv.y, dv.x);
		float env = sin(pi * saturate(ft));
		float wobble = 0.018 * sin(ang * 5.0 + ft * 12.0) * env;
		float front = -0.05 + 1.26 * smoothstep(0.0, 0.96, ft) + wobble;
		float s = distN - front;

		float filmAlpha = smoothstep(-0.015, 0.012, s) * winMask;
		float bead = bell((s - 0.022) / 0.036) * env;
		float beadCore = bell((s - 0.010) / 0.014) * env;

		float2 invDir = float2(dir.x / max(aspect, 0.25), dir.y);
		float2 pullUV = uv - invDir * (0.075 * bead);
		float3 col = SampleWindowChromatic(pullUV, invDir * (0.065 * bead));

		float phase = 6.28318 * (s * 6.5 - ft * 2.2 + 0.25 * sin(uv.x * 7.0 + uv.y * 5.0));
		float3 irid = 0.56 + 0.44 * cos(phase + float3(0.0, 2.094, 4.188));
		float filmSheen = bell((s - 0.08) / 0.14) * env * 0.28;

		float2 lp = px / max(scale, 0.5);
		float wake = bell((s + 0.045) / 0.042) * env * winMask;
		float mist = pow(max(sin(lp.x * 0.37 + ft * 18.0) * cos(lp.y * 0.41 - ft * 14.0), 0.0), 10.0) * wake;

		float3 beadRgb = saturate(GlassLight(col, irid * (bead * 0.92 + filmSheen) + beadCore * float3(0.96, 0.99, 1.0) * 0.95));
		finalRgb = saturate(GlassLight(lerp(bg, beadRgb, filmAlpha), mist * irid * 1.4));
	}

	float meet = isOpen ? smoothstep(0.84, 1.0, t) : (kind == 5 ? RestMeet() : LeaveMeet());
	if (meet > 0.0) finalRgb = lerp(finalRgb, FrameAt(px), meet);
	return float4(finalRgb, 1.0);
}

// ---- STYLE 5: "Crystal Origami" (Hinged 3D Triangular Glass Facets Folding Along Glowing Creases) ----
float4 RenderCrystalOrigami(float2 px)
{
	bool isOpen = (kind == 1);
	bool isFold = (kind == 3 || kind == 5);
	float tUse = isOpen ? smoothstep(0.0, 0.84, t) : t;
	float ft = kind == 5 ? ComeToRest(1.0 - tUse) : isOpen ? (1.0 - tUse) : LeaveRest(tUse);

	float2 ws = max(windowRect.zw, float2(1.0, 1.0));
	float2 hs0 = 0.5 * ws;
	float2 c0 = windowRect.xy + hs0;

	float2 center = c0;
	float gScale = 1.0;
	if (isFold)
	{
		float dp = smoothstep(0.28, 0.96, ft);
		center.x = lerp(c0.x, anchor.x, pow(max(dp, 0.0), 1.3));
		center.y = lerp(c0.y, anchor.y, pow(max(dp, 0.0), 1.55)) - 20.0 * scale * sin(pi * dp);
		gScale = lerp(1.0, 0.16, pow(max(dp, 0.0), 1.35));
	}
	else
	{
		float dp = smoothstep(0.32, 0.96, ft);
		gScale = lerp(1.0, 0.22, pow(max(dp, 0.0), 1.35));
	}

	float2 pRel = (px - center) / max(gScale, 0.03);
	float2 n = pRel / max(hs0, float2(1.0, 1.0));
	float pFold1 = smoothstep(0.0, 0.52, ft);
	float pFold2 = smoothstep(0.36, 0.88, ft);
	float fadeOut = 1.0 - smoothstep(0.80, 0.98, ft);
	float env = sin(pi * saturate(ft));

	float cosF2 = max(cos(pFold2 * pi * 0.48), 0.04);
	float2 n2 = float2(n.x / cosF2, n.y / lerp(1.0, 0.65, pFold2));
	float pxScale = min(hs0.x, hs0.y);
	float dCrease = abs(n2.x) + abs(n2.y) - 1.0;
	float diaSdf = dCrease * pxScale;
	float cosF1 = cos(pFold1 * pi * 0.96);
	float2 sgn = float2(n2.x >= 0.0 ? 1.0 : -1.0, n2.y >= 0.0 ? 1.0 : -1.0);

	float3 finalRgb = BackdropAt(px);

	float diaMask = saturate(0.5 - diaSdf * gScale) * fadeOut;
	if (diaMask > 0.004)
	{
		float2 uv = 0.5 + 0.5 * n2;
		float3 col = SampleWindowChromatic(uv, sgn * (0.025 * env));
		float creaseGlow = bell(abs(diaSdf) / max(3.0 * scale, 1.0)) * env;
		float spec = pow(max(sin(pFold2 * pi * 0.9), 0.0), 2.5) * 0.35;
		col = saturate(GlassLight(col, creaseGlow * float3(0.70, 0.94, 1.0) * 0.95 + spec * float3(0.85, 0.96, 1.0)));
		finalRgb = lerp(finalRgb, col, diaMask);
	}

	bool onWingSide = (cosF1 > 0.01) ? (dCrease >= 0.0) : (dCrease <= 0.0);
	if (onWingSide && abs(cosF1) > 0.02)
	{
		float origExceed = dCrease / cosF1;
		float2 nOrig = n2 + sgn * (0.5 * (origExceed - dCrease));
		float cr = min(8.0 * scale, min(hs0.x, hs0.y));
		float boxSdf = RoundRectSdf((0.5 + 0.5 * nOrig) * ws, hs0, cr);
		float wingMask = saturate(0.5 - boxSdf * gScale) * step(0.0, origExceed) * fadeOut;
		if (wingMask > 0.004)
		{
			float2 uvW = 0.5 + 0.5 * nOrig;
			float foldAng = sin(pFold1 * pi);
			float3 wCol = SampleWindowChromatic(uvW, sgn * (0.045 * foldAng));
			float glassAlpha = (cosF1 < 0.0) ? (0.76 * wingMask) : wingMask;
			float glint = foldAng * (0.45 + 0.45 * saturate(1.0 - origExceed * 1.4));
			float hinge = bell(abs(dCrease) * pxScale / max(2.6 * scale, 1.0)) * env;
			wCol = saturate(GlassLight(wCol, glint * float3(0.65, 0.90, 1.0) * 0.58 + hinge * float3(0.94, 0.99, 1.0) * 0.95));
			finalRgb = lerp(finalRgb, wCol, glassAlpha);
		}
	}

	float meet = isOpen ? smoothstep(0.84, 1.0, t) : (kind == 5 ? RestMeet() : LeaveMeet());
	if (meet > 0.0) finalRgb = lerp(finalRgb, FrameAt(px), meet);
	return float4(finalRgb, 1.0);
}

// ---- STYLE 6: "Diamond Cut" (6-Fold Brilliant Gemstone Facets & Spectral Diamond Fire) ----
float4 RenderDiamondCut(float2 px)
{
	bool isOpen = (kind == 1);
	bool isFold = (kind == 3 || kind == 5);
	float tUse = isOpen ? smoothstep(0.0, 0.84, t) : t;
	float ft = kind == 5 ? ComeToRest(1.0 - tUse) : isOpen ? (1.0 - tUse) : LeaveRest(tUse);

	float2 ws = max(windowRect.zw, float2(1.0, 1.0));
	float2 hs0 = 0.5 * ws;
	float2 c0 = windowRect.xy + hs0;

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
	float boxDist = RoundRectSdf(dr + hs0, hs0, cr);
	float sdf = lerp(boxDist, hexDist, morph);
	float alpha = saturate(0.5 - sdf) * (1.0 - smoothstep(0.80, 0.98, ft));

	float3 bg = BackdropAt(px);
	float3 finalRgb = bg;
	if (alpha > 0.004)
	{
		float ang = atan2(dr.y, dr.x);
		float stepA = pi / 3.0;
		float aPos = ang + pi;
		float sector = floor(aPos / stepA);
		float secAng = (sector + 0.5) * stepA - pi;
		float2 facetN = float2(cos(secAng), sin(secAng));
		float modA = aPos - stepA * floor(aPos / stepA);
		float localA = abs(modA - pi / 6.0);
		float distR = length(dr) / max(gemR, 1.0);
		float env = sin(pi * saturate(ft));

		float crown = smoothstep(0.46, 0.54, distR) * morph;
		float2 crownBend = facetN * (0.14 * crown * (distR - 0.45));
		float2 uv = 0.5 + (dr / max(lerp(ws, float2(2.0 * gemR, 2.0 * gemR), morph), float2(2.0, 2.0))) - crownBend;

		float ridgeLine = bell(localA / 0.055) * smoothstep(0.28, 0.55, distR) * morph;
		float tableRing = bell((distR - 0.52) / 0.032) * morph;
		float outerRim  = bell(abs(sdf + 1.2 * scale) / max(2.2 * scale, 1.0)) * env;
		float facetEdge = max(max(ridgeLine, tableRing), outerRim);

		float3 col = SampleWindowChromatic(uv, facetN * (0.065 * (crown * 0.6 + facetEdge)));
		float firePhase = sector * 1.15 + spin * 4.5 + distR * 2.5;
		float3 fire = 0.55 + 0.45 * cos(firePhase + float3(0.0, 2.094, 4.188));
		float facetGlint = pow(max(dot(facetN, normalize(float2(-0.6, -0.8))), 0.0), 3.0) * crown * env;

		col = saturate(GlassLight(col, fire * (facetEdge * 0.72 + facetGlint * 0.45) + (tableRing + outerRim) * float3(0.94, 0.98, 1.0) * 0.75));
		finalRgb = lerp(bg, col, alpha);
	}

	float meet = isOpen ? smoothstep(0.84, 1.0, t) : (kind == 5 ? RestMeet() : LeaveMeet());
	if (meet > 0.0) finalRgb = lerp(finalRgb, FrameAt(px), meet);
	return float4(finalRgb, 1.0);
}

#define MOTION_NATIVE
#include "../Common/MotionLab.hlsli"

float4 main(float4 position : SV_Position) : SV_Target
{
	[branch] if (style >= 7 && style <= 16)
	{
		const bool reverse = kind == 1 || kind == 5;
		float phase = reverse ? ComeToRest(1. - t) : LeaveRest(t);
		float2 destination = kind == 3 || kind == 5 || style >= 15 ? anchor : windowRect.xy + .5 * windowRect.zw;
		float4 animated = MotionLab::Render(style, position.xy, windowRect, destination, phase, true);
		float meet = reverse ? RestMeet() : LeaveMeet();
		if (meet > 0.) animated.rgb = lerp(animated.rgb, FrameAt(position.xy), meet);
		return animated;
	}
	if (style == 3) return RenderBirefringent(position.xy);
	if (style == 4) return RenderSoapUnzip(position.xy);
	if (style == 5) return RenderCrystalOrigami(position.xy);
	if (style == 6) return RenderDiamondCut(position.xy);
	if (style == 2)
	{
		if (kind == 6)
			return CrackedSeam(position.xy);
		if (kind == 3 || kind == 5)
			return CrackedFold(position.xy);
		return CrackedOpen(position.xy);
	}
	if (style == 1)
	{
		if (kind == 6)
			return PrismSeam(position.xy);
		if (kind == 3 || kind == 5)
			return PrismFold(position.xy);
		return PrismOpen(position.xy);
	}
	if (kind == 6)
		return DropletSeam(position.xy);
	if (kind == 3 || kind == 5)
		return DropletFold(position.xy);
	return DropletOpen(position.xy);
}
