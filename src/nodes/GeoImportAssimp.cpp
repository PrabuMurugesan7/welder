#include "GeoExchange.h"

#include <assimp/Exporter.hpp>
#include <assimp/Importer.hpp>
#include <assimp/postprocess.h>
#include <assimp/scene.h>

#include <filesystem>
#include <fstream>

namespace strata::geoexchange {
namespace {

using geo::M4;
using geo::V3;

M4 matrix(const aiMatrix4x4& source) {
    M4 result;
    for (unsigned row = 0; row < 4; ++row)
        for (unsigned col = 0; col < 4; ++col)
            result.m[row][col] = source[row][col];
    return result;
}

V3 vector(const aiVector3D& value) { return {value.x, value.y, value.z}; }

void append(std::vector<float>& dst, const V3& value) {
    dst.insert(dst.end(), {(float)value.x, (float)value.y, (float)value.z});
}

void appendMesh(const aiMesh& source, const M4& world, geo::Mesh& result) {
    auto linear = world.linear();
    const bool invertible = std::abs(linear.det()) > 1e-15;
    const auto normalMatrix = invertible ? linear.inverse().transposed() : geo::M3();
    for (unsigned i = 0; i < source.mNumFaces; ++i) {
        const auto& face = source.mFaces[i];
        if (face.mNumIndices != 3) continue;
        V3 points[3];
        for (int c = 0; c < 3; ++c)
            points[c] = world.point(vector(source.mVertices[face.mIndices[c]]));
        const V3 faceNormal = cam3d::normalize(cam3d::cross(points[1] - points[0], points[2] - points[0]));
        if (cam3d::dot(faceNormal, faceNormal) == 0) continue;
        for (int c = 0; c < 3; ++c) {
            const unsigned index = face.mIndices[c];
            append(result.P, points[c]);
            append(result.N, invertible && source.HasNormals()
                                 ? cam3d::normalize(normalMatrix * vector(source.mNormals[index]))
                                 : faceNormal);
            if (source.HasTextureCoords(0)) {
                const auto& uv = source.mTextureCoords[0][index];
                // Assimp's glTF importer converts texture coordinates to its bottom-left convention.
                result.UV.insert(result.UV.end(), {uv.x, uv.y});
            } else {
                result.UV.insert(result.UV.end(), {0.5f, 0.5f});
            }
        }
    }
}

void appendNode(const aiScene& scene, const aiNode& node, const M4& parent, geo::Mesh& mesh, int& objects) {
    const M4 world = parent * matrix(node.mTransformation);
    const auto before = mesh.triangles();
    for (unsigned n = 0; n < node.mNumMeshes; ++n)
        appendMesh(*scene.mMeshes[node.mMeshes[n]], world, mesh);
    if (mesh.triangles() != before) ++objects;
    for (unsigned n = 0; n < node.mNumChildren; ++n)
        appendNode(scene, *node.mChildren[n], world, mesh, objects);
}

}  // namespace

std::shared_ptr<Imported> importStaticGltf(const std::string& path, const std::string& dir) {
    Assimp::Importer importer;
    const aiScene* scene = importer.ReadFile(path, aiProcess_Triangulate | aiProcess_ValidateDataStructure);
    if (!scene || !scene->mRootNode || scene->HasAnimations() || scene->HasCameras() || scene->HasLights()) return {};
    for (unsigned n = 0; n < scene->mNumMeshes; ++n)
        if (scene->mMeshes[n]->HasBones() || scene->mMeshes[n]->mNumAnimMeshes) return {};

    auto result = std::make_shared<Imported>();
    geo::Mesh mesh;
    int objects = 0;
    appendNode(*scene, *scene->mRootNode, M4(), mesh, objects);
    result->dir = dir;
    result->fps = 24.0;
    if (!mesh.triangles() || !cacheNativeFrame(*result, mesh, 1, objects)) return {};
    return result;
}


bool exportStaticFbx(const json& job, const std::string& part, std::string* error) {
    try {
        aiScene scene;
        scene.mRootNode = new aiNode("Scene");
        scene.mMetaData = aiMetadata::Alloc(1);
        scene.mMetaData->Set(0, "UnitScaleFactor", 100.0);
        scene.mNumMaterials = 1;
        scene.mMaterials = new aiMaterial*[1]{new aiMaterial()};

        const auto& objects = job.at("objects");
        const auto count = static_cast<unsigned>(objects.size());
        scene.mNumMeshes = count;
        scene.mMeshes = new aiMesh*[count]{};
        scene.mRootNode->mNumChildren = count;
        scene.mRootNode->mChildren = new aiNode*[count]{};
        for (unsigned i = 0; i < count; ++i) {
            const auto& object = objects[i];
            std::string detail;
            const auto source = readMesh(object.at("mesh").get<std::string>(), &detail);
            if (!source || source->triangles() > UINT32_MAX / 3) throw std::runtime_error(detail.empty() ? "Mesh is too large" : detail);
            auto* mesh = scene.mMeshes[i] = new aiMesh();
            mesh->mName.Set(object.at("name").get<std::string>());
            mesh->mPrimitiveTypes = aiPrimitiveType_TRIANGLE;
            mesh->mNumVertices = static_cast<unsigned>(source->triangles() * 3);
            mesh->mVertices = new aiVector3D[mesh->mNumVertices];
            mesh->mNormals = new aiVector3D[mesh->mNumVertices];
            mesh->mTextureCoords[0] = new aiVector3D[mesh->mNumVertices];
            mesh->mNumUVComponents[0] = 2;
            for (unsigned v = 0; v < mesh->mNumVertices; ++v) {
                mesh->mVertices[v] = {source->P[3*v], source->P[3*v+1], source->P[3*v+2]};
                mesh->mNormals[v] = {source->N[3*v], source->N[3*v+1], source->N[3*v+2]};
                mesh->mTextureCoords[0][v] = {source->UV[2*v], source->UV[2*v+1], 0};
            }
            mesh->mNumFaces = static_cast<unsigned>(source->triangles());
            mesh->mFaces = new aiFace[mesh->mNumFaces];
            for (unsigned f = 0; f < mesh->mNumFaces; ++f) {
                mesh->mFaces[f].mNumIndices = 3;
                mesh->mFaces[f].mIndices = new unsigned[3]{f*3, f*3+1, f*3+2};
            }
            auto* node = scene.mRootNode->mChildren[i] = new aiNode(mesh->mName.C_Str());
            node->mParent = scene.mRootNode;
            node->mNumMeshes = 1;
            node->mMeshes = new unsigned[1]{i};
            const auto& transform = object.at("frames").begin().value();
            for (unsigned c = 0; c < 4; ++c) {
                node->mTransformation[0][c] = transform[0][c].get<float>();
                node->mTransformation[1][c] = transform[2][c].get<float>();
                node->mTransformation[2][c] = -transform[1][c].get<float>();
                node->mTransformation[3][c] = transform[3][c].get<float>();
            }
        }
        Assimp::Exporter converter;
        const auto* blob = converter.ExportToBlob(&scene, "fbx");
        if (!blob || blob->next) throw std::runtime_error(converter.GetErrorString());
        std::ofstream output(std::filesystem::u8path(part), std::ios::binary | std::ios::trunc);
        output.write(static_cast<const char*>(blob->data), blob->size);
        output.close();
        if (!output) throw std::runtime_error("Could not write the FBX output");
        return true;
    } catch (const std::exception& ex) {
        if (error) *error = ex.what();
        return false;
    }
}

}  // namespace strata::geoexchange
