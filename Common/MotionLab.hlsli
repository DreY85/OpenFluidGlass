// Fluid and Signature collections. Shared optical model in window-relative design units.
// phaseOff is 0 for the intact window and 1 at the destination, in both compositors.
Texture2D motionAtlas : register(t2);

#ifndef MOTION_NATIVE
// The overlay already computes premultiplied coverage at the end of Render.
float3 GlassLight(float3 base, float3 reflected) { return base + reflected; }
#endif

// Keep the overlay's original addition order. DWM needs the combined peak.
float3 GlassLight(float3 base, float3 tint, float3 specular)
{
#ifdef MOTION_NATIVE
	return GlassLight(base, tint + specular);
#else
	return base + tint + specular;
#endif
}

namespace MotionLab
{
	static float2 p = 0, halfS = 1, dest = 0, extent = 1, screenCenter = 0;
	static const float2 origin = float2(0, 0);
	static float phaseOff = 0, unit = 1, e = 0, coverage = 0;
	static float3 back = 0;
	static bool hasBackdrop = false;

	float EaseUnit(float v) { return smoothstep(0, 1, v); }

	float Hash21(float2 xy)
	{
		float3 v = frac(xy.xyx * .1031);
		v += dot(v, v.yzx + 33.33);
		return frac((v.x + v.y) * v.z);
	}

	float2 Rotate(float2 v, float angle)
	{
		float sn, cs;
		sincos(angle, sn, cs);
		return float2(cs * v.x - sn * v.y, sn * v.x + cs * v.y);
	}

	float BoxDistance(float2 v, float2 b, float r)
	{
		float2 q = abs(v) - b + r;
		return min(max(q.x, q.y), 0.) + length(max(q, 0.)) - r;
	}

	float3 Scene(float2 xy, float blur)
	{
#ifdef MOTION_NATIVE
		return BackdropAt(screenCenter + xy * unit);
#else
		// Transparent overlays have no desktop copy. Reflect the panel itself.
		float2 reflected = saturate(.5 - xy / extent);
		float2 background = saturate((screenCenter + xy * unit) / viewport);
		return hasBackdrop ? backdrop.SampleLevel(linearClamp, background, 0).rgb :
			surface.SampleLevel(linearClamp, reflected, 0).rgb * .55;
#endif
	}

	float3 SamplePanel(float2 uv)
	{
#ifdef MOTION_NATIVE
		return WindowAt(uv);
#else
		return surface.SampleLevel(linearClamp, saturate(uv), 0).rgb;
#endif
	}

	float3 Image(float2 q, float2 xy, float dispersion)
	{
		float2 a = saturate(q / extent + .5);
		float3 rgb = SamplePanel(a);
		if (abs(dispersion) > .015)
		{
			float2 r = dispersion * float2(.004, .0015);
			rgb.r = SamplePanel(a + r).r;
			rgb.b = SamplePanel(a - r).b;
		}
		return rgb;
	}

	float3 Pane(float3 bg, float2 q, float relativeScale, float opacity, float shift, float3 hue)
	{
		float d = BoxDistance(q, halfS, 16.) * relativeScale;
		if (d > 90.) return bg;
		float3 c = bg * (1. - .4 * opacity * exp(-max(0., d) * .042));
		if (d < 2.)
		{
			float rim = exp(-abs(d) * .29);
			float a = opacity * saturate(.5 - d);
			float3 col = GlassLight(Image(q, p, shift), rim * (Scene(p - q * .38, 1.) * .58 + hue * .2));
			col += bell((d + 1.) / .85) * (.27 + .22 * cos(q.y * .024 + q.x * .009));
			coverage = max(coverage, a);
			c = lerp(c, col, a);
		}
		return c;
	}

	float3 BeginMorph(float3 color, float3 hue, float duration)
	{
		if (phaseOff >= duration) return color;
		float m = smoothstep(0., duration, phaseOff);
		float previous = coverage;
		coverage = 0.;
		float3 panel = Pane(back, p, 1., 1., 0., hue);
		coverage = lerp(coverage, previous, m);
		return lerp(panel, color, m);
	}

