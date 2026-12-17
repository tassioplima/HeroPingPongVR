#pragma once

namespace hpp {
namespace Shaders {

// Prefixo inserido em tempo de compilacao pelo Renderer:
// - Multiview: "#version 320 es\n#define USE_MULTIVIEW 1\n"
// - 2-Pass:    "#version 320 es\n"

// ============================================================================
// 1. Yuasa Cel-Toon Shader (3-Step Cel Shading + Wood Floor + Table Lines + Star)
// ============================================================================
inline constexpr const char* kYuasaToonVert = R"GLSL(
#ifdef USE_MULTIVIEW
#extension GL_OVR_multiview2 : require
layout(num_views = 2) in;
#define HPP_VIEW_ID uint(gl_ViewID_OVR)
#else
uniform int uViewIndex;
#define HPP_VIEW_ID uint(uViewIndex)
#endif

layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec2 aUV;
layout(location = 3) in vec4 aColor;
layout(location = 4) in vec3 aSmoothNormal;
layout(location = 5) in float aJointIdx;

layout(std140, binding = 1) uniform ScenePresetUBO {
    mat4 uViewProj[2];
    vec4 uEyePos[2];
    vec4 uLightDir;
    vec4 uPresetParams;
    vec4 uShadowTint;
    vec4 uInkColor;
    vec4 uSelectiveFlags;
};

layout(std140, binding = 2) uniform ObjectUBO {
    mat4 uModel;
    vec4 uMaterialParams;
    vec4 uAccentColor;
    vec4 uBaseTint;
    mat4 uJointMats[14];
};

out vec3 vWorldPos;
out vec3 vWorldNormal;
out vec4 vColor;
out vec2 vUV;
flat out uint vViewID;

void main() {
    mat4 skinMat = mat4(1.0);
    if (aJointIdx >= 0.0) {
        int j = clamp(int(aJointIdx + 0.5), 0, 13);
        skinMat = uJointMats[j];
    }

    mat4 worldMat = uModel * skinMat;
    vec4 wp = worldMat * vec4(aPos, 1.0);
    vWorldPos = wp.xyz;
    vWorldNormal = normalize(mat3(worldMat) * aNormal);
    vColor = aColor;
    vUV = aUV;
    vViewID = HPP_VIEW_ID;

    gl_Position = uViewProj[HPP_VIEW_ID] * wp;
}
)GLSL";

inline constexpr const char* kYuasaToonFrag = R"GLSL(
precision highp float;

in vec3 vWorldPos;
in vec3 vWorldNormal;
in vec4 vColor;
in vec2 vUV;
flat in uint vViewID;

layout(std140, binding = 1) uniform ScenePresetUBO {
    mat4 uViewProj[2];
    vec4 uEyePos[2];
    vec4 uLightDir;
    vec4 uPresetParams;   // x: presetId (0=Yuasa,1=MangaBW,2=Clean,3=SuperhotCrystal), y: timeSec, z: hatchStrength, w: outlineScale
    vec4 uShadowTint;     // rgb: shadow tint, a: stepMixSharpness
    vec4 uInkColor;       // rgb: ink color, a: fresnelInkThreshold
    vec4 uSelectiveFlags; // x: mangaBWMode (0/1), y: speedlineAlpha, z: tableHeight, w: matchPointDrama (0/1)
};

layout(std140, binding = 2) uniform ObjectUBO {
    mat4 uModel;
    vec4 uMaterialParams; // x: matType, y: rimStrength, z: inkEdgePower, w: emissiveBoost
    vec4 uAccentColor;    // rgb: accent/line/star/aura color, a: auraPulse
    vec4 uBaseTint;       // rgb: multiplicador de cor base
    mat4 uJointMats[14];
};

out vec4 fragColor;

float hash21(vec2 p) {
    p = fract(p * vec2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return fract(p.x * p.y);
}

// Estrela SDF de 5 pontas para o peito do Peco
float sdStar5(vec2 p, float r, float rf) {
    const vec2 k1 = vec2(0.809016994375, -0.587785252292);
    const vec2 k2 = vec2(-k1.x, k1.y);
    p.x = abs(p.x);
    p -= 2.0 * max(dot(k1, p), 0.0) * k1;
    p -= 2.0 * max(dot(k2, p), 0.0) * k2;
    p.x = abs(p.x);
    p.y -= r;
    vec2 ba = rf * vec2(-k1.y, k1.x) - vec2(0.0, 1.0);
    float h = clamp(dot(p, ba) / dot(ba, ba), 0.0, r);
    return length(p - ba * h) * sign(p.y * ba.x - p.x * ba.y);
}

// Piso de madeira procedural anti-aliased (sem textura) + faixas solares das janelas
vec3 evalDojoFloor(vec3 baseCol, vec3 wp, vec3 V, vec3 L, float presetMode) {
    vec2 uv = wp.xz * ((presetMode < 0.5) ? vec2(3.2, 0.60) : vec2(2.2, 0.55));
    vec2 cell = floor(uv);
    float offset = (presetMode < 0.5) ? (fract(cell.x * 0.37) * 0.85) : (mod(cell.x, 2.0) * 0.5);
    vec2 local = fract(vec2(uv.x, uv.y + offset));
    float rnd = hash21(vec2(cell.x, floor(uv.y + offset)));

    vec2 fw = max(fwidth(uv), vec2(0.0005));
    float minSeamX = (presetMode < 0.5) ? 0.012 : 0.0;
    float minSeamY = (presetMode < 0.5) ? 0.004 : 0.0;
    float lineX = smoothstep(minSeamX, minSeamX + fw.x * 1.8, local.x) *
                  (1.0 - smoothstep(1.0 - minSeamX - fw.x * 1.8, 1.0 - minSeamX, local.x));
    float lineY = smoothstep(minSeamY, minSeamY + fw.y * 1.8, local.y) *
                  (1.0 - smoothstep(1.0 - minSeamY - fw.y * 1.8, 1.0 - minSeamY, local.y));
    float plankMask = lineX * lineY;

    if (presetMode < 0.5) {
        // Tabuas de madeira carvalho-mel ricas (#BA7832 .. #D69448) com rejuntes em nanquim (#4A2C14)
        vec3 oakRich = vec3(0.729, 0.471, 0.196);  // #BA7832
        vec3 oakHoney = vec3(0.839, 0.580, 0.282); // #D69448
        float grain = sin(wp.z * 5.5 + wp.x * 42.0 + rnd * 6.2831) * 0.5 + 0.5;
        vec3 plankCol = mix(oakRich, oakHoney, clamp(rnd * 0.78 + grain * 0.22, 0.0, 1.0));
        vec3 seamCol = vec3(0.290, 0.173, 0.078);  // #4A2C14
        vec3 floorCol = mix(seamCol, plankCol, plankMask);

        // Faixas diagonais de luz solar das 3 janelas da esquerda (-X) cruzando a quadra (+X)
        float across = wp.z + wp.x * 0.18;
        float bay = fract((across + 2.36) * 0.3333); // Alinhado aos 3 vaos de janela (3.0m)
        float bayOpen = smoothstep(0.08, 0.16, bay) * (1.0 - smoothstep(0.84, 0.92, bay));
        float mullionV = smoothstep(0.015, 0.045, abs(bay - 0.33)) * smoothstep(0.015, 0.045, abs(bay - 0.67));
        float pane = fract((wp.x + 4.5) * 0.55);
        float mullionH = smoothstep(0.025, 0.075, pane) * (1.0 - smoothstep(0.925, 0.975, pane));
        float reach = smoothstep(-4.6, -3.9, wp.x) * (1.0 - smoothstep(-0.6, 2.6, wp.x));

        float sunMask = bayOpen * mix(0.32, 1.0, mullionV * mullionH) * reach;
        vec3 sunGold = vec3(1.000, 0.957, 0.784); // #FFF4C8
        vec3 litFloor = mix(floorCol, sunGold, 0.34 * plankMask) * 1.18;
        vec3 result = mix(floorCol, litFloor, sunMask);

        // Brilho especular quente das janelas no piso de madeira envernizada
        vec3 H = normalize(L + V);
        float ndoth = max(H.y, 0.0);
        float ndotv = max(V.y, 0.0);
        float varnishSpec = smoothstep(0.55, 0.92, ndoth) * mix(0.28, 1.0, sunMask) * plankMask;
        float windowGlaze = pow(1.0 - ndotv, 2.4) * smoothstep(-0.15, 0.75, -V.x) * mix(0.18, 0.65, sunMask) * plankMask;
        result += sunGold * (varnishSpec * 0.24 + windowGlaze * 0.26);
        return result;
    }

    if (presetMode > 2.5) {
        // Galeria branca / cinza-gelo minimalista SUPERHOT
        vec3 tileCol = mix(baseCol * 0.96, baseCol, rnd);
        vec3 seamCol = baseCol * 0.86;
        return mix(seamCol, tileCol, plankMask);
    }

    vec3 tone = baseCol * (0.88 + 0.24 * rnd);
    return mix(baseCol * 0.42, tone, plankMask);
}

// Tampo oficial ITTF (borda 20mm + linha central 3mm)
vec3 evalTableTop(vec3 baseCol, vec3 lineCol, vec2 uv, vec3 V, vec3 L, float presetMode) {
    vec2 fw = max(fwidth(uv), vec2(0.0005));
    float bx = 1.0 - smoothstep(0.0131 - fw.x, 0.0131 + fw.x, min(uv.x, 1.0 - uv.x));
    float by = 1.0 - smoothstep(0.0073 - fw.y, 0.0073 + fw.y, min(uv.y, 1.0 - uv.y));
    float borderMask = clamp(max(bx, by), 0.0, 1.0);
    float centerMask = 1.0 - smoothstep(0.0012 - fw.x, 0.0012 + fw.x, abs(uv.x - 0.5));
    if (presetMode > 2.5) {
        // Mesa branco-cristal SUPERHOT: borda preta + linha central vermelha-rubi
        vec3 col = mix(baseCol, lineCol, borderMask);
        vec3 superhotRed = vec3(0.910, 0.078, 0.118);
        return mix(col, superhotRed, centerMask);
    }
    float lineMask = clamp(max(borderMask, centerMask), 0.0, 1.0);
    if (presetMode < 0.5) {
        // Mesa verde-esmeralda YuasaInk com faixa suave de brilho solar vinda das janelas (L) e borda preta em nanquim
        vec3 H = normalize(L + V);
        float ndoth = max(H.y, 0.0);
        float diagProj = (1.0 - uv.x) * 0.72 + (1.0 - abs(uv.y - 0.45)) * 0.28;
        float solarBand = smoothstep(0.32, 0.88, diagProj);
        float solarSpec = smoothstep(0.58, 0.90, ndoth);
        float sheen = clamp(solarBand * 0.30 + solarSpec * 0.40, 0.0, 0.62) * (1.0 - lineMask);
        vec3 surf = baseCol + mix(vec3(0.09, 0.26, 0.16), vec3(1.0, 0.95, 0.78), 0.32) * sheen;

        float inkBx = 1.0 - smoothstep(0.0020 - fw.x, 0.0020 + fw.x, min(uv.x, 1.0 - uv.x));
        float inkBy = 1.0 - smoothstep(0.0012 - fw.y, 0.0012 + fw.y, min(uv.y, 1.0 - uv.y));
        float outerInkMask = clamp(max(inkBx, inkBy), 0.0, 1.0);

        vec3 col = mix(surf, lineCol, lineMask);
        return mix(col, vec3(0.04, 0.04, 0.05), outerInkMask);
    }
    return mix(baseCol, lineCol, lineMask);
}

// Hachura inclinada procedural filtrada por fwidth
float evalHatch(vec3 wp, float strength) {
    if (strength <= 0.001) return 1.0;
    float coord = (wp.x + wp.y * 0.85 + wp.z * 0.65) * 42.0;
    float w = max(fwidth(coord), 0.01);
    float wave = abs(fract(coord) - 0.5);
    float distFade = 1.0 - smoothstep(0.25, 0.75, w);
    float line = smoothstep(0.18 - w, 0.18 + w, wave);
    return mix(1.0, mix(1.0 - 0.55 * strength, 1.0, line), distFade);
}

mediump vec3 srgbToLinear(mediump vec3 c) {
    return pow(max(c, vec3(0.0)), vec3(2.2));
}

void main() {
    vec3 N = normalize(vWorldNormal);
    vec3 V = normalize(uEyePos[vViewID].xyz - vWorldPos);
    vec3 L = normalize(uLightDir.xyz);

    int matType = int(uMaterialParams.x + 0.5);
    mediump vec3 albedo = vColor.rgb * uBaseTint.rgb;

    if (matType == 1) {
        // Piso do dojo com feixes solares procedurais e brilho envernizado no YuasaInk
        albedo = evalDojoFloor(albedo, vWorldPos, V, L, uPresetParams.x);
    } else if (matType == 2) {
        // Tampo da mesa com linhas ITTF apenas na face superior
        if (N.y > 0.5) {
            mediump vec3 tableBase = (uPresetParams.x < 0.5) ? vec3(0.114, 0.455, 0.322) : albedo; // #1D7452
            albedo = evalTableTop(tableBase, uAccentColor.rgb, vUV, V, L, uPresetParams.x);
        } else if (uPresetParams.x > 2.5) {
            albedo = vec3(0.84, 0.87, 0.92);
        } else {
            albedo = (uPresetParams.x < 0.5) ? vec3(0.067, 0.306, 0.216) : vec3(0.08, 0.11, 0.16); // #114E37
        }
    } else if (matType == 3) {
        // Personagens cristalinos low-poly & objetos de vidro/cristal (flatN estilo SUPERHOT)
        vec3 rawFlat = cross(dFdx(vWorldPos), dFdy(vWorldPos));
        vec3 flatN = (dot(rawFlat, rawFlat) > 1e-10) ? normalize(rawFlat) : N;
        if (dot(flatN, N) < 0.0) flatN = -flatN;
        N = flatN;

        bool isGlassObj = (uMaterialParams.w > 0.1);
        bool isSuperhot = (uPresetParams.x > 2.5);

        if (uMaterialParams.z < -0.5 && !isSuperhot) {
            // Placa do peito com estrela 5 pontas (Peco)
            vec2 p = (vUV - vec2(0.5)) * 2.0;
            float d = sdStar5(p, 0.58, 0.42);
            float fwStar = max(fwidth(d), 0.005);
            mediump float starMask = 1.0 - smoothstep(-fwStar, fwStar, d);
            albedo = mix(albedo, uAccentColor.rgb, starMask);
        }

        mediump float ndotl = dot(N, L);
        mediump float ndotv = max(dot(N, V), 0.0);
        vec3 H = normalize(L + V);
        mediump float ndoth = max(dot(N, H), 0.0);

        // Variacao sutil por orientacao de faceta para destacar planos poligonais
        mediump float facetBias = dot(N, vec3(0.18, 0.27, -0.21)) * 0.14;
        mediump float fNdotl = ndotl + facetBias;
        mediump float facetLit = smoothstep(0.26, 0.30, fNdotl);
        mediump float facetMid = smoothstep(-0.18, -0.14, fNdotl);

        if (isSuperhot && !isGlassObj) {
            // Personagem 100% CRISTAL VERMELHO-RUBI SUPERHOT (#E8141E / #FFAE19 / #5E040A)
            mediump vec3 rubyBase = vec3(0.910, 0.078, 0.118);
            mediump vec3 goldLit = vec3(1.000, 0.682, 0.098);
            mediump vec3 rubyShadow = vec3(0.369, 0.016, 0.039);

            mediump vec3 cShaded = mix(rubyShadow, rubyBase, facetMid);
            cShaded = mix(cShaded, goldLit, facetLit * 0.85);

            mediump float specCrystal = smoothstep(0.82, 0.88, ndoth) * max(facetMid, 0.25);
            cShaded = mix(cShaded, goldLit * 1.25, specCrystal * 0.88);

            mediump float fresnel = smoothstep(0.34, 0.72, pow(1.0 - ndotv, 2.4));
            cShaded += mix(rubyBase, goldLit, 0.72) * fresnel * 0.72;

            fragColor = vec4(srgbToLinear(cShaded), 1.0);
            return;
        }

        if (isGlassObj) {
            // Objetos quebraveis e estilhacos cristalinos (Bottle, Vase, GlassPane, Shard)
            mediump vec3 glassShadow = albedo * (isSuperhot
                ? vec3(0.32, 0.38, 0.48)
                : mix(uShadowTint.rgb, vec3(0.25, 0.32, 0.42), 0.45));
            mediump vec3 glassLit = mix(albedo, vec3(1.0, 0.96, 0.88), 0.35) * 1.22;

            mediump vec3 gShaded = mix(glassShadow, albedo, facetMid);
            gShaded = mix(gShaded, glassLit, facetLit);

            mediump vec3 specCol = isSuperhot ? vec3(1.000, 0.682, 0.098) : vec3(1.0, 0.90, 0.68);
            mediump float specCrystal = smoothstep(0.80, 0.87, ndoth) * max(facetMid, 0.30);
            gShaded += specCol * specCrystal * 0.82;

            mediump float fresnel = smoothstep(0.28, 0.68, pow(1.0 - ndotv, 2.2));
            gShaded += mix(albedo, vec3(1.0), 0.65) * fresnel * (0.48 + 0.35 * uMaterialParams.y);

            fragColor = vec4(srgbToLinear(gShaded), clamp(uBaseTint.a, 0.0, 1.0));
            return;
        }

        // YuasaInk / MangaBW / TournamentClean: acabamento cristalino facetado sobre uniformes anime
        mediump vec3 cShadow = albedo * uShadowTint.rgb;
        mediump vec3 cMid = mix(cShadow, albedo, 0.68);
        mediump vec3 cLit = (uPresetParams.x < 0.5) ? (albedo * vec3(1.12, 1.08, 1.01)) : (albedo * 1.10);
        mediump vec3 cShaded = mix(cShadow, cMid, facetMid);
        cShaded = mix(cShaded, cLit, facetLit);

        mediump float specCrystal = smoothstep(0.84, 0.90, ndoth) * facetLit;
        cShaded += vec3(1.0, 0.78, 0.34) * specCrystal * 0.62;

        mediump float hatchVal = evalHatch(vWorldPos, uPresetParams.z);
        cShaded *= mix(1.0, hatchVal, 1.0 - facetMid);

        if (uPresetParams.x < 0.5) {
            mediump float satLuma = dot(cShaded, vec3(0.299, 0.587, 0.114));
            cShaded = clamp(mix(vec3(satLuma), cShaded, 1.16), 0.0, 1.35);
        }

        if (uSelectiveFlags.x > 0.5) {
            mediump float luma = dot(cShaded, vec3(0.299, 0.587, 0.114));
            mediump float bwStep = smoothstep(0.32, 0.38, luma);
            mediump vec3 paper = vec3(0.925, 0.914, 0.882);
            mediump vec3 ink = vec3(0.035, 0.039, 0.051);
            mediump vec3 midTone = mix(ink, paper, hatchVal * 0.72);
            cShaded = mix(mix(ink, midTone, facetMid), paper, bwStep);
        }

        mediump float fresnel = smoothstep(0.32, 0.70, pow(1.0 - ndotv, 2.5));
        mediump vec3 rimCol = mix(vec3(1.0, 0.88, 0.55), uAccentColor.rgb, 0.45);
        cShaded += rimCol * fresnel * max(0.32, uMaterialParams.y * 0.75);

        fragColor = vec4(srgbToLinear(cShaded), 1.0);
        return;
    } else if (matType == 8) {
        // Manequim SUPERHOT sem rosto (todos os presets): cor solida por oponente (vColor),
        // facetas planas sutis, 3 tons limpos + brilho branco suave. Sem rim/aura colorido,
        // sem hachura e sem dessaturacao MangaBW (oponente sempre legivel por cor).
        vec3 rawFlatM = cross(dFdx(vWorldPos), dFdy(vWorldPos));
        vec3 flatNM = (dot(rawFlatM, rawFlatM) > 1e-10) ? normalize(rawFlatM) : N;
        if (dot(flatNM, N) < 0.0) flatNM = -flatNM;

        mediump vec3 baseM = albedo;
        mediump float mNdotl = dot(flatNM, L) + dot(flatNM, vec3(0.18, 0.27, -0.21)) * 0.10;
        mediump float mLit = smoothstep(0.20, 0.30, mNdotl);
        mediump float mMid = smoothstep(-0.25, -0.15, mNdotl);
        mediump vec3 mCol = mix(baseM * 0.42, baseM * 0.72, mMid);
        mCol = mix(mCol, min(baseM * 1.08 + vec3(0.03), vec3(1.0)), mLit);

        vec3 Hm = normalize(L + V);
        mediump float mSpec = smoothstep(0.90, 0.96, max(dot(flatNM, Hm), 0.0)) * mLit;
        mCol += vec3(0.16) * mSpec;

        // Escurecimento leve na silhueta (normal suave) para recortar contra a galeria branca
        mediump float mEdge = smoothstep(0.55, 0.95, pow(1.0 - max(dot(N, V), 0.0), 1.5));
        mCol = mix(mCol, baseM * 0.38, mEdge * 0.35);

        fragColor = vec4(srgbToLinear(mCol), 1.0);
        return;
    } else if (matType == 4 && uPresetParams.x > 2.5 && uBaseTint.g > 0.80) {
        // Raquete SUPERHOT: preto fosco com borracha vermelha (#E8141E)
        if (vColor.r > 0.5 && vColor.g < 0.35) {
            albedo = vec3(0.910, 0.078, 0.118);
        } else {
            albedo = vec3(0.060, 0.060, 0.075);
        }
    } else if (matType == 6) {
        // Janelas brilhantes das paredes (lampCol lum ~0.938 vs wallCol ~0.893): vidro iluminado pelo sol
        mediump float vertLum = dot(vColor.rgb, vec3(0.299, 0.587, 0.114));
        if (uPresetParams.x > 2.5) {
            if (vertLum > 0.915) {
                fragColor = vec4(srgbToLinear(vec3(0.99, 0.995, 1.0)), 1.0);
                return;
            }
            // Galeria branca minimalista SUPERHOT (volumes arquitetonicos em branco/gelo limpo)
            mediump float archTone = mix(0.85, 0.99, smoothstep(0.15, 0.95, vertLum));
            albedo = uBaseTint.rgb * archTone;
        } else if (uPresetParams.x < 0.5) {
            // YuasaInk: janelas brilhantes (#FFF9E0), lambris com ripas verticais + nanquim, forro de madeira no teto
            if (vertLum > 0.915) {
                mediump float winGrad = 0.90 + 0.16 * clamp((vWorldPos.y - 1.45) / 2.45, 0.0, 1.0);
                mediump vec3 sunGlass = vec3(1.0, 0.976, 0.878) * winGrad; // #FFF9E0
                fragColor = vec4(srgbToLinear(sunGlass) * 1.16, 1.0);
                return;
            }

            mediump float wainscot = 1.0 - smoothstep(1.12, 1.18, vWorldPos.y);
            mediump vec3 baseWall = mix(albedo, albedo * vec3(0.56, 0.36, 0.22), wainscot);
            mediump float isWoodSurf = smoothstep(0.02, 0.08, vColor.r - vColor.b);

            if (vWorldPos.y < 1.50) {
                // Ripas verticais de madeira nos lambris com linhas finas de nanquim e veio quente (+/-8%)
                mediump float slatCoord = (vWorldPos.x + vWorldPos.z) * 5.5;
                mediump float slatCell = floor(slatCoord);
                mediump float slatFrac = fract(slatCoord);
                mediump float slatFw = clamp(fwidth(slatCoord), 0.004, 0.25);
                mediump float slatEdge = min(slatFrac, 1.0 - slatFrac);
                mediump float slatLine = 1.0 - smoothstep(0.020, 0.020 + slatFw * 1.4, slatEdge);
                mediump float slatRnd = hash21(vec2(slatCell, 7.3));
                mediump float grainWave = sin(vWorldPos.y * 20.0 + slatRnd * 6.2831 + sin(slatCoord * 3.14159) * 1.3) * 0.5 + 0.5;
                mediump float warmVar = 0.92 + 0.16 * mix(slatRnd, grainWave, 0.38); // +/-8% tonalidade ambar/carvalho
                mediump vec3 woodTone = baseWall * mix(1.0, warmVar, isWoodSurf);
                mediump float isVert = 1.0 - smoothstep(0.35, 0.65, abs(N.y));
                mediump vec3 inkSeam = vec3(0.22, 0.11, 0.05);
                albedo = mix(woodTone, inkSeam, slatLine * isVert * isWoodSurf * 0.72);
            } else if (vWorldPos.y > 4.25) {
                // Forro do teto com linhas sutis de tabuas de madeira quente
                mediump float ceilCoord = vWorldPos.x * 3.1;
                mediump float ceilCell = floor(ceilCoord);
                mediump float ceilFrac = fract(ceilCoord);
                mediump float ceilFw = clamp(fwidth(ceilCoord), 0.004, 0.25);
                mediump float ceilEdge = min(ceilFrac, 1.0 - ceilFrac);
                mediump float ceilLine = 1.0 - smoothstep(0.018, 0.018 + ceilFw * 1.4, ceilEdge);
                mediump float ceilRnd = hash21(vec2(ceilCell, 19.1));
                mediump vec3 ceilTone = baseWall * (0.94 + 0.12 * ceilRnd);
                mediump vec3 ceilInk = ceilTone * vec3(0.56, 0.44, 0.32);
                albedo = mix(ceilTone, ceilInk, ceilLine * 0.58);
            } else {
                // Paredes superiores: paineis sutis de madeira quente preservando quadro/cartazes
                mediump float panelCoord = (vWorldPos.x + vWorldPos.z) * 1.8;
                mediump float panelFrac = fract(panelCoord);
                mediump float panelFw = clamp(fwidth(panelCoord), 0.004, 0.25);
                mediump float panelLine = 1.0 - smoothstep(0.012, 0.012 + panelFw * 1.3, min(panelFrac, 1.0 - panelFrac));
                mediump float panelRnd = hash21(vec2(floor(panelCoord), 11.7));
                mediump float isUpperWood = isWoodSurf * (1.0 - smoothstep(0.76, 0.86, vertLum));
                mediump vec3 upperTone = baseWall * mix(1.0, 0.95 + 0.10 * panelRnd, isUpperWood);
                albedo = mix(upperTone, upperTone * vec3(0.60, 0.46, 0.34), panelLine * isUpperWood * 0.45);
            }
        } else {
            // MangaBW / TournamentClean: parede do dojo com wainscoting na base
            mediump float wainscot = 1.0 - smoothstep(1.12, 1.18, vWorldPos.y);
            mediump vec3 woodLower = albedo * vec3(0.56, 0.36, 0.22);
            mediump float stripe = smoothstep(0.45, 0.55, sin((vWorldPos.x * 0.65 + vWorldPos.y * 0.45) * 2.2));
            mediump vec3 upperWall = mix(albedo, albedo * 0.88, stripe * 0.25);
            albedo = mix(upperWall, woodLower, wainscot);
        }
    }

    // Oculos / Olhos emissivos estilizados (Smile, Dragon, Peco, Kong)
    if (matType == 5) {
        mediump float diagShine = smoothstep(0.08, 0.16, abs(vUV.x - vUV.y - 0.12 + sin(uPresetParams.y * 2.2) * 0.08));
        mediump vec3 glassesCol = mix(vec3(1.0), uAccentColor.rgb, diagShine);
        if (uSelectiveFlags.x > 0.5 && uMaterialParams.w < 0.35) {
            glassesCol = vec3(mix(1.0, 0.10, diagShine));
        }
        fragColor = vec4(srgbToLinear(glassesCol) * (1.15 + uMaterialParams.w), 1.0);
        return;
    }

    // Casca de aura energetica translucida do oponente
    if (matType == 7) {
        mediump float ndotv = clamp(dot(N, V), 0.0, 1.0);
        mediump float rim = pow(1.0 - ndotv, 1.85);
        mediump float wave = 0.65 + 0.35 * sin(vWorldPos.y * 14.0 - uPresetParams.y * 8.5 + vWorldPos.x * 7.0);
        mediump float alpha = clamp(rim * wave * uAccentColor.a, 0.0, 0.85);
        mediump vec3 auraCol = mix(uAccentColor.rgb, vec3(1.0), rim * 0.35);
        fragColor = vec4(srgbToLinear(auraCol), alpha);
        return;
    }

    // Cel-Shading em 3 degraus (Lit / Mid / Shadow Frio) anti-aliased com fwidth()
    mediump float ndotl = dot(N, L);
    mediump float fw = clamp(fwidth(ndotl) * 1.4, 0.015, 0.12);
    mediump float stepLit = smoothstep(0.28 - fw, 0.28 + fw, ndotl);
    mediump float stepMid = smoothstep(-0.18 - fw, -0.18 + fw, ndotl);

    mediump vec3 shadowCol = albedo * uShadowTint.rgb;
    if (uPresetParams.x < 0.5 && matType == 2) {
        // Mesa esmeralda anime: #114E37 na sombra para preservar saturacao e contraste com brilho solar
        shadowCol = (N.y > 0.5)
            ? evalTableTop(vec3(0.067, 0.306, 0.216), uAccentColor.rgb * 0.86, vUV, V, L, uPresetParams.x)
            : vec3(0.067, 0.306, 0.216);
    }
    mediump vec3 midCol = mix(shadowCol, albedo, 0.64);
    mediump vec3 litCol = (uPresetParams.x < 0.5) ? (albedo * vec3(1.10, 1.06, 0.99)) : (albedo * 1.08);

    // Highlight especular nitido estilo anime em objetos hero (nao no dojo)
    vec3 H = normalize(L + V);
    mediump float ndoth = max(dot(N, H), 0.0);
    mediump float specStep = smoothstep(0.92, 0.94, ndoth) * stepLit;
    if ((matType == 0 || matType == 2 || matType == 4) && !(uPresetParams.x > 2.5 && matType == 4 && uBaseTint.g > 0.80)) {
        litCol += vec3(0.22) * specStep;
    }
    if (uPresetParams.x < 0.5 && matType == 2 && N.y > 0.5) {
        // Glint especular sutil no tampo da mesa (sheen principal vem de evalTableTop)
        mediump float tableGlint = smoothstep(0.86, 0.92, ndoth) * stepLit;
        litCol += vec3(0.14, 0.13, 0.09) * tableGlint;
    } else if (uPresetParams.x > 2.5 && matType == 2 && N.y > 0.5) {
        // Reflexo branco-cristal sutil na mesa SUPERHOT
        mediump float crystalSheen = smoothstep(0.74, 0.92, ndoth) * stepLit;
        litCol += vec3(0.14, 0.16, 0.20) * crystalSheen;
    }

    mediump vec3 shaded = mix(shadowCol, midCol, stepMid);
    shaded = mix(shaded, litCol, stepLit);

    // Cross-hatching procedural cacheado (chamado apenas 1x para Adreno 650)
    mediump float hatchVal = evalHatch(vWorldPos, uPresetParams.z);
    mediump float shadowRegion = 1.0 - stepMid;
    shaded *= mix(1.0, hatchVal, shadowRegion);

    // Boost leve de saturacao anime no preset YuasaInk (mantem brancos neutros)
    if (uPresetParams.x < 0.5) {
        mediump float satLuma = dot(shaded, vec3(0.299, 0.587, 0.114));
        shaded = clamp(mix(vec3(satLuma), shaded, 1.18), 0.0, 1.35);
    }

    // Modo Manga B&W: dessatura ambiente, mantem Selective Color em matType == 4 (bola & borracha vermelha)
    if (uSelectiveFlags.x > 0.5 && matType != 4) {
        mediump float luma = dot(shaded, vec3(0.299, 0.587, 0.114));
        mediump float bwStep = smoothstep(0.32, 0.38, luma);
        mediump vec3 paper = vec3(0.925, 0.914, 0.882);
        mediump vec3 ink = vec3(0.035, 0.039, 0.051);
        mediump vec3 midTone = mix(ink, paper, hatchVal * 0.72);
        shaded = mix(mix(ink, midTone, stepMid), paper, bwStep);
    }

    // Arena Spotlight dramatico em Match Point / Deuce (suave no YuasaInk para manter luminosidade)
    if (uSelectiveFlags.w > 0.5 && (matType == 1 || matType == 6)) {
        mediump float dramaDim = (uPresetParams.x < 0.5) ? 0.86 : ((uPresetParams.x > 1.5) ? 0.90 : 0.80);
        shaded *= dramaDim;
    }

    // Rim light energetico / recorte solar dourado-quente (#FFE8A8)
    mediump float ndotv = max(dot(N, V), 0.0);
    mediump float rimBase = pow(1.0 - ndotv, 3.0);
    mediump float rim = rimBase * uMaterialParams.y;
    if (uPresetParams.x < 0.5 && uMaterialParams.y > 0.01) {
        mediump vec3 sunRimCol = vec3(1.0, 0.910, 0.659); // #FFE8A8
        mediump float sunBias = 0.45 + 0.55 * clamp(ndotl * 0.5 + 0.5, 0.0, 1.0);
        if (matType == 4 && uMaterialParams.w > 0.01) {
            // Bola flamejante / energetica
            shaded += uAccentColor.rgb * (0.16 + 0.68 * smoothstep(0.24, 0.68, rimBase)) * uMaterialParams.w;
        } else if (matType == 0 || matType == 3) {
            mediump vec3 heroRimCol = mix(sunRimCol, uAccentColor.rgb, clamp(uAccentColor.a * 0.45, 0.0, 0.45));
            shaded += heroRimCol * smoothstep(0.28, 0.68, rim) * sunBias * 0.72;
        } else if (matType == 2 || matType == 4) {
            shaded += sunRimCol * smoothstep(0.30, 0.72, rim) * sunBias * 0.62;
        } else {
            shaded += uAccentColor.rgb * smoothstep(0.32, 0.72, rim);
        }
    } else {
        shaded += uAccentColor.rgb * smoothstep(0.32, 0.72, rim);
    }

    // Fresnel Ink Edge para arquitetura do dojo (zero draw call extra)
    if (uMaterialParams.z > 0.001) {
        mediump float inkEdge = 1.0 - smoothstep(uInkColor.a - 0.06, uInkColor.a + 0.06, ndotv);
        shaded = mix(shaded, uInkColor.rgb, inkEdge * uMaterialParams.z);
    }

    fragColor = vec4(srgbToLinear(shaded), 1.0);
}
)GLSL";

// ============================================================================
// 2. Inverted-Hull Ink Outline Shader (glCullFace(GL_FRONT))
// ============================================================================
inline constexpr const char* kInkOutlineVert = R"GLSL(
#ifdef USE_MULTIVIEW
#extension GL_OVR_multiview2 : require
layout(num_views = 2) in;
#define HPP_VIEW_ID uint(gl_ViewID_OVR)
#else
uniform int uViewIndex;
#define HPP_VIEW_ID uint(uViewIndex)
#endif

layout(location = 0) in vec3 aPos;
layout(location = 4) in vec3 aSmoothNormal;
layout(location = 5) in float aJointIdx;

layout(std140, binding = 1) uniform ScenePresetUBO {
    mat4 uViewProj[2];
    vec4 uEyePos[2];
    vec4 uLightDir;
    vec4 uPresetParams;   // w: outlineScale
    vec4 uShadowTint;
    vec4 uInkColor;
    vec4 uSelectiveFlags;
};

layout(std140, binding = 2) uniform ObjectUBO {
    mat4 uModel;
    vec4 uMaterialParams;
    vec4 uAccentColor;
    vec4 uBaseTint;
    mat4 uJointMats[14];
};

uniform float uOutlineWidthMeters;

void main() {
    mat4 skinMat = mat4(1.0);
    if (aJointIdx >= 0.0) {
        int j = clamp(int(aJointIdx + 0.5), 0, 13);
        skinMat = uJointMats[j];
    }

    mat4 worldMat = uModel * skinMat;
    vec4 wp = worldMat * vec4(aPos, 1.0);
    vec3 wn = normalize(mat3(worldMat) * aSmoothNormal);

    float dist = length(uEyePos[HPP_VIEW_ID].xyz - wp.xyz);
    float width = uOutlineWidthMeters * uPresetParams.w * clamp(dist * 0.65, 0.65, 2.2);
    wp.xyz += wn * width;

    gl_Position = uViewProj[HPP_VIEW_ID] * wp;
}
)GLSL";

