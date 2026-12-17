#include "MeshBuilder.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace hpp {
namespace MeshBuilder {

namespace {

void AppendTransformedMesh(MeshData& dst, const MeshData& src,
                         const Vec3& offset, const Quat& rot,
                         const Vec3& scale, float jointIdx) {
    const uint16_t baseVertex = static_cast<uint16_t>(dst.vertices.size());
    const Mat4 xform = Mat4::TRS(offset, rot, scale);

    dst.vertices.reserve(dst.vertices.size() + src.vertices.size());
    for (const Vertex& v : src.vertices) {
        Vertex out = v;
        // Posicao transformada
        out.pos = {
            xform.m[0] * v.pos.x + xform.m[4] * v.pos.y + xform.m[8]  * v.pos.z + xform.m[12],
            xform.m[1] * v.pos.x + xform.m[5] * v.pos.y + xform.m[9]  * v.pos.z + xform.m[13],
            xform.m[2] * v.pos.x + xform.m[6] * v.pos.y + xform.m[10] * v.pos.z + xform.m[14]
        };
        // Normal rotacionada (compensando escala nao-uniforme com inverso)
        Vec3 sn{
            v.normal.x / (std::abs(scale.x) > 1e-5f ? scale.x : 1.0f),
            v.normal.y / (std::abs(scale.y) > 1e-5f ? scale.y : 1.0f),
            v.normal.z / (std::abs(scale.z) > 1e-5f ? scale.z : 1.0f)
        };
        out.normal = Normalized(rot.RotateVec(sn));
        out.smoothNormal = out.normal;
        out.jointIdx = jointIdx;
        dst.vertices.push_back(out);
    }

    dst.indices.reserve(dst.indices.size() + src.indices.size());
    for (uint16_t idx : src.indices) {
        dst.indices.push_back(static_cast<uint16_t>(baseVertex + idx));
    }
}

void AppendQuad(MeshData& m, const Vec3& p0, const Vec3& p1, const Vec3& p2, const Vec3& p3,
                const Vec3& normal, const Vec4& color,
                const Vec2& uv0 = {0.0f, 0.0f}, const Vec2& uv1 = {1.0f, 0.0f},
                const Vec2& uv2 = {1.0f, 1.0f}, const Vec2& uv3 = {0.0f, 1.0f},
                float jointIdx = -1.0f) {
    const uint16_t base = static_cast<uint16_t>(m.vertices.size());
    m.vertices.push_back({p0, normal, uv0, color, normal, jointIdx});
    m.vertices.push_back({p1, normal, uv1, color, normal, jointIdx});
    m.vertices.push_back({p2, normal, uv2, color, normal, jointIdx});
    m.vertices.push_back({p3, normal, uv3, color, normal, jointIdx});

    m.indices.push_back(base + 0);
    m.indices.push_back(base + 1);
    m.indices.push_back(base + 2);
    m.indices.push_back(base + 0);
    m.indices.push_back(base + 2);
    m.indices.push_back(base + 3);
}

void AppendBoxPart(MeshData& dst, const Vec3& center, const Vec3& halfExtents,
                   const Vec4& color, float jointIdx,
                   const Quat& rot = Quat::Identity()) {
    MeshData box = CreateBox(halfExtents, color);
    AppendTransformedMesh(dst, box, center, rot, {1.0f, 1.0f, 1.0f}, jointIdx);
}

void AppendCylinderPart(MeshData& dst, const Vec3& center, float radius, float height,
                        int segments, const Vec4& color, float jointIdx,
                        const Quat& rot = Quat::Identity()) {
    MeshData cyl = CreateCylinder(radius, height, segments, color, true);
    AppendTransformedMesh(dst, cyl, center, rot, {1.0f, 1.0f, 1.0f}, jointIdx);
}

void AppendConePart(MeshData& dst, const Vec3& baseCenter, float radius, float height,
                    int segments, const Vec4& color, float jointIdx,
                    const Quat& rot = Quat::Identity()) {
    MeshData cone;
    const int seg = std::max(5, segments);
    const Vec3 tip{0.0f, height, 0.0f};
    for (int i = 0; i < seg; ++i) {
        const float a0 = (2.0f * kPi * static_cast<float>(i)) / static_cast<float>(seg);
        const float a1 = (2.0f * kPi * static_cast<float>(i + 1)) / static_cast<float>(seg);
        const Vec3 p0{std::cos(a0) * radius, 0.0f, std::sin(a0) * radius};
        const Vec3 p1{std::cos(a1) * radius, 0.0f, std::sin(a1) * radius};
        // Winding CCW olhando de fora
        const Vec3 n = Normalized(Cross(p0 - tip, p1 - tip));
        const uint16_t b = static_cast<uint16_t>(cone.vertices.size());
        cone.vertices.push_back({tip, n, {0.5f, 1.0f}, color, n, -1.0f});
        cone.vertices.push_back({p1,  n, {1.0f, 0.0f}, color, n, -1.0f});
        cone.vertices.push_back({p0,  n, {0.0f, 0.0f}, color, n, -1.0f});
        cone.indices.push_back(b + 0);
        cone.indices.push_back(b + 1);
        cone.indices.push_back(b + 2);
    }
    AppendTransformedMesh(dst, cone, baseCenter, rot, {1.0f, 1.0f, 1.0f}, jointIdx);
}

struct SpatialKey {
    int32_t x, y, z, j;
    uint32_t vertIdx;
};

} // namespace

void ComputeSmoothNormals(MeshData& mesh) {
    const size_t n = mesh.vertices.size();
    if (n == 0) return;

    std::vector<SpatialKey> keys;
    keys.reserve(n);
    constexpr float kQuant = 10000.0f; // 0.1 mm
    for (size_t i = 0; i < n; ++i) {
        const Vertex& v = mesh.vertices[i];
        keys.push_back({
            static_cast<int32_t>(std::lround(v.pos.x * kQuant)),
            static_cast<int32_t>(std::lround(v.pos.y * kQuant)),
            static_cast<int32_t>(std::lround(v.pos.z * kQuant)),
            static_cast<int32_t>(std::lround(v.jointIdx)),
            static_cast<uint32_t>(i)
        });
    }

    std::sort(keys.begin(), keys.end(), [](const SpatialKey& a, const SpatialKey& b) {
        if (a.j != b.j) return a.j < b.j;
        if (a.x != b.x) return a.x < b.x;
        if (a.y != b.y) return a.y < b.y;
        return a.z < b.z;
    });

    size_t start = 0;
    while (start < keys.size()) {
        size_t end = start + 1;
        Vec3 accum = mesh.vertices[keys[start].vertIdx].normal;
        while (end < keys.size() &&
               keys[end].j == keys[start].j &&
               keys[end].x == keys[start].x &&
               keys[end].y == keys[start].y &&
               keys[end].z == keys[start].z) {
            accum += mesh.vertices[keys[end].vertIdx].normal;
            ++end;
        }
        const Vec3 smooth = Normalized(accum, mesh.vertices[keys[start].vertIdx].normal);
        for (size_t k = start; k < end; ++k) {
            mesh.vertices[keys[k].vertIdx].smoothNormal = smooth;
        }
        start = end;
    }
}

MeshData CreateBox(Vec3 halfExtents, Vec4 color) {
    MeshData m;
    const float hx = halfExtents.x;
    const float hy = halfExtents.y;
    const float hz = halfExtents.z;

    m.vertices.reserve(24);
    m.indices.reserve(36);

    // +Z (frente)
    AppendQuad(m, {-hx, -hy, hz}, {hx, -hy, hz}, {hx, hy, hz}, {-hx, hy, hz},
               {0.0f, 0.0f, 1.0f}, color);
    // -Z (tras)
    AppendQuad(m, {hx, -hy, -hz}, {-hx, -hy, -hz}, {-hx, hy, -hz}, {hx, hy, -hz},
               {0.0f, 0.0f, -1.0f}, color);
    // +X (direita)
    AppendQuad(m, {hx, -hy, hz}, {hx, -hy, -hz}, {hx, hy, -hz}, {hx, hy, hz},
               {1.0f, 0.0f, 0.0f}, color);
    // -X (esquerda)
    AppendQuad(m, {-hx, -hy, -hz}, {-hx, -hy, hz}, {-hx, hy, hz}, {-hx, hy, -hz},
               {-1.0f, 0.0f, 0.0f}, color);
    // +Y (topo)
    AppendQuad(m, {-hx, hy, hz}, {hx, hy, hz}, {hx, hy, -hz}, {-hx, hy, -hz},
               {0.0f, 1.0f, 0.0f}, color);
    // -Y (base)
    AppendQuad(m, {-hx, -hy, -hz}, {hx, -hy, -hz}, {hx, -hy, hz}, {-hx, -hy, hz},
               {0.0f, -1.0f, 0.0f}, color);

    ComputeSmoothNormals(m);
    return m;
}

MeshData CreateSphere(float radius, int slices, int stacks, Vec4 color) {
    MeshData m;
    const int sl = std::max(8, slices);
    const int st = std::max(6, stacks);

    m.vertices.reserve(static_cast<size_t>((st + 1) * (sl + 1)));
    m.indices.reserve(static_cast<size_t>(st * sl * 6));

    for (int i = 0; i <= st; ++i) {
        const float v = static_cast<float>(i) / static_cast<float>(st);
        const float phi = v * kPi;
        const float sinPhi = std::sin(phi);
        const float cosPhi = std::cos(phi);

        for (int j = 0; j <= sl; ++j) {
            const float u = static_cast<float>(j) / static_cast<float>(sl);
            const float theta = u * 2.0f * kPi;
            const Vec3 n{sinPhi * std::cos(theta), cosPhi, sinPhi * std::sin(theta)};
            const Vec3 p = n * radius;
            m.vertices.push_back({p, n, {u, v}, color, n, -1.0f});
        }
    }

    for (int i = 0; i < st; ++i) {
        for (int j = 0; j < sl; ++j) {
            const uint16_t a = static_cast<uint16_t>(i * (sl + 1) + j);
            const uint16_t b = static_cast<uint16_t>(a + sl + 1);
            const uint16_t c = static_cast<uint16_t>(a + 1);
            const uint16_t d = static_cast<uint16_t>(b + 1);

            m.indices.push_back(a);
            m.indices.push_back(c);
            m.indices.push_back(b);

            m.indices.push_back(c);
            m.indices.push_back(d);
            m.indices.push_back(b);
        }
    }

    return m;
}

MeshData CreateCylinder(float radius, float height, int segments, Vec4 color, bool capped) {
    MeshData m;
    const int seg = std::max(6, segments);
    const float hy = height * 0.5f;

    // Lateral
    for (int i = 0; i <= seg; ++i) {
        const float u = static_cast<float>(i) / static_cast<float>(seg);
        const float a = u * 2.0f * kPi;
        const float ca = std::cos(a);
        const float sa = std::sin(a);
        const Vec3 n{ca, 0.0f, sa};
        m.vertices.push_back({{ca * radius, -hy, sa * radius}, n, {u, 0.0f}, color, n, -1.0f});
        m.vertices.push_back({{ca * radius,  hy, sa * radius}, n, {u, 1.0f}, color, n, -1.0f});
    }

    for (int i = 0; i < seg; ++i) {
        const uint16_t i0 = static_cast<uint16_t>(i * 2);
        const uint16_t i1 = static_cast<uint16_t>(i0 + 1);
        const uint16_t i2 = static_cast<uint16_t>(i0 + 2);
        const uint16_t i3 = static_cast<uint16_t>(i0 + 3);

        m.indices.push_back(i0);
        m.indices.push_back(i1);
        m.indices.push_back(i2);

        m.indices.push_back(i2);
        m.indices.push_back(i1);
        m.indices.push_back(i3);
    }

    if (capped) {
        // Tampa superior (+Y)
        const uint16_t topCenter = static_cast<uint16_t>(m.vertices.size());
        m.vertices.push_back({{0.0f, hy, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.5f, 0.5f}, color, {0.0f, 1.0f, 0.0f}, -1.0f});
        for (int i = 0; i <= seg; ++i) {
            const float a = (static_cast<float>(i) / static_cast<float>(seg)) * 2.0f * kPi;
            const float ca = std::cos(a);
            const float sa = std::sin(a);
            m.vertices.push_back({{ca * radius, hy, sa * radius}, {0.0f, 1.0f, 0.0f},
                                  {0.5f + 0.5f * ca, 0.5f + 0.5f * sa}, color, {0.0f, 1.0f, 0.0f}, -1.0f});
        }
        for (int i = 0; i < seg; ++i) {
            m.indices.push_back(topCenter);
            m.indices.push_back(static_cast<uint16_t>(topCenter + 1 + i + 1));
            m.indices.push_back(static_cast<uint16_t>(topCenter + 1 + i));
        }

        // Tampa inferior (-Y)
        const uint16_t botCenter = static_cast<uint16_t>(m.vertices.size());
        m.vertices.push_back({{0.0f, -hy, 0.0f}, {0.0f, -1.0f, 0.0f}, {0.5f, 0.5f}, color, {0.0f, -1.0f, 0.0f}, -1.0f});
        for (int i = 0; i <= seg; ++i) {
            const float a = (static_cast<float>(i) / static_cast<float>(seg)) * 2.0f * kPi;
            const float ca = std::cos(a);
            const float sa = std::sin(a);
            m.vertices.push_back({{ca * radius, -hy, sa * radius}, {0.0f, -1.0f, 0.0f},
                                  {0.5f + 0.5f * ca, 0.5f + 0.5f * sa}, color, {0.0f, -1.0f, 0.0f}, -1.0f});
        }
        for (int i = 0; i < seg; ++i) {
            m.indices.push_back(botCenter);
            m.indices.push_back(static_cast<uint16_t>(botCenter + 1 + i));
            m.indices.push_back(static_cast<uint16_t>(botCenter + 1 + i + 1));
        }
    }

    ComputeSmoothNormals(m);
    return m;
}

MeshData CreatePaddleBlade(float rx, float ry, float halfThick,
                           Vec4 forehandColor, Vec4 backhandColor, Vec4 edgeColor) {
    MeshData m;
    constexpr int kSeg = 28;

    // Face Forehand (+Z)
    const uint16_t fhCenter = static_cast<uint16_t>(m.vertices.size());
    m.vertices.push_back({{0.0f, 0.0f, halfThick}, {0.0f, 0.0f, 1.0f}, {0.5f, 0.5f},
                          forehandColor, {0.0f, 0.0f, 1.0f}, -1.0f});
    for (int i = 0; i <= kSeg; ++i) {
        const float a = (static_cast<float>(i) / static_cast<float>(kSeg)) * 2.0f * kPi;
        const float ca = std::cos(a);
        const float sa = std::sin(a);
        m.vertices.push_back({{ca * rx, sa * ry, halfThick}, {0.0f, 0.0f, 1.0f},
                              {0.5f + 0.5f * ca, 0.5f + 0.5f * sa}, forehandColor, {0.0f, 0.0f, 1.0f}, -1.0f});
    }
    for (int i = 0; i < kSeg; ++i) {
        m.indices.push_back(fhCenter);
        m.indices.push_back(static_cast<uint16_t>(fhCenter + 1 + i));
        m.indices.push_back(static_cast<uint16_t>(fhCenter + 1 + i + 1));
    }

    // Face Backhand (-Z)
    const uint16_t bhCenter = static_cast<uint16_t>(m.vertices.size());
    m.vertices.push_back({{0.0f, 0.0f, -halfThick}, {0.0f, 0.0f, -1.0f}, {0.5f, 0.5f},
                          backhandColor, {0.0f, 0.0f, -1.0f}, -1.0f});
    for (int i = 0; i <= kSeg; ++i) {
        const float a = (static_cast<float>(i) / static_cast<float>(kSeg)) * 2.0f * kPi;
        const float ca = std::cos(a);
        const float sa = std::sin(a);
        m.vertices.push_back({{ca * rx, sa * ry, -halfThick}, {0.0f, 0.0f, -1.0f},
                              {0.5f + 0.5f * ca, 0.5f + 0.5f * sa}, backhandColor, {0.0f, 0.0f, -1.0f}, -1.0f});
    }
    for (int i = 0; i < kSeg; ++i) {
        m.indices.push_back(bhCenter);
        m.indices.push_back(static_cast<uint16_t>(bhCenter + 1 + i + 1));
        m.indices.push_back(static_cast<uint16_t>(bhCenter + 1 + i));
    }

    // Borda lateral da madeira (edgeColor)
    const uint16_t edgeBase = static_cast<uint16_t>(m.vertices.size());
    for (int i = 0; i <= kSeg; ++i) {
        const float u = static_cast<float>(i) / static_cast<float>(kSeg);
        const float a = u * 2.0f * kPi;
        const float ca = std::cos(a);
        const float sa = std::sin(a);
        const Vec3 n = Normalized({ca / rx, sa / ry, 0.0f});
        m.vertices.push_back({{ca * rx, sa * ry, -halfThick}, n, {u, 0.0f}, edgeColor, n, -1.0f});
        m.vertices.push_back({{ca * rx, sa * ry,  halfThick}, n, {u, 1.0f}, edgeColor, n, -1.0f});
    }
    for (int i = 0; i < kSeg; ++i) {
        const uint16_t i0 = static_cast<uint16_t>(edgeBase + i * 2);
        const uint16_t i1 = static_cast<uint16_t>(i0 + 1);
        const uint16_t i2 = static_cast<uint16_t>(i0 + 2);
        const uint16_t i3 = static_cast<uint16_t>(i0 + 3);
        m.indices.push_back(i0);
        m.indices.push_back(i2);
        m.indices.push_back(i1);
        m.indices.push_back(i2);
        m.indices.push_back(i3);
        m.indices.push_back(i1);
    }

    ComputeSmoothNormals(m);
    return m;
}

MeshData CreatePaddleHandle() {
    MeshData m;
    const Vec4 woodLight{0.84f, 0.67f, 0.44f, 1.0f};
    const Vec4 woodStripe{0.32f, 0.19f, 0.11f, 1.0f};

    // Cabo flared anatomico eliptico de 8 segmentos e 3 secoes (64 tris < 120 tris)
    struct HandleRing {
        float y;
        float rx;
        float rz;
    };
    constexpr int kSeg = 8;
    constexpr int kRings = 4; // 3 secoes entre 4 aneis
    constexpr HandleRing kProfile[kRings] = {
        {-0.058f, 0.0145f, 0.0105f}, // Pescoço junto a lamina
        {-0.092f, 0.0135f, 0.0100f}, // Cintura anatomica
        {-0.132f, 0.0165f, 0.0112f}, // Expansao inferior
        {-0.158f, 0.0205f, 0.0124f}  // Base flared (butt)
    };

    m.vertices.reserve(kRings * (kSeg + 1) + 2 * (kSeg + 2));
    m.indices.reserve(3 * kSeg * 6 + 2 * kSeg * 3);

    // Lateral continua (4 aneis x 9 vertices = 36 vertices)
    for (int r = 0; r < kRings; ++r) {
        const HandleRing& ring = kProfile[r];
        const float v = static_cast<float>(r) / static_cast<float>(kRings - 1);
        const int rPrev = std::max(0, r - 1);
        const int rNext = std::min(kRings - 1, r + 1);
        const float dy = kProfile[rNext].y - kProfile[rPrev].y;
        const float drx = (kProfile[rNext].rx - kProfile[rPrev].rx) / dy;
        const float drz = (kProfile[rNext].rz - kProfile[rPrev].rz) / dy;

        for (int i = 0; i <= kSeg; ++i) {
            const float u = static_cast<float>(i) / static_cast<float>(kSeg);
            const float a = u * 2.0f * kPi;
            const float ca = std::cos(a);
            const float sa = std::sin(a);
            const Vec3 pos{ca * ring.rx, ring.y, sa * ring.rz};
            const float radialSlope = -(ca * ca * (drx / ring.rx) + sa * sa * (drz / ring.rz));
            const Vec3 n = Normalized({ca / ring.rx, radialSlope, sa / ring.rz});
            const Vec4 col = (r == kRings - 1) ? woodStripe : woodLight;
            m.vertices.push_back({pos, n, {u, v}, col, n, -1.0f});
        }
    }

    const int stride = kSeg + 1;
    for (int r = 0; r < kRings - 1; ++r) {
        for (int i = 0; i < kSeg; ++i) {
            // Winding CCW olhando de fora (kProfile[r] esta acima de kProfile[r + 1])
            const uint16_t top0 = static_cast<uint16_t>(r * stride + i);
            const uint16_t top1 = static_cast<uint16_t>(top0 + 1);
            const uint16_t bot0 = static_cast<uint16_t>((r + 1) * stride + i);
            const uint16_t bot1 = static_cast<uint16_t>(bot0 + 1);

            m.indices.push_back(bot0);
            m.indices.push_back(top0);
            m.indices.push_back(bot1);

            m.indices.push_back(bot1);
            m.indices.push_back(top0);
            m.indices.push_back(top1);
        }
    }

    // Tampa superior (+Y, encaixe na lamina)
    const HandleRing& topRing = kProfile[0];
    const uint16_t topCenter = static_cast<uint16_t>(m.vertices.size());
    m.vertices.push_back({{0.0f, topRing.y, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.5f, 0.5f}, woodLight, {0.0f, 1.0f, 0.0f}, -1.0f});
    for (int i = 0; i <= kSeg; ++i) {
        const float a = (static_cast<float>(i) / static_cast<float>(kSeg)) * 2.0f * kPi;
        const float ca = std::cos(a);
        const float sa = std::sin(a);
        m.vertices.push_back({{ca * topRing.rx, topRing.y, sa * topRing.rz}, {0.0f, 1.0f, 0.0f},
                              {0.5f + 0.5f * ca, 0.5f + 0.5f * sa}, woodLight, {0.0f, 1.0f, 0.0f}, -1.0f});
    }
    for (int i = 0; i < kSeg; ++i) {
        m.indices.push_back(topCenter);
        m.indices.push_back(static_cast<uint16_t>(topCenter + 1 + i + 1));
        m.indices.push_back(static_cast<uint16_t>(topCenter + 1 + i));
    }

    // Tampa inferior (-Y, butt cap com detalhe em madeira escura)
    const HandleRing& botRing = kProfile[kRings - 1];
    const uint16_t botCenter = static_cast<uint16_t>(m.vertices.size());
    m.vertices.push_back({{0.0f, botRing.y, 0.0f}, {0.0f, -1.0f, 0.0f}, {0.5f, 0.5f}, woodStripe, {0.0f, -1.0f, 0.0f}, -1.0f});
    for (int i = 0; i <= kSeg; ++i) {
        const float a = (static_cast<float>(i) / static_cast<float>(kSeg)) * 2.0f * kPi;
        const float ca = std::cos(a);
        const float sa = std::sin(a);
        m.vertices.push_back({{ca * botRing.rx, botRing.y, sa * botRing.rz}, {0.0f, -1.0f, 0.0f},
                              {0.5f + 0.5f * ca, 0.5f + 0.5f * sa}, woodStripe, {0.0f, -1.0f, 0.0f}, -1.0f});
    }
    for (int i = 0; i < kSeg; ++i) {
        m.indices.push_back(botCenter);
        m.indices.push_back(static_cast<uint16_t>(botCenter + 1 + i));
        m.indices.push_back(static_cast<uint16_t>(botCenter + 1 + i + 1));
    }

    ComputeSmoothNormals(m);
    return m;
}

MeshData CreateTableTop(float halfW, float halfL, float thickness) {
    MeshData m;
    // Tampo superior em Y = 0 com UVs 0..1 para linhas procedurais ITTF
    const Vec4 topColor{1.0f, 1.0f, 1.0f, 1.0f}; // Cor multiplicada no Renderer / shader
    const Vec4 sideColor{0.08f, 0.11f, 0.16f, 1.0f};

    AppendQuad(m,
               {-halfW, 0.0f,  halfL},
               { halfW, 0.0f,  halfL},
               { halfW, 0.0f, -halfL},
               {-halfW, 0.0f, -halfL},
               {0.0f, 1.0f, 0.0f}, topColor,
               {0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f});

    // Face inferior
    AppendQuad(m,
               {-halfW, -thickness, -halfL},
               { halfW, -thickness, -halfL},
               { halfW, -thickness,  halfL},
               {-halfW, -thickness,  halfL},
               {0.0f, -1.0f, 0.0f}, sideColor);

    // 4 laterais
    AppendQuad(m, {-halfW, -thickness,  halfL}, { halfW, -thickness,  halfL},
               { halfW, 0.0f,  halfL}, {-halfW, 0.0f,  halfL}, {0.0f, 0.0f, 1.0f}, sideColor);
    AppendQuad(m, { halfW, -thickness, -halfL}, {-halfW, -thickness, -halfL},
               {-halfW, 0.0f, -halfL}, { halfW, 0.0f, -halfL}, {0.0f, 0.0f, -1.0f}, sideColor);
    AppendQuad(m, { halfW, -thickness,  halfL}, { halfW, -thickness, -halfL},
               { halfW, 0.0f, -halfL}, { halfW, 0.0f,  halfL}, {1.0f, 0.0f, 0.0f}, sideColor);
    AppendQuad(m, {-halfW, -thickness, -halfL}, {-halfW, -thickness,  halfL},
               {-halfW, 0.0f,  halfL}, {-halfW, 0.0f, -halfL}, {-1.0f, 0.0f, 0.0f}, sideColor);

    ComputeSmoothNormals(m);
    return m;
}

MeshData CreateNetMesh(float halfW, float height) {
    MeshData m;
    const Vec4 white{1.0f, 1.0f, 1.0f, 1.0f};
    // Quad vertical em Z = 0, Y in [0, height]
    AppendQuad(m,
               {-halfW, 0.0f, 0.0f},
               { halfW, 0.0f, 0.0f},
               { halfW, height, 0.0f},
               {-halfW, height, 0.0f},
               {0.0f, 0.0f, 1.0f}, white,
               {0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f});
    return m;
}

MeshData CreateDojoFloor(float halfExtent) {
    MeshData m;
    const Vec4 baseWhite{1.0f, 1.0f, 1.0f, 1.0f};
    AppendQuad(m,
               {-halfExtent, 0.0f,  halfExtent},
               { halfExtent, 0.0f,  halfExtent},
               { halfExtent, 0.0f, -halfExtent},
               {-halfExtent, 0.0f, -halfExtent},
               {0.0f, 1.0f, 0.0f}, baseWhite,
               {0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f});
    return m;
}

MeshData CreateArenaDojo() {
    MeshData m;
    // Tamura Dojo estilizado em Table Space (centro da mesa em 0, 0, 0)
    constexpr float kHalfX = 4.8f;
    constexpr float kFrontZ = 4.6f;
    constexpr float kBackZ = -5.6f;
    constexpr float kHeight = 4.6f;

    const Vec4 wallCol{0.92f, 0.89f, 0.84f, 1.0f};     // Tingido por preset
    const Vec4 backContrastCol{0.26f, 0.30f, 0.38f, 1.0f}; // Faixa de contraste p/ bola branca!
    const Vec4 beamWood{0.46f, 0.27f, 0.14f, 1.0f};
    const Vec4 benchWood{0.62f, 0.39f, 0.21f, 1.0f};
    const Vec4 lampCol{0.98f, 0.94f, 0.82f, 1.0f};

    // Parede traseira (atras do oponente, -Z): quad superior claro + painel de contraste medio na zona da bola
    AppendQuad(m,
               {-kHalfX, 0.0f, kBackZ},
               { kHalfX, 0.0f, kBackZ},
               { kHalfX, 2.35f, kBackZ},
               {-kHalfX, 2.35f, kBackZ},
               {0.0f, 0.0f, 1.0f}, backContrastCol);
    AppendQuad(m,
               {-kHalfX, 2.35f, kBackZ},
               { kHalfX, 2.35f, kBackZ},
               { kHalfX, kHeight, kBackZ},
               {-kHalfX, kHeight, kBackZ},
               {0.0f, 0.0f, 1.0f}, wallCol);

    // Parede atras do jogador (+Z)
    AppendQuad(m,
               { kHalfX, 0.0f, kFrontZ},
               {-kHalfX, 0.0f, kFrontZ},
               {-kHalfX, kHeight, kFrontZ},
               { kHalfX, kHeight, kFrontZ},
               {0.0f, 0.0f, -1.0f}, wallCol);

    // Parede esquerda (-X) e direita (+X)
    AppendQuad(m,
               {-kHalfX, 0.0f, kFrontZ},
               {-kHalfX, 0.0f, kBackZ},
               {-kHalfX, kHeight, kBackZ},
               {-kHalfX, kHeight, kFrontZ},
               {1.0f, 0.0f, 0.0f}, wallCol);
    AppendQuad(m,
               { kHalfX, 0.0f, kBackZ},
               { kHalfX, 0.0f, kFrontZ},
               { kHalfX, kHeight, kFrontZ},
               { kHalfX, kHeight, kBackZ},
               {-1.0f, 0.0f, 0.0f}, wallCol);

    // Teto escuro discreto
    AppendQuad(m,
               {-kHalfX, kHeight, kBackZ},
               { kHalfX, kHeight, kBackZ},
               { kHalfX, kHeight, kFrontZ},
               {-kHalfX, kHeight, kFrontZ},
               {0.0f, -1.0f, 0.0f}, {0.16f, 0.19f, 0.26f, 1.0f});

    // Pilares de madeira tradicionais nas paredes laterais
    for (float z : {-4.2f, -1.8f, 0.6f, 3.0f}) {
        AppendBoxPart(m, {-kHalfX + 0.09f, kHeight * 0.5f, z}, {0.09f, kHeight * 0.5f, 0.11f}, beamWood, -1.0f);
        AppendBoxPart(m, { kHalfX - 0.09f, kHeight * 0.5f, z}, {0.09f, kHeight * 0.5f, 0.11f}, beamWood, -1.0f);
        // Vigas transversais no teto
        AppendBoxPart(m, {0.0f, kHeight - 0.14f, z}, {kHalfX, 0.14f, 0.10f}, beamWood, -1.0f);
    }

    // Bancos baixos laterais do ginasio (Tamura Dojo)
    AppendBoxPart(m, {-3.4f, 0.22f, -0.5f}, {0.22f, 0.035f, 1.45f}, benchWood, -1.0f);
    AppendBoxPart(m, {-3.4f, 0.10f, -1.7f}, {0.18f, 0.10f, 0.06f}, beamWood, -1.0f);
    AppendBoxPart(m, {-3.4f, 0.10f,  0.7f}, {0.18f, 0.10f, 0.06f}, beamWood, -1.0f);

    AppendBoxPart(m, { 3.4f, 0.22f, -0.5f}, {0.22f, 0.035f, 1.45f}, benchWood, -1.0f);
    AppendBoxPart(m, { 3.4f, 0.10f, -1.7f}, {0.18f, 0.10f, 0.06f}, beamWood, -1.0f);
    AppendBoxPart(m, { 3.4f, 0.10f,  0.7f}, {0.18f, 0.10f, 0.06f}, beamWood, -1.0f);

    // Luminarias suspensas industriais acima da mesa
    for (float z : {-0.9f, 0.9f}) {
        AppendBoxPart(m, {0.0f, 3.35f, z}, {0.72f, 0.03f, 0.18f}, {0.18f, 0.20f, 0.25f, 1.0f}, -1.0f);
        AppendBoxPart(m, {0.0f, 3.31f, z}, {0.66f, 0.015f, 0.13f}, lampCol, -1.0f);
    }

    // Faixas/molduras de janelas altas no fundo
    for (float x : {-2.6f, 0.0f, 2.6f}) {
        AppendBoxPart(m, {x, 3.45f, kBackZ + 0.03f}, {0.85f, 0.48f, 0.03f}, lampCol, -1.0f);
    }

    ComputeSmoothNormals(m);
    return m;
}

MeshData CreateUnitQuad() {
    MeshData m;
    const Vec4 white{1.0f, 1.0f, 1.0f, 1.0f};
    AppendQuad(m,
               {-0.5f, -0.5f, 0.0f},
               { 0.5f, -0.5f, 0.0f},
               { 0.5f,  0.5f, 0.0f},
               {-0.5f,  0.5f, 0.0f},
               {0.0f, 0.0f, 1.0f}, white,
               {0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f});
    return m;
}

// ============================================================================
// Oponentes Estilizados (14 Ossos Rigidos, Masaaki Yuasa Low-Poly Faceted)
// ============================================================================
namespace {

struct OpponentPalette {
    Vec4 jersey;
    Vec4 trim;
    Vec4 pants;
    Vec4 skin;
    Vec4 hair;
    Vec4 shoes;
    float shoulderW;
    float heightScale;
};

OpponentPalette GetPalette(OpponentId id) {
    switch (id) {
    case OpponentId::Smile:
        return {
            {0.11f, 0.15f, 0.22f, 1.0f}, // Grafite azul-noite
            {0.89f, 0.91f, 0.94f, 1.0f}, // Gola/faixas brancas
            {0.08f, 0.10f, 0.15f, 1.0f},
            {0.86f, 0.88f, 0.92f, 1.0f}, // Pele palida fria
            {0.07f, 0.08f, 0.11f, 1.0f},
            {0.88f, 0.90f, 0.94f, 1.0f},
            0.20f, 1.00f
        };
    case OpponentId::Peco:
        return {
            {0.85f, 0.13f, 0.22f, 1.0f}, // Agasalho carmesim
            {0.96f, 0.96f, 0.96f, 1.0f}, // Golas brancas
            {0.10f, 0.11f, 0.16f, 1.0f},
            {0.93f, 0.78f, 0.68f, 1.0f},
            {0.10f, 0.09f, 0.11f, 1.0f},
            {0.88f, 0.18f, 0.25f, 1.0f},
            0.21f, 0.97f
        };
    case OpponentId::Dragon:
        return {
            {0.06f, 0.07f, 0.09f, 1.0f}, // Preto obsidiana
            {0.96f, 0.65f, 0.08f, 1.0f}, // Frisos dourados
            {0.05f, 0.06f, 0.08f, 1.0f},
            {0.88f, 0.75f, 0.65f, 1.0f},
            {0.08f, 0.09f, 0.11f, 1.0f},
            {0.12f, 0.12f, 0.14f, 1.0f},
            0.24f, 1.06f
        };
    case OpponentId::Kong:
    default:
        return {
            {0.04f, 0.42f, 0.31f, 1.0f}, // Verde jade
            {0.86f, 0.15f, 0.15f, 1.0f}, // Listras escarlates
            {0.08f, 0.11f, 0.14f, 1.0f},
            {0.92f, 0.79f, 0.68f, 1.0f},
            {0.09f, 0.08f, 0.09f, 1.0f},
            {0.88f, 0.88f, 0.90f, 1.0f},
            0.22f, 1.01f
        };
    }
}

} // namespace

MeshData CreateOpponentBody(OpponentId id) {
    MeshData m;
    const OpponentPalette p = GetPalette(id);
    const float sw = p.shoulderW;

    // 0: Pelvis / Quadril (local origin = centro do quadril)
    AppendBoxPart(m, {0.0f, 0.0f, 0.0f}, {0.14f, 0.075f, 0.095f}, p.pants, 0.0f);

    // 1: Cintura / Abdome (local origin = base da cintura)
    AppendBoxPart(m, {0.0f, 0.10f, 0.0f}, {0.135f, 0.11f, 0.09f}, p.jersey, 1.0f);

    // 2: Torax / Ombros (local origin = base do peito)
    AppendBoxPart(m, {0.0f, 0.13f, 0.0f}, {sw, 0.145f, 0.11f}, p.jersey, 2.0f);
    // Faixa nos ombros + gola anime
    AppendBoxPart(m, {0.0f, 0.255f, 0.0f}, {sw * 0.98f, 0.024f, 0.114f}, p.trim, 2.0f);
    AppendBoxPart(m, {0.0f, 0.295f, 0.0f}, {0.075f, 0.032f, 0.075f}, p.trim, 2.0f);

    // 3: Pescoco & Cabeca (local origin = base do pescoco)
    AppendCylinderPart(m, {0.0f, 0.035f, 0.0f}, 0.044f, 0.075f, 8, p.skin, 3.0f);
    // Cabeca estilizada levemente facetada (Yuasa)
    AppendBoxPart(m, {0.0f, 0.165f, 0.01f}, {0.088f, 0.105f, 0.096f}, p.skin, 3.0f);
    // Queixo angular
    AppendBoxPart(m, {0.0f, 0.078f, 0.022f}, {0.056f, 0.032f, 0.068f}, p.skin, 3.0f);

    // 4: Cabelo caracteristico por personagem (local origin = base do pescoco)
    if (id == OpponentId::Smile) {
        // Cabelo liso geometrico em blocos retos
        AppendBoxPart(m, {0.0f, 0.268f, 0.0f}, {0.098f, 0.038f, 0.108f}, p.hair, 4.0f);
        AppendBoxPart(m, {0.0f, 0.185f, -0.078f}, {0.096f, 0.095f, 0.034f}, p.hair, 4.0f);
        AppendBoxPart(m, {-0.084f, 0.21f, 0.01f}, {0.020f, 0.062f, 0.085f}, p.hair, 4.0f);
        AppendBoxPart(m, { 0.084f, 0.21f, 0.01f}, {0.020f, 0.062f, 0.085f}, p.hair, 4.0f);
        // Franja reta
        AppendBoxPart(m, {0.0f, 0.236f, 0.094f}, {0.086f, 0.026f, 0.024f}, p.hair, 4.0f);
    } else if (id == OpponentId::Peco) {
        // Cabelo espetado assimetrico do Peco (base + 7 cones radiais)
        AppendBoxPart(m, {0.0f, 0.258f, -0.01f}, {0.096f, 0.042f, 0.105f}, p.hair, 4.0f);
        AppendConePart(m, { 0.00f, 0.27f,  0.02f}, 0.042f, 0.125f, 6, p.hair, 4.0f, Quat::FromEulerYXZ(0.0f,  0.18f, -0.10f));
        AppendConePart(m, {-0.06f, 0.26f,  0.04f}, 0.038f, 0.115f, 6, p.hair, 4.0f, Quat::FromEulerYXZ(0.0f,  0.25f,  0.48f));
        AppendConePart(m, { 0.06f, 0.26f,  0.03f}, 0.038f, 0.110f, 6, p.hair, 4.0f, Quat::FromEulerYXZ(0.0f,  0.20f, -0.52f));
        AppendConePart(m, {-0.05f, 0.25f, -0.06f}, 0.040f, 0.115f, 6, p.hair, 4.0f, Quat::FromEulerYXZ(0.0f, -0.45f,  0.42f));
        AppendConePart(m, { 0.05f, 0.25f, -0.06f}, 0.040f, 0.115f, 6, p.hair, 4.0f, Quat::FromEulerYXZ(0.0f, -0.42f, -0.44f));
        AppendConePart(m, { 0.00f, 0.24f,  0.08f}, 0.030f, 0.085f, 5, p.hair, 4.0f, Quat::FromEulerYXZ(0.0f,  0.85f,  0.08f));
        AppendConePart(m, { 0.00f, 0.23f, -0.09f}, 0.042f, 0.105f, 6, p.hair, 4.0f, Quat::FromEulerYXZ(0.0f, -0.80f,  0.0f));
    } else if (id == OpponentId::Dragon) {
        // Corte militar afiado e imponente (Kazama)
        AppendBoxPart(m, {0.0f, 0.268f, -0.005f}, {0.092f, 0.036f, 0.102f}, p.hair, 4.0f);
        AppendBoxPart(m, {0.0f, 0.195f, -0.082f}, {0.088f, 0.075f, 0.025f}, p.hair, 4.0f);
    } else {
        // Kong: cabelo curto partido lateral em bloco limpo
        AppendBoxPart(m, {0.0f, 0.265f, 0.0f}, {0.096f, 0.040f, 0.105f}, p.hair, 4.0f);
        AppendBoxPart(m, {-0.03f, 0.252f, 0.085f}, {0.065f, 0.024f, 0.028f}, p.hair, 4.0f);
        AppendBoxPart(m, {0.0f, 0.185f, -0.078f}, {0.092f, 0.080f, 0.026f}, p.hair, 4.0f);
    }

    // 5: Braco Esquerdo superior (local origin = ombro esquerdo, desce -Y)
    AppendBoxPart(m, {0.0f, -0.13f, 0.0f}, {0.046f, 0.14f, 0.046f}, p.jersey, 5.0f);
    // 6: Antebraco Esquerdo + Mao (local origin = cotovelo esquerdo)
    AppendBoxPart(m, {0.0f, -0.11f, 0.0f}, {0.038f, 0.12f, 0.038f}, p.skin, 6.0f);
    AppendBoxPart(m, {0.0f, -0.24f, 0.0f}, {0.036f, 0.040f, 0.025f}, p.skin, 6.0f);

    // 7: Braco Direito superior (local origin = ombro direito, desce -Y)
    AppendBoxPart(m, {0.0f, -0.13f, 0.0f}, {0.048f, 0.14f, 0.048f}, p.jersey, 7.0f);
    // 8: Antebraco Direito + Mao (local origin = cotovelo direito)
    AppendBoxPart(m, {0.0f, -0.11f, 0.0f}, {0.040f, 0.12f, 0.040f}, p.skin, 8.0f);
    AppendBoxPart(m, {0.0f, -0.24f, 0.0f}, {0.038f, 0.042f, 0.028f}, p.skin, 8.0f);

    // 10: Perna Esquerda (local origin = quadril esquerdo, desce -Y)
    AppendBoxPart(m, {0.0f, -0.22f, 0.0f}, {0.068f, 0.22f, 0.068f}, p.pants, 10.0f);
    AppendBoxPart(m, {0.0f, -0.60f, 0.0f}, {0.056f, 0.20f, 0.056f}, p.pants, 10.0f);
    AppendBoxPart(m, {0.0f, -0.82f, 0.035f}, {0.060f, 0.040f, 0.105f}, p.shoes, 10.0f);

    // 11: Perna Direita (local origin = quadril direito, desce -Y)
    AppendBoxPart(m, {0.0f, -0.22f, 0.0f}, {0.068f, 0.22f, 0.068f}, p.pants, 11.0f);
    AppendBoxPart(m, {0.0f, -0.60f, 0.0f}, {0.056f, 0.20f, 0.056f}, p.pants, 11.0f);
    AppendBoxPart(m, {0.0f, -0.82f, 0.035f}, {0.060f, 0.040f, 0.105f}, p.shoes, 11.0f);

    ComputeSmoothNormals(m);
    return m;
}

MeshData CreateOpponentChestPlate(OpponentId id) {
    MeshData m;
    const OpponentPalette p = GetPalette(id);
    // Placa frontal do peito (joint 2) com UVs 0..1 para desenhar estrela SDF do Peco
    const float w = p.shoulderW * 0.62f;
    const float h = 0.115f;
    const float z = 0.113f;
    AppendQuad(m,
               {-w, 0.13f - h, z},
               { w, 0.13f - h, z},
               { w, 0.13f + h, z},
               {-w, 0.13f + h, z},
               {0.0f, 0.0f, 1.0f}, p.jersey,
               {0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f},
               2.0f);
    return m;
}

MeshData CreateOpponentEyesOrGlasses(OpponentId id) {
    MeshData m;
    const Vec4 white{1.0f, 1.0f, 1.0f, 1.0f};
    const float z = 0.108f;

    if (id == OpponentId::Smile) {
        // Oculos retangulares iconicos do Smile (joint 3, rosto voltado p/ +Z local)
        AppendQuad(m, {-0.068f, 0.160f, z}, {-0.012f, 0.160f, z},
                   {-0.012f, 0.200f, z}, {-0.068f, 0.200f, z},
                   {0.0f, 0.0f, 1.0f}, white, {0, 0}, {1, 0}, {1, 1}, {0, 1}, 3.0f);
        AppendQuad(m, {0.012f, 0.160f, z}, {0.068f, 0.160f, z},
                   {0.068f, 0.200f, z}, {0.012f, 0.200f, z},
                   {0.0f, 0.0f, 1.0f}, white, {0, 0}, {1, 0}, {1, 1}, {0, 1}, 3.0f);
        // Ponte dos oculos
        AppendQuad(m, {-0.014f, 0.178f, z}, {0.014f, 0.178f, z},
                   {0.014f, 0.188f, z}, {-0.014f, 0.188f, z},
                   {0.0f, 0.0f, 1.0f}, white, {0, 0}, {1, 0}, {1, 1}, {0, 1}, 3.0f);
    } else {
        // Olhos anime brilhantes (mais estreitos e incisivos no Dragon)
        const float h = (id == OpponentId::Dragon) ? 0.012f : 0.017f;
        AppendQuad(m, {-0.056f, 0.172f, z}, {-0.016f, 0.172f, z},
                   {-0.016f, 0.172f + h, z}, {-0.056f, 0.172f + h, z},
                   {0.0f, 0.0f, 1.0f}, white, {0, 0}, {1, 0}, {1, 1}, {0, 1}, 3.0f);
        AppendQuad(m, {0.016f, 0.172f, z}, {0.056f, 0.172f, z},
                   {0.056f, 0.172f + h, z}, {0.016f, 0.172f + h, z},
                   {0.0f, 0.0f, 1.0f}, white, {0, 0}, {1, 0}, {1, 1}, {0, 1}, 3.0f);
    }
    return m;
}

MeshData CreateOpponentAuraShell(OpponentId id) {
    MeshData m;
    const OpponentPalette p = GetPalette(id);
    const Vec4 white{1.0f, 1.0f, 1.0f, 1.0f};
    // Casca de energia ao redor do torso e ombros (joint 2) + laminas de aura ascendentes (joint 0)
    AppendBoxPart(m, {0.0f, 0.14f, 0.0f}, {p.shoulderW * 1.24f, 0.22f, 0.16f}, white, 2.0f);

    for (int i = 0; i < 6; ++i) {
        const float ang = (static_cast<float>(i) / 6.0f) * 2.0f * kPi;
        const float rx = std::cos(ang) * 0.30f;
        const float rz = std::sin(ang) * 0.22f;
        AppendConePart(m, {rx, -0.10f, rz}, 0.055f, 0.65f, 5, white, 0.0f,
                       Quat::FromEulerYXZ(ang, 0.12f, 0.0f));
    }
    return m;
}

} // namespace MeshBuilder
} // namespace hpp