	float3 TidalCurl()
	{
		float3 mint = float3(.23, 1., .84);
		float u = EaseUnit(phaseOff/.79), s = 1.-.20*u-.797*EaseUnit((phaseOff-.52)/.48);
		float2 bottom = lerp(origin+float2(0, halfS.y), dest, EaseUnit(phaseOff));
		float tilt = .12*e;
		float2 q = Rotate(p-bottom, tilt)/s+float2(0, halfS.y);
		float R = 62.*smoothstep(0., .26, phaseOff)+14.*u;
		float y0 = lerp(-halfS.y, halfS.y, u)+18.*sin(.009*q.x+4.*phaseOff)*e;
		float y = q.y-y0;
		float a = 1.-smoothstep(.955, 1., phaseOff);
		float3 col = back;
		if (y>=0.&&u<1.)col = Pane(col, q, s, a, .18*e, mint);
		if (R<.001)return col;
		float cap = max(abs(q.x)-halfS.x, 0.)/.33;
		float dist = length(float2(y, cap))-R;
		float lip = abs(length(float2((abs(q.x)-halfS.x)/.33, y))-R);
		if (dist>100.)return col;
		col = GlassLight(col, mint*e*.23*exp(-abs(dist)*s*.073));
		if (dist>2./s)return col;
		float h = clamp(y/R, -1., 1.), nz = sqrt(max(0., 1.-h*h)), angle = asin(h);
		float w = saturate((halfS.x-abs(q.x))*.17+1.);
		float2 copy = float2(q.x*(1.-.035*nz), y0-(angle+1.57)*R);
		float3 printed = Image(copy, p, 1.3*h);
		float3 opt = Scene(p+float2(22.*sin(q.x*.008), -h*nz*240.), 1.8);
		float3 tube = lerp(opt, printed, .52*w)*(.7+.4*nz);
		tube = GlassLight(tube, mint*(.06+.45*pow(abs(h), 4.)+.36*bell((h+.59)*8.)+.22*bell((h-.8)*13.)));
		tube = GlassLight(tube, float3(.9, 1., 1.)*(.76*bell((h+.64)*32.)+.45*bell((h-.79)*42.)+.21*bell((h+.22)*7.)));
		tube = GlassLight(tube, float3(.6, .8, 1.)*bell((q.x/extent.x+.64-1.25*phaseOff+h*.06)*17.)*.52);
		float side = length(float2((abs(q.x)-halfS.x)/.33, y))/R;
		if (side<1.)tube = lerp(tube, Scene(p*1.04, 2.)*.55+mint*(.14+.62*pow(.5+.5*cos(side*23.+angle-16.*phaseOff), 7.)), .86);
		tube = GlassLight(tube, float3(.72, 1., .98)*(.75*bell(dist*s)+.8*bell(lip*s)));
		coverage = max(coverage, saturate(.5-dist*s)*a);
		return lerp(col, tube, saturate(.5-dist*s)*a);
	}

	float3 SilkCurrent()
	{
		float3 col = back;
		float k = EaseUnit(phaseOff), b = EaseUnit(phaseOff*1.8), lift = EaseUnit((phaseOff-.12)/.88);
		float count = 22., width = extent.x/count;
		float bend = sin(pi*phaseOff)*(1.-smoothstep(.72, 1., phaseOff));
		[loop] for (int i = 0;i<22;i++)
		{
			float id = float(i), a = (id+.5)/count-.5, phase = id*2.39;
			float top = lerp(origin.y-halfS.y, dest.y, lift)+bend*(sin(phase)*25.+78.*abs(a));
			float bottom = lerp(origin.y+halfS.y, dest.y, dest.y<=origin.y?lift:b)+bend*(14.*sin(phase+2.));
			float span = max(1., bottom-top), v = (p.y-top)/span;
			if (v<-.18||v>1.18)continue;
			float z = saturate(v), curve = sin(pi*z);
			float convergence = lerp(lift, b, z*z*(3.-2.*z));
			float x = lerp(origin.x+a*extent.x, dest.x, convergence)
			+bend*(curve*(sin(phase+z*2.7)*69.+105.*sin(z*4.3+phaseOff*4.)+a*325.)+sin(phase)*33.*(1.-z));
			float r = max(.8, width*.5*(1.-convergence)*(1.-.8*bend));
			float dx = (p.x-x)/r;
			float dist = max(abs(p.x-x)-r, max(top-p.y, p.y-bottom));
			if (dist>44.)continue;
			float3 tint = lerp(float3(.29, .64, 1.), float3(1., .31, .91), .5+.5*sin(phase));
			float bead = (z-frac(phaseOff*1.43+.4*sin(phase)+1.))*span;
			float lum = bell(bead/14.);
			col = GlassLight(col, tint*bend*(.14+.25*lum)*exp(-abs(dist)*.15));
			if (dist<1.)
			{
				float2 q = float2(a*extent.x+dx*width*.5, (z-.5)*extent.y);
				float3 c = Image(q, p+float2(dx*38.*e, 0.), dx*e);
				c = GlassLight(c, tint*bend*(.13+.54*pow(saturate(abs(dx)), 3.)+.39*bell((dx+.39)*6.)+.28*lum));
				c = GlassLight(c, float3(.9, .95, 1.)*lum*bend*(.45+bell(dx*2.)));
				coverage = max(coverage, saturate(.8-dist)*(1.-smoothstep(.93, 1., phaseOff)));
				col = lerp(col, c, saturate(.8-dist)*(1.-smoothstep(.93, 1., phaseOff)));
			}
		}
		return BeginMorph(col, float3(.7, .82, 1.), .09);
	}

