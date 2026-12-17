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
    // Ginasio Escolar Japonês ensolarado (estilo Ping Pong the Animation) em Table Space
    // Tudo batcheado na mesma malha para ZERO draw calls extras!
    constexpr float kHalfX = 4.5f;
    constexpr float kFrontZ = 4.6f;
    constexpr float kBackZ = -4.9f;
    constexpr float kHeight = 4.6f;
    constexpr float kWainscotY = 1.55f;
    constexpr float kShaderWainscotSplitY = 1.15f; // Limite de woodLower no shader (matType 6)

    // Cores compensadas para uBaseTint do preset YuasaInk (~0.835, 0.808, 0.753)
    const Vec4 plasterCream{1.00f, 0.97f, 0.89f, 1.0f};      // Reboco creme ensolarado (#EFE2C6)
    const Vec4 woodWainscotLow{1.00f, 0.96f, 0.88f, 1.0f};   // Abaixo de 1.15m (shader aplica 0.56,0.36,0.22)
    const Vec4 woodWainscotHigh{0.78f, 0.56f, 0.32f, 1.0f};  // Lambris mel/carvalho (#B57B42)
    const Vec4 woodTrimDark{0.44f, 0.28f, 0.16f, 1.0f};      // Rodape / moldura / caixilho (#5E3A1E)
    const Vec4 woodBeam{0.57f, 0.38f, 0.22f, 1.0f};          // Vigas do teto (#7A4E2A)
    const Vec4 woodFrame{0.50f, 0.32f, 0.18f, 1.0f};         // Moldura quadro negro/avisos (#6B4223)
    const Vec4 woodBenchTop{1.00f, 1.00f, 0.94f, 1.0f};      // Tampo dos bancos (#C48A4E sob woodLower)
    const Vec4 woodBenchLeg{0.72f, 0.66f, 0.58f, 1.0f};      // Pernas inclinadas dos bancos
    const Vec4 windowGlass{1.00f, 0.98f, 0.89f, 1.0f};       // Vidro luminoso creme-dourado (#FFF6D6)
    const Vec4 ceilingCol{0.93f, 0.88f, 0.77f, 1.0f};        // Teto claro ensolarado
    const Vec4 chalkboardGreen{0.145f, 0.400f, 0.305f, 1.0f}; // Quadro negro verde (#1E523A)
    const Vec4 chalkMarkCol{0.76f, 0.85f, 0.78f, 1.0f};      // Giz sutil no quadro
    const Vec4 corkCol{0.92f, 0.70f, 0.46f, 1.0f};           // Cortica quente
    const Vec4 paperCol{1.00f, 0.98f, 0.93f, 1.0f};          // Folhas fixadas no mural
    const Vec4 pinRed{0.92f, 0.24f, 0.24f, 1.0f};
    const Vec4 lockerMetal{0.68f, 0.80f, 0.89f, 1.0f};       // Armario azul-acinzentado claro
    const Vec4 lockerMetalLow{0.90f, 0.98f, 1.00f, 1.0f};
    const Vec4 lockerAccent{0.34f, 0.42f, 0.50f, 1.0f};

    auto appendTwoLayerWall = [&](const Vec3& a, const Vec3& b, const Vec3& normal) {
        const Vec3 aLow{a.x, kShaderWainscotSplitY, a.z};
        const Vec3 bLow{b.x, kShaderWainscotSplitY, b.z};
        const Vec3 aMid{a.x, kWainscotY, a.z};
        const Vec3 bMid{b.x, kWainscotY, b.z};
        const Vec3 aTop{a.x, kHeight, a.z};
        const Vec3 bTop{b.x, kHeight, b.z};

        AppendQuad(m, a, b, bLow, aLow, normal, woodWainscotLow);
        AppendQuad(m, aLow, bLow, bMid, aMid, normal, woodWainscotHigh);
        AppendQuad(m, aMid, bMid, bTop, aTop, normal, plasterCream);
    };

    // 1. Paredes em 2 camadas (lambris mel/carvalho 0..1.55m + reboco creme 1.55..4.6m)
    appendTwoLayerWall({-kHalfX, 0.0f, kBackZ},  { kHalfX, 0.0f, kBackZ},  { 0.0f, 0.0f,  1.0f}); // Fundo (-Z)
    appendTwoLayerWall({ kHalfX, 0.0f, kFrontZ}, {-kHalfX, 0.0f, kFrontZ}, { 0.0f, 0.0f, -1.0f}); // Tras jogador (+Z)
    appendTwoLayerWall({-kHalfX, 0.0f, kFrontZ}, {-kHalfX, 0.0f, kBackZ},  { 1.0f, 0.0f,  0.0f}); // Esquerda (-X)
    appendTwoLayerWall({ kHalfX, 0.0f, kBackZ},  { kHalfX, 0.0f, kFrontZ}, {-1.0f, 0.0f,  0.0f}); // Direita (+X)

    // Teto claro do ginasio
    AppendQuad(m,
               {-kHalfX, kHeight, kBackZ},
               { kHalfX, kHeight, kBackZ},
               { kHalfX, kHeight, kFrontZ},
               {-kHalfX, kHeight, kFrontZ},
               {0.0f, -1.0f, 0.0f}, ceilingCol);

    // 2. Rodapes e molduras horizontais do lambris (madeira escura #5E3A1E)
    const float roomLen = kFrontZ - kBackZ;
    const float roomCenterZ = 0.5f * (kFrontZ + kBackZ);
    // Rodape (y = 0..0.12m) e moldura superior do lambris (y = 1.55m)
    AppendBoxPart(m, {0.0f, 0.06f, kBackZ + 0.02f},  {kHalfX, 0.06f, 0.02f}, woodTrimDark, -1.0f);
    AppendBoxPart(m, {0.0f, 0.06f, kFrontZ - 0.02f}, {kHalfX, 0.06f, 0.02f}, woodTrimDark, -1.0f);
    AppendBoxPart(m, {-kHalfX + 0.02f, 0.06f, roomCenterZ}, {0.02f, 0.06f, roomLen * 0.5f}, woodTrimDark, -1.0f);
    AppendBoxPart(m, { kHalfX - 0.02f, 0.06f, roomCenterZ}, {0.02f, 0.06f, roomLen * 0.5f}, woodTrimDark, -1.0f);

    AppendBoxPart(m, {0.0f, kWainscotY, kBackZ + 0.028f},  {kHalfX, 0.036f, 0.028f}, woodTrimDark, -1.0f);
    AppendBoxPart(m, {0.0f, kWainscotY, kFrontZ - 0.028f}, {kHalfX, 0.036f, 0.028f}, woodTrimDark, -1.0f);
    AppendBoxPart(m, {-kHalfX + 0.028f, kWainscotY, roomCenterZ}, {0.028f, 0.036f, roomLen * 0.5f}, woodTrimDark, -1.0f);
    AppendBoxPart(m, { kHalfX - 0.028f, kWainscotY, roomCenterZ}, {0.028f, 0.036f, roomLen * 0.5f}, woodTrimDark, -1.0f);

    // Ripas verticais sutis nos lambris
    for (float x = -3.6f; x <= 3.61f; x += 1.2f) {
        AppendBoxPart(m, {x, 0.82f, kBackZ + 0.01f}, {0.03f, 0.68f, 0.01f}, woodWainscotLow, -1.0f);
    }

    // 3. Pilares verticais de madeira + Vigas/trelicas de madeira no teto (y = 4.2..4.6m)
    for (float z : {-4.65f, -1.65f, 1.35f, 4.35f}) {
        // Pilares esquerda e direita (parte inferior compensada + superior madeira escura)
        AppendBoxPart(m, {-kHalfX + 0.08f, 0.58f, z}, {0.08f, 0.58f, 0.10f}, woodBenchLeg, -1.0f);
        AppendBoxPart(m, {-kHalfX + 0.08f, 2.88f, z}, {0.08f, 1.72f, 0.10f}, woodTrimDark, -1.0f);
        AppendBoxPart(m, { kHalfX - 0.08f, 0.58f, z}, {0.08f, 0.58f, 0.10f}, woodBenchLeg, -1.0f);
        AppendBoxPart(m, { kHalfX - 0.08f, 2.88f, z}, {0.08f, 1.72f, 0.10f}, woodTrimDark, -1.0f);

        // Vigas transversais no teto (y = 4.22..4.58m)
        AppendBoxPart(m, {0.0f, 4.40f, z}, {kHalfX - 0.10f, 0.18f, 0.11f}, woodBeam, -1.0f);
        // Maos-francesas diagonais junto aos pilares
        AppendBoxPart(m, {-kHalfX + 0.38f, 4.02f, z}, {0.32f, 0.06f, 0.07f}, woodBeam, -1.0f,
                      Quat::FromEulerYXZ(0.0f, 0.0f, 0.72f));
        AppendBoxPart(m, { kHalfX - 0.38f, 4.02f, z}, {0.32f, 0.06f, 0.07f}, woodBeam, -1.0f,
                      Quat::FromEulerYXZ(0.0f, 0.0f, -0.72f));
    }
    // Pilares de madeira na parede do fundo (emoldurando quadro negro e mural)
    for (float x : {-4.40f, -2.18f, 1.45f, 4.40f}) {
        AppendBoxPart(m, {x, 0.58f, kBackZ + 0.07f}, {0.08f, 0.58f, 0.07f}, woodBenchLeg, -1.0f);
        AppendBoxPart(m, {x, 2.88f, kBackZ + 0.07f}, {0.08f, 1.72f, 0.07f}, woodTrimDark, -1.0f);
    }
    // Caibros longitudinais no teto (profundidade extra em VR)
    for (float x : {-2.25f, 0.0f, 2.25f}) {
        AppendBoxPart(m, {x, 4.49f, roomCenterZ}, {0.07f, 0.09f, roomLen * 0.49f}, woodBeam, -1.0f);
    }

    // 4. Janelas Escolares Grandes nas paredes esquerda (-4.5m) e direita (+4.5m)
    auto appendSchoolWindow = [&](float wallX, float signInward, float centerZ, float halfW) {
        const float winCenterY = 2.80f;
        const float halfH = 1.06f;
        const float glassX = wallX + signInward * 0.03f;
        const float frameX = wallX + signInward * 0.06f;

        // Vidro luminoso creme-dourado (#FFF6D6)
        AppendBoxPart(m, {glassX, winCenterY, centerZ}, {0.015f, halfH, halfW}, windowGlass, -1.0f);

        // Caixilho externo em madeira escura (#5E3A1E)
        AppendBoxPart(m, {frameX, winCenterY + halfH, centerZ}, {0.05f, 0.045f, halfW + 0.04f}, woodTrimDark, -1.0f);
        AppendBoxPart(m, {frameX, winCenterY - halfH, centerZ}, {0.06f, 0.050f, halfW + 0.05f}, woodTrimDark, -1.0f);
        AppendBoxPart(m, {frameX, winCenterY, centerZ - halfW}, {0.05f, halfH, 0.045f}, woodTrimDark, -1.0f);
        AppendBoxPart(m, {frameX, winCenterY, centerZ + halfW}, {0.05f, halfH, 0.045f}, woodTrimDark, -1.0f);

        // Grades / montantes horizontais (2) e verticais (2) estilo escola japonesa
        for (float dy : {-0.36f, 0.36f}) {
            AppendBoxPart(m, {frameX, winCenterY + dy, centerZ}, {0.032f, 0.024f, halfW - 0.02f}, woodTrimDark, -1.0f);
        }
        const float zStep = halfW * 0.34f;
        for (float dz : {-zStep, zStep}) {
            AppendBoxPart(m, {frameX, winCenterY, centerZ + dz}, {0.032f, halfH - 0.02f, 0.024f}, woodTrimDark, -1.0f);
        }
    };

    for (float z : {-3.15f, -0.15f, 2.85f}) {
        appendSchoolWindow(-kHalfX, 1.0f, z, 1.05f);
    }
    for (float z : {-3.15f, -0.15f}) {
        appendSchoolWindow(kHalfX, -1.0f, z, 1.05f);
    }
    // Na parede direita, janela menor no fundo + quadro de avisos de cortica ao lado
    appendSchoolWindow(kHalfX, -1.0f, 3.35f, 0.68f);

    // 5. Quadro Negro Escolar Verde (#1E523A) na parede do fundo (z = -4.9m)
    {
        constexpr float cbX = -0.36f;
        constexpr float cbY = 2.30f;
        constexpr float cbHalfW = 1.54f;
        constexpr float cbHalfH = 0.64f;
        const float cbZ = kBackZ + 0.04f;

        // Superficie verde
        AppendBoxPart(m, {cbX, cbY, cbZ}, {cbHalfW, cbHalfH, 0.015f}, chalkboardGreen, -1.0f);
        // Moldura em madeira (#6B4223)
        AppendBoxPart(m, {cbX, cbY + cbHalfH + 0.03f, cbZ + 0.015f}, {cbHalfW + 0.07f, 0.035f, 0.035f}, woodFrame, -1.0f);
        AppendBoxPart(m, {cbX, cbY - cbHalfH - 0.03f, cbZ + 0.045f}, {cbHalfW + 0.07f, 0.035f, 0.065f}, woodFrame, -1.0f); // Calha de giz
        AppendBoxPart(m, {cbX - cbHalfW - 0.035f, cbY, cbZ + 0.015f}, {0.035f, cbHalfH, 0.035f}, woodFrame, -1.0f);
        AppendBoxPart(m, {cbX + cbHalfW + 0.035f, cbY, cbZ + 0.015f}, {0.035f, cbHalfH, 0.035f}, woodFrame, -1.0f);

        // Giz & apagador na calha
        AppendBoxPart(m, {cbX - 0.45f, cbY - cbHalfH + 0.01f, cbZ + 0.08f}, {0.045f, 0.010f, 0.010f}, paperCol, -1.0f);
        AppendBoxPart(m, {cbX - 0.30f, cbY - cbHalfH + 0.01f, cbZ + 0.08f}, {0.038f, 0.010f, 0.010f}, {1.0f, 0.88f, 0.35f, 1.0f}, -1.0f);
        AppendBoxPart(m, {cbX + 0.25f, cbY - cbHalfH + 0.02f, cbZ + 0.08f}, {0.065f, 0.022f, 0.025f}, woodTrimDark, -1.0f);

        // Linhas sutis de giz no quadro (grade de torneio / placar)
        AppendBoxPart(m, {cbX - 0.72f, cbY + 0.28f, cbZ + 0.018f}, {0.42f, 0.008f, 0.004f}, chalkMarkCol, -1.0f);
        AppendBoxPart(m, {cbX - 0.72f, cbY + 0.10f, cbZ + 0.018f}, {0.34f, 0.008f, 0.004f}, chalkMarkCol, -1.0f);
        AppendBoxPart(m, {cbX + 0.65f, cbY + 0.12f, cbZ + 0.018f}, {0.38f, 0.008f, 0.004f}, chalkMarkCol, -1.0f);
        AppendBoxPart(m, {cbX + 0.65f, cbY - 0.06f, cbZ + 0.018f}, {0.008f, 0.26f, 0.004f}, chalkMarkCol, -1.0f);
    }

    // 6. Quadros de Avisos de Cortica (parede do fundo + lateral direita)
    auto appendNoticeBoardBack = [&](float cx, float cy, float hw, float hh) {
        const float bz = kBackZ + 0.035f;
        AppendBoxPart(m, {cx, cy, bz}, {hw, hh, 0.015f}, corkCol, -1.0f);
        AppendBoxPart(m, {cx, cy + hh + 0.025f, bz + 0.012f}, {hw + 0.05f, 0.025f, 0.025f}, woodFrame, -1.0f);
        AppendBoxPart(m, {cx, cy - hh - 0.025f, bz + 0.012f}, {hw + 0.05f, 0.025f, 0.025f}, woodFrame, -1.0f);
        AppendBoxPart(m, {cx - hw - 0.025f, cy, bz + 0.012f}, {0.025f, hh, 0.025f}, woodFrame, -1.0f);
        AppendBoxPart(m, {cx + hw + 0.025f, cy, bz + 0.012f}, {0.025f, hh, 0.025f}, woodFrame, -1.0f);
        // Folhas brancas/creme fixadas com tachinhas
        AppendBoxPart(m, {cx - hw * 0.42f, cy + hh * 0.18f, bz + 0.018f}, {0.16f, 0.21f, 0.004f}, paperCol, -1.0f);
        AppendBoxPart(m, {cx + hw * 0.36f, cy + hh * 0.12f, bz + 0.018f}, {0.18f, 0.23f, 0.004f}, paperCol, -1.0f);
        AppendBoxPart(m, {cx - hw * 0.10f, cy - hh * 0.34f, bz + 0.018f}, {0.22f, 0.16f, 0.004f}, {0.99f, 0.94f, 0.78f, 1.0f}, -1.0f);
        AppendBoxPart(m, {cx - hw * 0.42f, cy + hh * 0.34f, bz + 0.024f}, {0.016f, 0.016f, 0.008f}, pinRed, -1.0f);
        AppendBoxPart(m, {cx + hw * 0.36f, cy + hh * 0.30f, bz + 0.024f}, {0.016f, 0.016f, 0.008f}, pinRed, -1.0f);
    };
    appendNoticeBoardBack(2.65f, 2.26f, 0.85f, 0.54f);

    // Mural de cortica na lateral direita (entre pilares, z = 1.98m)
    {
        const float bx = kHalfX - 0.035f;
        constexpr float cy = 2.26f;
        constexpr float cz = 2.02f;
        constexpr float hw = 0.50f;
        constexpr float hh = 0.48f;
        AppendBoxPart(m, {bx, cy, cz}, {0.015f, hh, hw}, corkCol, -1.0f);
        AppendBoxPart(m, {bx - 0.012f, cy + hh + 0.025f, cz}, {0.025f, 0.025f, hw + 0.05f}, woodFrame, -1.0f);
        AppendBoxPart(m, {bx - 0.012f, cy - hh - 0.025f, cz}, {0.025f, 0.025f, hw + 0.05f}, woodFrame, -1.0f);
        AppendBoxPart(m, {bx - 0.012f, cy, cz - hw - 0.025f}, {0.025f, hh, 0.025f}, woodFrame, -1.0f);
        AppendBoxPart(m, {bx - 0.012f, cy, cz + hw + 0.025f}, {0.025f, hh, 0.025f}, woodFrame, -1.0f);
        AppendBoxPart(m, {bx - 0.018f, cy + 0.10f, cz - 0.18f}, {0.004f, 0.20f, 0.15f}, paperCol, -1.0f);
        AppendBoxPart(m, {bx - 0.018f, cy - 0.08f, cz + 0.18f}, {0.004f, 0.18f, 0.16f}, {0.99f, 0.94f, 0.78f, 1.0f}, -1.0f);
        AppendBoxPart(m, {bx - 0.024f, cy + 0.25f, cz - 0.18f}, {0.008f, 0.016f, 0.016f}, pinRed, -1.0f);
    }

    // 7. Armario metalico/escolar azul-acinzentado no canto traseiro esquerdo
    {
        constexpr float lx = -3.86f;
        constexpr float lz = -4.54f;
        // Dividido em y = 1.15m para compensar woodLower do shader
        AppendBoxPart(m, {lx, 0.575f, lz}, {0.42f, 0.575f, 0.24f}, lockerMetalLow, -1.0f);
        AppendBoxPart(m, {lx, 1.515f, lz}, {0.42f, 0.365f, 0.24f}, lockerMetal, -1.0f);
        // Divisoria central e puxadores das duas portas + venezianas superiores
        AppendBoxPart(m, {lx, 1.48f, lz + 0.245f}, {0.012f, 0.33f, 0.008f}, lockerAccent, -1.0f);
        AppendBoxPart(m, {lx - 0.06f, 1.05f, lz + 0.255f}, {0.014f, 0.055f, 0.016f}, lockerAccent, -1.0f);
        AppendBoxPart(m, {lx + 0.06f, 1.05f, lz + 0.255f}, {0.014f, 0.055f, 0.016f}, lockerAccent, -1.0f);
        for (float dy : {1.70f, 1.76f}) {
            AppendBoxPart(m, {lx - 0.21f, dy, lz + 0.246f}, {0.11f, 0.012f, 0.006f}, lockerAccent, -1.0f);
            AppendBoxPart(m, {lx + 0.21f, dy, lz + 0.246f}, {0.11f, 0.012f, 0.006f}, lockerAccent, -1.0f);
        }
    }

    // 8. Bancos de Madeira do Ginasio: 2 na parede esquerda e 2 na parede direita
    auto appendGymBench = [&](float bx, float bz) {
        // Tampo em madeira quente (#C48A4E)
        AppendBoxPart(m, {bx, 0.43f, bz}, {0.21f, 0.032f, 0.86f}, woodBenchTop, -1.0f);
        // Travessa inferior de reforco
        AppendBoxPart(m, {bx, 0.36f, bz}, {0.12f, 0.025f, 0.72f}, woodBenchLeg, -1.0f);
        // 4 pernas inclinadas (2 pares dianteiro/traseiro)
        for (float dz : {-0.66f, 0.66f}) {
            AppendBoxPart(m, {bx - 0.14f, 0.20f, bz + dz}, {0.035f, 0.21f, 0.045f}, woodBenchLeg, -1.0f,
                          Quat::FromEulerYXZ(0.0f, 0.0f, -0.18f));
            AppendBoxPart(m, {bx + 0.14f, 0.20f, bz + dz}, {0.035f, 0.21f, 0.045f}, woodBenchLeg, -1.0f,
                          Quat::FromEulerYXZ(0.0f, 0.0f, 0.18f));
        }
    };
    for (float bz : {-2.25f, 0.55f}) {
        appendGymBench(-3.98f, bz);
        appendGymBench( 3.98f, bz);
    }

    // 9. Luminarias suspensas do ginasio acima da mesa
    for (float z : {-0.9f, 0.9f}) {
        AppendBoxPart(m, {0.0f, 3.60f, z}, {0.72f, 0.03f, 0.18f}, {0.22f, 0.24f, 0.29f, 1.0f}, -1.0f);
        AppendBoxPart(m, {0.0f, 3.56f, z}, {0.66f, 0.015f, 0.13f}, windowGlass, -1.0f);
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
    Vec4 accent;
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
        // Katase High Tracksuit: azul-marinho/grafite #222A3A + listras/camisa branca
        return {
            {0.133f, 0.165f, 0.227f, 1.0f}, // #222A3A Jaqueta & calca
            {0.960f, 0.972f, 0.988f, 1.0f}, // Branco nitido (camisa & listras)
            {0.235f, 0.941f, 1.000f, 1.0f}, // Ciano #3CF0FF (detalhes oculos)
            {0.133f, 0.165f, 0.227f, 1.0f}, // Calca tracksuit combinando
            {0.89f,  0.88f,  0.90f,  1.0f}, // Pele fria
            {0.082f, 0.094f, 0.133f, 1.0f}, // Cabelo baguncado escuro
            {0.92f,  0.94f,  0.97f,  1.0f}, // Tenis brancos
            0.20f, 1.00f
        };
    case OpponentId::Peco:
        // Uniforme Escolar Japones Esportivo / Gakuran Branco #F8FAFC & Carmesim #E82A38
        return {
            {0.973f, 0.980f, 0.988f, 1.0f}, // #F8FAFC Jaqueta branca vibrante
            {0.910f, 0.165f, 0.220f, 1.0f}, // #E82A38 Gola japonesa & faixas carmesim
            {1.000f, 0.816f, 0.275f, 1.0f}, // #FFD046 Estrela / detalhes dourados
            {0.106f, 0.157f, 0.271f, 1.0f}, // #1B2845 Calca azul-marinho escolar
            {0.94f,  0.79f,  0.69f,  1.0f}, // Pele quente
            {0.10f,  0.09f,  0.11f,  1.0f}, // Cabelo espetado escuro
            {0.910f, 0.165f, 0.220f, 1.0f}, // Tenis carmesim
            0.21f, 0.97f
        };
    case OpponentId::Dragon:
        // Kaio Academy Elite Gakuran Preto #161922 & Ouro #FFCB3B
        return {
            {0.086f, 0.098f, 0.133f, 1.0f}, // #161922 Casaco Gakuran preto profundo
            {1.000f, 0.796f, 0.231f, 1.0f}, // #FFCB3B Botoes & frisos dourados
            {0.940f, 0.950f, 0.970f, 1.0f}, // Colarinho interno branco
            {0.075f, 0.085f, 0.115f, 1.0f}, // Calca escolar preta alinhada
            {0.89f,  0.76f,  0.66f,  1.0f},
            {0.08f,  0.09f,  0.11f,  1.0f},
            {0.09f,  0.09f,  0.11f,  1.0f}, // Sapatos escolares pretos
            0.24f, 1.06f
        };
    case OpponentId::Kong:
    default:
        // Qipao / Tangzhuang Chines Tradicional #D92332 + Ouro #FFD046 + Jade #14B88A
        return {
            {0.851f, 0.137f, 0.196f, 1.0f}, // #D92332 Tunica Qipao vermelho-imperial
            {1.000f, 0.816f, 0.275f, 1.0f}, // #FFD046 Gola Mandarim & frog buttons dourados
            {0.078f, 0.722f, 0.541f, 1.0f}, // #14B88A Acabamento jade
            {0.086f, 0.102f, 0.141f, 1.0f}, // Calca escura de artes marciais
            {0.93f,  0.80f,  0.69f,  1.0f},
            {0.09f,  0.08f,  0.10f,  1.0f},
            {0.12f,  0.12f,  0.14f,  1.0f}, // Sapatos tradicionais escuros
            0.22f, 1.01f
        };
    }
}

