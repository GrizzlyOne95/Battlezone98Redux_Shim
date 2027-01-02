#version 120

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
					in vec4 uv,
					in vec2 invMapSize)
{
	uv /= uv.w;
	uv.z = min(uv.z, 1.0);
#if PCF_SIZE > 1
	vec2 pixel = uv.xy / invMapSize - vec2(float(PCF_SIZE-1)*0.5, float(PCF_SIZE-1)*0.5);
	vec2 c = floor(pixel);
	vec2 f = fract(pixel);

	float kernel[PCF_SIZE*PCF_SIZE];
	for (int y = 0; y < PCF_SIZE; ++y)
	{
		for (int x = 0; x < PCF_SIZE; ++x)
		{
			int i = y * PCF_SIZE + x;
			kernel[i] = step(uv.z, texture2D(map, (c + vec2(x, y)) * invMapSize).x);
		}
	}

	vec4 sum = vec4(0.0, 0.0, 0.0, 0.0);
	for (int y = 0; y < PCF_SIZE-1; ++y)
	{
		for (int x = 0; x < PCF_SIZE-1; ++x)
		{
			int i = y * PCF_SIZE + x;
			sum += vec4(kernel[i], kernel[i+1], kernel[i+PCF_SIZE], kernel[i+PCF_SIZE+1]);
		}
	}

	return mix(mix(sum.x, sum.y, f.x), mix(sum.z, sum.w, f.x), f.y) / float((PCF_SIZE-1)*(PCF_SIZE-1));
#else
	return step(uv.z, texture2D(map, uv.xy).x);
#endif
}
#endif

#if defined(NORMALMAP_ENABLED) && !defined(VERTEX_TANGENTS)
// compute cotangent frame from normal, position, and texcoord
// http://www.thetenthplanet.de/archives/1180
mat3 cotangent_frame(in vec3 N, in vec3 p, in vec2 uv)
{
	// get edge vectors of the pixel triangle
	vec3 dp1 = dFdx(p);
	vec3 dp2 = dFdy(p);
	vec2 duv1 = dFdx(uv);
	vec2 duv2 = dFdy(uv);

	// solve the linear system
	vec3 dp2perp = cross(N, dp2);
	vec3 dp1perp = cross(dp1, N);
	vec3 T = dp2perp * duv1.x + dp1perp * duv2.x;
	vec3 B = dp2perp * duv1.y + dp1perp * duv2.y;
	
	// construct a scale-invariant frame
	float invmax = inversesqrt(max(dot(T, T), dot(B, B)) + 1e-30);
	T *= invmax;
	B *= invmax;
	return mat3(
		T.x, B.x, N.x,
		T.y, B.y, N.y,
		T.z, B.z, N.z
	);
}
#endif 

uniform sampler2D diffuseMap;
#if defined(NORMALMAP_ENABLED) 
uniform sampler2D normalMap;
#endif
#if defined(SPECULARMAP_ENABLED)
uniform sampler2D specularMap;
#endif
#if defined(EMISSIVEMAP_ENABLED)
uniform sampler2D emissiveMap;
#if defined(ENHANCED_MODE)
uniform vec4 materialEmissive;
#endif
#endif
#if !defined(VERTEX_LIGHTING) && !defined(OG_RETRO_MODE)
// Accepted quietly on GLSL delegates when BZBase passes pbrParams (DX11 SM4 only).
uniform vec4 pbrParams;
#endif

#if defined(SHADOWRECEIVER)
uniform sampler2D shadowMap1;
#if defined(PSSM_ENABLED)
uniform sampler2D shadowMap2;
uniform sampler2D shadowMap3;
#endif

uniform vec4 invShadowMapSize1;
#if defined(PSSM_ENABLED)
uniform vec4 invShadowMapSize2;
uniform vec4 invShadowMapSize3;
	
uniform vec4 pssmSplitPoints;
#endif
#endif

vec3 safe_normalize(in vec3 v)
{
	float lenSq = dot(v, v);
	return (lenSq > 1e-8) ? v * inversesqrt(lenSq) : vec3(0.0, 0.0, 0.0);
}

#if defined(OG_RETRO_MODE)
// Retro reproduces Battlezone 1.5's D3D object lighting, read from the 1.5.2
// decompile (Apply_Simple_Light_Model): a grey per-vertex luma of
// CarAmbient + (1 - CarAmbient) * N.L, where N.L at or below 0.01 counts as
// unlit and CarAmbient never drops below inShadow (56/255). The light is white
// and nothing else is added: no specular, normal or emissive maps and no cast
// shadows. Redux feeds the same TRN values to Ogre (ambient = Sun_Ambient,
// default CarAmbient; sun = Sun_Diffuse, default 1 - CarAmbient), so the scene
// colours are reduced to their luminance here.
const float OG15_LUMA_FLOOR = 56.0 / 255.0;
const float OG15_NDOTL_CUTOFF = 0.01;

