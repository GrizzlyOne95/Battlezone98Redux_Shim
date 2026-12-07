// Force OG retro mode to ignore modern map contributions even if a program
// variant accidentally leaves those feature defines enabled.
#if defined(OG_RETRO_MODE)
#undef NORMALMAP_ENABLED
#undef SPECULARMAP_ENABLED
#undef SPECULAR_ENABLED
#undef EMISSIVEMAP_ENABLED
#endif

#if defined(SHADOWRECEIVER)
float PCF_Filter(in sampler2D map,
					in float4 uv,
					in float2 invMapSize)
{
	uv /= uv.w;
	uv.z = min(uv.z, 1.0);
#if PCF_SIZE > 1
	float2 pixel = uv.xy / invMapSize - float2(float(PCF_SIZE-1)*0.5, float(PCF_SIZE-1)*0.5);
	float2 c = floor(pixel);
	float2 f = frac(pixel);

	float kernel[PCF_SIZE*PCF_SIZE];
	for (int y = 0; y < PCF_SIZE; ++y)
	{
		for (int x = 0; x < PCF_SIZE; ++x)
		{
			int i = y * PCF_SIZE + x;
			kernel[i] = step(uv.z, tex2D(map, (c + float2(x, y)) * invMapSize).x);
		}
	}

	float4 sum = float4(0.0, 0.0, 0.0, 0.0);
	for (int y = 0; y < PCF_SIZE-1; ++y)
	{
		for (int x = 0; x < PCF_SIZE-1; ++x)
		{
			int i = y * PCF_SIZE + x;
			sum += float4(kernel[i], kernel[i+1], kernel[i+PCF_SIZE], kernel[i+PCF_SIZE+1]);
		}
	}

	return lerp(lerp(sum.x, sum.y, f.x), lerp(sum.z, sum.w, f.x), f.y) / float((PCF_SIZE-1)*(PCF_SIZE-1));
#else
	return step(uv.z, tex2D(map, uv.xy).x);
#endif
}
#endif

#if defined(NORMALMAP_ENABLED) && !defined(VERTEX_TANGENTS)
// compute cotangent frame from normal, position, and texcoord
// http://www.thetenthplanet.de/archives/1180
float3x3 cotangent_frame(float3 N, float3 p, float2 uv)
{
	// get edge vectors of the pixel triangle
	float3 dp1 = ddx(p);
	float3 dp2 = ddy(p);
	float2 duv1 = ddx(uv);
	float2 duv2 = ddy(uv);

	// solve the linear system
	float3 dp2perp = cross(N, dp2);
	float3 dp1perp = cross(dp1, N);
	float3 T = dp2perp * duv1.x + dp1perp * duv2.x;
	float3 B = dp2perp * duv1.y + dp1perp * duv2.y;

	// construct a scale-invariant frame
	float invmax = rsqrt(max(dot(T, T), dot(B, B)) + 1e-30);
	T *= invmax;
	B *= invmax;
	return float3x3(T, B, N);
}
#endif

float3 safe_normalize(float3 v)
{
	float lenSq = dot(v, v);
	return (lenSq > 1e-8) ? v * rsqrt(lenSq) : float3(0.0, 0.0, 0.0);
}

#if defined(OG_RETRO_MODE)
// Retro reproduces Battlezone 1.5's D3D terrain lighting, read from the 1.5.2
// decompile (ComputeNormal, BuildShadows, PrecomputeIllumination): a grey luma
// of max(N.L, 0) with cast shadows set to zero, then floored at inShadow
// (56/255). There is no ambient term, no detail texture and no colour. 1.5's
// light totals 1.0, which Redux splits into ambient + sun from the same TRN
// values, so that sum scales N.L and stock maps match exactly. The floor stays
// absolute, as it was in 1.5, so a darkened scene bottoms out at 56/255.
static const float OG15_LUMA_FLOOR = 56.0 / 255.0;

float og15_luma(float3 c)
{
	return dot(c, float3(0.299, 0.587, 0.114));
}

float3 og15_terrain_light(float3 ambient, float3 sun, float ndl, float castShadow)
{
	float total = min(og15_luma(ambient) + og15_luma(sun), 1.0);
	return saturate(max(total * max(ndl, 0.0) * castShadow, OG15_LUMA_FLOOR)).xxx;
}