inline constexpr const char* kInkOutlineFrag = R"GLSL(
precision mediump float;

layout(std140, binding = 1) uniform ScenePresetUBO {
    mat4 uViewProj[2];
    vec4 uEyePos[2];
    vec4 uLightDir;
    vec4 uPresetParams;
    vec4 uShadowTint;
    vec4 uInkColor;
    vec4 uSelectiveFlags;
};

out vec4 fragColor;

vec3 srgbToLinear(vec3 c) {
    return pow(max(c, vec3(0.0)), vec3(2.2));
}

void main() {
    fragColor = vec4(srgbToLinear(uInkColor.rgb), 1.0);
}
)GLSL";

// ============================================================================
// 3. Analytic Net Grid Shader (Anti-aliased via fwidth)
// ============================================================================
inline constexpr const char* kNetGridVert = R"GLSL(
#ifdef USE_MULTIVIEW
#extension GL_OVR_multiview2 : require
layout(num_views = 2) in;
#define HPP_VIEW_ID uint(gl_ViewID_OVR)
#else
uniform int uViewIndex;
#define HPP_VIEW_ID uint(uViewIndex)
#endif

layout(location = 0) in vec3 aPos;
layout(location = 2) in vec2 aUV;

layout(std140, binding = 1) uniform ScenePresetUBO {
    mat4 uViewProj[2];
    vec4 uEyePos[2];
    vec4 uLightDir;
    vec4 uPresetParams;
    vec4 uShadowTint;
    vec4 uInkColor;
    vec4 uSelectiveFlags;
};

