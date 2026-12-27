// The cockpit of Battlezone's 1998 intro film (intro_cockpit.cpp). SM4 for DX11, SM3=1 for DX9.
// The mesh is built around the pilot's eye (x left, y up, z ahead) and drawn straight in view space: its node only says
// where to cull it, and the picture keeps the film's own field of view whatever the player's is.
// uv0 = place in the atlas, uv1.x = part: 0 still, 1 ball, 2 rolls with the ball, 3 screen, 4 hull bar, 5 ammo bar, 6..9 compass plates N E S W (built at the origin).
// dashState = hull 0..1, ammo 0..1, scrap, pilots. dashRoll = the ball's turn (quaternion).
// dashView = heading (clockwise from north, radians), radar static 0..1, hull warning 0..1, ammo warning 0..1.
#ifdef SM3
#define POS POSITION
#define OUT COLOR
#define TEX(n, r) uniform sampler2D n : register(s##r)
#define T(n, q) tex2D(n, q)
#define TL(n, q) tex2Dlod(n, float4(q, 0, 0))
#else
#define POS SV_POSITION
#define OUT SV_TARGET
#define TEX(n, r) uniform Texture2D n : register(t##r), uniform SamplerState n##Sampler : register(s##r)
#define T(n, q) n.Sample(n##Sampler, q)
#define TL(n, q) n.SampleLevel(n##Sampler, q, 0)
Texture2D<float> crHdrLinearFlag : register(t30);      // set while OpenShim's HDR pipeline wants linear output; texel 2 = its fixed exposure
Texture2D<float> autoExposure : register(t29);         // its automatic exposure, 0 while there is none
#endif
static const float F = 508.10622;                       // film pixels: u right, v down, straight ahead = (445, 342.5)
static const float3 BALL = float3(-0.5344552, -0.4237205, 0.93);
// The circle the compass plates ride in the film: centre, a radius to the right, a radius ahead, where straight ahead is on it.
static const float3 RIM = float3(.47754, -.32367, .82), RIMR = float3(-.22637, -.05143, 0), RIMA = float3(-.00586, .02578, .23062);
static const float AHEAD = 2.17817;
struct V { float4 pos : POS; float2 uv : TEXCOORD0; float4 at : TEXCOORD1; float3 n : TEXCOORD2; };

float3 turn(float4 q, float3 p) { return p + 2 * cross(q.xyz, cross(q.xyz, p) + q.w * p); }
float2 film(float3 p) { return float2(445 - F * p.x / p.z, 342.5 - F * p.y / p.z); }

V dash_vs(float4 position : POSITION, float3 normal : NORMAL, float2 uv0 : TEXCOORD0, float4 uv1 : TEXCOORD1,
          uniform float4x4 projMat, uniform float4 dashRoll, uniform float4 dashView)
{
    V o; float3 p = position.xyz; o.n = normal;
    if (abs(uv1.x - 1.5) < 1) { p = BALL + turn(dashRoll, p - BALL); o.n = turn(dashRoll, normal); }
    if (uv1.x > 5.5) { float s, c; sincos(AHEAD + dashView.x - (uv1.x - 6) * 1.5707963, s, c); p = (p * .88 + RIM + c * 1.06 * RIMR + s * RIMA) * .5; }      // half as far and half the size: the same picture, in front of the rim
    o.at = float4(p, uv1.x); o.uv = uv0;
    o.pos = mul(projMat, float4(-p.x, p.y, -p.z, 1));
    o.pos.xy *= 1.6003345 / abs(projMat[1][1]);
    return o;
}