	float3 FrostBloom()
	{
		float3 blue = float3(.39, .8, 1.);
		float k = EaseUnit((phaseOff-.28)/.72), s = 1.-.995*k;
		float2 mid = lerp(origin, dest, k);
		float2 q = Rotate(p-mid, .36*k)/s;
		float r = length(q)/halfS.y;
		float edge = BoxDistance(q, halfS, 16.);
		float3 col = back;
		if (edge<80.)
		{
			float2 iceUV  =  q/900.+.5;
			float3 tex = motionAtlas.SampleLevel(linearClamp, iceUV, clamp(-log2(s*unit), 0., 6.)).aaa;
			tex.b = motionAtlas.SampleLevel(linearClamp, iceUV, 4.).a;
			float dendrite = tex.r, halo = tex.b;
			float melt = 1.-smoothstep(.59, .96, phaseOff+.12*r);
			float rad = r+.045*sin(q.x*.12)*cos(q.y*.1)+.08*Hash21(floor(q/3.));
			float bloom = 1.-smoothstep(2.42*phaseOff-.12, 2.42*phaseOff+.11, rad-.31*dendrite);
			float mask = 1.-smoothstep(.34, .84, phaseOff+.22*r-.23*dendrite-.10*halo);
			float2 g = q+e*float2(sin(q.y*.16), cos(q.x*.13))*(3.+dendrite*14.)*bloom;
			col = Pane(col, g, s, mask, e*dendrite, blue);
			float3 c = GlassLight(Scene(p+q*float2(.13, -.29), 2.), .18*blue);
			col = lerp(col, c, .55*mask*bloom*saturate(-edge));
			col = GlassLight(col, bloom*saturate(1.-edge)*(.18*halo*blue+melt*dendrite*float3(.48, .78, 1.)+.19*blue*bell((rad-2.42*phaseOff)*9.))*smoothstep(0., .11, phaseOff)*(1.-smoothstep(.82, 1., phaseOff)));
		}
		if (phaseOff>.18&&phaseOff<1.)
		{
			[loop] for (int i = 0;i<3;i++)
			{
				float n = float(i);
				float2 v = Rotate(p-mid, k*(.2+.22*n))/(1.-.94*k)+float2(0., n*700.-phaseOff*100.);
				float cell = 19.+12.*n;
				float2 h = floor(v/cell);
				float f = Hash21(h);
				float2 local = frac(v/cell)-.18-.64*float2(f, Hash21(h.yx+51.));
				float d = length(local)*cell;
				float spread = length((p-mid)/(halfS+65.))/(1.-.94*k);
				float envelope = smoothstep(.18, .7, phaseOff)*(1.-smoothstep(.76, 1., phaseOff))*(1.-smoothstep(.67, 1.15, spread));
				col = GlassLight(col, envelope*blue*(.3+f)*(.23*bell(d/5.)+1.6*bell(d/(.7+1.4*f))+.6*exp(-min(abs(local.x), abs(local.y))*370.-d*.15)));
			}
		}
		return col;
	}

