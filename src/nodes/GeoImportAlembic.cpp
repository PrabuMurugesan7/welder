#include "GeoExchange.h"

#include <Alembic/AbcCoreFactory/All.h>
#include <Alembic/AbcGeom/All.h>
#include <Alembic/AbcCoreOgawa/All.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <set>

namespace strata::geoexchange {
namespace {

namespace abc = Alembic::AbcGeom;
using geo::M4;
using geo::V3;

size_t attributeIndex(abc::GeometryScope scope, size_t face, size_t corner, size_t vertex) {
    switch (scope) {
        case abc::kConstantScope: return 0;
        case abc::kUniformScope: return face;
        case abc::kFacevaryingScope: return corner;
        case abc::kVertexScope:
        case abc::kVaryingScope: return vertex;
        default: return SIZE_MAX;
    }
}

void append(std::vector<float>& output, const V3& v) {
    output.insert(output.end(), {(float)v.x, (float)v.y, (float)v.z});
}

bool meshAt(const abc::IPolyMeshSchema& schema, const abc::ISampleSelector& selector, const M4& world, geo::Mesh& mesh) {
    const auto sample = schema.getValue(selector);
    const auto points = sample.getPositions();
    const auto indices = sample.getFaceIndices();
    const auto counts = sample.getFaceCounts();
    if (!points || !indices || !counts) return false;

    const auto uvParam = schema.getUVsParam();
    const auto normalParam = schema.getNormalsParam();
    const auto uv = uvParam ? uvParam.getExpandedValue(selector).getVals() : nullptr;
    const auto normals = normalParam ? normalParam.getExpandedValue(selector).getVals() : nullptr;
    const auto linear = world.linear();
    const bool invertible = std::abs(linear.det()) > 1e-15;
    const auto normalMatrix = invertible ? linear.inverse().transposed() : geo::M3();

    size_t corner = 0;
    for (size_t face = 0; face < counts->size(); ++face) {
        // Preserve the adapter for polygon triangulation including concave n-gons.
        if ((*counts)[face] != 3 || indices->size() - corner < 3) return false;
        size_t vertices[3];
        V3 positions[3];
        for (size_t c = 0; c < 3; ++c) {
            const int index = (*indices)[corner + c];
            if (index < 0 || (size_t)index >= points->size()) return false;
            vertices[c] = (size_t)index;
            const auto& p = (*points)[vertices[c]];
            positions[c] = world.point({p.x, p.y, p.z});
        }
        const V3 faceNormal = cam3d::normalize(cam3d::cross(positions[2] - positions[0], positions[1] - positions[0]));
        // Alembic stores clockwise face winding.
        for (size_t c : {0u, 2u, 1u}) {
            append(mesh.P, positions[c]);
            const size_t ni = normals ? attributeIndex(normalParam.getScope(), face, corner + c, vertices[c]) : SIZE_MAX;
            V3 n = faceNormal;
            if (normals && ni < normals->size() && invertible) {
                const auto& source = (*normals)[ni];
                n = cam3d::normalize(normalMatrix * V3{source.x, source.y, source.z});
            }
            append(mesh.N, n);
            const size_t ui = uv ? attributeIndex(uvParam.getScope(), face, corner + c, vertices[c]) : SIZE_MAX;
            if (uv && ui < uv->size()) {
                const auto& source = (*uv)[ui];
                mesh.UV.insert(mesh.UV.end(), {source.x, source.y});
            } else {
                mesh.UV.insert(mesh.UV.end(), {0.5f, 0.5f});
            }
        }
        corner += 3;
    }
    return corner == indices->size();
}

void sampleCamera(const abc::ICameraSchema& schema, const abc::ISampleSelector& selector, const M4& world,
                  const std::string& name, int frame, json& camera) {
    const auto sample = schema.getValue(selector);
    if (camera.is_null()) {
        camera = {{"name", name}, {"near", sample.getNearClippingPlane()},
                  {"far", sample.getFarClippingPlane()}, {"frames", json::array()}};
    }
    const auto r = cam3d::orthonormalize(world.linear());
    const V3 position = world.translation();
    auto rotation = json::array();
    for (const auto& row : r.m)
        for (double value : row) rotation.push_back(value);
    camera["frames"].push_back({{"frame", frame}, {"t", {position.x, position.y, position.z}},
                                {"R", rotation}, {"focal", sample.getFocalLength()},
                                {"haperture", sample.getHorizontalAperture() * 10},
                                {"vaperture", sample.getVerticalAperture() * 10}});
}

bool visit(abc::IObject obj, M4 world, const abc::ISampleSelector& selector, int frame,
           geo::Mesh& mesh, int& objects, std::map<std::string, json>& cameras) {
    const auto visibility = abc::GetVisibilityProperty(obj);
    if (visibility && visibility.getValue(selector) == abc::kVisibilityHidden) return true;
    if (abc::IXform::matches(obj.getHeader())) {
        const abc::IXform xform(obj, abc::kWrapExisting);
        const auto& schema = xform.getSchema();
        const auto sample = schema.getValue(selector);
        const auto source = sample.getMatrix();
        M4 local;
        for (int row = 0; row < 4; ++row)
            for (int col = 0; col < 4; ++col)
                local.m[row][col] = source[col][row];  // Imath stores row-vector transforms.
        world = sample.getInheritsXforms() ? world * local : local;
    } else if (abc::IPolyMesh::matches(obj.getHeader())) {
        if (!meshAt(abc::IPolyMesh(obj, abc::kWrapExisting).getSchema(), selector, world, mesh)) return false;
        ++objects;
    } else if (abc::ICamera::matches(obj.getHeader())) {
        const abc::ICamera camera(obj, abc::kWrapExisting);
        sampleCamera(camera.getSchema(), selector, world, obj.getParent().getName(), frame, cameras[obj.getFullName()]);
    } else if (abc::ISubD::matches(obj.getHeader()) || abc::ICurves::matches(obj.getHeader()) ||
               abc::INuPatch::matches(obj.getHeader())) {
        return false;
    }
    for (size_t i = 0; i < obj.getNumChildren(); ++i)
        if (!visit(obj.getChild(i), world, selector, frame, mesh, objects, cameras)) return false;
    return true;
}

}  // namespace

std::shared_ptr<Imported> importAlembic(const std::string& path, const std::string& dir) {
    try {
        Alembic::AbcCoreFactory::IFactory factory;
        auto archive = factory.getArchive(path);
        if (!archive.valid()) return {};

        auto result = std::make_shared<Imported>();
        result->dir = dir;
        double fps = 0.0, start = 0.0, end = 0.0;
        std::string writer, library, date, description;
        uint32_t api = 0;
        abc::GetArchiveInfo(archive, writer, library, api, date, description, fps);
        abc::GetArchiveStartAndEndTime(archive, start, end);
        if (!std::isfinite(fps) || fps <= 0) {
            fps = 24.0;
            for (uint32_t i = 1; i < archive.getNumTimeSamplings(); ++i) {
                const auto sampling = archive.getTimeSampling(i)->getTimeSamplingType();
                if (sampling.isUniform() && archive.getMaxNumSamplesForTimeSamplingIndex(i) > 1) {
                    fps = 1.0 / sampling.getTimePerCycle();
                    break;
                }
            }
        }
        const double first = std::round(start * fps), last = std::round(end * fps);
        if (!std::isfinite(first) || !std::isfinite(last) || first < INT32_MIN || last >= INT32_MAX ||
            last < first || last - first >= 20000) return {};
        result->fps = fps;
        result->first = (int)first;
        result->last = (int)last;

        std::map<std::string, json> cameras;
            for (int frame = result->first; frame <= result->last; ++frame) {
            const abc::ISampleSelector selector(frame / fps, abc::ISampleSelector::kNearIndex);
            geo::Mesh mesh;
            int objects = 0;
            if (!visit(archive.getTop(), M4(), selector, frame, mesh, objects, cameras)) return {};
            if (!cacheNativeFrame(*result, mesh, frame, objects)) return {};
        }
        for (auto& [path, camera] : cameras) result->cameras.push_back(std::move(camera));
        return result->triangles || !result->cameras.empty() ? result : nullptr;
    } catch (const std::exception&) {
        return {};
    }
}


namespace {

std::string objectName(std::string name) {
    for (auto& c : name)
        if (c == '/') c = '_';
    return name.empty() ? "Object" : name;
}

template<class WriteSample>
void writeFrames(const json& samples, int first, int last, WriteSample write) {
    std::map<int, const json*> keys;
    for (const auto& [frame, value] : samples.items()) keys.emplace(std::stoi(frame), &value);
    if (keys.empty()) throw std::runtime_error("No geometry samples to export");
    auto current = keys.begin();
    for (int frame = first; frame <= last; ++frame) {
        while (std::next(current) != keys.end() && std::next(current)->first <= frame) ++current;
        write(*current->second);
    }
}

void writeTransform(abc::OXform& object, const json& frames, int first, int last, bool camera) {
    writeFrames(frames, first, last, [&](const json& key) {
        const auto& matrix = camera ? key.at("matrix") : key;
        // Jobs store Blender's Z-up matrices. Rotate back to Welder's Y-up world,
        // then transpose for Imath's row-vector convention.
        Imath::M44d basis(1, 0, 0, 0, 0, 0, -1, 0, 0, 1, 0, 0, 0, 0, 0, 1);
        Imath::M44d transform;
        for (int row = 0; row < 4; ++row)
            for (int col = 0; col < 4; ++col)
                transform[row][col] = matrix[col][row].get<double>();
        abc::XformSample sample;
        sample.setMatrix(transform * basis);
        object.getSchema().set(sample);
    });
}

void writeGeometry(abc::OXform& object, const json& data, uint32_t sampling) {
    std::string error;
    const auto mesh = readMesh(data.at("mesh").get<std::string>(), &error);
    if (!mesh || mesh->triangles() > INT32_MAX / 3) throw std::runtime_error(error.empty() ? "Mesh is too large" : error);
    std::vector<Imath::V3f> positions, normals;
    std::vector<Imath::V2f> uv;
    std::vector<int32_t> indices, counts(mesh->triangles(), 3);
    for (size_t tri = 0; tri < mesh->triangles(); ++tri)
        for (size_t corner : {0u, 2u, 1u}) {
            const size_t index = tri * 3 + corner;
            indices.push_back((int32_t)positions.size());
            positions.emplace_back(mesh->P[index * 3], mesh->P[index * 3 + 1], mesh->P[index * 3 + 2]);
            normals.emplace_back(mesh->N[index * 3], mesh->N[index * 3 + 1], mesh->N[index * 3 + 2]);
            uv.emplace_back(mesh->UV[index * 2], mesh->UV[index * 2 + 1]);
        }
    abc::OPolyMesh shape(object, "mesh", sampling);
    abc::OPolyMeshSchema::Sample sample(
        abc::P3fArraySample(positions), abc::Int32ArraySample(indices), abc::Int32ArraySample(counts),
        abc::OV2fGeomParam::Sample(abc::V2fArraySample(uv), abc::kFacevaryingScope),
        abc::ON3fGeomParam::Sample(abc::N3fArraySample(normals), abc::kFacevaryingScope));
    shape.getSchema().set(sample);
}

}  // namespace

bool exportAlembic(const json& job, const std::string& part, std::string* error) {
    try {
        std::ofstream stream(std::filesystem::u8path(part), std::ios::binary | std::ios::trunc);
        if (!stream) throw std::runtime_error("Could not open the Alembic output");
        const int first = job.at("first"), last = job.at("last"), offset = job.at("frame_offset");
        const double fps = job.at("fps");
        if (!std::isfinite(fps) || fps <= 0 || last < first) throw std::runtime_error("Invalid Alembic frame range or FPS");
        {
            auto writer = Alembic::AbcCoreOgawa::WriteArchive()(&stream, abc::MetaData());
            abc::OArchive archive(writer, abc::kWrapExisting, abc::ErrorHandler::kThrowPolicy);
            const auto sampling = archive.addTimeSampling(abc::TimeSampling(1.0 / fps, (first + (double)offset) / fps));
            auto root = archive.getTop();
            std::set<std::string> names;
            auto unique = [&](const json& data) {
                const std::string base = objectName(data.at("name").get<std::string>());
                std::string name = base;
                for (unsigned i = 2; !names.insert(name).second; ++i) name = base + "_" + std::to_string(i);
                return name;
            };
            for (const auto& data : job.at("objects")) {
                abc::OXform object(root, unique(data), sampling);
                writeTransform(object, data.at("frames"), first, last, false);
                writeGeometry(object, data, sampling);
                if (data.contains("visible")) {
                    auto property = abc::CreateVisibilityProperty(object, sampling);
                    writeFrames(data.at("visible"), first, last, [&](const json& visible) {
                        property.set(visible.get<bool>() ? abc::kVisibilityDeferred : abc::kVisibilityHidden);
                    });
                }
            }
            for (const auto& data : job.at("cameras")) {
                abc::OXform object(root, unique(data), sampling);
                writeTransform(object, data.at("frames"), first, last, true);
                abc::OCamera camera(object, "camera", sampling);
                writeFrames(data.at("frames"), first, last, [&](const json& key) {
                    abc::CameraSample sample;
                    sample.setFocalLength(key.at("focal"));
                    sample.setHorizontalAperture(key.at("haperture").get<double>() / 10);
                    sample.setVerticalAperture(key.at("vaperture").get<double>() / 10);
                    sample.setNearClippingPlane(key.at("near"));
                    camera.getSchema().set(sample);
                });
            }
            for (const auto& data : job.at("empties")) {
                abc::OXform object(root, unique(data), sampling);
                writeTransform(object, data.at("frames"), first, last, false);
            }
        }
        stream.close();
        if (!stream) throw std::runtime_error("Could not finish writing the Alembic output");
        return true;
    } catch (const std::exception& ex) {
        if (error) *error = ex.what();
        return false;
    }
}

}  // namespace strata::geoexchange
