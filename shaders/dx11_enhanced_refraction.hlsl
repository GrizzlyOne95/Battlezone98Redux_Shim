// DX11 Enhanced special refraction ([DX11Enhanced] SpecialRefraction).
// See Docs/DX11_ENHANCED_SPECIAL_REFRACTION.md.
//
// One screen-aligned quad per unit, drawn into the scene target at the
// world/UI seam. gScene is a copy of that target taken just before the
// first quad, so each pixel reads the scene behind it at a displaced UV.
// Output is alpha-blended (SrcAlpha / InvSrcAlpha, RGB only) over the
// undisplaced scene, which makes the ellipse edge soft.
//
// Kinds (gParams.x):
//   1 = Phantom VIR cloak: faint untinted shimmer, strongest at the rim.
//   2 = RED Field: heat haze, warm red rim, outward ripple ring and brief
//       scanline/static flicker.
//   3 = own craft, Phantom VIR, cockpit view: full-screen quad, faint
//       untinted shimmer on the outer screen edges only.
//   4 = own craft, RED Field, cockpit view: as 3, plus a faint red edge tint
//       and the same occasional scanline flicker.
// Kinds 3/4 are zero over the middle half of the screen (reticle, centre).

cbuffer RefractionDraw : register(b0)
{
    float4 gEllipse; // centre x, centre y, radius x, radius y (NDC)
    float4 gParams;  // kind, strength 0..1, time seconds, near-point depth (NDC)
    float4 gTarget;  // 1/width, 1/height, width, height of the scene copy
    float4 gSeed;    // x: per-unit seed 0..1
};

Texture2D gScene : register(t0);
SamplerState gLinear : register(s0);

struct VSOut
{
    float4 position : SV_Position;
    float2 local : TEXCOORD0; // -1..1 across the ellipse's bounding square
};

VSOut VSMain(uint vertexId : SV_VertexID)
{
    // Two triangles: (-1,-1) (1,-1) (-1,1) / (1,-1) (1,1) (-1,1).
    static const float2 kCorners[6] = {
        float2(-1.0, -1.0), float2(1.0, -1.0), float2(-1.0, 1.0),
        float2(1.0, -1.0), float2(1.0, 1.0), float2(-1.0, 1.0)
    };
    const float2 corner = kCorners[vertexId % 6];
    VSOut output;
    output.position = float4(gEllipse.xy + corner * gEllipse.zw, gParams.w, 1.0);
    output.local = corner;
    return output;
}

