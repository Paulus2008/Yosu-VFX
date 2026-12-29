#include "RayStructures.h"

#include "backend/RenderCore/Deep/DeepCompositor.h"
#include "backend/Scene3D/Model/Hash64.h"
#include "backend/Scene3D/Render/RayTree.h"

#include <QVulkanInstance>

#include <algorithm>
#include <cstring>

namespace {

constexpr VkBuildAccelerationStructureFlagsKHR BuildFlags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
// Structures of triangles are made smaller once their size is known (compact()).
constexpr VkBuildAccelerationStructureFlagsKHR flagsOf(VkAccelerationStructureTypeKHR type) {
    return BuildFlags | (type == VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR ? VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_COMPACTION_BIT_KHR : 0U);
}
constexpr VkDeviceSize MostScratch = VkDeviceSize(64) << 20; // built side by side
constexpr std::size_t NodeWords = sizeof(RayTree::Node) / 4;
constexpr std::size_t RowWords = 16; // of a triangle 12, of a body 16 (rays.glsl)
constexpr std::size_t TriangleWords = 12;
// Flags of a body behind its mask (rays.glsl).
constexpr std::uint32_t OpaqueBody = 0x100;
constexpr std::uint32_t CullsBack = 0x200;
constexpr std::uint32_t CullsFront = 0x400;

template <typename Function>
void load(VkDevice device, const char* name, Function* out) {
    *out = reinterpret_cast<Function>(vkGetDeviceProcAddr(device, name));
}
std::uint32_t bitsOf(float value) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof bits);
    return bits;
}

} // namespace

RayStructures::RayStructures(SceneGpu& gpu, bool byGpu) : gpu_(gpu), byGpu_(byGpu && gpu.context().hasRayQueries()) {
    if (!byGpu_) {
        return;
    }
    load(gpu_.device(), "vkCreateAccelerationStructureKHR", &create_);
    load(gpu_.device(), "vkDestroyAccelerationStructureKHR", &destroy_);
    load(gpu_.device(), "vkGetAccelerationStructureBuildSizesKHR", &sizes_);
    load(gpu_.device(), "vkGetAccelerationStructureDeviceAddressKHR", &address_);
    load(gpu_.device(), "vkCmdBuildAccelerationStructuresKHR", &build_);
    load(gpu_.device(), "vkGetBufferDeviceAddress", &bufferAddress_);
    load(gpu_.device(), "vkCmdWriteAccelerationStructuresPropertiesKHR", &measure_);
    load(gpu_.device(), "vkCmdCopyAccelerationStructureKHR", &copy_);
    VkPhysicalDeviceAccelerationStructurePropertiesKHR properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR};
    VkPhysicalDeviceProperties2 all{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    all.pNext = &properties;
    const auto properties2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
        vkGetInstanceProcAddr(gpu_.context().instance()->vkInstance(), "vkGetPhysicalDeviceProperties2"));
    properties2(gpu_.context().physicalDevice(), &all);
    scratchAlignment_ = std::max<VkDeviceSize>(properties.minAccelerationStructureScratchOffsetAlignment, 1);
}

RayStructures::~RayStructures() {
    settle();
    dropSizes();
    for (auto& entry : shapes_) {
        release(&entry.second);
    }
}

void RayStructures::release(RayShape* shape) {
    if (shape->structure) {
        destroy_(gpu_.device(), shape->structure, nullptr);
        shape->structure = VK_NULL_HANDLE;
    }
    gpu_.destroy(shape->buffer);
}

void RayStructures::release(World* world) {
    if (world->structure) {
        destroy_(gpu_.device(), world->structure, nullptr);
    }
    gpu_.destroy(world->buffer);
    gpu_.destroy(world->bodies);
    *world = {};
}

VkBufferUsageFlags RayStructures::meshUsage(bool byGpu) {
    return VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
           (byGpu ? VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR : 0U);
}

