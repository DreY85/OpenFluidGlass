// Included inside MotionLab. Only the scenery and the spark field are textures.
// All panel coordinates, light paths and masks are evaluated at the current pose.
static const float3 blueArc = float3(.075, .75, 1.);
static const float3 redArc = float3(1., .08, .23);
static const float3 fire = float3(1., .302, .028);

float3 SkyTint(float x)
{
	return lerp(blueArc, redArc, smoothstep(-100., 100., x)) + float3(.29, .09, .49) * bell(x / 166.);
}

float Noise1(float x, float seed)
{
	float k = floor(x);
	return lerp(Hash21(float2(k, seed)), Hash21(float2(k + 1., seed)), frac(x)) - .5;
}

float3 LensFlare(float2 q, float3 rgb)
{
	float r = length(q);
	return float3(.91,.95,1.) * bell(r / 3.) + rgb * (bell(r / 9.) + .42 * bell(r / 29.)
		+ .23 * bell(r / 64.) + .81 * bell(q.y / 1.24) * bell(q.x / 65.));
}

// A short stroke between the actual button and the window. A coincident
// target denotes a missing button and suppresses only the external stroke.
float3 Filament(float u, float2 endpoint, bool electric)
{
	float2 ray = endpoint - dest;
	float len = length(ray);
	if (len < 1. || u >= .245) return 0.;
	float2 axis = ray / len;
	float2 q = p - dest;
	float d = dot(q, axis), x = dot(q, float2(-axis.y, axis.x));
	if (abs(x) > 74. || d < -45. || d > len + 44.) return 0.;
	float env = smoothstep(0., .025, u) * (1. - smoothstep(.124, .245, u));
	float f = saturate(d / len);
	float taper = smoothstep(0., .14, f) * (1. - smoothstep(.78, 1., f));
	float jag = Noise1(d*.044, 73.) + .48*Noise1(d*.094, 58.) + .24*Noise1(d*.21, 31.);
	float bend = electric ? min(21., len*.063)*jag : 3.8*sin(f*9.4 + u*11.);
	float dx = x - bend*taper;
	float tip = smoothstep(.012, .111, u)*len;
	float mask = smoothstep(-1., 1., d)*(1. - smoothstep(tip-1., tip+3., d));
	float3 hue = electric ? lerp(blueArc, float3(.68,.21,1.), f) : fire;
	float3 beam = hue * (.95*bell(dx/1.61)+.39*bell(dx/4.)+.18*bell(dx/12.))
		+ float3(.86,.91,1.)*bell(dx/.78);
	float3 flash = LensFlare(q, electric ? blueArc : fire) * (.54 + .47*bell((u-.04)/.034));
	return env*(beam*mask + flash + .62*LensFlare(float2(x, d-tip), hue));
}

float3 LivePane(float3 under, float u, float side)
{
	bool twin = side != 0.;
	float enter = smoothstep(.508, .605, u);
	if (enter <= 0.) return under;
	float split = 1. - smoothstep(.611,.85,u);
	float drift = sin(pi*smoothstep(.508,.85,u))*(1.-smoothstep(.667,.818,u));
	float zoom = .04+.96*smoothstep(.501,.883,u);
	float2 q = p / halfS;
	q -= side*drift*float2(.406,.15);
	q = Rotate(q, side*.117*drift);
	float yaw = twin ? -side*(.78*split+.086*drift)*(1.-smoothstep(.69,.816,u)) : .49*sin(split*pi);
	float sn, cs;
	sincos(yaw,sn,cs);
	q.x /= max(.24,cs+q.x*.6*sn);
	q.y *= 1.-q.x*.6*sn;
	q /= zoom;
	q *= 1.-split*.103*bell(length(q)*1.12);
	float edge = BoxDistance(q*halfS,halfS,9.)*zoom;
	if (edge > 36.) return under;
	float opacity = enter*(side>0. ? 1.-smoothstep(.756,.845,u) : 1.);
	float3 tint = twin ? (side<0. ? blueArc : redArc) : fire;
	float3 rim = lerp(float3(.45,.78,1.),tint,split);
	float3 col = under * (1.-.44*opacity*exp(-max(edge,0.)*.057));
	float hit = bell((u-.844)/.059);
	if (edge < 1.)
	{
		float3 panel = SamplePanel(.5+.5*q);
		panel = lerp(panel,panel*(.68+1.46*tint)+tint*.082,split*.58);
		float sheen = (.5+.5*q.x)-.29*(.5+.5*q.y)-(u-.708)*5.97+.19;
		float3 light = rim*(.19*bell(sheen/.145)+.053*bell((sheen+.26)/.044));
		light += (twin ? SkyTint(q.x*300.) : fire)*hit*.47*bell(edge/17.);
		float a = opacity*saturate(.5-edge)*(1.-.19*split);
		coverage = max(coverage,a);
		col = lerp(col, GlassLight(panel,light),a);
	}
	return GlassLight(col,opacity*(rim*(.17+.77*split)*exp(-abs(edge)*.19)
		+.58*float3(.88,.96,1.)*bell((edge+.76)/.72)+rim*.12*bell(edge/12.)));
}

