#include "GeoExchange.h"

#include <ufbx/ufbx.h>

#include <algorithm>
#include <filesystem>

namespace strata::geoexchange {
namespace {
using geo::V3;
using Scene = std::unique_ptr<ufbx_scene, decltype(&ufbx_free_scene)>;
V3 vector(ufbx_vec3 value) { return {value.x, value.y, value.z}; }
void append(std::vector<float>& output, const V3& value) {
    output.insert(output.end(), {(float)value.x, (float)value.y, (float)value.z});
}

void appendMesh(const ufbx_node& node, geo::Mesh& result) {
    const auto* mesh = node.mesh;
    if (!mesh || !node.visible || !mesh->vertex_position.exists) return;
    const auto world = node.geometry_to_world;
    const auto normalMatrix = ufbx_matrix_for_normals(&world);
    std::vector<uint32_t> corners(mesh->max_face_triangles * 3);
    for (const auto face : mesh->faces) {
        size_t triangles = ufbx_triangulate_face(corners.data(), corners.size(), mesh, face);
        for (size_t c = 0; c < triangles * 3; c += 3) {
            V3 points[3];
            for (size_t v = 0; v < 3; ++v) {
                const auto position = ufbx_get_vertex_vec3(&mesh->vertex_position, corners[c + v]);
                points[v] = vector(ufbx_transform_position(&world, position));
            }
            const V3 faceNormal = cam3d::normalize(cam3d::cross(points[1] - points[0], points[2] - points[0]));
            if (cam3d::dot(faceNormal, faceNormal) == 0) continue;
            for (size_t v = 0; v < 3; ++v) {
                const auto index = corners[c + v];
                append(result.P, points[v]);
                V3 n = faceNormal;
                if (mesh->vertex_normal.exists) {
                    const auto normal = ufbx_get_vertex_vec3(&mesh->vertex_normal, index);
                    const auto transformed = cam3d::normalize(vector(ufbx_transform_direction(&normalMatrix, normal)));
                    if (cam3d::dot(transformed, transformed) > 0) n = transformed;
                }
                append(result.N, n);
                if (mesh->vertex_uv.exists) {
                    const auto uv = ufbx_get_vertex_vec2(&mesh->vertex_uv, index);
                    result.UV.insert(result.UV.end(), {(float)uv.x, (float)uv.y});
                } else {
                    result.UV.insert(result.UV.end(), {0.5f, 0.5f});
                }
            }
        }
    }
}
}  // namespace

std::shared_ptr<Imported> importFbxGeometry(const std::string& path, const std::string& dir) {
    ufbx_load_opts options{};
    options.target_axes = ufbx_axes_right_handed_y_up;
    options.target_unit_meters = 1.0;
    options.space_conversion = UFBX_SPACE_CONVERSION_ADJUST_TRANSFORMS;
    Scene model(ufbx_load_file(path.c_str(), &options, nullptr), ufbx_free_scene);
    if (!model || model->cameras.count || model->lights.count || model->nurbs_surfaces.count ||
        model->nurbs_curves.count || model->skin_deformers.count || model->blend_deformers.count ||
        model->cache_deformers.count || model->anim_stacks.count > 1) return {};

    auto result = std::make_shared<Imported>();
    result->dir = dir;
    result->fps = model->settings.frames_per_second > 0 ? model->settings.frames_per_second : 24.0;
    const bool animated = model->anim && model->anim_curves.count;
    if (animated) {
        const double first = std::round(model->anim->time_begin * result->fps);
        const double last = std::round(model->anim->time_end * result->fps);
        if (!std::isfinite(first) || !std::isfinite(last) || first < INT32_MIN || last >= INT32_MAX ||
            last < first || last - first >= 20000) return {};
        result->first = (int)first;
        result->last = (int)last;
    }
    for (int frame = result->first; frame <= result->last; ++frame) {
        Scene evaluated(nullptr, ufbx_free_scene);
        if (animated) {
            evaluated.reset(ufbx_evaluate_scene(model.get(), model->anim, frame / result->fps, nullptr, nullptr));
            if (!evaluated) return {};
        }
        const auto& scene = evaluated ? *evaluated : *model;
        geo::Mesh mesh;
        int objects = 0;
        for (const auto* node : scene.nodes) {
            const auto before = mesh.triangles();
            appendMesh(*node, mesh);
            if (mesh.triangles() > before) ++objects;
        }
        if (!cacheNativeFrame(*result, mesh, frame, objects)) return {};
    }
    return result->triangles ? result : nullptr;
}
}  // namespace strata::geoexchange
