#include "Renderer.h"
#include "MeshBuilder.h"
#include "Shaders.h"

#include <EGL/egl.h>
#include <GLES3/gl32.h>
#include <GLES2/gl2ext.h>
#include <android/log.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <string>
#include <vector>

namespace hpp {

namespace {

constexpr const char* kLogTag = "HeroPingPongRenderer";

#define HPP_LOGI(...) __android_log_print(ANDROID_LOG_INFO, kLogTag, __VA_ARGS__)
#define HPP_LOGE(...) __android_log_print(ANDROID_LOG_ERROR, kLogTag, __VA_ARGS__)

// Typedefs proprios para evitar conflito com headers NDK
using PfnFramebufferTextureMultiviewOvr = void (GL_APIENTRYP)(
    GLenum target, GLenum attachment, GLuint texture, GLint level,
    GLint baseViewIndex, GLsizei numViews);

using PfnFramebufferTextureMultisampleMultiviewOvr = void (GL_APIENTRYP)(
    GLenum target, GLenum attachment, GLuint texture, GLint level,
    GLsizei samples, GLint baseViewIndex, GLsizei numViews);

using PfnFramebufferTexture2DMultisampleExt = void (GL_APIENTRYP)(
    GLenum target, GLenum attachment, GLenum textarget, GLuint texture,
    GLint level, GLsizei samples);

// ============================================================================
// Estruturas std140 para UBOs (Adreno 650: apenas Mat4 e Vec4)
// ============================================================================
struct alignas(16) ScenePresetUboData {
    Mat4 uViewProj[2]{};
    Vec4 uEyePos[2]{};
    Vec4 uLightDir{0.35f, 0.88f, 0.32f, 0.0f};
    Vec4 uPresetParams{};    // x: presetId, y: timeSec, z: hatchStrength, w: outlineScale
    Vec4 uShadowTint{};      // rgb: shadow tint, a: stepMixSharpness
    Vec4 uInkColor{};        // rgb: ink color, a: fresnelInkThreshold
    Vec4 uSelectiveFlags{};  // x: mangaBWMode, y: speedlineAlpha, z: tableHeight, w: reserved
};
static_assert(sizeof(ScenePresetUboData) == 240, "ScenePresetUboData std140 size mismatch");

struct alignas(16) ObjectUboData {
    Mat4 uModel = Mat4::Identity();
    Vec4 uMaterialParams{}; // x: matType, y: rimStrength, z: inkEdgePower, w: emissiveBoost
    Vec4 uAccentColor{};    // rgb: accent, a: auraPulse/alpha
    Vec4 uBaseTint{1.0f, 1.0f, 1.0f, 1.0f}; // rgb: multiplicador de cor base
    std::array<Mat4, 14> uJointMats{};
};
static_assert(sizeof(ObjectUboData) == 1008, "ObjectUboData std140 size mismatch");

struct RibbonVertex {
    Vec3 pos{};
    Vec3 tangent{};
    Vec4 data{}; // x: uProgress, y: side (-1/+1), z: halfWidthMeters, w: speedNorm
};

struct ShockwaveInstance {
    Mat4 model = Mat4::Identity();
    Vec4 color{1.0f, 1.0f, 1.0f, 1.0f};
    float progress = 0.0f;
};

struct UiQuadInstance {
    Mat4 model = Mat4::Identity();
    Vec4 color{1.0f, 1.0f, 1.0f, 1.0f};
    Vec4 uvRect{0.0f, 0.0f, 1.0f, 1.0f};
    float textured = 0.0f;
};

struct UiLineInstance {
    Vec4 startRad{}; // xyz = start, w = radius
    Vec4 endPad{};   // xyz = end
    Vec4 color{};
};

struct GpuMesh {
    GLuint vao = 0;
    GLuint vbo = 0;
    GLuint ibo = 0;
    GLsizei indexCount = 0;
};

struct CachedFbo {
    GLuint texId = 0;
    GLuint fbo = 0;
    uint8_t eye = 0;
    bool msaaActive = false;
};

struct ShaderProgram {
    GLuint id = 0;
    GLint uViewIndex = -1;
};

struct ShaderSet {
    bool compiled = false;
    bool multiview = false;

    ShaderProgram toon;
    ShaderProgram outline;
    GLint uOutlineWidthMeters = -1;

    ShaderProgram net;
    GLint uNetColor = -1;
    GLint uNetSize = -1;
    GLint uNetHoles = -1;

    ShaderProgram ribbon;
    GLint uTrailColors = -1;
    GLint uTrailState = -1;

    ShaderProgram shockwave;
    ShaderProgram contactShadow;

    ShaderProgram speedlines;
    GLint uSpeedlineParams = -1;

    ShaderProgram uiQuad;
    GLint uFontAtlas = -1;

    ShaderProgram uiLine;
    ShaderProgram sunbeam;

    ShaderProgram fireBall;
    GLint uFireTime = -1;
    GLint uFireIntensity = -1;
    GLint uFireTailMode = -1;
    GLint uFireCoreColor = -1;
    GLint uFireFlameColor = -1;
};

struct PresetVisualTokens {
    Vec4 clearColor;
    Vec4 shadowTint;
    Vec4 inkColor;
    Vec4 floorColor;
    Vec4 wallColor;
    Vec4 tableColor;
    Vec4 tableLineColor;
    Vec4 netColor;
    Vec4 ballColor;
    Vec3 lightDir;
    float hatchStrength;
    float outlineScale;
    float mangaBWMode;
};

PresetVisualTokens GetPresetTokens(VisualPreset preset) {
    switch (preset) {
    case VisualPreset::MangaBW:
        return {
            {0.10f, 0.10f, 0.11f, 1.0f},
            {0.035f, 0.039f, 0.051f, 1.0f},
            {0.020f, 0.020f, 0.027f, 0.28f},
            {0.831f, 0.816f, 0.780f, 1.0f},
            {0.925f, 0.914f, 0.882f, 1.0f},
            {0.102f, 0.110f, 0.133f, 1.0f},
            {0.957f, 0.945f, 0.918f, 1.0f},
            {0.82f, 0.82f, 0.84f, 0.95f},
            {1.0f, 0.420f, 0.102f, 1.0f}, // Bola laranja selective color!
            Normalized({0.35f, 0.88f, 0.35f}),
            0.90f, 1.35f, 1.0f
        };
    case VisualPreset::TournamentClean:
        return {
            {0.043f, 0.067f, 0.118f, 1.0f},
            {0.043f, 0.071f, 0.125f, 1.0f},
            {0.059f, 0.090f, 0.165f, 0.0f}, // Sem Fresnel ink no cenario
            {0.118f, 0.161f, 0.231f, 1.0f},
            {0.071f, 0.102f, 0.161f, 1.0f},
            {0.075f, 0.306f, 0.557f, 1.0f},
            {1.0f, 1.0f, 1.0f, 1.0f},
            {0.78f, 0.82f, 0.88f, 0.96f},
            {1.0f, 1.0f, 1.0f, 1.0f},
            Normalized({0.35f, 0.88f, 0.35f}),
            0.0f, 0.55f, 0.0f
        };
    case VisualPreset::SuperhotCrystal:
        return {
            {0.957f, 0.965f, 0.980f, 1.0f}, // #F4F6FA Galeria branca minimalista SUPERHOT
            {0.760f, 0.790f, 0.840f, 1.0f}, // Sombra limpa cinza-gelo arquitetonica
            {0.080f, 0.080f, 0.100f, 0.16f}, // Contorno grafite/preto discreto
            {0.940f, 0.960f, 0.980f, 1.0f}, // Piso branco/cinza-gelo
            {0.980f, 0.985f, 0.995f, 1.0f}, // Paredes branco galeria
            {0.960f, 0.970f, 0.990f, 1.0f}, // Mesa branco-cristal
            {0.080f, 0.080f, 0.100f, 1.0f}, // Bordas pretas (centro vermelho no shader)
            {0.110f, 0.110f, 0.130f, 0.94f}, // Rede preta nitida
            {0.910f, 0.078f, 0.118f, 1.0f}, // #E8141E Bola vermelho-rubi contrastante
            Normalized({0.38f, 0.88f, 0.32f}),
            0.0f, 0.55f, 0.0f
        };
    case VisualPreset::YuasaInk:
    default:
        return {
            {0.949f, 0.875f, 0.729f, 1.0f}, // #F2DFBA creme-dourado quente
            {0.560f, 0.430f, 0.580f, 1.0f}, // Sombra anime quente-violeta/ambar luminosa
            {0.075f, 0.045f, 0.065f, 0.20f}, // Tinta anime quente profunda
            {0.847f, 0.604f, 0.322f, 1.0f}, // #D89A52 carvalho-mel vibrante
            {0.965f, 0.918f, 0.824f, 1.0f}, // Paredes creme ensolaradas
            {0.114f, 0.455f, 0.322f, 1.0f}, // #1D7452 mesa verde-esmeralda saturada
            {0.988f, 0.992f, 1.000f, 1.0f}, // Linhas ITTF branco nitido
            {0.10f, 0.22f, 0.19f, 0.96f},
            {1.0f, 0.99f, 0.95f, 1.0f},
            Normalized({-0.72f, 0.58f, 0.32f}), // Luz solar diagonal das janelas da esquerda
            0.30f, 1.0f, 0.0f
        };
    }
}

size_t AlignUp(size_t value, size_t alignment) {
    if (alignment <= 1) return value;
    return ((value + alignment - 1) / alignment) * alignment;
}

Quat QuatFromNormalY(const Vec3& normal) {
    const Vec3 up{0.0f, 1.0f, 0.0f};
    const Vec3 n = Normalized(normal, up);
    const float d = Dot(up, n);
    if (d > 0.9995f) return Quat::Identity();
    if (d < -0.9995f) return Quat::FromAxisAngle({1.0f, 0.0f, 0.0f}, kPi);
    const Vec3 axis = Normalized(Cross(up, n));
    return Quat::FromAxisAngle(axis, std::acos(Clamp(d, -1.0f, 1.0f)));
}

Quat QuatAimDir(const Vec3& fromAxisLocal, const Vec3& targetDir) {
    const Vec3 f = Normalized(fromAxisLocal);
    const Vec3 t = Normalized(targetDir, f);
    const float d = Dot(f, t);
    if (d > 0.9995f) return Quat::Identity();
    if (d < -0.9995f) {
        Vec3 ortho = Cross(f, {1.0f, 0.0f, 0.0f});
        if (LengthSq(ortho) < 1e-4f) ortho = Cross(f, {0.0f, 0.0f, 1.0f});
        return Quat::FromAxisAngle(Normalized(ortho), kPi);
    }
    return Quat::FromAxisAngle(Normalized(Cross(f, t)), std::acos(Clamp(d, -1.0f, 1.0f)));
}

Quat QuatFromBasis(const Vec3& xAxis, const Vec3& yAxis, const Vec3& zAxis) {
    const float m00 = xAxis.x, m10 = xAxis.y, m20 = xAxis.z;
    const float m01 = yAxis.x, m11 = yAxis.y, m21 = yAxis.z;
    const float m02 = zAxis.x, m12 = zAxis.y, m22 = zAxis.z;
    const float trace = m00 + m11 + m22;
    Quat q{};
    if (trace > 0.0f) {
        const float s = 2.0f * std::sqrt(std::max(1e-6f, trace + 1.0f));
        q.w = 0.25f * s;
        q.x = (m21 - m12) / s;
        q.y = (m02 - m20) / s;
        q.z = (m10 - m01) / s;
    } else if (m00 > m11 && m00 > m22) {
        const float s = 2.0f * std::sqrt(std::max(1e-6f, 1.0f + m00 - m11 - m22));
        q.w = (m21 - m12) / s;
        q.x = 0.25f * s;
        q.y = (m01 + m10) / s;
        q.z = (m02 + m20) / s;
    } else if (m11 > m22) {
        const float s = 2.0f * std::sqrt(std::max(1e-6f, 1.0f + m11 - m00 - m22));
        q.w = (m02 - m20) / s;
        q.x = (m01 + m10) / s;
        q.y = 0.25f * s;
        q.z = (m12 + m21) / s;
    } else {
        const float s = 2.0f * std::sqrt(std::max(1e-6f, 1.0f + m22 - m00 - m11));
        q.w = (m10 - m01) / s;
        q.x = (m02 + m20) / s;
        q.y = (m12 + m21) / s;
        q.z = 0.25f * s;
    }
    return q.Normalized();
}

Mat4 ComputeAnimeBallModel(const BallState& ball, float timeSec, float* outSpinFactor = nullptr) {
    const float spinMag = Length(ball.spinRadPerSec);
    const float speed = Length(ball.vel);
    if (ball.heldForServe || (spinMag < 70.0f && speed < 10.0f)) {
        if (outSpinFactor) *outSpinFactor = 0.0f;
        return Mat4::TRS(ball.pos, ball.visualRot, {1.0f, 1.0f, 1.0f});
    }

    // Curva suave (smoothstep) a partir de ~70 rad/s: slices/chops fortes chegam perto do maximo
    const float spinLin = Clamp((spinMag - 70.0f) / 300.0f, 0.0f, 1.0f);
    const float spinFactor = spinLin * spinLin * (3.0f - 2.0f * spinLin);
    const float speedFactor = Clamp((speed - 9.0f) / 22.0f, 0.0f, 1.0f);
    if (outSpinFactor) *outSpinFactor = spinFactor;

    const Vec3 velDir = (speed > 0.25f) ? (ball.vel / speed) : Vec3{0.0f, 0.0f, 1.0f};
    Vec3 xAxis{1.0f, 0.0f, 0.0f};
    Vec3 yAxis{0.0f, 1.0f, 0.0f};
    Vec3 zAxis{0.0f, 0.0f, 1.0f};

    if (spinFactor > 0.05f) {
        yAxis = Normalized(ball.spinRadPerSec);
        Vec3 xCand = velDir - yAxis * Dot(velDir, yAxis);
        if (LengthSq(xCand) < 1e-4f) {
            const Vec3 ref = (std::abs(yAxis.y) < 0.9f) ? Vec3{0.0f, 1.0f, 0.0f} : Vec3{1.0f, 0.0f, 0.0f};
            xCand = Cross(ref, yAxis);
        }
        xAxis = Normalized(xCand);
        zAxis = Normalized(Cross(xAxis, yAxis));
    } else {
        xAxis = velDir;
        const Vec3 ref = (std::abs(xAxis.y) < 0.9f) ? Vec3{0.0f, 1.0f, 0.0f} : Vec3{1.0f, 0.0f, 0.0f};
        zAxis = Normalized(Cross(xAxis, ref));
        yAxis = Normalized(Cross(zAxis, xAxis));
    }

    // Achatamento estilo anime ao longo do eixo do spin ("disco" girando no vento) + equador alargado
    const float sAxis = Clamp(1.0f - 0.45f * spinFactor, 0.52f, 1.30f);
    const float wobble = std::sin(timeSec * (48.0f + 38.0f * spinFactor)) * 0.07f * spinFactor;
    const float sEq1 = Clamp(1.0f + 0.30f * spinFactor + 0.10f * speedFactor + wobble, 0.76f, 1.45f);
    const float sEq2 = Clamp(1.0f + 0.26f * spinFactor - 0.04f * speedFactor - wobble * 0.65f, 0.76f, 1.45f);

    const Quat deformRot = QuatFromBasis(xAxis, yAxis, zAxis);
    const Quat localSpin = deformRot.Conjugate() * ball.visualRot.Normalized();
    return Mat4::TRS(ball.pos, deformRot, {sEq1, sAxis, sEq2}) *
           Mat4::TRS({}, localSpin, {1.0f, 1.0f, 1.0f});
}

GLuint CompileShader(GLenum type, const char* prefix, const char* source, const char* debugName) {
    const GLuint shader = glCreateShader(type);
    if (!shader) return 0;

    const char* sources[2] = {prefix, source};
    glShaderSource(shader, 2, sources, nullptr);
    glCompileShader(shader);

    GLint ok = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (ok != GL_TRUE) {
        char logBuf[1024]{};
        glGetShaderInfoLog(shader, sizeof(logBuf), nullptr, logBuf);
        HPP_LOGE("Shader compile error (%s): %s", debugName, logBuf);
        glDeleteShader(shader);
        return 0;
    }
    return shader;
}

ShaderProgram LinkProgram(const char* vertSrc, const char* fragSrc, bool useMultiview, const char* name) {
    const char* vertPrefix = useMultiview
        ? "#version 320 es\n#define USE_MULTIVIEW 1\n"
        : "#version 320 es\n";
    const char* fragPrefix = "#version 320 es\n";

    const GLuint vs = CompileShader(GL_VERTEX_SHADER, vertPrefix, vertSrc, name);
    const GLuint fs = CompileShader(GL_FRAGMENT_SHADER, fragPrefix, fragSrc, name);
    if (!vs || !fs) {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        return {};
    }

    const GLuint prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glLinkProgram(prog);
    glDeleteShader(vs);
    glDeleteShader(fs);

    GLint ok = GL_FALSE;
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (ok != GL_TRUE) {
        char logBuf[1024]{};
        glGetProgramInfoLog(prog, sizeof(logBuf), nullptr, logBuf);
        HPP_LOGE("Program link error (%s): %s", name, logBuf);
        glDeleteProgram(prog);
        return {};
    }

    const GLuint sceneIdx = glGetUniformBlockIndex(prog, "ScenePresetUBO");
    if (sceneIdx != GL_INVALID_INDEX) glUniformBlockBinding(prog, sceneIdx, 1);
    const GLuint objIdx = glGetUniformBlockIndex(prog, "ObjectUBO");
    if (objIdx != GL_INVALID_INDEX) glUniformBlockBinding(prog, objIdx, 2);

    ShaderProgram sp{};
    sp.id = prog;
    if (!useMultiview) {
        sp.uViewIndex = glGetUniformLocation(prog, "uViewIndex");
    }
    return sp;
}

void DestroyProgram(ShaderProgram& sp) {
    if (sp.id) {
        glDeleteProgram(sp.id);
        sp.id = 0;
    }
    sp.uViewIndex = -1;
}

void DestroyShaderSet(ShaderSet& set) {
    DestroyProgram(set.toon);
    DestroyProgram(set.outline);
    DestroyProgram(set.net);
    DestroyProgram(set.ribbon);
    DestroyProgram(set.shockwave);
    DestroyProgram(set.contactShadow);
    DestroyProgram(set.speedlines);
    DestroyProgram(set.uiQuad);
    DestroyProgram(set.uiLine);
    DestroyProgram(set.sunbeam);
    DestroyProgram(set.fireBall);
    set.uFireTime = -1;
    set.uFireIntensity = -1;
    set.uFireTailMode = -1;
    set.uFireCoreColor = -1;
    set.uFireFlameColor = -1;
    set.compiled = false;
}

bool CompileShaderSet(ShaderSet& set, bool useMultiview) {
    DestroyShaderSet(set);
    set.multiview = useMultiview;

    set.toon = LinkProgram(Shaders::kYuasaToonVert, Shaders::kYuasaToonFrag, useMultiview, "YuasaToon");
    set.outline = LinkProgram(Shaders::kInkOutlineVert, Shaders::kInkOutlineFrag, useMultiview, "InkOutline");
    set.net = LinkProgram(Shaders::kNetGridVert, Shaders::kNetGridFrag, useMultiview, "NetGrid");
    set.ribbon = LinkProgram(Shaders::kBallRibbonVert, Shaders::kBallRibbonFrag, useMultiview, "BallRibbon");
    set.shockwave = LinkProgram(Shaders::kShockwaveVert, Shaders::kShockwaveFrag, useMultiview, "Shockwave");
    set.contactShadow = LinkProgram(Shaders::kContactShadowVert, Shaders::kContactShadowFrag, useMultiview, "ContactShadow");
    set.speedlines = LinkProgram(Shaders::kSpeedlinesVert, Shaders::kSpeedlinesFrag, useMultiview, "Speedlines");
    set.uiQuad = LinkProgram(Shaders::kUiQuadVert, Shaders::kUiQuadFrag, useMultiview, "UiQuad");
    set.uiLine = LinkProgram(Shaders::kUiLineVert, Shaders::kUiLineFrag, useMultiview, "UiLine");
    set.sunbeam = LinkProgram(Shaders::kSunbeamVert, Shaders::kSunbeamFrag, useMultiview, "Sunbeam");
    set.fireBall = LinkProgram(Shaders::kFireBallVert, Shaders::kFireBallFrag, useMultiview, "FireBall");

    if (!set.toon.id || !set.outline.id || !set.net.id || !set.ribbon.id ||
        !set.shockwave.id || !set.contactShadow.id || !set.speedlines.id ||
        !set.uiQuad.id || !set.uiLine.id || !set.sunbeam.id || !set.fireBall.id) {
        DestroyShaderSet(set);
        return false;
    }

    set.uOutlineWidthMeters = glGetUniformLocation(set.outline.id, "uOutlineWidthMeters");
    set.uNetColor = glGetUniformLocation(set.net.id, "uNetColor");
    set.uNetSize = glGetUniformLocation(set.net.id, "uNetSize");
    set.uNetHoles = glGetUniformLocation(set.net.id, "uNetHoles");
    set.uTrailColors = glGetUniformLocation(set.ribbon.id, "uTrailColors");
    set.uTrailState = glGetUniformLocation(set.ribbon.id, "uTrailState");
    set.uSpeedlineParams = glGetUniformLocation(set.speedlines.id, "uSpeedlineParams");
    set.uFontAtlas = glGetUniformLocation(set.uiQuad.id, "uFontAtlas");
    set.uFireTime = glGetUniformLocation(set.fireBall.id, "uTime");
    set.uFireIntensity = glGetUniformLocation(set.fireBall.id, "uIntensity");
    set.uFireTailMode = glGetUniformLocation(set.fireBall.id, "uTailMode");
    set.uFireCoreColor = glGetUniformLocation(set.fireBall.id, "uCoreColor");
    set.uFireFlameColor = glGetUniformLocation(set.fireBall.id, "uFlameColor");

    set.compiled = true;
    return true;
}

GpuMesh UploadMesh(const MeshData& data) {
    GpuMesh mesh{};
    if (data.vertices.empty() || data.indices.empty()) return mesh;
    if (data.vertices.size() > 65536u) {
        // Indices sao GL_UNSIGNED_SHORT: malhas maiores teriam indices truncados (geometria corrompida)
        HPP_LOGE("UploadMesh: %zu vertices excede o limite de indices 16-bit; malha ignorada",
                 data.vertices.size());
        return mesh;
    }

    glGenVertexArrays(1, &mesh.vao);
    glGenBuffers(1, &mesh.vbo);
    glGenBuffers(1, &mesh.ibo);

    glBindVertexArray(mesh.vao);
    glBindBuffer(GL_ARRAY_BUFFER, mesh.vbo);
    glBufferData(GL_ARRAY_BUFFER,
                 static_cast<GLsizeiptr>(data.vertices.size() * sizeof(Vertex)),
                 data.vertices.data(), GL_STATIC_DRAW);

    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, mesh.ibo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER,
                 static_cast<GLsizeiptr>(data.indices.size() * sizeof(uint16_t)),
                 data.indices.data(), GL_STATIC_DRAW);