float Hash21(float2 p)
{
    p = frac(p * float2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return frac(p.x * p.y);
}

float ValueNoise(float2 p)
{
    const float2 cell = floor(p);
    const float2 f = frac(p);
    const float a = Hash21(cell);
    const float b = Hash21(cell + float2(1.0, 0.0));
    const float c = Hash21(cell + float2(0.0, 1.0));
    const float d = Hash21(cell + float2(1.0, 1.0));
    const float2 u = f * f * (3.0 - 2.0 * f);
    return lerp(lerp(a, b, u.x), lerp(c, d, u.x), u.y);
}

// Two decorrelated scrolling noise layers -> a signed 2D offset in -1..1.
float2 Flow(float2 p, float t)
{
    const float n1 = ValueNoise(p + float2(t * 0.7, t * 0.3));
    const float n2 = ValueNoise(p * 1.7 + float2(-t * 0.4, t * 0.9) + 17.0);
    return float2(n1, n2) * 2.0 - 1.0;
}

float3 SampleScene(float2 pixel)
{
    return gScene.SampleLevel(gLinear, pixel * gTarget.xy, 0).rgb;
}

float4 CloakShimmer(float2 local, float r, float2 pixel, float strength, float t, float seed)
{
    // Fresnel-like: almost nothing in the middle, peak just inside the rim.
    const float rim = smoothstep(0.35, 0.92, r) * (1.0 - smoothstep(0.92, 1.0, r));
    const float2 offsetPx = Flow(local * 3.0 + seed * 31.0, t * 0.8) * rim * strength * 6.0;
    const float3 colour = SampleScene(pixel + offsetPx);
    return float4(colour, saturate(rim * 1.5) * strength);
}

float4 RedFieldBubble(float2 local, float r, float2 pixel, float strength, float t, float seed)
{
    const float body = 1.0 - smoothstep(0.85, 1.0, r);
    const float rim = smoothstep(0.55, 0.97, r) * (1.0 - smoothstep(0.97, 1.0, r));

    // Rising heat haze over the whole bubble.
    const float2 haze = Flow(local * 2.0 + float2(0.0, -t * 1.2) + seed * 17.0, t * 1.3);

    // A ring that leaves the centre and fades as it reaches the rim.
    const float ringRadius = frac(t * 0.45 + seed);
    const float ringOffset = (r - ringRadius) / 0.06;
    const float ring = exp(-ringOffset * ringOffset) * (1.0 - ringRadius);
    const float2 outward = r > 1e-3 ? local / r : float2(0.0, 0.0);

    float2 offsetPx = (haze * 3.0 * body + outward * ring * 5.0) * strength;

    // Jamming: about one 0.1 s slot in sixteen tears into scanlines.
    const float slot = floor(t * 10.0);
    const float glitch = step(0.94, Hash21(float2(slot, seed * 13.0)));
    offsetPx.x += glitch * (Hash21(float2(floor(pixel.y / 3.0), slot)) - 0.5) * 12.0 * strength * body;

    float3 colour = SampleScene(pixel + float2(offsetPx.x, -offsetPx.y));
    const float3 tint = float3(1.0, 0.18, 0.1);
    colour = lerp(colour, colour * 0.6 + tint * 0.4, saturate(rim * 0.6 + ring * 0.25) * strength);
    const float scan = glitch * (0.5 + 0.5 * sin(pixel.y * 3.14159));
    colour *= 1.0 - 0.25 * scan * body * strength;
    return float4(colour, saturate(body) * strength);
}

// 0 over the middle half of the screen, rising to 1 at the edges (a soft
// rounded-rectangle vignette; local is -1..1 across the viewport).
float EdgeMask(float2 local)
{
    const float2 a = abs(local);
    const float2 a2 = a * a;
    const float box = sqrt(sqrt(a2.x * a2.x + a2.y * a2.y));
    return smoothstep(0.5, 1.0, box);
}

float4 SelfEdgeCue(float2 local, float2 pixel, float t, bool red)
{
    const float edge = EdgeMask(local);
    if (edge <= 0.0)
        discard;
    const float aspect = gTarget.z / max(gTarget.w, 1.0);
    // Fine enough noise (~10 cells per screen height) and a large enough
    // shift that the cue reads in motion and in a still.
    float2 offsetPx = Flow(float2(local.x * aspect, local.y) * 10.0, t * 1.2) * edge * 10.0;

    float glitch = 0.0;
    if (red)
    {
        const float slot = floor(t * 10.0);
        glitch = step(0.94, Hash21(float2(slot, 7.0)));
        offsetPx.x += glitch * (Hash21(float2(floor(pixel.y / 3.0), slot)) - 0.5) * 8.0 * edge;
    }

    float3 colour = SampleScene(pixel + offsetPx);
    if (!red)
    {
        // Untinted refraction fringe: red and blue split along the warp.
        const float2 split = normalize(offsetPx + float2(1e-3, 0.0)) * 2.5 * edge;
        colour.r = SampleScene(pixel + offsetPx + split).r;
        colour.b = SampleScene(pixel + offsetPx - split).b;
    }
    float alpha = edge * 0.8;
    if (red)
    {
        const float3 tint = float3(1.0, 0.18, 0.1);
        colour = lerp(colour, colour * 0.6 + tint * 0.4, edge * 0.3);
        const float scan = glitch * (0.5 + 0.5 * sin(pixel.y * 3.14159));
        colour *= 1.0 - 0.2 * scan * edge;
        alpha = edge * 0.75;
    }
    return float4(colour, saturate(alpha));
}

float4 PSMain(VSOut input) : SV_Target
{
    const float2 pixel = input.position.xy;
    const float t = gParams.z;
    if (gParams.x > 2.5)
        return SelfEdgeCue(input.local, pixel, t, gParams.x > 3.5);
    const float r = length(input.local);
    if (r >= 1.0)
        discard;
    const float strength = saturate(gParams.y);
    const float seed = gSeed.x;
    if (gParams.x < 1.5)
        return CloakShimmer(input.local, r, pixel, strength, t, seed);
    return RedFieldBubble(input.local, r, pixel, strength, t, seed);
}