float3 toLinear(float3 c) { c = max(c, 0); return lerp(c / 12.92, pow((c + .055) / 1.055, 2.4), step(.04045, c)); }
float3 toScreen(float3 c) { c = max(c, 0); return lerp(c * 12.92, 1.055 * pow(max(c, 1e-6), 1 / 2.4) - .055, step(.0031308, c)); }
// The HDR pipeline's tone curve (AcesFilmic with its shadow toe, dx11_hdr_pipeline.cpp) run backwards, so the picture
// keeps the film's colours. Its InverseAcesWithToe blends the two inverses; three Newton steps make that exact.
float3 tone(float3 x) { float3 k = 1 - saturate(x / .14); return lerp(saturate((x * (2.51 * x + .03)) / (x * (2.43 * x + .59) + .14)), saturate(x), .45 * k * k); }
float3 beforeTonemap(float3 y)
{
    y = clamp(y, 0, .88);
    float3 a = max(2.51 - 2.43 * y, 1e-4), b = .03 - .59 * y, k = 1 - saturate(y / .14);
    float3 x = lerp((-b + sqrt(max(b * b + .56 * a * y, 0))) / (2 * a), y, .45 * k * k);
    for (int i = 0; i < 3; ++i) x = max(x - (tone(x) - y) * .002 / max(tone(x + .001) - tone(x - .001), 1e-5), 0);
    return x;
}
float3 ramp(float t, float3 a, float3 b, float3 c, float3 d, float3 e, float4 s)      // five colours, the middle three at s.xyz
{
    float3 r = lerp(a, b, saturate(t / s.x));
    r = lerp(r, c, saturate((t - s.x) / (s.y - s.x))); r = lerp(r, d, saturate((t - s.y) / (s.z - s.y))); return lerp(r, e, saturate((t - s.z) / (1 - s.z)));
}

#ifdef SM3
#define glyphsSampler_
#define GLYPHS sampler2D glyphs,
#else
#define glyphsSampler_ glyphsSampler,
#define GLYPHS Texture2D glyphs, SamplerState glyphsSampler,
#endif
float2 textLine(GLYPHS float2 q, float3 at, float value)      // a label at u = at.x over its figures, centred on at.y; at.z = the label's row on the glyph sheet. x = the strokes, y = their glow
{
    float2 a = 0; float2 t = (q - float2(at.x, 571)) / float2(46, 13);
    if (all(t > 0) && all(t < 1)) a = TL(glyphs, float2(t.x * .359375, (t.y + at.z) * .5)).rg;
    float n = floor(clamp(value, 0, 9999) + .5), m = n > 999.5 ? 4 : n > 99.5 ? 3 : n > 9.5 ? 2 : 1;
    t = (q - float2(at.y - 4.2 * m, 583.5)) / float2(8.4, 13);
    if (all(t > 0) && t.x < m && t.y < 1)
    {
        float place = m - 1 - floor(t.x), digit = fmod(floor(n / pow(10, place) + .001), 10);
        a = max(a, TL(glyphs, float2((184 + (digit + frac(t.x)) * 30) / 512, t.y * .5)).rg);
    }
    return a;
}

// The sun on the baked relief: rgb = its glint, w = how much more or less than on the smooth form it falls. Nothing on a
// flat place in a flat light, so the film's picture stays as it is.
float4 relief(float4 sheet, float3 at, float3 n, float2 uv, float3 l)
{
    float3 px = ddx(at), py = ddy(at); float2 tx = ddx(uv), ty = ddy(uv); n = normalize(n);
    float det = tx.x * ty.y - tx.y * ty.x; det = det < 0 ? -1 : 1;
    float3 t = det * (px * ty.y - py * tx.y), b = det * (py * tx.x - px * ty.x); t -= n * dot(n, t); b -= n * dot(n, b);
    float2 s = sheet.ag * 2 - 1; float up = sqrt(saturate(1 - dot(s, s)));
    float3 m = normalize(t / max(length(t), 1e-9) * s.x + b / max(length(b), 1e-9) * s.y + n * up), h = normalize(l - normalize(at));
    float gloss = sheet.r, wide = lerp(10, 90, gloss);
    return float4((gloss * (.25 + 2.2 * gloss) * pow(saturate(dot(m, h)), wide) * step(0, dot(n, l))).xxx, saturate(dot(m, l)) - saturate(dot(n, l)));
}