float og15_luma(in vec3 c)
{
	return dot(c, vec3(0.299, 0.587, 0.114));
}

// 1.5 interpolated a per-vertex luma (Gouraud); a renormalised interpolated
// normal matches it closely on BZ's low-poly models.
float og15_ndotl(in vec3 interpolatedNormal, in vec3 toLight)
{
	float ndl = dot(interpolatedNormal, toLight);
	return (ndl > OG15_NDOTL_CUTOFF) ? ndl : 0.0;
}

vec3 og15_object_light(in vec3 ambient, in vec3 sun, in float ndl, in float castShadow, in float shadowLuma)
{
	float rawAmb = og15_luma(ambient);
	float rawSun = og15_luma(sun);
	float total = min(rawAmb + rawSun, 1.0);
	float effAmb = max(rawAmb, OG15_LUMA_FLOOR);
	float effSun = max(total - effAmb, 0.0);
	float litLuma = effAmb + effSun * ndl;
	float shadowTarget = (shadowLuma > 0.0) ? max(shadowLuma, OG15_LUMA_FLOOR) : effAmb;
	return vec3(clamp(mix(shadowTarget, litLuma, castShadow), 0.0, 1.0));
}

// BZ 1.5 InitFogTable piecewise-linear FogBreak curve (0.5 = linear).
float og15_fog_factor(in float linearFog, in float fogBreak)
{
	float t = clamp(linearFog, 0.0, 1.0);
	float b = clamp(fogBreak, 0.01, 0.99);
	float k = b / (1.0 - b);
	return (t < b) ? (t / k) : ((t - (1.0 - 1.0 / k)) * k);
}
#endif

#if defined(ENHANCED_MODE)
vec3 sharpen_normal_map(in vec3 normalTex)
{
	vec2 sharpenedXY = normalTex.xy * 1.85;
	float sharpenedZ = max(normalTex.z, 0.20);
	return safe_normalize(vec3(sharpenedXY, sharpenedZ));
}
#endif

void ComputeSpotlightTerms(
	in vec3 pixelToLight,
	in vec3 lightDir,
	in vec4 spotParams,
	out float diffuseSpotAttenuation,
	out float specularSpotAttenuation)
{
	float spotRange = max(spotParams.x - spotParams.y, 1e-6);
	float cone = dot(pixelToLight, safe_normalize(-lightDir));
	float spotMask = clamp((cone - spotParams.y) / spotRange, 0.0, 1.0);
	float spotEnabled = spotParams.z > 1e-4 ? 1.0 : 0.0;
	float spotPower = max(spotParams.z, 1.0);
	diffuseSpotAttenuation = mix(1.0, pow(max(spotMask, 1e-4), spotPower), spotEnabled);
	specularSpotAttenuation = mix(1.0, pow(max(spotMask, 1e-4), max(spotPower * 1.5, 1.0)), spotEnabled);
}

uniform vec4 sceneAmbient;
uniform vec4 diffuseColor;
#if defined(OG_RETRO_MODE)
uniform vec4 ogRetroParams;
#if defined(VERTEX_LIGHTING)
// Recovers N.L from the vertex result; bound by the OG Lowest programs.
uniform vec4 lightDiffuse[MAX_LIGHTS];
#endif
#endif
#if !defined(VERTEX_LIGHTING)
#if defined(SPECULAR_ENABLED) || defined(SPECULARMAP_ENABLED)
uniform float materialShininess;
#endif
uniform vec4 lightDiffuse[MAX_LIGHTS];
uniform vec4 lightPosition[MAX_LIGHTS];
uniform vec4 lightSpecular[MAX_LIGHTS];
uniform vec4 lightAttenuation[MAX_LIGHTS];
uniform vec4 spotLightParams[MAX_LIGHTS];
uniform vec4 lightDirection[MAX_LIGHTS];
uniform float lightCount;
#endif
uniform vec4 fogColour;
uniform vec4 fogParams;
uniform float transparency;

#if defined(VERTEX_LIGHTING)
varying vec3 vLightResult;
#if defined(SPECULAR_ENABLED) || defined(SPECULARMAP_ENABLED)
varying vec3 vSpecularResult;
#endif
#endif

varying vec2 vTexCoord;

#if !defined(VERTEX_LIGHTING)
varying vec3 vViewNormal;
#if defined(NORMALMAP_ENABLED) && defined(VERTEX_TANGENTS)
varying vec3 vViewTangent;
#endif
varying vec3 vViewPosition;
#endif