layout(std140, binding = 2) uniform ObjectUBO {
    mat4 uModel;
    vec4 uMaterialParams;
    vec4 uAccentColor;
    vec4 uBaseTint;
    mat4 uJointMats[14];
};

out vec2 vUV;

void main() {
    vUV = aUV;
    vec4 wp = uModel * vec4(aPos, 1.0);
    gl_Position = uViewProj[HPP_VIEW_ID] * wp;
}
)GLSL";

inline constexpr const char* kNetGridFrag = R"GLSL(
precision mediump float;

in vec2 vUV;
uniform vec4 uNetColor; // rgb: cor da malha, a: opacidade da fita
uniform vec4 uNetSize;  // x: largura (m), y: altura (m), z: numero de buracos
uniform vec4 uNetHoles[4]; // buracos queimados: xy (m, x centrado), z: raio, w: calor da brasa

out vec4 fragColor;

vec3 srgbToLinear(vec3 c) {
    return pow(max(c, vec3(0.0)), vec3(2.2));
}

void main() {
    vec2 grid = vUV * vec2(120.0, 10.0);
    vec2 fw = max(fwidth(grid), vec2(0.02));
    vec2 cell = abs(fract(grid) - 0.5);
    float distFade = 1.0 - smoothstep(0.35, 0.85, max(fw.x, fw.y));

    float lineU = 1.0 - smoothstep(0.08, 0.08 + fw.x, cell.x);
    float lineV = 1.0 - smoothstep(0.08, 0.08 + fw.y, cell.y);
    float mesh = max(lineU, lineV) * distFade;

    float topTape = smoothstep(0.89, 0.92, vUV.y);
    vec3 col = mix(uNetColor.rgb, vec3(0.97), topTape);
    float alpha = max(mesh * 0.68, topTape * uNetColor.a);

    // Buracos queimados pela bola de fogo: centro vazado, borda irregular carbonizada com brasa
    float burn = 0.0;
    float ember = 0.0;
    vec2 p = vec2((vUV.x - 0.5) * uNetSize.x, vUV.y * uNetSize.y);
    for (int i = 0; i < 4; ++i) {
        if (float(i) < uNetSize.z) {
            vec4 h = uNetHoles[i];
            vec2 d = p - h.xy;
            float dist = length(d);
            float ang = atan(d.y, d.x);
            float rr = h.z * (1.0 + 0.16 * sin(ang * 7.0 + h.x * 53.0) + 0.07 * sin(ang * 13.0 + h.y * 91.0));
            if (dist < rr) discard;
            float ring = 1.0 - smoothstep(rr, rr * 1.7 + 0.002, dist);
            burn = max(burn, ring);
            ember = max(ember, h.w * (1.0 - smoothstep(rr, rr * 1.25 + 0.001, dist)));
        }
    }
    col = mix(col, vec3(0.06, 0.035, 0.02), burn * 0.9);
    alpha = max(alpha, burn * 0.85);
    vec3 lin = srgbToLinear(col) + vec3(1.0, 0.42, 0.06) * ember * 2.2;
    alpha = max(alpha, ember);

    fragColor = vec4(lin, alpha);
}
)GLSL";