	float3 AmberEcho()
	{
		float3 col = back;
		float b = smoothstep(.0, .32, phaseOff)*(1.-smoothstep(.8, 1., phaseOff));
		[loop] for (int i = 0;i<6;i++)
		{
			float j = float(i)/5.;
			float k = EaseUnit((phaseOff-.34*(1.-j))/.66);
			float s = 1.-.996*k;
			float2 mid = lerp(origin, dest, k);
			float2 q = Rotate(p-mid, .24*e*(j-.5))/s;
			q.x*=1.+.14*e*q.y/halfS.y;
			float d = BoxDistance(q, halfS, 20.)*s;
			float3 tint = lerp(float3(1., .24, .14), float3(1., .8, .33), j);
			float alpha = (1.-smoothstep(.91, 1., k))*(i==5?1.:b);
			if (d>78.||alpha<.001)continue;
			if (i==5)col = Pane(col, q, s, alpha, e*.45, tint);
			else if (d<0.)
			{
				float3 env = Scene(p-q*.12, 2.);
				coverage = max(coverage, (d>-18.?.66:.24)*alpha);
				col = lerp(col, env, .24*alpha);
				if (d> -18.)col = lerp(col, Image(q, p, 1.), .56*alpha);
			}
			float pulse = bell((phaseOff*1.8+j*.56-1.18)*6.);
			float gleam = pow(.5+.5*cos(atan2(q.y, q.x)*3.-phaseOff*12.+j*3.), 8.);
			col = GlassLight(col, alpha*b*(tint*((.33+pulse*.54)*exp(-abs(d)*.075)+.32*bell((d+8.)/2.))+float3(1., .85, .68)*(.93*bell(d/1.35)+gleam*exp(-abs(d)*.085))));
		}
		return col;
	}

	float3 Spectrum(float x)
	{
		return .56+.44*cos(6.2831853*(x+float3(.06, .68, .39)));
	}

	float Glint(float2 a, float r)
	{
		float2 x = abs(a)/r;
		return exp(-dot(x, x))+.45*exp(-min(x.x, x.y)*6.-max(x.x, x.y)*.25);
	}

	float3 OpalWings()
	{
		float morph = smoothstep(.01, .34, phaseOff);
		float k = smoothstep(.36, 1., phaseOff);
		float life = smoothstep(0., .095, phaseOff)*(1.-smoothstep(.85, 1., phaseOff));
		float2 mid = lerp(origin, dest, k)+float2(54.*sin(6.*phaseOff)*k, 18.*e);
		float2 d = Rotate(p-mid, .215*sin(phaseOff*5.)*e);
		float s = max(.014, (1.-k*.994)*(1.-.145*e));
		float2 b = d/s;
		float beat = cos(phaseOff*16.5-.0018*b.y);
		float flap = lerp(1., .76+.24*beat, morph);
		float2 halfB = lerp(halfS, float2(372., 220.), morph);
		float side = sign(b.x);
		b.x/=flap;
		b.y+=morph*(.113*(1.-beat)*abs(b.x)+9.*cos(b.x*.018-13.*phaseOff));
		float2 q = b*halfS/halfB;
		float2 st = float2(abs(b.x)/372., .5+b.y/440.);
		float3 film = motionAtlas.SampleLevel(linearClamp, st, clamp(1.7-log2(s*flap), 1., 6.5)).rgb*step(max(st.x, abs(2.*st.y-1.)), 1.);
		float angle = atan2(st.y-.5, max(.005, st.x));
		float irid = .43+.19*sin(6.*angle+2.*phaseOff)+.34*st.x+.21*beat+side*.04;
		float3 tint = lerp(float3(.39, .19, .96), float3(.09, .97, .88), .5+.5*cos(irid*7.));
		tint = lerp(tint, float3(1., .28, .72), .6*pow(.5+.5*sin(angle*7.+phaseOff*9.), 3.));
		float edge = BoxDistance(q, halfS, 16.);
		float mask = (1.-smoothstep(.03, .31, phaseOff+.085*length(q/halfS)*e))*(1.-smoothstep(.75, .95, phaseOff));
		float3 col = Pane(back, q, s, mask, morph, tint);
		float a = film.r*morph;
		float streak = bell((st.x+.18*cos(9.*st.y)-frac(phaseOff*1.72)*1.6+.26)*10.);
		coverage = max(coverage, a*(1.-smoothstep(.91, 1., phaseOff)));
		if (a>.001)
		{
			float2 dir = float2(side*(st.x-.45), st.y-.5);
			float2 mirrorPos = p+dir*152.+float2(40.*sin(angle*16.), -93.*beat);
			float3 refraction = Scene(mirrorPos, 1.);
			float3 img = Image(q+22.*dir+12.*sin(10.*st.yx+beat), mirrorPos, 1.3);
			float3 pane = GlassLight(lerp(img, refraction, .33), tint*(.16+.42*st.x+.08*cos(65.*angle+st.x*5.)));
			pane = GlassLight(pane, tint*.42*streak+.1*Spectrum(irid));
			col = lerp(col, pane, a*(1.-smoothstep(.91, 1., phaseOff)));
		}
		col = GlassLight(col, life*(film.g*(.19+.57*tint)*(.5+streak)+film.b*(.4+.68*tint)+.28*tint*bell(b.x/6.)*bell(b.y/87.)));
		float2 trail = (p-mid)/float2(1., .62);
		float distanceToCore = length(trail);
		float2 dust = trail-float2(0., phaseOff*230.);
		float2 cell = floor(dust/35.);
		float seed = Hash21(cell);
		float2 pos = (frac(dust/35.)*35.)-float2(5.+24.*seed, 5.+24.*Hash21(cell.yx+53.));
		col = GlassLight(col, life*(.6*tint+.35)*Glint(pos, .6+1.6*seed)*smoothstep(.6, .95, seed)*bell((distanceToCore-304.*s)/118.)*(.54+.46*sin(seed*54.+phaseOff*28.)));
		return col;
	}

