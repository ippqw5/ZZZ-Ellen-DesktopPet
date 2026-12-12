// Forward WebGL version of the outfit materials in shaders/ellen.slang.
// Color arithmetic is linear. The character LUT is applied before the directional rim.
uniform sampler2D controlN;
uniform sampler2D controlM;
uniform sampler2D controlA;
uniform sampler2D faceLightmap;
uniform sampler2D matcapSocks;
uniform sampler2D matcapMetal;
uniform sampler2D charLut;
uniform vec3 headForward;
uniform vec3 headRight;
varying vec3 zzzViewPosition;
varying vec3 zzzViewNormal;

const vec3 keyTint = vec3(1.000, 0.950, 0.966);
const vec3 ambientFloor = vec3(0.0467, 0.0705, 0.0943);
const vec3 shadowTint = vec3(0.776, 0.760, 0.800);
const vec3 bodyLight = vec3(0.988349, 0.149438, 0.028872);
const vec3 faceLight = vec3(0.920505, 0.0, 0.390731);
const vec3 hairLight = vec3(0.737334, -0.198669, 0.645654);
const vec3 specKeyTint = vec3(1.000, 0.985, 0.920);
const vec3 toEye = vec3(0.0, 0.0, 1.0);
const vec3 white = vec3(1.0);

vec3 linearTint(vec3 srgb) { return pow(srgb, vec3(2.2)); }

vec3 applyCharacterLut(vec3 linearColor) {
  vec3 coord = saturate(log2(max(linearColor.brg, 0.0) * 5.55555582 + 0.0479959995)
      * 0.0734997839 + 0.386036009) * 31.0;
  float slice = floor(coord.x);
  float tileX = coord.y + 0.5;
  float v = (coord.z + 0.5) / 32.0;
  vec3 lower = texture2D(charLut, vec2((slice * 32.0 + tileX) / 1024.0, v)).rgb;
  vec3 upper = texture2D(charLut, vec2((min(slice + 1.0, 31.0) * 32.0 + tileX) / 1024.0, v)).rgb;
  return mix(lower, upper, fract(coord.x));
}

#if ZZZ_KIND == 4
// Rows match the three EllenOnCampus atlases and the five quantized M.r slots.
const vec3 shallowColors[15] = vec3[15](
  vec3(.922,.886,.886), vec3(.785,.804,.900), vec3(.614,.637,.689), vec3(.906,.647,.534), vec3(.857,.857,.952),
  vec3(.953,.886,.863), vec3(.915,.830,.781), vec3(.670,.688,.736), vec3(.898,.812,.902), vec3(.872,.857,.902),
  vec3(.922,.886,.886), vec3(.878,.886,.949), vec3(.821,.820,.910), vec3(.863,.883,.929), vec3(.902,.742,.872)
);
const vec3 shadowColors[15] = vec3[15](
  vec3(.878,.800,.800), vec3(.681,.706,.851), vec3(.486,.500,.557), vec3(.651,.520,.482), vec3(.699,.685,.830),
  vec3(.859,.757,.776), vec3(.792,.644,.594), vec3(.517,.527,.557), vec3(.682,.561,.698), vec3(.781,.704,.800),
  vec3(.878,.800,.800), vec3(.808,.827,.902), vec3(.702,.686,.800), vec3(.693,.686,.828), vec3(.734,.636,.808)
);
const vec3 specularColors[15] = vec3[15](
  white, vec3(.698,.855,1.0), vec3(.759,.841,1.0), white, white,
  vec3(.945,.897,.824), vec3(.745,.851,.910), white, white, white,
  vec3(.774,.682,.602), white, vec3(.823,.943,.892), vec3(.78,.86,.92), vec3(.801,.602,.647)
);
const vec3 outlineColors[15] = vec3[15](
  vec3(.68,.44,.42), vec3(.30,.31,.38), vec3(.28,.30,.36), vec3(.48,.28,.28), vec3(.36,.36,.42),
  vec3(.30,.28,.32), vec3(.45,.20,.24), vec3(.28,.30,.36), vec3(.24,.24,.30), vec3(.18,.17,.22),
  vec3(.58,.42,.42), vec3(.46,.48,.56), vec3(.24,.25,.34), vec3(.28,.30,.38), vec3(.36,.36,.42)
);
const float specularStrength[15] = float[15](
  .04,.12,.14,.10,.01, .10,.22,.12,.26,.05, .01,.015,.025,.16,.02
);
const float metalMatcapStrength[15] = float[15](
  0.0,.32,.68,0.0,0.0, 0.0,0.0,.68,0.0,0.0, 0.0,0.0,0.0,.72,0.0
);