// ============================================================================
// 4. Ball Ribbon Trail Shader (Per-eye Billboarding, Spin-Colored)
// ============================================================================
inline constexpr const char* kBallRibbonVert = R"GLSL(
#ifdef USE_MULTIVIEW
#extension GL_OVR_multiview2 : require
layout(num_views = 2) in;
#define HPP_VIEW_ID uint(gl_ViewID_OVR)
#else
uniform int uViewIndex;
#define HPP_VIEW_ID uint(uViewIndex)
#endif

layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aTangent;
layout(location = 2) in vec4 aData; // x: uProgress(0=head..1=tail), y: side(-1/+1), z: halfWidthMeters, w: speedNorm

layout(std140, binding = 1) uniform ScenePresetUBO {
    mat4 uViewProj[2];
    vec4 uEyePos[2];
    vec4 uLightDir;
    vec4 uPresetParams;
    vec4 uShadowTint;
    vec4 uInkColor;
    vec4 uSelectiveFlags;
};

uniform vec4 uTrailColors[2]; // [0]=headRGBA, [1]=tailRGBA
uniform vec4 uTrailState;     // x: mode (0=Flat,1=Backspin,2=Topspin/Smash,3=Sidespin), y: spinPhase, z: intensity, w: time

out vec2 vUV;
out vec4 vHeadCol;
out vec4 vTailCol;
out float vMode;
out float vSpinPhase;