// BZ 1.5 InitFogTable piecewise-linear FogBreak curve (0.5 = linear).
float og15_fog_factor(float linearFog, float fogBreak)
{
	float t = saturate(linearFog);
	float b = clamp(fogBreak, 0.01, 0.99);
	float k = b / (1.0 - b);
	return (t < b) ? (t / k) : ((t - (1.0 - 1.0 / k)) * k);
}
#endif

#if defined(ENHANCED_MODE)
float3 sharpen_normal_map(float3 normalTex)
{
	float2 sharpenedXY = normalTex.xy * 1.85;
	float sharpenedZ = max(normalTex.z, 0.20);
	return safe_normalize(float3(sharpenedXY, sharpenedZ));
}
#endif

// The detail map is modulation, not colour: the "* 2" makes a stored 0.5 the
// neutral 1.0 multiplier. But mn_detail.dds is a photographic regolith scan
// whose dark tail runs all the way to 0.0, and 0.0 * 2 is a multiplier of
// EXACTLY ZERO -- the terrain colour is annihilated rather than darkened.
// Measured on the shipped 2048x2048 map: 3.83% of texels darken by more than
// half, 0.40% by more than three quarters, 0.007% force pure black. Tiled at 8x
// the map is magnified hard in the near field, so that tail stops being grain
// and becomes contiguous black pools in front of the cockpit.
//
// Compressing toward neutral keeps the grain and drops the annihilation: at
// 0.55 the worst texel darkens to 0.45x instead of 0.0x. Keep this value in
// sync with OSE_TERRAIN_DETAIL_CONTRAST in openshim_enhanced_terrain-sm4.hlsl so DX9 and DX11
// render the same ground.
static const float OSE_TERRAIN_DETAIL_CONTRAST = 0.55;

float3 detail_modulation(float3 rawDetail)
{
	return 1.0 + (rawDetail * 2.0 - 1.0) * OSE_TERRAIN_DETAIL_CONTRAST;
}

void ComputeSpotlightTerms(
	float3 pixelToLight,
	float3 lightDir,
	float4 spotParams,
	out float diffuseSpotAttenuation,
	out float specularSpotAttenuation)
{
	float spotRange = max(spotParams.x - spotParams.y, 1e-6);
	float cone = dot(pixelToLight, safe_normalize(-lightDir));
	float spotMask = saturate((cone - spotParams.y) / spotRange);
	float spotEnabled = (spotParams.z > 1e-4) ? 1.0 : 0.0;
	float spotPower = max(spotParams.z, 1.0);
	diffuseSpotAttenuation = lerp(1.0, pow(max(spotMask, 1e-4), spotPower), spotEnabled);
	specularSpotAttenuation = lerp(1.0, pow(max(spotMask, 1e-4), max(spotPower * 1.5, 1.0)), spotEnabled);
}

// -------------------------------------------