// Upper half of the compressed atlas: two skylines and the eclipse.
// Lower left: planet and lake. Lower right: additive spark streaks.
float3 Celestial(float2 uv, float2 tile, float2 span, float lod)
{
	float2 guard = exp2(lod)/2048.;
	return motionAtlas.SampleLevel(linearClamp,clamp(tile+span*uv,tile+guard,tile+span-guard),lod).rgb;
}

float3 SparkPortal()
{
	float u = 1.-phaseOff;
	// Only the pane itself is guaranteed to fit every DWM/overlay surface.
	// Reserve space for the spray on the short axis, even at a monitor edge.
	float shortHalf = min(halfS.x,halfS.y);
	float R = shortHalf*.76;
	float3 streak = Filament(u,float2(0.,R),false);
	float morph = smoothstep(.65,.92,u);
	float2 box = lerp(float2(R,R),halfS,morph);
	float d = BoxDistance(p,box,lerp(R,9.,morph));
	// Use the contour distance, not a rectangular screen mask. The sparks
	// follow the ring as it unfolds. Leave the external button stroke alone.
	float room = (shortHalf-R)*(1.-morph);
	float reach = clamp(room-2.,1.,149.);
	float falloff = (1.-smoothstep(.48*reach,reach,d))*smoothstep(2.,14.,room);
	if (d>149.) return GlassLight(back,streak);
	float progress = smoothstep(.069,.357,u);
	float a = atan2(p.x,R*.000001+p.y);
	float k = frac(a/(2.*pi)+1.);
	float arc = lerp((1.-smoothstep(progress-.012,progress+.006,k))*smoothstep(0.,.016,k),1.,smoothstep(.953,1.,progress));
	float life = smoothstep(.04,.11,u)*(1.-smoothstep(.823,.97,u));
	float spin = u*2.65;
	float3 col = back;
	float lod = clamp(log2(max(.001,1.22/unit)),0.,4.);
	float fill = R*smoothstep(.172,.374,u);
	float dist = length(p)-fill;
	float lens = smoothstep(.176,.265,u)*(1.-smoothstep(.635,.866,u));
	if (dist<3. && lens>0.)
	{
		float2 coord = p/R;
		float2 uv = .5+coord*(.402+.029*sin(spin*1.6)+.02*bell(dist/13.)) + .014*float2(sin(spin),cos(spin));
		float3 night = Celestial(uv,0.,.5,lod);
		night = night*float3(.87,.94,1.)+blueArc*(.22*bell(dist/12.)+.45*bell(dist/1.4));
		float opacity = lens*saturate(.5-dist);
		coverage = max(coverage,opacity);
		col = lerp(col,night,opacity);
	}
	float3 light = streak;
	if (life>0. && abs(d)<149.)
	{
		float w = d/(1.-.56*morph);
		float wiggle = sin(a*7.-spin*8.)+.42*sin(a*22.+spin*11.);
		float hot = 0.;
		[unroll] for (int j=0; j<4; ++j)
		{
			float z = (float)j;
			float lineD = w-wiggle*(.86+.25*z)-(z-1.42)*2.1-(1.+1.47*z)*sin(a*(5.+z)+spin*(7.-z*3.)+z*23.);
			hot += bell(lineD/.91)*(.68+.32*sin(a*(17.+z)+spin*(4.+z)));
		}
		float3 ring = fire*(.82*bell(w/7.)+.39*bell(w/21.)+.108*bell(w/69.));
		ring += float3(1.,.61,.12)*hot + float3(1.,.86,.48)*bell((w-wiggle)/1.21);
		float2 polar = float2(sin(a),cos(a));
		float speed = spin*1.31;
		// Compress only the outward tails. Limit compression as the rim fades
		// so fine sparks don't alias during the handoff to the live window.
		float spray = d+max(d,0.)*(149./max(reach,46.)-1.);
		float s = .305+spray/720.;
		float3 sparks = Celestial(.5+s*Rotate(polar,speed),.5,.5,lod);
		sparks += Celestial(.5+(s+.011*sin(7.*a+spin))*Rotate(polar,speed*.62+1.7),.5,.5,lod)*.8;
		light += falloff*life*arc*(ring+sparks*1.3)*(1.-smoothstep(99.,149.,abs(d)));
	}
	float2 tip = R*float2(sin(progress*2.*pi),cos(progress*2.*pi));
	light += falloff*LensFlare(p-tip,fire)*smoothstep(.048,.09,u)*(1.-smoothstep(.333,.405,u));
	col = GlassLight(col,light);
	return LivePane(col,u,0.);
}