void main() {
    vec3 toEye = normalize(uEyePos[HPP_VIEW_ID].xyz - aPos);
    vec3 tang = normalize(aTangent + vec3(1e-5, 0.0, 0.0));
    vec3 sideDir = cross(toEye, tang);
    float sideLen = length(sideDir);
    sideDir = (sideLen > 1e-4) ? (sideDir / sideLen) : vec3(1.0, 0.0, 0.0);

    float taper = pow(max(1.0 - aData.x, 0.0), 1.35);
    vec3 worldPos = aPos + sideDir * (aData.y * aData.z * taper);

    vUV = vec2(aData.x, aData.y * 0.5 + 0.5);
    vHeadCol = uTrailColors[0];
    vTailCol = uTrailColors[1];
    vMode = uTrailState.x;
    vSpinPhase = uTrailState.y;

    gl_Position = uViewProj[HPP_VIEW_ID] * vec4(worldPos, 1.0);
}
)GLSL";

inline constexpr const char* kBallRibbonFrag = R"GLSL(
precision mediump float;

in vec2 vUV;
in vec4 vHeadCol;
in vec4 vTailCol;
in float vMode;
in float vSpinPhase;

out vec4 fragColor;

vec3 srgbToLinear(vec3 c) {
    return pow(max(c, vec3(0.0)), vec3(2.2));
}