    const GLsizei stride = static_cast<GLsizei>(sizeof(Vertex));
    // loc 0: pos
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(Vertex, pos)));
    // loc 1: normal
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(Vertex, normal)));
    // loc 2: uv
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(Vertex, uv)));
    // loc 3: color
    glEnableVertexAttribArray(3);
    glVertexAttribPointer(3, 4, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(Vertex, color)));
    // loc 4: smoothNormal
    glEnableVertexAttribArray(4);
    glVertexAttribPointer(4, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(Vertex, smoothNormal)));
    // loc 5: jointIdx
    glEnableVertexAttribArray(5);
    glVertexAttribPointer(5, 1, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(Vertex, jointIdx)));

    glBindVertexArray(0);
    mesh.indexCount = static_cast<GLsizei>(data.indices.size());
    return mesh;
}

void DestroyMesh(GpuMesh& mesh) {
    if (mesh.ibo) { glDeleteBuffers(1, &mesh.ibo); mesh.ibo = 0; }
    if (mesh.vbo) { glDeleteBuffers(1, &mesh.vbo); mesh.vbo = 0; }
    if (mesh.vao) { glDeleteVertexArrays(1, &mesh.vao); mesh.vao = 0; }
    mesh.indexCount = 0;
}

struct OpponentMeshes {
    GpuMesh body; // Manequim SUPERHOT sem rosto (olhos/placa/aura nao sao mais desenhados)
};

void DestroyOpponentMeshes(OpponentMeshes& om) {
    DestroyMesh(om.body);
}

} // namespace

// ============================================================================
// Renderer::Impl
// ============================================================================
struct Renderer::Impl {
    XrCapabilities caps{};
    bool initialized = false;
    std::chrono::steady_clock::time_point startTime = std::chrono::steady_clock::now();

    // Extensoes GL carregadas via eglGetProcAddress
    PfnFramebufferTextureMultiviewOvr pfnFbTexMultiview = nullptr;
    PfnFramebufferTextureMultisampleMultiviewOvr pfnFbTexMsaaMultiview = nullptr;
    PfnFramebufferTexture2DMultisampleExt pfnFbTex2DMsaaExt = nullptr;

    // FBOs e depth cache
    uint32_t cachedGeneration = UINT32_MAX;
    bool cachedMultiview = false;
    uint8_t cachedMsaa = 0;
    uint32_t cachedW = 0;
    uint32_t cachedH = 0;
    GLuint depthTex = 0;
    std::vector<CachedFbo> cachedFbos;

    // Shaders (Multiview + 2-pass fallback)
    ShaderSet mvShaders;
    ShaderSet spShaders;
    bool mvCompileAttempted = false;

    // UBOs
    GLuint sceneUbo = 0;
    GLuint objUbo = 0;
    size_t objUboStride = 1024;
    static constexpr uint32_t kMaxObjSlots = 256;
    uint32_t nextObjSlot = 0;

    // Malhas estaticas
    GpuMesh dojoFloorMesh;
    GpuMesh dojoWallsMesh;
    GpuMesh sunbeamMesh;
    GpuMesh boxMesh;
    GpuMesh cylMesh;
    GpuMesh tableTopMesh;
    GpuMesh netMesh;
    GpuMesh ballMesh;
    GpuMesh paddleBladeMesh;
    GpuMesh paddleHandleMesh;
    GpuMesh bottleMesh;
    GpuMesh vaseMesh;
    GpuMesh glassPaneMesh;
    GpuMesh bullseyeMesh;
    GpuMesh canMesh;
    GpuMesh balloonMesh;
    GpuMesh wineGlassMesh;
    GpuMesh lightBulbMesh;
    GpuMesh watermelonMesh;
    GpuMesh shardMesh;
    std::array<OpponentMeshes, 4> opponents{};

    // Buffers dinamicos pre-alocados (zero alocacao por frame)
    GLuint ribbonVao = 0;
    GLuint ribbonVbo = 0;
    std::array<RibbonVertex, kMaxTrailPoints * 2> ribbonVerts{};

    GLuint shockwaveVao = 0;
    GLuint shockwaveQuadVbo = 0;
    GLuint shockwaveInstVbo = 0;
    std::array<ShockwaveInstance, kMaxImpactSparks + 9> shockwaveInstances{}; // + saque + 2 REWIND + 6 tornado de spin

    GLuint speedlinesVao = 0;
    GLuint speedlinesVbo = 0;

    GLuint uiQuadVao = 0;
    GLuint uiQuadMeshVbo = 0;
    GLuint uiQuadInstVbo = 0;
    std::array<UiQuadInstance, kMaxUiQuads> uiQuadInstances{};

    GLuint uiLineVao = 0;
    GLuint uiLineMeshVbo = 0;
    GLuint uiLineInstVbo = 0;
    // UI lines [0, kMaxUiLines) + segmentos de trajetoria (ate kMaxUiLines) no mesmo buffer
    std::array<UiLineInstance, kMaxUiLines * 2> uiLineInstances{};

    // Atlas de fonte da UI 3D
    GLuint fontTex = 0;
    GLuint fallbackWhiteTex = 0;
    uint32_t cachedFontVersion = 0;

    // Cache de bindings GL (Adreno 650: evita glUseProgram / glBindVertexArray redundantes)
    GLuint boundProgram = 0;
    GLuint boundVao = 0;

    void ResetGlStateCache() {
        boundProgram = 0;
        boundVao = 0;
    }

    void UseProgramCached(GLuint prog) {
        if (boundProgram != prog) {
            glUseProgram(prog);
            boundProgram = prog;
        }
    }

    void BindVaoCached(GLuint vao) {
        if (boundVao != vao) {
            glBindVertexArray(vao);
            boundVao = vao;
        }
    }

    void DestroyFramebuffers() {
        for (auto& entry : cachedFbos) {
            if (entry.fbo) glDeleteFramebuffers(1, &entry.fbo);
        }
        cachedFbos.clear();
        if (depthTex) {
            glDeleteTextures(1, &depthTex);
            depthTex = 0;
        }
        cachedGeneration = UINT32_MAX;
    }

    bool EnsureTargetSetup(const FrameRenderTarget& target) {
        if (cachedGeneration == target.swapchainGeneration &&
            cachedMultiview == target.isMultiview &&
            cachedMsaa == target.msaaSamples &&
            cachedW == target.width &&
            cachedH == target.height &&
            depthTex != 0) {
            return true;
        }

        DestroyFramebuffers();

        cachedGeneration = target.swapchainGeneration;
        cachedMultiview = target.isMultiview;
        cachedMsaa = target.msaaSamples;
        cachedW = std::max<uint32_t>(1, target.width);
        cachedH = std::max<uint32_t>(1, target.height);

        glGenTextures(1, &depthTex);
        if (target.isMultiview) {
            glBindTexture(GL_TEXTURE_2D_ARRAY, depthTex);
            glTexStorage3D(GL_TEXTURE_2D_ARRAY, 1, GL_DEPTH_COMPONENT24,
                           static_cast<GLsizei>(cachedW),
                           static_cast<GLsizei>(cachedH), 2);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
        } else {
            glBindTexture(GL_TEXTURE_2D, depthTex);
            glTexStorage2D(GL_TEXTURE_2D, 1, GL_DEPTH_COMPONENT24,
                           static_cast<GLsizei>(cachedW),
                           static_cast<GLsizei>(cachedH));
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glBindTexture(GL_TEXTURE_2D, 0);
        }
        return true;
    }