int slotIndex(float id) {
  return ZZZ_ATLAS * 5 + (id >= 0.8 ? 0 : id >= 0.6 ? 1 : id >= 0.4 ? 2 : id >= 0.2 ? 3 : 4);
}

void tangentFrame(vec3 normal, vec2 texUv, out vec3 tangent, out vec3 bitangent) {
  vec3 dPdx = dFdx(zzzViewPosition);
  vec3 dPdy = dFdy(zzzViewPosition);
  vec2 dUdx = dFdx(texUv);
  vec2 dUdy = dFdy(texUv);
  vec3 q1 = cross(dPdy, normal);
  vec3 q2 = cross(normal, dPdx);
  tangent = q1 * dUdx.x + q2 * dUdy.x;
  bitangent = q1 * dUdx.y + q2 * dUdy.y;
  float scale = inversesqrt(max(max(dot(tangent, tangent), dot(bitangent, bitangent)), 1e-12));
  tangent *= scale;
  bitangent *= scale;
}

vec3 mappedNormal(vec3 normal, vec2 normalXY, vec3 tangent, vec3 bitangent) {
  float nz = sqrt(saturate(1.0 - dot(normalXY, normalXY)));
  return normalize(tangent * normalXY.x + bitangent * normalXY.y + normal * nz);
}

#if ZZZ_MAID == 1 && ZZZ_STOCKINGS == 1
vec3 shadeMaidStockings(vec3 base, vec3 normal, vec2 fabricV, float mask) {
  // Map the sheen along the projected weave so it follows the knee and calf as they bend.
  float lengthV = length(fabricV);
  vec2 along = fabricV / max(lengthV, 1e-4);
  vec2 weaveNormal = vec2(dot(normal.xy, vec2(along.y, -along.x)), dot(normal.xy, along));
  vec2 viewNormal = mix(normal.xy, weaveNormal, smoothstep(0.1, 0.35, lengthV));
  float vx = clamp(viewNormal.x * 1.10, -0.96, 0.96);
  vec2 capUv = (vec2(vx, viewNormal.y) * 0.5 + 0.5) * 0.5;
  vec4 cap = texture2D(matcapSocks, vec2(capUv.x, 1.0 - capUv.y));
  float facing = saturate(1.0 - abs(vx));
  vec3 sheen = cap.rgb * 0.72 * vec3(0.96, 0.80, 0.77);
  float wrap = mix(0.60, 1.0, pow(facing, 0.75));
  return mix(base * mix(0.78, 1.0, facing), sheen * wrap, saturate(mask * cap.a))
      * vec3(0.96, 0.94, 0.96);
}
#endif

vec3 matcapOverlay(vec3 base, vec3 cap, float burst, float weight) {
  vec3 c = mix(vec3(0.5), saturate((cap - 0.5) * burst + cap), saturate(weight));
  return mix(2.0 * base * c, 1.0 - 2.0 * (1.0 - base) * (1.0 - c), step(0.5, base));
}

vec3 terminatorSaturation(vec3 base, float ndotl, float strength) {
  float luma = dot(base, vec3(.29,.60,.11));
  float exponent = luma * 0.2875 + 1.4375;
  return mix(base, pow(max(base, 1e-4), vec3(exponent)), saturate(1.0 - abs(ndotl) * 3.0) * strength);
}