void main() {
    float edgeDist = abs(vUV.y - 0.5) * 2.0;
    float pattern = 1.0;

    if (vMode > 2.5) {
        // Sidespin: onda torcida magenta/violeta
        float twist = sin(vUV.x * 24.0 - vSpinPhase + vUV.y * 6.2831);
        pattern = (1.0 - smoothstep(0.60, 0.98, edgeDist)) * (0.70 + 0.30 * smoothstep(-0.2, 0.5, twist));
    } else if (vMode > 1.5) {
        // Topspin / Smash: pincelada agressiva serrilhada dourada/carmesim
        float brush = sin(vUV.x * 36.0 - vSpinPhase * 2.0) * 0.16;
        pattern = 1.0 - smoothstep(0.68 + brush, 0.98, edgeDist);
    } else if (vMode > 0.5) {
        // Backspin: precisao geometrica ciano
        float seg = step(0.18, fract(vUV.x * 16.0));
        pattern = (1.0 - smoothstep(0.74, 0.98, edgeDist)) * (0.65 + 0.35 * seg);
    } else {
        pattern = 1.0 - smoothstep(0.55, 0.98, edgeDist);
    }

    float headFade = smoothstep(0.0, 0.04, vUV.x);
    float tailFade = pow(max(1.0 - vUV.x, 0.0), 1.45);
    vec4 col = mix(vHeadCol, vTailCol, vUV.x);
    float coreBoost = 1.0 - smoothstep(0.0, 0.48, edgeDist);
    float edgeFlame = smoothstep(0.32, 0.92, edgeDist);
    float hdrGain = 1.0 + coreBoost * 0.38;

    if (vMode > 1.5 && vMode <= 2.5) {
        // Nucleo branco-amarelo incandescente com borda laranja-vermelho flamejante
        vec3 coreIncandescent = vec3(1.0, 0.98, 0.78);
        vec3 flameEdge = mix(vec3(1.0, 0.44, 0.06), vec3(0.98, 0.16, 0.04), vUV.x);
        col.rgb = mix(col.rgb, flameEdge, edgeFlame * 0.78);
        col.rgb = mix(col.rgb, coreIncandescent, coreBoost * 0.72);
        hdrGain = 1.0 + coreBoost * 0.68;
    } else if (vMode > 0.5 && vMode <= 1.5) {
        // Backspin Smile: nucleo branco-ciano + borda ciano eletrico
        vec3 cyanEdge = vec3(0.0, 0.96, 1.0);
        col.rgb = mix(col.rgb, cyanEdge, edgeFlame * 0.65);
        col.rgb = mix(col.rgb, vec3(0.92, 1.0, 1.0), coreBoost * 0.62);
        hdrGain = 1.0 + coreBoost * 0.52;
    } else {
        col.rgb = mix(col.rgb, vec3(1.0, 0.98, 0.90), coreBoost * 0.48);
    }

    col.a *= pattern * headFade * tailFade;
    fragColor = vec4(srgbToLinear(col.rgb) * hdrGain, col.a);
}
)GLSL";

// ============================================================================
// 5. Instanced Shockwave / Impact Spark Rings
// ============================================================================
inline constexpr const char* kShockwaveVert = R"GLSL(
#ifdef USE_MULTIVIEW
#extension GL_OVR_multiview2 : require
layout(num_views = 2) in;
#define HPP_VIEW_ID uint(gl_ViewID_OVR)
#else
uniform int uViewIndex;
#define HPP_VIEW_ID uint(uViewIndex)
#endif

layout(location = 0) in vec2 aQuadPos; // -1..+1
layout(location = 1) in mat4 iModel;    // cols 1, 2, 3, 4
layout(location = 5) in vec4 iColor;
layout(location = 6) in float iProgress;

layout(std140, binding = 1) uniform ScenePresetUBO {
    mat4 uViewProj[2];
    vec4 uEyePos[2];
    vec4 uLightDir;
    vec4 uPresetParams;
    vec4 uShadowTint;
    vec4 uInkColor;
    vec4 uSelectiveFlags;
};

out vec2 vUV;
out vec4 vColor;
out float vProgress;

void main() {
    vUV = aQuadPos;
    vColor = iColor;
    vProgress = iProgress;
    vec4 wp = iModel * vec4(aQuadPos.x, 0.0, aQuadPos.y, 1.0);
    gl_Position = uViewProj[HPP_VIEW_ID] * wp;
}
)GLSL";

inline constexpr const char* kShockwaveFrag = R"GLSL(
precision mediump float;

in vec2 vUV;
in vec4 vColor;
in float vProgress;

out vec4 fragColor;

vec3 srgbToLinear(vec3 c) {
    return pow(max(c, vec3(0.0)), vec3(2.2));
}

void main() {
    float r = length(vUV);
    if (r > 1.0) discard;

    float ring1Pos = mix(0.18, 0.92, vProgress);
    float ring1 = 1.0 - smoothstep(0.0, 0.06 * (1.0 - vProgress * 0.45), abs(r - ring1Pos));
    float ring2 = (1.0 - smoothstep(0.0, 0.035, abs(r - ring1Pos * 0.65))) * 0.55;

    float ang = atan(vUV.y, vUV.x);
    float rays = smoothstep(0.80, 0.96, abs(sin(ang * 5.0))) *
                 smoothstep(ring1Pos * 0.50, ring1Pos * 0.85, r) *
                 (1.0 - smoothstep(ring1Pos, ring1Pos + 0.18, r));

    float alpha = clamp(ring1 + ring2 + rays * 0.75, 0.0, 1.0) * vColor.a * (1.0 - vProgress);
    fragColor = vec4(srgbToLinear(vColor.rgb), alpha);
}
)GLSL";