    GLuint GetOrCreateFbo(GLuint colorTex, uint8_t eye, bool isMultiview, uint8_t requestedSamples,
                          bool layered = false) {
        for (const auto& entry : cachedFbos) {
            if (entry.texId == colorTex && entry.eye == eye) {
                return entry.fbo;
            }
        }

        GLuint fbo = 0;
        glGenFramebuffers(1, &fbo);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);

        const int32_t maxSamples = std::max(1, caps.maxGlSamples);
        const GLsizei samples = static_cast<GLsizei>(
            std::min<int32_t>(std::max<int32_t>(1, requestedSamples), maxSamples));

        bool msaaUsed = false;
        GLenum status = GL_FRAMEBUFFER_UNDEFINED;

        if (isMultiview) {
            if (samples > 1 && caps.glMultiviewMsaaRtt && pfnFbTexMsaaMultiview) {
                pfnFbTexMsaaMultiview(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, colorTex, 0, samples, 0, 2);
                pfnFbTexMsaaMultiview(GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, depthTex, 0, samples, 0, 2);
                status = glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER);
                msaaUsed = (status == GL_FRAMEBUFFER_COMPLETE);
            }
            if (!msaaUsed && pfnFbTexMultiview) {
                pfnFbTexMultiview(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, colorTex, 0, 0, 2);
                pfnFbTexMultiview(GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, depthTex, 0, 0, 2);
                status = glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER);
            }
        } else if (layered) {
            // Fallback 2-pass sobre swapchain multiview (GL_TEXTURE_2D_ARRAY): anexar a camada do olho.
            // EXT_multisampled_render_to_texture nao suporta camadas -> sem MSAA neste caminho raro.
            glFramebufferTextureLayer(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, colorTex, 0, eye);
            glFramebufferTextureLayer(GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, depthTex, 0, eye);
            status = glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER);
        } else {
            if (samples > 1 && caps.glExtMsaaRtt && pfnFbTex2DMsaaExt) {
                pfnFbTex2DMsaaExt(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, colorTex, 0, samples);
                pfnFbTex2DMsaaExt(GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, depthTex, 0, samples);
                status = glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER);
                msaaUsed = (status == GL_FRAMEBUFFER_COMPLETE);
            }
            if (!msaaUsed) {
                glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, colorTex, 0);
                glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, depthTex, 0);
                status = glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER);
            }
        }

        if (status != GL_FRAMEBUFFER_COMPLETE) {
            HPP_LOGE("FBO incomplete (status=0x%x, multiview=%d, samples=%d)", status, isMultiview ? 1 : 0, samples);
        }

        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        cachedFbos.push_back({colorTex, fbo, eye, msaaUsed});
        return fbo;
    }

    uint32_t PushObjectUbo(const ObjectUboData& data, bool withJoints) {
        glBindBuffer(GL_UNIFORM_BUFFER, objUbo);
        if (nextObjSlot >= kMaxObjSlots) {
            glBufferData(GL_UNIFORM_BUFFER,
                         static_cast<GLsizeiptr>(kMaxObjSlots * objUboStride),
                         nullptr, GL_STREAM_DRAW);
            nextObjSlot = 0;
        }
        const uint32_t slot = nextObjSlot++;
        const GLintptr offset = static_cast<GLintptr>(slot * objUboStride);
        const GLsizeiptr bytes = withJoints
            ? static_cast<GLsizeiptr>(sizeof(ObjectUboData))
            : static_cast<GLsizeiptr>(offsetof(ObjectUboData, uJointMats));

        glBufferSubData(GL_UNIFORM_BUFFER, offset, bytes, &data);
        glBindBufferRange(GL_UNIFORM_BUFFER, 2, objUbo, offset, sizeof(ObjectUboData));
        return slot;
    }

    void DrawMeshToon(const ShaderSet& sh, const GpuMesh& mesh, const ObjectUboData& obj,
                      bool withJoints, int viewIndex) {
        if (!mesh.vao || mesh.indexCount == 0) return;
        PushObjectUbo(obj, withJoints);
        UseProgramCached(sh.toon.id);
        if (!sh.multiview && sh.toon.uViewIndex >= 0) {
            glUniform1i(sh.toon.uViewIndex, viewIndex);
        }
        BindVaoCached(mesh.vao);
        glDrawElements(GL_TRIANGLES, mesh.indexCount, GL_UNSIGNED_SHORT, nullptr);
    }

    void DrawMeshOutline(const ShaderSet& sh, const GpuMesh& mesh, const ObjectUboData& obj,
                         bool withJoints, float widthMeters, int viewIndex) {
        if (!mesh.vao || mesh.indexCount == 0) return;
        PushObjectUbo(obj, withJoints);
        UseProgramCached(sh.outline.id);
        if (!sh.multiview && sh.outline.uViewIndex >= 0) {
            glUniform1i(sh.outline.uViewIndex, viewIndex);
        }
        if (sh.uOutlineWidthMeters >= 0) {
            glUniform1f(sh.uOutlineWidthMeters, widthMeters);
        }
        BindVaoCached(mesh.vao);
        glDrawElements(GL_TRIANGLES, mesh.indexCount, GL_UNSIGNED_SHORT, nullptr);
    }

    void UpdateFontAtlasIfNeeded(const FontAtlasDesc& fontAtlas) {
        if (!fontAtlas.rgbaPixels || fontAtlas.width <= 0 || fontAtlas.height <= 0) {
            return;
        }
        if (fontTex != 0 && cachedFontVersion == fontAtlas.version) {
            return;
        }
        if (!fontTex) {
            glGenTextures(1, &fontTex);
        }
        glBindTexture(GL_TEXTURE_2D, fontTex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8,
                     fontAtlas.width, fontAtlas.height, 0,
                     GL_RGBA, GL_UNSIGNED_BYTE, fontAtlas.rgbaPixels);
        glBindTexture(GL_TEXTURE_2D, 0);
        cachedFontVersion = fontAtlas.version;
    }

    void BuildOpponentJointMats(const SceneRenderState& scene, float timeSec,
                                ObjectUboData& outObj, Mat4& outRootModel) {
        const TableTransform& xf = scene.tableTransform;
        const Vec3 aiPaddleTable = xf.StageToTable(scene.aiPaddleStage.pos);
        const Vec3 ballTable = xf.StageToTable(scene.ballStage.pos);

        float heightScale = 1.0f;
        float shoulderW = 0.21f;
        float bounceAmp = 0.015f;
        float bounceFreq = 3.5f;
        float leanForward = 0.14f;

        switch (scene.opponent) {
        case OpponentId::Smile:
            heightScale = 1.00f; shoulderW = 0.20f; bounceAmp = 0.004f; bounceFreq = 2.0f; leanForward = 0.07f;
            break;
        case OpponentId::Peco:
            heightScale = 0.97f; shoulderW = 0.21f; bounceAmp = 0.028f; bounceFreq = 6.2f; leanForward = 0.22f;
            break;
        case OpponentId::Dragon:
            heightScale = 1.06f; shoulderW = 0.24f; bounceAmp = 0.009f; bounceFreq = 3.0f; leanForward = 0.18f;
            break;
        case OpponentId::Kong:
            heightScale = 1.01f; shoulderW = 0.22f; bounceAmp = 0.014f; bounceFreq = 4.2f; leanForward = 0.20f;
            break;
        }

        const float rootX = Clamp(aiPaddleTable.x * 0.58f, -0.82f, 0.82f);
        const float rootZ = -(kTableHalfLength + 0.54f);
        const Vec3 rootTable{rootX, 0.0f, rootZ};
        const Vec3 rootStage = xf.TableToStage(rootTable);
        const Quat rootStageRot = xf.TableToStageRot(Quat::Identity());
        outRootModel = Mat4::TRS(rootStage, rootStageRot, {1.0f, 1.0f, 1.0f});

        // Posicao relativa da bola e da raquete no espaco local do personagem (Y-up, frente = +Z)
        const Vec3 paddleChar = aiPaddleTable - rootTable;
        const Vec3 ballChar = ballTable - rootTable;

        const float bounceY = std::abs(std::sin(timeSec * bounceFreq)) * bounceAmp;
        // Corpo acompanha o golpe: gira o tronco com a velocidade lateral da raquete, inclina
        // para frente no ataque e agacha para bolas baixas (nada de boneco paradao)
        const Vec3 paddleVelT = xf.StageToTableDir(scene.aiPaddleStage.linearVel);
        const float swingTwist = Clamp(paddleVelT.x * 0.06f, -0.35f, 0.35f);
        const float torsoYaw = Clamp(paddleChar.x * 0.55f + swingTwist, -0.70f, 0.70f);
        const float lunge = Clamp(paddleVelT.z * 0.025f, -0.06f, 0.18f);
        const float crouch = Clamp((1.05f * heightScale - paddleChar.y) * 0.35f, 0.0f, 0.12f);
        leanForward += lunge + crouch * 0.8f;
        const Quat chestRot = Quat::FromEulerYXZ(torsoYaw, leanForward, 0.0f);

        const float pelvisY = 0.90f * heightScale + bounceY - crouch;
        const float waistY = pelvisY + 0.07f * heightScale;
        const float chestY = pelvisY + 0.24f * heightScale;
        const Vec3 headPos{0.0f, pelvisY + 0.55f * heightScale, std::sin(leanForward) * 0.14f};

        const float headYaw = Clamp(std::atan2(ballChar.x, std::max(0.35f, ballChar.z)), -0.55f, 0.55f);
        const float headPitch = Clamp(-(ballChar.y - headPos.y) * 0.35f, -0.30f, 0.30f);
        const Quat headRot = Quat::FromEulerYXZ(headYaw, headPitch, 0.0f);

        outObj.uJointMats[0] = Mat4::TRS({0.0f, pelvisY, 0.0f}, Quat::Identity());
        outObj.uJointMats[1] = Mat4::TRS({0.0f, waistY, 0.0f}, Quat::FromEulerYXZ(torsoYaw * 0.5f, leanForward * 0.5f, 0.0f));
        outObj.uJointMats[2] = Mat4::TRS({0.0f, chestY, 0.0f}, chestRot);
        outObj.uJointMats[3] = Mat4::TRS(headPos, headRot);
        outObj.uJointMats[4] = outObj.uJointMats[3];

        // Braco esquerdo em guarda
        const Vec3 lShoulderPos = Vec3{0.0f, chestY, 0.0f} + chestRot.RotateVec({-shoulderW - 0.045f, 0.24f, 0.0f});
        const Quat lUpperRot = chestRot * Quat::FromEulerYXZ(0.25f, -0.45f, 0.25f);
        const Vec3 lElbowPos = lShoulderPos + lUpperRot.RotateVec({0.0f, -0.26f, 0.0f});
        const Quat lForeRot = chestRot * Quat::FromEulerYXZ(0.45f, -1.35f, 0.10f);
        outObj.uJointMats[5] = Mat4::TRS(lShoulderPos, lUpperRot);
        outObj.uJointMats[6] = Mat4::TRS(lElbowPos, lForeRot);

        // Braco direito (2-bone analytic aiming para aiPaddleStage!)
        const Vec3 rShoulderPos = Vec3{0.0f, chestY, 0.0f} + chestRot.RotateVec({shoulderW + 0.045f, 0.24f, 0.0f});
        // Mao segura o CABO da raquete (segue a inclinacao/diagonal da raquete, como a do jogador)
        const Quat paddleRotT = xf.StageToTableRot(scene.aiPaddleStage.rot);
        const Vec3 targetWrist = paddleChar + paddleRotT.RotateVec({0.0f, -0.120f, -0.012f});
        Vec3 toTarget = targetWrist - rShoulderPos;
        const float L1 = 0.27f;
        const float L2 = 0.26f;
        const float d = Clamp(Length(toTarget), 0.12f, L1 + L2 - 0.02f);
        const Vec3 dir = Normalized(toTarget, {0.0f, 0.0f, 1.0f});

        // Plano de flexao do cotovelo: inclinado para fora (+X) e baixo (-Y)
        const Vec3 bendHint = Normalized(Vec3{0.75f, -0.65f, -0.15f});
        Vec3 bendNormal = Cross(dir, bendHint);
        if (LengthSq(bendNormal) < 1e-4f) bendNormal = {0.0f, 1.0f, 0.0f};
        bendNormal = Normalized(bendNormal);
        const Vec3 orthoOut = Normalized(Cross(bendNormal, dir));

        const float cosA = Clamp((L1 * L1 + d * d - L2 * L2) / (2.0f * L1 * d), -1.0f, 1.0f);
        const float sinA = std::sqrt(std::max(0.0f, 1.0f - cosA * cosA));
        const Vec3 rElbowPos = rShoulderPos + dir * (L1 * cosA) + orthoOut * (L1 * sinA);

        const Quat rUpperRot = QuatAimDir({0.0f, -1.0f, 0.0f}, rElbowPos - rShoulderPos);
        const Quat rForeRot = QuatAimDir({0.0f, -1.0f, 0.0f}, targetWrist - rElbowPos);
        outObj.uJointMats[7] = Mat4::TRS(rShoulderPos, rUpperRot);
        outObj.uJointMats[8] = Mat4::TRS(rElbowPos, rForeRot);
        outObj.uJointMats[9] = Mat4::TRS(targetWrist, paddleRotT);

        // Pernas plantadas no chao
        const float stanceX = (scene.opponent == OpponentId::Dragon || scene.opponent == OpponentId::Kong) ? 0.17f : 0.13f;
        outObj.uJointMats[10] = Mat4::TRS({-stanceX, 0.86f * heightScale, 0.02f}, Quat::FromEulerYXZ(0.10f, 0.0f, -0.05f));
        outObj.uJointMats[11] = Mat4::TRS({ stanceX, 0.86f * heightScale, -0.04f}, Quat::FromEulerYXZ(-0.12f, 0.0f, 0.05f));
        outObj.uJointMats[12] = Mat4::Identity();
        outObj.uJointMats[13] = Mat4::Identity();
    }

    void RenderScenePass(const ShaderSet& sh, const FrameRenderTarget& target,
                         const SceneRenderState& scene, const UiRenderList& uiList,
                         const PresetVisualTokens& tokens, float timeSec, int viewIndex) {
        (void)target;
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_LESS);
        glDepthMask(GL_TRUE);
        glEnable(GL_CULL_FACE);
        glCullFace(GL_BACK);
        glDisable(GL_BLEND);

        auto srgbToLin = [](float c) { return std::pow(std::max(0.0f, c), 2.2f); };
        glClearColor(srgbToLin(tokens.clearColor.x),
                     srgbToLin(tokens.clearColor.y),
                     srgbToLin(tokens.clearColor.z),
                     tokens.clearColor.w);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

        const TableTransform& xf = scene.tableTransform;
        const Mat4 tableWorldBase = Mat4::TRS(xf.floorOriginStage, Quat::FromAxisAngle({0.0f, 1.0f, 0.0f}, xf.yawRad));
        const float th = scene.tableHeight;
        const float legHeight = std::max(0.20f, th - kTableThickness);

        // --------------------------------------------------------------------
        // 1. PASS OPACO FRONT-TO-BACK (Ativa Early-Z / LRZ na Adreno 650 TBDR)
        //    playerPaddle -> ball -> tableTop/legs/posts -> aiPaddle -> opponent -> dojoWalls -> dojoFloor
        // --------------------------------------------------------------------
        ObjectUboData obj{};

        const bool isYuasa = (scene.visualPreset == VisualPreset::YuasaInk);
        const bool isSuperhot = (scene.visualPreset == VisualPreset::SuperhotCrystal);
        const float heroRim = isYuasa ? 0.45f : (isSuperhot ? 0.30f : 0.0f);

        auto drawPaddleToon = [&](const Mat4& model) {
            obj.uModel = model;
            obj.uMaterialParams = {4.0f, heroRim, 0.0f, 0.0f}; // Lamina: mantem borracha vermelha em MangaBW/Superhot
            obj.uAccentColor = {0.0f, 0.0f, 0.0f, 0.0f};
            obj.uBaseTint = {1.0f, 1.0f, 1.0f, 1.0f};
            DrawMeshToon(sh, paddleBladeMesh, obj, false, viewIndex);

            obj.uMaterialParams = {0.0f, isYuasa ? 0.38f : 0.0f, 0.0f, 0.0f}; // Cabo madeira flared / preto fosco
            obj.uBaseTint = isSuperhot ? Vec4{0.07f, 0.07f, 0.09f, 1.0f} : Vec4{1.0f, 1.0f, 1.0f, 1.0f};
            DrawMeshToon(sh, paddleHandleMesh, obj, false, viewIndex);
            obj.uBaseTint = {1.0f, 1.0f, 1.0f, 1.0f};
        };

        // 1a. Raquete(s) do Jogador
        const Mat4 playerPaddleModel = Mat4::TRS(scene.playerPaddleStage.pos, scene.playerPaddleStage.rot);
        drawPaddleToon(playerPaddleModel);

        Mat4 offhandPaddleModel = Mat4::Identity();
        if (scene.playerOffhandPaddleActive) {
            offhandPaddleModel = Mat4::TRS(scene.playerOffhandPaddleStage.pos, scene.playerOffhandPaddleStage.rot);
            drawPaddleToon(offhandPaddleModel);
        }

        // 1b. Bola 40+ ABS (matType = 4: Selective Color no MangaBW + brilho flamejante no YuasaInk)
        float ballSpinFactor = 0.0f;
        const Mat4 ballModel = ComputeAnimeBallModel(scene.ballStage, timeSec, &ballSpinFactor);
        if (scene.ballStage.active || scene.ballStage.heldForServe) {
            Vec4 ballBaseTint = tokens.ballColor;
            Vec4 ballGlowCol = tokens.ballColor;
            float ballGlowPower = 0.0f;
            float ballRim = isYuasa ? 0.48f : 0.18f;
            if (scene.ballStage.active && scene.ballStage.onFire) {
                const float fireInt = Clamp(std::max(scene.ballStage.fireIntensity, 0.45f), 0.0f, 1.0f);
                ballBaseTint = {1.00f, 0.94f, 0.65f, 1.0f};
                ballGlowCol = {1.00f, 0.60f, 0.12f, 1.0f};
                ballGlowPower = 0.85f + 0.55f * fireInt;
                ballRim = 0.78f;
            } else if (isYuasa) {
                if (scene.trailSpinClass == SpinClass::Topspin) {
                    ballGlowCol = (scene.speedLinesIntensity > 0.25f)
                        ? Vec4{1.00f, 0.44f, 0.06f, 1.0f}
                        : Vec4{1.00f, 0.78f, 0.24f, 1.0f};
                    ballGlowPower = 0.35f + 0.55f * Clamp(scene.speedLinesIntensity, 0.0f, 1.0f);
                } else if (scene.trailSpinClass == SpinClass::Backspin) {
                    ballGlowCol = {0.05f, 0.94f, 1.00f, 1.0f};
                    ballGlowPower = 0.32f;
                } else {
                    ballGlowCol = {1.00f, 0.910f, 0.659f, 1.0f}; // #FFE8A8
                    ballGlowPower = 0.18f;
                }
            } else if (isSuperhot) {
                ballGlowCol = {1.00f, 0.682f, 0.098f, 1.0f}; // #FFAE19 brilho dourado-laranja
                ballGlowPower = 0.24f;
            }
            if (!scene.ballStage.onFire && ballSpinFactor > 0.25f) {
                ballRim += 0.45f * ballSpinFactor;
            }
            obj.uModel = ballModel;
            obj.uMaterialParams = {4.0f, ballRim, 0.0f, ballGlowPower};
            obj.uAccentColor = ballGlowCol;
            obj.uBaseTint = ballBaseTint;
            DrawMeshToon(sh, ballMesh, obj, false, viewIndex);
        }

        // 1b-2. BREAK GLASS: todas as bolas no ar (varias ao mesmo tempo), com deformacao anime de velocidade/spin
        for (uint32_t i = 0; i < std::min<uint32_t>(scene.glassBallCount, SceneRenderState::kMaxGlassBalls); ++i) {
            const SceneRenderState::GlassBallVis& gv = scene.glassBalls[i];
            const bool fire = gv.ball.onFire;
            float sf = 0.0f;
            obj.uModel = ComputeAnimeBallModel(gv.ball, timeSec, &sf);
            obj.uMaterialParams = {4.0f, (fire ? 0.78f : 0.20f) + 0.45f * sf, 0.0f, fire ? 0.85f : 0.24f};
            obj.uAccentColor = fire ? Vec4{1.00f, 0.45f, 0.06f, 1.0f} : Vec4{1.00f, 0.682f, 0.098f, 1.0f};
            obj.uBaseTint = tokens.ballColor;
            DrawMeshToon(sh, ballMesh, obj, false, viewIndex);
        }
        obj.uBaseTint = {1.0f, 1.0f, 1.0f, 1.0f};

        // 1c. Mesa: Tampo, Estrutura, Pernas & Postes
        const Mat4 tableTopModel = Mat4::TRS(
            xf.TableToStage({0.0f, th, 0.0f}),
            Quat::FromAxisAngle({0.0f, 1.0f, 0.0f}, xf.yawRad));
        obj.uModel = tableTopModel;
        obj.uMaterialParams = {2.0f, isYuasa ? 0.38f : 0.0f, 0.0f, 0.0f};
        obj.uAccentColor = tokens.tableLineColor;
        obj.uBaseTint = tokens.tableColor;
        DrawMeshToon(sh, tableTopMesh, obj, false, viewIndex);

        const Vec4 tableFrameTint = isSuperhot
            ? Vec4{0.88f, 0.90f, 0.94f, 1.0f}
            : Vec4{0.16f, 0.19f, 0.25f, 1.0f};
        obj.uBaseTint = tableFrameTint;
        obj.uModel = Mat4::TRS(
            xf.TableToStage({0.0f, th - kTableThickness - 0.045f, 0.0f}),
            Quat::FromAxisAngle({0.0f, 1.0f, 0.0f}, xf.yawRad),
            {kTableHalfWidth * 0.88f, 0.045f, kTableHalfLength * 0.90f});
        obj.uMaterialParams = {0.0f, 0.0f, isSuperhot ? 0.15f : 0.35f, 0.0f};
        obj.uAccentColor = {0.0f, 0.0f, 0.0f, 0.0f};
        DrawMeshToon(sh, boxMesh, obj, false, viewIndex);

        for (float lx : {-kTableHalfWidth * 0.78f, kTableHalfWidth * 0.78f}) {
            for (float lz : {-kTableHalfLength * 0.75f, kTableHalfLength * 0.75f}) {
                obj.uModel = Mat4::TRS(
                    xf.TableToStage({lx, legHeight * 0.5f, lz}),
                    Quat::FromAxisAngle({0.0f, 1.0f, 0.0f}, xf.yawRad),
                    {0.025f, legHeight * 0.5f, 0.025f});
                DrawMeshToon(sh, boxMesh, obj, false, viewIndex);
            }
        }

        obj.uBaseTint = isSuperhot
            ? Vec4{0.10f, 0.10f, 0.12f, 1.0f}
            : Vec4{0.16f, 0.19f, 0.25f, 1.0f};
        // Postes da rede (ITTF: 15.25 cm para fora da lateral) + PRESILHA que os prende a borda da mesa
        // (sem ela os postes pareciam flutuar/ultrapassar a mesa)
        {
            const Quat yawQ = Quat::FromAxisAngle({0.0f, 1.0f, 0.0f}, xf.yawRad);
            constexpr float kClampDrop = 0.045f;   // poste desce abaixo do tampo ate a garra
            constexpr float kClampInset = 0.045f;  // quanto a garra avanca sobre o tampo
            obj.uMaterialParams = {0.0f, 0.0f, isSuperhot ? 0.15f : 0.4f, 0.0f};
            for (float sgn : {-1.0f, 1.0f}) {
                const float px = sgn * kNetHalfWidth;
                // Poste: de (th - kClampDrop) ate (th + kNetHeight)
                const float postBottom = th - kClampDrop;
                const float postTop = th + kNetHeight;
                obj.uModel = Mat4::TRS(
                    xf.TableToStage({px, 0.5f * (postBottom + postTop), 0.0f}), yawQ,
                    {0.012f, 0.5f * (postTop - postBottom), 0.012f});
                DrawMeshToon(sh, boxMesh, obj, false, viewIndex);

                // Braco da garra: do poste ate um pouco por dentro da borda, logo abaixo do tampo
                const float armInner = sgn * (kTableHalfWidth - kClampInset);
                const float armCx = 0.5f * (px + armInner);
                const float armHalf = 0.5f * std::abs(px - armInner);
                obj.uModel = Mat4::TRS(
                    xf.TableToStage({armCx, th - 0.022f, 0.0f}), yawQ,
                    {armHalf, 0.010f, 0.016f});
                DrawMeshToon(sh, boxMesh, obj, false, viewIndex);
                // Mordente superior fino sobre a borda do tampo (rente, sem invadir a area de jogo)
                obj.uModel = Mat4::TRS(
                    xf.TableToStage({sgn * (kTableHalfWidth + 0.5f * (kNetHalfWidth - kTableHalfWidth)), th + 0.004f, 0.0f}), yawQ,
                    {0.5f * (kNetHalfWidth - kTableHalfWidth), 0.004f, 0.016f});
                DrawMeshToon(sh, boxMesh, obj, false, viewIndex);
                // Bloco vertical da garra na face lateral da mesa
                obj.uModel = Mat4::TRS(
                    xf.TableToStage({sgn * (kTableHalfWidth + 0.010f), th - 0.016f, 0.0f}), yawQ,
                    {0.010f, 0.020f, 0.018f});
                DrawMeshToon(sh, boxMesh, obj, false, viewIndex);
            }
        }
        obj.uBaseTint = {1.0f, 1.0f, 1.0f, 1.0f};

        // 1d & 1e. Raquete da IA + Oponente Cristalino Estilizado (ocultos no TargetSmash)
        const Mat4 aiPaddleModel = Mat4::TRS(scene.aiPaddleStage.pos, scene.aiPaddleStage.rot);
        const uint32_t oppIdx = std::min<uint32_t>(static_cast<uint32_t>(scene.opponent), 3u);
        const OpponentMeshes& oppMesh = opponents[oppIdx];
        ObjectUboData oppObj{};

        if (!scene.hideOpponent) {
            drawPaddleToon(aiPaddleModel);

            Mat4 oppRootModel = Mat4::Identity();
            BuildOpponentJointMats(scene, timeSec, oppObj, oppRootModel);

            // Manequim SUPERHOT sem rosto (matType 8): cor solida por oponente vinda da cor de
            // vertice; sem rim/aura colorido, sem olhos/oculos/placa de peito, em todos os presets.
            oppObj.uModel = oppRootModel;
            oppObj.uMaterialParams = {8.0f, 0.0f, 0.0f, 0.0f};
            oppObj.uAccentColor = {0.0f, 0.0f, 0.0f, 0.0f};
            oppObj.uBaseTint = {1.0f, 1.0f, 1.0f, 1.0f};
            DrawMeshToon(sh, oppMesh.body, oppObj, true, viewIndex);
        }

        // 1e-targets. Objetos Quebraveis (TargetSmash: Bottle, Vase, GlassPane, Bullseye)
        const Quat tableYawRot = Quat::FromAxisAngle({0.0f, 1.0f, 0.0f}, xf.yawRad);
        auto getTargetVisual = [&](const BreakableTarget& t, const GpuMesh*& outMesh,
                                   float& outMatType, float& outGlassBoost,
                                   Vec4& outTint, float& outBobY) {
            outBobY = 0.0f;
            switch (t.kind) {
            case TargetKind::Bottle:
                outMesh = &bottleMesh;
                outMatType = 3.0f;
                outGlassBoost = 0.50f;
                outTint = {t.color.x, t.color.y, t.color.z, 1.0f};
                break;
            case TargetKind::Vase:
                outMesh = &vaseMesh;
                outMatType = 3.0f;
                outGlassBoost = 0.50f;
                outTint = {t.color.x, t.color.y, t.color.z, 1.0f};
                break;
            case TargetKind::GlassPane:
                outMesh = &glassPaneMesh;
                outMatType = 3.0f;
                outGlassBoost = 0.50f;
                outTint = {t.color.x, t.color.y, t.color.z, 1.0f};
                outBobY = std::sin(t.bobPhase + timeSec * 2.0f) * 0.016f;
                break;
            case TargetKind::Can:
                outMesh = &canMesh;
                outMatType = 0.0f;
                outGlassBoost = 0.0f;
                outTint = {t.color.x, t.color.y, t.color.z, 1.0f};
                break;
            case TargetKind::Balloon:
                outMesh = &balloonMesh;
                outMatType = 0.0f;
                outGlassBoost = 0.0f;
                outTint = {t.color.x, t.color.y, t.color.z, 1.0f};
                break;
            case TargetKind::WineGlass:
                outMesh = &wineGlassMesh;
                outMatType = 3.0f;
                outGlassBoost = 0.60f;
                outTint = {t.color.x, t.color.y, t.color.z, 1.0f};
                break;
            case TargetKind::LightBulb:
                outMesh = &lightBulbMesh;
                outMatType = 3.0f;
                outGlassBoost = 0.85f; // brilho quente de lampada acesa
                outTint = {1.0f, 0.96f, 0.78f, 1.0f};
                break;
            case TargetKind::Watermelon:
                outMesh = &watermelonMesh;
                outMatType = 0.0f;
                outGlassBoost = 0.0f;
                outTint = {1.0f, 1.0f, 1.0f, 1.0f};
                break;
            case TargetKind::Bullseye:
            default:
                outMesh = &bullseyeMesh;
                outMatType = 0.0f;
                outGlassBoost = 0.0f;
                outTint = {1.0f, 1.0f, 1.0f, 1.0f};
                outBobY = std::sin(t.bobPhase + timeSec * 2.0f) * 0.016f;
                break;
            }
        };

        for (const BreakableTarget& t : scene.targets) {
            if (!t.active) continue;
            const GpuMesh* mesh = nullptr;
            float matType = 3.0f;
            float glassBoost = 0.50f;
            Vec4 tint{1.0f, 1.0f, 1.0f, 1.0f};
            float bobY = 0.0f;
            getTargetVisual(t, mesh, matType, glassBoost, tint, bobY);
            if (!mesh) continue;

            const Vec3 scale{
                std::max(0.005f, t.halfExtents.x),
                std::max(0.005f, t.halfExtents.y),
                std::max(0.005f, t.halfExtents.z)
            };
            const Quat targetRot = tableYawRot * Quat::FromAxisAngle({0.0f, 0.0f, 1.0f}, t.tiltRad);
            const Vec3 tPos{t.posStage.x, t.posStage.y + bobY, t.posStage.z};
            obj.uModel = Mat4::TRS(tPos, targetRot, scale);
            obj.uMaterialParams = {matType, (matType > 2.5f) ? 0.65f : 0.25f, 0.0f, glassBoost};
            obj.uAccentColor = isSuperhot
                ? Vec4{1.00f, 0.682f, 0.098f, 1.0f}
                : Vec4{1.00f, 0.92f, 0.72f, 1.0f};
            obj.uBaseTint = tint;
            DrawMeshToon(sh, *mesh, obj, false, viewIndex);

            // Fio: lampada pendurada (sobe ate o pivo) ou barbante do balao (desce)
            if (t.cordLen > 0.0f) {
                const float dirSign = (t.kind == TargetKind::LightBulb) ? 1.0f : -1.0f;
                const Quat cordRot = (t.kind == TargetKind::LightBulb) ? targetRot : tableYawRot;
                const Vec3 up = cordRot.RotateVec({0.0f, dirSign, 0.0f});
                const Vec3 start = tPos + targetRot.RotateVec({0.0f, dirSign * t.halfExtents.y, 0.0f});
                const Vec3 mid = start + up * (0.5f * t.cordLen);
                obj.uModel = Mat4::TRS(mid, cordRot, {0.0028f, 0.5f * t.cordLen, 0.0028f});
                obj.uMaterialParams = {0.0f, 0.10f, 0.0f, 0.0f};
                obj.uBaseTint = (t.kind == TargetKind::LightBulb) ? Vec4{0.12f, 0.12f, 0.13f, 1.0f}
                                                                   : Vec4{0.92f, 0.92f, 0.92f, 1.0f};
                DrawMeshToon(sh, boxMesh, obj, false, viewIndex);
            }
        }
        obj.uBaseTint = {1.0f, 1.0f, 1.0f, 1.0f};

        // 1f. Tamura Dojo (Paredes + Piso por ultimo para maximo Early-Z/LRZ)
        obj.uModel = tableWorldBase;
        obj.uMaterialParams = {6.0f, 0.0f, isSuperhot ? 0.12f : 0.45f, 0.0f}; // matType 6: DojoWalls + Fresnel Ink Edge
        obj.uAccentColor = {0.0f, 0.0f, 0.0f, 0.0f};
        obj.uBaseTint = tokens.wallColor;
        DrawMeshToon(sh, dojoWallsMesh, obj, false, viewIndex);

        obj.uModel = tableWorldBase;
        obj.uMaterialParams = {1.0f, 0.0f, 0.0f, 0.0f}; // matType 1: WoodFloor
        obj.uAccentColor = {0.0f, 0.0f, 0.0f, 0.0f};
        obj.uBaseTint = tokens.floorColor;
        DrawMeshToon(sh, dojoFloorMesh, obj, false, viewIndex);

        obj.uBaseTint = {1.0f, 1.0f, 1.0f, 1.0f};

        // --------------------------------------------------------------------
        // 3. PASS INK OUTLINE (Inverted-Hull glCullFace(GL_FRONT) nos Hero Objects)
        // --------------------------------------------------------------------
        if (scene.animeOutlines) {
            glCullFace(GL_FRONT);

            // Tampo da mesa
            obj.uModel = tableTopModel;
            obj.uMaterialParams = {0.0f, 0.0f, 0.0f, 0.0f};
            DrawMeshOutline(sh, tableTopMesh, obj, false, 0.0038f, viewIndex);

            // Bola
            if (scene.ballStage.active || scene.ballStage.heldForServe) {
                obj.uModel = ballModel;
                DrawMeshOutline(sh, ballMesh, obj, false, 0.0018f, viewIndex);
            }

            auto drawPaddleOutline = [&](const Mat4& model) {
                obj.uModel = model;
                DrawMeshOutline(sh, paddleBladeMesh, obj, false, 0.0032f, viewIndex);
                DrawMeshOutline(sh, paddleHandleMesh, obj, false, 0.0028f, viewIndex);
            };

            // Raquetes Jogador & IA
            drawPaddleOutline(playerPaddleModel);
            if (scene.playerOffhandPaddleActive) {
                drawPaddleOutline(offhandPaddleModel);
            }

            if (!scene.hideOpponent) {
                drawPaddleOutline(aiPaddleModel);

                // Oponente ativo
                DrawMeshOutline(sh, oppMesh.body, oppObj, true, 0.0048f, viewIndex);
            }

            // Alvos quebraveis ativos
            for (const BreakableTarget& t : scene.targets) {
                if (!t.active) continue;
                const GpuMesh* mesh = nullptr;
                float matType = 3.0f;
                float glassBoost = 0.50f;
                Vec4 tint{1.0f, 1.0f, 1.0f, 1.0f};
                float bobY = 0.0f;
                getTargetVisual(t, mesh, matType, glassBoost, tint, bobY);
                if (!mesh) continue;

                const Vec3 scale{
                    std::max(0.005f, t.halfExtents.x),
                    std::max(0.005f, t.halfExtents.y),
                    std::max(0.005f, t.halfExtents.z)
                };
                obj.uModel = Mat4::TRS({t.posStage.x, t.posStage.y + bobY, t.posStage.z}, tableYawRot, scale);
                DrawMeshOutline(sh, *mesh, obj, false, 0.0022f, viewIndex);
            }

            glCullFace(GL_BACK);
        }

        // --------------------------------------------------------------------
        // 4. PASS TRANSPARENTE ORDENADO (depthWrite = false)
        // --------------------------------------------------------------------
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glDepthMask(GL_FALSE);
        glDisable(GL_CULL_FACE);

        // 4a-shadow. Sombra de Contato Dinamica da Bola (Mesa + Piso, +1 draw)
        if (scene.ballStage.active) {
            const Vec3 ballTable = xf.StageToTable(scene.ballStage.pos);
            const bool overTable =
                (ballTable.y >= th - kBallRadius * 0.5f) &&
                (std::abs(ballTable.x) <= kTableHalfWidth) &&
                (std::abs(ballTable.z) <= kTableHalfLength);
            const float surfY = overTable ? (th + 0.0025f) : 0.003f;
            const float h = overTable ? std::max(0.0f, ballTable.y - th) : std::max(0.0f, ballTable.y);
            const float shadowRadius = kBallRadius * (1.10f + Clamp(h, 0.0f, 1.4f) * 1.15f);
            const float shadowAlpha = 0.58f * std::exp(-h * 2.1f);

            if (shadowAlpha > 0.005f) {
                ObjectUboData shadowObj{};
                shadowObj.uModel = Mat4::TRS(
                    xf.TableToStage({ballTable.x, surfY, ballTable.z}),
                    Quat::FromAxisAngle({0.0f, 1.0f, 0.0f}, xf.yawRad),
                    {shadowRadius, 1.0f, shadowRadius});
                shadowObj.uAccentColor = {tokens.inkColor.x, tokens.inkColor.y, tokens.inkColor.z, shadowAlpha};
                PushObjectUbo(shadowObj, false);
                UseProgramCached(sh.contactShadow.id);
                if (!sh.multiview && sh.contactShadow.uViewIndex >= 0) {
                    glUniform1i(sh.contactShadow.uViewIndex, viewIndex);
                }
                BindVaoCached(shockwaveVao);
                glDrawArrays(GL_TRIANGLES, 0, 6);
            }
        }

        // (Aura aditiva do oponente removida: as "linhas azul-claras" ao redor do personagem
        //  eram a casca de aura + rim ciano, confundidas com visualizacao de colisao.)

        // 4a-sunbeams. Feixes volumetricos de sol no ar pelas janelas (apenas YuasaInk)
        if (isYuasa && sunbeamMesh.vao && sunbeamMesh.indexCount > 0) {
            glBlendFunc(GL_SRC_ALPHA, GL_ONE);
            obj.uModel = tableWorldBase;
            obj.uMaterialParams = {0.0f, 0.0f, 0.0f, 0.0f};
            obj.uAccentColor = {0.0f, 0.0f, 0.0f, 0.0f};
            obj.uBaseTint = {1.0f, 1.0f, 1.0f, 1.0f};
            PushObjectUbo(obj, false);
            UseProgramCached(sh.sunbeam.id);
            if (!sh.multiview && sh.sunbeam.uViewIndex >= 0) {
                glUniform1i(sh.sunbeam.uViewIndex, viewIndex);
            }
            BindVaoCached(sunbeamMesh.vao);
            glDrawElements(GL_TRIANGLES, sunbeamMesh.indexCount, GL_UNSIGNED_SHORT, nullptr);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        }

        // 4b. Malha da rede procedural analitica
        {
            ObjectUboData netObj{};
            netObj.uModel = Mat4::TRS(
                xf.TableToStage({0.0f, th, 0.0f}),
                Quat::FromAxisAngle({0.0f, 1.0f, 0.0f}, xf.yawRad));
            PushObjectUbo(netObj, false);
            UseProgramCached(sh.net.id);
            if (!sh.multiview && sh.net.uViewIndex >= 0) glUniform1i(sh.net.uViewIndex, viewIndex);
            if (sh.uNetColor >= 0) {
                glUniform4f(sh.uNetColor, tokens.netColor.x, tokens.netColor.y, tokens.netColor.z, tokens.netColor.w);
            }
            const uint32_t holeCount = std::min<uint32_t>(scene.netHoleCount, 4u);
            if (sh.uNetSize >= 0) {
                glUniform4f(sh.uNetSize, 2.0f * kNetHalfWidth, kNetHeight, static_cast<float>(holeCount), 0.0f);
            }
            if (sh.uNetHoles >= 0 && holeCount > 0u) {
                GLfloat holes[16]{};
                for (uint32_t h = 0; h < holeCount; ++h) {
                    holes[h * 4 + 0] = scene.netHoles[h].x;
                    holes[h * 4 + 1] = scene.netHoles[h].y;
                    holes[h * 4 + 2] = scene.netHoles[h].z;
                    holes[h * 4 + 3] = scene.netHoles[h].w;
                }
                glUniform4fv(sh.uNetHoles, 4, holes);
            }
            BindVaoCached(netMesh.vao);
            glDrawElements(GL_TRIANGLES, netMesh.indexCount, GL_UNSIGNED_SHORT, nullptr);
        }

        // 4c. Impact Sparks / Shockwave Rings + Anel Diegetico Pulsante de Saque (1 draw call instanciado)
        {
            uint32_t activeSparks = 0;
            for (const ImpactSpark& s : scene.sparks) {
                if (!s.active || s.maxAgeSec <= 1e-4f) continue;
                const float progress = Clamp(s.ageSec / s.maxAgeSec, 0.0f, 1.0f);
                if (progress >= 1.0f) continue;

                const float radius = (0.030f + 0.145f * progress) * std::max(0.4f, s.scale);
                const Quat rot = QuatFromNormalY(s.normalStage);
                const Vec3 pos = s.posStage + Normalized(s.normalStage) * 0.002f;

                ShockwaveInstance& inst = shockwaveInstances[activeSparks++];
                inst.model = Mat4::TRS(pos, rot, {radius, 1.0f, radius});
                inst.color = s.color;
                inst.progress = progress;
                if (activeSparks >= kMaxImpactSparks) break;
            }

            if (scene.ballStage.active && scene.ballStage.heldForServe) {
                const float pulse = std::fmod(timeSec * 1.15f, 1.0f);
                const float serveRadius = kBallRadius * (2.6f + 1.8f * pulse);
                const Vec4 serveColor = (scene.activeServer == MatchSide::Player)
                    ? Vec4{0.08f, 0.92f, 1.00f, 0.58f}
                    : Vec4{1.00f, 0.80f, 0.28f, 0.52f};

                ShockwaveInstance& serveInst = shockwaveInstances[activeSparks++];
                serveInst.model = Mat4::TRS(scene.ballStage.pos, Quat::Identity(),
                                            {serveRadius, 1.0f, serveRadius});
                serveInst.color = serveColor;
                serveInst.progress = pulse;
            }

            // VORTICE DE VENTO DO SPIN: aneis com laminas de ar girando no plano equatorial do spin
            // (perpendicular ao eixo de rotacao), acompanhando a bola achatada em slices/topspins fortes
            if (scene.ballStage.active && !scene.ballStage.heldForServe) {
                const float spinMag = Length(scene.ballStage.spinRadPerSec);
                const float sLin = Clamp((spinMag - 110.0f) / 260.0f, 0.0f, 1.0f);
                const float swirl = sLin * sLin * (3.0f - 2.0f * sLin);
                if (swirl > 0.04f) {
                    const Vec3 axis = scene.ballStage.spinRadPerSec / spinMag;
                    const Quat alignQ = QuatFromNormalY(axis);
                    // Fase das laminas: gira no sentido do spin (velocidade visual limitada p/ nao aliasar)
                    const float phaseRate = std::min(spinMag * 0.08f, 22.0f);
                    // TORNADO VERDE: vento esmeralda/neon girando muito rapido em volta da bola; quanto mais
                    // spin, mais forte o verde e mais aneis empilhados ao longo do eixo (funil de vento)
                    const float pulse = 0.85f + 0.15f * std::sin(timeSec * 23.0f);
                    const Vec4 windColor{0.25f + 0.25f * swirl, 1.00f, 0.45f + 0.10f * swirl,
                                         (0.42f + 0.40f * swirl) * swirl * pulse};
                    // {raio, deslocamento no eixo (em raios da bola), sentido/velocidade}
                    const float rings[6][3] = {
                        {2.2f, 0.0f, 1.00f}, {3.0f, 0.0f, -0.80f}, {3.9f, 0.0f, 0.55f},
                        {1.8f, 1.6f, 1.30f}, {1.8f, -1.6f, -1.30f}, {4.8f, 0.0f, 0.35f}};
                    const int ringCount = (swirl > 0.55f) ? 6 : ((swirl > 0.25f) ? 5 : 3);
                    for (int k = 0; k < ringCount; ++k) {
                        if (activeSparks >= shockwaveInstances.size()) break;
                        const float ang = timeSec * phaseRate * rings[k][2] + static_cast<float>(k) * 1.1f;
                        const Quat q = alignQ * Quat::FromAxisAngle({0.0f, 1.0f, 0.0f}, ang);
                        const float r = kBallRadius * rings[k][0] *
                                        (1.0f + 0.12f * std::sin(timeSec * 11.0f + static_cast<float>(k) * 1.7f));
                        const Vec3 c = scene.ballStage.pos + axis * (kBallRadius * rings[k][1]);
                        ShockwaveInstance& w = shockwaveInstances[activeSparks++];
                        w.model = Mat4::TRS(c, q, {r, 1.0f, r});
                        const float fade = 1.0f - 0.13f * static_cast<float>(k);
                        w.color = {windColor.x, windColor.y, windColor.z, windColor.w * fade};
                        w.progress = 0.28f + 0.09f * static_cast<float>(k);
                    }
                }
            }

            if (activeSparks > 0) {
                glBindBuffer(GL_ARRAY_BUFFER, shockwaveInstVbo);
                glBufferSubData(GL_ARRAY_BUFFER, 0,
                                static_cast<GLsizeiptr>(activeSparks * sizeof(ShockwaveInstance)),
                                shockwaveInstances.data());
                UseProgramCached(sh.shockwave.id);
                if (!sh.multiview && sh.shockwave.uViewIndex >= 0) {
                    glUniform1i(sh.shockwave.uViewIndex, viewIndex);
                }
                BindVaoCached(shockwaveVao);
                glDrawArraysInstanced(GL_TRIANGLES, 0, 6, static_cast<GLsizei>(activeSparks));
            }
        }

        // 4d. Ball Ribbon Trail (fita billboardada por olho colorida por SpinClass)
        if (scene.animeBallTrail && scene.trailCount >= 2 &&
            (scene.ballStage.active || scene.trailCount >= 3)) {
            const uint32_t count = std::min<uint32_t>(scene.trailCount, kMaxTrailPoints);

            float halfWidth = 0.009f;
            float mode = 0.0f;
            Vec4 headCol{1.00f, 0.98f, 0.92f, 0.58f};
            Vec4 tailCol{1.00f, 0.78f, 0.38f, 0.14f};

            switch (scene.trailSpinClass) {
            case SpinClass::Topspin:
                halfWidth = (scene.speedLinesIntensity > 0.25f) ? 0.020f : 0.014f;
                mode = 2.0f;
                if (scene.speedLinesIntensity > 0.25f) {
                    headCol = {1.00f, 0.98f, 0.74f, 0.96f}; // Nucleo branco-amarelo incandescente
                    tailCol = {1.00f, 0.24f, 0.04f, 0.28f}; // Borda laranja-vermelho flamejante
                } else {
                    headCol = {1.00f, 0.96f, 0.68f, 0.90f};
                    tailCol = {1.00f, 0.46f, 0.04f, 0.22f}; // Chama dourado-laranja
                }
                break;
            case SpinClass::Backspin:
                halfWidth = 0.013f;
                mode = 1.0f;
                headCol = {0.92f, 0.99f, 1.00f, 0.90f};
                tailCol = {0.00f, 0.96f, 1.00f, 0.24f}; // Smile ciano eletrico
                break;
            case SpinClass::Sidespin:
                halfWidth = 0.013f;
                mode = 3.0f;
                headCol = {1.00f, 0.92f, 1.00f, 0.88f};
                tailCol = {0.96f, 0.30f, 1.00f, 0.22f}; // Sidespin magenta/violeta
                break;
            case SpinClass::Flat:
            default:
                break;
            }

            if (scene.ballStage.active && scene.ballStage.onFire) {
                halfWidth = std::max(halfWidth, 0.013f) * 1.55f;
                mode = 2.0f; // Pincelada flamejante anime
                headCol = {1.00f, 0.48f, 0.05f, 0.95f};
                tailCol = {0.90f, 0.14f, 0.02f, 0.30f};
            }

            // Assumimos trailPointsStage[0] = mais antigo ou mais novo?
            // Calculamos tangente de forma simetrica independente da direcao,
            // e tratamos [count - 1] como cabeca (perto da bola) se estiver mais perto de ballStage.pos!
            const bool lastIsHead =
                LengthSq(scene.trailPointsStage[count - 1] - scene.ballStage.pos) <=
                LengthSq(scene.trailPointsStage[0] - scene.ballStage.pos);

            for (uint32_t i = 0; i < count; ++i) {
                const uint32_t srcIdx = lastIsHead ? (count - 1 - i) : i;
                const Vec3& p = scene.trailPointsStage[srcIdx];
                Vec3 tang{0.0f, 0.0f, 1.0f};
                if (count >= 2) {
                    const uint32_t pPrev = (srcIdx > 0) ? (srcIdx - 1) : srcIdx;
                    const uint32_t pNext = (srcIdx + 1 < count) ? (srcIdx + 1) : srcIdx;
                    tang = Normalized(scene.trailPointsStage[pNext] - scene.trailPointsStage[pPrev], {0.0f, 0.0f, 1.0f});
                }
                const float uProg = static_cast<float>(i) / static_cast<float>(count - 1);
                ribbonVerts[i * 2 + 0] = {p, tang, {uProg, -1.0f, halfWidth, 1.0f}};
                ribbonVerts[i * 2 + 1] = {p, tang, {uProg,  1.0f, halfWidth, 1.0f}};
            }

            glBindBuffer(GL_ARRAY_BUFFER, ribbonVbo);
            glBufferSubData(GL_ARRAY_BUFFER, 0,
                            static_cast<GLsizeiptr>(count * 2 * sizeof(RibbonVertex)),
                            ribbonVerts.data());

            UseProgramCached(sh.ribbon.id);
            if (!sh.multiview && sh.ribbon.uViewIndex >= 0) {
                glUniform1i(sh.ribbon.uViewIndex, viewIndex);
            }
            if (sh.uTrailColors >= 0) {
                const float cols[8] = {
                    headCol.x, headCol.y, headCol.z, headCol.w,
                    tailCol.x, tailCol.y, tailCol.z, tailCol.w
                };
                glUniform4fv(sh.uTrailColors, 2, cols);
            }
            if (sh.uTrailState >= 0) {
                glUniform4f(sh.uTrailState, mode, timeSec * 12.0f, 1.0f, timeSec);
            }
            BindVaoCached(ribbonVao);
            glDrawArrays(GL_TRIANGLE_STRIP, 0, static_cast<GLsizei>(count * 2));
        }

        // 4d-shards. Estilhacos Cristalinos girando no ar (TargetSmash)
        {
            bool anyShard = false;
            for (const ShatterShard& s : scene.shards) {
                if (!s.active) continue;
                const float maxAge = std::max(s.maxAgeSec, 1e-4f);
                const float life = Clamp(s.ageSec / maxAge, 0.0f, 1.0f);
                if (life >= 1.0f) continue;

                const float fade = 1.0f - life * life;
                const float alpha = Clamp(s.color.w * fade, 0.0f, 1.0f);
                if (alpha <= 0.01f) continue;

                if (!anyShard) {
                    glEnable(GL_CULL_FACE);
                    glCullFace(GL_BACK);
                    anyShard = true;
                }

                const float sc = std::max(0.003f, s.scale);
                obj.uModel = Mat4::TRS(s.posStage, s.rot, {sc, sc, sc});
                obj.uMaterialParams = {3.0f, 0.85f, 0.0f, 0.75f};
                obj.uAccentColor = isSuperhot
                    ? Vec4{1.00f, 0.682f, 0.098f, alpha}
                    : Vec4{1.00f, 0.90f, 0.70f, alpha};
                obj.uBaseTint = {s.color.x, s.color.y, s.color.z, alpha};
                DrawMeshToon(sh, shardMesh, obj, false, viewIndex);
            }
            if (anyShard) {
                obj.uBaseTint = {1.0f, 1.0f, 1.0f, 1.0f};
                glDisable(GL_CULL_FACE);
            }
        }

        // 4d-ghost. Raquete em Modo Fantasma durante o Replay 3D
        if (scene.replayGhostPaddleVisible) {
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            glDepthMask(GL_FALSE);
            glEnable(GL_CULL_FACE);
            glCullFace(GL_BACK);

            const float pulse = 0.88f + 0.12f * std::sin(timeSec * 8.0f);
            const Vec4 ghostBase = scene.replayGhostHeroFire
                ? Vec4{1.00f, 0.62f, 0.14f, 0.42f * pulse}
                : Vec4{0.22f, 0.90f, 1.00f, 0.36f * pulse};
            const Vec4 ghostRim = scene.replayGhostHeroFire
                ? Vec4{1.00f, 0.92f, 0.45f, 1.0f}
                : Vec4{0.72f, 1.00f, 1.00f, 1.0f};
            const float rimStrength = scene.replayGhostHeroFire ? 1.35f : 0.95f;
            const float emissive = scene.replayGhostHeroFire ? 1.15f : 0.65f; // > 0.1 ativa matType 3 translucido (isGlassObj)

            ObjectUboData ghostObj{};
            ghostObj.uModel = Mat4::TRS(
                scene.replayGhostPaddleStage.pos,
                scene.replayGhostPaddleStage.rot,
                {1.0f, 1.0f, 1.0f});

            // Pass 1: Corpo cristalino translucido (matType 3 + isGlassObj propaga uBaseTint.a para fragColor.a)
            ghostObj.uMaterialParams = {3.0f, rimStrength, 0.0f, emissive};
            ghostObj.uAccentColor = ghostRim;
            ghostObj.uBaseTint = ghostBase;
            DrawMeshToon(sh, paddleBladeMesh, ghostObj, false, viewIndex);
            DrawMeshToon(sh, paddleHandleMesh, ghostObj, false, viewIndex);

            // Pass 2: Halo Fresnel + onda espectral aditiva (matType 7, contorno limpo independente de vColor)
            glBlendFunc(GL_SRC_ALPHA, GL_ONE);
            ghostObj.uMaterialParams = {7.0f, rimStrength, 0.0f, emissive};
            ghostObj.uAccentColor = {
                ghostRim.x, ghostRim.y, ghostRim.z,
                (scene.replayGhostHeroFire ? 0.78f : 0.62f) * pulse
            };
            DrawMeshToon(sh, paddleBladeMesh, ghostObj, false, viewIndex);
            DrawMeshToon(sh, paddleHandleMesh, ghostObj, false, viewIndex);

            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            glDisable(GL_CULL_FACE);
        }

        // 4d-rewind. Bolinhas fantasma do REBOBINAR: o caminho da bola em "quadros" espacados, afinando
        // em cone ate o ponto onde o tempo vai congelar (holograma ciano translucido + halo aditivo)
        if (scene.rewindGhostCount > 0u && ballMesh.vao && ballMesh.indexCount > 0) {
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            glDepthMask(GL_FALSE);
            glEnable(GL_CULL_FACE);
            glCullFace(GL_BACK);
            const uint32_t gCount = std::min<uint32_t>(scene.rewindGhostCount, SceneRenderState::kMaxRewindGhosts);
            const float pulse = 0.85f + 0.15f * std::sin(timeSec * 10.0f);
            for (int pass = 0; pass < 2; ++pass) {
                glBlendFunc(GL_SRC_ALPHA, pass == 0 ? GL_ONE_MINUS_SRC_ALPHA : GL_ONE);
                for (uint32_t i = 0; i < gCount; ++i) {
                    const Vec4& g = scene.rewindGhosts[i];
                    const float s = Clamp(g.w, 0.2f, 1.0f);
                    const float a = (0.25f + 0.55f * s) * pulse; // as do fim do cone ficam mais apagadas
                    const bool isTarget = (i + 1u == gCount);
                    ObjectUboData go{};
                    go.uModel = Mat4::TRS({g.x, g.y, g.z}, Quat::Identity(), {s, s, s});
                    if (pass == 0) {
                        go.uMaterialParams = {3.0f, 0.95f, 0.0f, 0.65f};
                        go.uAccentColor = {0.80f, 1.00f, 1.00f, 1.0f};
                        go.uBaseTint = isTarget ? Vec4{1.00f, 1.00f, 1.00f, 0.70f * pulse}
                                                : Vec4{0.30f, 0.92f, 1.00f, a * 0.65f};
                    } else {
                        go.uMaterialParams = {7.0f, 0.95f, 0.0f, 0.65f};
                        go.uAccentColor = {0.75f, 1.00f, 1.00f, (isTarget ? 0.85f : 0.55f * s) * pulse};
                    }
                    DrawMeshToon(sh, ballMesh, go, false, viewIndex);
                }
            }
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            glDisable(GL_CULL_FACE);
        }

        // 4d-slow. SINAL DE SLOW-MO ATIVO: aura ciano pulsando na raquete do jogador e na bola
        if (scene.slowMoActive) {
            glBlendFunc(GL_SRC_ALPHA, GL_ONE);
            glDepthMask(GL_FALSE);
            const float pulse = 0.60f + 0.40f * std::sin(timeSec * 7.0f);
            ObjectUboData so{};
            so.uModel = Mat4::TRS(scene.playerPaddleStage.pos, scene.playerPaddleStage.rot, {1.16f, 1.16f, 1.9f});
            so.uMaterialParams = {7.0f, 0.95f, 0.0f, 0.65f};
            so.uAccentColor = {0.25f, 0.95f, 1.00f, 0.55f * pulse};
            DrawMeshToon(sh, paddleBladeMesh, so, false, viewIndex);
            if (scene.ballStage.active && ballMesh.vao && ballMesh.indexCount > 0) {
                const float bs = 1.9f + 0.4f * pulse;
                so.uModel = Mat4::TRS(scene.ballStage.pos, Quat::Identity(), {bs, bs, bs});
                so.uAccentColor = {0.25f, 0.95f, 1.00f, 0.45f * pulse};
                DrawMeshToon(sh, ballMesh, so, false, viewIndex);
            }
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        }

        // 4d-glass. BREAK GLASS: rastro das bolas (rebatida rapida nao "some") + aura de slow-mo nas que
        // ainda esperam a raquetada
        if (scene.glassBallCount > 0 && ballMesh.vao && ballMesh.indexCount > 0) {
            glBlendFunc(GL_SRC_ALPHA, GL_ONE);
            glDepthMask(GL_FALSE);
            const float pulse = 0.60f + 0.40f * std::sin(timeSec * 7.0f);
            ObjectUboData gt{};
            gt.uMaterialParams = {7.0f, 0.95f, 0.0f, 0.65f};
            for (uint32_t i = 0; i < std::min<uint32_t>(scene.glassBallCount, SceneRenderState::kMaxGlassBalls); ++i) {
                const SceneRenderState::GlassBallVis& gv = scene.glassBalls[i];
                const float spd = Length(gv.ball.vel);
                if (gv.hit || spd > 3.0f) {
                    const Vec4 col = gv.ball.onFire ? Vec4{1.00f, 0.50f, 0.10f, 1.0f} : Vec4{1.00f, 0.80f, 0.35f, 1.0f};
                    const uint32_t n = std::min<uint32_t>(gv.trailCount, SceneRenderState::kGlassTrail);
                    for (uint32_t k = 0; k < n; ++k) {
                        const float t = 1.0f - static_cast<float>(k + 1) / static_cast<float>(n + 1);
                        const float sc = 0.45f + 0.55f * t;
                        gt.uModel = Mat4::TRS(gv.trail[k], Quat::Identity(), {sc, sc, sc});
                        gt.uAccentColor = {col.x, col.y, col.z, 0.55f * t};
                        DrawMeshToon(sh, ballMesh, gt, false, viewIndex);
                    }
                }
                if (scene.slowMoActive && !gv.hit) {
                    const float bs = 1.9f + 0.4f * pulse;
                    gt.uModel = Mat4::TRS(gv.ball.pos, Quat::Identity(), {bs, bs, bs});
                    gt.uAccentColor = {0.25f, 0.95f, 1.00f, 0.45f * pulse};
                    DrawMeshToon(sh, ballMesh, gt, false, viewIndex);
                }
            }
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        }

        // 4d-drop. BREAK GLASS: marcador do ponto de queda travado (bola fantasma ambar pulsando)
        if (scene.glassDropAnchor.w > 0.5f && ballMesh.vao && ballMesh.indexCount > 0) {
            glBlendFunc(GL_SRC_ALPHA, GL_ONE);
            glDepthMask(GL_FALSE);
            const float pulse = 0.65f + 0.35f * std::sin(timeSec * 6.0f);
            ObjectUboData dm{};
            const float sc = 1.25f + 0.25f * pulse;
            dm.uModel = Mat4::TRS({scene.glassDropAnchor.x, scene.glassDropAnchor.y, scene.glassDropAnchor.z},
                                  Quat::Identity(), {sc, sc, sc});
            dm.uMaterialParams = {7.0f, 0.95f, 0.0f, 0.65f};
            dm.uAccentColor = {1.00f, 0.72f, 0.18f, 0.55f * pulse};
            DrawMeshToon(sh, ballMesh, dm, false, viewIndex);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        }

        // 4e. UI 3D Diegetica (Paineis, Texto & Raio Laser)
        glDepthFunc(GL_LEQUAL);
        if (uiList.quadCount > 0) {
            const uint32_t qCount = std::min<uint32_t>(uiList.quadCount, kMaxUiQuads);
            for (uint32_t i = 0; i < qCount; ++i) {
                const UiQuad& q = uiList.quads[i];
                UiQuadInstance& inst = uiQuadInstances[i];
                inst.model = Mat4::TRS(q.centerStage, q.rotStage, {q.sizeMeters.x, q.sizeMeters.y, 1.0f});
                inst.color = q.color;
                inst.uvRect = {q.uvMin.x, q.uvMin.y, q.uvMax.x, q.uvMax.y};
                inst.textured = (q.textured && fontTex != 0) ? 1.0f : 0.0f;
            }
            glBindBuffer(GL_ARRAY_BUFFER, uiQuadInstVbo);
            glBufferSubData(GL_ARRAY_BUFFER, 0,
                            static_cast<GLsizeiptr>(qCount * sizeof(UiQuadInstance)),
                            uiQuadInstances.data());

            UseProgramCached(sh.uiQuad.id);
            if (!sh.multiview && sh.uiQuad.uViewIndex >= 0) {
                glUniform1i(sh.uiQuad.uViewIndex, viewIndex);
            }
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, fontTex ? fontTex : fallbackWhiteTex);
            if (sh.uFontAtlas >= 0) glUniform1i(sh.uFontAtlas, 0);

            BindVaoCached(uiQuadVao);
            glDrawArraysInstanced(GL_TRIANGLES, 0, 6, static_cast<GLsizei>(qCount));
        }

        // 4e-lines + 4e-traj. Raios laser da UI + Preview de Trajetoria 3D ("Linha de Mira" no
        // Time Slow / Hero Time) num unico upload + draw instanciado (mesmo shader/estado, mesma
        // ordem de desenho). Evita sobrescrever o VBO de instancias ja consumido no mesmo frame
        // (ghosting/stall do driver em TBDR) e economiza 1 draw call.
        {
            const uint32_t lCount = std::min<uint32_t>(uiList.lineCount, kMaxUiLines);
            for (uint32_t i = 0; i < lCount; ++i) {
                const UiLine& l = uiList.lines[i];
                UiLineInstance& inst = uiLineInstances[i];
                inst.startRad = {l.startStage.x, l.startStage.y, l.startStage.z, l.radiusMeters};
                inst.endPad = {l.endStage.x, l.endStage.y, l.endStage.z, 0.0f};
                inst.color = l.color;
            }

            uint32_t segCount = 0;
            if (scene.trajectoryPreviewCount >= 2) {
                const uint32_t ptCount = std::min<uint32_t>(scene.trajectoryPreviewCount, kMaxPreviewPoints);
                segCount = std::min<uint32_t>(ptCount - 1, kMaxUiLines);
                const Vec4 baseCol = scene.rewindPlaying
                    ? Vec4{0.40f, 0.95f, 1.0f, 0.42f}          // REWIND: funil ciano translucido da trajetoria
                    : (scene.heroTimeActive
                        ? Vec4{1.0f, 0.78f, 0.15f, 0.98f}
                        : Vec4{0.10f, 0.95f, 1.0f, 0.95f});
                for (uint32_t i = 0; i < segCount; ++i) {
                    const float fade = scene.rewindPlaying
                        ? (0.55f + 0.45f * (1.0f - static_cast<float>(i) / static_cast<float>(segCount)))
                        : 1.0f - (static_cast<float>(i) / static_cast<float>(segCount)) * 0.65f;
                    const Vec3& p0 = scene.trajectoryPreviewStage[i];
                    const Vec3& p1 = scene.trajectoryPreviewStage[i + 1];
                    UiLineInstance& inst = uiLineInstances[lCount + i];
                    // REWIND: tubo largo na bola afinando ate o ponto de congelamento (funil)
                    const float tf = static_cast<float>(i) / static_cast<float>(std::max<uint32_t>(segCount, 1u));
                    const float rad = scene.rewindPlaying ? (0.017f - 0.013f * tf) : 0.0045f;
                    inst.startRad = {p0.x, p0.y, p0.z, rad};
                    inst.endPad = {p1.x, p1.y, p1.z, 0.0f};
                    inst.color = {baseCol.x, baseCol.y, baseCol.z, baseCol.w * fade};
                }
            }

            const uint32_t totalLines = lCount + segCount;
            if (totalLines > 0) {
                glBindBuffer(GL_ARRAY_BUFFER, uiLineInstVbo);
                glBufferSubData(GL_ARRAY_BUFFER, 0,
                                static_cast<GLsizeiptr>(totalLines * sizeof(UiLineInstance)),
                                uiLineInstances.data());

                UseProgramCached(sh.uiLine.id);
                if (!sh.multiview && sh.uiLine.uViewIndex >= 0) {
                    glUniform1i(sh.uiLine.uViewIndex, viewIndex);
                }
                BindVaoCached(uiLineVao);
                glDrawArraysInstanced(GL_TRIANGLES, 0, 6, static_cast<GLsizei>(totalLines));
            }
        }

        // 4e-fire. Blazing Fireball 3D Aura + Cauda em Cometa (Additive Blending)
        if (scene.ballStage.active && scene.ballStage.onFire &&
            ballMesh.vao && ballMesh.indexCount > 0) {
            glBlendFunc(GL_SRC_ALPHA, GL_ONE);
            glDepthMask(GL_FALSE);
            glDepthFunc(GL_LESS);
            glEnable(GL_CULL_FACE);
            glCullFace(GL_BACK);

            UseProgramCached(sh.fireBall.id);
            if (!sh.multiview && sh.fireBall.uViewIndex >= 0) {
                glUniform1i(sh.fireBall.uViewIndex, viewIndex);
            }

            const float fireTime = std::fmod(timeSec, 628.3185f);
            const float fireInt = Clamp(std::max(scene.ballStage.fireIntensity, 0.40f), 0.0f, 1.0f);
            if (sh.uFireTime >= 0) glUniform1f(sh.uFireTime, fireTime);
            if (sh.uFireIntensity >= 0) glUniform1f(sh.uFireIntensity, fireInt);
            if (sh.uFireCoreColor >= 0) glUniform4f(sh.uFireCoreColor, 1.00f, 0.969f, 0.753f, 1.0f);
            if (sh.uFireFlameColor >= 0) glUniform4f(sh.uFireFlameColor, 1.00f, 0.478f, 0.00f, 0.92f);

            BindVaoCached(ballMesh.vao);

            const float speed = Length(scene.ballStage.vel);
            const bool moving = (speed > 0.25f);
            const Vec3 velDir = moving ? (scene.ballStage.vel / speed) : Vec3{0.0f, 1.0f, 0.0f};

            // Camada 1: Halo de chamas envolvendo a bola (esfera ballMesh ja tem raio kBallRadius)
            const Quat haloRot = moving
                ? QuatAimDir({0.0f, 0.0f, 1.0f}, -velDir)
                : Quat::Identity();
            const Vec3 haloScale = moving
                ? Vec3{1.55f, 1.55f, 1.88f}
                : Vec3{1.55f, 1.82f, 1.55f};
            obj.uModel = Mat4::TRS(scene.ballStage.pos, haloRot, haloScale);
            obj.uMaterialParams = {0.0f, 0.0f, 0.0f, 0.0f};
            obj.uAccentColor = {0.0f, 0.0f, 0.0f, 0.0f};
            obj.uBaseTint = {1.0f, 1.0f, 1.0f, 1.0f};
            PushObjectUbo(obj, false);
            if (sh.uFireTailMode >= 0) glUniform1f(sh.uFireTailMode, 0.0f);
            glDrawElements(GL_TRIANGLES, ballMesh.indexCount, GL_UNSIGNED_SHORT, nullptr);

            // Camada 2: Cauda de fogo em cometa alinhada a velocidade
            if (moving) {
                const float speedFactor = Clamp((speed - 1.5f) / 14.0f, 0.0f, 1.0f);
                const Vec3 tailPos = scene.ballStage.pos - velDir * 0.055f;
                const Quat tailRot = QuatAimDir({0.0f, 0.0f, 1.0f}, velDir);
                const Vec3 tailScale{1.25f, 1.25f, 2.6f + speedFactor * 3.0f};
                obj.uModel = Mat4::TRS(tailPos, tailRot, tailScale);
                PushObjectUbo(obj, false);
                if (sh.uFireTailMode >= 0) glUniform1f(sh.uFireTailMode, 1.0f);
                glDrawElements(GL_TRIANGLES, ballMesh.indexCount, GL_UNSIGNED_SHORT, nullptr);
            }

            glDisable(GL_CULL_FACE);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            glDepthMask(GL_TRUE);
        }

        // 4f. Manga Speedlines Perifericas (ultimo overlay 3D, zero enjoo VR)
        if (scene.animeSpeedLines &&
            scene.visualPreset != VisualPreset::TournamentClean &&
            scene.speedLinesIntensity > 0.01f) {
            glDisable(GL_DEPTH_TEST);
            UseProgramCached(sh.speedlines.id);
            if (sh.uSpeedlineParams >= 0) {
                const float alpha = Clamp(scene.speedLinesIntensity, 0.0f, 1.0f) * 0.30f;
                const float crimson = (scene.opponent == OpponentId::Peco || scene.trailSpinClass == SpinClass::Topspin) ? 1.0f : 0.2f;
                glUniform4f(sh.uSpeedlineParams, alpha, timeSec, crimson, 0.0f);
            }
            BindVaoCached(speedlinesVao);
            glDrawArrays(GL_TRIANGLES, 0, 6);
        }

        BindVaoCached(0);
        glDepthMask(GL_TRUE);
        glDisable(GL_BLEND);
    }
};