void AppendGlassesRim(MeshData& dst, const Vec3& center, float radius, int seg,
                      const Vec4& color, float jointIdx) {
    for (int i = 0; i < seg; ++i) {
        const float a0 = (2.0f * kPi * static_cast<float>(i)) / static_cast<float>(seg);
        const float a1 = (2.0f * kPi * static_cast<float>(i + 1)) / static_cast<float>(seg);
        const float am = 0.5f * (a0 + a1);
        const float segLen = radius * std::sin(kPi / static_cast<float>(seg));
        const Vec3 p{
            center.x + std::cos(am) * radius,
            center.y + std::sin(am) * radius,
            center.z
        };
        AppendBoxPart(dst, p, {0.0032f, segLen * 1.15f, 0.003f}, color, jointIdx,
                      Quat::FromEulerYXZ(0.0f, 0.0f, am));
    }
}

} // namespace

MeshData CreateOpponentBody(OpponentId id) {
    MeshData m;
    const OpponentPalette p = GetPalette(id);
    const float sw = p.shoulderW;

    // ------------------------------------------------------------------------
    // 0: Pelvis / Quadril & Barra inferior do uniforme (local origin = centro do quadril)
    // ------------------------------------------------------------------------
    if (id == OpponentId::Dragon) {
        // Casaco Gakuran alongado cobrindo o quadril + abertura frontal
        AppendBoxPart(m, {0.0f, 0.01f, 0.0f}, {0.142f, 0.095f, 0.098f}, p.jersey, 0.0f);
        AppendBoxPart(m, {0.0f, -0.075f, 0.095f}, {0.140f, 0.010f, 0.006f}, p.trim, 0.0f);
    } else if (id == OpponentId::Kong) {
        // Barra evasê do Qipao / Tangzhuang com fendas laterais e acabamento ouro + jade
        AppendBoxPart(m, {0.0f, -0.01f,  0.048f}, {0.150f, 0.095f, 0.048f}, p.jersey, 0.0f);
        AppendBoxPart(m, {0.0f, -0.01f, -0.048f}, {0.150f, 0.095f, 0.048f}, p.jersey, 0.0f);
        AppendBoxPart(m, {0.0f,  0.04f,  0.000f}, {0.144f, 0.042f, 0.096f}, p.jersey, 0.0f);
        // Calca visivel nas fendas laterais
        AppendBoxPart(m, {-0.132f, -0.03f, 0.0f}, {0.016f, 0.065f, 0.055f}, p.pants, 0.0f);
        AppendBoxPart(m, { 0.132f, -0.03f, 0.0f}, {0.016f, 0.065f, 0.055f}, p.pants, 0.0f);
        // Acabamento dourado + jade na barra inferior e fendas laterais
        AppendBoxPart(m, {0.0f, -0.096f,  0.048f}, {0.152f, 0.012f, 0.050f}, p.trim, 0.0f);
        AppendBoxPart(m, {0.0f, -0.096f, -0.048f}, {0.152f, 0.012f, 0.050f}, p.trim, 0.0f);
        AppendBoxPart(m, {0.0f, -0.078f,  0.098f}, {0.150f, 0.010f, 0.005f}, p.accent, 0.0f);
        AppendBoxPart(m, {-0.148f, -0.045f, 0.0f}, {0.006f, 0.055f, 0.010f}, p.accent, 0.0f);
        AppendBoxPart(m, { 0.148f, -0.045f, 0.0f}, {0.006f, 0.055f, 0.010f}, p.accent, 0.0f);
    } else {
        AppendBoxPart(m, {0.0f, 0.0f, 0.0f}, {0.14f, 0.075f, 0.095f}, p.pants, 0.0f);
        if (id == OpponentId::Smile) {
            // Listras brancas laterais no quadril da calca tracksuit
            AppendBoxPart(m, {-0.142f, 0.0f, 0.0f}, {0.006f, 0.072f, 0.016f}, p.trim, 0.0f);
            AppendBoxPart(m, { 0.142f, 0.0f, 0.0f}, {0.006f, 0.072f, 0.016f}, p.trim, 0.0f);
        }
    }

    // ------------------------------------------------------------------------
    // 1: Cintura / Abdome (local origin = base da cintura)
    // ------------------------------------------------------------------------
    AppendBoxPart(m, {0.0f, 0.10f, 0.0f}, {0.136f, 0.11f, 0.092f}, p.jersey, 1.0f);
    if (id == OpponentId::Smile) {
        // Barra elastica & ziper branco central
        AppendBoxPart(m, {0.0f, 0.005f, 0.0f}, {0.140f, 0.018f, 0.096f}, p.trim, 1.0f);
        AppendBoxPart(m, {0.0f, 0.11f, 0.094f}, {0.008f, 0.10f, 0.004f}, p.trim, 1.0f);
    } else if (id == OpponentId::Peco) {
        // Barra carmesim do uniforme esportivo
        AppendBoxPart(m, {0.0f, 0.008f, 0.0f}, {0.140f, 0.016f, 0.096f}, p.trim, 1.0f);
    } else if (id == OpponentId::Dragon) {
        // 5o botao dourado na linha da cintura do Gakuran + cinto sutil
        AppendCylinderPart(m, {0.0f, 0.145f, 0.096f}, 0.011f, 0.010f, 8, p.trim, 1.0f,
                           Quat::FromEulerYXZ(0.0f, kPi * 0.5f, 0.0f));
        AppendCylinderPart(m, {0.0f, 0.075f, 0.096f}, 0.011f, 0.010f, 8, p.trim, 1.0f,
                           Quat::FromEulerYXZ(0.0f, kPi * 0.5f, 0.0f));
    } else if (id == OpponentId::Kong) {
        // Faixa lateral do fecho chines descendo pelo lado direito do abdome
        AppendBoxPart(m, {0.088f, 0.105f, 0.095f}, {0.008f, 0.105f, 0.006f}, p.trim, 1.0f);
        AppendBoxPart(m, {0.088f, 0.14f,  0.098f}, {0.022f, 0.007f, 0.006f}, p.trim, 1.0f);
        AppendBoxPart(m, {0.088f, 0.06f,  0.098f}, {0.022f, 0.007f, 0.006f}, p.trim, 1.0f);
    }

    // ------------------------------------------------------------------------
    // 2: Torax / Ombros & Gola (local origin = base do peito)
    // ------------------------------------------------------------------------
    AppendBoxPart(m, {0.0f, 0.13f, 0.0f}, {sw, 0.145f, 0.108f}, p.jersey, 2.0f);

    if (id == OpponentId::Smile) {
        // Tracksuit Katase High: gola alta esportiva + V de camisa branca por baixo + listras nos ombros
        AppendBoxPart(m, {0.0f, 0.258f, 0.0f}, {sw * 0.99f, 0.020f, 0.112f}, p.trim, 2.0f); // Faixa branca ombro
        // Gola alta aberta na frente mostrando a camisa branca
        AppendBoxPart(m, {-0.056f, 0.296f, 0.0f}, {0.024f, 0.036f, 0.072f}, p.jersey, 2.0f);
        AppendBoxPart(m, { 0.056f, 0.296f, 0.0f}, {0.024f, 0.036f, 0.072f}, p.jersey, 2.0f);
        AppendBoxPart(m, { 0.0f,   0.296f, -0.055f}, {0.076f, 0.036f, 0.020f}, p.jersey, 2.0f);
        // Camisa branca por baixo no decote + linha branca do ziper
        AppendBoxPart(m, {0.0f, 0.245f, 0.092f}, {0.042f, 0.045f, 0.022f}, p.trim, 2.0f);
        AppendBoxPart(m, {0.0f, 0.115f, 0.111f}, {0.008f, 0.115f, 0.004f}, p.trim, 2.0f);
    } else if (id == OpponentId::Peco) {
        // Gakuran esportivo branco & carmesim: gola alta carmesim + faixas nos ombros (peito central livre p/ estrela dourada!)
        AppendBoxPart(m, {0.0f, 0.262f, 0.0f}, {sw * 1.01f, 0.022f, 0.112f}, p.trim, 2.0f);
        // Gola japonesa alta carmesim com borda dourada discreta
        AppendBoxPart(m, {0.0f, 0.298f, 0.0f}, {0.074f, 0.034f, 0.072f}, p.trim, 2.0f);
        AppendBoxPart(m, {0.0f, 0.326f, 0.0f}, {0.075f, 0.006f, 0.073f}, p.accent, 2.0f);
        // Faixas laterais verticais discretas nas laterais do torax (fora da placa da estrela)
        AppendBoxPart(m, {-sw + 0.015f, 0.13f, 0.0f}, {0.016f, 0.135f, 0.110f}, p.trim, 2.0f);
        AppendBoxPart(m, { sw - 0.015f, 0.13f, 0.0f}, {0.016f, 0.135f, 0.110f}, p.trim, 2.0f);
    } else if (id == OpponentId::Dragon) {
        // Kaio Academy Gakuran Preto & Ouro: gola alta estruturada + frisos dourados nos ombros + fileira de botoes
        AppendBoxPart(m, {0.0f, 0.268f, 0.0f}, {sw * 1.02f, 0.018f, 0.112f}, p.trim, 2.0f); // Ombreiras/frisos dourados
        // Gola alta estruturada preta com friso dourado superior e colarinho interno branco
        AppendBoxPart(m, {0.0f, 0.298f, 0.0f}, {0.078f, 0.036f, 0.074f}, p.jersey, 2.0f);
        AppendBoxPart(m, {0.0f, 0.328f, 0.0f}, {0.079f, 0.007f, 0.075f}, p.trim, 2.0f);
        AppendBoxPart(m, {0.0f, 0.305f, 0.068f}, {0.022f, 0.024f, 0.012f}, p.accent, 2.0f); // Colarinho branco
        // Carcela central + 3 botoes dourados no peito (completando 5 com os 2 do abdome!)
        AppendBoxPart(m, {0.0f, 0.145f, 0.111f}, {0.014f, 0.130f, 0.004f}, {0.05f, 0.06f, 0.08f, 1.0f}, 2.0f);
        for (float by : {0.245f, 0.165f, 0.085f}) {
            AppendCylinderPart(m, {0.0f, by, 0.115f}, 0.012f, 0.010f, 8, p.trim, 2.0f,
                               Quat::FromEulerYXZ(0.0f, kPi * 0.5f, 0.0f));
        }
    } else {
        // Kong: Qipao / Tangzhuang vermelho imperial com gola Mandarim alta dourada & fecho diagonal frog buttons
        AppendBoxPart(m, {0.0f, 0.296f, 0.0f}, {0.076f, 0.034f, 0.072f}, p.trim, 2.0f);   // Gola Mandarim dourada
        AppendBoxPart(m, {0.0f, 0.296f, 0.0f}, {0.078f, 0.018f, 0.074f}, p.jersey, 2.0f); // Faixa vermelha central na gola
        AppendBoxPart(m, {0.0f, 0.324f, 0.0f}, {0.077f, 0.007f, 0.073f}, p.trim, 2.0f);   // Topo dourado
        // Friso jade nos ombros
        AppendBoxPart(m, {0.0f, 0.264f, 0.0f}, {sw * 0.98f, 0.012f, 0.112f}, p.accent, 2.0f);
        // Fecho diagonal tradicional chines cruzando do centro da gola para o lado direito do peito
        AppendBoxPart(m, {0.044f, 0.175f, 0.111f}, {0.009f, 0.105f, 0.005f}, p.trim, 2.0f,
                      Quat::FromEulerYXZ(0.0f, 0.0f, 0.62f));
        // 4 Frog buttons dourados cruzando o peito na diagonal
        for (int b = 0; b < 4; ++b) {
            const float t = static_cast<float>(b) / 3.0f;
            const float bx = 0.008f + t * 0.080f;
            const float by = 0.255f - t * 0.155f;
            AppendBoxPart(m, {bx, by, 0.115f}, {0.024f, 0.007f, 0.006f}, p.trim, 2.0f);
            AppendBoxPart(m, {bx, by, 0.117f}, {0.008f, 0.008f, 0.005f}, p.accent, 2.0f);
        }
    }

    // ------------------------------------------------------------------------
    // 3: Pescoco & Cabeca (local origin = base do pescoco)
    // ------------------------------------------------------------------------
    AppendCylinderPart(m, {0.0f, 0.035f, 0.0f}, 0.044f, 0.075f, 8, p.skin, 3.0f);
    // Cabeca estilizada levemente facetada (Yuasa)
    AppendBoxPart(m, {0.0f, 0.165f, 0.01f}, {0.088f, 0.105f, 0.096f}, p.skin, 3.0f);
    // Queixo angular
    AppendBoxPart(m, {0.0f, 0.078f, 0.022f}, {0.056f, 0.032f, 0.068f}, p.skin, 3.0f);
    if (id == OpponentId::Smile) {
        // Armacao fina dos oculos redondos + hastes laterais
        const Vec4 frameDark{0.10f, 0.12f, 0.16f, 1.0f};
        AppendGlassesRim(m, {-0.037f, 0.180f, 0.107f}, 0.0255f, 12, frameDark, 3.0f);
        AppendGlassesRim(m, { 0.037f, 0.180f, 0.107f}, 0.0255f, 12, frameDark, 3.0f);
        AppendBoxPart(m, {-0.089f, 0.182f, 0.065f}, {0.003f, 0.004f, 0.045f}, frameDark, 3.0f);
        AppendBoxPart(m, { 0.089f, 0.182f, 0.065f}, {0.003f, 0.004f, 0.045f}, frameDark, 3.0f);
    }

    // ------------------------------------------------------------------------
    // 4: Cabelo caracteristico por personagem (local origin = base do pescoco)
    // ------------------------------------------------------------------------
    if (id == OpponentId::Smile) {
        // Cabelo baguncado escuro com mechas angulares (katase high vibe)
        AppendBoxPart(m, {0.0f, 0.268f, -0.004f}, {0.098f, 0.038f, 0.108f}, p.hair, 4.0f);
        AppendBoxPart(m, {0.0f, 0.182f, -0.080f}, {0.096f, 0.098f, 0.034f}, p.hair, 4.0f);
        AppendBoxPart(m, {-0.085f, 0.205f, 0.01f}, {0.020f, 0.068f, 0.084f}, p.hair, 4.0f);
        AppendBoxPart(m, { 0.085f, 0.205f, 0.01f}, {0.020f, 0.068f, 0.084f}, p.hair, 4.0f);
        // Mechas frontais baguncadas / franja angular sobre a testa
        AppendConePart(m, {-0.050f, 0.245f, 0.090f}, 0.026f, 0.078f, 5, p.hair, 4.0f,
                       Quat::FromEulerYXZ(0.0f, 2.35f, 0.24f));
        AppendConePart(m, { 0.005f, 0.248f, 0.094f}, 0.028f, 0.085f, 5, p.hair, 4.0f,
                       Quat::FromEulerYXZ(0.0f, 2.40f, -0.14f));
        AppendConePart(m, { 0.052f, 0.244f, 0.090f}, 0.024f, 0.072f, 5, p.hair, 4.0f,
                       Quat::FromEulerYXZ(0.0f, 2.32f, -0.32f));
        AppendConePart(m, {-0.035f, 0.278f, -0.045f}, 0.032f, 0.085f, 5, p.hair, 4.0f,
                       Quat::FromEulerYXZ(0.0f, -0.55f, 0.35f));
        AppendConePart(m, { 0.045f, 0.275f, -0.050f}, 0.030f, 0.080f, 5, p.hair, 4.0f,
                       Quat::FromEulerYXZ(0.0f, -0.60f, -0.40f));
    } else if (id == OpponentId::Peco) {
        // Cabelo espetado assimetrico energico do Peco (base + 7 cones radiais)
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

    // ------------------------------------------------------------------------
    // Bracos (5/6 Esquerdo, 7/8 Direito) com mangas longas e detalhes por traje
    // ------------------------------------------------------------------------
    auto appendSleeveArm = [&](float upperJoint, float foreJoint, float sideSign, float radiusBoost) {
        const float uHalf = 0.046f + radiusBoost;
        const float fHalf = 0.040f + radiusBoost;

        // Braco superior (manga)
        AppendBoxPart(m, {0.0f, -0.13f, 0.0f}, {uHalf, 0.14f, uHalf}, p.jersey, upperJoint);
        // Antebraco com manga longa ate o punho (y = -0.205) + mao em pele
        AppendBoxPart(m, {0.0f, -0.10f, 0.0f}, {fHalf, 0.105f, fHalf}, p.jersey, foreJoint);
        AppendBoxPart(m, {0.0f, -0.242f, 0.0f}, {0.036f + radiusBoost, 0.038f, 0.026f}, p.skin, foreJoint);

        if (id == OpponentId::Smile || id == OpponentId::Peco) {
            // Listras esportivas nitidas ao longo da parte externa dos bracos + punhos
            AppendBoxPart(m, {sideSign * (uHalf + 0.003f), -0.13f, 0.0f}, {0.005f, 0.136f, 0.014f}, p.trim, upperJoint);
            AppendBoxPart(m, {sideSign * (fHalf + 0.003f), -0.10f, 0.0f}, {0.005f, 0.100f, 0.012f}, p.trim, foreJoint);
            AppendBoxPart(m, {0.0f, -0.198f, 0.0f}, {fHalf + 0.003f, 0.012f, fHalf + 0.003f}, p.trim, foreJoint);
        } else if (id == OpponentId::Dragon) {
            // Punhos Gakuran com friso dourado
            AppendBoxPart(m, {0.0f, -0.194f, 0.0f}, {fHalf + 0.004f, 0.010f, fHalf + 0.004f}, p.trim, foreJoint);
            AppendBoxPart(m, {sideSign * (fHalf + 0.004f), -0.175f, -0.012f}, {0.004f, 0.008f, 0.008f}, p.trim, foreJoint);
        } else {
            // Kong: punhos virados dourado + jade da tunica chinesa
            AppendBoxPart(m, {0.0f, -0.188f, 0.0f}, {fHalf + 0.005f, 0.018f, fHalf + 0.005f}, p.trim, foreJoint);
            AppendBoxPart(m, {0.0f, -0.168f, 0.0f}, {fHalf + 0.005f, 0.007f, fHalf + 0.005f}, p.accent, foreJoint);
        }
    };

    appendSleeveArm(5.0f, 6.0f, -1.0f, 0.0f);
    appendSleeveArm(7.0f, 8.0f,  1.0f, 0.002f);

    // ------------------------------------------------------------------------
    // Pernas (10 Esquerda, 11 Direita)
    // ------------------------------------------------------------------------
    auto appendLeg = [&](float legJoint, float sideSign) {
        AppendBoxPart(m, {0.0f, -0.22f, 0.0f}, {0.068f, 0.22f, 0.068f}, p.pants, legJoint);
        AppendBoxPart(m, {0.0f, -0.60f, 0.0f}, {0.056f, 0.20f, 0.056f}, p.pants, legJoint);
        AppendBoxPart(m, {0.0f, -0.82f, 0.035f}, {0.060f, 0.040f, 0.105f}, p.shoes, legJoint);

        if (id == OpponentId::Smile) {
            // Listras brancas nas laterais da calca tracksuit
            AppendBoxPart(m, {sideSign * 0.070f, -0.22f, 0.0f}, {0.005f, 0.215f, 0.016f}, p.trim, legJoint);
            AppendBoxPart(m, {sideSign * 0.058f, -0.60f, 0.0f}, {0.005f, 0.195f, 0.014f}, p.trim, legJoint);
            // Sola do tenis
            AppendBoxPart(m, {0.0f, -0.854f, 0.035f}, {0.062f, 0.008f, 0.107f}, p.pants, legJoint);
        } else if (id == OpponentId::Peco) {
            // Detalhe branco no tenis do Peco
            AppendBoxPart(m, {0.0f, -0.852f, 0.035f}, {0.062f, 0.010f, 0.107f}, p.jersey, legJoint);
        } else if (id == OpponentId::Kong) {
            // Faixa branca/jade tradicional nos tornozelos de artes marciais
            AppendBoxPart(m, {0.0f, -0.76f, 0.0f}, {0.060f, 0.025f, 0.060f}, {0.95f, 0.96f, 0.97f, 1.0f}, legJoint);
            AppendBoxPart(m, {0.0f, -0.73f, 0.0f}, {0.060f, 0.008f, 0.060f}, p.accent, legJoint);
        }
    };

    appendLeg(10.0f, -1.0f);
    appendLeg(11.0f,  1.0f);

    ComputeSmoothNormals(m);
    return m;
}

MeshData CreateOpponentChestPlate(OpponentId id) {
    MeshData m;
    const OpponentPalette p = GetPalette(id);
    // Placa frontal do peito (joint 2) com UVs 0..1 para desenhar estrela SDF do Peco
    const float w = p.shoulderW * 0.56f;
    const float h = 0.108f;
    const float z = 0.112f;
    AppendQuad(m,
               {-w, 0.135f - h, z},
               { w, 0.135f - h, z},
               { w, 0.135f + h, z},
               {-w, 0.135f + h, z},
               {0.0f, 0.0f, 1.0f}, p.jersey,
               {0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f},
               2.0f);
    return m;
}

MeshData CreateOpponentEyesOrGlasses(OpponentId id) {
    MeshData m;
    const Vec4 white{1.0f, 1.0f, 1.0f, 1.0f};
    const float z = 0.109f;

    if (id == OpponentId::Smile) {
        // Oculos redondos ciano brilhantes do Smile (joint 3, rosto voltado p/ +Z local)
        auto appendRoundLens = [&](float cx, float cy, float r) {
            constexpr int kSeg = 12;
            const uint16_t centerIdx = static_cast<uint16_t>(m.vertices.size());
            m.vertices.push_back({{cx, cy, z}, {0.0f, 0.0f, 1.0f}, {0.5f, 0.5f}, white, {0.0f, 0.0f, 1.0f}, 3.0f});
            for (int i = 0; i <= kSeg; ++i) {
                const float a = (2.0f * kPi * static_cast<float>(i)) / static_cast<float>(kSeg);
                const float ca = std::cos(a);
                const float sa = std::sin(a);
                m.vertices.push_back({
                    {cx + ca * r, cy + sa * r, z},
                    {0.0f, 0.0f, 1.0f},
                    {0.5f + 0.5f * ca, 0.5f + 0.5f * sa},
                    white,
                    {0.0f, 0.0f, 1.0f},
                    3.0f
                });
            }
            for (int i = 0; i < kSeg; ++i) {
                m.indices.push_back(centerIdx);
                m.indices.push_back(static_cast<uint16_t>(centerIdx + 1 + i));
                m.indices.push_back(static_cast<uint16_t>(centerIdx + 1 + i + 1));
            }
        };
        appendRoundLens(-0.037f, 0.180f, 0.0235f);
        appendRoundLens( 0.037f, 0.180f, 0.0235f);
        // Ponte fina dos oculos redondos
        AppendQuad(m, {-0.015f, 0.180f, z}, {0.015f, 0.180f, z},
                   {0.015f, 0.187f, z}, {-0.015f, 0.187f, z},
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

// ============================================================================
// Objetos Quebraveis & Estilhacos (Target Smash & SUPERHOT Crystal)
// ============================================================================
namespace {

struct LatheRing {
    float y;
    float radius;
    Vec4 color;
};

MeshData CreateLatheMesh(const LatheRing* rings, int ringCount, int segments,
                         bool capBottom, bool capTop, float topCapRadiusScale = 1.0f) {
    MeshData m;
    const int seg = std::max(6, segments);
    const int stride = seg + 1;
    m.vertices.reserve(static_cast<size_t>(ringCount * stride + (capBottom ? stride + 1 : 0) + (capTop ? stride + 1 : 0)));

    for (int r = 0; r < ringCount; ++r) {
        const float v = static_cast<float>(r) / static_cast<float>(std::max(1, ringCount - 1));
        const int rPrev = std::max(0, r - 1);
        const int rNext = std::min(ringCount - 1, r + 1);
        const float dy = rings[rNext].y - rings[rPrev].y;
        const float dr = rings[rNext].radius - rings[rPrev].radius;
        Vec2 segTangent{dr, dy};
        const float tLen = std::sqrt(segTangent.x * segTangent.x + segTangent.y * segTangent.y);
        if (tLen > 1e-6f) {
            segTangent.x /= tLen;
            segTangent.y /= tLen;
        } else {
            segTangent = {0.0f, 1.0f};
        }
        // Normal radial perpendicular ao perfil (r, y): (dy, -dr) rotacionado em torno de Y
        const float nRad = segTangent.y;
        const float nY = -segTangent.x;

        for (int i = 0; i <= seg; ++i) {
            const float u = static_cast<float>(i) / static_cast<float>(seg);
            const float a = u * 2.0f * kPi;
            const float ca = std::cos(a);
            const float sa = std::sin(a);
            const Vec3 pos{ca * rings[r].radius, rings[r].y, sa * rings[r].radius};
            const Vec3 n = Normalized({ca * nRad, nY, sa * nRad});
            m.vertices.push_back({pos, n, {u, v}, rings[r].color, n, -1.0f});
        }
    }

    for (int r = 0; r < ringCount - 1; ++r) {
        for (int i = 0; i < seg; ++i) {
            const uint16_t bot0 = static_cast<uint16_t>(r * stride + i);
            const uint16_t bot1 = static_cast<uint16_t>(bot0 + 1);
            const uint16_t top0 = static_cast<uint16_t>((r + 1) * stride + i);
            const uint16_t top1 = static_cast<uint16_t>(top0 + 1);

            m.indices.push_back(bot0);
            m.indices.push_back(top0);
            m.indices.push_back(bot1);

            m.indices.push_back(bot1);
            m.indices.push_back(top0);
            m.indices.push_back(top1);
        }
    }

    if (capBottom && ringCount > 0) {
        const LatheRing& bot = rings[0];
        const uint16_t center = static_cast<uint16_t>(m.vertices.size());
        m.vertices.push_back({{0.0f, bot.y, 0.0f}, {0.0f, -1.0f, 0.0f}, {0.5f, 0.5f},
                              bot.color, {0.0f, -1.0f, 0.0f}, -1.0f});
        for (int i = 0; i <= seg; ++i) {
            const float a = (static_cast<float>(i) / static_cast<float>(seg)) * 2.0f * kPi;
            const float ca = std::cos(a);
            const float sa = std::sin(a);
            m.vertices.push_back({{ca * bot.radius, bot.y, sa * bot.radius}, {0.0f, -1.0f, 0.0f},
                                  {0.5f + 0.5f * ca, 0.5f + 0.5f * sa}, bot.color, {0.0f, -1.0f, 0.0f}, -1.0f});
        }
        for (int i = 0; i < seg; ++i) {
            m.indices.push_back(center);
            m.indices.push_back(static_cast<uint16_t>(center + 1 + i));
            m.indices.push_back(static_cast<uint16_t>(center + 1 + i + 1));
        }
    }

    if (capTop && ringCount > 0) {
        const LatheRing& top = rings[ringCount - 1];
        const float rCap = top.radius * topCapRadiusScale;
        const uint16_t center = static_cast<uint16_t>(m.vertices.size());
        m.vertices.push_back({{0.0f, top.y, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.5f, 0.5f},
                              top.color, {0.0f, 1.0f, 0.0f}, -1.0f});
        for (int i = 0; i <= seg; ++i) {
            const float a = (static_cast<float>(i) / static_cast<float>(seg)) * 2.0f * kPi;
            const float ca = std::cos(a);
            const float sa = std::sin(a);
            m.vertices.push_back({{ca * rCap, top.y, sa * rCap}, {0.0f, 1.0f, 0.0f},
                                  {0.5f + 0.5f * ca, 0.5f + 0.5f * sa}, top.color, {0.0f, 1.0f, 0.0f}, -1.0f});
        }
        for (int i = 0; i < seg; ++i) {
            m.indices.push_back(center);
            m.indices.push_back(static_cast<uint16_t>(center + 1 + i + 1));
            m.indices.push_back(static_cast<uint16_t>(center + 1 + i));
        }
    }

    ComputeSmoothNormals(m);
    return m;
}

} // namespace

MeshData CreateBottleMesh() {
    // Garrafa de vidro de 8 segmentos: base, corpo, ombro, gargalo, boca (~64-80 tris)
    const Vec4 bodyTint{1.00f, 1.00f, 1.00f, 1.0f};
    const Vec4 neckTint{0.92f, 0.97f, 1.00f, 1.0f};
    const Vec4 lipTint{1.00f, 1.00f, 1.00f, 1.0f};
    const LatheRing kProfile[5] = {
        {-1.00f, 0.94f, bodyTint}, // Base
        { 0.14f, 1.00f, bodyTint}, // Corpo
        { 0.44f, 0.40f, neckTint}, // Ombro
        { 0.88f, 0.34f, neckTint}, // Gargalo
        { 1.00f, 0.44f, lipTint}   // Boca
    };
    return CreateLatheMesh(kProfile, 5, 8, true, true);
}

MeshData CreateVaseMesh() {
    // Vaso de ceramica/cristal torneado de 8 segmentos: base, bojo largo, pescoco estreito, borda aberta (~80 tris)
    const Vec4 baseTint{0.90f, 0.93f, 0.98f, 1.0f};
    const Vec4 bellyTint{1.00f, 1.00f, 1.00f, 1.0f};
    const Vec4 neckTint{0.94f, 0.97f, 1.00f, 1.0f};
    const Vec4 innerTint{0.42f, 0.48f, 0.56f, 1.0f};
    const LatheRing kProfile[5] = {
        {-1.00f, 0.56f, baseTint},  // Base
        {-0.22f, 1.00f, bellyTint}, // Bojo largo
        { 0.68f, 0.38f, neckTint},  // Pescoco estreito
        { 1.00f, 0.60f, bellyTint}, // Borda aberta
        { 0.68f, 0.30f, innerTint}  // Recesso interno da boca aberta
    };
    return CreateLatheMesh(kProfile, 5, 8, true, true);
}

MeshData CreateGlassPaneMesh() {
    // Painel de vidro/janela retangular com moldura fina (36 tris, estanque e sem Z-fighting)
    MeshData m;
    const Vec4 frameCol{0.34f, 0.40f, 0.48f, 1.0f};
    const Vec4 glassCol{1.00f, 1.00f, 1.00f, 1.0f};

    constexpr float kIn = 0.84f;
    constexpr float kGlassZ = 0.36f;

    // 4 bordas externas da moldura (z in [-1, 1])
    AppendQuad(m, {-1.0f, -1.0f, -1.0f}, { 1.0f, -1.0f, -1.0f}, { 1.0f, -1.0f,  1.0f}, {-1.0f, -1.0f,  1.0f}, {0.0f, -1.0f, 0.0f}, frameCol);
    AppendQuad(m, {-1.0f,  1.0f,  1.0f}, { 1.0f,  1.0f,  1.0f}, { 1.0f,  1.0f, -1.0f}, {-1.0f,  1.0f, -1.0f}, {0.0f,  1.0f, 0.0f}, frameCol);
    AppendQuad(m, {-1.0f, -1.0f, -1.0f}, {-1.0f, -1.0f,  1.0f}, {-1.0f,  1.0f,  1.0f}, {-1.0f,  1.0f, -1.0f}, {-1.0f, 0.0f, 0.0f}, frameCol);
    AppendQuad(m, { 1.0f, -1.0f,  1.0f}, { 1.0f, -1.0f, -1.0f}, { 1.0f,  1.0f, -1.0f}, { 1.0f,  1.0f,  1.0f}, { 1.0f, 0.0f, 0.0f}, frameCol);

    // Anel frontal da moldura (+Z = 1.0)
    AppendQuad(m, {-1.0f, -1.0f,  1.0f}, { 1.0f, -1.0f,  1.0f}, { kIn, -kIn,  1.0f}, {-kIn, -kIn,  1.0f}, {0.0f, 0.0f, 1.0f}, frameCol);
    AppendQuad(m, { 1.0f, -1.0f,  1.0f}, { 1.0f,  1.0f,  1.0f}, { kIn,  kIn,  1.0f}, { kIn, -kIn,  1.0f}, {0.0f, 0.0f, 1.0f}, frameCol);
    AppendQuad(m, { 1.0f,  1.0f,  1.0f}, {-1.0f,  1.0f,  1.0f}, {-kIn,  kIn,  1.0f}, { kIn,  kIn,  1.0f}, {0.0f, 0.0f, 1.0f}, frameCol);
    AppendQuad(m, {-1.0f,  1.0f,  1.0f}, {-1.0f, -1.0f,  1.0f}, {-kIn, -kIn,  1.0f}, {-kIn,  kIn,  1.0f}, {0.0f, 0.0f, 1.0f}, frameCol);

    // Anel traseiro da moldura (-Z = -1.0)
    AppendQuad(m, { 1.0f, -1.0f, -1.0f}, {-1.0f, -1.0f, -1.0f}, {-kIn, -kIn, -1.0f}, { kIn, -kIn, -1.0f}, {0.0f, 0.0f, -1.0f}, frameCol);
    AppendQuad(m, { 1.0f,  1.0f, -1.0f}, { 1.0f, -1.0f, -1.0f}, { kIn, -kIn, -1.0f}, { kIn,  kIn, -1.0f}, {0.0f, 0.0f, -1.0f}, frameCol);
    AppendQuad(m, {-1.0f,  1.0f, -1.0f}, { 1.0f,  1.0f, -1.0f}, { kIn,  kIn, -1.0f}, {-kIn,  kIn, -1.0f}, {0.0f, 0.0f, -1.0f}, frameCol);
    AppendQuad(m, {-1.0f, -1.0f, -1.0f}, {-1.0f,  1.0f, -1.0f}, {-kIn,  kIn, -1.0f}, {-kIn, -kIn, -1.0f}, {0.0f, 0.0f, -1.0f}, frameCol);

    // Degraus internos da moldura ate a lamina de vidro
    AppendQuad(m, {-kIn, -kIn,  kGlassZ}, { kIn, -kIn,  kGlassZ}, { kIn, -kIn,  1.0f}, {-kIn, -kIn,  1.0f}, {0.0f,  1.0f, 0.0f}, frameCol);
    AppendQuad(m, { kIn,  kIn,  kGlassZ}, {-kIn,  kIn,  kGlassZ}, {-kIn,  kIn,  1.0f}, { kIn,  kIn,  1.0f}, {0.0f, -1.0f, 0.0f}, frameCol);
    AppendQuad(m, { kIn, -kIn,  kGlassZ}, { kIn,  kIn,  kGlassZ}, { kIn,  kIn,  1.0f}, { kIn, -kIn,  1.0f}, {-1.0f, 0.0f, 0.0f}, frameCol);
    AppendQuad(m, {-kIn,  kIn,  kGlassZ}, {-kIn, -kIn,  kGlassZ}, {-kIn, -kIn,  1.0f}, {-kIn,  kIn,  1.0f}, { 1.0f, 0.0f, 0.0f}, frameCol);

    // Lamina de vidro central (+Z e -Z)
    AppendQuad(m, {-kIn, -kIn,  kGlassZ}, { kIn, -kIn,  kGlassZ}, { kIn,  kIn,  kGlassZ}, {-kIn,  kIn,  kGlassZ}, {0.0f, 0.0f,  1.0f}, glassCol);
    AppendQuad(m, { kIn, -kIn, -kGlassZ}, {-kIn, -kIn, -kGlassZ}, {-kIn,  kIn, -kGlassZ}, { kIn,  kIn, -kGlassZ}, {0.0f, 0.0f, -1.0f}, glassCol);

    ComputeSmoothNormals(m);
    return m;
}

MeshData CreateBullseyeMesh() {
    // Disco alvo circular com aneis concentricos vermelho/branco estilo mira (~48-64 tris)
    MeshData m;
    constexpr int kSeg = 8;
    const Vec4 red{0.910f, 0.090f, 0.140f, 1.0f};
    const Vec4 white{0.985f, 0.985f, 0.990f, 1.0f};
    const Vec4 rimCol{0.20f, 0.22f, 0.26f, 1.0f};

    auto appendRingFront = [&](float rInner, float rOuter, const Vec4& col) {
        const uint16_t base = static_cast<uint16_t>(m.vertices.size());
        for (int i = 0; i <= kSeg; ++i) {
            const float a = (2.0f * kPi * static_cast<float>(i)) / static_cast<float>(kSeg);
            const float ca = std::cos(a);
            const float sa = std::sin(a);
            m.vertices.push_back({{ca * rInner, sa * rInner, 1.0f}, {0.0f, 0.0f, 1.0f},
                                  {0.5f + 0.5f * ca * rInner, 0.5f + 0.5f * sa * rInner},
                                  col, {0.0f, 0.0f, 1.0f}, -1.0f});
            m.vertices.push_back({{ca * rOuter, sa * rOuter, 1.0f}, {0.0f, 0.0f, 1.0f},
                                  {0.5f + 0.5f * ca * rOuter, 0.5f + 0.5f * sa * rOuter},
                                  col, {0.0f, 0.0f, 1.0f}, -1.0f});
        }
        for (int i = 0; i < kSeg; ++i) {
            const uint16_t i0 = static_cast<uint16_t>(base + i * 2);
            const uint16_t i1 = static_cast<uint16_t>(i0 + 1);
            const uint16_t i2 = static_cast<uint16_t>(i0 + 2);
            const uint16_t i3 = static_cast<uint16_t>(i0 + 3);
            m.indices.push_back(i0);
            m.indices.push_back(i1);
            m.indices.push_back(i3);
            m.indices.push_back(i0);
            m.indices.push_back(i3);
            m.indices.push_back(i2);
        }
    };

    // Centro vermelho (8 tris)
    const uint16_t fCenter = static_cast<uint16_t>(m.vertices.size());
    m.vertices.push_back({{0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 1.0f}, {0.5f, 0.5f}, red, {0.0f, 0.0f, 1.0f}, -1.0f});
    for (int i = 0; i <= kSeg; ++i) {
        const float a = (2.0f * kPi * static_cast<float>(i)) / static_cast<float>(kSeg);
        const float ca = std::cos(a);
        const float sa = std::sin(a);
        m.vertices.push_back({{ca * 0.34f, sa * 0.34f, 1.0f}, {0.0f, 0.0f, 1.0f},
                              {0.5f + 0.17f * ca, 0.5f + 0.17f * sa}, red, {0.0f, 0.0f, 1.0f}, -1.0f});
    }
    for (int i = 0; i < kSeg; ++i) {
        m.indices.push_back(fCenter);
        m.indices.push_back(static_cast<uint16_t>(fCenter + 1 + i));
        m.indices.push_back(static_cast<uint16_t>(fCenter + 1 + i + 1));
    }

    // Anel branco (16 tris) + Anel externo vermelho (16 tris)
    appendRingFront(0.34f, 0.67f, white);
    appendRingFront(0.67f, 1.00f, red);

    // Face traseira (-Z) (8 tris)
    const uint16_t bCenter = static_cast<uint16_t>(m.vertices.size());
    m.vertices.push_back({{0.0f, 0.0f, -1.0f}, {0.0f, 0.0f, -1.0f}, {0.5f, 0.5f}, red, {0.0f, 0.0f, -1.0f}, -1.0f});
    for (int i = 0; i <= kSeg; ++i) {
        const float a = (2.0f * kPi * static_cast<float>(i)) / static_cast<float>(kSeg);
        const float ca = std::cos(a);
        const float sa = std::sin(a);
        m.vertices.push_back({{ca, sa, -1.0f}, {0.0f, 0.0f, -1.0f},
                              {0.5f + 0.5f * ca, 0.5f + 0.5f * sa}, red, {0.0f, 0.0f, -1.0f}, -1.0f});
    }
    for (int i = 0; i < kSeg; ++i) {
        m.indices.push_back(bCenter);
        m.indices.push_back(static_cast<uint16_t>(bCenter + 1 + i + 1));
        m.indices.push_back(static_cast<uint16_t>(bCenter + 1 + i));
    }

    // Borda lateral do disco (16 tris)
    const uint16_t rimBase = static_cast<uint16_t>(m.vertices.size());
    for (int i = 0; i <= kSeg; ++i) {
        const float u = static_cast<float>(i) / static_cast<float>(kSeg);
        const float a = u * 2.0f * kPi;
        const float ca = std::cos(a);
        const float sa = std::sin(a);
        const Vec3 n{ca, sa, 0.0f};
        m.vertices.push_back({{ca, sa, -1.0f}, n, {u, 0.0f}, rimCol, n, -1.0f});
        m.vertices.push_back({{ca, sa,  1.0f}, n, {u, 1.0f}, rimCol, n, -1.0f});
    }
    for (int i = 0; i < kSeg; ++i) {
        const uint16_t i0 = static_cast<uint16_t>(rimBase + i * 2);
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

MeshData CreateShardMesh() {
    // Estilhaco cristalino tetraedrico de 4 faces (exatamente 4 triangulos!)
    MeshData m;
    const Vec4 white{1.0f, 1.0f, 1.0f, 1.0f};
    const Vec3 v0{ 0.00f,  1.25f,  0.00f};
    const Vec3 v1{-0.75f, -0.55f,  0.55f};
    const Vec3 v2{ 0.85f, -0.45f,  0.35f};
    const Vec3 v3{-0.10f, -0.60f, -0.90f};
    const Vec3 centroid = (v0 + v1 + v2 + v3) * 0.25f;

    auto appendFace = [&](Vec3 a, Vec3 b, Vec3 c) {
        Vec3 n = Normalized(Cross(b - a, c - a));
        if (Dot(n, a - centroid) < 0.0f) {
            std::swap(b, c);
            n = -n;
        }
        const uint16_t base = static_cast<uint16_t>(m.vertices.size());
        m.vertices.push_back({a, n, {0.5f, 1.0f}, white, n, -1.0f});
        m.vertices.push_back({b, n, {0.0f, 0.0f}, white, n, -1.0f});
        m.vertices.push_back({c, n, {1.0f, 0.0f}, white, n, -1.0f});
        m.indices.push_back(base + 0);
        m.indices.push_back(base + 1);
        m.indices.push_back(base + 2);
    };

    appendFace(v0, v1, v2);
    appendFace(v0, v2, v3);
    appendFace(v0, v3, v1);
    appendFace(v1, v3, v2);

    ComputeSmoothNormals(m);
    return m;
}

} // namespace MeshBuilder
} // namespace hpp