// ============================================================================
// 5b. Ball Dynamic Contact Shadow Shader (Sem discard, alpha radial suave)
// ============================================================================
inline constexpr const char* kContactShadowVert = R"GLSL(
#ifdef USE_MULTIVIEW
#extension GL_OVR_multiview2 : require
layout(num_views = 2) in;
#define HPP_VIEW_ID uint(gl_ViewID_OVR)
#else
uniform int uViewIndex;
#define HPP_VIEW_ID uint(uViewIndex)
#endif

layout(location = 0) in vec2 aQuadPos; // -1..+1

layout(std140, binding = 1) uniform ScenePresetUBO {
    mat4 uViewProj[2];
    vec4 uEyePos[2];
    vec4 uLightDir;
    vec4 uPresetParams;
    vec4 uShadowTint;
    vec4 uInkColor;
    vec4 uSelectiveFlags;
};

layout(std140, binding = 2) uniform ObjectUBO {
    mat4 uModel;
    vec4 uMaterialParams;
    vec4 uAccentColor;
    vec4 uBaseTint;
    mat4 uJointMats[14];
};

out vec2 vUV;

void main() {
    vUV = aQuadPos;
    vec4 wp = uModel * vec4(aQuadPos.x, 0.0, aQuadPos.y, 1.0);
    gl_Position = uViewProj[HPP_VIEW_ID] * wp;
}
)GLSL";

inline constexpr const char* kContactShadowFrag = R"GLSL(
precision mediump float;

in vec2 vUV;

layout(std140, binding = 2) uniform ObjectUBO {
    mat4 uModel;
    vec4 uMaterialParams;
    vec4 uAccentColor; // rgb: shadow color, a: peak opacity
    vec4 uBaseTint;
    mat4 uJointMats[14];
};

out vec4 fragColor;

vec3 srgbToLinear(vec3 c) {
    return pow(max(c, vec3(0.0)), vec3(2.2));
}

void main() {
    float r = length(vUV);
    float alpha = smoothstep(1.0, 0.15, r) * uAccentColor.a;
    fragColor = vec4(srgbToLinear(uAccentColor.rgb), alpha);
}
)GLSL";

// ============================================================================
// 6. Peripheral Manga Speedlines (Zero-Nausea Dead Zone r < 0.62)
// ============================================================================
inline constexpr const char* kSpeedlinesVert = R"GLSL(
#ifdef USE_MULTIVIEW
#extension GL_OVR_multiview2 : require
layout(num_views = 2) in;
#endif

layout(location = 0) in vec2 aNDC;
out vec2 vNDC;

void main() {
    vNDC = aNDC;
    gl_Position = vec4(aNDC, 0.0, 1.0);
}
)GLSL";

inline constexpr const char* kSpeedlinesFrag = R"GLSL(
precision mediump float;

in vec2 vNDC;
uniform vec4 uSpeedlineParams; // x: activeAlpha, y: timeSec, z: crimsonMix, w: reserved

out vec4 fragColor;

vec3 srgbToLinear(vec3 c) {
    return pow(max(c, vec3(0.0)), vec3(2.2));
}

void main() {
    float r = length(vNDC);
    // Zona central livre (conforto VR absoluto)
    float mask = smoothstep(0.62, 0.96, r);
    if (mask <= 0.001) discard;
    if (uSpeedlineParams.x <= 0.001) discard;

    float angle = atan(vNDC.y, vNDC.x);
    float spikes = sin(angle * 48.0 + sin(angle * 13.0) * 1.4);
    float radialScroll = fract(r * 2.5 - uSpeedlineParams.y * 5.0);
    float streak = smoothstep(0.68, 0.94, spikes) * smoothstep(0.1, 0.5, radialScroll);

    vec3 inkCol = mix(vec3(0.04, 0.05, 0.07), vec3(0.85, 0.12, 0.22), uSpeedlineParams.z * 0.65);
    fragColor = vec4(srgbToLinear(inkCol), streak * mask * uSpeedlineParams.x);
}
)GLSL";

// ============================================================================
// 7. Diegetic 3D UI Quads (Solid + Bitmap Font Atlas) & Laser Lines
// ============================================================================
inline constexpr const char* kUiQuadVert = R"GLSL(
#ifdef USE_MULTIVIEW
#extension GL_OVR_multiview2 : require
layout(num_views = 2) in;
#define HPP_VIEW_ID uint(gl_ViewID_OVR)
#else
uniform int uViewIndex;
#define HPP_VIEW_ID uint(uViewIndex)
#endif

layout(location = 0) in vec2 aQuadPos; // -0.5..+0.5
layout(location = 1) in mat4 iModel;    // cols 1..4
layout(location = 5) in vec4 iColor;
layout(location = 6) in vec4 iUvRect;   // xy = uvMin, zw = uvMax
layout(location = 7) in float iTextured;

layout(std140, binding = 1) uniform ScenePresetUBO {
    mat4 uViewProj[2];
    vec4 uEyePos[2];
    vec4 uLightDir;
    vec4 uPresetParams;
    vec4 uShadowTint;
    vec4 uInkColor;
    vec4 uSelectiveFlags;
};

out vec2 vUV;
out vec4 vColor;
out float vTextured;

void main() {
    vec2 t = aQuadPos + vec2(0.5);
    // Quad topo = +Y -> uvMin.y, base = -Y -> uvMax.y (atlas padrao top-down)
    vUV = mix(vec2(iUvRect.x, iUvRect.w), vec2(iUvRect.z, iUvRect.y), t);
    vColor = iColor;
    vTextured = iTextured;

    vec4 wp = iModel * vec4(aQuadPos.x, aQuadPos.y, 0.0, 1.0);
    gl_Position = uViewProj[HPP_VIEW_ID] * wp;
}
)GLSL";

inline constexpr const char* kUiQuadFrag = R"GLSL(
precision mediump float;

in vec2 vUV;
in vec4 vColor;
in float vTextured;

uniform sampler2D uFontAtlas;

out vec4 fragColor;

vec3 srgbToLinear(vec3 c) {
    return pow(max(c, vec3(0.0)), vec3(2.2));
}

void main() {
    vec4 col = vColor;
    if (vTextured > 0.5) {
        vec4 tex = texture(uFontAtlas, vUV);
        col *= tex;
    }
    fragColor = vec4(srgbToLinear(col.rgb), col.a);
}
)GLSL";

inline constexpr const char* kUiLineVert = R"GLSL(
#ifdef USE_MULTIVIEW
#extension GL_OVR_multiview2 : require
layout(num_views = 2) in;
#define HPP_VIEW_ID uint(gl_ViewID_OVR)
#else
uniform int uViewIndex;
#define HPP_VIEW_ID uint(uViewIndex)
#endif

layout(location = 0) in vec2 aSegPos;   // x: -1..+1 (side), y: 0..1 (start..end)
layout(location = 1) in vec4 iStartRad; // xyz: startStage, w: radiusMeters
layout(location = 2) in vec4 iEndPad;   // xyz: endStage
layout(location = 3) in vec4 iColor;

layout(std140, binding = 1) uniform ScenePresetUBO {
    mat4 uViewProj[2];
    vec4 uEyePos[2];
    vec4 uLightDir;
    vec4 uPresetParams;
    vec4 uShadowTint;
    vec4 uInkColor;
    vec4 uSelectiveFlags;
};

out vec2 vSegUV;
out vec4 vColor;

void main() {
    vec3 p = mix(iStartRad.xyz, iEndPad.xyz, aSegPos.y);
    vec3 dir = normalize(iEndPad.xyz - iStartRad.xyz + vec3(0.0, 0.0, -1e-5));
    vec3 toEye = normalize(uEyePos[HPP_VIEW_ID].xyz - p);
    vec3 side = cross(toEye, dir);
    float sideLen = length(side);
    side = (sideLen > 1e-4) ? (side / sideLen) : vec3(1.0, 0.0, 0.0);

    float taper = mix(1.0, 0.45, aSegPos.y);
    vec3 wp = p + side * (aSegPos.x * iStartRad.w * taper);

    vSegUV = aSegPos;
    vColor = iColor;
    gl_Position = uViewProj[HPP_VIEW_ID] * vec4(wp, 1.0);
}
)GLSL";

inline constexpr const char* kUiLineFrag = R"GLSL(
precision mediump float;

in vec2 vSegUV;
in vec4 vColor;

out vec4 fragColor;

vec3 srgbToLinear(vec3 c) {
    return pow(max(c, vec3(0.0)), vec3(2.2));
}