	float3 GyroGlass()
	{
		float k = smoothstep(.22, 1., phaseOff), fade = smoothstep(.02, .23, phaseOff)*(1.-smoothstep(.84, 1., phaseOff));
		float2 mid = lerp(origin, dest, k)+float2(0., 12.*e);
		float2 d = p-mid;
		float s = max(.003, 1.-smoothstep(.0, .89, phaseOff));
		s*=1.-.25*smoothstep(0., .19, phaseOff);
		float f = 1.-.67*e*e;
		float2 q = Rotate(d/s, .69*e);
		q.x/=f;
		float3 col = Pane(back, q, s, 1.-smoothstep(.64, .85, phaseOff), e*.52, float3(.12, .98, .89));
		float radius = lerp(251., .3, k);
		float depth = -1000.;
		float3 nearRing = 0.0;
		float opacity = 0.;
		[loop] for (int i = 0;i<3;i++)
		{
			float id = float(i);
			float r = radius*(1.-.076*id);
			float beta = .25+id*1.047+phaseOff*(i==1?-3.3:2.55);
			float2 local = Rotate(d, beta);
			float minor = .40+.18*sin(8.*phaseOff+id*2.15);
			float2 v = float2(local.x, local.y/minor);
			float ang = atan2(v.y, v.x+.0001);
			float2 normal = normalize(float2(v.x, v.y/minor)+.001);
			float dist = (length(v)-r)/length(float2(cos(ang), sin(ang)/minor));
			float z = sin(ang)*r*sqrt(1.-minor*minor);
			float thick = max(.4, r*.039)*(1.+.22*sin(ang));
			float edge = abs(dist)-thick;
			if (edge>64.)continue;
			float3 tint = i==0?float3(.08, 1., .79):i==1?float3(.08, .65, 1.):float3(.68, 1., .94);
			float spot = pow(.5+.5*cos(ang*3.+id*1.3-15.*phaseOff), 19.);
			float2 orb = float2(cos(14.*phaseOff+id*2.1), sin(14.*phaseOff+id*2.1)*minor)*r;
			float spark = Glint(local-orb, 5.+id);
			float visible = z<0.?smoothstep(-2., 10., BoxDistance(q, halfS, 16.)*s):1.;
			col = GlassLight(col, fade*tint*visible*(.18*exp(-abs(edge)*.083)+.55*spot*exp(-abs(edge)*.049)+spark*1.8));
			if (edge<1.&&z>=depth&&visible>.01)
			{
				depth = z;
				float x = clamp(dist/thick, -1., 1.);
				float2 offset = Rotate(normal, -beta)*(x*78.+17.);
				float3 through = Scene(p+offset, 1.);
				float2 src = Rotate((d+offset*.68)/s, .69*e);
				src.x/=f;
				if (z>0.&&BoxDistance(src, halfS, 14.)<0.)through = Image(src, p+offset, 1.1*x);
				nearRing = GlassLight(through*.8, tint*(.19+.48*abs(x)+spot*.59), float3(.73, .97, 1.)*(.74*bell((x+.48)*7.)+.6*bell((x-.86)*12.)+spark));
				opacity = fade*saturate(.55-edge)*visible;
			}
		}
		coverage = max(coverage, opacity);
		col = lerp(col, nearRing, opacity);
		float h = length(d);
		float core = max(.1, radius*.32);
		float2 n = d/core;
		float shine = fade*smoothstep(.22, .44, phaseOff);
		float nd = length(n);
		if (nd<1.)
		{
			float3 shell = GlassLight(Scene(p-n*145., 1.), .2*float3(.11, .77, 1.));
			shell = GlassLight(shell, float3(.3, 1., .98)*(.73*pow(nd, 6.)+bell(length(n+float2(.34, .61))*8.)));
			col = lerp(col, shell, .52*shine);
		}
		col = GlassLight(col, shine*float3(.15, .83, 1.)*.39*exp(-abs(h-core)*.23));
		col = GlassLight(col, fade*float3(.37, 1., .86)*(.32*exp(-h/52.)+.65*Glint(d, 12.)+.29*bell((h-.245*radius)/3.2)));
		return col;
	}