// The lights along the top, by film position: a pulse runs along the five green lamps and leaves a tail, the yellow
// lights each blink to their own beat, the red ones swell in turn. rgb = what to multiply the picture by.
// lights = seconds per run, a green lamp's level at rest, its peak, seconds per red swell; both times must divide 60 (time_0_x).
float green(float i, float time, float4 lights) { float d = frac(time / lights.x) * 7.5 - 1 - i; return lerp(lights.y, lights.z, d < 0 ? saturate(1 + d * 1.6) : exp(-1.3 * d)); }
float red(float i, float time, float4 lights) { return .85 + .35 * sin(6.2831853 * (time / lights.w + i * .16)); }
float chance(float n) { return frac(sin(n * 12.9898) * 437.585); }
float yellow(float i, float time)
{
    float t = time * (1.4 + .5 * chance(i + 3)) + i * .37, n = floor(t), k = smoothstep(0, .12, t - n);
    return lerp(.3, 1.15, lerp(step(.38, chance(n + i * 17)), step(.38, chance(n + 1 + i * 17)), k));
}
// Low hull: the red lights blink together. Low ammo: the yellow ones do. 2.5 a second, under the three that can trouble the photosensitive.
float alarm(float time) { float t = frac(time * 2.5); return lerp(.12, 1.7, smoothstep(0, .1, t) * (1 - smoothstep(.5, .6, t))); }
float3 panelLights(float2 q, float self, float time, float4 lights, float2 warn)
{
    float n = clamp(floor((q.x - 423.6) / 7.6), 0, 4), g = q.x < 362.5 ? 0 : q.x < 379.5 ? 1 : q.x < 396.5 ? 2 : q.x < 412.8 ? 3 : 4;
    float inside = step(345, q.x) * step(q.x, 462.5) * step(500, q.y) * step(q.y, 521) * step(.2, self);
    // what they throw on the metal around them, as a change from their average
    float x = (q.x - 354) / 16.6, y = (q.y - 516) / 11, bell = alarm(time), a = clamp(floor(x), 0, 3), fall = exp(-y * y) * (1 - self);
    float hot = lerp(red(n, time, lights), bell, warn.x), own = q.x < 424.5 ? green(g, time, lights) : q.y < 511 ? lerp(yellow(n, time), bell, warn.y) : hot;
    float pool = lerp(green(a, time, lights), green(a + 1, time, lights), smoothstep(0, 1, saturate(x - a))) - lerp(lights.y, lights.z, .27);
    float2 far = float2(max(max(345 - q.x, q.x - 428), 0), max(max(428 - q.x, q.x - 462), 0)) / 14; far = exp(-far * far) * fall;
    return lerp(1 + pool * far.x * float3(.15, .8, .12) + (hot - .85) * far.y * float3(.8, .12, .1), own, inside);
}

// The radar's static, as in the film at 87 s: torn white lines across the dish, new ones 15 times a second, fading out towards its sides.
float noise(float2 p) { return frac(sin(dot(p, float2(12.9898, 78.233))) * 43758.547); }
float dishStatic(float2 q, float time)
{
    float2 d = (q - float2(147, 554)) / float2(135, 84); float n = fmod(floor(time * 15 + .01), 61), row = floor(q.y / 1.15), band = floor(q.y / 3.4);
    float side = smoothstep(0, 42, 135 * sqrt(saturate(1 - d.y * d.y)) - abs(q.x - 147));
    float thin = pow(noise(float2(row, n)), 9), wide = .8 * pow(noise(float2(band, n + 7)), 16), haze = .1 * noise(float2(row, n + 19));
    return saturate(max(thin, wide) * (.55 + .6 * noise(float2(floor(q.x / 1.6), row + n * 3))) + haze) * side;
}