vec3 shadeBody(vec3 albedo, vec2 uv, vec3 normal, out vec3 rim) {
  vec3 n = texture2D(controlN, uv).rgb;
  vec3 m = texture2D(controlM, uv).rgb;
  vec3 a = texture2D(controlA, uv).rgb;
  int slot = slotIndex(m.r);
  bool skin = slot == 0;
  const bool maid = ZZZ_MAID == 1;
  // Body atlas 2 encodes stockings in M.r [0.2, 0.4) on Maid and [0.8, 1] on School.
  bool stockingSlot = slot == (maid ? 8 : 5);
  bool schoolStockings = !maid && stockingSlot && ZZZ_STOCKINGS == 1;
  bool hair = !maid && slot == 9;
  bool loafer = !maid && slot == 12 && m.b > 0.25;
  bool leather = slot == (maid ? 7 : 8);
  bool softBand = slot == 0 || slot == 2 || slot == 3 || slot == 14;

  vec3 tangent, bitangent;
  tangentFrame(normal, uv, tangent, bitangent);
  vec2 normalXY = n.rg * 2.0 - 1.0;
  vec3 mapped = mappedNormal(normal, normalXY * (skin ? 0.45 : 0.80), tangent, bitangent);
  float ndotl = dot(mapped, bodyLight);
  float light = ndotl + (n.b - 0.5) * 2.9 - (schoolStockings ? 0.16 : 0.0);
  float width = softBand ? 0.18 : 0.09;
  float shallow = smoothstep(-0.18 - width, -0.18 + width, light);
  float lit = smoothstep(0.24 - width, 0.24 + width, light);
  vec3 slotShadow = linearTint(maid && stockingSlot ? vec3(.859,.757,.776) : shadowColors[slot]);
  vec3 slotShallow = linearTint(maid && stockingSlot ? vec3(.960,.889,.865) : shallowColors[slot]);
  vec3 ramp = mix(mix(slotShadow, slotShallow, shallow), white, lit);
  vec3 lightTint = mix(mix(shadowTint, vec3(0.800, 0.720, 0.7484), shallow), keyTint, lit);

  vec2 matcapUv = vec2(0.5 + mapped.x * 0.5, 0.5 - mapped.y * 0.5);
  vec3 base = albedo;
  vec3 specTint = linearTint(specularColors[slot]);
  float metalMatcap = maid && slot == 5 ? 0.68 : leather ? 0.0 : metalMatcapStrength[slot];
  if (schoolStockings) {
    // The top-down stocking MatCap puts the silk highlight in the center of the leg.
    vec4 cap = texture2D(matcapSocks, vec2(matcapUv.x * 0.5, 0.5 + matcapUv.y * 0.5));
    base = mix(base, pow(max(cap.rgb, 0.0), vec3(1.24)) * 0.94 * vec3(.945,.784,.757),
        saturate(a.b * cap.a * 0.78));
  } else if (metalMatcap > 0.0) {
    float metal = saturate(m.g * 3.0);
    vec3 cap = texture2D(matcapMetal, matcapUv).rgb * specTint;
    base = matcapOverlay(base, cap, 0.35 + 0.45 * metal, a.b * metalMatcap * (0.45 + 0.35 * metal));
  }
  if (schoolStockings || !stockingSlot) {
    base = terminatorSaturation(base, ndotl, skin ? 0.32 : hair ? 0.28 : schoolStockings ? 0.30 : 0.22);
  }

  float metal = skin || stockingSlot ? 0.0 : m.g;
  vec3 color = base * (1.0 - 0.96 * metal) * (ramp * lightTint + ambientFloor);
#if ZZZ_MAID == 1 && ZZZ_STOCKINGS == 1
  if (stockingSlot) {
    // The Maid stocking N/M/A maps are the same source images as Maid body atlas 2.
    vec3 sockLight = mix(slotShadow * shadowTint, keyTint, lit) + ambientFloor * 0.65;
    vec3 sockBase = albedo * mix(0.72, 0.96, lit) * sockLight;
    vec3 sockNormal = mappedNormal(normal, normalXY, tangent, bitangent);
    color = shadeMaidStockings(sockBase, sockNormal, bitangent.xy, a.b);
  }
#endif
  vec3 halfVector = normalize((hair ? hairLight : bodyLight) + toEye);
  float ndoth = saturate(dot(mapped, halfVector));
  float grazing = 1.0 - saturate(mapped.z);
  if (hair) {
    float fade = sqrt(saturate(dot(mapped, hairLight) * 0.5 + 0.5));
    float band = saturate((m.b - (1.0 - (ndoth * 0.5 + 0.5) * fade) + 0.02) / 0.26);
    float focus = smoothstep(0.32, 0.78, ndoth) * smoothstep(0.15, 0.65, m.b);
    color += (base * 0.55 + vec3(0.11, 0.115, 0.135)) * (band * focus * 0.48) * specKeyTint;
  } else if (loafer) {
    // M.b splits leather shoes and belt from the skirt even though they share the same M.r slot.
    color = color * vec3(.24,.30,.44) * mix(0.52, 1.15, lit) + vec3(.001,.002,.006);
    float broad = pow(ndoth, 16.0);
    float crisp = smoothstep(0.26, 0.54, broad);
    float gloss = saturate(m.b * 2.1);
    color += vec3(.76,.86,1.0) * (crisp * 0.24 + broad * 0.10) * gloss * specKeyTint;
    color += texture2D(matcapMetal, matcapUv).rgb * vec3(.55,.68,.88) *
        (pow(grazing, 2.2) * 0.20 * gloss * saturate(mapped.y * 0.6 + 0.5));
  } else if (leather) {
    color = color * mix(0.11, 0.21, lit) + vec3(.001,.002,.005);
    float rough = clamp((1.0 - a.g) * 0.34, 0.11, 0.28);
    float raw = pow(ndoth, exp2(mix(9.4, 4.8, rough)));
    float crisp = mix(raw, smoothstep(0.16, 0.34, raw), 0.65);
    color += vec3(.76,.88,1.0) * crisp * saturate(m.b * 3.0 + 0.40) *
        ((maid ? 0.24 : specularStrength[slot]) * 4.2) * specKeyTint * saturate(ndotl * 1.6 + 0.30);
  } else if (!skin && !stockingSlot) {
    float rough = clamp(1.0 - a.g, 0.10, 0.94);
    float r2 = rough * rough;
    float a2 = r2 * r2;
    float wrappedH = saturate(dot(mapped, halfVector) * 0.75 + 0.25);
    float wrappedL = saturate(dot(bodyLight, halfVector) * 0.75 + 0.25);
    float denom = wrappedH * wrappedH * (a2 - 1.0) + 1.00001;
    float ggx = a2 / (denom * denom * max(wrappedL * wrappedL, 0.10) * (r2 * 4.0 + 2.0));
    vec3 f0 = mix(vec3(.04), base, metal);
    color += f0 * specTint * min(ggx * 0.32, 2.4) * saturate(m.b * 2.4 + metal * 1.6) *
        (specularStrength[slot] * 4.5) * saturate(ndotl * 0.75 + 0.25) * specKeyTint;
    if (metal > 0.15) color += base * specTint * (metal * 0.22 * lightTint);
  }

  vec3 cool = vec3(.702529,.674118,.749020);
  vec3 rimTint = schoolStockings ? mix(cool, vec3(.92,.90,.95), lit) :
      mix(base * 0.55 + vec3(.10,.11,.14), mix(cool, vec3(1.0,.875,.850), lit), 0.72);
  float rimScale = skin ? 0.18 : hair ? 0.34 : schoolStockings ? 0.42 : stockingSlot ? 0.18 : loafer || leather ? 0.22 : 0.28;
  float gate = smoothstep(-0.08, 0.62, ndotl) * smoothstep(-0.38, 0.05, mapped.y);
  // The forward pass has no screen-space depth buffer. Keep the smooth directional component.
  rim = rimTint * rimScale * gate * pow(grazing, schoolStockings ? 2.6 : 2.8);
  return color;
}
#endif