void terrain_vertex(
	uniform float4x4 wvpMat,
	uniform float4x4 worldViewMat,
	uniform float4 ogWaveRect0,
	uniform float4 ogWaveRect1,
	uniform float4 ogWaveRect2,
	uniform float4 ogWaveRect3,
	uniform float4 ogWaveRect4,
	uniform float4 ogWaveRect5,
	uniform float4 ogWaveRect6,
	uniform float4 ogWaveRect7,
	uniform float4 ogWaveConfig,
	uniform float ogWaveTime,

#if defined(SHADOWRECEIVER)
	uniform float4x4 texWorldViewProj1,
#if defined(PSSM_ENABLED)
	uniform float4x4 texWorldViewProj2,
	uniform float4x4 texWorldViewProj3,
#endif
#endif

#if defined(VERTEX_LIGHTING)
	uniform float4 lightPosition[MAX_LIGHTS],
	uniform float4 lightDiffuse[MAX_LIGHTS],
#if defined(SPECULAR_ENABLED) || defined(SPECULARMAP_ENABLED)
	uniform float4 lightSpecular[MAX_LIGHTS],
	uniform float materialShininess,
#endif
#endif

	in float4 iPosition : POSITION0,
	in uint4 iBlendIndices : BLENDINDICES,
#if !defined(VERTEX_LIGHTING) && defined(NORMALMAP_ENABLED) && defined(VERTEX_TANGENTS)
	in float3 iTangent : TANGENT0,
#endif
	in float4 iColor : COLOR0,
	in float heightOffset : TEXCOORD1,

	out float4 vColor : COLOR0,
#if defined (VERTEX_LIGHTING)
	out float3 vLightResult : COLOR1,
#if defined(SPECULAR_ENABLED) || defined(SPECULARMAP_ENABLED)
	out float3 vSpecularResult : COLOR2,
#endif
#endif
	out float2 vTexCoord : TEXCOORD0,
#if !defined(VERTEX_LIGHTING)
	out float3 vViewNormal : TEXCOORD2,
#if defined(NORMALMAP_ENABLED) && defined(VERTEX_TANGENTS)
	out float3 vViewTangent : TEXCOORD3,
#endif
	out float3 vViewPosition : TEXCOORD4,
#endif
	out float vDepth : TEXCOORD5,
#if defined(SHADOWRECEIVER)
	out float4 vLightSpacePos1 : TEXCOORD6,
#if defined(PSSM_ENABLED)
	out float4 vLightSpacePos2 : TEXCOORD7,
	out float4 vLightSpacePos3 : TEXCOORD8,
#endif
#endif

	out float4 oPosition : POSITION
)
{
	iPosition.y = heightOffset;
	float2 nNormal = (float2(iBlendIndices.zw) - float2(127.0, 127.0)) / float2(127.0, 127.0);
	float3 iNormal = float3(nNormal.x, sqrt(saturate(1.0 - dot(nNormal, nNormal))), nNormal.y);

	vTexCoord = (float2(iBlendIndices.xy) + 0.5) / 160.0;
	if (ogWaveConfig.x > 0.5)
	{
		bool inWave =
			(vTexCoord.x >= ogWaveRect0.x && vTexCoord.x <= ogWaveRect0.z && vTexCoord.y >= ogWaveRect0.y && vTexCoord.y <= ogWaveRect0.w) ||
			(vTexCoord.x >= ogWaveRect1.x && vTexCoord.x <= ogWaveRect1.z && vTexCoord.y >= ogWaveRect1.y && vTexCoord.y <= ogWaveRect1.w) ||
			(vTexCoord.x >= ogWaveRect2.x && vTexCoord.x <= ogWaveRect2.z && vTexCoord.y >= ogWaveRect2.y && vTexCoord.y <= ogWaveRect2.w) ||
			(vTexCoord.x >= ogWaveRect3.x && vTexCoord.x <= ogWaveRect3.z && vTexCoord.y >= ogWaveRect3.y && vTexCoord.y <= ogWaveRect3.w) ||
			(vTexCoord.x >= ogWaveRect4.x && vTexCoord.x <= ogWaveRect4.z && vTexCoord.y >= ogWaveRect4.y && vTexCoord.y <= ogWaveRect4.w) ||
			(vTexCoord.x >= ogWaveRect5.x && vTexCoord.x <= ogWaveRect5.z && vTexCoord.y >= ogWaveRect5.y && vTexCoord.y <= ogWaveRect5.w) ||
			(vTexCoord.x >= ogWaveRect6.x && vTexCoord.x <= ogWaveRect6.z && vTexCoord.y >= ogWaveRect6.y && vTexCoord.y <= ogWaveRect6.w) ||
			(vTexCoord.x >= ogWaveRect7.x && vTexCoord.x <= ogWaveRect7.z && vTexCoord.y >= ogWaveRect7.y && vTexCoord.y <= ogWaveRect7.w);
		if (inWave)
		{
			iPosition.y += sin(iPosition.x * 0.15707963 + ogWaveTime * 0.9817477) * ogWaveConfig.y;
		}
	}
	oPosition = mul(wvpMat, iPosition);

#if defined(VERTEX_LIGHTING)
	float3 vViewPosition, vViewNormal;
#endif
	vViewPosition = mul(worldViewMat, float4(iPosition.xyz, 1.0)).xyz;
	vViewNormal = mul(worldViewMat, float4(iNormal.xyz, 0.0)).xyz;
#if !defined(VERTEX_LIGHTING) && defined(NORMALMAP_ENABLED) && defined(VERTEX_TANGENTS)
	vViewTangent = mul(worldViewMat, float4(iTangent.xyz, 0.0)).xyz;
#endif

	vDepth = oPosition.z;
	vColor = iColor;
	
#if defined(SHADOWRECEIVER)
	// calculate vertex position in light space
	vLightSpacePos1 = mul(texWorldViewProj1, iPosition);
#if defined(PSSM_ENABLED)
	vLightSpacePos2 = mul(texWorldViewProj2, iPosition);
	vLightSpacePos3 = mul(texWorldViewProj3, iPosition);
#endif
#endif

#if defined(VERTEX_LIGHTING)
	// assume light 0 is the sun directional light
	// get the direction from the pixel to the light source
	float3 vertexNormal = safe_normalize(vViewNormal);
	float3 pixelToLight = safe_normalize(lightPosition[0].xyz - (vViewPosition * lightPosition[0].w));
	
	// accumulate diffuse lighting
	float attenuation = max(dot(vertexNormal, pixelToLight.xyz), 0.0);
	vLightResult = lightDiffuse[0].xyz * attenuation;

#if defined(SPECULAR_ENABLED) || defined(SPECULARMAP_ENABLED)
	// per-pixel view reflection
	float3 viewReflect = reflect(safe_normalize(vViewPosition), vertexNormal);

	// accumulate specular lighting
	attenuation *= pow(max(dot(viewReflect, pixelToLight), 0.0), materialShininess);
	vSpecularResult = lightSpecular[0].xyz * attenuation;
#endif
#endif
}