// ============================================================================
// Ciclo de Vida Publico de Renderer
// ============================================================================
Renderer::~Renderer() {
    Shutdown();
}

bool Renderer::Initialize(const XrCapabilities& caps) {
    Shutdown();
    impl_ = new Impl();
    impl_->caps = caps;

    impl_->pfnFbTexMultiview = reinterpret_cast<PfnFramebufferTextureMultiviewOvr>(
        eglGetProcAddress("glFramebufferTextureMultiviewOVR"));
    impl_->pfnFbTexMsaaMultiview = reinterpret_cast<PfnFramebufferTextureMultisampleMultiviewOvr>(
        eglGetProcAddress("glFramebufferTextureMultisampleMultiviewOVR"));
    impl_->pfnFbTex2DMsaaExt = reinterpret_cast<PfnFramebufferTexture2DMultisampleExt>(
        eglGetProcAddress("glFramebufferTexture2DMultisampleEXT"));

    if (caps.glMultiview2) {
        impl_->mvCompileAttempted = true;
        if (!CompileShaderSet(impl_->mvShaders, true)) {
            HPP_LOGE("Falha ao compilar shaders Multiview; tentando fallback 2-pass");
            if (!CompileShaderSet(impl_->spShaders, false)) {
                Shutdown();
                return false;
            }
        }
    } else {
        if (!CompileShaderSet(impl_->spShaders, false)) {
            Shutdown();
            return false;
        }
    }

    // UBOs std140
    GLint uboAlign = 256;
    glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &uboAlign);
    impl_->objUboStride = AlignUp(sizeof(ObjectUboData), static_cast<size_t>(std::max(16, uboAlign)));

    glGenBuffers(1, &impl_->sceneUbo);
    glBindBuffer(GL_UNIFORM_BUFFER, impl_->sceneUbo);
    glBufferData(GL_UNIFORM_BUFFER, sizeof(ScenePresetUboData), nullptr, GL_STREAM_DRAW);
    glBindBufferBase(GL_UNIFORM_BUFFER, 1, impl_->sceneUbo);

    glGenBuffers(1, &impl_->objUbo);
    glBindBuffer(GL_UNIFORM_BUFFER, impl_->objUbo);
    glBufferData(GL_UNIFORM_BUFFER,
                 static_cast<GLsizeiptr>(Impl::kMaxObjSlots * impl_->objUboStride),
                 nullptr, GL_STREAM_DRAW);
    glBindBuffer(GL_UNIFORM_BUFFER, 0);

    // Malhas estaticas do Tamura Dojo, mesa, bola, raquete e 4 oponentes
    impl_->dojoFloorMesh = UploadMesh(MeshBuilder::CreateDojoFloor(11.0f));
    impl_->dojoWallsMesh = UploadMesh(MeshBuilder::CreateArenaDojo());
    impl_->sunbeamMesh = UploadMesh(MeshBuilder::CreateSunbeamQuads());
    impl_->boxMesh = UploadMesh(MeshBuilder::CreateBox({1.0f, 1.0f, 1.0f}, {1.0f, 1.0f, 1.0f, 1.0f}));
    impl_->cylMesh = UploadMesh(MeshBuilder::CreateCylinder(1.0f, 2.0f, 12, {0.2f, 0.2f, 0.25f, 1.0f}, true));
    impl_->tableTopMesh = UploadMesh(MeshBuilder::CreateTableTop(kTableHalfWidth, kTableHalfLength, kTableThickness));
    impl_->netMesh = UploadMesh(MeshBuilder::CreateNetMesh(kNetHalfWidth, kNetHeight));
    impl_->ballMesh = UploadMesh(MeshBuilder::CreateSphere(kBallRadius, 18, 12, {1.0f, 1.0f, 1.0f, 1.0f}));
    impl_->paddleBladeMesh = UploadMesh(MeshBuilder::CreatePaddleBlade(
        kPaddleRadiusX, kPaddleRadiusY, kPaddleHalfThickness,
        {0.85f, 0.17f, 0.23f, 1.0f},
        {0.09f, 0.10f, 0.13f, 1.0f},
        {0.90f, 0.76f, 0.54f, 1.0f}));
    impl_->paddleHandleMesh = UploadMesh(MeshBuilder::CreatePaddleHandle());
    impl_->bottleMesh = UploadMesh(MeshBuilder::CreateBottleMesh());
    impl_->vaseMesh = UploadMesh(MeshBuilder::CreateVaseMesh());
    impl_->glassPaneMesh = UploadMesh(MeshBuilder::CreateGlassPaneMesh());
    impl_->bullseyeMesh = UploadMesh(MeshBuilder::CreateBullseyeMesh());
    impl_->canMesh = UploadMesh(MeshBuilder::CreateCanMesh());
    impl_->balloonMesh = UploadMesh(MeshBuilder::CreateBalloonMesh());
    impl_->wineGlassMesh = UploadMesh(MeshBuilder::CreateWineGlassMesh());
    impl_->lightBulbMesh = UploadMesh(MeshBuilder::CreateLightBulbMesh());
    impl_->watermelonMesh = UploadMesh(MeshBuilder::CreateWatermelonMesh());
    impl_->shardMesh = UploadMesh(MeshBuilder::CreateShardMesh());

    for (uint8_t i = 0; i < 4; ++i) {
        const auto id = static_cast<OpponentId>(i);
        impl_->opponents[i].body = UploadMesh(MeshBuilder::CreateOpponentBody(id));
    }

    // Ribbon VAO/VBO dinamico
    glGenVertexArrays(1, &impl_->ribbonVao);
    glGenBuffers(1, &impl_->ribbonVbo);
    glBindVertexArray(impl_->ribbonVao);
    glBindBuffer(GL_ARRAY_BUFFER, impl_->ribbonVbo);
    glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(impl_->ribbonVerts.size() * sizeof(RibbonVertex)),
                 nullptr, GL_DYNAMIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(RibbonVertex),
                          reinterpret_cast<const void*>(offsetof(RibbonVertex, pos)));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(RibbonVertex),
                          reinterpret_cast<const void*>(offsetof(RibbonVertex, tangent)));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, sizeof(RibbonVertex),
                          reinterpret_cast<const void*>(offsetof(RibbonVertex, data)));

    // Shockwave Instanced VAO
    static constexpr float kQuadMinus1To1[12] = {
        -1.0f, -1.0f,  1.0f, -1.0f,  1.0f,  1.0f,
        -1.0f, -1.0f,  1.0f,  1.0f, -1.0f,  1.0f
    };
    glGenVertexArrays(1, &impl_->shockwaveVao);
    glGenBuffers(1, &impl_->shockwaveQuadVbo);
    glGenBuffers(1, &impl_->shockwaveInstVbo);
    glBindVertexArray(impl_->shockwaveVao);
    glBindBuffer(GL_ARRAY_BUFFER, impl_->shockwaveQuadVbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(kQuadMinus1To1), kQuadMinus1To1, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), nullptr);

    glBindBuffer(GL_ARRAY_BUFFER, impl_->shockwaveInstVbo);
    glBufferData(GL_ARRAY_BUFFER,
                 static_cast<GLsizeiptr>(impl_->shockwaveInstances.size() * sizeof(ShockwaveInstance)),
                 nullptr, GL_DYNAMIC_DRAW);
    for (int col = 0; col < 4; ++col) {
        glEnableVertexAttribArray(static_cast<GLuint>(1 + col));
        glVertexAttribPointer(static_cast<GLuint>(1 + col), 4, GL_FLOAT, GL_FALSE,
                              sizeof(ShockwaveInstance),
                              reinterpret_cast<const void*>(offsetof(ShockwaveInstance, model) + col * 16));
        glVertexAttribDivisor(static_cast<GLuint>(1 + col), 1);
    }
    glEnableVertexAttribArray(5);
    glVertexAttribPointer(5, 4, GL_FLOAT, GL_FALSE, sizeof(ShockwaveInstance),
                          reinterpret_cast<const void*>(offsetof(ShockwaveInstance, color)));
    glVertexAttribDivisor(5, 1);
    glEnableVertexAttribArray(6);
    glVertexAttribPointer(6, 1, GL_FLOAT, GL_FALSE, sizeof(ShockwaveInstance),
                          reinterpret_cast<const void*>(offsetof(ShockwaveInstance, progress)));
    glVertexAttribDivisor(6, 1);

    // Speedlines NDC VAO
    glGenVertexArrays(1, &impl_->speedlinesVao);
    glGenBuffers(1, &impl_->speedlinesVbo);
    glBindVertexArray(impl_->speedlinesVao);
    glBindBuffer(GL_ARRAY_BUFFER, impl_->speedlinesVbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(kQuadMinus1To1), kQuadMinus1To1, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), nullptr);

    // UI Quad Instanced VAO (-0.5..+0.5)
    static constexpr float kUnitQuad05[12] = {
        -0.5f, -0.5f,  0.5f, -0.5f,  0.5f,  0.5f,
        -0.5f, -0.5f,  0.5f,  0.5f, -0.5f,  0.5f
    };
    glGenVertexArrays(1, &impl_->uiQuadVao);
    glGenBuffers(1, &impl_->uiQuadMeshVbo);
    glGenBuffers(1, &impl_->uiQuadInstVbo);
    glBindVertexArray(impl_->uiQuadVao);
    glBindBuffer(GL_ARRAY_BUFFER, impl_->uiQuadMeshVbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(kUnitQuad05), kUnitQuad05, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), nullptr);

    glBindBuffer(GL_ARRAY_BUFFER, impl_->uiQuadInstVbo);
    glBufferData(GL_ARRAY_BUFFER,
                 static_cast<GLsizeiptr>(impl_->uiQuadInstances.size() * sizeof(UiQuadInstance)),
                 nullptr, GL_DYNAMIC_DRAW);
    for (int col = 0; col < 4; ++col) {
        glEnableVertexAttribArray(static_cast<GLuint>(1 + col));
        glVertexAttribPointer(static_cast<GLuint>(1 + col), 4, GL_FLOAT, GL_FALSE,
                              sizeof(UiQuadInstance),
                              reinterpret_cast<const void*>(offsetof(UiQuadInstance, model) + col * 16));
        glVertexAttribDivisor(static_cast<GLuint>(1 + col), 1);
    }
    glEnableVertexAttribArray(5);
    glVertexAttribPointer(5, 4, GL_FLOAT, GL_FALSE, sizeof(UiQuadInstance),
                          reinterpret_cast<const void*>(offsetof(UiQuadInstance, color)));
    glVertexAttribDivisor(5, 1);
    glEnableVertexAttribArray(6);
    glVertexAttribPointer(6, 4, GL_FLOAT, GL_FALSE, sizeof(UiQuadInstance),
                          reinterpret_cast<const void*>(offsetof(UiQuadInstance, uvRect)));
    glVertexAttribDivisor(6, 1);
    glEnableVertexAttribArray(7);
    glVertexAttribPointer(7, 1, GL_FLOAT, GL_FALSE, sizeof(UiQuadInstance),
                          reinterpret_cast<const void*>(offsetof(UiQuadInstance, textured)));
    glVertexAttribDivisor(7, 1);

    // UI Line Instanced VAO
    static constexpr float kSegQuad[12] = {
        -1.0f, 0.0f,  1.0f, 0.0f,  1.0f, 1.0f,
        -1.0f, 0.0f,  1.0f, 1.0f, -1.0f, 1.0f
    };
    glGenVertexArrays(1, &impl_->uiLineVao);
    glGenBuffers(1, &impl_->uiLineMeshVbo);
    glGenBuffers(1, &impl_->uiLineInstVbo);
    glBindVertexArray(impl_->uiLineVao);
    glBindBuffer(GL_ARRAY_BUFFER, impl_->uiLineMeshVbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(kSegQuad), kSegQuad, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), nullptr);

    glBindBuffer(GL_ARRAY_BUFFER, impl_->uiLineInstVbo);
    glBufferData(GL_ARRAY_BUFFER,
                 static_cast<GLsizeiptr>(impl_->uiLineInstances.size() * sizeof(UiLineInstance)),
                 nullptr, GL_DYNAMIC_DRAW);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, sizeof(UiLineInstance),
                          reinterpret_cast<const void*>(offsetof(UiLineInstance, startRad)));
    glVertexAttribDivisor(1, 1);
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, sizeof(UiLineInstance),
                          reinterpret_cast<const void*>(offsetof(UiLineInstance, endPad)));
    glVertexAttribDivisor(2, 1);
    glEnableVertexAttribArray(3);
    glVertexAttribPointer(3, 4, GL_FLOAT, GL_FALSE, sizeof(UiLineInstance),
                          reinterpret_cast<const void*>(offsetof(UiLineInstance, color)));
    glVertexAttribDivisor(3, 1);

    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);

    // Textura fallback 1x1 branca
    const uint8_t whitePixel[4] = {255, 255, 255, 255};
    glGenTextures(1, &impl_->fallbackWhiteTex);
    glBindTexture(GL_TEXTURE_2D, impl_->fallbackWhiteTex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, whitePixel);
    glBindTexture(GL_TEXTURE_2D, 0);

    impl_->initialized = true;
    HPP_LOGI("Renderer inicializado (multiview2=%d, mvMsaa=%d, extMsaa=%d, maxSamples=%d)",
             caps.glMultiview2 ? 1 : 0, caps.glMultiviewMsaaRtt ? 1 : 0,
             caps.glExtMsaaRtt ? 1 : 0, caps.maxGlSamples);
    return true;
}