VkDeviceAddress RayStructures::addressOf(const GpuBuffer& buffer) const {
    VkBufferDeviceAddressInfo info{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
    info.buffer = buffer.buffer;
    return bufferAddress_(gpu_.device(), &info);
}

bool RayStructures::createStructure(VkAccelerationStructureTypeKHR type, const VkAccelerationStructureGeometryKHR& geometry, std::uint32_t primitives,
                                    GpuBuffer* buffer, VkAccelerationStructureKHR* out, VkDeviceSize* scratch, QString* error) {
    VkAccelerationStructureBuildGeometryInfoKHR info{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
    info.type = type;
    info.flags = flagsOf(type);
    info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    info.geometryCount = 1;
    info.pGeometries = &geometry;
    VkAccelerationStructureBuildSizesInfoKHR sizes{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
    sizes_(gpu_.device(), VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &info, &primitives, &sizes);
    if (!gpu_.createBuffer(sizes.accelerationStructureSize, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                           VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, buffer, error)) {
        return false;
    }
    VkAccelerationStructureCreateInfoKHR create{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
    create.buffer = buffer->buffer;
    create.size = sizes.accelerationStructureSize;
    create.type = type;
    *scratch = (sizes.buildScratchSize + scratchAlignment_ - 1) / scratchAlignment_ * scratchAlignment_;
    return SceneGpu::check(create_(gpu_.device(), &create, nullptr, out), "vkCreateAccelerationStructureKHR", error);
}

bool RayStructures::record(VkCommandBuffer command, std::uint64_t frame, VkAccelerationStructureTypeKHR type, const std::vector<Build>& builds, QString* error) {
    VkDeviceSize largest = 0;
    VkDeviceSize sum = 0;
    for (const Build& build : builds) {
        largest = std::max(largest, build.scratch);
        sum += build.scratch;
    }
    const VkDeviceSize room = std::max(largest, std::min(sum, MostScratch));
    GpuBuffer scratch;
    if (!gpu_.createBuffer(room + scratchAlignment_, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                           VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &scratch, error)) {
        return false;
    }
    const VkDeviceAddress start = (addressOf(scratch) + scratchAlignment_ - 1) / scratchAlignment_ * scratchAlignment_;
    for (std::size_t next = 0; next < builds.size();) {
        std::vector<VkAccelerationStructureBuildGeometryInfoKHR> infos;
        std::vector<const VkAccelerationStructureBuildRangeInfoKHR*> ranges;
        VkDeviceSize taken = 0;
        for (; next < builds.size() && (infos.empty() || taken + builds[next].scratch <= room); ++next) {
            const Build& build = builds[next];
            VkAccelerationStructureBuildGeometryInfoKHR info{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
            info.type = type;
            info.flags = flagsOf(type);
            info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
            info.dstAccelerationStructure = build.structure;
            info.geometryCount = 1;
            info.pGeometries = &build.geometry;
            info.scratchData.deviceAddress = start + taken;
            infos.push_back(info);
            ranges.push_back(&build.range);
            taken += build.scratch;
        }
        build_(command, static_cast<std::uint32_t>(infos.size()), infos.data(), ranges.data());
        DeepCompositor::barrier(command);
    }
    built_ += builds.size();
    gpu_.retire(scratch, frame);
    return true;
}

bool RayStructures::upload(VkCommandBuffer command, std::uint64_t frame, const std::vector<std::uint32_t>& words, GpuBuffer* out, QString* error) {
    const VkDeviceSize bytes = words.size() * sizeof(std::uint32_t);
    GpuBuffer staging;
    if (!gpu_.createBuffer(bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, out, error) ||
        !gpu_.createBuffer(bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, SceneGpu::HostMemory, &staging, error)) {
        return false;
    }
    std::memcpy(staging.mapped, words.data(), bytes);
    const VkBufferCopy region{0, 0, bytes};
    vkCmdCopyBuffer(command, staging.buffer, out->buffer, 1, &region);
    DeepCompositor::barrier(command);
    gpu_.retire(staging, frame);
    return true;
}

bool RayStructures::shapes(VkCommandBuffer command, std::uint64_t frame, const std::vector<Request>& wanted, std::vector<const RayShape*>* out, QString* error) {
    std::vector<Build> builds;
    out->clear();
    for (const Request& request : wanted) {
        Hasher64 hasher(request.mesh->contentHash);
        hasher.add(request.firstIndex);
        hasher.add(request.indices);
        const auto [entry, isNew] = shapes_.try_emplace(hasher.value());
        RayShape& shape = entry->second;
        shape.lastUsed = frame;
        out->push_back(&shape);
        if (!isNew) {
            continue;
        }
        shape.made = frame;
        if (byGpu_) {
            if (builds.empty()) {
                dropSizes();
            }
            Build build;
            build.geometry.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
            build.geometry.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
            build.geometry.flags = VK_GEOMETRY_NO_DUPLICATE_ANY_HIT_INVOCATION_BIT_KHR;
            VkAccelerationStructureGeometryTrianglesDataKHR& triangles = build.geometry.geometry.triangles;
            triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
            const VkDeviceAddress address = addressOf(request.gpu->buffer);
            triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
            triangles.vertexData.deviceAddress = address;
            triangles.vertexStride = 12;
            triangles.maxVertex = static_cast<std::uint32_t>(request.mesh->vertexCount()) - 1;
            triangles.indexType = VK_INDEX_TYPE_UINT32;
            triangles.indexData.deviceAddress = address + request.gpu->indices;
            build.range.primitiveCount = request.indices / 3;
            build.range.primitiveOffset = request.firstIndex * 4;
            if (!createStructure(VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, build.geometry, build.range.primitiveCount, &shape.buffer, &shape.structure,
                                 &build.scratch, error)) {
                return false; // the frame is discarded
            }
            VkAccelerationStructureDeviceAddressInfoKHR info{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR};
            info.accelerationStructure = shape.structure;
            shape.address = address_(gpu_.device(), &info);
            build.structure = shape.structure;
            builds.push_back(build);
            fresh_.push_back(&shape);
        } else {
            const MeshData& mesh = *request.mesh;
            const RayTree tree = RayTree::build(triangleBoxes(mesh, request.firstIndex, request.indices), 4, RayTree::MostDepthOfTriangles);
            shape.triangles = static_cast<std::uint32_t>(tree.nodes.size() * NodeWords);
            std::vector<std::uint32_t> words(shape.triangles + tree.order.size() * TriangleWords);
            std::memcpy(words.data(), tree.nodes.data(), tree.nodes.size() * sizeof(RayTree::Node));
            std::uint32_t* to = words.data() + shape.triangles;
            for (const std::uint32_t triangle : tree.order) {
                const auto corner = [&](std::uint32_t c, std::size_t axis) {
                    return mesh.positions[static_cast<std::size_t>(mesh.indices[request.firstIndex + triangle * 3 + c]) * 3 + axis];
                };
                for (std::size_t axis = 0; axis < 3; ++axis) {
                    to[axis] = bitsOf(corner(0, axis));
                    to[4 + axis] = bitsOf(corner(1, axis) - corner(0, axis));
                    to[8 + axis] = bitsOf(corner(2, axis) - corner(0, axis));
                }
                to[3] = triangle;
                to += TriangleWords;
            }
            ++built_;
            if (!upload(command, frame, words, &shape.buffer, error)) {
                return false;
            }
        }
        bytes_ += shape.buffer.size;
    }
    if (builds.empty()) {
        return true;
    }
    if (!record(command, frame, VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, builds, error)) {
        return false;
    }
    VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    info.queryType = VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR;
    info.queryCount = static_cast<std::uint32_t>(builds.size());
    if (!SceneGpu::check(vkCreateQueryPool(gpu_.device(), &info, nullptr, &smaller_), "vkCreateQueryPool", error)) {
        return false;
    }
    std::vector<VkAccelerationStructureKHR> made;
    for (const Build& build : builds) {
        made.push_back(build.structure);
    }
    vkCmdResetQueryPool(command, smaller_, 0, info.queryCount);
    measure_(command, info.queryCount, made.data(), info.queryType, smaller_, 0);
    return true;
}

bool RayStructures::compact(VkCommandBuffer command, QString* error) {
    std::vector<VkDeviceSize> sizes(fresh_.size());
    if (!smaller_ || !SceneGpu::check(vkGetQueryPoolResults(gpu_.device(), smaller_, 0, static_cast<std::uint32_t>(sizes.size()), sizes.size() * sizeof(VkDeviceSize), sizes.data(),
                                                            sizeof(VkDeviceSize), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT),
                                      "vkGetQueryPoolResults", error)) {
        dropSizes();
        return error->isEmpty();
    }
    for (std::size_t i = 0; i < fresh_.size(); ++i) {
        RayShape& shape = *fresh_[i];
        if (sizes[i] == 0 || sizes[i] + LeastSaved > shape.buffer.size) {
            continue;
        }
        RayShape small;
        VkAccelerationStructureCreateInfoKHR create{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
        create.size = sizes[i];
        create.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
        QString full; // then it stays as large as it is
        if (!gpu_.createBuffer(sizes[i], VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                               VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &small.buffer, &full)) {
            break;
        }
        create.buffer = small.buffer.buffer;
        if (!SceneGpu::check(create_(gpu_.device(), &create, nullptr, &small.structure), "vkCreateAccelerationStructureKHR", &full)) {
            release(&small);
            break;
        }
        VkCopyAccelerationStructureInfoKHR info{VK_STRUCTURE_TYPE_COPY_ACCELERATION_STRUCTURE_INFO_KHR};
        info.src = shape.structure;
        info.dst = small.structure;
        info.mode = VK_COPY_ACCELERATION_STRUCTURE_MODE_COMPACT_KHR;
        copy_(command, &info);
        VkAccelerationStructureDeviceAddressInfoKHR where{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR};
        where.accelerationStructure = small.structure;
        bytes_ = bytes_ - shape.buffer.size + small.buffer.size;
        std::swap(shape.buffer, small.buffer);
        std::swap(shape.structure, small.structure);
        shape.address = address_(gpu_.device(), &where);
        large_.push_back(small);
    }
    DeepCompositor::barrier(command);
    dropSizes();
    return true;
}
void RayStructures::settle() {
    for (RayShape& shape : large_) {
        release(&shape);
    }
    large_.clear();
}
void RayStructures::dropSizes() {
    if (smaller_) {
        vkDestroyQueryPool(gpu_.device(), smaller_, nullptr);
        smaller_ = VK_NULL_HANDLE;
    }
    fresh_.clear();
}

bool RayStructures::crowd(VkCommandBuffer command, std::uint64_t frame, const GpuBuffer& boxes, std::uint32_t count, const float* seen, RayShape* out, QString* error) {
    if (byGpu_) {
        Build build;
        build.geometry.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
        build.geometry.geometryType = VK_GEOMETRY_TYPE_AABBS_KHR;
        build.geometry.flags = VK_GEOMETRY_NO_DUPLICATE_ANY_HIT_INVOCATION_BIT_KHR;
        build.geometry.geometry.aabbs.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_AABBS_DATA_KHR;
        build.geometry.geometry.aabbs.data.deviceAddress = addressOf(boxes);
        build.geometry.geometry.aabbs.stride = 6 * sizeof(float);
        build.range.primitiveCount = count;
        if (!createStructure(VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, build.geometry, count, &out->buffer, &out->structure, &build.scratch, error)) {
            return false;
        }
        VkAccelerationStructureDeviceAddressInfoKHR info{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR};
        info.accelerationStructure = build.structure = out->structure;
        out->address = address_(gpu_.device(), &info);
        return record(command, frame, VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, {build}, error);
    }
    std::vector<RayTree::Box> there;
    std::vector<std::uint32_t> numbers;
    for (std::uint32_t i = 0; i < count; ++i) {
        const float* box = seen + static_cast<std::size_t>(i) * 6;
        if (box[0] <= box[3]) { // not if it is no number
            there.push_back({{box[0], box[1], box[2]}, {box[3], box[4], box[5]}});
            numbers.push_back(i);
        }
    }
    const RayTree tree = RayTree::build(there, 4, RayTree::MostDepthOfTriangles);
    out->triangles = static_cast<std::uint32_t>(tree.nodes.size() * NodeWords);
    std::vector<std::uint32_t> words(std::max<std::size_t>(out->triangles + tree.order.size(), 4));
    std::memcpy(words.data(), tree.nodes.data(), tree.nodes.size() * sizeof(RayTree::Node));
    std::transform(tree.order.begin(), tree.order.end(), words.begin() + out->triangles, [&numbers](std::uint32_t n) { return numbers[n]; });
    ++built_;
    return upload(command, frame, words, &out->buffer, error);
}

bool RayStructures::world(VkCommandBuffer command, std::uint64_t frame, const std::vector<Body>& bodies, World* out, QString* error) {
    if (!byGpu_) {
        std::vector<RayTree::Box> boxes;
        for (const Body& body : bodies) {
            RayTree::Box box{{1e30F, 1e30F, 1e30F}, {-1e30F, -1e30F, -1e30F}};
            for (int corner = 0; corner < 8; ++corner) {
                const Vec3 p = transformPoint(body.model, {(corner & 1) ? body.high.x : body.low.x, (corner & 2) ? body.high.y : body.low.y,
                                                           (corner & 4) ? body.high.z : body.low.z});
                const std::array<float, 3> at{p.x, p.y, p.z};
                for (std::size_t a = 0; a < 3; ++a) {
                    const float margin = 1e-5F * std::max(std::abs(at[a]), 1e-3F); // of the rounding of both transforms
                    box.low[a] = std::min(box.low[a], at[a] - margin);
                    box.high[a] = std::max(box.high[a], at[a] + margin);
                }
            }
            boxes.push_back(box);
        }
        const RayTree tree = RayTree::build(boxes, 1, RayTree::MostDepthOfBodies);
        out->rows = static_cast<std::uint32_t>(tree.nodes.size() * NodeWords);
        std::vector<std::uint32_t> words(std::max<std::size_t>(out->rows + bodies.size() * RowWords, RowWords));
        std::memcpy(words.data(), tree.nodes.data(), tree.nodes.size() * sizeof(RayTree::Node));
        std::uint32_t* to = words.data() + out->rows;
        for (const std::uint32_t index : tree.order) {
            const Body& body = bodies[index];
            const Mat4 back = inverted(body.model);
            for (int row = 0; row < 3; ++row) {
                for (int column = 0; column < 4; ++column) {
                    to[row * 4 + column] = bitsOf(back.at(row, column));
                }
            }
            to[12] = static_cast<std::uint32_t>(body.tree);
            to[13] = body.shape->triangles;
            to[14] = body.draw;
            to[15] = body.mask | (body.opaque ? OpaqueBody : 0U) | (body.culling == CullingMode::Backface ? CullsBack : 0U) |
                     (body.culling == CullingMode::Frontface ? CullsFront : 0U);
            to += RowWords;
        }
        return upload(command, frame, words, &out->buffer, error);
    }
    constexpr VkDeviceSize RowBytes = sizeof(VkAccelerationStructureInstanceKHR);
    if (!gpu_.createBuffer(std::max<VkDeviceSize>(bodies.size(), 1) * RowBytes,
                           VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, SceneGpu::HostMemory,
                           &out->bodies, error)) {
        return false;
    }
    auto* row = static_cast<VkAccelerationStructureInstanceKHR*>(out->bodies.mapped);
    for (const Body& body : bodies) {
        VkAccelerationStructureInstanceKHR instance{};
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 4; ++c) {
                instance.transform.matrix[r][c] = body.model.at(r, c);
            }
        }
        instance.instanceCustomIndex = body.draw & 0xFFFFFFU;
        instance.mask = body.mask & 0xFFU;
        VkGeometryInstanceFlagsKHR flags = body.opaque ? VK_GEOMETRY_INSTANCE_FORCE_OPAQUE_BIT_KHR : VK_GEOMETRY_INSTANCE_FORCE_NO_OPAQUE_BIT_KHR;
        flags |= body.culling == CullingMode::DoubleSided ? VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR
                 : body.culling == CullingMode::Frontface ? VK_GEOMETRY_INSTANCE_TRIANGLE_FLIP_FACING_BIT_KHR
                                                          : 0;
        instance.flags = flags & 0xFFU;
        instance.accelerationStructureReference = body.shape->address;
        *row++ = instance;
    }
    out->rows = 1;
    Build build;
    build.geometry.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    build.geometry.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    build.geometry.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    build.geometry.geometry.instances.data.deviceAddress = addressOf(out->bodies);
    build.range.primitiveCount = static_cast<std::uint32_t>(bodies.size());
    if (!createStructure(VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, build.geometry, build.range.primitiveCount, &out->buffer, &out->structure, &build.scratch,
                         error)) {
        return false;
    }
    build.structure = out->structure;
    return record(command, frame, VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, {build}, error);
}

void RayStructures::discard(std::uint64_t frame) {
    dropSizes();
    for (auto it = shapes_.begin(); it != shapes_.end();) {
        if (it->second.made == frame) {
            bytes_ -= std::min<std::uint64_t>(bytes_, it->second.buffer.size);
            release(&it->second);
            it = shapes_.erase(it);
        } else {
            ++it;
        }
    }
}

void RayStructures::trim(std::uint64_t frame, bool all) {
    while (bytes_ > (all ? 0 : Budget)) {
        const auto oldest = std::min_element(shapes_.begin(), shapes_.end(), [](const auto& a, const auto& b) { return a.second.lastUsed < b.second.lastUsed; });
        if (oldest == shapes_.end() || oldest->second.lastUsed >= frame) {
            return;
        }
        bytes_ -= oldest->second.buffer.size;
        release(&oldest->second); // nothing is under way: whoever traces has waited
        shapes_.erase(oldest);
    }
}