	float3 PearlDrift()
	{
		float form = smoothstep(.0, .27, phaseOff);
		float life = 1.-smoothstep(.89, 1., phaseOff);
		float3 col = back;
		float2 grid = extent.x>600.?float2(7., 4.):float2(5., 5.);
		float2 tile = extent/grid;
		float depth = -1.;
		float3 pearl = 0.0;
		float alpha = 0.;
		[loop] for (int i = 0;i<28;i++)
		{
			float id = float(i);
			if (id>=grid.x*grid.y)break;
			float2 cell = float2(fmod(id, grid.x), floor(id/grid.x));
			float2 orig = (cell+.5)*tile-halfS;
			float seed = Hash21(cell+4.18), h = Hash21(cell.yx*2.3+6.);
			float k = smoothstep(.19+.24*seed, .82+.18*seed, phaseOff);
			float pulse = sin(pi*k);
			float2 base = lerp(origin+orig, dest, k);
			float2 mid = base+form*(1.-k)*(float2((seed-.5)*67., (h-.5)*54.)+float2(.13, .04)*orig)+pulse*float2(95.*sin(seed*9.+phaseOff*4.), -105.*h)+float2(0., 14.*sin(8.*phaseOff+seed*14.)*e);
			float scale = (1.-k)*(.29+.78*h);
			float r = lerp(min(tile.x, tile.y)*.5, min(tile.x, tile.y)*.5*scale, form);
			if (r<.55)continue;
			float2 v = p-mid;
			if (max(abs(v.x), abs(v.y))>max(tile.x, tile.y)*.55+30.)continue;
			float dist = lerp(BoxDistance(v, tile*.5, 1.5), length(v)-r, form);
			float2 sparkPos = v-r*float2(cos(seed*5.+phaseOff*4.), sin(seed*5.+phaseOff*4.))*.94;
			col = GlassLight(col, life*form*float3(1., .76, .86)*Glint(sparkPos, 2.4)*pow(.5+.5*cos(phaseOff*26.+h*31.), 6.));
			float z = h+.1*pulse;
			float3 tint = lerp(float3(1., .35, .61), float3(.51, .8, 1.), seed);
			col = GlassLight(col, tint*form*life*.17*exp(-abs(dist)*.13)*saturate(r/11.));
			if (dist<1.&&z>depth)
			{
				float2 n = v/r;
				float rr = saturate(dot(n, n)), nz = sqrt(1.-rr);
				float2 bend = v*(.53-.36*nz);
				float2 local = lerp(v, bend*tile.x/max(r, 1.), form);
				float3 img = Image(orig+local, p+30.*n, form*rr*1.4);
				float3 env = Scene(p-float2(125., 192.)*n*nz, 1.);
				float3 sky = Scene(float2(600., 188.)+n*float2(460., 200.), 2.);
				float rim = pow(1.-nz, 1.9);
				float spec = bell(length((n-float2(-.33, -.54))*float2(7., 12.)))+.7*bell(length(n-float2(-.17, -.63))*24.);
				float edgeLight = bell((length(n-float2(-.11, -.14))-.99)*25.)*saturate(n.y+.35);
				float3 hue = Spectrum(.36*n.y+.6*seed+.24*n.x+.34*phaseOff);
#ifdef MOTION_NATIVE
				// These two reflections can be the same bright desktop. Match the
				// overlay's .55 reflection weight at high brightness only.
				float3 reflection = env*.43+sky*.25;
				float exposure = dot(reflection, float3(.2126, .7152, .0722))/.68;
				float3 orb = img*.48+reflection*(1.-.45*smoothstep(.22, .82, exposure))+.08*tint;
#else
				float3 orb = img*.48+env*.43+sky*.25+.08*tint;
#endif
				orb = GlassLight(orb, tint*(.08+.5*rim)+hue*(.06+.55*rim+.37*edgeLight));
				orb = GlassLight(orb, float3(.96, .96, 1.)*(1.5*spec+.21*bell((n.y+.6)*7.)*saturate(.7-n.x)+.64*edgeLight+.66*bell((sqrt(rr)-.96)*42.)));
				pearl = lerp(img, orb, form);
				depth = z;
				alpha = saturate(.6-dist)*life*saturate(r/2.);
			}
		}
		coverage = max(coverage, alpha);
		col = lerp(col, pearl, alpha);
		float a0 = smoothstep(.15, .98, phaseOff);
		float2 u = (p-lerp(origin, dest, a0))/(1.-.92*a0);
		float2 bubbles = u+float2(21.*sin(phaseOff*12.+u.y*.01), 245.*phaseOff);
		float2 c = floor(bubbles/45.);
		float rand = Hash21(c);
		float bead = length((frac(bubbles/45.)*45.)-9.-float2(22.*rand, 24.*Hash21(c.yx-2.7)));
		float region = length(u/halfS);
		float mist = e*(1.-smoothstep(.91, 1.4, region))*smoothstep(.42, .82, rand);
		col = GlassLight(col, mist*float3(1., .53, .81)*(.55*bell((bead-(rand-.34)*11.)/1.1)+.26*bell(bead/8.)));
		return BeginMorph(col, float3(.7, .82, 1.), .115);
	}