void Renderer::Shutdown() {
    if (!impl_) return;

    impl_->DestroyFramebuffers();
    DestroyShaderSet(impl_->mvShaders);
    DestroyShaderSet(impl_->spShaders);

    if (impl_->sceneUbo) { glDeleteBuffers(1, &impl_->sceneUbo); impl_->sceneUbo = 0; }
    if (impl_->objUbo) { glDeleteBuffers(1, &impl_->objUbo); impl_->objUbo = 0; }

    DestroyMesh(impl_->dojoFloorMesh);
    DestroyMesh(impl_->dojoWallsMesh);
    DestroyMesh(impl_->sunbeamMesh);
    DestroyMesh(impl_->boxMesh);
    DestroyMesh(impl_->cylMesh);
    DestroyMesh(impl_->tableTopMesh);
    DestroyMesh(impl_->netMesh);
    DestroyMesh(impl_->ballMesh);
    DestroyMesh(impl_->paddleBladeMesh);
    DestroyMesh(impl_->paddleHandleMesh);
    DestroyMesh(impl_->bottleMesh);
    DestroyMesh(impl_->vaseMesh);
    DestroyMesh(impl_->glassPaneMesh);
    DestroyMesh(impl_->bullseyeMesh);
    DestroyMesh(impl_->shardMesh);
    for (auto& om : impl_->opponents) {
        DestroyOpponentMeshes(om);
    }

    auto delBuf = [](GLuint& b) { if (b) { glDeleteBuffers(1, &b); b = 0; } };
    auto delVao = [](GLuint& v) { if (v) { glDeleteVertexArrays(1, &v); v = 0; } };

    delBuf(impl_->ribbonVbo);      delVao(impl_->ribbonVao);
    delBuf(impl_->shockwaveQuadVbo); delBuf(impl_->shockwaveInstVbo); delVao(impl_->shockwaveVao);
    delBuf(impl_->speedlinesVbo);  delVao(impl_->speedlinesVao);
    delBuf(impl_->uiQuadMeshVbo);  delBuf(impl_->uiQuadInstVbo);  delVao(impl_->uiQuadVao);
    delBuf(impl_->uiLineMeshVbo);  delBuf(impl_->uiLineInstVbo);  delVao(impl_->uiLineVao);

    if (impl_->fontTex) { glDeleteTextures(1, &impl_->fontTex); impl_->fontTex = 0; }
    if (impl_->fallbackWhiteTex) { glDeleteTextures(1, &impl_->fallbackWhiteTex); impl_->fallbackWhiteTex = 0; }

    delete impl_;
    impl_ = nullptr;
}