float4 dash_ps(V i, TEX(atlas, 0), TEX(shine, 1), TEX(glyphs, 2), TEX(bumps, 3), uniform float4 dashState, uniform float4 dashRoll, uniform float4 dashView, uniform float4 dashLight,
               uniform float4 ambient, uniform float4 sun, uniform float4 sunDir, uniform float time, uniform float4 lights, uniform float glow) : OUT
{
    float part = i.at.w; float2 q = film(i.at.xyz);
    float3 lum = float3(.299, .587, .114);
    float day = saturate(dot(ambient.rgb, lum) + .6 * dot(sun.rgb, lum));      // the light outside
    float3 c = toLinear(T(atlas, i.uv).rgb); float self = T(shine, i.uv).r; float4 sheet = T(bumps, i.uv);
    float3 l = float3(sunDir.x, -sunDir.y, sunDir.z); l = dot(l, l) > .01 ? normalize(l) : float3(0, 1, 0);      // towards the sun, in the dash's own axes
    float4 rel = relief(sheet, i.at.xyz, i.n, i.uv, l);
    if (part < .5) c *= panelLights(q, self, time, lights, dashView.zw);
    float3 lit = 0;
    if (part < 2.5)
    {
        float k = part > .5 && part < 1.5 ? lerp(.12, 1, day) : lerp(.7, 1, day);
        float3 body = c * lerp(k * dashLight.x, 1, self); lit = c * self;
        float3 sunlight = saturate(sun.rgb) * (1 - self);
        body *= 1 + .55 * rel.w * sunlight; body += rel.rgb * sunlight * (c * 2.2 + .03);
        if (part > .5 && part < 1.5)
        {      // the lamp's light on the ball around it: strongest up and to its left, as in the film
            float3 r = BALL + turn(float4(-dashRoll.xyz, dashRoll.w), i.at.xyz - BALL); float2 d = film(r) - float2(778.4, 611.3); d.y = -d.y;
            float2 e = float2(.7880108 * d.x + .6156615 * d.y, -.6156615 * d.x + .7880108 * d.y); float away = (length(e / float2(50.3, 39.3)) - 1) * 45;
            float side = pow(saturate(.5 + .5 * dot(normalize(d + 1e-4), float2(-.6691306, .7431448))), 5);
            float3 h = float3(.42, 1, 1.02) * (.16 + .4 * side) * exp(-max(away, 0) / lerp(6, 18, side)) * step(r.z, BALL.z + .06);
            body += h; lit += h;
        }
        if (part < .5 && dashView.y > .004) { float s = dishStatic(q, time) * dashView.y; body = lerp(body, float3(.62, .74, .72), s); lit += s * float3(.3, .36, .35); }
        c = body;
    }
    else if (part < 3.5)
    {
        float d = length(q - float2(480, 549)) / 112;
        c = toLinear(ramp(d, float3(.70, .165, .376), float3(.478, .11, .29), float3(.196, .055, .173), float3(.055, .02, .086), float3(.024, .008, .055), float4(.25, .5, .75, 0)));
        float2 a = max(textLine(glyphs, glyphsSampler_ q, float3(398.5, 416, 0), dashState.z), textLine(glyphs, glyphsSampler_ q, float3(447.5, 471, 1), dashState.w));
        c = lerp(c, float3(.27, .243, .79), a.x) + a.y * (1 - a.x) * float3(.006, .004, .085); lit = c;      // the film's soft blue with its glow
    }
    else if (part > 5.5)
    {      // white plates, black letters
        float a = TL(glyphs, float2((184 + 64 * (part - 6 + saturate(i.uv.x))) / 512, .5 + .5 * saturate(i.uv.y))).r;
        c = lerp(.86, .008, a) * (.72 + .28 * saturate(dot(normalize(i.n), float3(0, .5, -.866)) * 1.15)); lit = c * .3;
    }
    else
    {
        float cold = part > 4.5; float x = cold ? max(q.x - 535, 0) / 23 : (367.8 - q.x) / 49;
        float sag = cold ? 3.5 * x * x : 8.5 * x * x;      // the bars' top edges are curved: how far this one is above its lowest point here
        float2 h = cold ? float2(547, 625) : float2(546, 626); float t = (q.y + (cold ? sag : 0) - h.x) / (h.y - h.x);
        float3 hot = ramp(t, float3(.157, .882, .588), float3(.078, 1, .275), float3(.8, .98, .25), float3(.98, .6, .15), float3(.843, .059, .031), float4(.18, .45, .7, 0));
        float3 ice = ramp(t, float3(.373, .667, .882), float3(.588, .882, .98), float3(.667, 1, .992), float3(.7, .99, 1), float3(.725, .98, 1), float4(.2, .45, .7, 0));
        float full = saturate(cold ? dashState.y : dashState.x), level = cold ? (q.y - 554.5 + sag) / (68.1 + sag) : (q.y - 550.3 + sag) / (77.3 + sag);      // the fill follows the curve and flattens on its way down
        float on = smoothstep(-.008, .008, level - (1 - full) * 1.016 + .008);
        float edge = i.uv.x * 8, soft = smoothstep(0, max(1.4, 1.5 * fwidth(edge)), edge);      // film pixels from the bar's outline: soft there, as in the film, instead of stair-stepped
        c = toLinear(cold ? ice : hot) * lerp(.035, 1, on) * soft; lit = c * on;
    }
    if (glow > .5) return float4(toScreen(lit) * .15, 1);      // the film's own colours already hold most of its glow
    c = toScreen(c);
#ifndef SM3
    float flag = crHdrLinearFlag.Load(int3(0, 0, 0)); if (abs(flag - 8193.5) < .01 || abs(flag - 8195.5) < .01) 
    {
        float e = autoExposure.Load(int3(0, 0, 0)); e = max(crHdrLinearFlag.Load(int3(2, 0, 0)), .01) * (e > 0 ? clamp(e, .5, 2.5) : 1);
        c = beforeTonemap(toLinear(c)) / e;
    }
#endif
    return float4(c, 1);
}