	float3 MoltenGold()
	{
		float3 honey = float3(1., .45, .07), whiteGold = float3(1., .94, .61);
		float k = smoothstep(.03, 1., phaseOff);
		float melt = smoothstep(.0, .45, phaseOff);
		float life = smoothstep(.0, .18, phaseOff)*(1.-smoothstep(.81, 1., phaseOff));
		float level = lerp(origin.y+halfS.y, dest.y, k);
		float width = halfS.x*(1.-.998*smoothstep(.21, 1., phaseOff));
		float xmid = lerp(origin.x, dest.x, k);
		float2 water = p-float2(xmid, level);
		float x = water.x/max(width, 1.);
		float rad = length(water*float2(1., 5.9));
		float ring = rad/max(width, 1.);
		float ripple = sin(.125*rad-28.*phaseOff+2.*sin(6.*x));
		float wave = life*(5.*sin(8.*x+7.*phaseOff)+2.*ripple+2.*sin(26.*x-11.*phaseOff));
		float y = water.y-wave;
		float a = x*(1.+melt*.26*bell((y+64.)/68.))+.029*life*sin(.024*y+7.*phaseOff+4.*x);
		float ridges = sin(a*8.+phaseOff*6.)+.41*sin(a*17.-phaseOff*5.)+.17*sin(a*29.+phaseOff*7.);
		float stretch = lerp(1., .83-.17*x*x+.117*ridges, melt);
		float height = extent.y*(1.-.997*smoothstep(.05, .81, phaseOff))*max(.025, stretch);
		float top = -height+min(.3*height, life*34.)*(1.-sqrt(max(0., 1.-pow(abs(a), 6.))));
		float2 q = float2(a*halfS.x, (.5+y/max(1., height))*extent.y);
		float dist = max((abs(a)-1.)*width, max(y, top-y));
		float light = bell((y-top)/5.)*(1.-smoothstep(.7, .82, phaseOff));
		float3 col = back;
		if (ring<1.48&&life>0.)
		{
			float m = smoothstep(0., .6, phaseOff)*(1.-smoothstep(.75, 1.33, ring));
			float reflectY = abs(y)*5.+13.*ripple;
			float3 refl = Image(float2(x*halfS.x+11.*ripple, halfS.y-reflectY), p+float2(11., -2.*water.y), .5);
			coverage = max(coverage, m*.69);
			col = lerp(col, refl+.12*honey, m*.69);
			col = GlassLight(col, m*(honey*(.29+.42*ripple*ripple)+whiteGold*.79*pow(.5+.5*ripple, 14.)));
			[loop] for (int i = 0;i<3;i++)
			{
				float z = frac(phaseOff*2.65+float(i)/3.);
				col = GlassLight(col, life*whiteGold*(1.-z)*bell((rad-width*1.37*z)/4.));
			}
		}
		if (dist<2.&&height>.5)
		{
			float v = sin(15.*a+.015*y+7.*phaseOff)+.58*sin(a*24.-phaseOff*8.)+.25*sin(37.*a+.05*y);
			float3 orig = Image(q, p+float2(41.*v, 20.*ridges), melt*v);
			float3 env = Scene(p+float2(v*167., ridges*99.), 2.);
			float spec = bell((v-.52)*6.)+.36*bell((v+.7)*4.);
			float crest = bell((y-top-9.)/5.);
			float baseLight = bell((y+24.)/16.);
			float3 molten = GlassLight(orig*.55+env*.4, honey*(.21+.135*v), whiteGold*(.63*spec+.29*bell((y-top)/17.)+.72*crest+.24*baseLight));
			molten = GlassLight(molten, honey*.65*bell((v+.3)*10.)*life);
			coverage = max(coverage, saturate(.75-dist)*(1.-smoothstep(.72, .86, phaseOff)));
			col = lerp(col, lerp(orig, molten, melt), saturate(.75-dist)*(1.-smoothstep(.72, .86, phaseOff)));
		}
		col = GlassLight(col, life*(honey*(.52*exp(-abs(dist)*.059)+.5*exp(-abs(y)/20.)*saturate(1.-abs(x)))+whiteGold*(.76*bell(dist/2.)+.5*light*saturate((1.-abs(a))*24.))));
		col = GlassLight(col, life*whiteGold*.55*Glint(float2(water.x-.45*width*cos(phaseOff*9.), y), 10.));
		return BeginMorph(col, whiteGold, .105);
	}

#include "CinematicMotion.hlsli"

#ifndef MOTION_NATIVE
	// The picture lies still for this much of the way, while the flat picture and the style trade places. The two used to
	// mix while the style was already turned by up to 6 degrees, and the menu showed double for a frame.
	static const float restFor = .05;