varying float vDepth;
#if defined(SHADOWRECEIVER)
varying vec4 vLightSpacePos1;
#if defined(PSSM_ENABLED)
varying vec4 vLightSpacePos2;
varying vec4 vLightSpacePos3;
#endif
#endif

void main()
{
	// outputs
	vec4 oColor;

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
	// 1.5 dropped entities standing in terrain/building shadow to ShadowLuma
	// (= CarAmbient). Keep raw filtered shadow so og15_object_light attenuates
	// the sun term down to effAmb.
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
	og15Ndl = (og15Ndl > OG15_NDOTL_CUTOFF) ? og15Ndl : 0.0;
	vec3 lightResult = og15_object_light(sceneAmbient.xyz, lightDiffuse[0].xyz, og15Ndl, og15CastShadow, ogRetroParams.y);
#if defined(SPECULAR_ENABLED) || defined(SPECULARMAP_ENABLED)
	vec3 specularResult = vec3(0.0, 0.0, 0.0);
#endif
#elif defined(RETRO_UNLIT_MODE)
	vec3 lightResult = vLightResult;
#if defined(SHADOWRECEIVER)
	lightResult *= shadow;
#endif
	lightResult += sceneAmbient.xyz;
#if defined(SPECULAR_ENABLED) || defined(SPECULARMAP_ENABLED)
	vec3 specularResult = vec3(0.0, 0.0, 0.0);
#endif
#else
	vec3 lightResult = vLightResult;
#if defined(SHADOWRECEIVER)
	lightResult *= shadow;
#endif
	lightResult += sceneAmbient.xyz;

#if defined(SPECULAR_ENABLED) || defined(SPECULARMAP_ENABLED)
	vec3 specularResult = vSpecularResult;
#endif
#endif
	
#else

	// per-pixel view position
	vec3 viewPos = vViewPosition;

#if defined(NORMALMAP_ENABLED)
	// tangent basis
#if defined(VERTEX_TANGENTS)
	vec3 baseNormal = safe_normalize(vViewNormal);
	vec3 baseTangent = safe_normalize(vViewTangent);
	vec3 binormal = safe_normalize(cross(baseTangent, baseNormal));
	mat3 tbn = mat3(
		baseTangent.x, binormal.x, baseNormal.x,
		baseTangent.y, binormal.y, baseNormal.y,
		baseTangent.z, binormal.z, baseNormal.z
	);
#else
	mat3 tbn = cotangent_frame(safe_normalize(vViewNormal), vViewPosition, vTexCoord);
#endif

	// per-pixel view normal
	vec3 normalTex = texture2D(normalMap, vTexCoord).xyz * 2.0 - 1.0;
#if defined(ENHANCED_MODE)
	// fade the sharpening out with distance so it cannot shimmer far away
	normalTex = mix(sharpen_normal_map(normalTex), normalTex, clamp(vDepth * 0.005, 0.0, 1.0));
#endif
	vec3 viewNormal = safe_normalize(normalTex.xyz * tbn);
#else
	vec3 viewNormal = safe_normalize(vViewNormal);
#endif

#if defined(SPECULARMAP_ENABLED)
	vec3 specularTex = texture2D(specularMap, vTexCoord).xyz;
	float specularMask = clamp(dot(specularTex, vec3(0.299, 0.587, 0.114)), 0.0, 1.0);
	vec3 specularTint = mix(vec3(0.04, 0.04, 0.04), specularTex, specularMask);
#endif

	vec3 eyeDir = safe_normalize(-viewPos);

	// start with ambient light and no specular
#if defined(OG_RETRO_MODE)
	float og15Ndl = 0.0;
	vec3 og15SunColour = vec3(0.0, 0.0, 0.0);
	if (lightCount > 0.0)
	{
		vec3 toSun = safe_normalize(lightPosition[0].xyz - (viewPos * lightPosition[0].w));
		og15Ndl = og15_ndotl(safe_normalize(vViewNormal), toSun);
		og15SunColour = lightDiffuse[0].xyz;
	}
	vec3 lightResult = og15_object_light(sceneAmbient.xyz, og15SunColour, og15Ndl, og15CastShadow, ogRetroParams.y);
#else
	vec3 lightResult = sceneAmbient.xyz;
#endif
#if defined(SPECULAR_ENABLED) || defined(SPECULARMAP_ENABLED)
	vec3 specularResult = vec3(0.0, 0.0, 0.0);
#endif

#if defined(OG_RETRO_MODE)
	// Fully lit above.
#elif defined(RETRO_UNLIT_MODE)
	if (lightCount > 0.0)
	{
		const int i = 0;
		vec3 pixelToLight = lightPosition[i].xyz - (viewPos * lightPosition[i].w);
		float d = max(length(pixelToLight), 1e-6);
		pixelToLight /= d;

#if defined(SHADOWRECEIVER)
		float attenuation = shadow;
#else
		float attenuation = 1.0;
#endif

		float diffuseTerm = max(dot(viewNormal, pixelToLight), 0.0);
		lightResult.xyz += lightDiffuse[i].xyz * (attenuation * diffuseTerm);
	}
#else
#if MAX_LIGHTS > 1
	// for each possible light source...
	for (int i = 0; i < MAX_LIGHTS; ++i)
	{
		if (i >= int(lightCount))
			break;
#else
	{
		const int i = 0;
#endif

		// get the direction from the pixel to the light source.
		vec3 pixelToLight = lightPosition[i].xyz - (viewPos * lightPosition[i].w);
		float d = max(length(pixelToLight), 1e-6);
		pixelToLight /= d;
		
		float distanceAttenuation = clamp(1.0 /
			(lightAttenuation[i].y + (d * (lightAttenuation[i].z + (d * lightAttenuation[i].w)))),
			0.0, 1.0);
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
			vec3 halfVector = safe_normalize(pixelToLight + eyeDir);
			float ndotv = max(dot(viewNormal, eyeDir), 0.0);
			float ndoth = max(dot(viewNormal, halfVector), 0.0);
#if defined(SPECULARMAP_ENABLED)
			float specularPower = mix(
				max(materialShininess * 0.9 + 6.0, 8.0),
				max(materialShininess * 2.25 + 24.0, 24.0),
				specularMask);
			vec3 specularColor = mix(specularTint * 0.65, specularTint, pow(1.0 - ndotv, 5.0));
#else
			float specularPower = max(materialShininess * 1.5 + 12.0, 16.0);
			vec3 specularColor = mix(vec3(0.025, 0.025, 0.025), vec3(0.04, 0.04, 0.04), pow(1.0 - ndotv, 5.0));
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

#if defined(ENHANCED_MODE)
	// subtle fresnel sky fill lifts silhouettes out of flat ambient
	float rimTerm = pow(1.0 - max(dot(viewNormal, eyeDir), 0.0), 4.0);
	lightResult.xyz += sceneAmbient.xyz * rimTerm * 0.35;
#endif
#endif

	// diffuse texture
	vec4 diffuseTex = texture2D(diffuseMap, vTexCoord);
	oColor.xyz = lightResult.xyz * diffuseTex.xyz * diffuseColor.xyz;

#if defined(SPECULARMAP_ENABLED)
	oColor.xyz += specularResult.xyz;
#elif defined(SPECULAR_ENABLED)
	oColor.xyz += specularResult.xyz;
#endif
	
#if defined(EMISSIVEMAP_ENABLED)
	//emissive texture
	vec3 emissiveTex = texture2D(emissiveMap, vTexCoord).xyz;
#if defined(ENHANCED_MODE)
	// Runtime material variants drive this continuously for optional running-light
	// pulsing. Empty craft use a zero emissive value and remain fully dark.
	float emissiveIntensity = clamp(max(max(materialEmissive.x, materialEmissive.y), materialEmissive.z), 0.0, 1.0);
	oColor.xyz += emissiveTex.xyz * emissiveIntensity;
#else
	oColor.xyz += emissiveTex.xyz;
#endif
#endif

#if defined(MONOCHROME)
	float grey = oColor.x * 0.3 + oColor.y * 0.6 + oColor.z * 0.1;
	oColor.x = grey;
	oColor.y = grey;
	oColor.z = grey;
#endif

	// fog
	float fogValue = clamp((vDepth - fogParams.y) * fogParams.w, 0.0, 1.0);
#if defined(OG_RETRO_MODE)
	fogValue = og15_fog_factor(fogValue, ogRetroParams.x);
#endif
	oColor.xyz = mix(oColor.xyz, fogColour.xyz, fogValue);

	// output alpha
#if !defined(VERTEX_LIGHTING) && !defined(OG_RETRO_MODE)
	oColor.w = clamp(transparency + pbrParams.z, 0.0, 1.0);
#else
	oColor.w = clamp(transparency, 0.0, 1.0);
#endif

	gl_FragData[0] = vec4(oColor);

#if defined(LOGDEPTH_ENABLE)	
	// logarithmic depth
	const float C = 0.1;
	const float far = 1e+09;
	const float offset = 1.0;
	gl_FragDepth = log(C * vDepth + offset) / log(C * far + offset);
#endif
}
