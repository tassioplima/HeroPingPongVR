#pragma once

#include "CoreTypes.h"
#include <vector>

namespace hpp {

struct Vertex {
    Vec3 pos{};
    Vec3 normal{};
    Vec2 uv{};
    Vec4 color{1.0f, 1.0f, 1.0f, 1.0f};
    Vec3 smoothNormal{};
    float jointIdx = -1.0f;
};

static_assert(sizeof(Vertex) == 64, "Vertex deve ter 64 bytes alinhados");

struct MeshData {
    std::vector<Vertex> vertices;
    std::vector<uint16_t> indices;
};

namespace MeshBuilder {

// Contratos base da arquitetura
MeshData CreateBox(Vec3 halfExtents, Vec4 color);
MeshData CreateSphere(float radius, int slices, int stacks, Vec4 color);
MeshData CreateCylinder(float radius, float height, int segments, Vec4 color, bool capped = true);
MeshData CreatePaddleBlade(float rx, float ry, float halfThick,
                           Vec4 forehandColor, Vec4 backhandColor, Vec4 edgeColor);
MeshData CreateTableTop(float halfW, float halfL, float thickness);
MeshData CreateNetMesh(float halfW, float height);
MeshData CreateArenaDojo();
MeshData CreateSunbeamQuads();
MeshData CreateUnitQuad();

// Builders adicionais do Tamura Dojo, raquete e oponentes anime (14 ossos rigidos)
MeshData CreateDojoFloor(float halfExtent = 11.0f);
MeshData CreatePaddleHandle();
MeshData CreateOpponentBody(OpponentId id);
MeshData CreateOpponentChestPlate(OpponentId id);
MeshData CreateOpponentEyesOrGlasses(OpponentId id);
MeshData CreateOpponentAuraShell(OpponentId id);

// Objetos quebraveis & estilhacos cristalinos (Target Smash)
MeshData CreateBottleMesh();
MeshData CreateVaseMesh();
MeshData CreateGlassPaneMesh();
MeshData CreateBullseyeMesh();
MeshData CreateCanMesh();
MeshData CreateBalloonMesh();
MeshData CreateWineGlassMesh();
MeshData CreateLightBulbMesh();
MeshData CreateWatermelonMesh();
MeshData CreateShardMesh();

// Calcula normais suavizadas por posicao para Inverted-Hull sem rachaduras
void ComputeSmoothNormals(MeshData& mesh);

} // namespace MeshBuilder

} // namespace hpp