	// LeaveRest of WindowDroplet.PS.hlsl: still up to restFor, then it gathers speed. From 25% on it is where it would
	// have been without the wait. An opening runs the same way backwards, so it comes to rest softly.
	float LeaveStill(float way)
	{
		const float slows = .25, span = slows - restFor;
		if (way >= slows) return way;
		float u = saturate((way - restFor) / span);
		return u * u * (3. * slows - span + u * (span - 2. * slows));
	}
#endif

	float4 Render(uint id, float2 pixel, float4 bounds, float2 target, float phase, bool opaque)
	{
		phaseOff = saturate(phase);
#ifndef MOTION_NATIVE
		const float way = phaseOff;
		if (!opaque) phaseOff = LeaveStill(way);
#endif
		hasBackdrop = opaque;
		coverage = 0;
		screenCenter = bounds.xy + bounds.zw * .5;
		unit = max(.01, min(bounds.z / 744., bounds.w / 440.));
		extent = max(bounds.zw / unit, 1.);
		halfS = .5 * extent;
		p = (pixel - screenCenter) / unit;
		dest = (target - screenCenter) / unit;
		e = sin(pi * phaseOff);
		back = 0;
		if (opaque) back = Scene(p, 0.);
		if (phaseOff >= 1.) return float4(back, opaque ? 1. : 0.);
		float3 col = back;
		[branch] if (id == 7) col = TidalCurl();
		else if (id == 8) col = SilkCurrent();
		else if (id == 9) col = FrostBloom();
		else if (id == 10) col = AmberEcho();
		else if (id == 11) col = OpalWings();
		else if (id == 12) col = GyroGlass();
		else if (id == 13) col = PearlDrift();
		else if (id == 14) col = MoltenGold();
		else if (id == 15) col = SparkPortal();
		else if (id == 16) col = Incursion();
		float3 tint = id == 7 || id == 12 ? float3(.23, 1., .86) :
			id == 9 ? float3(.43, .83, 1.) : id == 13 ? float3(1., .46, .63) :
			id == 10 || id == 14 ? float3(1., .57, .17) : float3(.76, .44, 1.);
		float2 delta = p - dest;
		if (id < 15) col = GlassLight(col, tint * bell((phaseOff - .90) / .068) * smoothstep(0., .06, 1. - phaseOff) *
			(.8 * exp(-length(delta * float2(.52, 1.)) * .038) + .54 * bell(delta.y / 1.7) * bell(delta.x / 76.)));
		float endFade = smoothstep(.96, 1., phaseOff);
		if (opaque) return float4(lerp(col, back, endFade), 1.);
		// The DirectComposition surface expects premultiplied color, including glints.
		col = saturate(col);
		float alpha = max(coverage, max(col.r, max(col.g, col.b)));
		float4 overlay = float4(col, saturate(alpha)) * (1. - endFade);
#ifndef MOTION_NATIVE
		if (way < restFor)
		{
			float2 uv = (pixel - bounds.xy) / bounds.zw;
			float4 original = surface.SampleLevel(linearClamp, saturate(uv), 0) * (all(uv >= 0.) && all(uv <= 1.));
			overlay = lerp(original, overlay, smoothstep(0., restFor, way));
		}
#endif
		return overlay;
	}
}