// -------------------------------------------

void terrain_fragment(
	uniform sampler2D diffuseMap : register(s0),
#if defined(DETAILMAP_ENABLED)
	uniform sampler2D detailMap : register(s1),
#endif
#if defined(NORMALMAP_ENABLED)
	uniform sampler2D normalMap : register(s2),
#endif
#if defined(SPECULARMAP_ENABLED)
	uniform sampler2D specularMap : register(s3),
#endif
#if defined(EMISSIVEMAP_ENABLED)
	uniform sampler2D emissiveMap : register(s4),
#endif
#if defined(SHADOWRECEIVER)
#if defined(OG_RETRO_MODE)
	// The og- terrain passes carry only a diffuse map, so their shadow maps sit
	// in texture units 1-3 (as inverse_texture_size 1-3 and the GLSL units say).
	uniform sampler2D shadowMap1 : register(s1),
#if defined(PSSM_ENABLED)
	uniform sampler2D shadowMap2 : register(s2),
	uniform sampler2D shadowMap3 : register(s3),
#endif
#else
	uniform sampler2D shadowMap1 : register(s5),
#if defined(PSSM_ENABLED)
	uniform sampler2D shadowMap2 : register(s6),
	uniform sampler2D shadowMap3 : register(s7),
#endif
#endif

	uniform float4 invShadowMapSize1,
#if defined(PSSM_ENABLED)
	uniform float4 invShadowMapSize2,
	uniform float4 invShadowMapSize3,
	uniform float4 pssmSplitPoints,
#endif
#endif

	uniform float4 sceneAmbient,
#if defined(OG_RETRO_MODE)
	uniform float4 ogRetroParams,
	uniform float4 ogGroundFog,
#if !defined(VERTEX_LIGHTING)
	uniform float4x4 inverseViewMatrix,
#endif
#if defined(VERTEX_LIGHTING)
	// Recovers N.L from the vertex result; bound by the OG Lowest programs.
	uniform float4 lightDiffuse[MAX_LIGHTS],
#endif
#endif
#if !defined(VERTEX_LIGHTING)
#if defined(SPECULAR_ENABLED) || defined(SPECULARMAP_ENABLED)
	uniform float materialShininess,
#endif
	uniform float4 lightDiffuse[MAX_LIGHTS],
	uniform float4 lightPosition[MAX_LIGHTS],
	uniform float4 lightSpecular[MAX_LIGHTS],
	uniform float4 lightAttenuation[MAX_LIGHTS],
	uniform float4 spotLightParams[MAX_LIGHTS],
	uniform float4 lightDirection[MAX_LIGHTS],
	uniform float lightCount,
#endif

	uniform float4 fogColour,
	uniform float4 fogParams,

	in float4 vColor : COLOR0,
#if defined(VERTEX_LIGHTING)
	in float3 vLightResult : COLOR1,
#if defined(SPECULAR_ENABLED) || defined(SPECULARMAP_ENABLED)
	in float3 vSpecularResult : COLOR2,
#endif
#endif
	in float2 vTexCoord : TEXCOORD0,
#if !defined(VERTEX_LIGHTING)
	in float3 vViewNormal : TEXCOORD2,
#if defined(NORMALMAP_ENABLED) && defined(VERTEX_TANGENTS)
	in float3 vViewTangent : TEXCOORD3,
#endif
	in float3 vViewPosition : TEXCOORD4,
#endif
	in float vDepth : TEXCOORD5,
#if defined(SHADOWRECEIVER)
	in float4 vLightSpacePos1 : TEXCOORD6,
#if defined(PSSM_ENABLED)
	in float4 vLightSpacePos2 : TEXCOORD7,
	in float4 vLightSpacePos3 : TEXCOORD8,
#endif
#endif

	out float4 oColor : COLOR
#if defined(LOGDEPTH_ENABLE)	
	, out float oDepth : DEPTH
#endif
)
{
#if defined(SHADOWRECEIVER)
	// shadow texture
	float shadow;
#if defined(PSSM_ENABLED)
	if (vDepth <= pssmSplitPoints.y)
	{
#endif
		shadow = PCF_Filter(shadowMap1, vLightSpacePos1, invShadowMapSize1.xy);
#if defined(PSSM_ENABLED)
	}
	else if (vDepth <= pssmSplitPoints.z)
	{
		shadow = PCF_Filter(shadowMap2, vLightSpacePos2, invShadowMapSize2.xy);
	}
	else
	{
		shadow = PCF_Filter(shadowMap3, vLightSpacePos3, invShadowMapSize3.xy);
	}
#endif
#if defined(OG_RETRO_MODE)
	// 1.5's baked terrain shadows are hard: full sun or none. The raw filtered
	// value is kept; og15_terrain_light applies the floor.
#elif defined(ENHANCED_MODE)
	// deeper shadow floor gives enhanced mode more contact grounding
	shadow = shadow * 0.78 + 0.22;
#else
	shadow = shadow * 0.7 + 0.3;
#endif
#endif

#if defined(OG_RETRO_MODE)
#if defined(SHADOWRECEIVER)
	float og15CastShadow = shadow;
#else
	float og15CastShadow = 1.0;
#endif
#endif

#if defined(VERTEX_LIGHTING)

	// combine ambient and shadowed light result
#if defined(OG_RETRO_MODE)
	// The shared vertex program wrote sun * max(N.L, 0); divide the sun back out.
	float og15Sun = og15_luma(lightDiffuse[0].xyz);
	float og15Ndl = (og15Sun > 1e-4) ? og15_luma(vLightResult) / og15Sun : 0.0;
	float3 lightResult = og15_terrain_light(sceneAmbient.xyz, lightDiffuse[0].xyz, og15Ndl, og15CastShadow);
#if defined(SPECULAR_ENABLED) || defined(SPECULARMAP_ENABLED)
	float3 specularResult = float3(0.0, 0.0, 0.0);
#endif
#elif defined(RETRO_UNLIT_MODE)
	float3 lightResult = vLightResult;
#if defined(SHADOWRECEIVER)
	lightResult *= shadow;
#endif
	lightResult += sceneAmbient.xyz;
#if defined(SPECULAR_ENABLED) || defined(SPECULARMAP_ENABLED)
	float3 specularResult = float3(0.0, 0.0, 0.0);
#endif
#else
	float3 lightResult = vLightResult;
#if defined(SHADOWRECEIVER)
	lightResult *= shadow;
#endif
	lightResult += sceneAmbient.xyz;

#if defined(SPECULAR_ENABLED) || defined(SPECULARMAP_ENABLED)
	float3 specularResult = vSpecularResult;
#endif
#endif
	
#else

	// per-pixel view position
	float3 viewPos = vViewPosition;

#if defined(NORMALMAP_ENABLED)
	// tangent basis
#if defined(VERTEX_TANGENTS)
	float3 baseNormal = safe_normalize(vViewNormal);
	float3 baseTangent = safe_normalize(vViewTangent);
	float3 binormal = safe_normalize(cross(baseTangent, baseNormal));
	float3x3 tbn = float3x3(baseTangent, binormal, baseNormal);
#else
	float3x3 tbn = cotangent_frame(safe_normalize(vViewNormal), vViewPosition.xyz, vTexCoord);
#endif

	// per-pixel view normal
	float3 normalTex = tex2D(normalMap, vTexCoord).xyz * 2.0 - 1.0;
#if defined(ENHANCED_MODE)
	// fade the sharpening out with distance so it cannot shimmer far away
	normalTex = lerp(sharpen_normal_map(normalTex), normalTex, saturate(vDepth * 0.005));
#endif
	float3 viewNormal = safe_normalize(mul(normalTex, tbn));
#else
	// per-pixel view normal
	float3 viewNormal = safe_normalize(vViewNormal);
#endif

#if defined(SPECULARMAP_ENABLED)
	float3 specularTex = tex2D(specularMap, vTexCoord).xyz;
	float specularMask = saturate(dot(specularTex, float3(0.299, 0.587, 0.114)));
	float3 specularTint = lerp(float3(0.04, 0.04, 0.04), specularTex, specularMask);
#endif

	// start with ambient light and no specular
#if defined(OG_RETRO_MODE)
	float og15Ndl = 0.0;
	float3 og15SunColour = float3(0.0, 0.0, 0.0);
	if (lightCount > 0.0)
	{
		float3 toSun = safe_normalize(lightPosition[0].xyz - (viewPos * lightPosition[0].w));
		og15Ndl = dot(safe_normalize(vViewNormal), toSun);
		og15SunColour = lightDiffuse[0].xyz;
	}
	float3 lightResult = og15_terrain_light(sceneAmbient.xyz, og15SunColour, og15Ndl, og15CastShadow);
#else
	float3 lightResult = sceneAmbient.xyz;
#endif
#if defined(SPECULAR_ENABLED) || defined(SPECULARMAP_ENABLED)
	float3 specularResult = float3(0,0,0);
#endif

#if defined(OG_RETRO_MODE)
	// Fully lit above.
#elif defined(RETRO_UNLIT_MODE)
	if (lightCount > 0.0)
	{
		const int i = 0;
		float3 pixelToLight = lightPosition[i].xyz - (viewPos * lightPosition[i].w);
		float d = max(length(pixelToLight), 1e-6);
		pixelToLight *= rcp(d);

#if defined(SHADOWRECEIVER)
		float attenuation = shadow;
#else
		float attenuation = 1.0;
#endif

		float diffuseTerm = max(dot(viewNormal, pixelToLight), 0.0);
		lightResult.xyz += lightDiffuse[i].xyz * (attenuation * diffuseTerm);
	}
#else
#if defined(SPECULAR_ENABLED) || defined(SPECULARMAP_ENABLED)
	float3 eyeDir = safe_normalize(-viewPos);
#endif

#if MAX_LIGHTS > 1
	// for each possible light source...
	[unroll] for (int i = 0; i < MAX_LIGHTS; ++i)
	{
		if (i >= int(lightCount))
			break;
#else
	{
		const int i = 0;
#endif

		// get the direction from the pixel to the light source
		float3 pixelToLight = lightPosition[i].xyz - (viewPos * lightPosition[i].w);
		float d = max(length(pixelToLight), 1e-6);
		pixelToLight *= rcp(d);

		float distanceAttenuation = saturate(1.0 /
			(lightAttenuation[i].y + d * (lightAttenuation[i].z + d * lightAttenuation[i].w)));
		float diffuseSpotAttenuation = 1.0;
		float specularSpotAttenuation = 1.0;
		ComputeSpotlightTerms(
			pixelToLight,
			lightDirection[i].xyz,
			spotLightParams[i],
			diffuseSpotAttenuation,
			specularSpotAttenuation);

		float attenuation = distanceAttenuation * diffuseSpotAttenuation;
		float specularAttenuation = distanceAttenuation * specularSpotAttenuation;

#if defined(SHADOWRECEIVER)
		// apply shadow attenuation
		attenuation *= shadow;
		specularAttenuation *= shadow;
#endif

		// accumulate diffuse lighting
		float diffuseTerm = max(dot(viewNormal, pixelToLight), 0.0);
		attenuation *= diffuseTerm;
		lightResult.xyz += lightDiffuse[i].xyz * attenuation;

#if defined(SPECULAR_ENABLED) || defined(SPECULARMAP_ENABLED)
		// accumulate specular lighting with a tighter lobe and tinted F0.
		if (diffuseTerm > 0.0)
		{
			float3 halfVector = safe_normalize(pixelToLight + eyeDir);
			float ndotv = max(dot(viewNormal, eyeDir), 0.0);
			float ndoth = max(dot(viewNormal, halfVector), 0.0);
#if defined(SPECULARMAP_ENABLED)
			float specularPower = lerp(
				max(materialShininess * 0.9 + 6.0, 8.0),
				max(materialShininess * 2.25 + 24.0, 24.0),
				specularMask);
			float3 specularColor = lerp(specularTint * 0.65, specularTint, pow(1.0 - ndotv, 5.0));
#else
			float specularPower = max(materialShininess * 1.5 + 12.0, 16.0);
			float3 specularColor = lerp(float3(0.025, 0.025, 0.025), float3(0.04, 0.04, 0.04), pow(1.0 - ndotv, 5.0));
#endif
			float specularLobe = pow(ndoth, specularPower);
#if defined(ENHANCED_MODE)
			// Blinn-Phong energy normalization (unity at the stock power of
			// 24) so tighter lobes read brighter instead of vanishing.
			specularLobe *= min((specularPower + 8.0) * 0.03125, 3.0);
#endif
			specularResult.xyz += lightSpecular[i].xyz * specularAttenuation * diffuseTerm * specularLobe * specularColor;
		}
#endif

#if defined(SHADOWRECEIVER)
		// clear shadow attenuation
		shadow = 1.0;
#endif
	}

#endif
#endif

	// diffuse texture
	float4 diffuseTex = tex2D(diffuseMap, vTexCoord);
	oColor.xyz = lightResult.xyz * vColor.xyz * diffuseTex.xyz;

#if defined(SPECULARMAP_ENABLED)
	oColor.xyz += specularResult.xyz;
#elif defined(SPECULAR_ENABLED)
	oColor.xyz += specularResult.xyz;
#endif

#if defined(EMISSIVEMAP_ENABLED)
	// emissive texture
	float3 emissiveTex = tex2D(emissiveMap, vTexCoord).xyz;
	oColor.xyz += emissiveTex.xyz;
#endif

#if defined(DETAILMAP_ENABLED)
	// detail texture
	float3 detailTex = detail_modulation(tex2D(detailMap, vTexCoord * 8).xyz);
	float3 fullbrightDetail = float3(1, 1, 1);
#if defined(ENHANCED_MODE)
	// keep the base detail octave alive further out, and layer a tighter
	// second octave close to the camera for crisper ground under the craft
	float detailDistance = saturate(vDepth * 0.015);
	float3 detailColor = lerp(detailTex, fullbrightDetail, detailDistance);
	float3 detailTexNear = detail_modulation(tex2D(detailMap, vTexCoord * 32.0).xyz);
	float detailNearFade = saturate(vDepth * 0.08);
	detailColor *= lerp(lerp(detailTexNear, fullbrightDetail, 0.5), fullbrightDetail, detailNearFade);
#else
	float detailDistance = saturate(vDepth * 0.025);
	float3 detailColor = lerp(detailTex, fullbrightDetail, detailDistance);
#endif
	// Retro skips this: 1.5 had no terrain detail texture.
#if !defined(OG_RETRO_MODE)
	oColor.xyz = lerp(oColor.xyz, oColor.xyz * detailColor, diffuseTex.a);
#endif
#endif

	// fog
#if defined(OG_RETRO_MODE)
#if !defined(VERTEX_LIGHTING)
	float fogDist = vDepth + abs(viewPos.x) * 0.5;
	if (ogGroundFog.w > 0.5 && fogDist > ogGroundFog.z)
	{
		float worldY = mul(inverseViewMatrix, float4(viewPos, 1.0)).y;
		if (worldY < ogGroundFog.x)
		{
			float heightFrac = saturate((ogGroundFog.x - worldY) / max(ogGroundFog.x - ogGroundFog.y, 1e-3));
			float fogSpan = (fogParams.w > 1e-6) ? (1.0 / fogParams.w) : 0.0;
			fogDist += heightFrac * fogSpan;
		}
	}
#else
	float fogDist = vDepth;
#endif
	float fogValue = og15_fog_factor(saturate((fogDist - fogParams.y) * fogParams.w), ogRetroParams.x);
#else
	float fogValue = saturate((vDepth - fogParams.y) * fogParams.w);
#endif
	oColor.xyz = lerp(oColor.xyz, fogColour.xyz, fogValue);

	// output alpha
#if defined(OG_RETRO_MODE)
	// 1.5 drew each terrain tile opaque, so Retro ignores Redux's faded patch
	// edges (as TerrainTileBlend = 0 does) and leaves the tiles unblended.
	oColor.a = 1.0;
#else
	oColor.a = vColor.a;
#endif

#if defined(LOGDEPTH_ENABLE)
	// logarithmic depth
	const float C = 0.1;
	const float far = 1e+09;
	const float offset = 1.0;
	oDepth = log(C * vDepth + offset) / log(C * far + offset);
#endif
}