void main() {
    float edge = 1.0 - smoothstep(0.25, 1.0, abs(vSegUV.x));
    float tipFade = 1.0 - smoothstep(0.85, 1.0, vSegUV.y);
    vec3 col = mix(vColor.rgb, vec3(1.0), edge * 0.45);
    fragColor = vec4(srgbToLinear(col), vColor.a * edge * tipFade);
}
)GLSL";

// ============================================================================
// 8. Volumetric Sunbeam Shafts (YuasaInk Transparent Additive Pass)
// ============================================================================
inline constexpr const char* kSunbeamVert = R"GLSL(
#ifdef USE_MULTIVIEW
#extension GL_OVR_multiview2 : require
layout(num_views = 2) in;
#define HPP_VIEW_ID uint(gl_ViewID_OVR)
#else
uniform int uViewIndex;
#define HPP_VIEW_ID uint(uViewIndex)
#endif

layout(location = 0) in vec3 aPos;
layout(location = 2) in vec2 aUV;
layout(location = 3) in vec4 aColor;

layout(std140, binding = 1) uniform ScenePresetUBO {
    mat4 uViewProj[2];
    vec4 uEyePos[2];
    vec4 uLightDir;
    vec4 uPresetParams;
    vec4 uShadowTint;
    vec4 uInkColor;
    vec4 uSelectiveFlags;
};

layout(std140, binding = 2) uniform ObjectUBO {
    mat4 uModel;
    vec4 uMaterialParams;
    vec4 uAccentColor;
    vec4 uBaseTint;
    mat4 uJointMats[14];
};

out vec2 vUV;
out vec4 vColor;

void main() {
    vUV = aUV;
    vColor = aColor;
    vec4 wp = uModel * vec4(aPos, 1.0);
    gl_Position = uViewProj[HPP_VIEW_ID] * wp;
}
)GLSL";

inline constexpr const char* kSunbeamFrag = R"GLSL(
precision mediump float;

in vec2 vUV;
in vec4 vColor;

out vec4 fragColor;

vec3 srgbToLinear(vec3 c) {
    return pow(max(c, vec3(0.0)), vec3(2.2));
}

void main() {
    const float kPi = 3.14159265;
    float sideFade = sin(clamp(vUV.x, 0.0, 1.0) * kPi);
    // MeshBuilder::CreateSunbeamQuads coloca uv.y=0 no piso (y=0.05) e uv.y=1 na janela (y=2.9)
    float floorSoft = smoothstep(0.0, 0.14, vUV.y);
    float beamTaper = mix(0.28, 1.0, vUV.y);
    float alpha = sideFade * floorSoft * beamTaper * 0.14;
    fragColor = vec4(srgbToLinear(vColor.rgb), alpha);
}
)GLSL";

// ============================================================================
// 9. Blazing Fireball Shader (Anime Comet Aura & Tail, Additive Pass)
// ============================================================================
inline constexpr const char* kFireBallVert = R"GLSL(
#ifdef USE_MULTIVIEW
#extension GL_OVR_multiview2 : require
layout(num_views = 2) in;
#define HPP_VIEW_ID uint(gl_ViewID_OVR)
#else
uniform int uViewIndex;
#define HPP_VIEW_ID uint(uViewIndex)
#endif

layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;

layout(std140, binding = 1) uniform ScenePresetUBO {
    mat4 uViewProj[2];
    vec4 uEyePos[2];
    vec4 uLightDir;
    vec4 uPresetParams;
    vec4 uShadowTint;
    vec4 uInkColor;
    vec4 uSelectiveFlags;
};

layout(std140, binding = 2) uniform ObjectUBO {
    mat4 uModel;
    vec4 uMaterialParams;
    vec4 uAccentColor;
    vec4 uBaseTint;
    mat4 uJointMats[14];
};

uniform mediump float uTime;
uniform mediump float uIntensity;
uniform mediump float uTailMode;

out vec3 vWorldPos;
out vec3 vWorldNormal;
out vec3 vLocalNormal;
flat out uint vViewID;

void main() {
    vec3 n = normalize(aNormal);
    mediump float t = uTime * 18.0;
    mediump float flicker = sin(n.x * 10.0 + t) * cos(n.y * 9.0 - t * 0.87)
                          + 0.5 * sin(n.z * 12.0 + t * 1.23);
    mediump float tailMask = (uTailMode > 0.5) ? smoothstep(0.92, -0.75, n.z) : 1.0;
    mediump float dispScale = length(aPos) * 0.14 * clamp(uIntensity, 0.25, 1.25) * tailMask;
    vec3 displacedPos = aPos + n * (flicker * dispScale);

    vec4 wp = uModel * vec4(displacedPos, 1.0);
    vWorldPos = wp.xyz;
    mat3 m = mat3(uModel);
    vec3 invScaleSq = vec3(
        1.0 / max(dot(m[0], m[0]), 1e-6),
        1.0 / max(dot(m[1], m[1]), 1e-6),
        1.0 / max(dot(m[2], m[2]), 1e-6)
    );
    vWorldNormal = normalize(m * (n * invScaleSq));
    vLocalNormal = n;
    vViewID = HPP_VIEW_ID;

    gl_Position = uViewProj[HPP_VIEW_ID] * wp;
}
)GLSL";

inline constexpr const char* kFireBallFrag = R"GLSL(
precision mediump float;

in vec3 vWorldPos;
in vec3 vWorldNormal;
in vec3 vLocalNormal;
flat in uint vViewID;

layout(std140, binding = 1) uniform ScenePresetUBO {
    mat4 uViewProj[2];
    vec4 uEyePos[2];
    vec4 uLightDir;
    vec4 uPresetParams;
    vec4 uShadowTint;
    vec4 uInkColor;
    vec4 uSelectiveFlags;
};

uniform mediump float uTime;
uniform mediump float uIntensity;
uniform mediump float uTailMode;
uniform mediump vec4 uCoreColor;
uniform mediump vec4 uFlameColor;

out vec4 fragColor;

vec3 srgbToLinear(vec3 c) {
    return pow(max(c, vec3(0.0)), vec3(2.2));
}

void main() {
    vec3 N = normalize(vWorldNormal);
    vec3 V = normalize(uEyePos[vViewID].xyz - vWorldPos);
    float ndotv = clamp(abs(dot(N, V)), 0.0, 1.0);

    vec3 p = normalize(vLocalNormal);
    float scroll = uTime * 14.0;
    float flowAxis = (uTailMode > 0.5) ? p.z : -p.y;
    float w1 = sin(p.x * 8.0 + scroll + p.z * 4.5);
    float w2 = cos(p.y * 8.5 - scroll * 0.9 + p.x * 3.5);
    float w3 = sin((p.x - p.y) * 6.5 + flowAxis * 9.5 + scroll * 1.25);
    float flameNoise = clamp(0.52 + 0.26 * (w1 * w2) + 0.22 * w3, 0.0, 1.0);

    float intensity = clamp(uIntensity, 0.0, 1.0);
    float heat;
    float alpha;
    if (uTailMode > 0.5) {
        float headToTail = clamp(p.z * 0.5 + 0.5, 0.0, 1.0);
        float edgeSoft = pow(ndotv, 1.15);
        float tailLick = smoothstep(0.02, 0.48, headToTail + (flameNoise - 0.5) * 0.30);
        heat = clamp(headToTail * 0.62 + ndotv * 0.32 + (flameNoise - 0.5) * 0.42, 0.0, 1.0);
        alpha = edgeSoft * tailLick * (0.60 + 0.40 * flameNoise) * intensity * uFlameColor.a;
    } else {
        float edgeSoft = pow(ndotv, 1.30);
        heat = clamp(ndotv * 0.72 + flameNoise * 0.48 - 0.12, 0.0, 1.0);
        alpha = edgeSoft * (0.52 + 0.48 * flameNoise) * intensity * uFlameColor.a;
    }

    vec3 redEdge = vec3(0.902, 0.118, 0.0); // #E61E00
    vec3 fireCol = mix(redEdge, uFlameColor.rgb, smoothstep(0.10, 0.52, heat));
    fireCol = mix(fireCol, uCoreColor.rgb, smoothstep(0.55, 0.90, heat));
    float hdrGlow = 1.0 + 0.45 * smoothstep(0.55, 0.95, heat) * intensity;

    fragColor = vec4(srgbToLinear(fireCol) * hdrGlow, clamp(alpha, 0.0, 1.0));
}
)GLSL";

} // namespace Shaders
} // namespace hpp