void Renderer::RenderFrame(const FrameRenderTarget& target,
                           const SceneRenderState& scene,
                           const FontAtlasDesc& fontAtlas,
                           const UiRenderList& uiList) {
    if (!impl_ || !impl_->initialized) return;

    impl_->EnsureTargetSetup(target);
    impl_->UpdateFontAtlasIfNeeded(fontAtlas);
    impl_->ResetGlStateCache();

    const float timeSec = std::chrono::duration<float>(
        std::chrono::steady_clock::now() - impl_->startTime).count();

    const PresetVisualTokens tokens = GetPresetTokens(scene.visualPreset);

    // Atualiza ScenePresetUBO (binding 1)
    ScenePresetUboData sceneUboData{};
    sceneUboData.uViewProj[0] = target.viewProj[0];
    sceneUboData.uViewProj[1] = target.viewProj[1];
    sceneUboData.uEyePos[0] = {target.eyePosStage[0].x, target.eyePosStage[0].y, target.eyePosStage[0].z, 1.0f};
    sceneUboData.uEyePos[1] = {target.eyePosStage[1].x, target.eyePosStage[1].y, target.eyePosStage[1].z, 1.0f};
    const Vec3 lDir = tokens.lightDir;
    sceneUboData.uLightDir = {lDir.x, lDir.y, lDir.z, 0.0f};
    sceneUboData.uPresetParams = {
        static_cast<float>(scene.visualPreset),
        timeSec,
        tokens.hatchStrength,
        tokens.outlineScale
    };
    sceneUboData.uShadowTint = tokens.shadowTint;
    sceneUboData.uInkColor = tokens.inkColor;
    sceneUboData.uSelectiveFlags = {
        tokens.mangaBWMode,
        scene.speedLinesIntensity,
        scene.tableHeight,
        scene.matchPointDrama ? 1.0f : 0.0f
    };

    glBindBuffer(GL_UNIFORM_BUFFER, impl_->sceneUbo);
    glBufferData(GL_UNIFORM_BUFFER, sizeof(ScenePresetUboData), &sceneUboData, GL_STREAM_DRAW);
    glBindBufferBase(GL_UNIFORM_BUFFER, 1, impl_->sceneUbo);

    // Orphaning do buffer dinamico de ObjectUBO para evitar stalls na Adreno 650
    glBindBuffer(GL_UNIFORM_BUFFER, impl_->objUbo);
    glBufferData(GL_UNIFORM_BUFFER,
                 static_cast<GLsizeiptr>(Impl::kMaxObjSlots * impl_->objUboStride),
                 nullptr, GL_STREAM_DRAW);

    glViewport(0, 0, static_cast<GLsizei>(target.width), static_cast<GLsizei>(target.height));
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

    const GLenum depthAttachment = GL_DEPTH_ATTACHMENT;

    if (target.isMultiview && target.glColorTexArray != 0) {
        if (!impl_->mvShaders.compiled && !impl_->mvCompileAttempted) {
            impl_->mvCompileAttempted = true;
            CompileShaderSet(impl_->mvShaders, true);
        }
        if (impl_->mvShaders.compiled) {
            const GLuint fbo = impl_->GetOrCreateFbo(
                target.glColorTexArray, 0, true, target.msaaSamples);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
            impl_->nextObjSlot = 0;
            impl_->RenderScenePass(impl_->mvShaders, target, scene, uiList, tokens, timeSec, 0);
            glInvalidateFramebuffer(GL_DRAW_FRAMEBUFFER, 1, &depthAttachment);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
            return;
        }
    }

    // Fallback 2-Pass (ou se target.isMultiview == false)
    if (!impl_->spShaders.compiled) {
        if (!CompileShaderSet(impl_->spShaders, false)) {
            return;
        }
    }

    impl_->nextObjSlot = 0;
    for (uint8_t eye = 0; eye < 2; ++eye) {
        const GLuint colorTex = target.isMultiview ? target.glColorTexArray : target.glColorTexEye[eye];
        if (!colorTex) continue;
        // Se o swapchain e um array multiview mas os shaders multiview falharam, renderiza por camada.
        const GLuint fbo = impl_->GetOrCreateFbo(colorTex, eye, false, target.msaaSamples,
                                                 target.isMultiview);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
        impl_->RenderScenePass(impl_->spShaders, target, scene, uiList, tokens, timeSec, eye);
        glInvalidateFramebuffer(GL_DRAW_FRAMEBUFFER, 1, &depthAttachment);
    }
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
}

} // namespace hpp