vec3 shadeFace(vec3 albedo, vec2 uv, vec3 normal) {
  vec2 angle = normalize(vec2(dot(faceLight, headRight), dot(faceLight, headForward)));
  vec4 fl = texture2D(faceLightmap, vec2(angle.x >= 0.0 ? uv.x : 1.0 - uv.x, uv.y));
  float threshold = 0.5 - angle.y * 0.5;
  float lit = smoothstep(threshold - 0.045, threshold + 0.045, fl.r * 0.96 + 0.01);
  vec3 ramp = mix(vec3(.880,.784,.784), white, lit) * mix(0.92, 1.0, fl.a);
  vec3 color = albedo * (ramp * keyTint + ambientFloor * 0.72);
  vec3 halfVector = normalize(faceLight + toEye);
  float nose = smoothstep(0.55, 0.78, fl.g) * step(0.42, uv.x) * step(uv.x, 0.58);
  return color + vec3(.10,.09,.09) * nose * pow(saturate(dot(normal, halfVector)), 12.0) * lit * keyTint;
}

vec3 shadeSchool(vec3 albedo, vec2 uv) {
#if ZZZ_OUTLINE == 1
  #if ZZZ_KIND == 4
    int slot = slotIndex(texture2D(controlM, uv).r);
    vec3 tint = outlineColors[slot];
    if (ZZZ_MAID == 1 && slot == 8) tint = vec3(.28,.26,.32);
    if (ZZZ_MAID == 1 && slot == 7) tint = vec3(.22,.22,.28);
  #else
    vec3 tint = vec3(.68,.48,.46);
  #endif
  return applyCharacterLut(albedo * mix(linearTint(tint), white, 0.10));
#else
  vec3 normal = normalize(zzzViewNormal) * (gl_FrontFacing ? 1.0 : -1.0);
  vec3 color;
  vec3 rim = vec3(0.0);
  float lutBypass = 0.0;
  #if ZZZ_KIND == 4
    color = shadeBody(albedo, uv, normal, rim);
  #elif ZZZ_KIND == 1
    color = shadeFace(albedo, uv, normal);
  #else
    vec3 env = mix(shadowTint, keyTint, 0.85);
    color = albedo * mix(white, env, ZZZ_KIND == 2 ? 0.35 : 0.55) * (ZZZ_KIND == 2 ? 1.04 : 1.0);
    lutBypass = ZZZ_KIND == 2 ? 0.65 : 0.15;
  #endif
  return mix(applyCharacterLut(color), color, lutBypass) + rim;
#endif
}