float3 Incursion()
{
	float u = 1.-phaseOff;
	float3 bolt = Filament(u,origin,true);
	float edge = BoxDistance(p,halfS,8.);
	if (edge>=0.) return GlassLight(back,bolt);
	float2 pos = p/halfS*float2(897.,558.);
	float2 q = Rotate(pos,.279+.054*sin(3.7*u));
	float life = smoothstep(.013,.134,u)*(1.-smoothstep(.77,.951,u));
	float spread = smoothstep(.074,.41,u)*(1.-smoothstep(.59,.907,u));
	float reach = 827.*smoothstep(.025,.229,u)*(1.-smoothstep(.64,.924,u));
	float x = abs(q.x);
	float ridge = Noise1(q.x*.008,13.)*52.+Noise1(q.x*.023,43.)*24.+Noise1(q.x*.061,18.)*9.;
	float y = q.y - ridge;
	float j = sign(y);
	float wav = Noise1(q.x*.009,57.*j)*72.+Noise1(q.x*.031,38.*j)*36.+Noise1(q.x*.14,66.*j)*13.;
	float w = 369.*sqrt(saturate(1.-(x*x)/(reach*reach+.01)));
	float d = max(abs(y)-(w+(26.+wav+46.*sin(q.x*.008+u+j))*smoothstep(0.,126.,reach-x))*spread,x-reach);
	float3 col = back;
	float3 tint = SkyTint(q.x);
	float rim = smoothstep(0.,112.,reach-x)*life;
	if (d<2. && spread>.001)
	{
		float2 stretch = halfS/float2(897.,558.);
		float2 circle = p/min(stretch.x,stretch.y);
		float2 v = lerp(circle,pos,smoothstep(152.,394.,length(circle)));
		v = Rotate(v,(u-.435)*.22)/(1.+.44*(u-.435));
		v += v*.04*bell(d/17.);
		float lod = clamp(log2(max(1.,2048./(extent.x*unit))),0.,5.);
		float3 scene = Celestial(.5+v/float2(1800.,1120.),0.,float2(1.,.5),lod)*1.29;
		float a = saturate(.5-.42*d)*smoothstep(.001,.13,spread)*life;
		coverage = max(coverage,a);
		col = lerp(col,scene,a);
	}
	float power = .73+.42*Noise1(q.x*.03+u*5.,24.);
	float3 glow = (tint*(1.12*bell(d/2.5)+.46*bell(d/14.)+.17*bell(d/57.))+.67*bell(d/1.63))*rim*power;
	glow += LensFlare(p,float3(.72,.74,1.))*.86*bell((u-.53)/.043);
	col = GlassLight(col,glow);
	col = LivePane(col,u,-1.);
	col = LivePane(col,u,1.);
	// Free glass slivers reflect the two skies without crossing the window.
	float2 cell = (pos+float2(172.,-288.)*u)/85.;
	float2 id = floor(cell);
	float n = Hash21(id);
	if (n>.53 && abs(d)<196. && spread>.04)
	{
		float2 v = Rotate(frac(cell)-.5,n*24.+u*9.);
		float r = abs(v.x)*.51+abs(v.y);
		float size = .022+.10*(n-.53);
		float shine = bell((r-size)/.015);
		col = GlassLight(col,(.41*tint+.25)*shine*spread*(.64+.35*sin(n*84.+u*17.)));
	}
	float fade = lerp(28.,.65,smoothstep(.744,.871,u));
	float mask = smoothstep(0.,fade,-edge);
	coverage *= mask;
	return GlassLight(lerp(back,col,mask),bolt);
}

