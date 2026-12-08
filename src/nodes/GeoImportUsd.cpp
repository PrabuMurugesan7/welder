#include "GeoExchange.h"

#include <pxr/base/tf/stringUtils.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/xform.h>

#include <set>
#include <pxr/usd/usd/primRange.h>
#include <pxr/usd/usdGeom/camera.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/metrics.h>
#include <pxr/usd/usdGeom/primvarsAPI.h>
#include <pxr/usd/usdGeom/xformCache.h>
#include <pxr/usd/usdLux/lightAPI.h>

namespace strata::geoexchange {
namespace {
namespace usd = pxr;
using geo::M4;
using geo::V3;

M4 matrix(const usd::GfMatrix4d& source) {
    M4 result;
    for (int row = 0; row < 4; ++row)
        for (int col = 0; col < 4; ++col)
            result.m[row][col] = source[col][row];
    return result;
}

size_t indexOf(const usd::TfToken& interpolation, size_t vertex, size_t face, size_t corner) {
    const auto& t = *usd::UsdGeomTokens;
    if (interpolation == t.vertex || interpolation == t.varying) return vertex;
    if (interpolation == t.faceVarying) return corner;
    if (interpolation == t.uniform) return face;
    if (interpolation == t.constant) return 0;
    return SIZE_MAX;
}

void append(std::vector<float>& output, const V3& value) {
    output.insert(output.end(), {(float)value.x, (float)value.y, (float)value.z});
}

bool meshAt(const usd::UsdGeomMesh& source, usd::UsdTimeCode time, const M4& world, geo::Mesh& mesh) {
    const auto& t = *usd::UsdGeomTokens;
    usd::VtVec3fArray points, normals;
    usd::VtVec2fArray uv;
    usd::VtIntArray counts, indices, holes;
    usd::TfToken orientation, subdivision;
    if (!source.GetPointsAttr().Get(&points, time) ||
        !source.GetFaceVertexCountsAttr().Get(&counts, time) ||
        !source.GetFaceVertexIndicesAttr().Get(&indices, time)) return false;
    source.GetOrientationAttr().Get(&orientation, time);
    source.GetSubdivisionSchemeAttr().Get(&subdivision, time);
    source.GetHoleIndicesAttr().Get(&holes, time);
    if ((subdivision != t.none && !subdivision.IsEmpty()) || !holes.empty()) return false;

    const auto primvars = usd::UsdGeomPrimvarsAPI(source.GetPrim());
    const auto uvPrimvar = primvars.FindPrimvarWithInheritance(usd::TfToken("st"));
    if (uvPrimvar && !uvPrimvar.ComputeFlattened(&uv, time)) return false;
    const auto normalPrimvar = primvars.FindPrimvarWithInheritance(usd::TfToken("normals"));
    if (normalPrimvar) {
        if (!normalPrimvar.ComputeFlattened(&normals, time)) return false;
    } else {
        source.GetNormalsAttr().Get(&normals, time);
    }
    const auto normalScope = normalPrimvar ? normalPrimvar.GetInterpolation() : source.GetNormalsInterpolation();
    const auto uvScope = uvPrimvar ? uvPrimvar.GetInterpolation() : t.constant;
    const auto linear = world.linear();
    const bool invertible = std::abs(linear.det()) > 1e-15;
    const auto normalMatrix = invertible ? linear.inverse().transposed() : geo::M3();

    size_t offset = 0;
    for (size_t face = 0; face < counts.size(); ++face) {
        const int count = counts[face];
        if (count < 3 || (size_t)count > indices.size() - offset) return false;
        std::vector<V3> positions;
        positions.reserve(count);
        for (int c = 0; c < count; ++c) {
            const int i = indices[offset + c];
            if (i < 0 || (size_t)i >= points.size()) return false;
            const auto& p = points[i];
            positions.push_back(world.point({p[0], p[1], p[2]}));
        }
        // Use a fan only for convex polygons. Preserve the existing bridge for concave faces.
        V3 firstNormal;
        for (int c = 0; c < count; ++c) {
            const V3 normal = cam3d::cross(positions[(c + 1) % count] - positions[c],
                                          positions[(c + 2) % count] - positions[(c + 1) % count]);
            if (cam3d::dot(firstNormal, normal) < 0) return false;
            if (cam3d::dot(firstNormal, firstNormal) == 0) firstNormal = normal;
        }
        for (int c = 1; c + 1 < count; ++c) {
            const int order[] = {0, orientation == t.leftHanded ? c + 1 : c, orientation == t.leftHanded ? c : c + 1};
            const auto faceNormal = cam3d::normalize(cam3d::cross(positions[order[1]] - positions[0], positions[order[2]] - positions[0]));
            if (cam3d::dot(faceNormal, faceNormal) == 0) continue;
            for (int corner : order) {
                const size_t vertex = indices[offset + corner];
                append(mesh.P, positions[corner]);
                V3 n = faceNormal;
                const auto ni = indexOf(normalScope, vertex, face, offset + corner);
                if (ni < normals.size() && invertible) {
                    const auto& value = normals[ni];
                    n = cam3d::normalize(normalMatrix * V3{value[0], value[1], value[2]});
                }
                append(mesh.N, n);
                const auto ui = indexOf(uvScope, vertex, face, offset + corner);
                if (ui < uv.size()) mesh.UV.insert(mesh.UV.end(), {uv[ui][0], uv[ui][1]});
                else mesh.UV.insert(mesh.UV.end(), {0.5f, 0.5f});
            }
        }
        offset += count;
    }
    return offset == indices.size();
}

}  // namespace

std::shared_ptr<Imported> importUsdGeometry(const std::string& path, const std::string& dir) {
    const auto stage = usd::UsdStage::Open(path);
    if (!stage) return {};
    const auto& t = *usd::UsdGeomTokens;
    const auto up = usd::UsdGeomGetStageUpAxis(stage);
    const M4 basis = up == t.z ? M4::rotation(geo::M3::rotX(-90)) : M4();
    std::vector<usd::UsdGeomMesh> meshes;
    std::vector<usd::UsdGeomCamera> cameras;
    for (const auto& prim : stage->Traverse()) {
        if (prim.IsA<usd::UsdGeomMesh>()) meshes.emplace_back(prim);
        else if (prim.IsA<usd::UsdGeomCamera>()) cameras.emplace_back(prim);
        else if (prim.HasAPI<usd::UsdLuxLightAPI>() ||
                 prim.IsInstance() || prim.GetTypeName() == usd::TfToken("PointInstancer") ||
                 prim.GetTypeName() == usd::TfToken("BasisCurves")) return {};
    }
    if (meshes.empty() && cameras.empty()) return {};

    auto result = std::make_shared<Imported>();
    result->dir = dir;
    result->fps = stage->GetFramesPerSecond();
    const bool animated = stage->HasAuthoredTimeCodeRange();
    const double timePerFrame = stage->GetTimeCodesPerSecond() / result->fps;
    if (!std::isfinite(timePerFrame) || timePerFrame <= 0) return {};
    if (animated) {
        const double first = std::round(stage->GetStartTimeCode() / timePerFrame);
        const double last = std::round(stage->GetEndTimeCode() / timePerFrame);
        if (!std::isfinite(first) || !std::isfinite(last) || first < INT32_MIN || last >= INT32_MAX ||
            last < first || last - first >= 20000) return {};
        result->first = (int)first;
        result->last = (int)last;
    }
    for (size_t n = 0; n < cameras.size(); ++n) result->cameras.push_back(nullptr);
    for (int frame = result->first; frame <= result->last; ++frame) {
        const auto time = animated ? usd::UsdTimeCode(frame * timePerFrame) : usd::UsdTimeCode::Default();
        usd::UsdGeomXformCache transforms(time);
        geo::Mesh mesh;
        int objects = 0;
        for (const auto& obj : meshes) {
            if (obj.ComputeVisibility(time) == t.invisible) continue;
            const auto before = mesh.triangles();
            if (!meshAt(obj, time, basis * matrix(transforms.GetLocalToWorldTransform(obj.GetPrim())), mesh)) return {};
            if (mesh.triangles() > before) ++objects;
        }
        if (!cacheNativeFrame(*result, mesh, frame, objects)) return {};
        for (size_t n = 0; n < cameras.size(); ++n) {
            const auto& camera = cameras[n];
            usd::TfToken projection;
            if (!camera.GetProjectionAttr().Get(&projection, time) || projection != t.perspective) return {};
            float focal = 0, horizontal = 0, vertical = 0;
            usd::GfVec2f clipping;
            if (!camera.GetFocalLengthAttr().Get(&focal, time) ||
                !camera.GetHorizontalApertureAttr().Get(&horizontal, time) ||
                !camera.GetVerticalApertureAttr().Get(&vertical, time) ||
                !camera.GetClippingRangeAttr().Get(&clipping, time)) return {};
            auto& info = result->cameras[n];
            if (info.is_null()) info = {{"name", camera.GetPrim().GetName().GetString()},
                {"near", clipping[0]}, {"far", clipping[1]}, {"frames", json::array()}};
            const auto world = basis * matrix(transforms.GetLocalToWorldTransform(camera.GetPrim()));
            const auto r = cam3d::orthonormalize(world.linear());
            const auto position = world.translation();
            auto rotation = json::array();
            for (const auto& row : r.m)
                for (double value : row) rotation.push_back(value);
            info["frames"].push_back({{"frame", frame}, {"t", {position.x, position.y, position.z}},
                {"R", rotation}, {"focal", focal}, {"haperture", horizontal}, {"vaperture", vertical}});
        }
    }
    return result->triangles || !cameras.empty() ? result : nullptr;
}


namespace {
bool writeTransforms(const usd::UsdGeomXformable& prim, const json& frames, int offset, bool camera) {
    const auto op = prim.AddTransformOp();
    if (!op) return false;
    const usd::GfMatrix4d basis(1,0,0,0, 0,0,-1,0, 0,1,0,0, 0,0,0,1);
    for (const auto& [frame, data] : frames.items()) {
        const auto& source = camera ? data.at("matrix") : data;
        usd::GfMatrix4d transform(1.0);
        for (int row = 0; row < 4; ++row)
            for (int col = 0; col < 4; ++col)
                transform[row][col] = source[col][row].get<double>();
        if (!op.Set(transform * basis, usd::UsdTimeCode(std::stod(frame) + offset))) return false;
    }
    return true;
}

bool writeMesh(usd::UsdGeomMesh shape, const geo::Mesh& source) {
    const size_t count = source.triangles() * 3;
    if (count > INT32_MAX) return false;
    usd::VtVec3fArray points(count), normals(count);
    usd::VtVec2fArray uv(count);
    usd::VtIntArray counts(source.triangles(), 3), indices(count);
    for (size_t i = 0; i < count; ++i) {
        indices[i] = (int)i;
        points[i] = {source.P[3*i], source.P[3*i+1], source.P[3*i+2]};
        normals[i] = {source.N[3*i], source.N[3*i+1], source.N[3*i+2]};
        uv[i] = {source.UV[2*i], source.UV[2*i+1]};
    }
    const auto& t = *usd::UsdGeomTokens;
    auto st = usd::UsdGeomPrimvarsAPI(shape.GetPrim()).CreatePrimvar(
        usd::TfToken("st"), usd::SdfValueTypeNames->TexCoord2fArray, t.faceVarying);
    return shape.CreateSubdivisionSchemeAttr().Set(t.none) && shape.CreatePointsAttr().Set(points) &&
           shape.CreateFaceVertexIndicesAttr().Set(indices) && shape.CreateFaceVertexCountsAttr().Set(counts) &&
           shape.CreateNormalsAttr().Set(normals) && shape.SetNormalsInterpolation(t.faceVarying) && st.Set(uv);
}
}  // namespace

bool exportUsdGeometry(const json& job, const std::string& part, std::string* error) {
    try {
        const auto stage = usd::UsdStage::CreateNew(part);
        if (!stage) throw std::runtime_error("Could not create the USD layer");
        const auto root = usd::UsdGeomXform::Define(stage, usd::SdfPath("/Scene"));
        const auto& t = *usd::UsdGeomTokens;
        usd::UsdGeomSetStageUpAxis(stage, t.y);
        usd::UsdGeomSetStageMetersPerUnit(stage, 1.0);
        stage->SetDefaultPrim(root.GetPrim());
        const double fps = job.at("fps");
        const int offset = job.at("frame_offset");
        stage->SetFramesPerSecond(fps);
        stage->SetTimeCodesPerSecond(fps);
        stage->SetStartTimeCode(job.at("first").get<double>() + offset);
        stage->SetEndTimeCode(job.at("last").get<double>() + offset);
        std::set<std::string> names;
        auto unique = [&](const json& data) {
            const std::string base = usd::TfMakeValidIdentifier(data.at("name").get<std::string>());
            std::string name = base;
            for (int i = 2; !names.insert(name).second; ++i) name = base + "_" + std::to_string(i);
            return root.GetPath().AppendChild(usd::TfToken(name));
        };
        for (const auto& data : job.at("objects")) {
            const auto object = usd::UsdGeomXform::Define(stage, unique(data));
            const auto shape = usd::UsdGeomMesh::Define(stage, object.GetPath().AppendChild(usd::TfToken("mesh")));
            std::string detail;
            const auto mesh = readMesh(data.at("mesh").get<std::string>(), &detail);
            if (!mesh || !writeMesh(shape, *mesh) || !writeTransforms(object, data.at("frames"), offset, false))
                throw std::runtime_error(detail.empty() ? "Could not author USD mesh data" : detail);
            if (data.contains("visible")) {
                auto visibility = shape.CreateVisibilityAttr();
                for (const auto& [frame, value] : data.at("visible").items())
                    if (!visibility.Set(value.get<bool>() ? t.inherited : t.invisible, usd::UsdTimeCode(std::stod(frame) + offset)))
                        throw std::runtime_error("Could not author USD mesh visibility");
            }
        }
        for (const auto& data : job.at("cameras")) {
            const auto camera = usd::UsdGeomCamera::Define(stage, unique(data));
            if (!writeTransforms(camera, data.at("frames"), offset, true)) throw std::runtime_error("Could not author USD camera transform");
            for (const auto& [frame, key] : data.at("frames").items()) {
                const auto time = usd::UsdTimeCode(std::stod(frame) + offset);
                const float near = key.at("near");
                if (!camera.CreateFocalLengthAttr().Set(key.at("focal").get<float>(), time) ||
                    !camera.CreateHorizontalApertureAttr().Set(key.at("haperture").get<float>(), time) ||
                    !camera.CreateVerticalApertureAttr().Set(key.at("vaperture").get<float>(), time) ||
                    !camera.CreateClippingRangeAttr().Set(usd::GfVec2f(near, 1000000.0f), time))
                    throw std::runtime_error("Could not author USD camera properties");
            }
        }
        for (const auto& data : job.at("empties")) {
            const auto object = usd::UsdGeomXform::Define(stage, unique(data));
            if (!writeTransforms(object, data.at("frames"), offset, false)) throw std::runtime_error("Could not author USD axis transform");
        }
        if (!stage->GetRootLayer()->Save()) throw std::runtime_error("Could not save the USD layer");
        return true;
    } catch (const std::exception& ex) {
        if (error) *error = ex.what();
        return false;
    }
}

}  // namespace strata::geoexchange
