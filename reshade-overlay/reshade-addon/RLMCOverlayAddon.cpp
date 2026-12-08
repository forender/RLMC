#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX 1 // Prevent Windows min/max macros from expanding std::min/std::max.
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <reshade.hpp>
#include "../../rlmc_geometry_test_protocol.h"
#include "../../rlmc_visual_protocol.h"
#include "../../rlmc_collision_protocol.h"
#include "../../rlmc_shared_memory_mailbox.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstddef>
#include <cmath>
#include <chrono>
#include <cstring>
#include <deque>
#include <fstream>
#include <memory>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#pragma comment(lib, "Ws2_32.lib")

namespace {
constexpr bool kEnableLegacyPipelineDiagnostics = false;
constexpr uint32_t kWidth = 1920;
constexpr uint32_t kHeight = 1080;
constexpr uint32_t kLayerCount = 1;
constexpr uint32_t kVersion = 1;
constexpr uint32_t kMagic = 0x374D4C52; // little-endian bytes "RLM7"
constexpr uint64_t kMagicVersion = (uint64_t(kVersion) << 32) | uint64_t(kMagic);
constexpr uint32_t kHeaderBytes = 64;
constexpr uint32_t kSlotHeaderBytes = 64;
constexpr size_t kLayerBytes = size_t(kWidth) * size_t(kHeight) * 4u;
constexpr size_t kPayloadBytes = kLayerBytes * kLayerCount;
constexpr size_t kSlotBytes = size_t(kSlotHeaderBytes) + kPayloadBytes;
constexpr size_t kMappingBytes = size_t(kHeaderBytes) + kSlotBytes * 3u;
constexpr size_t kFrameHistoryCount = 1;
static_assert(kLayerBytes == 8'294'400u, "RLM7 image size mismatch");
static_assert(kPayloadBytes == 8'294'400u, "RLM7 payload size mismatch");
static_assert(kSlotBytes == 8'294'464u, "RLM7 slot size mismatch");
static_assert(kMappingBytes == 24'883'456u, "RLM7 mapping size mismatch");
static_assert((kHeaderBytes % 8u) == 0u && (kSlotBytes % 8u) == 0u,
              "RLM7 interlocked fields must remain 64-bit aligned");
constexpr std::array<const char *, kLayerCount> kTextureNames = { "RLMCOverlayTex" };

struct Frame {
    uint64_t epoch{};
    uint64_t sequence{};
    uint64_t captureUnixMillis{};
    std::array<std::vector<uint8_t>, kLayerCount> layers;
};

struct MappedFrameRegion {
    HANDLE mapping = nullptr;
    HANDLE readyEvent = nullptr;
    uint8_t *view = nullptr;
};

constexpr wchar_t kMappingName[] = L"Local\\RLMC_FrameBuffer_RLM7_v1";
constexpr wchar_t kReadyEventName[] = L"Local\\RLMC_FrameBuffer_RLM7_v1_Ready";

std::atomic<bool> g_stop{ false };
std::atomic<bool> g_started{ false };
std::mutex g_frame_mutex;
std::deque<std::shared_ptr<const Frame>> g_frame_history;
// Keep only the newest complete HUD+HAND image; the camera has no image-timestamp lockstep.
std::array<std::shared_ptr<Frame>, 3> g_frame_pool{};
std::mutex g_log_mutex;

void Log(const char *message) {
    char temp[MAX_PATH]{};
    const DWORD n = GetTempPathA(MAX_PATH, temp);
    if (n == 0 || n >= MAX_PATH) return;
    std::string path(temp); path += "rlmc-reshade-addon.log";
    std::string previous(temp); previous += "rlmc-reshade-addon.previous.log";
    constexpr DWORD kMaxLogBytes = 1024u * 1024u;
    std::lock_guard<std::mutex> lock(g_log_mutex);
    static bool sessionInitialized = false;
    auto rotate = [&]() {
        DeleteFileA(previous.c_str());
        if (GetFileAttributesA(path.c_str()) != INVALID_FILE_ATTRIBUTES)
            MoveFileExA(path.c_str(), previous.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    };
    if (!sessionInitialized) {
        // Start each game/add-on session with a clean current log; keep only the previous session.
        rotate();
        sessionInitialized = true;
    } else {
        WIN32_FILE_ATTRIBUTE_DATA attributes{};
        if (GetFileAttributesExA(path.c_str(), GetFileExInfoStandard, &attributes)) {
            ULARGE_INTEGER bytes{};
            bytes.HighPart = attributes.nFileSizeHigh;
            bytes.LowPart = attributes.nFileSizeLow;
            if (bytes.QuadPart >= kMaxLogBytes) rotate();
        }
    }
    std::ofstream out(path, std::ios::app);
    if (out) out << message << "\n";
}

// Used by the Stage 5 TCP geometry-packet freshness check below.
uint64_t UnixTimeMillis();


// Stage 1/2 observe Rocket League render-pipeline state. Stage 4 adds one guarded
// test draw into the selected HDR scene target; all unrelated game state is restored.
struct Stage1DepthResourceProbe {
    uint64_t resource_handle = 0;
    uint32_t width = 0, height = 0, depth_or_layers = 0, levels = 0, samples = 1;
    uint32_t resource_type_value = 0, resource_format = 0, view_format = 0, usage = 0;
    std::atomic<bool> alive{ true };
    std::atomic<uint64_t> bind_count{ 0 }, draw_count{ 0 }, indexed_draw_count{ 0 };
    std::atomic<uint64_t> submitted_vertices_or_indices{ 0 };
    std::atomic<uint64_t> clear_count{ 0 }, clear_to_zero_count{ 0 }, clear_to_one_count{ 0 }, clear_other_count{ 0 };
    std::atomic<uint32_t> last_clear_depth_bits{ 0x3f800000u };
};

std::mutex g_stage1_probe_mutex;
std::unordered_map<uint64_t, std::unique_ptr<Stage1DepthResourceProbe>> g_stage1_depth_resources;
std::unordered_map<const reshade::api::command_list *, Stage1DepthResourceProbe *> g_stage1_command_depth;
std::unordered_set<uint64_t> g_stage1_seen_color_resources;
std::unordered_set<uint64_t> g_stage1_ignored_small_depth_resources;
size_t g_stage1_logged_color_count = 0;
size_t g_stage1_logged_depth_count = 0;
std::atomic<uint64_t> g_stage1_last_report_tick{ 0 };
std::atomic<bool> g_stage1_probe_header_logged{ false };
thread_local const reshade::api::command_list *g_stage1_tls_command_list = nullptr;
thread_local Stage1DepthResourceProbe *g_stage1_tls_depth_probe = nullptr;
constexpr size_t kStage1MaxColorTargetLogs = 40;
constexpr size_t kStage1MaxDepthTargetLogs = 64;
constexpr uint32_t kStage1MinDepthWidth = 256;
constexpr uint32_t kStage1MinDepthHeight = 256;
constexpr uint32_t kStage1MinColorWidth = 640;
constexpr uint32_t kStage1MinColorHeight = 360;

// Stage 2 correlates color render-target views with the DSV that is bound at the
// same time. This narrows the Stage 1 candidates to actual render-pass combinations.
constexpr uint32_t kStage2MaxRtvSlots = 8; // D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT
constexpr size_t kStage2MaxPasses = 256;
constexpr size_t kStage2MaxReportedPasses = 12;

struct Stage2PassKey {
    uint64_t dsv_view_handle = 0;
    uint64_t dsv_resource_handle = 0;
    uint32_t rtv_slots = 0;
    std::array<uint64_t, kStage2MaxRtvSlots> rtv_view_handles{};
    std::array<uint64_t, kStage2MaxRtvSlots> rtv_resource_handles{};

    bool operator==(const Stage2PassKey &other) const noexcept {
        return dsv_view_handle == other.dsv_view_handle &&
            dsv_resource_handle == other.dsv_resource_handle &&
            rtv_slots == other.rtv_slots &&
            rtv_view_handles == other.rtv_view_handles &&
            rtv_resource_handles == other.rtv_resource_handles;
    }
};

struct Stage2PassKeyHash {
    size_t operator()(const Stage2PassKey &key) const noexcept {
        uint64_t hash = 1469598103934665603ULL;
        const auto mix = [&hash](uint64_t value) {
            hash ^= value;
            hash *= 1099511628211ULL;
        };
        mix(key.dsv_view_handle);
        mix(key.dsv_resource_handle);
        mix(key.rtv_slots);
        for (uint32_t i = 0; i < key.rtv_slots; ++i) {
            mix(key.rtv_view_handles[i]);
            mix(key.rtv_resource_handles[i]);
        }
        return static_cast<size_t>(hash);
    }
};

struct Stage2ResourceMetadata {
    uint64_t resource_handle = 0;
    uint64_t view_handle = 0;
    uint32_t width = 0, height = 0, depth_or_layers = 0, levels = 0, samples = 1;
    uint32_t resource_format = 0, view_format = 0, usage = 0, type = 0;
    bool valid = false;
};

struct Stage2PassProbe {
    Stage2PassKey key{};
    Stage2ResourceMetadata depth{};
    std::array<Stage2ResourceMetadata, kStage2MaxRtvSlots> render_targets{};
    std::atomic<bool> alive{ true };
    std::atomic<uint64_t> bind_count{ 0 }, draw_count{ 0 }, indexed_draw_count{ 0 };
    std::atomic<uint64_t> submitted_vertices_or_indices{ 0 };
    std::atomic<uint64_t> clear_count{ 0 }, clear_to_zero_count{ 0 }, clear_to_one_count{ 0 }, clear_other_count{ 0 };
    std::atomic<uint32_t> last_clear_depth_bits{ 0x3f800000u };
};

std::mutex g_stage2_probe_mutex;
std::unordered_map<Stage2PassKey, std::unique_ptr<Stage2PassProbe>, Stage2PassKeyHash> g_stage2_passes;
std::unordered_map<const reshade::api::command_list *, Stage2PassProbe *> g_stage2_command_pass;
std::atomic<uint64_t> g_stage2_last_report_tick{ 0 };
std::atomic<bool> g_stage2_probe_header_logged{ false };
std::atomic<bool> g_stage2_capacity_warning_logged{ false };
thread_local const reshade::api::command_list *g_stage2_tls_command_list = nullptr;
thread_local Stage2PassProbe *g_stage2_tls_pass_probe = nullptr;

const char *Stage1ApiName(reshade::api::device_api api) {
    using reshade::api::device_api;
    switch (api) {
    case device_api::d3d9: return "D3D9";
    case device_api::d3d10: return "D3D10";
    case device_api::d3d11: return "D3D11";
    case device_api::d3d12: return "D3D12";
    case device_api::opengl: return "OpenGL";
    case device_api::vulkan: return "Vulkan";
    default: return "unknown";
    }
}

void LogStage1ColorTargetOnce(reshade::api::device *device, reshade::api::resource_view view) {
    using namespace reshade::api;
    if (device == nullptr || view.handle == 0) return;
    const resource resource = device->get_resource_from_view(view);
    if (resource.handle == 0) return;
    const uint64_t key = static_cast<uint64_t>(resource.handle);
    {
        std::lock_guard<std::mutex> lock(g_stage1_probe_mutex);
        if (g_stage1_seen_color_resources.find(key) != g_stage1_seen_color_resources.end()) return;
        g_stage1_seen_color_resources.insert(key);
        if (g_stage1_logged_color_count >= kStage1MaxColorTargetLogs) return;
    }

    const resource_desc desc = device->get_resource_desc(resource);
    if (desc.type == resource_type::buffer) return;
    const uint32_t width = desc.texture.width;
    const uint32_t height = desc.texture.height;
    if (width < kStage1MinColorWidth || height < kStage1MinColorHeight) return;
    const resource_view_desc viewDesc = device->get_resource_view_desc(view);
    {
        std::lock_guard<std::mutex> lock(g_stage1_probe_mutex);
        if (g_stage1_logged_color_count >= kStage1MaxColorTargetLogs) return;
        ++g_stage1_logged_color_count;
    }
    char message[320]{};
    sprintf_s(message,
        "Stage1 RT candidate: resource=%p view=%p size=%ux%u layers=%u levels=%u samples=%u resourceFormat=%u viewFormat=%u usage=0x%X type=%u",
        reinterpret_cast<void *>(static_cast<uintptr_t>(key)),
        reinterpret_cast<void *>(static_cast<uintptr_t>(view.handle)),
        width, height, desc.texture.depth_or_layers, desc.texture.levels,
        desc.texture.samples > 0 ? desc.texture.samples : 1u,
        static_cast<unsigned>(desc.texture.format), static_cast<unsigned>(viewDesc.format),
        static_cast<unsigned>(desc.usage), static_cast<unsigned>(desc.type));
    Log(message);
}

Stage2ResourceMetadata DescribeStage2ResourceView(reshade::api::device *device,
                                                        reshade::api::resource_view view) {
    using namespace reshade::api;
    Stage2ResourceMetadata metadata{};
    if (device == nullptr || view.handle == 0) return metadata;
    const resource resource = device->get_resource_from_view(view);
    if (resource.handle == 0) return metadata;
    const resource_desc desc = device->get_resource_desc(resource);
    if (desc.type == resource_type::buffer) return metadata;
    const resource_view_desc viewDesc = device->get_resource_view_desc(view);
    metadata.resource_handle = static_cast<uint64_t>(resource.handle);
    metadata.view_handle = static_cast<uint64_t>(view.handle);
    metadata.width = desc.texture.width;
    metadata.height = desc.texture.height;
    metadata.depth_or_layers = desc.texture.depth_or_layers;
    metadata.levels = desc.texture.levels;
    metadata.samples = desc.texture.samples > 0 ? desc.texture.samples : 1u;
    metadata.resource_format = static_cast<unsigned>(desc.texture.format);
    metadata.view_format = static_cast<unsigned>(viewDesc.format);
    metadata.usage = static_cast<unsigned>(desc.usage);
    metadata.type = static_cast<unsigned>(desc.type);
    metadata.valid = true;
    return metadata;
}

void ResetStage2PassCounters(Stage2PassProbe *pass) {
    if (pass == nullptr) return;
    pass->bind_count.store(0, std::memory_order_relaxed);
    pass->draw_count.store(0, std::memory_order_relaxed);
    pass->indexed_draw_count.store(0, std::memory_order_relaxed);
    pass->submitted_vertices_or_indices.store(0, std::memory_order_relaxed);
    pass->clear_count.store(0, std::memory_order_relaxed);
    pass->clear_to_zero_count.store(0, std::memory_order_relaxed);
    pass->clear_to_one_count.store(0, std::memory_order_relaxed);
    pass->clear_other_count.store(0, std::memory_order_relaxed);
    pass->last_clear_depth_bits.store(0x3f800000u, std::memory_order_relaxed);
}

Stage2PassProbe *GetOrCreateStage2PassProbe(reshade::api::device *device,
                                             uint32_t count,
                                             const reshade::api::resource_view *rtvs,
                                             reshade::api::resource_view dsv) {
    using namespace reshade::api;
    if (device == nullptr || dsv.handle == 0 || rtvs == nullptr || count == 0) return nullptr;

    Stage2PassKey key{};
    key.dsv_view_handle = static_cast<uint64_t>(dsv.handle);
    const resource depthResource = device->get_resource_from_view(dsv);
    if (depthResource.handle == 0) return nullptr;
    key.dsv_resource_handle = static_cast<uint64_t>(depthResource.handle);
    key.rtv_slots = std::min(count, kStage2MaxRtvSlots);
    bool hasColorView = false;
    for (uint32_t i = 0; i < key.rtv_slots; ++i) {
        if (rtvs[i].handle == 0) continue;
        key.rtv_view_handles[i] = static_cast<uint64_t>(rtvs[i].handle);
        const resource colorResource = device->get_resource_from_view(rtvs[i]);
        if (colorResource.handle == 0) continue;
        key.rtv_resource_handles[i] = static_cast<uint64_t>(colorResource.handle);
        hasColorView = true;
    }
    if (!hasColorView) return nullptr;

    {
        std::lock_guard<std::mutex> lock(g_stage2_probe_mutex);
        const auto it = g_stage2_passes.find(key);
        if (it != g_stage2_passes.end() && it->second->alive.load(std::memory_order_relaxed)) {
            it->second->bind_count.fetch_add(1, std::memory_order_relaxed);
            return it->second.get();
        }
    }

    // Query full metadata only for a new/recreated combination, not for every bind.
    Stage2ResourceMetadata depthMetadata = DescribeStage2ResourceView(device, dsv);
    if (!depthMetadata.valid || depthMetadata.width < kStage1MinDepthWidth ||
        depthMetadata.height < kStage1MinDepthHeight) return nullptr;

    std::array<Stage2ResourceMetadata, kStage2MaxRtvSlots> colorMetadata{};
    bool hasLargeColorTarget = false;
    for (uint32_t i = 0; i < key.rtv_slots; ++i) {
        if (rtvs[i].handle == 0) continue;
        colorMetadata[i] = DescribeStage2ResourceView(device, rtvs[i]);
        if (colorMetadata[i].valid && colorMetadata[i].width >= kStage1MinColorWidth &&
            colorMetadata[i].height >= kStage1MinColorHeight)
            hasLargeColorTarget = true;
    }
    if (!hasLargeColorTarget) return nullptr;

    Stage2PassProbe *result = nullptr;
    bool capacityWarning = false;
    {
        std::lock_guard<std::mutex> lock(g_stage2_probe_mutex);
        auto it = g_stage2_passes.find(key);
        if (it != g_stage2_passes.end()) {
            result = it->second.get();
            if (result->alive.load(std::memory_order_relaxed)) {
                result->bind_count.fetch_add(1, std::memory_order_relaxed);
                return result;
            }
        } else {
            if (g_stage2_passes.size() >= kStage2MaxPasses) {
                capacityWarning = !g_stage2_capacity_warning_logged.exchange(true, std::memory_order_acq_rel);
            } else {
                auto owned = std::make_unique<Stage2PassProbe>();
                result = owned.get();
                g_stage2_passes.emplace(key, std::move(owned));
            }
        }
        if (result != nullptr) {
            // Store the pass key in the probe itself as well as in the unordered_map.
            // Reporting, RT attachment enumeration, and resource-destruction tracking read
            // pass->key, so leaving this default-initialized would falsely report rtvSlots=0.
            result->key = key;
            result->depth = depthMetadata;
            result->render_targets = colorMetadata;
            ResetStage2PassCounters(result);
            result->bind_count.store(1, std::memory_order_relaxed);
            result->alive.store(true, std::memory_order_relaxed);
        }
    }
    if (capacityWarning)
        Log("Stage2 RT+DSV probe reached its 256-combination cap; further new combinations are not tracked.");
    return result;
}

Stage2PassProbe *GetStage2CurrentPassProbe(const reshade::api::command_list *cmdList) {
    if (cmdList == nullptr) return nullptr;
    if (g_stage2_tls_command_list == cmdList) return g_stage2_tls_pass_probe;
    std::lock_guard<std::mutex> lock(g_stage2_probe_mutex);
    const auto it = g_stage2_command_pass.find(cmdList);
    Stage2PassProbe *result = it == g_stage2_command_pass.end() ? nullptr : it->second;
    g_stage2_tls_command_list = cmdList;
    g_stage2_tls_pass_probe = result;
    return result;
}

Stage1DepthResourceProbe *GetOrCreateStage1DepthProbe(reshade::api::device *device,
                                                      reshade::api::resource resource,
                                                      reshade::api::resource_view view) {
    using namespace reshade::api;
    if (device == nullptr || resource.handle == 0 || view.handle == 0) return nullptr;
    const uint64_t key = static_cast<uint64_t>(resource.handle);
    {
        std::lock_guard<std::mutex> lock(g_stage1_probe_mutex);
        const auto it = g_stage1_depth_resources.find(key);
        if (it != g_stage1_depth_resources.end() && it->second->alive.load(std::memory_order_relaxed))
            return it->second.get();
        if (g_stage1_ignored_small_depth_resources.find(key) != g_stage1_ignored_small_depth_resources.end())
            return nullptr;
    }

    const resource_desc desc = device->get_resource_desc(resource);
    if (desc.type == resource_type::buffer ||
        desc.texture.width < kStage1MinDepthWidth || desc.texture.height < kStage1MinDepthHeight) {
        std::lock_guard<std::mutex> lock(g_stage1_probe_mutex);
        g_stage1_ignored_small_depth_resources.insert(key);
        return nullptr;
    }
    const resource_view_desc viewDesc = device->get_resource_view_desc(view);

    Stage1DepthResourceProbe *result = nullptr;
    bool needsLog = false;
    {
        std::lock_guard<std::mutex> lock(g_stage1_probe_mutex);
        auto it = g_stage1_depth_resources.find(key);
        if (it == g_stage1_depth_resources.end()) {
            auto owned = std::make_unique<Stage1DepthResourceProbe>();
            result = owned.get();
            g_stage1_depth_resources.emplace(key, std::move(owned));
            needsLog = g_stage1_logged_depth_count < kStage1MaxDepthTargetLogs;
            if (needsLog) ++g_stage1_logged_depth_count;
        } else {
            result = it->second.get();
            // A graphics resource handle may be reused after destruction. Refresh metadata
            // while keeping the object address stable for render-thread counters.
            result->bind_count.store(0, std::memory_order_relaxed);
            result->draw_count.store(0, std::memory_order_relaxed);
            result->indexed_draw_count.store(0, std::memory_order_relaxed);
            result->submitted_vertices_or_indices.store(0, std::memory_order_relaxed);
            result->clear_count.store(0, std::memory_order_relaxed);
            result->clear_to_zero_count.store(0, std::memory_order_relaxed);
            result->clear_to_one_count.store(0, std::memory_order_relaxed);
            result->clear_other_count.store(0, std::memory_order_relaxed);
            needsLog = g_stage1_logged_depth_count < kStage1MaxDepthTargetLogs;
            if (needsLog) ++g_stage1_logged_depth_count;
        }
        result->resource_handle = key;
        result->width = desc.texture.width;
        result->height = desc.texture.height;
        result->depth_or_layers = desc.texture.depth_or_layers;
        result->levels = desc.texture.levels;
        result->samples = desc.texture.samples > 0 ? desc.texture.samples : 1u;
        result->resource_type_value = static_cast<unsigned>(desc.type);
        result->resource_format = static_cast<unsigned>(desc.texture.format);
        result->view_format = static_cast<unsigned>(viewDesc.format);
        result->usage = static_cast<unsigned>(desc.usage);
        result->alive.store(true, std::memory_order_relaxed);
    }
    if (needsLog) {
        char message[320]{};
        sprintf_s(message,
            "Stage1 DEPTH candidate: resource=%p dsv=%p size=%ux%u layers=%u levels=%u samples=%u resourceFormat=%u viewFormat=%u usage=0x%X type=%u",
            reinterpret_cast<void *>(static_cast<uintptr_t>(key)),
            reinterpret_cast<void *>(static_cast<uintptr_t>(view.handle)),
            desc.texture.width, desc.texture.height, desc.texture.depth_or_layers,
            desc.texture.levels, desc.texture.samples > 0 ? desc.texture.samples : 1u,
            static_cast<unsigned>(desc.texture.format), static_cast<unsigned>(viewDesc.format),
            static_cast<unsigned>(desc.usage), static_cast<unsigned>(desc.type));
        Log(message);
    }
    return result;
}


// Stage 4.3: inject a native GPU triangle into the identified Rocket League HDR render target
// from the first game draw callback that occurs while Candidate01 is bound as an RTV.
// This avoids assuming the HDR target is later consumed as a pixel-shader SRV (Stage4.2 disproved that).
// Stage 5 TCP mesh transport. Socket work is isolated to a background thread; the draw callback
// only copies the latest validated packet from process-local memory and never maps shared memory.
std::mutex g_stage5_tcp_packet_mutex;
rlmc::geometry_test::Packet g_stage5_tcp_packet{};
bool g_stage5_tcp_packet_valid = false;
std::atomic<bool> g_stage5_tcp_receive_idle_logged{ false };
std::atomic<uint64_t> g_stage5_tcp_packet_last_receive_tick_ms{ 0 };

bool DescribeStage5GeometryPacketValidationFailure(const rlmc::geometry_test::Packet &packet, char *detail, size_t detailCapacity)
{
    using namespace rlmc::geometry_test;
    if (packet.sequence == 0)
    {
        sprintf_s(detail, detailCapacity, "sequence is zero");
        return true;
    }
    if ((packet.sequence & 1u) != 0u)
    {
        sprintf_s(detail, detailCapacity, "sequence is odd: %llu", static_cast<unsigned long long>(packet.sequence));
        return true;
    }
    // The RLM7 shared-memory image protocol has its own signature.
    // The TCP mesh channel uses RMG1 and must validate against its geometry-protocol constant,
    // not the RLM7 frame transport constant.
    if (packet.magicVersion != rlmc::geometry_test::kMagicVersion)
    {
        sprintf_s(detail, detailCapacity, "magicVersion mismatch: got=0x%016llX expected-RMG1=0x%016llX",
            static_cast<unsigned long long>(packet.magicVersion), static_cast<unsigned long long>(rlmc::geometry_test::kMagicVersion));
        return true;
    }
    if (packet.vertexCount < 3u || packet.vertexCount > kVertexCount || (packet.vertexCount % 3u) != 0u)
    {
        sprintf_s(detail, detailCapacity, "vertexCount invalid: %u (expected 3..%u and divisible by 3)", packet.vertexCount, kVertexCount);
        return true;
    }
    if (packet.enabled > 3u)
    {
        sprintf_s(detail, detailCapacity, "enabled invalid: %u (expected 0..3)", packet.enabled);
        return true;
    }
    if (!std::isfinite(packet.cameraFov) || packet.cameraFov < 30.0f || packet.cameraFov > 150.0f)
    {
        sprintf_s(detail, detailCapacity, "cameraFov invalid: %.9g (expected finite 30..150)", packet.cameraFov);
        return true;
    }
    if (!std::isfinite(packet.depthCorrectionA) || std::fabs(packet.depthCorrectionA) > 0.000001f)
    {
        sprintf_s(detail, detailCapacity, "depthCorrectionA invalid: %.9g (expected finite -0.000001..0.000001)", packet.depthCorrectionA);
        return true;
    }
    if (!std::isfinite(packet.depthCorrectionScale) || std::fabs(packet.depthCorrectionScale) > 1000000.0f)
    {
        sprintf_s(detail, detailCapacity, "depthCorrectionScale invalid: %.9g (expected finite -1000000..1000000)", packet.depthCorrectionScale);
        return true;
    }
    if (!std::isfinite(packet.depthCorrectionShift) || std::fabs(packet.depthCorrectionShift) > 1000000.0f)
    {
        sprintf_s(detail, detailCapacity, "depthCorrectionShift invalid: %.9g (expected finite -1000000..1000000 RL-units)", packet.depthCorrectionShift);
        return true;
    }
    if (!std::isfinite(packet.depthCorrectionWidth) || packet.depthCorrectionWidth < 1.0f || packet.depthCorrectionWidth > 1000000.0f)
    {
        sprintf_s(detail, detailCapacity, "depthCorrectionWidth invalid: %.9g (expected finite 1..1000000 RL-units)", packet.depthCorrectionWidth);
        return true;
    }
    if (!std::isfinite(packet.depthCorrectionGlobalA) || std::fabs(packet.depthCorrectionGlobalA) > 1.0e10f)
    {
        sprintf_s(detail, detailCapacity, "depthCorrectionGlobalA invalid: %.9g (expected finite -10000000000..10000000000)", packet.depthCorrectionGlobalA);
        return true;
    }
    if (!std::isfinite(packet.depthCorrectionGlobalScale) || std::fabs(packet.depthCorrectionGlobalScale) > 1000000.0f)
    {
        sprintf_s(detail, detailCapacity, "depthCorrectionGlobalScale invalid: %.9g (expected finite -1000000..1000000)", packet.depthCorrectionGlobalScale);
        return true;
    }
    if (!std::isfinite(packet.depthCorrectionGlobalShift) || std::fabs(packet.depthCorrectionGlobalShift) > 1000000.0f)
    {
        sprintf_s(detail, detailCapacity, "depthCorrectionGlobalShift invalid: %.9g (expected finite -1000000..1000000 RL-units)", packet.depthCorrectionGlobalShift);
        return true;
    }
    if (!std::isfinite(packet.depthCorrectionGlobalWidth) || packet.depthCorrectionGlobalWidth < 1.0f || packet.depthCorrectionGlobalWidth > 1000000.0f)
    {
        sprintf_s(detail, detailCapacity, "depthCorrectionGlobalWidth invalid: %.9g (expected finite 1..1000000 RL-units)", packet.depthCorrectionGlobalWidth);
        return true;
    }
    for (uint32_t i = 0; i < 3; ++i)
    {
        if (!std::isfinite(packet.cameraPosition[i]))
        {
            sprintf_s(detail, detailCapacity, "cameraPosition[%u] is non-finite: %.9g", i, packet.cameraPosition[i]);
            return true;
        }
        if (!std::isfinite(packet.meshOrigin[i]))
        {
            sprintf_s(detail, detailCapacity, "meshOrigin[%u] is non-finite: %.9g", i, packet.meshOrigin[i]);
            return true;
        }
    }
    for (uint32_t i = 0; i < packet.vertexCount; ++i)
    {
        const auto &v = packet.vertices[i];
        if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z) ||
            !std::isfinite(v.u) || !std::isfinite(v.v))
        {
            sprintf_s(detail, detailCapacity,
                "vertices[%u] contains non-finite value: xyz=(%.9g,%.9g,%.9g) uv=(%.9g,%.9g)",
                i, v.x, v.y, v.z, v.u, v.v);
            return true;
        }
    }
    return false;
}

bool IsValidStage5GeometryPacket(const rlmc::geometry_test::Packet &packet)
{
    char detail[256]{};
    return !DescribeStage5GeometryPacketValidationFailure(packet, detail, sizeof(detail));
}

bool ReceiveExact(SOCKET socket, char *buffer, int bytes)
{
    int received = 0;
    while (received < bytes && !g_stop.load(std::memory_order_acquire))
    {
        const int count = recv(socket, buffer + received, bytes - received, 0);
        if (count <= 0) return false;
        received += count;
    }
    return received == bytes;
}

struct Stage4TriangleRenderer;

struct ReceivedAtlasPatch {
    uint64_t sequence = 0;
    uint32_t x = 0, y = 0, width = 0, height = 0;
    std::vector<uint8_t> rgba;
};

struct ReceivedAtlasResource {
    std::string resourceId;
    uint32_t width = 0, height = 0;
    uint64_t fullSequence = 0;
    uint64_t revision = 0;
    uint64_t droppedPatchSequence = 0;
    std::vector<uint8_t> rgba; // canonical latest CPU copy, retained for reconnect/device rebuild
    std::deque<ReceivedAtlasPatch> patches; // bounded incremental updates for the live GPU texture
};

struct ReceivedVisualSection {
    rlmc::visual::Header header{};
    std::vector<rlmc::visual::Vertex> vertices;
    std::vector<rlmc::visual::CollisionTriangleMeta> collisionTriangles;
    std::string resourceId;
    uint64_t receivedUnixMs = 0;
    bool particleFrame = false; // dynamic world-space billboard frame; not an indexed section grid
    bool entityMesh = false;    // dynamic per-entity model layer; vertices are already absolute RL world coordinates
    uint32_t entityKind = 0;   // 0 = ordinary entity, 1 = block entity
};

std::mutex g_visual_packet_mutex;
std::unordered_map<std::string, std::shared_ptr<const ReceivedVisualSection>> g_visual_sections;
std::unordered_map<std::string, std::shared_ptr<const ReceivedVisualSection>> g_visual_particle_frames;
std::unordered_map<std::string, std::shared_ptr<const ReceivedVisualSection>> g_visual_entity_meshes;
// One prior render pose per moving entity layer; keeps a short interpolation bracket for 60 FPS output.
std::unordered_map<std::string, std::shared_ptr<const ReceivedVisualSection>> g_visual_entity_mesh_previous;
std::unordered_map<std::string, std::shared_ptr<ReceivedAtlasResource>> g_visual_atlases;
uint64_t g_entity_visual_world_generation = 0;
uint64_t g_visual_world_generation = 0;
std::atomic<bool> g_visual_stream_seen{ false };
std::atomic<bool> g_visual_stream_stale_logged{ false };
std::atomic<uint64_t> g_visual_last_activity_ms{ 0 };

// Shared transform input for both visible terrain and collision triangles. User-requested +10 RL
// units Z-fight lift is deliberately included in both paths to prevent the two surfaces drifting.
constexpr float kMinecraftZFightLiftRLUnits = 10.0f;
constexpr float kMinecraftVisualVerticalLiftRLUnits = kMinecraftZFightLiftRLUnits;
std::unique_ptr<rlmc::shared_memory::PacketWriter> g_collision_bridge_mailbox; // RLCX producer -> BakkesMod shared-memory mailbox
uint64_t g_collision_bridge_sequence = 0;
uint64_t g_collision_bridge_last_open_attempt_ms = 0;
uint64_t g_collision_bridge_consumer_session = 0;
bool g_collision_bridge_needs_snapshot = true;
uint64_t g_collision_bridge_generation = 0;
std::atomic<bool> g_collision_bridge_living_cache_dirty{ true };
std::atomic<uint64_t> g_collision_bridge_living_revision{ 0 };
// Written only by the RLMV shared-memory worker, which is the sole RLCX publisher thread.
uint64_t g_collision_bridge_last_living_log_ms = 0;
size_t g_collision_bridge_last_living_proxy_count = static_cast<size_t>(-1);
using LivingEntityCollisionKey = std::tuple<int32_t, int32_t, int32_t>;
// Owned by the visual shared-memory worker. Tracks living-entity contact proxies last sent to RLCX so removals
// are explicit when model layers disappear or expire from the existing RLME cache.
std::set<LivingEntityCollisionKey> g_collision_bridge_living_entity_keys;

std::string VisualSectionKey(int32_t x, int32_t y, int32_t z, uint32_t mode) {
    return std::to_string(x) + "," + std::to_string(y) + "," + std::to_string(z) + "," + std::to_string(mode);
}

bool IsValidVisualHeader(const rlmc::visual::Header &h, std::string &reason) {
    if (h.magic != rlmc::visual::kMagic) {
        char detail[128]{};
        sprintf_s(detail, "magic mismatch: received=0x%08X expected=0x%08X (RLMV)",
            static_cast<unsigned int>(h.magic), static_cast<unsigned int>(rlmc::visual::kMagic));
        reason = detail; return false;
    }
    if (h.version != rlmc::visual::kVersion || h.headerBytes != rlmc::visual::kHeaderBytes) {
        reason = "unsupported protocol version/headerBytes"; return false;
    }
    if (h.payloadBytes > rlmc::visual::kMaxPayloadBytes) { reason = "visual payload exceeds protocol limit"; return false; }
    if ((h.reserved0 == 0 && h.reserved1 != 0) ||
        (h.reserved0 != 0 && (h.reserved1 != rlmc::visual::kCollisionMetadataVersion ||
            (h.reserved0 % rlmc::visual::kCollisionTriangleMetadataBytes) != 0u))) {
        reason = "invalid RLMV v7 collision metadata extension"; return false;
    }
    if (!std::isfinite(h.rlUnitsPerBlock) || h.rlUnitsPerBlock < 1.0f || h.rlUnitsPerBlock > 10000.0f) {
        reason = "invalid RL scale"; return false;
    }
    if (h.messageType == rlmc::visual::kHeartbeat) {
        if (h.reserved0 != 0 || h.reserved1 != 0 || h.sequence != 0 || h.payloadBytes != 0 || h.vertexCount != 0 || h.resourceNameBytes != 0 ||
            h.textureWidth != 0 || h.textureHeight != 0 || h.regionX != 0 || h.regionY != 0 ||
            h.regionWidth != 0 || h.regionHeight != 0 || h.flags != 0 || h.sectionX != 0 || h.sectionY != 0 ||
            h.sectionZ != 0 || h.groundY != 0) {
            reason = "heartbeat must have sequence=0 and empty/default payload fields"; return false;
        }
        return true;
    }
    if (h.sequence == 0) { reason = "zero sequence"; return false; }
    if (h.messageType == rlmc::visual::kWorldReset) {
        if (h.reserved0 != 0 || h.reserved1 != 0 || h.payloadBytes != 0 || h.vertexCount != 0 || h.resourceNameBytes != 0 || h.textureWidth != 0 ||
            h.textureHeight != 0 || h.regionX != 0 || h.regionY != 0 || h.regionWidth != 0 || h.regionHeight != 0 || h.flags != 0) {
            reason = "world reset must have empty payload/default fields"; return false;
        }
        return true;
    }
    if (h.messageType == rlmc::visual::kSectionRemove) {
        if (h.reserved0 != 0 || h.reserved1 != 0 || h.flags > rlmc::visual::kMaxMaterialMode || h.payloadBytes != 0 || h.vertexCount != 0 ||
            h.resourceNameBytes != 0 || h.textureWidth != 0 || h.textureHeight != 0 || h.regionX != 0 ||
            h.regionY != 0 || h.regionWidth != 0 || h.regionHeight != 0) {
            reason = "section remove must have a valid material mode and empty payload"; return false;
        }
        return true;
    }
    if (h.messageType == rlmc::visual::kSectionUpsert) {
        if (h.flags > rlmc::visual::kMaxMaterialMode || h.vertexCount < 3 ||
            h.vertexCount > rlmc::visual::kMaxSectionVertices || (h.vertexCount % 3u) != 0u ||
            h.resourceNameBytes == 0 || h.resourceNameBytes > rlmc::visual::kMaxResourceNameBytes ||
            h.textureWidth != 0 || h.textureHeight != 0 || h.regionX != 0 || h.regionY != 0 ||
            h.regionWidth != 0 || h.regionHeight != 0) {
            reason = "invalid section mesh header"; return false;
        }
        if (h.reserved0 > uint64_t(h.vertexCount / 3u) * rlmc::visual::kCollisionTriangleMetadataBytes) {
            reason = "collision metadata exceeds triangle count"; return false;
        }
        const uint64_t expected = uint64_t(h.vertexCount) * sizeof(rlmc::visual::Vertex) + h.resourceNameBytes + h.reserved0;
        if (expected != h.payloadBytes) { reason = "section payload/metadata byte-count mismatch"; return false; }
        return true;
    }
    if (h.messageType == rlmc::visual::kParticleFrame) {
        if (h.reserved0 != 0 || h.reserved1 != 0) { reason = "particle frames cannot carry collision metadata"; return false; }
        // Vanilla particle layer determines the pipeline: opaque atlas sprites write depth;
        // translucent billboards blend and test against the same accumulated world depth.
        if ((h.flags != rlmc::visual::kMaterialOpaque && h.flags != rlmc::visual::kMaterialTranslucent) ||
            h.vertexCount > rlmc::visual::kMaxParticleFrameVertices || (h.vertexCount % 6u) != 0u ||
            h.resourceNameBytes == 0 || h.resourceNameBytes > rlmc::visual::kMaxResourceNameBytes ||
            h.textureWidth != 0 || h.textureHeight != 0 || h.regionX != 0 || h.regionY != 0 ||
            h.regionWidth != 0 || h.regionHeight != 0 || h.sectionX != 0 || h.sectionY != 0 || h.sectionZ != 0) {
            reason = "invalid particle frame header"; return false;
        }
        const uint64_t expected = uint64_t(h.vertexCount) * sizeof(rlmc::visual::Vertex) + h.resourceNameBytes;
        if (expected != h.payloadBytes) { reason = "particle frame payload byte-count mismatch"; return false; }
        return true;
    }
    if (h.messageType == rlmc::visual::kAtlasRegister || h.messageType == rlmc::visual::kAtlasUpdate) {
        if (h.reserved0 != 0 || h.reserved1 != 0 || h.vertexCount != 0 || h.flags != 0 || h.resourceNameBytes == 0 ||
            h.resourceNameBytes > rlmc::visual::kMaxResourceNameBytes ||
            h.textureWidth == 0 || h.textureHeight == 0 ||
            h.textureWidth > rlmc::visual::kMaxTextureDimension || h.textureHeight > rlmc::visual::kMaxTextureDimension) {
            reason = "invalid atlas resource header"; return false;
        }
        const uint64_t fullBytes = uint64_t(h.textureWidth) * h.textureHeight * 4ull;
        if (fullBytes > rlmc::visual::kMaxAtlasBytes) { reason = "atlas dimensions exceed byte limit"; return false; }
        uint64_t pixelBytes = 0;
        if (h.messageType == rlmc::visual::kAtlasRegister) {
            if (h.regionX != 0 || h.regionY != 0 || h.regionWidth != h.textureWidth || h.regionHeight != h.textureHeight) {
                reason = "atlas register must carry the full resource"; return false;
            }
            pixelBytes = fullBytes;
        } else {
            if (h.regionWidth == 0 || h.regionHeight == 0 ||
                uint64_t(h.regionX) + h.regionWidth > h.textureWidth ||
                uint64_t(h.regionY) + h.regionHeight > h.textureHeight) {
                reason = "atlas update rectangle is outside the registered resource"; return false;
            }
            pixelBytes = uint64_t(h.regionWidth) * h.regionHeight * 4ull;
        }
        if (pixelBytes + h.resourceNameBytes != h.payloadBytes) { reason = "atlas payload byte-count mismatch"; return false; }
        return true;
    }
    reason = "unknown visual message type";
    return false;
}

void MarkCollisionBridgeDisconnected(const char *reason) {
    g_collision_bridge_needs_snapshot = true;
    g_collision_bridge_consumer_session = 0;
    char message[256]{};
    sprintf_s(message, "RLCX v5 shared-memory bridge requires resync: %s.", reason ? reason : "consumer unavailable");
    Log(message);
}

bool EnsureCollisionBridgeConnected() {
    const uint64_t now = UnixTimeMillis();
    if (!g_collision_bridge_mailbox) {
        if (now >= g_collision_bridge_last_open_attempt_ms && now - g_collision_bridge_last_open_attempt_ms < 500u)
            return false;
        g_collision_bridge_last_open_attempt_ms = now;
        g_collision_bridge_mailbox = std::make_unique<rlmc::shared_memory::PacketWriter>(
            rlmc::collision::kSharedMemoryName, rlmc::collision::kMagic,
            static_cast<uint32_t>(sizeof(rlmc::collision::Header) + rlmc::collision::kMaxPayloadBytes));
    }
    if (!g_collision_bridge_mailbox->Ready()) {
        if (!g_collision_bridge_mailbox->OpenOrCreate()) {
            g_collision_bridge_mailbox.reset();
            return false;
        }
        Log("RLCX v5 shared-memory producer created mapping; transport magic includes RLCX and shared-memory transport version 1.");
    }
    const uint64_t session = g_collision_bridge_mailbox->ConsumerSession();
    if (session == 0) return false;
    if (session != g_collision_bridge_consumer_session) {
        g_collision_bridge_consumer_session = session;
        g_collision_bridge_needs_snapshot = true;
        Log("RLCX v5 shared-memory consumer session changed; full collision snapshot will be replayed from the RLMV/RLME caches.");
    }
    return true;
}

bool SendCollisionBridgeMessage(rlmc::collision::MessageType type, uint64_t worldGeneration,
    int32_t sectionX = 0, int32_t sectionY = 0, int32_t sectionZ = 0, int32_t groundY = 0,
    uint32_t materialMode = 0, const std::vector<uint8_t> *payload = nullptr, uint32_t blockCount = 0) {
    if (!g_collision_bridge_mailbox || !g_collision_bridge_mailbox->Ready()) return false;
    const size_t payloadBytes = payload ? payload->size() : 0u;
    if (payloadBytes > rlmc::collision::kMaxPayloadBytes || blockCount > rlmc::collision::kMaxBlocksPerSection) return false;
    rlmc::collision::Header header{};
    header.magic = rlmc::collision::kMagic;
    header.version = rlmc::collision::kVersion;
    header.type = static_cast<uint16_t>(type);
    header.headerBytes = sizeof(header);
    header.payloadBytes = static_cast<uint32_t>(payloadBytes);
    header.worldGeneration = worldGeneration;
    header.sequence = ++g_collision_bridge_sequence;
    header.sectionX = sectionX; header.sectionY = sectionY; header.sectionZ = sectionZ;
    header.groundY = groundY;
    header.blockCount = blockCount;
    header.timestampMs = UnixTimeMillis();
    header.materialMode = materialMode;
    header.reserved = 0;
    std::vector<uint8_t> packet(sizeof(header) + payloadBytes);
    std::memcpy(packet.data(), &header, sizeof(header));
    if (payloadBytes) std::memcpy(packet.data() + sizeof(header), payload->data(), payloadBytes);
    if (!g_collision_bridge_mailbox->Publish(packet.data(), packet.size(), 3000u)) {
        MarkCollisionBridgeDisconnected("shared-memory message was not acknowledged; next RLMV packet will force snapshot resync");
        return false;
    }
    return true;
}

bool SendCollisionBridgeWorldReset(uint64_t worldGeneration) {
    if (!SendCollisionBridgeMessage(rlmc::collision::MessageType::WorldReset, worldGeneration)) return false;
    g_collision_bridge_living_entity_keys.clear();
    g_collision_bridge_living_cache_dirty.store(true, std::memory_order_release);
    return true;
}

bool SendCollisionBridgeHeartbeat(uint64_t worldGeneration) {
    return SendCollisionBridgeMessage(rlmc::collision::MessageType::Heartbeat, worldGeneration);
}

using CollisionBlockKey = std::tuple<int32_t, int32_t, int32_t, uint32_t>;

bool SendCollisionBridgeSectionRemove(const rlmc::visual::Header &header) {
    return SendCollisionBridgeMessage(rlmc::collision::MessageType::SectionRemove, header.worldGeneration,
        header.sectionX, header.sectionY, header.sectionZ, header.groundY, header.flags);
}

bool SendCollisionBridgeSectionUpsert(const ReceivedVisualSection &section) {
    const auto &h = section.header;
    if (section.particleFrame || section.entityMesh || section.collisionTriangles.empty())
        return SendCollisionBridgeSectionRemove(h);
    if (section.vertices.size() < 3u || (section.vertices.size() % 3u) != 0u) return false;
    const float scale = h.rlUnitsPerBlock;
    const float originX = (static_cast<float>(h.sectionX * 16) - 0.5f) * scale;
    const float originY = (static_cast<float>(h.sectionZ * 16) - 0.5f) * scale;
    const float originZ = static_cast<float>(h.sectionY * 16 - h.groundY) * scale + kMinecraftVisualVerticalLiftRLUnits;
    struct CollisionBlockAccumulator {
        float destroySpeed = -1.0f;
        std::uint32_t materialFlags = 0;
        std::vector<rlmc::collision::Triangle> triangles;
    };
    std::map<CollisionBlockKey, CollisionBlockAccumulator> trianglesByBlock;
    for (const auto &meta : section.collisionTriangles) {
        if (meta.triangleIndex >= section.vertices.size() / 3u) return false;
        if (meta.blockX < h.sectionX * 16 || meta.blockX >= (h.sectionX + 1) * 16 ||
            meta.blockY < h.sectionY * 16 || meta.blockY >= (h.sectionY + 1) * 16 ||
            meta.blockZ < h.sectionZ * 16 || meta.blockZ >= (h.sectionZ + 1) * 16) return false;
        rlmc::collision::Triangle triangle{};
        const auto &a = section.vertices[meta.triangleIndex * 3u + 0u];
        const auto &b = section.vertices[meta.triangleIndex * 3u + 1u];
        const auto &c = section.vertices[meta.triangleIndex * 3u + 2u];
        const float coords[9] = {
            originX + a.x, originY + a.y, originZ + a.z,
            originX + b.x, originY + b.y, originZ + b.z,
            originX + c.x, originY + c.y, originZ + c.z};
        for (float v : coords) if (!std::isfinite(v) || std::fabs(v) > 1.0e7f) return false;
        std::copy(std::begin(coords), std::end(coords), std::begin(triangle.xyz));
        const bool fluidVolume = h.flags == rlmc::collision::kFluidMaterialMode &&
            (meta.blockStateId == rlmc::collision::kWaterFluidCollisionStateId ||
             meta.blockStateId == rlmc::collision::kLavaFluidCollisionStateId);
        triangle.flags = fluidVolume ? 2u : 1u; // fluid triangles tag volume bounds; they are not solid contacts.
        auto &block = trianglesByBlock[{meta.blockX, meta.blockY, meta.blockZ, meta.blockStateId}];
        const float destroySpeed = fluidVolume ? -1.0f : meta.destroySpeed;
        if ((meta.materialFlags & ~(rlmc::visual::kCollisionBlockFlagSlime | rlmc::visual::kCollisionBlockFlagFire)) != 0u) {
            Log("RLMV v7: unknown collision material flags; section update rejected.");
            return false;
        }
        if (block.triangles.empty()) {
            block.destroySpeed = destroySpeed;
            block.materialFlags = meta.materialFlags;
        } else if (std::fabs(block.destroySpeed - destroySpeed) > 0.01f || block.materialFlags != meta.materialFlags) {
            Log("RLCX v5: inconsistent destroy-speed/material metadata for triangles owned by one block; update rejected.");
            return false;
        }
        block.triangles.push_back(triangle);
    }
    if (trianglesByBlock.empty()) return SendCollisionBridgeSectionRemove(h);
    if (trianglesByBlock.size() > rlmc::collision::kMaxBlocksPerSection) return false;

    std::vector<uint8_t> payload;
    payload.reserve(section.collisionTriangles.size() * sizeof(rlmc::collision::Triangle) +
        trianglesByBlock.size() * sizeof(rlmc::collision::BlockHeader));
    for (const auto &entry : trianglesByBlock) {
        const auto &[blockX, blockY, blockZ, blockStateId] = entry.first;
        const auto &blockTriangles = entry.second.triangles;
        // These first-stage solid cubes fit below this bound. Oversized models fail closed rather
        // than silently truncating geometry and creating a collider that differs from the render mesh.
        if (blockTriangles.empty() || blockTriangles.size() > rlmc::collision::kMaxTrianglesPerBlock) {
            Log("RLCX v5: a solid/liquid block collision mesh exceeded the per-block triangle cap; its collision update was rejected.");
            return false;
        }
        rlmc::collision::BlockHeader block{};
        block.blockX = blockX; block.blockY = blockY; block.blockZ = blockZ;
        block.blockStateId = blockStateId;
        block.triangleCount = static_cast<uint32_t>(blockTriangles.size());
        block.destroySpeed = entry.second.destroySpeed;
        block.materialFlags = entry.second.materialFlags;
        const auto *blockBytes = reinterpret_cast<const uint8_t *>(&block);
        payload.insert(payload.end(), blockBytes, blockBytes + sizeof(block));
        const auto *triangleBytes = reinterpret_cast<const uint8_t *>(blockTriangles.data());
        payload.insert(payload.end(), triangleBytes, triangleBytes + blockTriangles.size() * sizeof(rlmc::collision::Triangle));
    }
    if (payload.size() > rlmc::collision::kMaxPayloadBytes) return false;
    return SendCollisionBridgeMessage(rlmc::collision::MessageType::SectionUpsert, h.worldGeneration,
        h.sectionX, h.sectionY, h.sectionZ, h.groundY, h.flags, &payload,
        static_cast<uint32_t>(trianglesByBlock.size()));
}

int32_t FloorDiv16(int32_t value) {
    int32_t q = value / 16;
    if (value % 16 < 0) --q;
    return q;
}

struct LivingEntityCollisionMesh {
    LivingEntityCollisionKey key{};
    std::vector<rlmc::collision::Triangle> triangles;
};

struct LivingEntityCollisionSnapshot {
    uint64_t generation = 0;
    uint64_t revision = 0;
    std::vector<std::shared_ptr<const ReceivedVisualSection>> meshes;
};

LivingEntityCollisionSnapshot CaptureLivingEntityCollisionSnapshotLocked() {
    LivingEntityCollisionSnapshot snapshot{};
    snapshot.generation = g_visual_world_generation;
    snapshot.revision = g_collision_bridge_living_revision.load(std::memory_order_acquire);
    const uint64_t now = UnixTimeMillis();
    snapshot.meshes.reserve(g_visual_entity_meshes.size());
    for (const auto &entry : g_visual_entity_meshes) {
        const auto &mesh = entry.second;
        if (!mesh || !mesh->entityMesh || mesh->entityKind != rlmc::entity_visual::kEntityKindLivingCollisionProxy) continue;
        if (now < mesh->receivedUnixMs || now - mesh->receivedUnixMs > 1500u) continue;
        if (mesh->header.worldGeneration != g_entity_visual_world_generation) continue;
        snapshot.meshes.push_back(mesh);
    }
    return snapshot;
}

LivingEntityCollisionSnapshot CaptureLivingEntityCollisionSnapshot() {
    std::lock_guard<std::mutex> lock(g_visual_packet_mutex);
    return CaptureLivingEntityCollisionSnapshotLocked();
}

bool SendLivingEntityCollisionCache(const LivingEntityCollisionSnapshot &snapshot) {
    using BlockKey = LivingEntityCollisionKey;
    std::map<BlockKey, std::vector<rlmc::collision::Triangle>> trianglesByEntity;
    for (const auto &mesh : snapshot.meshes) {
        if (!mesh || mesh->vertices.size() < 3u || (mesh->vertices.size() % 3u) != 0u) continue;
        const BlockKey key{mesh->header.sectionX, mesh->header.sectionY, mesh->header.sectionZ};
        auto &triangles = trianglesByEntity[key];
        const size_t sourceTriangles = mesh->vertices.size() / 3u;
        if (triangles.size() + sourceTriangles > rlmc::collision::kMaxTrianglesPerBlock) {
            Log("RLCX: aggregated living-entity proxy exceeded the collision triangle cap; update rejected rather than truncated.");
            return false;
        }
        for (size_t i = 0; i < mesh->vertices.size(); i += 3u) {
            const auto &a = mesh->vertices[i + 0u];
            const auto &b = mesh->vertices[i + 1u];
            const auto &c = mesh->vertices[i + 2u];
            rlmc::collision::Triangle tri{};
            const float xyz[9] = {a.x,a.y,a.z,b.x,b.y,b.z,c.x,c.y,c.z};
            for (float value : xyz) if (!std::isfinite(value) || std::fabs(value) > 1.0e7f) return false;
            std::copy(std::begin(xyz), std::end(xyz), std::begin(tri.xyz));
            tri.flags = 1u;
            triangles.push_back(tri);
        }
    }

    std::set<BlockKey> currentKeys;
    for (const auto &entry : trianglesByEntity) {
        const auto &[x,y,z] = entry.first;
        const auto &triangles = entry.second;
        if (triangles.empty() || triangles.size() > rlmc::collision::kMaxTrianglesPerBlock) return false;
        rlmc::collision::BlockHeader block{};
        block.blockX = x; block.blockY = y; block.blockZ = z;
        block.blockStateId = rlmc::collision::kLivingEntityCollisionStateId;
        block.destroySpeed = -1.0f;
        block.triangleCount = static_cast<uint32_t>(triangles.size());
        std::vector<uint8_t> payload;
        payload.reserve(sizeof(block) + triangles.size() * sizeof(rlmc::collision::Triangle));
        const auto *blockBytes = reinterpret_cast<const uint8_t *>(&block);
        payload.insert(payload.end(), blockBytes, blockBytes + sizeof(block));
        const auto *triangleBytes = reinterpret_cast<const uint8_t *>(triangles.data());
        payload.insert(payload.end(), triangleBytes, triangleBytes + triangles.size() * sizeof(rlmc::collision::Triangle));
        if (payload.size() > rlmc::collision::kMaxPayloadBytes ||
            !SendCollisionBridgeMessage(rlmc::collision::MessageType::LivingEntityUpsert, snapshot.generation,
                x, 0, 0, 0, rlmc::collision::kLivingEntityMaterialMode, &payload, 1u)) return false;
        currentKeys.insert(entry.first);
    }

    for (const auto &oldKey : g_collision_bridge_living_entity_keys) {
        if (currentKeys.find(oldKey) != currentKeys.end()) continue;
        const auto &[x,y,z] = oldKey;
        if (!SendCollisionBridgeMessage(rlmc::collision::MessageType::LivingEntityRemove, snapshot.generation,
                x, 0, 0, 0, rlmc::collision::kLivingEntityMaterialMode)) return false;
    }
    g_collision_bridge_living_entity_keys = std::move(currentKeys);
    g_collision_bridge_living_cache_dirty.store(
        g_collision_bridge_living_revision.load(std::memory_order_acquire) != snapshot.revision,
        std::memory_order_release);
    const uint64_t now = UnixTimeMillis();
    const size_t relayedProxyCount = g_collision_bridge_living_entity_keys.size();
    if (relayedProxyCount != g_collision_bridge_last_living_proxy_count ||
        g_collision_bridge_last_living_log_ms == 0 || now < g_collision_bridge_last_living_log_ms ||
        now - g_collision_bridge_last_living_log_ms >= 2000u) {
        char msg[256]{};
        sprintf_s(msg, "RLCX v5 living-entity collision cache relayed: proxies=%zu generation=%llu revision=%llu.",
            relayedProxyCount, static_cast<unsigned long long>(snapshot.generation),
            static_cast<unsigned long long>(snapshot.revision));
        Log(msg);
        g_collision_bridge_last_living_proxy_count = relayedProxyCount;
        g_collision_bridge_last_living_log_ms = now;
    }
    return true;
}

bool FlushLivingEntityCollisionCacheIfDirty() {
    if (!g_collision_bridge_living_cache_dirty.exchange(false, std::memory_order_acq_rel)) return true;
    const auto snapshot = CaptureLivingEntityCollisionSnapshot();
    if (snapshot.generation == 0 || snapshot.generation != g_collision_bridge_generation) {
        g_collision_bridge_living_cache_dirty.store(true, std::memory_order_release);
        return true; // the RLMV snapshot/world-reset path will bring generations into agreement
    }
    if (!SendLivingEntityCollisionCache(snapshot)) {
        g_collision_bridge_living_cache_dirty.store(true, std::memory_order_release);
        return false;
    }
    return true;
}

struct CollisionBridgeSnapshot {
    uint64_t generation = 0;
    uint64_t entityRevision = 0;
    bool fresh = false;
    std::vector<std::shared_ptr<const ReceivedVisualSection>> sections;
    std::vector<std::shared_ptr<const ReceivedVisualSection>> livingEntityProxies;
};

// Copy only shared_ptrs while holding the visual-cache mutex. Socket I/O must never happen
// under g_visual_packet_mutex: a large resync must not stall the renderer's cache readers.
CollisionBridgeSnapshot CaptureCollisionBridgeSnapshotLocked() {
    CollisionBridgeSnapshot snapshot{};
    snapshot.generation = g_visual_world_generation;
    snapshot.entityRevision = g_collision_bridge_living_revision.load(std::memory_order_acquire);
    const uint64_t now = UnixTimeMillis();
    const uint64_t lastActivity = g_visual_last_activity_ms.load(std::memory_order_acquire);
    snapshot.fresh = lastActivity != 0 && now >= lastActivity && now - lastActivity <= 2000u;
    if (snapshot.fresh) {
        snapshot.sections.reserve(g_visual_sections.size());
        for (const auto &entry : g_visual_sections)
            if (entry.second) snapshot.sections.push_back(entry.second);
    }
    snapshot.livingEntityProxies.reserve(g_visual_entity_meshes.size());
    for (const auto &entry : g_visual_entity_meshes) {
        const auto &mesh = entry.second;
        if (!mesh || !mesh->entityMesh || mesh->entityKind != rlmc::entity_visual::kEntityKindLivingCollisionProxy ||
            mesh->header.worldGeneration != g_entity_visual_world_generation || now < mesh->receivedUnixMs ||
            now - mesh->receivedUnixMs > 1500u) continue;
        snapshot.livingEntityProxies.push_back(mesh);
    }
    return snapshot;
}

CollisionBridgeSnapshot CaptureCollisionBridgeSnapshot() {
    std::lock_guard<std::mutex> lock(g_visual_packet_mutex);
    return CaptureCollisionBridgeSnapshotLocked();
}

bool SendCollisionBridgeSnapshot(const CollisionBridgeSnapshot &snapshot) {
    if (!SendCollisionBridgeWorldReset(snapshot.generation)) return false;
    for (const auto &section : snapshot.sections) {
        if (!section || !SendCollisionBridgeSectionUpsert(*section)) return false;
    }
    g_collision_bridge_generation = snapshot.generation;
    g_collision_bridge_needs_snapshot = false;
    LivingEntityCollisionSnapshot entitySnapshot{};
    entitySnapshot.generation = snapshot.generation;
    entitySnapshot.revision = snapshot.entityRevision;
    entitySnapshot.meshes = snapshot.livingEntityProxies;
    if (!SendLivingEntityCollisionCache(entitySnapshot)) {
        g_collision_bridge_living_cache_dirty.store(true, std::memory_order_release);
        return false;
    }
    char message[288]{};
    sprintf_s(message, "RLCX v5 shared-memory snapshot published from shared render caches: sections=%zu livingEntityCollisionProxies=%zu generation=%llu fresh=%u; car-vs-mob contact detection is logged by RLMCViewProbe; mob contacts never alter Rocket League physics.",
        snapshot.sections.size(), snapshot.livingEntityProxies.size(),
        static_cast<unsigned long long>(snapshot.generation), snapshot.fresh ? 1u : 0u);
    Log(message);
    return true;
}

bool EnsureCollisionBridgeSnapshotIfNeeded() {
    if (!EnsureCollisionBridgeConnected()) return false;
    if (g_collision_bridge_needs_snapshot || g_collision_bridge_generation != g_visual_world_generation) {
        const auto snapshot = CaptureCollisionBridgeSnapshot();
        return SendCollisionBridgeSnapshot(snapshot);
    }
    return true;
}

void VisualSharedMemoryWorker()
{
    rlmc::shared_memory::PacketReader reader(rlmc::visual::kSharedMemoryName, rlmc::visual::kMagic,
        rlmc::visual::kHeaderBytes + rlmc::visual::kMaxPayloadBytes);
    Log("RLMV v7 shared-memory reader opened; mapping magic is transport-v1 + RLMV, and each packet is independently checked for RLMV magic/version.");
    uint64_t lastCollisionBridgeKeepaliveMs = 0;
    bool collisionBridgeKeepaliveLogged = false;
    while (!g_stop.load(std::memory_order_acquire)) {
        // RLMV may carry atlas/particle/render updates that intentionally do not generate
        // an RLCX packet. Without an independent liveness touch, BakkesMod can mark the live
        // collision producer disconnected after 2 seconds even though this worker is healthy.
        // Keep RLCX alive every 250 ms only while the actual RLMV input stream is fresh;
        // if Minecraft/ReShade input stops, the keepalive stops too and the consumer times out.
        const uint64_t keepaliveNow = UnixTimeMillis();
        const uint64_t lastVisualActivity = g_visual_last_activity_ms.load(std::memory_order_acquire);
        const bool visualSourceFresh = lastVisualActivity != 0 && keepaliveNow >= lastVisualActivity &&
            keepaliveNow - lastVisualActivity <= 1000u;
        if (visualSourceFresh && g_collision_bridge_mailbox && g_collision_bridge_mailbox->Ready() &&
            (lastCollisionBridgeKeepaliveMs == 0 || keepaliveNow < lastCollisionBridgeKeepaliveMs ||
                keepaliveNow - lastCollisionBridgeKeepaliveMs >= 250u)) {
            if (g_collision_bridge_mailbox->TouchProducerHeartbeat()) {
                lastCollisionBridgeKeepaliveMs = keepaliveNow;
                if (!collisionBridgeKeepaliveLogged) {
                    Log("RLCX v5 producer keepalive active at 250 ms while RLMV source is fresh; packet format unchanged.");
                    collisionBridgeKeepaliveLogged = true;
                }
            }
        }
        std::vector<uint8_t> packet;
        if (!reader.TryRead(packet)) { Sleep(1); continue; }
        if (packet.empty()) continue;
        if (packet.size() < sizeof(rlmc::visual::Header)) {
            Log("RLMV shared memory: rejected packet shorter than the protocol header.");
            continue;
        }
        rlmc::visual::Header header{};
        std::memcpy(&header, packet.data(), sizeof(header));
        std::string reason;
        if (!IsValidVisualHeader(header, reason) || packet.size() != sizeof(header) + static_cast<size_t>(header.payloadBytes)) {
            char msg[320]{}; sprintf_s(msg, "RLMV shared memory: rejected packet seq=%llu type=%u payloadBytes=%u: %s or packet-size mismatch.",
                static_cast<unsigned long long>(header.sequence), header.messageType, header.payloadBytes, reason.c_str());
            Log(msg);
            continue;
        }
        std::vector<uint8_t> payload(packet.begin() + sizeof(header), packet.end());
            if (header.messageType == rlmc::visual::kHeartbeat) {
                g_visual_last_activity_ms.store(UnixTimeMillis(), std::memory_order_release);
                g_visual_stream_stale_logged.store(false, std::memory_order_relaxed);
                // The only Minecraft geometry source is this existing RLMV stream/cache.
                // Keep the physics bridge warm and reconstruct it from the same cache after
                // either side reconnects; never ask Fabric to export a second triangle mesh.
                const uint64_t generation = [&]() {
                    std::lock_guard<std::mutex> lock(g_visual_packet_mutex);
                    return g_visual_world_generation;
                }();
                if (EnsureCollisionBridgeSnapshotIfNeeded()) {
                    if (!g_collision_bridge_needs_snapshot && g_collision_bridge_generation == generation) {
                        FlushLivingEntityCollisionCacheIfDirty();
                        SendCollisionBridgeHeartbeat(generation);
                    }
                }
                continue;
            }
            g_visual_last_activity_ms.store(UnixTimeMillis(), std::memory_order_release);
            g_visual_stream_stale_logged.store(false, std::memory_order_relaxed);
            g_visual_stream_seen.store(true, std::memory_order_release);
            // RLME is an independent producer. Do not rely exclusively on RLMV heartbeats
            // to relay its changed living-entity AABBs: a busy stream of section/atlas/particle
            // updates can keep the heartbeat branch from running for a long time. After every
            // valid non-heartbeat RLMV packet, flush a dirty RLME cache whenever the RLCX bridge
            // is already synchronized to this same terrain generation. World resets and new
            // generations are intentionally skipped; their full snapshot path owns resync.
            if (header.messageType != rlmc::visual::kWorldReset &&
                !g_collision_bridge_needs_snapshot &&
                header.worldGeneration == g_collision_bridge_generation) {
                FlushLivingEntityCollisionCacheIfDirty();
            }

            std::unique_lock<std::mutex> lock(g_visual_packet_mutex);
            const bool worldGenerationChanged = g_visual_world_generation != 0 &&
                g_visual_world_generation != header.worldGeneration;
            if (worldGenerationChanged) {
                g_visual_sections.clear();
                g_visual_particle_frames.clear();
                g_visual_entity_meshes.clear();
                g_visual_entity_mesh_previous.clear();
                g_collision_bridge_living_revision.fetch_add(1, std::memory_order_acq_rel);
                g_collision_bridge_living_cache_dirty.store(true, std::memory_order_release);
                char msg[224]{}; sprintf_s(msg, "RLMC Visual shared memory v7: world generation changed to %llu; cleared section and particle meshes, retaining registered texture resources.",
                    static_cast<unsigned long long>(header.worldGeneration)); Log(msg);
            }
            g_visual_world_generation = header.worldGeneration;

            if (header.messageType == rlmc::visual::kWorldReset) {
                g_visual_sections.clear();
                g_visual_particle_frames.clear();
                g_visual_entity_meshes.clear();
                g_visual_entity_mesh_previous.clear();
                g_collision_bridge_living_revision.fetch_add(1, std::memory_order_acq_rel);
                g_collision_bridge_living_cache_dirty.store(true, std::memory_order_release);
                const uint64_t generation = header.worldGeneration;
                lock.unlock();
                if (EnsureCollisionBridgeConnected() && SendCollisionBridgeWorldReset(generation)) {
                    g_collision_bridge_generation = generation;
                    g_collision_bridge_needs_snapshot = false;
                }
                Log("RLMC Visual shared memory v7: explicit world reset; section/particle meshes and RLMV-derived collision cache cleared.");
                continue;
            }
            if (worldGenerationChanged && header.messageType != rlmc::visual::kWorldReset) {
                const uint64_t generation = header.worldGeneration;
                lock.unlock();
                if (EnsureCollisionBridgeConnected() && SendCollisionBridgeWorldReset(generation)) {
                    g_collision_bridge_generation = generation;
                    g_collision_bridge_needs_snapshot = false;
                }
                lock.lock();
            }

            if (header.messageType == rlmc::visual::kAtlasRegister) {
                const size_t pixelBytes = size_t(header.textureWidth) * size_t(header.textureHeight) * 4u;
                const std::string resourceId(reinterpret_cast<const char *>(payload.data() + pixelBytes), header.resourceNameBytes);
                auto atlas = std::make_shared<ReceivedAtlasResource>();
                atlas->resourceId = resourceId;
                atlas->width = header.textureWidth; atlas->height = header.textureHeight;
                atlas->fullSequence = header.sequence; atlas->revision = header.sequence;
                atlas->droppedPatchSequence = 0;
                atlas->patches.clear();
                atlas->rgba.assign(payload.begin(), payload.begin() + pixelBytes);
                g_visual_atlases[resourceId] = std::move(atlas);
                char msg[256]{}; sprintf_s(msg, "RLMC Visual atlas registered: id=%s size=%ux%u bytes=%llu.", resourceId.c_str(), header.textureWidth, header.textureHeight,
                    static_cast<unsigned long long>(pixelBytes)); Log(msg);
                continue;
            }

            if (header.messageType == rlmc::visual::kAtlasUpdate) {
                const size_t pixelBytes = size_t(header.regionWidth) * size_t(header.regionHeight) * 4u;
                const std::string resourceId(reinterpret_cast<const char *>(payload.data() + pixelBytes), header.resourceNameBytes);
                auto found = g_visual_atlases.find(resourceId);
                if (found == g_visual_atlases.end()) {
                    char msg[256]{}; sprintf_s(msg, "RLMC Visual atlas update ignored: resource '%s' is not registered yet.", resourceId.c_str()); Log(msg); continue;
                }
                auto &atlas = *found->second;
                if (header.sequence <= atlas.revision) continue; // Reconnect snapshots supersede queued older updates.
                for (uint32_t row = 0; row < header.regionHeight; ++row) {
                    const size_t dstOffset = (size_t(header.regionY + row) * atlas.width + header.regionX) * 4u;
                    const size_t srcOffset = size_t(row) * header.regionWidth * 4u;
                    std::memcpy(atlas.rgba.data() + dstOffset, payload.data() + srcOffset, size_t(header.regionWidth) * 4u);
                }
                ReceivedAtlasPatch patch{};
                patch.sequence = header.sequence;
                patch.x = header.regionX; patch.y = header.regionY;
                patch.width = header.regionWidth; patch.height = header.regionHeight;
                patch.rgba.assign(payload.begin(), payload.begin() + pixelBytes);
                atlas.patches.push_back(std::move(patch));
                constexpr size_t kMaxQueuedAtlasPatches = 256;
                while (atlas.patches.size() > kMaxQueuedAtlasPatches) {
                    atlas.droppedPatchSequence = std::max(atlas.droppedPatchSequence, atlas.patches.front().sequence);
                    atlas.patches.pop_front();
                }
                atlas.revision = header.sequence;
                continue;
            }

            if (header.messageType == rlmc::visual::kParticleFrame) {
                const size_t vertexBytes = size_t(header.vertexCount) * sizeof(rlmc::visual::Vertex);
                const std::string resourceId(reinterpret_cast<const char *>(payload.data() + vertexBytes), header.resourceNameBytes);
                const std::string frameKey = resourceId + "#" + std::to_string(header.flags);
                auto old = g_visual_particle_frames.find(frameKey);
                if (old != g_visual_particle_frames.end() && old->second->header.sequence >= header.sequence) continue;
                if (header.vertexCount == 0) {
                    g_visual_particle_frames.erase(frameKey);
                    continue;
                }
                auto incoming = std::make_shared<ReceivedVisualSection>();
                incoming->header = header;
                incoming->receivedUnixMs = UnixTimeMillis();
                incoming->resourceId = resourceId;
                incoming->particleFrame = true;
                incoming->vertices.resize(header.vertexCount);
                std::memcpy(incoming->vertices.data(), payload.data(), vertexBytes);
                bool invalid = false;
                for (const auto &v : incoming->vertices) {
                    if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z) ||
                        !std::isfinite(v.u) || !std::isfinite(v.v) || v.u < -0.01f || v.u > 1.01f || v.v < -0.01f || v.v > 1.01f) {
                        invalid = true; break;
                    }
                }
                if (invalid) { Log("RLMC Visual shared memory v7: particle frame has invalid positions/UVs; packet skipped."); continue; }
                g_visual_particle_frames[frameKey] = incoming;
                static std::unordered_set<std::string> loggedParticleAtlases;
                if (loggedParticleAtlases.insert(resourceId).second) {
                    char msg[256]{}; sprintf_s(msg, "RLMC Visual particle stream active: atlas=%s vertices=%u; depth-tested with section geometry.",
                        resourceId.c_str(), header.vertexCount); Log(msg);
                }
                continue;
            }

            if (header.messageType == rlmc::visual::kSectionRemove) {
                g_visual_sections.erase(VisualSectionKey(header.sectionX, header.sectionY, header.sectionZ, header.flags));
                const auto removeHeader = header;
                const uint64_t generation = header.worldGeneration;
                lock.unlock();
                if (EnsureCollisionBridgeConnected()) {
                    if (g_collision_bridge_needs_snapshot || g_collision_bridge_generation != generation) {
                        const auto snapshot = CaptureCollisionBridgeSnapshot();
                        SendCollisionBridgeSnapshot(snapshot);
                    } else {
                        SendCollisionBridgeSectionRemove(removeHeader);
                    }
                }
                continue;
            }

            if (header.messageType == rlmc::visual::kSectionUpsert) {
                const size_t vertexBytes = size_t(header.vertexCount) * sizeof(rlmc::visual::Vertex);
                const std::string resourceId(reinterpret_cast<const char *>(payload.data() + vertexBytes), header.resourceNameBytes);
                auto incoming = std::make_shared<ReceivedVisualSection>();
                incoming->header = header;
                incoming->receivedUnixMs = UnixTimeMillis();
                incoming->resourceId = resourceId;
                incoming->vertices.resize(header.vertexCount);
                std::memcpy(incoming->vertices.data(), payload.data(), vertexBytes);
                bool invalid = false;
                for (const auto &v : incoming->vertices) {
                    if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z) ||
                        !std::isfinite(v.u) || !std::isfinite(v.v) || v.u < -0.01f || v.u > 1.01f || v.v < -0.01f || v.v > 1.01f) {
                        invalid = true; break;
                    }
                }
                if (invalid) { Log("RLMC Visual shared memory v7: section payload has invalid vertices/UVs; packet skipped."); continue; }

                // RLMV v7 appends ownership metadata after the exact render vertex array and
                // resource ID. Metadata indexes the triangles already cached for rendering;
                // it carries no duplicate position/vertex data.
                const size_t metadataOffset = vertexBytes + header.resourceNameBytes;
                const size_t metadataCount = header.reserved0 / rlmc::visual::kCollisionTriangleMetadataBytes;
                incoming->collisionTriangles.reserve(metadataCount);
                uint32_t previousTriangleIndex = 0;
                bool havePreviousTriangle = false;
                for (size_t i = 0; i < metadataCount; ++i) {
                    rlmc::visual::CollisionTriangleMeta meta{};
                    std::memcpy(&meta, payload.data() + metadataOffset + i * sizeof(meta), sizeof(meta));
                    if (meta.triangleIndex >= header.vertexCount / 3u ||
                        (havePreviousTriangle && meta.triangleIndex <= previousTriangleIndex) ||
                        meta.blockX < header.sectionX * 16 || meta.blockX >= (header.sectionX + 1) * 16 ||
                        meta.blockY < header.sectionY * 16 || meta.blockY >= (header.sectionY + 1) * 16 ||
                        meta.blockZ < header.sectionZ * 16 || meta.blockZ >= (header.sectionZ + 1) * 16 ||
                        !std::isfinite(meta.destroySpeed) || std::fabs(meta.destroySpeed) > 1.0e6f) {
                        invalid = true; break;
                    }
                    incoming->collisionTriangles.push_back(meta);
                    previousTriangleIndex = meta.triangleIndex;
                    havePreviousTriangle = true;
                }
                if (invalid) { Log("RLMC Visual shared memory v7: section collision ownership metadata is invalid; packet skipped."); continue; }

                const std::string key = VisualSectionKey(header.sectionX, header.sectionY, header.sectionZ, header.flags);
                auto old = g_visual_sections.find(key);
                if (old != g_visual_sections.end() && old->second->header.sequence >= header.sequence) continue;
                g_visual_sections[key] = incoming;
                static std::unordered_set<std::string> loggedSectionModes;
                const std::string logKey = key + ":" + resourceId;
                if (loggedSectionModes.insert(logKey).second) {
                    char msg[352]{}; sprintf_s(msg, "RLMC Visual section received: chunk=(%d,%d) sectionY=%d mode=%u vertices=%u collisionTriangles=%zu atlas=%s.",
                        header.sectionX, header.sectionZ, header.sectionY, header.flags, header.vertexCount,
                        incoming->collisionTriangles.size(), resourceId.c_str()); Log(msg);
                }
                const auto bridgeSection = std::shared_ptr<const ReceivedVisualSection>(incoming);
                const auto upsertHeader = header;
                const uint64_t generation = header.worldGeneration;
                lock.unlock();
                if (EnsureCollisionBridgeConnected()) {
                    if (g_collision_bridge_needs_snapshot || g_collision_bridge_generation != generation) {
                        const auto snapshot = CaptureCollisionBridgeSnapshot();
                        SendCollisionBridgeSnapshot(snapshot);
                    } else if (!SendCollisionBridgeSectionUpsert(*bridgeSection)) {
                        // Fail closed: remove an older collider for this visual section rather
                        // than let physics keep a mesh that no longer matches the render cache.
                        SendCollisionBridgeSectionRemove(upsertHeader);
                    }
                }
            }
    }
}

bool IsAllowedEntityVisualKind(uint32_t kind) {
    return kind == rlmc::entity_visual::kEntityKindEntity ||
        kind == rlmc::entity_visual::kEntityKindBlockEntity ||
        kind == rlmc::entity_visual::kEntityKindLivingCollisionProxy;
}

bool IsValidEntityVisualHeader(const rlmc::entity_visual::Header &h, std::string &reason) {
    if (h.magic != rlmc::entity_visual::kMagic) { reason = "entity magic mismatch"; return false; }
    if (h.version != rlmc::entity_visual::kVersion || h.headerBytes != rlmc::entity_visual::kHeaderBytes) {
        reason = "unsupported entity protocol version/headerBytes"; return false;
    }
    if (h.reserved != 0) { reason = "entity reserved field must be zero"; return false; }
    if (h.payloadBytes > rlmc::entity_visual::kMaxPayloadBytes) { reason = "entity payload exceeds protocol limit"; return false; }
    if (h.messageType == rlmc::entity_visual::kHeartbeat) {
        if (h.payloadBytes != 0 || h.vertexCount != 0) { reason = "entity heartbeat has unexpected payload"; return false; }
        return true;
    }
    if (h.sequence == 0) { reason = "entity packet has zero sequence"; return false; }
    if (h.messageType == rlmc::entity_visual::kWorldReset) {
        if (h.payloadBytes != 0 || h.vertexCount != 0) { reason = "entity reset must be empty"; return false; }
        return true;
    }
    if (h.messageType == rlmc::entity_visual::kMeshRemove) {
        if (h.payloadBytes != 0 || h.vertexCount != 0 || !IsAllowedEntityVisualKind(h.entityKind) ||
            h.materialMode > rlmc::visual::kMaxMaterialMode) {
            reason = "invalid entity removal packet"; return false;
        }
        return true;
    }
    if (h.messageType == rlmc::entity_visual::kMeshUpsert) {
        if (h.vertexCount < 3 || h.vertexCount > rlmc::entity_visual::kMaxMeshVertices || (h.vertexCount % 3u) != 0u ||
            h.payloadBytes != uint64_t(h.vertexCount) * sizeof(rlmc::visual::Vertex) ||
            h.materialMode > rlmc::visual::kMaterialTranslucent ||
            !IsAllowedEntityVisualKind(h.entityKind)) {
            reason = "invalid entity mesh header/payload size"; return false;
        }
        return true;
    }
    reason = "unknown entity message type";
    return false;
}

std::string EntityMeshKey(const rlmc::entity_visual::Header &h) {
    return std::to_string(h.entityKind) + "|" + std::to_string(h.instanceX) + "," +
        std::to_string(h.instanceY) + "," + std::to_string(h.instanceZ) + "|" + std::to_string(h.layerKey);
}

void EntityVisualSharedMemoryWorker() {
    rlmc::shared_memory::PacketReader reader(rlmc::entity_visual::kSharedMemoryName, rlmc::entity_visual::kMagic,
        rlmc::entity_visual::kHeaderBytes + rlmc::entity_visual::kMaxPayloadBytes);
    Log("RLME v1 shared-memory reader opened; transport and packet magic/version are validated independently.");
    while (!g_stop.load(std::memory_order_acquire)) {
        std::vector<uint8_t> packet;
        if (!reader.TryRead(packet)) { Sleep(1); continue; }
        if (packet.empty()) continue;
        if (packet.size() < sizeof(rlmc::entity_visual::Header)) {
            Log("RLME shared memory: rejected packet shorter than the protocol header.");
            continue;
        }
        rlmc::entity_visual::Header header{};
        std::memcpy(&header, packet.data(), sizeof(header));
        std::string reason;
        if (!IsValidEntityVisualHeader(header, reason) || packet.size() != sizeof(header) + static_cast<size_t>(header.payloadBytes)) {
            char msg[288]{}; sprintf_s(msg, "RLME shared memory: rejected seq=%llu type=%u payload=%u: %s or packet-size mismatch.",
                static_cast<unsigned long long>(header.sequence), header.messageType, header.payloadBytes, reason.c_str());
            Log(msg);
            continue;
        }
        std::vector<uint8_t> payload(packet.begin() + sizeof(header), packet.end());
            if (header.messageType == rlmc::entity_visual::kHeartbeat) continue;
            if (header.messageType == rlmc::entity_visual::kWorldReset) {
                std::lock_guard<std::mutex> lock(g_visual_packet_mutex);
                if (g_entity_visual_world_generation != 0 && header.worldGeneration < g_entity_visual_world_generation) {
                    char msg[224]{}; sprintf_s(msg, "RLMC entity shared memory: rejected stale WORLD_RESET (packet=%llu active=%llu); retained current entity meshes.",
                        static_cast<unsigned long long>(header.worldGeneration),
                        static_cast<unsigned long long>(g_entity_visual_world_generation)); Log(msg);
                    continue;
                }
                if (g_entity_visual_world_generation != 0 && g_entity_visual_world_generation != header.worldGeneration) {
                    char msg[192]{}; sprintf_s(msg, "RLMC entity shared memory: world generation changed to %llu; clearing entity meshes.",
                        static_cast<unsigned long long>(header.worldGeneration)); Log(msg);
                }
                g_entity_visual_world_generation = header.worldGeneration;
                g_visual_entity_meshes.clear();
                g_visual_entity_mesh_previous.clear();
                g_collision_bridge_living_revision.fetch_add(1, std::memory_order_acq_rel);
                g_collision_bridge_living_cache_dirty.store(true, std::memory_order_release);
                Log("RLMC entity shared memory: explicit world reset; cleared all entity model layers.");
                continue;
            }

            // Prepare/copy/validate potentially large meshes before taking the shared visual-map
            // mutex. The render thread also snapshots terrain and entities under this mutex, so
            // doing vertex allocation and finite-value checks while locked could cause frame spikes.
            std::shared_ptr<ReceivedVisualSection> incoming;
            if (header.messageType == rlmc::entity_visual::kMeshUpsert) {
                incoming = std::make_shared<ReceivedVisualSection>();
                incoming->header.magic = rlmc::visual::kMagic;
                incoming->header.version = rlmc::visual::kVersion;
                incoming->header.messageType = rlmc::visual::kSectionUpsert;
                incoming->header.headerBytes = rlmc::visual::kHeaderBytes;
                incoming->header.sequence = header.sequence;
                incoming->header.worldGeneration = header.worldGeneration;
                incoming->header.sectionX = header.instanceX;
                incoming->header.sectionY = header.instanceY;
                incoming->header.sectionZ = header.instanceZ;
                incoming->header.groundY = header.layerKey;
                incoming->header.rlUnitsPerBlock = 120.0f;
                incoming->header.vertexCount = header.vertexCount;
                incoming->header.flags = header.materialMode;
                incoming->header.reserved0 = header.entityKind;
                incoming->receivedUnixMs = UnixTimeMillis();
                incoming->resourceId = "rlmc:block_atlas";
                incoming->entityMesh = true;
                incoming->entityKind = header.entityKind;
                incoming->vertices.resize(header.vertexCount);
                std::memcpy(incoming->vertices.data(), payload.data(), payload.size());
                bool invalid = false;
                for (const auto &v : incoming->vertices) {
                    if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z) ||
                        !std::isfinite(v.u) || !std::isfinite(v.v) || v.u < -0.01f || v.u > 1.01f || v.v < -0.01f || v.v > 1.01f) {
                        invalid = true; break;
                    }
                }
                if (invalid) { Log("RLMC entity shared memory: rejected mesh with non-finite coordinates or UVs."); continue; }
            }

            const std::string key = EntityMeshKey(header);
            std::lock_guard<std::mutex> lock(g_visual_packet_mutex);
            if (g_entity_visual_world_generation == 0) {
                g_entity_visual_world_generation = header.worldGeneration;
            } else if (header.worldGeneration != g_entity_visual_world_generation) {
                // A non-reset packet from a prior world can arrive after a reconnect/world swap.
                // Never let a mesh packet roll the active generation backwards or clear new meshes.
                static std::atomic<uint64_t> staleGenerationPackets{ 0 };
                const uint64_t rejected = staleGenerationPackets.fetch_add(1, std::memory_order_relaxed) + 1;
                if (rejected == 1 || rejected % 100 == 0) {
                    char msg[224]{}; sprintf_s(msg, "RLMC entity shared memory: rejected stale generation packet (packet=%llu active=%llu); active entity cache retained.",
                        static_cast<unsigned long long>(header.worldGeneration),
                        static_cast<unsigned long long>(g_entity_visual_world_generation)); Log(msg);
                }
                continue;
            }
            auto old = g_visual_entity_meshes.find(key);
            if (header.messageType == rlmc::entity_visual::kMeshRemove) {
                // An old remove may trail a newer upsert in a reconnect queue; it must not erase
                // the new pose or the interpolation bracket associated with that newer pose.
                if (old == g_visual_entity_meshes.end() || old->second->header.sequence <= header.sequence) {
                    g_visual_entity_mesh_previous.erase(key);
                    if (old != g_visual_entity_meshes.end()) g_visual_entity_meshes.erase(old);
                    if (header.entityKind == rlmc::entity_visual::kEntityKindLivingCollisionProxy) {
                        g_collision_bridge_living_revision.fetch_add(1, std::memory_order_acq_rel);
                        g_collision_bridge_living_cache_dirty.store(true, std::memory_order_release);
                    }
                }
                continue;
            }
            if (old != g_visual_entity_meshes.end() && old->second->header.sequence >= header.sequence) continue;
            // The RL scene may draw at 60 FPS while Minecraft only submits a model pose every 50-70 ms.
            // Keep one matching prior pose so render-time interpolation can fill those visual gaps.
            if (old != g_visual_entity_meshes.end() &&
                incoming->entityKind == 0u && old->second && old->second->entityMesh &&
                old->second->entityKind == 0u && old->second->vertices.size() == incoming->vertices.size() &&
                incoming->receivedUnixMs > old->second->receivedUnixMs &&
                incoming->receivedUnixMs - old->second->receivedUnixMs <= 250u) {
                g_visual_entity_mesh_previous[key] = old->second;
            } else {
                g_visual_entity_mesh_previous.erase(key);
            }
            g_visual_entity_meshes[key] = incoming;
            if ((header.entityKind == rlmc::entity_visual::kEntityKindLivingCollisionProxy)) {
                g_collision_bridge_living_revision.fetch_add(1, std::memory_order_acq_rel);
                g_collision_bridge_living_cache_dirty.store(true, std::memory_order_release);
            }
            static std::atomic<uint64_t> entityMeshesReceived{ 0 };
            const uint64_t count = entityMeshesReceived.fetch_add(1, std::memory_order_relaxed) + 1;
            if (count == 1 || count % 250 == 0) {
                char msg[256]{}; sprintf_s(msg, "RLMC entity shared memory: received %llu meshes total; active model layers=%zu; last vertices=%u kind=%s.",
                    static_cast<unsigned long long>(count), g_visual_entity_meshes.size(), header.vertexCount,
                    header.entityKind == rlmc::entity_visual::kEntityKindBlockEntity ? "block-entity-render" :
                    header.entityKind == rlmc::entity_visual::kEntityKindLivingCollisionProxy ? "living-entity-collision-proxy" : "entity");
                Log(msg);
            }
            // Bound the live map even if a broken sender continuously changes instance/layer IDs.
            constexpr size_t kMaxLiveEntityMeshes = 768;
            while (g_visual_entity_meshes.size() > kMaxLiveEntityMeshes) {
                auto oldest = g_visual_entity_meshes.end();
                // Physics collision meshes outrank decorative entity render layers. Evict render
                // layers first; only drop a collision shape if the cache consists entirely of them.
                for (auto it = g_visual_entity_meshes.begin(); it != g_visual_entity_meshes.end(); ++it) {
                    if (it->second && it->second->entityKind != rlmc::entity_visual::kEntityKindLivingCollisionProxy &&
                        (oldest == g_visual_entity_meshes.end() || it->second->receivedUnixMs < oldest->second->receivedUnixMs))
                        oldest = it;
                }
                if (oldest == g_visual_entity_meshes.end()) {
                    oldest = g_visual_entity_meshes.begin();
                    for (auto it = g_visual_entity_meshes.begin(); it != g_visual_entity_meshes.end(); ++it)
                        if (it->second->receivedUnixMs < oldest->second->receivedUnixMs) oldest = it;
                }
                const bool evictedCollisionShape = oldest->second &&
                    oldest->second->entityKind == rlmc::entity_visual::kEntityKindLivingCollisionProxy;
                g_visual_entity_meshes.erase(oldest);
                if (evictedCollisionShape) {
                    g_collision_bridge_living_revision.fetch_add(1, std::memory_order_acq_rel);
                    g_collision_bridge_living_cache_dirty.store(true, std::memory_order_release);
                }
            }
    }
}

std::shared_ptr<const ReceivedVisualSection> InterpolateEntityMeshForDisplayLocked(
    const std::string &key, const std::shared_ptr<const ReceivedVisualSection> &current, uint64_t now) {
    if (!current || !current->entityMesh || current->entityKind != 0u) return current;
    auto previousIt = g_visual_entity_mesh_previous.find(key);
    if (previousIt == g_visual_entity_mesh_previous.end()) return current;
    const auto &previous = previousIt->second;
    if (!previous || previous->vertices.size() != current->vertices.size() ||
        previous->header.worldGeneration != current->header.worldGeneration ||
        current->receivedUnixMs <= previous->receivedUnixMs ||
        current->receivedUnixMs - previous->receivedUnixMs > 250u) return current;

    // Render 34 ms behind the newest pose. At 15 FPS this lies between the previous and latest
    // sample; at higher capture rates it naturally clamps to the closest available sample.
    constexpr uint64_t kEntityInterpolationDelayMs = 34u;
    const uint64_t targetTime = now > kEntityInterpolationDelayMs ? now - kEntityInterpolationDelayMs : 0u;
    if (targetTime <= previous->receivedUnixMs) return previous;
    if (targetTime >= current->receivedUnixMs) return current;
    const double span = static_cast<double>(current->receivedUnixMs - previous->receivedUnixMs);
    if (span <= 0.0) return current;
    const float alpha = static_cast<float>(std::clamp(
        static_cast<double>(targetTime - previous->receivedUnixMs) / span, 0.0, 1.0));
    static std::atomic<bool> interpolationLogged{ false };
    if (!interpolationLogged.exchange(true, std::memory_order_relaxed))
        Log("Stage C0.8.1.13 render-time entity mesh interpolation active (34 ms pose buffer; entity vertex positions interpolated, physics AABB proxies unchanged).");

    auto interpolated = std::make_shared<ReceivedVisualSection>();
    interpolated->header = current->header;
    interpolated->receivedUnixMs = current->receivedUnixMs;
    interpolated->resourceId = current->resourceId;
    interpolated->entityMesh = true;
    interpolated->entityKind = current->entityKind;
    interpolated->vertices.resize(current->vertices.size());
    for (size_t i = 0; i < current->vertices.size(); ++i) {
        const auto &a = previous->vertices[i];
        const auto &b = current->vertices[i];
        auto &out = interpolated->vertices[i];
        out = b;
        out.x = a.x + (b.x - a.x) * alpha;
        out.y = a.y + (b.y - a.y) * alpha;
        out.z = a.z + (b.z - a.z) * alpha;
    }
    return interpolated;
}

bool GetCurrentVisualSections(std::vector<std::shared_ptr<const ReceivedVisualSection>> &outSections) {
    std::lock_guard<std::mutex> lock(g_visual_packet_mutex);
    outSections.clear();
    const uint64_t now = UnixTimeMillis();
    const uint64_t lastActivity = g_visual_last_activity_ms.load(std::memory_order_acquire);
    const bool worldVisualStreamFresh = lastActivity != 0 && now >= lastActivity && now - lastActivity <= 2000u;
    if (!worldVisualStreamFresh) {
        if (!g_visual_stream_stale_logged.exchange(true, std::memory_order_relaxed))
            Log("RLMC Visual shared memory v7: section/particle stream stale (>2 seconds); retaining independent RLME entity stream while terrain/particles wait for reconnect/update.");
    } else {
        g_visual_stream_stale_logged.store(false, std::memory_order_relaxed);
    }
    outSections.reserve((worldVisualStreamFresh ? g_visual_sections.size() + g_visual_particle_frames.size() : 0u) + g_visual_entity_meshes.size());
    if (worldVisualStreamFresh) {
        for (const auto &entry : g_visual_sections) outSections.push_back(entry.second);
        for (const auto &entry : g_visual_particle_frames) outSections.push_back(entry.second);
    }
    // Entity layers are live per-instance snapshots. The invisible living-proxy kind is included in
    // the contact-only cache but is excluded from rendering below.
    for (auto it = g_visual_entity_meshes.begin(); it != g_visual_entity_meshes.end();) {
        if (now < it->second->receivedUnixMs || now - it->second->receivedUnixMs > 1500u) {
            if (it->second->entityKind == rlmc::entity_visual::kEntityKindLivingCollisionProxy) {
                g_collision_bridge_living_revision.fetch_add(1, std::memory_order_acq_rel);
                g_collision_bridge_living_cache_dirty.store(true, std::memory_order_release);
            }
            g_visual_entity_mesh_previous.erase(it->first);
            it = g_visual_entity_meshes.erase(it);
        } else {
            if (it->second->entityKind != rlmc::entity_visual::kEntityKindLivingCollisionProxy)
                outSections.push_back(InterpolateEntityMeshForDisplayLocked(it->first, it->second, now)); // collision-only vanilla shapes must never render.
            ++it;
        }
    }
    return !outSections.empty();
}


void GeometryTcpWorker()
{
    WSADATA wsaData{};
    const int startup = WSAStartup(MAKEWORD(2, 2), &wsaData);
    if (startup != 0)
    {
        char startupMessage[112]{};
        sprintf_s(startupMessage, "Stage5 RMG1 TCP receiver: WSAStartup failed with error %d.", startup);
        Log(startupMessage);
        return;
    }

    bool waitingLogged = false;
    while (!g_stop.load(std::memory_order_acquire))
    {
        SOCKET socketHandle = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (socketHandle == INVALID_SOCKET)
        {
            if (!waitingLogged) Log("Stage5 RMG1 TCP receiver: socket() failed; will retry.");
            waitingLogged = true;
            Sleep(250);
            continue;
        }

        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(rlmc::geometry_test::kTcpPort);
        inet_pton(AF_INET, rlmc::geometry_test::kTcpAddress, &address.sin_addr);
        if (connect(socketHandle, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == SOCKET_ERROR)
        {
            closesocket(socketHandle);
            if (!waitingLogged)
                Log("Stage5 RMG1 TCP receiver waiting for BakkesMod publisher at 127.0.0.1:38761; static triangle remains fallback.");
            waitingLogged = true;
            Sleep(250);
            continue;
        }

        DWORD receiveTimeoutMs = 500;
        setsockopt(socketHandle, SOL_SOCKET, SO_RCVTIMEO,
                   reinterpret_cast<const char*>(&receiveTimeoutMs), sizeof(receiveTimeoutMs));
        BOOL noDelay = TRUE;
        setsockopt(socketHandle, IPPROTO_TCP, TCP_NODELAY,
                   reinterpret_cast<const char*>(&noDelay), sizeof(noDelay));
        Log("Stage5 RMG1 TCP receiver connected to BakkesMod at 127.0.0.1:38761; receiving fixed-size 1264-byte RMG1 protocol-v9 packets (Z-depth + ground-height parabola + global camera-height depth bias).");
        waitingLogged = false;
        bool firstPacket = true;
        bool invalidPacketLogged = false;
        bool connected = true;

        while (connected && !g_stop.load(std::memory_order_acquire))
        {
            rlmc::geometry_test::Packet incoming{};
            if (!ReceiveExact(socketHandle, reinterpret_cast<char*>(&incoming), static_cast<int>(sizeof(incoming))))
            {
                connected = false;
                break;
            }
            char validationDetail[256]{};
            if (DescribeStage5GeometryPacketValidationFailure(incoming, validationDetail, sizeof(validationDetail)))
            {
                // We have already consumed exactly one fixed-size TCP record, so the stream remains
                // framed. Keep the connection open and skip only this record instead of creating a
                // reconnect loop. Emit the first failure per connection with the actual field/value.
                if (!invalidPacketLogged)
                {
                    char message[640]{};
                    sprintf_s(message, sizeof(message),
                        "Stage5 RMG1 TCP receiver rejected packet: %s; seq=%llu magicVersion=0x%016llX count=%u enabled=%u fov=%.6g camera=(%.6g,%.6g,%.6g) origin=(%.6g,%.6g,%.6g) packetBytes=%zu; skipped record, connection kept",
                        validationDetail,
                        static_cast<unsigned long long>(incoming.sequence),
                        static_cast<unsigned long long>(incoming.magicVersion),
                        incoming.vertexCount, incoming.enabled, incoming.cameraFov,
                        incoming.cameraPosition[0], incoming.cameraPosition[1], incoming.cameraPosition[2],
                        incoming.meshOrigin[0], incoming.meshOrigin[1], incoming.meshOrigin[2], sizeof(incoming));
                    Log(message);
                    invalidPacketLogged = true;
                }
                continue;
            }

            {
                std::lock_guard<std::mutex> lock(g_stage5_tcp_packet_mutex);
                g_stage5_tcp_packet = incoming;
                g_stage5_tcp_packet_valid = true;
            }
            // Measure transport freshness using the receiver's monotonic clock. Packet timestamps
            // come from a separate plugin thread and can lag while a valid shared-memory stream keeps flowing;
            // using that source timestamp as a hard gate caused fallback-triangle flicker.
            g_stage5_tcp_packet_last_receive_tick_ms.store(GetTickCount64(), std::memory_order_release);
            g_stage5_tcp_receive_idle_logged.store(false, std::memory_order_relaxed);
            if (firstPacket)
            {
                char message[192]{};
                sprintf_s(message, "Stage5 first RMG1 TCP packet received: sequence=%llu vertices=%u enabled=%u camera=(%.1f, %.1f, %.1f)",
                    static_cast<unsigned long long>(incoming.sequence), incoming.vertexCount, incoming.enabled,
                    incoming.cameraPosition[0], incoming.cameraPosition[1], incoming.cameraPosition[2]);
                Log(message);
                firstPacket = false;
            }
        }

        closesocket(socketHandle);
        // An RMG1 TCP reconnect or a short publisher stall is not a geometry disable command.
        // Keep the last valid camera/mesh packet until a newer packet explicitly changes
        // enabled=0/1 or a new valid world packet replaces it. Clearing this snapshot on every
        // reconnect used to switch the whole renderer to the fallback triangle and caused
        // random one-frame flashes in both the test cube and every RLMC mesh.
        if (!g_stop.load(std::memory_order_acquire))
            Log("Stage5 RMG1 TCP connection closed; retaining the last valid geometry snapshot while reconnecting.");
        Sleep(200);
    }

    WSACleanup();
    Log("Stage5 RMG1 TCP receiver worker stopped.");
}

bool ReadStage4GeometryPacket(rlmc::geometry_test::Packet &out)
{
    {
        std::lock_guard<std::mutex> lock(g_stage5_tcp_packet_mutex);
        if (!g_stage5_tcp_packet_valid) return false;
        out = g_stage5_tcp_packet; // use the exact latest packet; no prediction or interpolation
    }
    if (!IsValidStage5GeometryPacket(out))
        return false;
    // enabled=0 is an explicit menu/no-field suppression signal. Keep honoring it even if
    // the sender stops heartbeating while the game is in menus; otherwise the static fallback
    // diagnostic triangle would reappear after the ordinary 2-second stale-packet timeout.
    if (out.enabled == 0u)
        return true;
    // enabled=1 deliberately means packet-only mode, so preserve the diagnostic fallback triangle.
    if (out.enabled != 2u && out.enabled != 3u)
        return false;
    const uint64_t lastReceiveTick = g_stage5_tcp_packet_last_receive_tick_ms.load(std::memory_order_acquire);
    const uint64_t nowTick = GetTickCount64();
    if (lastReceiveTick == 0 || nowTick < lastReceiveTick || nowTick - lastReceiveTick > 2000u)
    {
        if (!g_stage5_tcp_receive_idle_logged.exchange(true, std::memory_order_relaxed))
            Log("Stage5 TCP geometry publisher idle (>2000 ms); using fallback until a fresh TCP packet arrives.");
        return false;
    }
    g_stage5_tcp_receive_idle_logged.store(false, std::memory_order_relaxed);
    // Deliberately do not gate rendering or spam the log based on sender timestamp: the
    // plugin and add-on timestamps may lag or be produced on different clocks. The monotonic
    // TCP receive clock above is authoritative for freshness. Source timestamp age remains a
    // non-actionable diagnostic and is intentionally not logged per draw/pass.
    return true;
}

bool IsStage4PacketOnlyModeActive()
{
    rlmc::geometry_test::Packet latest{};
    {
        std::lock_guard<std::mutex> lock(g_stage5_tcp_packet_mutex);
        if (!g_stage5_tcp_packet_valid) return false;
        latest = g_stage5_tcp_packet;
    }
    if (!IsValidStage5GeometryPacket(latest) || latest.enabled != 1u)
        return false;
    const uint64_t lastReceiveTick = g_stage5_tcp_packet_last_receive_tick_ms.load(std::memory_order_acquire);
    const uint64_t nowTick = GetTickCount64();
    // The fallback triangle is an explicit diagnostic for a live packet-only sender only.
    // With no sender/active packet it stays off, so the main menu never shows it by default.
    return lastReceiveTick != 0 && nowTick >= lastReceiveTick && nowTick - lastReceiveTick <= 2000u;
}

struct Stage4OutputBindingSnapshot {
    uint32_t count = 0;
    std::array<reshade::api::resource_view, kStage2MaxRtvSlots> rtvs{};
    reshade::api::resource_view dsv{};
    bool valid = false;
};

std::mutex g_stage4_state_mutex;
std::unordered_map<const reshade::api::command_list *, Stage4OutputBindingSnapshot> g_stage4_current_outputs;
std::mutex g_stage4_target_mutex;
reshade::api::resource_view g_stage4_selected_hdr_view{};
uint64_t g_stage4_selected_hdr_resource = 0;
std::atomic<bool> g_stage4_hdr_content_needs_triangle{ false };
thread_local bool g_stage4_inside_injection = false;

// Candidate01 may be left several times during one presented frame. Reuse one projected
// geometry snapshot for every such exit: a later exit can restore the colored mesh if a
// subsequent game pass overwrote it, without adding a differently-projected copy. Never write
// our estimated projection depth into Rocket League's live depth buffer.
std::atomic<uint64_t> g_stage5_present_serial{ 0 };
std::mutex g_stage5_cube_frame_draw_mutex;

struct Stage4TriangleVertex {
    float x, y, z;
    float r, g, b, a;
    // Original per-fragment Z parabola plus the global camera-height parabola.
    float inverseViewDepth;
    float depthCorrectionA;
    float depthCorrectionScale;
    float depthCorrectionShift;
    float depthCorrectionWidth;
    float depthCorrectionEnabled;
    float u, v;
    float textureEnabled;
    float lightFactor;
    float cameraHeightAboveGround;
    float depthCorrectionGlobalA;
    float depthCorrectionGlobalScale;
    float depthCorrectionGlobalShift;
    float depthCorrectionGlobalWidth;
    // Final normalized screen position, used by the unsynced-camera near-geometry aperture.
    float screenU, screenV;
};

// Stage 6.3 stores a merged mesh per Minecraft section/render layer. Source section packets
// have a large independent cap; projection may add vertices at the near plane.
constexpr uint32_t kVertexFlagDisableBackfaceCull = 0x80u; // Bit 7 is reserved; bits 0..3 carry block light and bit 4..6 face shade.
constexpr uint32_t kMaxVisualSourceVertexCount = rlmc::visual::kMaxSectionVertices;
constexpr uint32_t kMaxSceneSourceVertexCount = 262144u;
constexpr uint32_t kMaxProjectedVertexCount = kMaxSceneSourceVertexCount * 2u;
constexpr uint32_t kMaxVisualFrameVertices = 1048576u;
// The common vertical datum is the actual barrier block origin Y=-63 and is shared by camera
// and section coordinates in the packet. The +10 RL-unit lift is shared with the collision bridge.

struct Stage4ProjectedBatch {
    std::string atlasResourceId;
    uint32_t materialMode = rlmc::visual::kMaterialOpaque;
    bool textured = true;
    uint64_t lastSequence = 0;
    double inverseDepthTotal = 0.0;
    uint64_t inverseDepthSamples = 0;
    float averageInverseDepth = 0.0f;
    bool sortTransparentTriangles = true;
    bool fluidSurface = false; // Fluid blends but writes its nearest surface depth to prevent rear-face overdraw.
    std::vector<Stage4TriangleVertex> vertices;
};

std::vector<Stage4TriangleVertex> g_stage5_projection_scratch(kMaxProjectedVertexCount);
std::vector<Stage4ProjectedBatch> g_stage5_frame_batches;
std::vector<uint8_t> g_stage5_frame_atlas_rgba;
std::string g_stage5_frame_atlas_resource_id;
uint32_t g_stage5_frame_atlas_width = 0;
uint32_t g_stage5_frame_atlas_height = 0;
uint64_t g_stage5_frame_atlas_revision = 0;
uint64_t g_stage5_frame_atlas_full_sequence = 0;
uint64_t g_stage5_frame_vertices_serial = ~uint64_t(0);
uint64_t g_stage5_frame_packet_sequence = 0;
bool g_stage5_frame_vertices_valid = false;
bool g_stage5_frame_visual_active = false;
constexpr Stage4TriangleVertex kStage4TriangleVertices[3] = {
    {  0.00f,  0.60f, 0.995f, 1.00f, 0.08f, 0.04f, 1.0f },
    { -0.42f, -0.36f, 0.995f, 0.05f, 1.00f, 0.12f, 1.0f },
    {  0.42f, -0.36f, 0.995f, 0.05f, 0.30f, 1.00f, 1.0f },
};

struct Stage4TriangleRenderer {
    reshade::api::resource vertex_buffer{};
    reshade::api::pipeline_layout layout{};
    // The triangle fallback uses the depth-tested/no-write pipeline against RL's DSV.
    // The world cube uses the depth-writing pipeline against a private copy of Rocket League's DSV.
    reshade::api::pipeline pipeline{};
    reshade::api::format pipeline_format = reshade::api::format::unknown;
    uint32_t pipeline_samples = 0;
    bool pipeline_attempted = false;
    bool pipeline_failed = false;
    reshade::api::pipeline depth_write_pipeline{};
    reshade::api::format depth_write_pipeline_format = reshade::api::format::unknown;
    uint32_t depth_write_pipeline_samples = 0;
    bool depth_write_pipeline_attempted = false;
    bool depth_write_pipeline_failed = false;
    // The cube uses a private copy of Rocket League's depth surface. The copy is seeded from the active scene DSV before each draw, then cube depth writes provide per-fragment self-occlusion without modifying the game's live DSV.
    Microsoft::WRL::ComPtr<ID3D11Texture2D> cube_depth_texture;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilView> cube_depth_dsv;
    uint32_t cube_depth_width = 0;
    uint32_t cube_depth_height = 0;
    uint32_t cube_depth_samples = 0;
    DXGI_FORMAT cube_depth_resource_format = DXGI_FORMAT_UNKNOWN;
    DXGI_FORMAT cube_depth_view_format = DXGI_FORMAT_UNKNOWN;
    D3D11_DSV_DIMENSION cube_depth_view_dimension = D3D11_DSV_DIMENSION_UNKNOWN;
    // Private scene-depth surface is refreshed from the outgoing DSV at each HDR+DSV pass boundary.
    bool vertex_buffer_attempted = false;
    uint32_t vertex_buffer_capacity = 0;
    bool vertex_buffer_initialized = false;
    bool dynamic_geometry_uploaded = false;
    // Own the imported block atlas per device. It is uploaded only when a new visual packet arrives.
    Microsoft::WRL::ComPtr<ID3D11Texture2D> minecraft_atlas_texture;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> minecraft_atlas_srv;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> minecraft_atlas_sampler;
    Microsoft::WRL::ComPtr<ID3D11BlendState> minecraft_alpha_blend_state;
    uint32_t minecraft_atlas_width = 0;
    uint32_t minecraft_atlas_height = 0;
    uint64_t minecraft_atlas_revision = 0;
    std::string minecraft_atlas_resource_id;
};

std::mutex g_stage4_renderer_mutex;
std::unordered_map<reshade::api::device *, std::unique_ptr<Stage4TriangleRenderer>> g_stage4_renderers;

bool CompileStage4Shader(const char *source, const char *entryPoint, const char *profile,
                         Microsoft::WRL::ComPtr<ID3DBlob> &bytecode, const char *stageLabel) {
    Microsoft::WRL::ComPtr<ID3DBlob> errors;
    const HRESULT hr = D3DCompile(source, std::strlen(source), "RLMC_Stage4_HDRTriangle.hlsl", nullptr, nullptr,
        entryPoint, profile, D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3,
        0, bytecode.GetAddressOf(), errors.GetAddressOf());
    if (SUCCEEDED(hr)) return true;
    char message[192]{};
    sprintf_s(message, "Stage4 native triangle: %s shader compilation failed (HRESULT=0x%08lX)", stageLabel, static_cast<unsigned long>(hr));
    Log(message);
    if (errors && errors->GetBufferPointer() != nullptr && errors->GetBufferSize() > 0) {
        std::string detail(static_cast<const char *>(errors->GetBufferPointer()), errors->GetBufferSize());
        while (!detail.empty() && (detail.back() == '\0' || detail.back() == '\n' || detail.back() == '\r')) detail.pop_back();
        if (!detail.empty()) Log(detail.c_str());
    }
    return false;
}

void DestroyStage4Pipeline(reshade::api::device *device, Stage4TriangleRenderer &renderer) {
    if (renderer.pipeline.handle != 0) {
        device->destroy_pipeline(renderer.pipeline);
        renderer.pipeline = {};
    }
    if (renderer.depth_write_pipeline.handle != 0) {
        device->destroy_pipeline(renderer.depth_write_pipeline);
        renderer.depth_write_pipeline = {};
    }
    renderer.pipeline_format = reshade::api::format::unknown;
    renderer.pipeline_samples = 0;
    renderer.pipeline_attempted = false;
    renderer.pipeline_failed = false;
    renderer.depth_write_pipeline_format = reshade::api::format::unknown;
    renderer.depth_write_pipeline_samples = 0;
    renderer.depth_write_pipeline_attempted = false;
    renderer.depth_write_pipeline_failed = false;
}

void DestroyStage4Renderer(reshade::api::device *device, Stage4TriangleRenderer &renderer) {
    DestroyStage4Pipeline(device, renderer);
    if (renderer.layout.handle != 0) {
        device->destroy_pipeline_layout(renderer.layout);
        renderer.layout = {};
    }
    if (renderer.vertex_buffer.handle != 0) {
        device->destroy_resource(renderer.vertex_buffer);
        renderer.vertex_buffer = {};
    }
    renderer.vertex_buffer_capacity = 0;
    renderer.vertex_buffer_initialized = false;
    renderer.dynamic_geometry_uploaded = false;
}

// Keep the fallback triangle cheap at startup. Grow the native vertex buffer geometrically
// only when a real Minecraft batch actually needs more vertices; never allocate the full
// 1,048,576-vertex budget merely to draw the 3-vertex fallback triangle.
bool EnsureStage4VertexBuffer(reshade::api::device *device, Stage4TriangleRenderer &renderer,
                              uint32_t requiredVertexCount) {
    using namespace reshade::api;
    requiredVertexCount = (std::max)(3u, requiredVertexCount);
    if (requiredVertexCount > kMaxVisualFrameVertices) return false;
    if (renderer.vertex_buffer.handle != 0 && renderer.vertex_buffer_capacity >= requiredVertexCount)
        return true;
    if (renderer.vertex_buffer.handle == 0 && renderer.vertex_buffer_attempted) return false;

    uint32_t newCapacity = renderer.vertex_buffer_capacity;
    if (newCapacity == 0) newCapacity = 3u;
    while (newCapacity < requiredVertexCount) {
        if (newCapacity > kMaxVisualFrameVertices / 2u) {
            newCapacity = kMaxVisualFrameVertices;
            break;
        }
        newCapacity *= 2u;
    }
    const uint32_t byteWidth = newCapacity * static_cast<uint32_t>(sizeof(Stage4TriangleVertex));
    const resource_desc desc(byteWidth, memory_heap::default_, resource_usage::vertex_buffer, resource_flags::none);
    resource newVertexBuffer{};
    if (!device->create_resource(desc, nullptr, resource_usage::vertex_buffer, &newVertexBuffer)) {
        if (renderer.vertex_buffer.handle == 0) renderer.vertex_buffer_attempted = true;
        char message[192]{};
        sprintf_s(message, "Stage5 native world-cube: GPU vertex-buffer growth failed (capacity=%u vertices)", newCapacity);
        Log(message);
        return false;
    }

    if (renderer.vertex_buffer.handle != 0)
        device->destroy_resource(renderer.vertex_buffer);
    renderer.vertex_buffer = newVertexBuffer;
    renderer.vertex_buffer_capacity = newCapacity;
    renderer.vertex_buffer_attempted = true;
    renderer.vertex_buffer_initialized = false;
    renderer.dynamic_geometry_uploaded = false;

    char message[192]{};
    sprintf_s(message, "Stage6.3 native section renderer vertex buffer ready (capacity=%u vertices; grows on demand)", newCapacity);
    Log(message);
    return true;
}

bool EnsureStage4Pipeline(reshade::api::device *device, Stage4TriangleRenderer &renderer,
                          reshade::api::format targetFormat, uint32_t targetSamples,
                          bool depthWriteEnabled) {
    using namespace reshade::api;
    // Both pipelines depth-test. The triangle pipeline does not write depth; the live cube
    // writes to its own private DSV so its front-facing fragments occlude its back-facing ones
    // without corrupting Rocket League's scene depth.
    pipeline &selectedPipeline = depthWriteEnabled ? renderer.depth_write_pipeline : renderer.pipeline;
    format &selectedFormat = depthWriteEnabled ? renderer.depth_write_pipeline_format : renderer.pipeline_format;
    uint32_t &selectedSamples = depthWriteEnabled ? renderer.depth_write_pipeline_samples : renderer.pipeline_samples;
    bool &selectedAttempted = depthWriteEnabled ? renderer.depth_write_pipeline_attempted : renderer.pipeline_attempted;
    bool &selectedFailed = depthWriteEnabled ? renderer.depth_write_pipeline_failed : renderer.pipeline_failed;

    if (selectedPipeline.handle != 0 && selectedFormat == targetFormat && selectedSamples == targetSamples)
        return true;
    if (selectedPipeline.handle != 0) {
        device->destroy_pipeline(selectedPipeline);
        selectedPipeline = {};
    }
    if (selectedFormat != targetFormat || selectedSamples != targetSamples) {
        selectedFormat = format::unknown;
        selectedSamples = 0;
        selectedAttempted = false;
        selectedFailed = false;
    }
    if (selectedAttempted && selectedFormat == targetFormat &&
        selectedSamples == targetSamples && selectedFailed) return false;

    selectedAttempted = true;
    selectedFormat = targetFormat;
    selectedSamples = targetSamples;
    selectedFailed = true;
    static constexpr char shaderSource[] = R"HLSL(
struct VSInput {
    float3 position : POSITION;
    float4 color : COLOR0;
    float inverseViewDepth : TEXCOORD0;
    float depthCorrectionA : TEXCOORD1;
    float depthCorrectionScale : TEXCOORD2;
    float depthCorrectionShift : TEXCOORD3;
    float depthCorrectionWidth : TEXCOORD4;
    float depthCorrectionEnabled : TEXCOORD5;
    float2 uv : TEXCOORD6;
    float textureEnabled : TEXCOORD7;
    float lightFactor : TEXCOORD8;
    float cameraHeightAboveGround : TEXCOORD9;
    float depthCorrectionGlobalA : TEXCOORD10;
    float depthCorrectionGlobalScale : TEXCOORD11;
    float depthCorrectionGlobalShift : TEXCOORD12;
    float depthCorrectionGlobalWidth : TEXCOORD13;
    float2 screenUv : TEXCOORD14;
};
Texture2D mcBlockAtlas : register(t0);
SamplerState mcBlockSampler : register(s0);
struct VSOutput {
    float4 position : SV_POSITION;
    float4 color : COLOR0;
    float inverseViewDepth : TEXCOORD0;
    float depthCorrectionA : TEXCOORD1;
    float depthCorrectionScale : TEXCOORD2;
    float depthCorrectionShift : TEXCOORD3;
    float depthCorrectionWidth : TEXCOORD4;
    float depthCorrectionEnabled : TEXCOORD5;
    float2 uv : TEXCOORD6;
    float textureEnabled : TEXCOORD7;
    float lightFactor : TEXCOORD8;
    float cameraHeightAboveGround : TEXCOORD9;
    float depthCorrectionGlobalA : TEXCOORD10;
    float depthCorrectionGlobalScale : TEXCOORD11;
    float depthCorrectionGlobalShift : TEXCOORD12;
    float depthCorrectionGlobalWidth : TEXCOORD13;
    float2 screenUv : TEXCOORD14;
};
VSOutput VSMain(VSInput input) {
    VSOutput o;
    o.position = float4(input.position, 1.0);
    o.color = input.color;
    o.inverseViewDepth = input.inverseViewDepth;
    o.depthCorrectionA = input.depthCorrectionA;
    o.depthCorrectionScale = input.depthCorrectionScale;
    o.depthCorrectionShift = input.depthCorrectionShift;
    o.depthCorrectionWidth = input.depthCorrectionWidth;
    o.depthCorrectionEnabled = input.depthCorrectionEnabled;
    o.uv = input.uv;
    o.textureEnabled = input.textureEnabled;
    o.lightFactor = input.lightFactor;
    o.cameraHeightAboveGround = input.cameraHeightAboveGround;
    o.depthCorrectionGlobalA = input.depthCorrectionGlobalA;
    o.depthCorrectionGlobalScale = input.depthCorrectionGlobalScale;
    o.depthCorrectionGlobalShift = input.depthCorrectionGlobalShift;
    o.depthCorrectionGlobalWidth = input.depthCorrectionGlobalWidth;
    o.screenUv = input.screenUv;
    return o;
}
struct PSOutput { float4 color : SV_TARGET; float depth : SV_DEPTH; };
float3 DecodeSrgbToLinear(float3 value) {
    value = saturate(value);
    float3 lowRange = value / 12.92;
    float3 highRange = pow((value + 0.055) / 1.055, 2.4);
    return lerp(lowRange, highRange, step(0.04045, value));
}
PSOutput PSMain(VSOutput input) {
    PSOutput o;
    // In car mode the Rocket League camera is independent of Minecraft. Remove only nearby
    // Minecraft fragments inside a centered circular aperture; distant scenery remains visible.
    // depthCorrectionEnabled = 2 denotes unsynced camera mode (1 retains ordinary correction).
    // The inside remains fully clear, but a 0.045 normalized-radius feather blends nearby Minecraft
    // geometry smoothly back in rather than producing a hard-edged portal.
    float apertureAlpha = 1.0;
    if (input.depthCorrectionEnabled > 1.5 && input.inverseViewDepth > 1.0e-9) {
        float viewDepthRL = rcp(input.inverseViewDepth);
        if (viewDepthRL < 360.0) {
            float2 centeredScreen = float2((input.screenUv.x - 0.5) * 1.7777778,
                                           input.screenUv.y - 0.5);
            float radialDistance = length(centeredScreen);
            const float apertureInnerRadius = 0.205;
            const float apertureOuterRadius = 0.250;
            clip(radialDistance - apertureInnerRadius);
            apertureAlpha = smoothstep(apertureInnerRadius, apertureOuterRadius, radialDistance);
        }
    }
    float4 color = input.color;
    if (input.textureEnabled > 0.5) {
        // The CPU projector emits clip positions with w=1. Interpolate UV/depth and 1/depth
        // across the screen, then divide to recover perspective-correct texture coordinates.
        float2 perspectiveUv = input.uv;
        if (input.inverseViewDepth > 1.0e-9) perspectiveUv /= input.inverseViewDepth;
        float4 texel = mcBlockAtlas.Sample(mcBlockSampler, perspectiveUv);
        // Material mode + 1: 1=opaque, 2=cutout, 3=translucent, 4=stained glass.
        // Vanilla stained-glass PNGs can have alpha=1 everywhere; blend them explicitly so
        // Rocket League remains visible through the tinted surface while preserving alpha holes.
        if (input.textureEnabled < 1.5) {
            texel.a = 1.0;
        } else if (input.textureEnabled < 2.5) {
            clip(texel.a - 0.1);
            texel.a = 1.0;
        } else if (input.textureEnabled > 3.5) {
            texel.a = min(texel.a, 0.45);
        }
        // Candidate01 is Rocket League's FP16 scene/HDR target. The SRGB atlas SRV has already
        // decoded texture RGB to linear. Minecraft's lightmap target, however, is ordinary
        // RGBA8 UNORM (not SRGB), so its shader output and vertex tint are numeric multipliers,
        // not sRGB-encoded colors. Opaque/cutout must therefore use direct linear modulation;
        // encoding the texture back to sRGB and decoding the product applies an extra transfer
        // and does not match the native terrain path. Blended materials retain their Stage 6.2.2
        // code path exactly, as requested.
        if (input.textureEnabled < 2.5) {
            color.rgb = texel.rgb * color.rgb * input.lightFactor;
        } else {
            color.rgb = DecodeSrgbToLinear(color.rgb) * texel.rgb * input.lightFactor;
        }
        color.a *= texel.a;
    }
    color.a *= apertureAlpha;
    o.color = color;
    float correctedDepth = input.position.z;
    if (input.depthCorrectionEnabled > 0.5 && input.inverseViewDepth > 1.0e-9) {
        // The only per-fragment correction is the original Z-forward-distance parabola.
        float viewDepthRL = rcp(input.inverseViewDepth);
        float zGraphX = viewDepthRL - input.depthCorrectionShift;
        float zWidth = input.depthCorrectionWidth;
        float localDepthDelta = 0.0;
        if (zWidth > 1.0e-6 && zGraphX >= 0.0 && zGraphX <= zWidth) {
            localDepthDelta = input.depthCorrectionA * zGraphX * (zWidth - zGraphX) * input.depthCorrectionScale;
        }
        correctedDepth = saturate(input.position.z + localDepthDelta);
    }

    // Parabola 3: a separate global depth bias driven by the same camera height. It is applied
    // after Z-prime to every fragment written by this RLMC shader, independently of fragment Z/Y/X.
    // This does not edit Rocket League's original DSV; it biases RLMC's depth against that DSV.
    float globalGraphX = input.cameraHeightAboveGround - input.depthCorrectionGlobalShift;
    float globalWidth = input.depthCorrectionGlobalWidth;
    if (globalWidth > 1.0e-6 && globalGraphX >= 0.0 && globalGraphX <= globalWidth) {
        float globalDepthDelta = input.depthCorrectionGlobalA * globalGraphX *
            (globalWidth - globalGraphX) * input.depthCorrectionGlobalScale;
        correctedDepth = saturate(correctedDepth + globalDepthDelta);
    }
    o.depth = correctedDepth;
    return o;
}
)HLSL";
    Microsoft::WRL::ComPtr<ID3DBlob> vsBytecode, psBytecode;
    if (!CompileStage4Shader(shaderSource, "VSMain", "vs_5_0", vsBytecode, "vertex") ||
        !CompileStage4Shader(shaderSource, "PSMain", "ps_5_0", psBytecode, "pixel")) return false;
    if (renderer.layout.handle == 0 && !device->create_pipeline_layout(0, nullptr, &renderer.layout)) {
        Log("Stage4 native triangle: empty pipeline-layout creation failed");
        return false;
    }
    shader_desc vs{}; vs.code = vsBytecode->GetBufferPointer(); vs.code_size = vsBytecode->GetBufferSize();
    shader_desc ps{}; ps.code = psBytecode->GetBufferPointer(); ps.code_size = psBytecode->GetBufferSize();
    input_element inputLayout[17]{};
    inputLayout[0].location = 0; inputLayout[0].semantic = "POSITION"; inputLayout[0].format = format::r32g32b32_float;
    inputLayout[0].buffer_binding = 0; inputLayout[0].offset = static_cast<uint32_t>(offsetof(Stage4TriangleVertex, x));
    inputLayout[0].stride = static_cast<uint32_t>(sizeof(Stage4TriangleVertex));
    inputLayout[1].location = 1; inputLayout[1].semantic = "COLOR"; inputLayout[1].semantic_index = 0;
    inputLayout[1].format = format::r32g32b32a32_float; inputLayout[1].buffer_binding = 0;
    inputLayout[1].offset = static_cast<uint32_t>(offsetof(Stage4TriangleVertex, r));
    inputLayout[1].stride = static_cast<uint32_t>(sizeof(Stage4TriangleVertex));
    const char *correctionSemantics[6] = { "TEXCOORD", "TEXCOORD", "TEXCOORD", "TEXCOORD", "TEXCOORD", "TEXCOORD" };
    const uint32_t correctionOffsets[6] = {
        static_cast<uint32_t>(offsetof(Stage4TriangleVertex, inverseViewDepth)),
        static_cast<uint32_t>(offsetof(Stage4TriangleVertex, depthCorrectionA)),
        static_cast<uint32_t>(offsetof(Stage4TriangleVertex, depthCorrectionScale)),
        static_cast<uint32_t>(offsetof(Stage4TriangleVertex, depthCorrectionShift)),
        static_cast<uint32_t>(offsetof(Stage4TriangleVertex, depthCorrectionWidth)),
        static_cast<uint32_t>(offsetof(Stage4TriangleVertex, depthCorrectionEnabled))
    };
    for (uint32_t i = 0; i < 6u; ++i) {
        inputLayout[i + 2u].location = i + 2u;
        inputLayout[i + 2u].semantic = correctionSemantics[i];
        inputLayout[i + 2u].semantic_index = i;
        inputLayout[i + 2u].format = format::r32_float;
        inputLayout[i + 2u].buffer_binding = 0;
        inputLayout[i + 2u].offset = correctionOffsets[i];
        inputLayout[i + 2u].stride = static_cast<uint32_t>(sizeof(Stage4TriangleVertex));
    }
    inputLayout[8].location = 8; inputLayout[8].semantic = "TEXCOORD"; inputLayout[8].semantic_index = 6;
    inputLayout[8].format = format::r32g32_float; inputLayout[8].buffer_binding = 0;
    inputLayout[8].offset = static_cast<uint32_t>(offsetof(Stage4TriangleVertex, u));
    inputLayout[8].stride = static_cast<uint32_t>(sizeof(Stage4TriangleVertex));
    inputLayout[9].location = 9; inputLayout[9].semantic = "TEXCOORD"; inputLayout[9].semantic_index = 7;
    inputLayout[9].format = format::r32_float; inputLayout[9].buffer_binding = 0;
    inputLayout[9].offset = static_cast<uint32_t>(offsetof(Stage4TriangleVertex, textureEnabled));
    inputLayout[9].stride = static_cast<uint32_t>(sizeof(Stage4TriangleVertex));
    inputLayout[10].location = 10; inputLayout[10].semantic = "TEXCOORD"; inputLayout[10].semantic_index = 8;
    inputLayout[10].format = format::r32_float; inputLayout[10].buffer_binding = 0;
    inputLayout[10].offset = static_cast<uint32_t>(offsetof(Stage4TriangleVertex, lightFactor));
    inputLayout[10].stride = static_cast<uint32_t>(sizeof(Stage4TriangleVertex));
    const uint32_t globalCorrectionOffsets[5] = {
        static_cast<uint32_t>(offsetof(Stage4TriangleVertex, cameraHeightAboveGround)),
        static_cast<uint32_t>(offsetof(Stage4TriangleVertex, depthCorrectionGlobalA)),
        static_cast<uint32_t>(offsetof(Stage4TriangleVertex, depthCorrectionGlobalScale)),
        static_cast<uint32_t>(offsetof(Stage4TriangleVertex, depthCorrectionGlobalShift)),
        static_cast<uint32_t>(offsetof(Stage4TriangleVertex, depthCorrectionGlobalWidth))
    };
    for (uint32_t i = 0; i < 5u; ++i) {
        inputLayout[11u + i].location = 11u + i;
        inputLayout[11u + i].semantic = "TEXCOORD";
        inputLayout[11u + i].semantic_index = 9u + i;
        inputLayout[11u + i].format = format::r32_float;
        inputLayout[11u + i].buffer_binding = 0;
        inputLayout[11u + i].offset = globalCorrectionOffsets[i];
        inputLayout[11u + i].stride = static_cast<uint32_t>(sizeof(Stage4TriangleVertex));
    }
    inputLayout[16].location = 16; inputLayout[16].semantic = "TEXCOORD"; inputLayout[16].semantic_index = 14;
    inputLayout[16].format = format::r32g32_float; inputLayout[16].buffer_binding = 0;
    inputLayout[16].offset = static_cast<uint32_t>(offsetof(Stage4TriangleVertex, screenU));
    inputLayout[16].stride = static_cast<uint32_t>(sizeof(Stage4TriangleVertex));
    blend_desc blend{};
    rasterizer_desc raster{}; raster.fill_mode = fill_mode::solid; raster.cull_mode = cull_mode::none; raster.depth_clip_enable = true;
    depth_stencil_desc depth{};
    depth.depth_enable = true;
    depth.depth_write_mask = depthWriteEnabled;
    depth.depth_func = compare_op::less_equal;
    depth.stencil_enable = false;
    primitive_topology topology = primitive_topology::triangle_list;
    uint32_t samples = targetSamples > 0 ? targetSamples : 1;
    format rtFormat = targetFormat;
    pipeline_subobject subobjects[] = {
        { pipeline_subobject_type::vertex_shader, 1, &vs },
        { pipeline_subobject_type::pixel_shader, 1, &ps },
        { pipeline_subobject_type::input_layout, static_cast<uint32_t>(_countof(inputLayout)), inputLayout },
        { pipeline_subobject_type::blend_state, 1, &blend },
        { pipeline_subobject_type::rasterizer_state, 1, &raster },
        { pipeline_subobject_type::depth_stencil_state, 1, &depth },
        { pipeline_subobject_type::primitive_topology, 1, &topology },
        { pipeline_subobject_type::render_target_formats, 1, &rtFormat },
        { pipeline_subobject_type::sample_count, 1, &samples },
    };
    if (!device->create_pipeline(renderer.layout, static_cast<uint32_t>(_countof(subobjects)), subobjects, &selectedPipeline)) {
        char message[224]{};
        sprintf_s(message, "Stage4 native geometry: graphics pipeline creation failed (format=%u, samples=%u, depthWrites=%s)",
            static_cast<unsigned>(targetFormat), static_cast<unsigned>(samples), depthWriteEnabled ? "on" : "off");
        Log(message);
        selectedPipeline = {};
        return false;
    }
    selectedFailed = false;
    if (depthWriteEnabled) {
        Log("Stage5.8 cube pipeline created; LESS_EQUAL depth test and depth writes ENABLED against the private cube DSV");
    } else {
        Log("Stage5.8 fallback triangle pipeline created; LESS_EQUAL depth test enabled, depth writes DISABLED against Rocket League DSV");
    }
    return true;
}

bool EnsureStage5CubeDepthSurface(ID3D11DeviceContext *context, Stage4TriangleRenderer &renderer,
                                  ID3D11DepthStencilView *sourceDsv,
                                  uint32_t width, uint32_t height, uint32_t samples) {
    if (context == nullptr || sourceDsv == nullptr || width == 0 || height == 0 || samples == 0) return false;

    D3D11_DEPTH_STENCIL_VIEW_DESC sourceDsvDesc{};
    sourceDsv->GetDesc(&sourceDsvDesc);
    sourceDsvDesc.Flags = 0; // The copied surface must accept cube depth writes.
    Microsoft::WRL::ComPtr<ID3D11Resource> sourceResource;
    sourceDsv->GetResource(sourceResource.GetAddressOf());
    Microsoft::WRL::ComPtr<ID3D11Texture2D> sourceTexture;
    if (!sourceResource || FAILED(sourceResource.As(&sourceTexture)) || !sourceTexture) {
        Log("Stage5.10 scene-depth copy skipped: active Rocket League DSV is not a Texture2D");
        return false;
    }

    D3D11_TEXTURE2D_DESC sourceTextureDesc{};
    sourceTexture->GetDesc(&sourceTextureDesc);
    if (sourceTextureDesc.Width != width || sourceTextureDesc.Height != height ||
        sourceTextureDesc.SampleDesc.Count != samples || sourceTextureDesc.MipLevels != 1 ||
        sourceTextureDesc.ArraySize != 1) {
        static std::atomic<bool> incompatibleDepthLogged{ false };
        if (!incompatibleDepthLogged.exchange(true, std::memory_order_acq_rel))
            Log("Stage5.10 scene-depth copy skipped: active Rocket League depth surface has incompatible dimensions, samples, mip count, or array size");
        return false;
    }

    const bool cacheMatches =
        renderer.cube_depth_texture.Get() != nullptr &&
        renderer.cube_depth_dsv.Get() != nullptr &&
        renderer.cube_depth_width == width &&
        renderer.cube_depth_height == height &&
        renderer.cube_depth_samples == samples &&
        renderer.cube_depth_resource_format == sourceTextureDesc.Format &&
        renderer.cube_depth_view_format == sourceDsvDesc.Format &&
        renderer.cube_depth_view_dimension == sourceDsvDesc.ViewDimension;
    if (cacheMatches) return true;

    Microsoft::WRL::ComPtr<ID3D11Device> nativeDevice;
    context->GetDevice(nativeDevice.GetAddressOf());
    if (nativeDevice.Get() == nullptr) return false;

    D3D11_TEXTURE2D_DESC textureDesc = sourceTextureDesc;
    textureDesc.Usage = D3D11_USAGE_DEFAULT;
    textureDesc.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    textureDesc.CPUAccessFlags = 0;
    textureDesc.MiscFlags = 0;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> depthTexture;
    HRESULT hr = nativeDevice->CreateTexture2D(&textureDesc, nullptr, depthTexture.GetAddressOf());
    if (FAILED(hr)) {
        char message[224]{};
        sprintf_s(message, "Stage5.10 scene-depth copy texture creation failed (HRESULT=0x%08lX, format=%u, size=%ux%u, samples=%u)",
            static_cast<unsigned long>(hr), static_cast<unsigned>(textureDesc.Format), width, height, samples);
        Log(message);
        return false;
    }

    Microsoft::WRL::ComPtr<ID3D11DepthStencilView> depthView;
    hr = nativeDevice->CreateDepthStencilView(depthTexture.Get(), &sourceDsvDesc, depthView.GetAddressOf());
    if (FAILED(hr)) {
        char message[224]{};
        sprintf_s(message, "Stage5.10 scene-depth copy DSV creation failed (HRESULT=0x%08lX, viewFormat=%u)",
            static_cast<unsigned long>(hr), static_cast<unsigned>(sourceDsvDesc.Format));
        Log(message);
        return false;
    }

    renderer.cube_depth_texture = std::move(depthTexture);
    renderer.cube_depth_dsv = std::move(depthView);
    renderer.cube_depth_width = width;
    renderer.cube_depth_height = height;
    renderer.cube_depth_samples = samples;
    renderer.cube_depth_resource_format = sourceTextureDesc.Format;
    renderer.cube_depth_view_format = sourceDsvDesc.Format;
    renderer.cube_depth_view_dimension = sourceDsvDesc.ViewDimension;
    Log("Stage5.10 scene-depth copy surface ready: matching Rocket League depth resource format/view; source DSV remains untouched");
    return true;
}

struct Stage4D3D11StateBackup {
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT];
    Microsoft::WRL::ComPtr<ID3D11DepthStencilView> dsv;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> uavs[D3D11_PS_CS_UAV_REGISTER_COUNT];
    // Binding the HDR target as an RTV can cause D3D11 to null SRVs that reference
    // the same resource. Preserve all shader-stage SRV slots and restore them afterward.
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> vsSrvs[D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT];
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> psSrvs[D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT];
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> gsSrvs[D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT];
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> hsSrvs[D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT];
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> dsSrvs[D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT];
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> csSrvs[D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT];
    Microsoft::WRL::ComPtr<ID3D11SamplerState> psSampler0;
    Microsoft::WRL::ComPtr<ID3D11VertexShader> vs;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> ps;
    Microsoft::WRL::ComPtr<ID3D11GeometryShader> gs;
    Microsoft::WRL::ComPtr<ID3D11HullShader> hs;
    Microsoft::WRL::ComPtr<ID3D11DomainShader> ds;
    Microsoft::WRL::ComPtr<ID3D11InputLayout> inputLayout;
    Microsoft::WRL::ComPtr<ID3D11Buffer> vertexBuffer0;
    UINT vertexStride = 0, vertexOffset = 0;
    D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState> rasterizer;
    D3D11_VIEWPORT viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
    UINT viewportCount = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    D3D11_RECT scissors[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
    UINT scissorCount = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    Microsoft::WRL::ComPtr<ID3D11BlendState> blend;
    FLOAT blendFactor[4]{ 1.0f, 1.0f, 1.0f, 1.0f };
    UINT sampleMask = 0xFFFFFFFFu;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilState> depthState;
    UINT stencilRef = 0;
    Microsoft::WRL::ComPtr<ID3D11Predicate> predication;
    BOOL predicationValue = FALSE;

    void Capture(ID3D11DeviceContext *ctx, UINT requestedRtvCount) {
        // UAVs may only occupy OM slots at or above the active RTV count. Query them
        // using the matching start slot to avoid illegal RTV/UAV overlap queries.
        const UINT rtvCount = std::min<UINT>(requestedRtvCount, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT);
        ID3D11RenderTargetView *rawRtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
        ID3D11DepthStencilView *rawDsv = nullptr;
        ID3D11UnorderedAccessView *rawUavs[D3D11_PS_CS_UAV_REGISTER_COUNT]{};
        if (rtvCount < D3D11_PS_CS_UAV_REGISTER_COUNT) {
            ctx->OMGetRenderTargetsAndUnorderedAccessViews(rtvCount, rawRtvs, &rawDsv, rtvCount,
                D3D11_PS_CS_UAV_REGISTER_COUNT - rtvCount, rawUavs + rtvCount);
        } else {
            ctx->OMGetRenderTargets(rtvCount, rawRtvs, &rawDsv);
        }
        for (UINT i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i) rtvs[i].Attach(rawRtvs[i]);
        dsv.Attach(rawDsv);
        for (UINT i = rtvCount; i < D3D11_PS_CS_UAV_REGISTER_COUNT; ++i) uavs[i].Attach(rawUavs[i]);
        ID3D11ShaderResourceView *rawVsSrvs[D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT]{};
        ID3D11ShaderResourceView *rawPsSrvs[D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT]{};
        ID3D11ShaderResourceView *rawGsSrvs[D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT]{};
        ID3D11ShaderResourceView *rawHsSrvs[D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT]{};
        ID3D11ShaderResourceView *rawDsSrvs[D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT]{};
        ID3D11ShaderResourceView *rawCsSrvs[D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT]{};
        ctx->VSGetShaderResources(0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT, rawVsSrvs);
        ctx->PSGetShaderResources(0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT, rawPsSrvs);
        ctx->GSGetShaderResources(0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT, rawGsSrvs);
        ctx->HSGetShaderResources(0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT, rawHsSrvs);
        ctx->DSGetShaderResources(0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT, rawDsSrvs);
        ctx->CSGetShaderResources(0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT, rawCsSrvs);
        ID3D11SamplerState *rawPsSampler0 = nullptr;
        ctx->PSGetSamplers(0, 1, &rawPsSampler0);
        psSampler0.Attach(rawPsSampler0);
        for (UINT i = 0; i < D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT; ++i) {
            vsSrvs[i].Attach(rawVsSrvs[i]); psSrvs[i].Attach(rawPsSrvs[i]); gsSrvs[i].Attach(rawGsSrvs[i]);
            hsSrvs[i].Attach(rawHsSrvs[i]); dsSrvs[i].Attach(rawDsSrvs[i]); csSrvs[i].Attach(rawCsSrvs[i]);
        }
        ID3D11VertexShader *rawVS = nullptr; ctx->VSGetShader(&rawVS, nullptr, nullptr); vs.Attach(rawVS);
        ID3D11PixelShader *rawPS = nullptr; ctx->PSGetShader(&rawPS, nullptr, nullptr); ps.Attach(rawPS);
        ID3D11GeometryShader *rawGS = nullptr; ctx->GSGetShader(&rawGS, nullptr, nullptr); gs.Attach(rawGS);
        ID3D11HullShader *rawHS = nullptr; ctx->HSGetShader(&rawHS, nullptr, nullptr); hs.Attach(rawHS);
        ID3D11DomainShader *rawDS = nullptr; ctx->DSGetShader(&rawDS, nullptr, nullptr); ds.Attach(rawDS);
        ID3D11InputLayout *rawLayout = nullptr; ctx->IAGetInputLayout(&rawLayout); inputLayout.Attach(rawLayout);
        ctx->IAGetPrimitiveTopology(&topology);
        ID3D11Buffer *rawVB = nullptr; ctx->IAGetVertexBuffers(0, 1, &rawVB, &vertexStride, &vertexOffset); vertexBuffer0.Attach(rawVB);
        ID3D11RasterizerState *rawRaster = nullptr; ctx->RSGetState(&rawRaster); rasterizer.Attach(rawRaster);
        ctx->RSGetViewports(&viewportCount, viewports);
        ctx->RSGetScissorRects(&scissorCount, scissors);
        ID3D11BlendState *rawBlend = nullptr; ctx->OMGetBlendState(&rawBlend, blendFactor, &sampleMask); blend.Attach(rawBlend);
        ID3D11DepthStencilState *rawDepth = nullptr; ctx->OMGetDepthStencilState(&rawDepth, &stencilRef); depthState.Attach(rawDepth);
        ID3D11Predicate *rawPredication = nullptr; ctx->GetPredication(&rawPredication, &predicationValue); predication.Attach(rawPredication);
    }

    void Restore(ID3D11DeviceContext *ctx, uint32_t rtvCount) {
        ctx->VSSetShader(vs.Get(), nullptr, 0);
        ctx->PSSetShader(ps.Get(), nullptr, 0);
        ctx->GSSetShader(gs.Get(), nullptr, 0);
        ctx->HSSetShader(hs.Get(), nullptr, 0);
        ctx->DSSetShader(ds.Get(), nullptr, 0);
        ctx->IASetInputLayout(inputLayout.Get());
        ctx->IASetPrimitiveTopology(topology);
        ID3D11Buffer *vb = vertexBuffer0.Get();
        ctx->IASetVertexBuffers(0, 1, &vb, &vertexStride, &vertexOffset);
        ctx->RSSetState(rasterizer.Get());
        ctx->RSSetViewports(viewportCount, viewportCount ? viewports : nullptr);
        ctx->RSSetScissorRects(scissorCount, scissorCount ? scissors : nullptr);
        ctx->OMSetBlendState(blend.Get(), blendFactor, sampleMask);
        ctx->OMSetDepthStencilState(depthState.Get(), stencilRef);
        ctx->SetPredication(predication.Get(), predicationValue);
        ID3D11RenderTargetView *rawRtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
        ID3D11UnorderedAccessView *rawUavs[D3D11_PS_CS_UAV_REGISTER_COUNT]{};
        for (UINT i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i) rawRtvs[i] = rtvs[i].Get();
        const UINT count = std::min<UINT>(rtvCount, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT);
        for (UINT i = count; i < D3D11_PS_CS_UAV_REGISTER_COUNT; ++i) rawUavs[i] = uavs[i].Get();
        if (count < D3D11_PS_CS_UAV_REGISTER_COUNT) {
            ctx->OMSetRenderTargetsAndUnorderedAccessViews(count, rawRtvs, dsv.Get(), count,
                D3D11_PS_CS_UAV_REGISTER_COUNT - count, rawUavs + count, nullptr);
        } else {
            ctx->OMSetRenderTargets(count, rawRtvs, dsv.Get());
        }
        ID3D11ShaderResourceView *rawVsSrvs[D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT]{};
        ID3D11ShaderResourceView *rawPsSrvs[D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT]{};
        ID3D11ShaderResourceView *rawGsSrvs[D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT]{};
        ID3D11ShaderResourceView *rawHsSrvs[D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT]{};
        ID3D11ShaderResourceView *rawDsSrvs[D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT]{};
        ID3D11ShaderResourceView *rawCsSrvs[D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT]{};
        for (UINT i = 0; i < D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT; ++i) {
            rawVsSrvs[i] = vsSrvs[i].Get(); rawPsSrvs[i] = psSrvs[i].Get(); rawGsSrvs[i] = gsSrvs[i].Get();
            rawHsSrvs[i] = hsSrvs[i].Get(); rawDsSrvs[i] = dsSrvs[i].Get(); rawCsSrvs[i] = csSrvs[i].Get();
        }
        ctx->VSSetShaderResources(0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT, rawVsSrvs);
        ctx->PSSetShaderResources(0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT, rawPsSrvs);
        ctx->GSSetShaderResources(0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT, rawGsSrvs);
        ctx->HSSetShaderResources(0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT, rawHsSrvs);
        ctx->DSSetShaderResources(0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT, rawDsSrvs);
        ctx->CSSetShaderResources(0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT, rawCsSrvs);
        ID3D11SamplerState *rawSampler0 = psSampler0.Get();
        ctx->PSSetSamplers(0, 1, &rawSampler0);
    }
};

bool EnsureMinecraftAtlas(ID3D11DeviceContext *context, Stage4TriangleRenderer &renderer,
                          const uint8_t *rgba, uint32_t width, uint32_t height, uint64_t revision,
                          const std::string &resourceId) {
    if (!context || !rgba || width == 0 || height == 0 || width > rlmc::visual::kMaxTextureDimension ||
        height > rlmc::visual::kMaxTextureDimension || uint64_t(width) * height * 4ull > rlmc::visual::kMaxAtlasBytes)
        return false;

    uint32_t actualWidth = width, actualHeight = height;
    uint64_t targetRevision = revision;
    uint64_t targetFullSequence = 0;
    std::vector<uint8_t> fullPixels;
    std::vector<ReceivedAtlasPatch> patches;
    bool atlasFound = false;
    const bool rebuildTexture = !renderer.minecraft_atlas_texture || !renderer.minecraft_atlas_srv ||
        renderer.minecraft_atlas_width != width || renderer.minecraft_atlas_height != height ||
        renderer.minecraft_atlas_resource_id != resourceId;
    {
        std::lock_guard<std::mutex> lock(g_visual_packet_mutex);
        const auto found = g_visual_atlases.find(resourceId);
        if (found != g_visual_atlases.end() && found->second) {
            atlasFound = true;
            const ReceivedAtlasResource &atlas = *found->second;
            actualWidth = atlas.width;
            actualHeight = atlas.height;
            targetRevision = atlas.revision;
            targetFullSequence = atlas.fullSequence;
            if (rebuildTexture) {
                fullPixels = atlas.rgba;
            } else if (targetRevision != renderer.minecraft_atlas_revision) {
                const bool needFullRefresh = renderer.minecraft_atlas_revision < atlas.fullSequence ||
                    renderer.minecraft_atlas_revision < atlas.droppedPatchSequence;
                if (needFullRefresh) {
                    fullPixels = atlas.rgba;
                } else {
                    for (const ReceivedAtlasPatch &patch : atlas.patches) {
                        if (patch.sequence > renderer.minecraft_atlas_revision)
                            patches.push_back(patch);
                    }
                    // A revision changed but its patch history is unavailable: recover from the
                    // canonical CPU image rather than leave a stale GPU atlas in use.
                    if (patches.empty()) fullPixels = atlas.rgba;
                }
            }
        }
    }

    if (!atlasFound && rebuildTexture) {
        const size_t fullSize = size_t(width) * height * 4u;
        fullPixels.assign(rgba, rgba + fullSize);
    }
    if (actualWidth == 0 || actualHeight == 0 ||
        uint64_t(actualWidth) * actualHeight * 4ull > rlmc::visual::kMaxAtlasBytes ||
        actualWidth > rlmc::visual::kMaxTextureDimension || actualHeight > rlmc::visual::kMaxTextureDimension)
        return false;

    if (rebuildTexture) {
        if (fullPixels.empty()) return false;
        Microsoft::WRL::ComPtr<ID3D11Device> device;
        context->GetDevice(device.GetAddressOf());
        if (!device) return false;
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = actualWidth; desc.Height = actualHeight; desc.MipLevels = 1; desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        desc.SampleDesc.Count = 1; desc.SampleDesc.Quality = 0;
        desc.Usage = D3D11_USAGE_DEFAULT; desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA initial{};
        initial.pSysMem = fullPixels.data(); initial.SysMemPitch = actualWidth * 4u;
        initial.SysMemSlicePitch = actualWidth * actualHeight * 4u;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
        HRESULT hr = device->CreateTexture2D(&desc, &initial, texture.GetAddressOf());
        if (FAILED(hr)) {
            char msg[192]{}; sprintf_s(msg, "RLMC Visual: texture atlas CreateTexture2D failed (HRESULT=0x%08lX, %ux%u)", (unsigned long)hr, actualWidth, actualHeight); Log(msg); return false;
        }
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
        hr = device->CreateShaderResourceView(texture.Get(), nullptr, srv.GetAddressOf());
        if (FAILED(hr)) {
            char msg[160]{}; sprintf_s(msg, "RLMC Visual: texture atlas CreateShaderResourceView failed (HRESULT=0x%08lX)", (unsigned long)hr); Log(msg); return false;
        }
        renderer.minecraft_atlas_texture = std::move(texture);
        renderer.minecraft_atlas_srv = std::move(srv);
        renderer.minecraft_atlas_width = actualWidth;
        renderer.minecraft_atlas_height = actualHeight;
        renderer.minecraft_atlas_revision = targetRevision;
        renderer.minecraft_atlas_resource_id = resourceId;
        Log("RLMC Visual: registered atlas uploaded once; subsequent sprite animation uses bounded sub-rectangle uploads.");
    } else if (!fullPixels.empty()) {
        // Atlas re-register or dropped patch history: one recovery upload, then resume deltas.
        context->UpdateSubresource(renderer.minecraft_atlas_texture.Get(), 0, nullptr,
            fullPixels.data(), actualWidth * 4u, 0);
        renderer.minecraft_atlas_revision = targetRevision;
    } else if (!patches.empty()) {
        for (const ReceivedAtlasPatch &patch : patches) {
            if (patch.rgba.empty() || patch.width == 0 || patch.height == 0 ||
                uint64_t(patch.x) + patch.width > actualWidth || uint64_t(patch.y) + patch.height > actualHeight)
                continue;
            D3D11_BOX box{};
            box.left = patch.x; box.right = patch.x + patch.width;
            box.top = patch.y; box.bottom = patch.y + patch.height;
            box.front = 0; box.back = 1;
            context->UpdateSubresource(renderer.minecraft_atlas_texture.Get(), 0, &box,
                patch.rgba.data(), patch.width * 4u, 0);
        }
        renderer.minecraft_atlas_revision = targetRevision;
    }
    (void)targetFullSequence;

    if (!renderer.minecraft_atlas_sampler) {
        Microsoft::WRL::ComPtr<ID3D11Device> device;
        context->GetDevice(device.GetAddressOf());
        if (!device) return false;
        D3D11_SAMPLER_DESC desc{};
        desc.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
        desc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
        desc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
        desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        desc.MipLODBias = 0.0f; desc.MaxAnisotropy = 1;
        desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
        desc.MinLOD = 0.0f; desc.MaxLOD = 0.0f;
        HRESULT hr = device->CreateSamplerState(&desc, renderer.minecraft_atlas_sampler.GetAddressOf());
        if (FAILED(hr)) {
            char msg[160]{}; sprintf_s(msg, "RLMC Visual: atlas sampler creation failed (HRESULT=0x%08lX)", (unsigned long)hr); Log(msg); return false;
        }
    }
    return true;
}

bool EnsureMinecraftAlphaBlendState(ID3D11DeviceContext *context, Stage4TriangleRenderer &renderer) {
    if (context == nullptr) return false;
    if (renderer.minecraft_alpha_blend_state) return true;
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    context->GetDevice(device.GetAddressOf());
    if (!device) return false;
    D3D11_BLEND_DESC desc{};
    desc.AlphaToCoverageEnable = FALSE;
    desc.IndependentBlendEnable = FALSE;
    auto &target = desc.RenderTarget[0];
    target.BlendEnable = TRUE;
    target.SrcBlend = D3D11_BLEND_SRC_ALPHA;
    target.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    target.BlendOp = D3D11_BLEND_OP_ADD;
    target.SrcBlendAlpha = D3D11_BLEND_ONE;
    target.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    target.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    target.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    const HRESULT hr = device->CreateBlendState(&desc, renderer.minecraft_alpha_blend_state.GetAddressOf());
    if (FAILED(hr)) {
        char message[192]{};
        sprintf_s(message, "RLMC Visual: translucent D3D11 blend-state creation failed (HRESULT=0x%08lX)", static_cast<unsigned long>(hr));
        Log(message);
        return false;
    }
    Log("RLMC Visual: alpha blend state created (SRC_ALPHA / INV_SRC_ALPHA, depth writes disabled for translucent blocks).");
    return true;
}

bool IsHdrSceneTarget(reshade::api::device *device, reshade::api::resource_view rtv,
                      reshade::api::resource_view dsv, uint64_t *resourceHandleOut) {
    using namespace reshade::api;
    if (device == nullptr || rtv.handle == 0 || dsv.handle == 0) return false;
    const resource colorResource = device->get_resource_from_view(rtv);
    const resource depthResource = device->get_resource_from_view(dsv);
    if (colorResource.handle == 0 || depthResource.handle == 0) return false;
    const resource_desc colorDesc = device->get_resource_desc(colorResource);
    const resource_desc depthDesc = device->get_resource_desc(depthResource);
    const resource_view_desc colorViewDesc = device->get_resource_view_desc(rtv);
    if (colorDesc.type == resource_type::buffer || depthDesc.type == resource_type::buffer) return false;
    if (colorDesc.texture.width != 1920 || colorDesc.texture.height != 1080 ||
        colorDesc.texture.format != format::r16g16b16a16_float ||
        colorViewDesc.format != format::r16g16b16a16_float ||
        colorDesc.texture.samples != 1 || depthDesc.texture.width != 1920 || depthDesc.texture.height != 1080)
        return false;
    if (resourceHandleOut != nullptr) *resourceHandleOut = static_cast<uint64_t>(colorResource.handle);
    return true;
}

void TrySelectStage4HdrTarget(reshade::api::device *device, uint32_t count,
                              const reshade::api::resource_view *rtvs, reshade::api::resource_view dsv) {
    if (device == nullptr || rtvs == nullptr || dsv.handle == 0) return;
    {
        std::lock_guard<std::mutex> lock(g_stage4_target_mutex);
        if (g_stage4_selected_hdr_view.handle != 0) return;
    }
    for (uint32_t i = 0; i < count; ++i) {
        uint64_t resourceHandle = 0;
        if (!IsHdrSceneTarget(device, rtvs[i], dsv, &resourceHandle)) continue;
        bool selected = false;
        {
            std::lock_guard<std::mutex> lock(g_stage4_target_mutex);
            if (g_stage4_selected_hdr_view.handle == 0) {
                g_stage4_selected_hdr_view = rtvs[i];
                g_stage4_selected_hdr_resource = resourceHandle;
                selected = true;
            }
        }
        if (selected) {
            char message[256]{};
            sprintf_s(message, "Stage4 selected HDR scene target: resource=%p view=%p size=1920x1080 format=R16G16B16A16_FLOAT; triangle is pending for the next draw callback while Candidate01 is bound as an RTV.",
                reinterpret_cast<void *>(static_cast<uintptr_t>(resourceHandle)),
                reinterpret_cast<void *>(static_cast<uintptr_t>(rtvs[i].handle)));
            Log(message);
            return;
        }
    }
}

bool OutputBindingsContain(const Stage4OutputBindingSnapshot &snapshot, reshade::api::resource_view view) {
    if (!snapshot.valid || view.handle == 0) return false;
    const uint32_t count = std::min<uint32_t>(snapshot.count, kStage2MaxRtvSlots);
    for (uint32_t i = 0; i < count; ++i)
        if (snapshot.rtvs[i].handle == view.handle) return true;
    return false;
}

template <typename SourceVertex, typename OutputContainer>
bool BuildProjectedVertices(const rlmc::geometry_test::Packet &cameraPacket,
                            const SourceVertex *sourceVertices,
                            uint32_t sourceVertexCount, const float meshOrigin[3], bool textured, uint32_t materialMode,
                            OutputContainer &outVertices, uint32_t &outCount, bool cullBackfaces = false,
                            uint64_t *backfaceCulledOut = nullptr, uint64_t *frustumCulledOut = nullptr) {
    constexpr float kPi = 3.14159265358979323846f;
    constexpr float kRotatorUnitsToRadians = 2.0f * kPi / 65536.0f;
    constexpr float kNearPlane = 10.0f;
    constexpr float kFarPlane = 100000.0f;
    constexpr float kViewportAspect = 1920.0f / 1080.0f;
    if (sourceVertices == nullptr || sourceVertexCount < 3u || sourceVertexCount > kMaxVisualSourceVertexCount ||
        (sourceVertexCount % 3u) != 0u || meshOrigin == nullptr) return false;

    const float pitch = static_cast<float>(cameraPacket.cameraRotation[0]) * kRotatorUnitsToRadians;
    const float yaw = static_cast<float>(cameraPacket.cameraRotation[1]) * kRotatorUnitsToRadians;
    const float roll = static_cast<float>(cameraPacket.cameraRotation[2]) * kRotatorUnitsToRadians;
    const float cp = std::cos(pitch), sp = std::sin(pitch);
    const float cy = std::cos(yaw), sy = std::sin(yaw);
    const float cr = std::cos(roll), sr = std::sin(roll);
    const float forward[3] = { cp * cy, cp * sy, sp };
    const float rightBase[3] = { -sy, cy, 0.0f };
    const float upBase[3] = { -sp * cy, -sp * sy, cp };
    const float right[3] = {
        rightBase[0] * cr + upBase[0] * sr,
        rightBase[1] * cr + upBase[1] * sr,
        rightBase[2] * cr + upBase[2] * sr
    };
    const float up[3] = {
        upBase[0] * cr - rightBase[0] * sr,
        upBase[1] * cr - rightBase[1] * sr,
        upBase[2] * cr - rightBase[2] * sr
    };

    const float halfHorizontalFov = cameraPacket.cameraFov * (kPi / 360.0f);
    const float tanHalfH = std::tan(halfHorizontalFov);
    const float tanHalfV = tanHalfH / kViewportAspect;
    if (!std::isfinite(tanHalfH) || !std::isfinite(tanHalfV) || tanHalfH <= 0.0f || tanHalfV <= 0.0f)
        return false;

    struct ClipVertex {
        float x, y, z;
        float r, g, b, a;
        float u, v, textureEnabled, lightFactor;
    };
    const auto decodeSrgbCpu = [](float value) {
        value = (std::max)(0.0f, (std::min)(1.0f, value));
        return value <= 0.04045f ? value / 12.92f : std::pow((value + 0.055f) / 1.055f, 2.4f);
    };
    const auto encodeSrgbCpu = [](float value) {
        value = (std::max)(0.0f, (std::min)(1.0f, value));
        return value <= 0.0031308f ? value * 12.92f : 1.055f * std::pow(value, 1.0f / 2.4f) - 0.055f;
    };
    struct ViewPosition { float x, y, z; };
    const auto makeViewPosition = [&](const auto &src) -> ViewPosition {
        const float worldX = meshOrigin[0] + src.x;
        const float worldY = meshOrigin[1] + src.y;
        const float worldZ = meshOrigin[2] + src.z;
        const float dx = worldX - cameraPacket.cameraPosition[0];
        const float dy = worldY - cameraPacket.cameraPosition[1];
        const float dz = worldZ - cameraPacket.cameraPosition[2];
        return ViewPosition{
            dx * right[0] + dy * right[1] + dz * right[2],
            dx * up[0] + dy * up[1] + dz * up[2],
            dx * forward[0] + dy * forward[1] + dz * forward[2]
        };
    };
    const auto makeViewVertex = [&](const auto &src, const ViewPosition &position) {
        const uint32_t rgba = src.color;
        ClipVertex view{};
        view.x = position.x; view.y = position.y; view.z = position.z;
        view.r = static_cast<float>(rgba & 0xFFu) / 255.0f;
        view.g = static_cast<float>((rgba >> 8) & 0xFFu) / 255.0f;
        view.b = static_cast<float>((rgba >> 16) & 0xFFu) / 255.0f;
        view.a = static_cast<float>((rgba >> 24) & 0xFFu) / 255.0f;
        view.u = src.u; view.v = src.v;
        const uint32_t shaderMaterialMode = materialMode == rlmc::visual::kMaterialFluid
            ? rlmc::visual::kMaterialTranslucent : materialMode;
        view.textureEnabled = textured ? static_cast<float>(shaderMaterialMode + 1u) : 0.0f;
        const uint32_t faceShadeCode = (src.flags >> 4) & 0x7u;
        float faceShade = 1.0f;
        switch (faceShadeCode) {
        case 1u: faceShade = 0.5f; break; // DOWN
        case 2u: faceShade = 0.8f; break; // NORTH/SOUTH
        case 3u: faceShade = 0.6f; break; // EAST/WEST
        default: break;                   // UP or unshaded quad
        }
        // New v2 senders pack Minecraft's RGB lightmap into flags[8..31]. Keep the two
        // material families separate: opaque/cutout use Minecraft-compatible terrain-space
        // multiplication; blended materials retain the previous linear-light composition.
        if (textured) {
            const float lightRByte = static_cast<float>((src.flags >> 8) & 0xFFu) / 255.0f;
            const float lightGByte = static_cast<float>((src.flags >> 16) & 0xFFu) / 255.0f;
            const float lightBByte = static_cast<float>((src.flags >> 24) & 0xFFu) / 255.0f;
            const bool particleRgbIsNumeric = (src.flags & 0x1u) != 0u;
            if (materialMode == rlmc::visual::kMaterialOpaque ||
                materialMode == rlmc::visual::kMaterialCutout) {
                view.r *= lightRByte;
                view.g *= lightGByte;
                view.b *= lightBByte;
            } else {
                const float lightR = decodeSrgbCpu(lightRByte);
                const float lightG = decodeSrgbCpu(lightGByte);
                const float lightB = decodeSrgbCpu(lightBByte);
                const auto blendColor = [&](float component, float light) {
                    return encodeSrgbCpu((particleRgbIsNumeric ? component : decodeSrgbCpu(component)) * light);
                };
                view.r = blendColor(view.r, lightR);
                view.g = blendColor(view.g, lightG);
                view.b = blendColor(view.b, lightB);
            }
            view.lightFactor = faceShade;
        } else {
            const float skyRaw = static_cast<float>((src.light >> 20) & 0xFu) / 15.0f;
            const float blockRaw = static_cast<float>((src.light >> 4) & 0xFu) / 15.0f;
            const auto lightmapCurve = [](float value) {
                value = (std::max)(0.0f, (std::min)(1.0f, value));
                return value / (4.0f - 3.0f * value);
            };
            const float skyBrightness = lightmapCurve(skyRaw);
            const float blockBrightness = lightmapCurve(blockRaw) * 0.88f;
            const float combinedLight = skyBrightness + blockBrightness * (1.0f - skyBrightness);
            const float worldBrightness = (std::max)(0.025f, (std::min)(1.0f, combinedLight));
            view.lightFactor = textured ? worldBrightness * faceShade : 1.0f;
        }
        return view;
    };
    const auto interpolate = [](const ClipVertex &a, const ClipVertex &b, float t) {
        return ClipVertex{
            a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t,
            a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t,
            a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t,
            a.u + (b.u - a.u) * t, a.v + (b.v - a.v) * t,
            a.textureEnabled + (b.textureEnabled - a.textureEnabled) * t,
            a.lightFactor + (b.lightFactor - a.lightFactor) * t
        };
    };
    const auto project = [&](const ClipVertex &src) {
        const float z = (std::max)(src.z, kNearPlane);
        Stage4TriangleVertex dst{};
        dst.x = src.x / (z * tanHalfH);
        dst.y = src.y / (z * tanHalfV);
        dst.z = kFarPlane / (kFarPlane - kNearPlane) -
            (kNearPlane * kFarPlane) / ((kFarPlane - kNearPlane) * z);
        dst.r = src.r; dst.g = src.g; dst.b = src.b; dst.a = src.a;
        dst.inverseViewDepth = src.z > 0.0f ? 1.0f / src.z : 0.0f;
        dst.depthCorrectionA = rlmc::geometry_test::kDepthCorrectionA;
        dst.depthCorrectionScale = rlmc::geometry_test::kDepthCorrectionScale;
        dst.depthCorrectionShift = rlmc::geometry_test::kDepthCorrectionShift;
        dst.depthCorrectionWidth = rlmc::geometry_test::kDepthCorrectionWidth;
        const bool unsyncedCamera = (cameraPacket.meshRevision & rlmc::geometry_test::kCameraUnsyncedFlag) != 0u;
        dst.depthCorrectionEnabled = src.z > 0.0f ? (unsyncedCamera ? 2.0f : 1.0f) : 0.0f;
        dst.screenU = dst.x * 0.5f + 0.5f;
        dst.screenV = 0.5f - dst.y * 0.5f;
        // Keep UVs perspective-correct although this renderer's projected clip-space w is 1:
        // the pixel shader divides interpolated UV/depth by interpolated inverse depth.
        dst.u = src.u * dst.inverseViewDepth;
        dst.v = src.v * dst.inverseViewDepth;
        // Rocket League world-space Z is vertical; the assumed arena ground plane is Z=0.
        // Use absolute height over that plane so tilting the camera does not change this input.
        dst.cameraHeightAboveGround = std::fabs(cameraPacket.cameraPosition[2] - rlmc::geometry_test::kGroundPlaneWorldZ);
        dst.depthCorrectionGlobalA = cameraPacket.depthCorrectionGlobalA;
        dst.depthCorrectionGlobalScale = cameraPacket.depthCorrectionGlobalScale;
        dst.depthCorrectionGlobalShift = cameraPacket.depthCorrectionGlobalShift;
        dst.depthCorrectionGlobalWidth = cameraPacket.depthCorrectionGlobalWidth;
        dst.textureEnabled = src.textureEnabled; dst.lightFactor = src.lightFactor;
        if (!std::isfinite(dst.x) || !std::isfinite(dst.y) || !std::isfinite(dst.z)) {
            dst.x = 3.0f; dst.y = 3.0f; dst.z = 1.1f;
        }
        return dst;
    };
    const auto appendOffscreenTriangle = [&](const ClipVertex tri[3]) {
        if (outCount + 3u > outVertices.size()) return false;
        for (uint32_t i = 0; i < 3u; ++i) {
            Stage4TriangleVertex dst{};
            dst.x = 3.0f; dst.y = 3.0f; dst.z = 1.1f;
            dst.r = tri[i].r; dst.g = tri[i].g; dst.b = tri[i].b; dst.a = tri[i].a;
            dst.u = tri[i].u; dst.v = tri[i].v; dst.textureEnabled = tri[i].textureEnabled; dst.lightFactor = tri[i].lightFactor;
            outVertices[outCount++] = dst;
        }
        return true;
    };

    outCount = 0;
    for (uint32_t base = 0; base < sourceVertexCount; base += 3u) {
        const SourceVertex &sourceA = sourceVertices[base];
        const SourceVertex &sourceB = sourceVertices[base + 1u];
        const SourceVertex &sourceC = sourceVertices[base + 2u];
        const ViewPosition position[3] = {
            makeViewPosition(sourceA), makeViewPosition(sourceB), makeViewPosition(sourceC)
        };
        // Reject a triangle before expensive colour/light processing if all three vertices lie
        // outside any one view-frustum plane. This is conservative: partially visible triangles
        // still go through the existing near-plane clipper and GPU viewport clipping.
        const auto outsidePlane = [&](auto signedDistance) {
            return signedDistance(position[0]) > 0.0f &&
                   signedDistance(position[1]) > 0.0f &&
                   signedDistance(position[2]) > 0.0f;
        };
        const bool outsideFrustum =
            outsidePlane([&](const ViewPosition &p) { return p.x - p.z * tanHalfH; }) ||
            outsidePlane([&](const ViewPosition &p) { return -p.x - p.z * tanHalfH; }) ||
            outsidePlane([&](const ViewPosition &p) { return p.y - p.z * tanHalfV; }) ||
            outsidePlane([&](const ViewPosition &p) { return -p.y - p.z * tanHalfV; }) ||
            (position[0].z < kNearPlane && position[1].z < kNearPlane && position[2].z < kNearPlane);
        if (outsideFrustum) {
            if (frustumCulledOut != nullptr) ++(*frustumCulledOut);
            continue;
        }
        // All RLMC geometry is mapped from Minecraft coordinates (X,Y,Z) to (X,Z,Y), a
        // reflection. Consequently the triangle winding normal points inward; a face is front-
        // facing when dot(windingNormal, centroid-from-camera) is positive. Bit 7 opts a material
        // out (for Minecraft no-cull render types). Particles never opt into this culler because
        // their billboards are authored against Minecraft's camera and may be intentionally two-sided.
        const bool materialDisablesCull = ((sourceA.flags | sourceB.flags | sourceC.flags) & kVertexFlagDisableBackfaceCull) != 0u;
        if (cullBackfaces && !materialDisablesCull) {
            const float e1x = position[1].x - position[0].x;
            const float e1y = position[1].y - position[0].y;
            const float e1z = position[1].z - position[0].z;
            const float e2x = position[2].x - position[0].x;
            const float e2y = position[2].y - position[0].y;
            const float e2z = position[2].z - position[0].z;
            const float nx = e1y * e2z - e1z * e2y;
            const float ny = e1z * e2x - e1x * e2z;
            const float nz = e1x * e2y - e1y * e2x;
            const float cx = (position[0].x + position[1].x + position[2].x) / 3.0f;
            const float cy = (position[0].y + position[1].y + position[2].y) / 3.0f;
            const float cz = (position[0].z + position[1].z + position[2].z) / 3.0f;
            const float facing = nx * cx + ny * cy + nz * cz;
            const float areaSquared = nx * nx + ny * ny + nz * nz;
            // Degenerate triangles are discarded too; they cannot cover any pixels.
            if (!std::isfinite(facing) || !std::isfinite(areaSquared) || areaSquared <= 1.0e-10f || facing <= 1.0e-5f) {
                if (backfaceCulledOut != nullptr) ++(*backfaceCulledOut);
                continue;
            }
        }
        ClipVertex input[3] = {
            makeViewVertex(sourceA, position[0]), makeViewVertex(sourceB, position[1]), makeViewVertex(sourceC, position[2])
        };
        std::array<ClipVertex, 4> clipped{};
        uint32_t clippedCount = 0;
        for (uint32_t i = 0; i < 3u; ++i) {
            const ClipVertex &current = input[i];
            const ClipVertex &next = input[(i + 1u) % 3u];
            const bool currentInside = std::isfinite(current.z) && current.z >= kNearPlane;
            const bool nextInside = std::isfinite(next.z) && next.z >= kNearPlane;
            if (currentInside && nextInside) {
                if (clippedCount < clipped.size()) clipped[clippedCount++] = next;
            } else if (currentInside && !nextInside) {
                const float denominator = next.z - current.z;
                if (std::isfinite(denominator) && std::fabs(denominator) > 1.0e-6f && clippedCount < clipped.size()) {
                    const float t = (kNearPlane - current.z) / denominator;
                    clipped[clippedCount++] = interpolate(current, next, t);
                }
            } else if (!currentInside && nextInside) {
                const float denominator = next.z - current.z;
                if (std::isfinite(denominator) && std::fabs(denominator) > 1.0e-6f) {
                    const float t = (kNearPlane - current.z) / denominator;
                    if (clippedCount < clipped.size()) clipped[clippedCount++] = interpolate(current, next, t);
                    if (clippedCount < clipped.size()) clipped[clippedCount++] = next;
                }
            }
        }
        if (clippedCount < 3u) {
            if (!appendOffscreenTriangle(input)) return false;
            continue;
        }
        for (uint32_t i = 1u; i + 1u < clippedCount; ++i) {
            if (outCount + 3u > outVertices.size()) return false;
            outVertices[outCount++] = project(clipped[0]);
            outVertices[outCount++] = project(clipped[i]);
            outVertices[outCount++] = project(clipped[i + 1u]);
        }
    }
    return outCount >= 3u && outCount <= kMaxProjectedVertexCount && (outCount % 3u) == 0u;
}

bool BuildStage5ProjectedVertices(const rlmc::geometry_test::Packet &packet,
                                  std::vector<Stage4TriangleVertex> &outVertices,
                                  uint32_t &outCount) {
    return BuildProjectedVertices(packet, packet.vertices, packet.vertexCount, packet.meshOrigin, false,
        rlmc::visual::kMaterialOpaque, outVertices, outCount);
}

void SortProjectedTrianglesBackToFront(std::vector<Stage4TriangleVertex> &vertices) {
    const uint32_t vertexCount = static_cast<uint32_t>(vertices.size());
    if (vertexCount < 6u || vertexCount > kMaxVisualFrameVertices || (vertexCount % 3u) != 0u) return;
    struct Triangle { Stage4TriangleVertex v[3]; float sortKey; size_t originalOrder; };
    std::vector<Triangle> triangles;
    triangles.reserve(vertexCount / 3u);
    for (uint32_t i = 0; i < vertexCount; i += 3u) {
        Triangle tri{};
        tri.v[0] = vertices[i]; tri.v[1] = vertices[i + 1u]; tri.v[2] = vertices[i + 2u];
        // inverse view depth is 1/z: lower values are farther away. Offscreen clipped triangles
        // have a zero key and naturally sort first, where they cannot affect visible blending.
        tri.sortKey = (tri.v[0].inverseViewDepth + tri.v[1].inverseViewDepth + tri.v[2].inverseViewDepth) / 3.0f;
        tri.originalOrder = i / 3u;
        triangles.push_back(tri);
    }
    std::stable_sort(triangles.begin(), triangles.end(), [](const Triangle &a, const Triangle &b) {
        if (a.sortKey != b.sortKey) return a.sortKey < b.sortKey;
        return a.originalOrder < b.originalOrder;
    });
    std::vector<Stage4TriangleVertex> sorted;
    sorted.reserve(vertexCount);
    for (const Triangle &tri : triangles)
        for (const Stage4TriangleVertex &v : tri.v) sorted.push_back(v);
    vertices.swap(sorted);
}

bool RefreshVisualAtlasSnapshot(const std::string &resourceId) {
    std::lock_guard<std::mutex> lock(g_visual_packet_mutex);
    const auto found = g_visual_atlases.find(resourceId);
    if (found == g_visual_atlases.end() || !found->second || found->second->rgba.empty()) return false;
    const auto &atlas = *found->second;
    if (g_stage5_frame_atlas_resource_id != resourceId ||
        g_stage5_frame_atlas_full_sequence != atlas.fullSequence ||
        g_stage5_frame_atlas_width != atlas.width || g_stage5_frame_atlas_height != atlas.height) {
        g_stage5_frame_atlas_rgba = atlas.rgba; // full copy only after registration/re-registration
        g_stage5_frame_atlas_resource_id = resourceId;
        g_stage5_frame_atlas_width = atlas.width;
        g_stage5_frame_atlas_height = atlas.height;
        g_stage5_frame_atlas_full_sequence = atlas.fullSequence;
    }
    // Keep the revision hot without copying 16 MiB: EnsureMinecraftAtlas applies small patches.
    g_stage5_frame_atlas_revision = atlas.revision;
    return !g_stage5_frame_atlas_rgba.empty();
}

bool IsVisualSectionInView(const rlmc::geometry_test::Packet &cameraPacket,
                           const rlmc::visual::Header &header) {
    constexpr float kPi = 3.14159265358979323846f;
    constexpr float kRotatorUnitsToRadians = 2.0f * kPi / 65536.0f;
    constexpr float kAspect = 1920.0f / 1080.0f;
    const float scale = header.rlUnitsPerBlock;
    const float origin[3] = {
        (static_cast<float>(header.sectionX * 16) - 0.5f) * scale,
        (static_cast<float>(header.sectionZ * 16) - 0.5f) * scale,
        static_cast<float>(header.sectionY * 16 - header.groundY) * scale +
            kMinecraftVisualVerticalLiftRLUnits
    };
    const float center[3] = { origin[0] + 8.0f * scale, origin[1] + 8.0f * scale, origin[2] + 8.0f * scale };
    const float radius = 14.0f * scale; // conservative sphere for a 16x16x16 block section
    const float pitch = static_cast<float>(cameraPacket.cameraRotation[0]) * kRotatorUnitsToRadians;
    const float yaw = static_cast<float>(cameraPacket.cameraRotation[1]) * kRotatorUnitsToRadians;
    const float roll = static_cast<float>(cameraPacket.cameraRotation[2]) * kRotatorUnitsToRadians;
    const float cp = std::cos(pitch), sp = std::sin(pitch), cy = std::cos(yaw), sy = std::sin(yaw);
    const float cr = std::cos(roll), sr = std::sin(roll);
    const float forward[3] = { cp * cy, cp * sy, sp };
    const float rightBase[3] = { -sy, cy, 0.0f };
    const float upBase[3] = { -sp * cy, -sp * sy, cp };
    const float right[3] = { rightBase[0] * cr + upBase[0] * sr,
        rightBase[1] * cr + upBase[1] * sr, rightBase[2] * cr + upBase[2] * sr };
    const float up[3] = { upBase[0] * cr - rightBase[0] * sr,
        upBase[1] * cr - rightBase[1] * sr, upBase[2] * cr - rightBase[2] * sr };
    const float dx = center[0] - cameraPacket.cameraPosition[0];
    const float dy = center[1] - cameraPacket.cameraPosition[1];
    const float dz = center[2] - cameraPacket.cameraPosition[2];
    const float viewX = dx * right[0] + dy * right[1] + dz * right[2];
    const float viewY = dx * up[0] + dy * up[1] + dz * up[2];
    const float viewZ = dx * forward[0] + dy * forward[1] + dz * forward[2];
    if (!std::isfinite(viewX) || !std::isfinite(viewY) || !std::isfinite(viewZ)) return false;
    constexpr float nearPlane = 10.0f, farPlane = 100000.0f;
    if (viewZ + radius < nearPlane || viewZ - radius > farPlane) return false;
    const float tanHalfH = std::tan(cameraPacket.cameraFov * (kPi / 360.0f));
    const float tanHalfV = tanHalfH / kAspect;
    if (!std::isfinite(tanHalfH) || !std::isfinite(tanHalfV) || tanHalfH <= 0.0f || tanHalfV <= 0.0f) return true;
    if (std::fabs(viewX) - radius > (std::max)(nearPlane, viewZ + radius) * tanHalfH) return false;
    if (std::fabs(viewY) - radius > (std::max)(nearPlane, viewZ + radius) * tanHalfV) return false;
    return true;
}

bool BuildMinecraftSectionBatches(const rlmc::geometry_test::Packet &cameraPacket,
                                  const std::vector<std::shared_ptr<const ReceivedVisualSection>> &sections) {
    constexpr uint32_t kMaxPerBatch = kMaxVisualFrameVertices;
    const auto perfStart = std::chrono::steady_clock::now();
    uint64_t visibleFluidSections = 0;
    uint64_t fluidSourceVertices = 0;
    uint64_t fluidProjectedVertices = 0;
    uint64_t fluidBackfaceCulled = 0;
    uint64_t fluidFrustumCulled = 0;
    uint64_t translucentSortMicros = 0;
    g_stage5_frame_batches.clear();
    uint64_t accumulated = 0;
    std::vector<std::shared_ptr<const ReceivedVisualSection>> ordered = sections;
    // Pre-compute sort distances once per snapshot. Dynamic particle frames are absolute world
    // geometry around synthetic section (0,0,0), so use their actual vertex centroid instead of
    // the synthetic section origin when ordering transparent resource batches.
    std::unordered_map<const ReceivedVisualSection *, float> sortDistanceSquared;
    sortDistanceSquared.reserve(ordered.size());
    for (const auto &section : ordered) {
        if (!section) continue;
        const auto &h = section->header;
        const float scale = h.rlUnitsPerBlock;
        float center[3] = {
            (static_cast<float>(h.sectionX * 16 + 8) - 0.5f) * scale,
            (static_cast<float>(h.sectionZ * 16 + 8) - 0.5f) * scale,
            static_cast<float>(h.sectionY * 16 + 8 - h.groundY) * scale + kMinecraftVisualVerticalLiftRLUnits
        };
        if ((section->particleFrame || section->entityMesh) && !section->vertices.empty()) {
            double sumX = 0.0, sumY = 0.0, sumZ = 0.0;
            const float originX = section->entityMesh ? 0.0f : -0.5f * scale;
            const float originY = section->entityMesh ? 0.0f : -0.5f * scale;
            const float originZ = section->entityMesh ? 0.0f : static_cast<float>(-h.groundY) * scale + kMinecraftVisualVerticalLiftRLUnits;
            for (const auto &v : section->vertices) {
                sumX += originX + v.x;
                sumY += originY + v.y;
                sumZ += originZ + v.z;
            }
            const double reciprocal = 1.0 / static_cast<double>(section->vertices.size());
            center[0] = static_cast<float>(sumX * reciprocal);
            center[1] = static_cast<float>(sumY * reciprocal);
            center[2] = static_cast<float>(sumZ * reciprocal);
        }
        const float dx = center[0] - cameraPacket.cameraPosition[0];
        const float dy = center[1] - cameraPacket.cameraPosition[1];
        const float dz = center[2] - cameraPacket.cameraPosition[2];
        sortDistanceSquared.emplace(section.get(), dx * dx + dy * dy + dz * dz);
    }
    std::stable_sort(ordered.begin(), ordered.end(), [&](const auto &a, const auto &b) {
        const auto da = a ? sortDistanceSquared[a.get()] : std::numeric_limits<float>::infinity();
        const auto db = b ? sortDistanceSquared[b.get()] : std::numeric_limits<float>::infinity();
        return da < db;
    });

    // A batch may combine sections only when both the draw pipeline and the registered
    // texture resource match. Otherwise UVs from another atlas would sample the wrong image.
    std::unordered_map<std::string, size_t> lastBatchByResourceAndMode;
    bool capLogged = false;
    for (const auto &section : ordered) {
        if (!section || section->vertices.size() < 3u || section->vertices.size() > kMaxVisualSourceVertexCount) continue;
        const auto &h = section->header;
        if (!section->particleFrame && !section->entityMesh && !IsVisualSectionInView(cameraPacket, h)) continue;
        const bool isFluidSection = h.flags == rlmc::visual::kMaterialFluid;
        if (isFluidSection) {
            ++visibleFluidSections;
            fluidSourceVertices += section->vertices.size();
        }
        // Project directly from the stored RLMV vertices. Building a temporary MockVertex vector
        // here used to allocate and copy every water vertex again on every visible render pass.
        const float scale = h.rlUnitsPerBlock;
        float origin[3] = {
            (static_cast<float>(h.sectionX * 16) - 0.5f) * scale,
            (static_cast<float>(h.sectionZ * 16) - 0.5f) * scale,
            static_cast<float>(h.sectionY * 16 - h.groundY) * scale + kMinecraftVisualVerticalLiftRLUnits
        };
        if (section->particleFrame) {
            origin[0] = -0.5f * scale; origin[1] = -0.5f * scale;
            origin[2] = static_cast<float>(-h.groundY) * scale + kMinecraftVisualVerticalLiftRLUnits;
        } else if (section->entityMesh) {
            origin[0] = 0.0f; origin[1] = 0.0f; origin[2] = 0.0f;
        }
        uint32_t projectedCount = 0;
        uint64_t meshBackfaceCulled = 0;
        uint64_t meshFrustumCulled = 0;
        // Baked block faces, model cubes and fluid boundary faces have consistent outward
        // winding. Particle billboards are excluded from backface culling; frustum culling remains safe.
        const bool projectionSucceeded = BuildProjectedVertices(cameraPacket, section->vertices.data(), static_cast<uint32_t>(section->vertices.size()),
                origin, true, h.flags, g_stage5_projection_scratch, projectedCount,
                !section->particleFrame, isFluidSection ? &meshBackfaceCulled : nullptr,
                isFluidSection ? &meshFrustumCulled : nullptr);
        if (isFluidSection) {
            fluidProjectedVertices += projectedCount;
            fluidBackfaceCulled += meshBackfaceCulled;
            fluidFrustumCulled += meshFrustumCulled;
        }
        if (!projectionSucceeded) continue;

        uint32_t projectedOffset = 0;
        // Opaque and cutout share one depth-writing draw; the pixel shader still selects the
        // per-vertex alpha-cutout rule from textureEnabled. This preserves cross-layer depth.
        const uint32_t drawMode = h.flags <= rlmc::visual::kMaterialCutout
            ? rlmc::visual::kMaterialOpaque : rlmc::visual::kMaterialTranslucent;
        while (projectedOffset < projectedCount && accumulated < kMaxVisualFrameVertices) {
            size_t batchIndex = static_cast<size_t>(-1);
            std::string batchKey = section->resourceId + "#" + std::to_string(drawMode);
            if (section->particleFrame) {
                // Keep the live particle list separate from terrain transparency: sorting a
                // smoke frame must only sort its capped billboard triangles, not every glass
                // or translucent section in the arena.
                batchKey += "#particles";
            } else if (drawMode == rlmc::visual::kMaterialTranslucent) {
                // Separate translucent model layers and world sections; entity meshes already
                // arrive as bounded, coalesced snapshots, so avoid re-sorting their triangles.
                batchKey += section->entityMesh ? "#entity:" : "#section:";
                batchKey += std::to_string(h.sectionX) + "," + std::to_string(h.sectionY) + "," +
                    std::to_string(h.sectionZ) + "#source:" + std::to_string(h.flags);
                if (section->entityMesh) batchKey += "#layer:" + std::to_string(h.groundY);
            }
            auto found = lastBatchByResourceAndMode.find(batchKey);
            if (found != lastBatchByResourceAndMode.end()) batchIndex = found->second;
            if (batchIndex == static_cast<size_t>(-1) ||
                g_stage5_frame_batches[batchIndex].vertices.size() >= kMaxPerBatch) {
                // Keep opaque/cutout in one draw so later sections share the same private DSV.
                // A translucent mode may use another bounded batch when it exceeds its cap.
                if (batchIndex != static_cast<size_t>(-1) &&
                    drawMode == rlmc::visual::kMaterialOpaque) break;
                Stage4ProjectedBatch batch{};
                batch.atlasResourceId = section->resourceId;
                batch.materialMode = drawMode;
                batch.sortTransparentTriangles = h.flags != rlmc::visual::kMaterialFluid && !section->entityMesh;
                batch.textured = true;
                batch.fluidSurface = isFluidSection;
                batch.lastSequence = h.sequence;
                batch.vertices.reserve((std::min)(kMaxPerBatch, projectedCount - projectedOffset));
                batchIndex = g_stage5_frame_batches.size();
                g_stage5_frame_batches.push_back(std::move(batch));
                lastBatchByResourceAndMode[batchKey] = batchIndex;
            }
            auto &batch = g_stage5_frame_batches[batchIndex];
            const uint32_t batchRemaining = static_cast<uint32_t>(kMaxPerBatch - batch.vertices.size());
            const uint64_t frameRemaining = kMaxVisualFrameVertices - accumulated;
            uint32_t take = static_cast<uint32_t>((std::min<uint64_t>)(projectedCount - projectedOffset,
                (std::min<uint64_t>)(batchRemaining, frameRemaining)));
            take -= take % 3u;
            if (take == 0u) break;
            batch.vertices.insert(batch.vertices.end(), g_stage5_projection_scratch.begin() + projectedOffset,
                g_stage5_projection_scratch.begin() + projectedOffset + take);
            for (uint32_t i = 0; i < take; ++i)
                batch.inverseDepthTotal += g_stage5_projection_scratch[projectedOffset + i].inverseViewDepth;
            batch.inverseDepthSamples += take;
            batch.lastSequence = (std::max)(batch.lastSequence, h.sequence);
            projectedOffset += take;
            accumulated += take;
        }
        if (projectedOffset < projectedCount && !capLogged) {
            Log("RLMC Visual: per-frame visible section vertex budget reached; farther section geometry is deferred until the next state change/frame.");
            capLogged = true;
        }
        if (accumulated >= kMaxVisualFrameVertices) break;
    }
    for (auto &batch : g_stage5_frame_batches) {
        if (batch.inverseDepthSamples > 0)
            batch.averageInverseDepth = static_cast<float>(batch.inverseDepthTotal / static_cast<double>(batch.inverseDepthSamples));
        if (batch.materialMode == rlmc::visual::kMaterialTranslucent && batch.sortTransparentTriangles && !batch.vertices.empty()) {
            const auto sortStart = std::chrono::steady_clock::now();
            SortProjectedTrianglesBackToFront(batch.vertices);
            translucentSortMicros += static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - sortStart).count());
        }
    }
    std::stable_sort(g_stage5_frame_batches.begin(), g_stage5_frame_batches.end(),
        [](const Stage4ProjectedBatch &a, const Stage4ProjectedBatch &b) {
            if (a.materialMode != b.materialMode) return a.materialMode < b.materialMode;
            if (a.materialMode == rlmc::visual::kMaterialTranslucent &&
                a.averageInverseDepth != b.averageInverseDepth)
                return a.averageInverseDepth < b.averageInverseDepth; // farther blended atlas batches first
            return false;
        });
    g_stage5_frame_batches.erase(std::remove_if(g_stage5_frame_batches.begin(), g_stage5_frame_batches.end(),
        [](const Stage4ProjectedBatch &b) { return b.vertices.size() < 3u; }), g_stage5_frame_batches.end());

    // Low-frequency telemetry identifies whether visible liquid is driving CPU projection/sorting cost.
    if (visibleFluidSections > 0) {
        static std::atomic<uint64_t> lastFluidPerfLogTick{ 0 };
        const uint64_t now = GetTickCount64();
        uint64_t previous = lastFluidPerfLogTick.load(std::memory_order_relaxed);
        if (now >= previous + 5000u && lastFluidPerfLogTick.compare_exchange_strong(
                previous, now, std::memory_order_relaxed)) {
            uint64_t projectedTotal = 0;
            uint64_t fluidBatches = 0;
            for (const auto &batch : g_stage5_frame_batches) {
                projectedTotal += batch.vertices.size();
                if (batch.materialMode == rlmc::visual::kMaterialTranslucent && !batch.sortTransparentTriangles)
                    ++fluidBatches;
            }
            const auto buildMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - perfStart).count();
            char perfMessage[384]{};
            sprintf_s(perfMessage,
                "RLMC visual perf: visibleFluidSections=%llu fluidSourceVertices=%llu fluidProjectedVertices=%llu fluidBackfaceCulledTriangles=%llu fluidFrustumCulledTriangles=%llu fluidBatches=%llu totalProjectedVertices=%llu transparentTriangleSortMs=%llu buildAndSortMs=%lld; fluid triangle sorting remains disabled; fluid surfaces depth-write.",
                static_cast<unsigned long long>(visibleFluidSections),
                static_cast<unsigned long long>(fluidSourceVertices),
                static_cast<unsigned long long>(fluidProjectedVertices),
                static_cast<unsigned long long>(fluidBackfaceCulled),
                static_cast<unsigned long long>(fluidFrustumCulled),
                static_cast<unsigned long long>(fluidBatches),
                static_cast<unsigned long long>(projectedTotal),
                static_cast<unsigned long long>(translucentSortMicros / 1000u),
                static_cast<long long>(buildMs));
            Log(perfMessage);
        }
    }
    return !g_stage5_frame_batches.empty();
}

bool DrawStage4TriangleIntoHdr(reshade::api::command_list *cmdList,
                               reshade::api::resource_view targetView,
                               reshade::api::resource_view depthView,
                               uint32_t restoreRtvCount,
                               const Stage4TriangleVertex *dynamicVertices = nullptr,
                               uint32_t dynamicVertexCount = 3u,
                               const uint8_t *atlasRgba = nullptr,
                               uint32_t atlasWidth = 0,
                               uint32_t atlasHeight = 0,
                               uint64_t atlasRevision = 0,
                               bool useMinecraftAtlas = false,
                               uint32_t materialMode = rlmc::visual::kMaterialOpaque,
                               const std::string &atlasResourceId = std::string(),
                               bool initializeWorldSceneDepth = false,
                               bool writeTranslucentDepth = false) {
    using namespace reshade::api;
    if (cmdList == nullptr || targetView.handle == 0 || g_stage4_inside_injection) return false;
    device *graphicsDevice = cmdList->get_device();
    if (graphicsDevice == nullptr || graphicsDevice->get_api() != device_api::d3d11 ||
        !graphicsDevice->check_capability(device_caps::bind_render_targets_and_depth_stencil)) {
        Log("Stage4 cannot inject: current command list is not D3D11 or RTV binding is unsupported");
        return false;
    }
    auto *nativeContext = reinterpret_cast<ID3D11DeviceContext *>(static_cast<uintptr_t>(cmdList->get_native()));
    if (nativeContext == nullptr) {
        Log("Stage4 cannot inject: native D3D11 device context is null");
        return false;
    }
    if (nativeContext->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) {
        static std::atomic<bool> deferredContextWarningLogged{ false };
        if (!deferredContextWarningLogged.exchange(true, std::memory_order_acq_rel))
            Log("Stage4 skipped injection: render-target transition arrived on a deferred D3D11 context; state backup is restricted to immediate context");
        return false;
    }

    const resource colorResource = graphicsDevice->get_resource_from_view(targetView);
    if (colorResource.handle == 0) return false;
    const resource_desc colorDesc = graphicsDevice->get_resource_desc(colorResource);
    const format targetFormat = graphicsDevice->get_resource_view_desc(targetView).format;
    const uint32_t samples = colorDesc.texture.samples > 0 ? colorDesc.texture.samples : 1u;
    if (targetFormat != format::r16g16b16a16_float || colorDesc.texture.width != 1920 || colorDesc.texture.height != 1080) {
        Log("Stage4.3.1 skipped injection: selected target no longer matches expected 1920x1080 HDR resource");
        return false;
    }
    if (depthView.handle == 0) {
        static std::atomic<bool> noDepthLogged{ false };
        if (!noDepthLogged.exchange(true, std::memory_order_acq_rel))
            Log("Stage4.3.1 active-RT draw had no DSV; injection deferred until a matching depth view is active");
        return false;
    }
    const resource depthResource = graphicsDevice->get_resource_from_view(depthView);
    if (depthResource.handle == 0) return false;
    const resource_desc depthDesc = graphicsDevice->get_resource_desc(depthResource);
    const uint32_t depthSamples = depthDesc.texture.samples > 0 ? depthDesc.texture.samples : 1u;
    if (depthDesc.type == resource_type::buffer || depthDesc.texture.width != colorDesc.texture.width ||
        depthDesc.texture.height != colorDesc.texture.height || depthSamples != samples) {
        static std::atomic<bool> mismatchLogged{ false };
        if (!mismatchLogged.exchange(true, std::memory_order_acq_rel))
            Log("Stage4.3.1 skipped injection: active DSV size/sample count does not match Candidate01 HDR target");
        return false;
    }

    std::lock_guard<std::mutex> rendererLock(g_stage4_renderer_mutex);
    auto &rendererPtr = g_stage4_renderers[graphicsDevice];
    if (!rendererPtr) rendererPtr = std::make_unique<Stage4TriangleRenderer>();
    Stage4TriangleRenderer &renderer = *rendererPtr;
    if (useMinecraftAtlas && !EnsureMinecraftAtlas(nativeContext, renderer, atlasRgba, atlasWidth, atlasHeight, atlasRevision, atlasResourceId)) {
        Log("RLMC Visual: atlas upload failed; skipping this textured block draw without changing existing game state.");
        return false;
    }
    const uint32_t drawCount = (dynamicVertices != nullptr && dynamicVertexCount >= 3u &&
        dynamicVertexCount <= kMaxVisualFrameVertices) ? dynamicVertexCount : 3u;
    const bool isWorldGeometry = useMinecraftAtlas;
    const bool isDynamicWorldMesh = dynamicVertices != nullptr && dynamicVertexCount >= 3u;
    const bool usesStableSceneDepth = isWorldGeometry || isDynamicWorldMesh;
    const bool isTranslucentMaterial = useMinecraftAtlas &&
        (materialMode == rlmc::visual::kMaterialTranslucent || materialMode == rlmc::visual::kMaterialStainedGlass);
    bool hasUnsyncedCameraAperture = false;
    if (isWorldGeometry && dynamicVertices != nullptr && dynamicVertexCount >= 3u) {
        // The per-vertex marker is authored from the current RMG1 camera packet. When set, enable
        // alpha blending for opaque/cutout batches too so only the aperture's feather is translucent.
        hasUnsyncedCameraAperture = dynamicVertices[0].depthCorrectionEnabled > 1.5f;
    }
    const bool useAlphaBlendState = isTranslucentMaterial || hasUnsyncedCameraAperture;
    // Transparent materials normally test but do not write depth. Fluid boundary surfaces are
    // the exception: they blend colour while writing their nearest surface depth, so rear faces
    // and overlapping water quads cannot paint over foreground geometry. Back-to-front batch order
    // preserves the expected alpha composition for the visible liquid surface.
    const bool worldGeometryDepthWrites = usesStableSceneDepth && (!isTranslucentMaterial || writeTranslucentDepth);
    // The cube's manual projection depth is not calibrated to Rocket League's native DSV.
    // Use a private D32 surface cleared for this draw, with depth test + writes enabled, so
    // the cube self-occludes correctly without modifying the game's live Z-buffer.
    // The world cube's depth surface is initialized from the live Rocket League DSV
    // immediately before drawing, so nearer game geometry can occlude the cube.
    if (!EnsureStage4VertexBuffer(graphicsDevice, renderer, drawCount) ||
        !EnsureStage4Pipeline(graphicsDevice, renderer, targetFormat, samples,
            worldGeometryDepthWrites))
        return false;
    if (useAlphaBlendState && !EnsureMinecraftAlphaBlendState(nativeContext, renderer))
        return false;

    Stage4D3D11StateBackup backup{};
    backup.Capture(nativeContext, restoreRtvCount);
    // Keep the proven Stage4.3 timing and the active pass DSV. When a valid BakkesMod
    // packet is available, update the same native vertex buffer with CPU-projected world vertices.
    if (dynamicVertices != nullptr && dynamicVertexCount >= 3u &&
        dynamicVertexCount <= kMaxVisualFrameVertices) {
        auto *nativeVertexBuffer = reinterpret_cast<ID3D11Resource *>(static_cast<uintptr_t>(renderer.vertex_buffer.handle));
        if (nativeVertexBuffer == nullptr) return false;
        D3D11_BOX vertexRange{};
        vertexRange.left = 0;
        vertexRange.right = drawCount * static_cast<uint32_t>(sizeof(Stage4TriangleVertex));
        vertexRange.top = 0; vertexRange.bottom = 1;
        vertexRange.front = 0; vertexRange.back = 1;
        nativeContext->UpdateSubresource(nativeVertexBuffer, 0, &vertexRange, dynamicVertices, 0, 0);
        renderer.dynamic_geometry_uploaded = true;
        renderer.vertex_buffer_initialized = true;
    } else if (renderer.dynamic_geometry_uploaded || !renderer.vertex_buffer_initialized) {
        // Restore the known visible fallback when the Bakkes publisher stops or becomes unavailable,
        // and initialize newly grown buffers before their first draw.
        const Stage4TriangleVertex fallbackVertices[3] = {
            kStage4TriangleVertices[0], kStage4TriangleVertices[1], kStage4TriangleVertices[2]
        };
        auto *nativeVertexBuffer = reinterpret_cast<ID3D11Resource *>(static_cast<uintptr_t>(renderer.vertex_buffer.handle));
        if (nativeVertexBuffer == nullptr) return false;
        D3D11_BOX vertexRange{};
        vertexRange.left = 0; vertexRange.right = 3u * static_cast<uint32_t>(sizeof(Stage4TriangleVertex));
        vertexRange.top = 0; vertexRange.bottom = 1; vertexRange.front = 0; vertexRange.back = 1;
        nativeContext->UpdateSubresource(nativeVertexBuffer, 0, &vertexRange, fallbackVertices, 0, 0);
        renderer.dynamic_geometry_uploaded = false;
        renderer.vertex_buffer_initialized = true;
    }
    nativeContext->SetPredication(nullptr, FALSE);
    viewport vp{}; vp.x = 0.0f; vp.y = 0.0f; vp.width = 1920.0f; vp.height = 1080.0f; vp.min_depth = 0.0f; vp.max_depth = 1.0f;
    rect scissor{ 0, 0, 1920, 1080 };

    g_stage4_inside_injection = true;
    cmdList->bind_render_targets_and_depth_stencil(1, &targetView, depthView);
    if (usesStableSceneDepth) {
        // Every live custom mesh (test cube, terrain, particles, and entity layers) tests against
        // a private copy of Rocket League scene depth. Candidate01 is reused with multiple DSVs
        // within a single present; the first DSV of a frame may contain an early/empty depth pass.
        // Refresh the copy on each outgoing HDR+DSV pass (once before that pass's batch list), so
        // the test uses the exact scene depth for that pass. Opaque draws accumulate self-depth
        // within the batch list; translucent batches test against it but do not write depth.
        ID3D11RenderTargetView *rawActiveRtv = nullptr;
        ID3D11DepthStencilView *rawActiveDsv = nullptr;
        nativeContext->OMGetRenderTargets(1, &rawActiveRtv, &rawActiveDsv);
        Microsoft::WRL::ComPtr<ID3D11RenderTargetView> activeRtv;
        Microsoft::WRL::ComPtr<ID3D11DepthStencilView> activeDsv;
        activeRtv.Attach(rawActiveRtv);
        activeDsv.Attach(rawActiveDsv);
        if (!activeRtv || !activeDsv ||
            !EnsureStage5CubeDepthSurface(nativeContext, renderer, activeDsv.Get(),
                colorDesc.texture.width, colorDesc.texture.height, samples)) {
            backup.Restore(nativeContext, restoreRtvCount);
            g_stage4_inside_injection = false;
            return false;
        }
        if (initializeWorldSceneDepth) {
            Microsoft::WRL::ComPtr<ID3D11Resource> sourceDepthResource;
            activeDsv->GetResource(sourceDepthResource.GetAddressOf());
            if (!sourceDepthResource) {
                backup.Restore(nativeContext, restoreRtvCount);
                g_stage4_inside_injection = false;
                return false;
            }
            // Do not key this copy only by present serial. Rocket League can bind several depth
            // resources/views while reusing Candidate01; the first one is not guaranteed to hold
            // the final scene depth. Each outgoing pass seeds one consistent depth snapshot, then
            // all the Minecraft material batches for that pass share it.
            nativeContext->CopyResource(renderer.cube_depth_texture.Get(), sourceDepthResource.Get());
            static std::atomic<bool> firstSceneDepthSeedLogged{ false };
            if (!firstSceneDepthSeedLogged.exchange(true, std::memory_order_relaxed))
                Log("Stage5.10 scene-depth snapshot seeded from the active outgoing Rocket League DSV per HDR+DSV pass; geometry snapshot remains frame-locked.");
        }
        ID3D11RenderTargetView *rtvArray[1] = { activeRtv.Get() };
        nativeContext->OMSetRenderTargets(1, rtvArray, renderer.cube_depth_dsv.Get());
    }
    cmdList->bind_viewports(0, 1, &vp);
    cmdList->bind_scissor_rects(0, 1, &scissor);
    cmdList->bind_pipeline(pipeline_stage::all_graphics,
        worldGeometryDepthWrites ? renderer.depth_write_pipeline : renderer.pipeline);
    if (useMinecraftAtlas) {
        ID3D11ShaderResourceView *atlasSrv = renderer.minecraft_atlas_srv.Get();
        ID3D11SamplerState *atlasSampler = renderer.minecraft_atlas_sampler.Get();
        nativeContext->PSSetShaderResources(0, 1, &atlasSrv);
        nativeContext->PSSetSamplers(0, 1, &atlasSampler);
        if (useAlphaBlendState) {
            const float blendFactor[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
            nativeContext->OMSetBlendState(renderer.minecraft_alpha_blend_state.Get(), blendFactor, 0xFFFFFFFFu);
        }
    }
    cmdList->bind_vertex_buffer(0, renderer.vertex_buffer, 0, static_cast<uint32_t>(sizeof(Stage4TriangleVertex)));
    cmdList->draw(drawCount, 1, 0, 0);
    backup.Restore(nativeContext, restoreRtvCount);
    g_stage4_inside_injection = false;

    static std::atomic<bool> firstCubeDrawLogged{ false };
    static std::atomic<bool> firstFallbackDrawLogged{ false };
    if (isWorldGeometry) {
        if (!firstCubeDrawLogged.exchange(true, std::memory_order_acq_rel))
            Log(isTranslucentMaterial
                ? "Stage6.3.3 translucent section batch submitted; SRC_ALPHA blending enabled, LESS_EQUAL against shared Rocket League + opaque Minecraft depth, depth writes disabled; D3D11 state restored"
                : "Stage6.3.3 opaque/cutout section batches submitted; Rocket League scene depth copied once per pass; opaque Minecraft depth accumulated for later glass tests; original DSV preserved; D3D11 state restored");
    } else if (!firstFallbackDrawLogged.exchange(true, std::memory_order_acq_rel)) {
        Log("Stage5 diagnostic triangle submitted only in explicit fresh RMG1 packet-only mode; DSV + LESS_EQUAL depth test retained; D3D11 state restored");
    }
    return true;
}


// Stage4.2 SRV diagnostics are retained as a reference implementation, but Stage4.3 no longer
// relies on Candidate01 ever being bound as a pixel-shader SRV. The log showed >1.6M PS SRV
// updates and zero matches. Injection is instead attempted from draw/draw_indexed callbacks.
void OnStage4PushDescriptors(reshade::api::command_list *cmdList,
                             reshade::api::shader_stage stages,
                             reshade::api::pipeline_layout /*layout*/,
                             uint32_t /*layoutParam*/,
                             const reshade::api::descriptor_table_update &update) {
    using namespace reshade::api;
    if (cmdList == nullptr || g_stage4_inside_injection) return;
    if ((static_cast<uint32_t>(stages) & static_cast<uint32_t>(shader_stage::pixel)) == 0) return;
    if (update.type != descriptor_type::shader_resource_view || update.count == 0 || update.descriptors == nullptr) return;

    static std::atomic<uint64_t> pixelSrvUpdates{ 0 };
    static std::atomic<uint64_t> candidateSrvMatches{ 0 };
    static std::atomic<uint64_t> lastSummaryTick{ 0 };
    const uint64_t eventNo = pixelSrvUpdates.fetch_add(1, std::memory_order_relaxed) + 1;
    if (eventNo <= 3) {
        char message[192]{};
        sprintf_s(message, "Stage4.2 diagnostic: pixel-shader SRV bind observed (#%llu, count=%u).",
            static_cast<unsigned long long>(eventNo), update.count);
        Log(message);
    }

    device *graphicsDevice = cmdList->get_device();
    if (graphicsDevice == nullptr || graphicsDevice->get_api() != device_api::d3d11) return;

    resource_view selectedHdrView{};
    uint64_t selectedHdrResource = 0;
    {
        std::lock_guard<std::mutex> lock(g_stage4_target_mutex);
        selectedHdrView = g_stage4_selected_hdr_view;
        selectedHdrResource = g_stage4_selected_hdr_resource;
    }

    bool containsSelectedHdr = false;
    if (selectedHdrView.handle != 0 && selectedHdrResource != 0) {
        const auto *views = static_cast<const resource_view *>(update.descriptors);
        for (uint32_t i = 0; i < update.count; ++i) {
            if (views[i].handle == 0) continue;
            const resource viewResource = graphicsDevice->get_resource_from_view(views[i]);
            if (viewResource.handle != 0 && static_cast<uint64_t>(viewResource.handle) == selectedHdrResource) {
                containsSelectedHdr = true;
                break;
            }
        }
    }

    const uint64_t now = GetTickCount64();
    uint64_t previousSummary = lastSummaryTick.load(std::memory_order_relaxed);
    if (now - previousSummary >= 5000 &&
        lastSummaryTick.compare_exchange_strong(previousSummary, now, std::memory_order_relaxed)) {
        char message[224]{};
        sprintf_s(message, "Stage4.2 SRV diagnostic summary: pixelSRVUpdates=%llu Candidate01Matches=%llu pendingTriangle=%s.",
            static_cast<unsigned long long>(pixelSrvUpdates.load(std::memory_order_relaxed)),
            static_cast<unsigned long long>(candidateSrvMatches.load(std::memory_order_relaxed)),
            g_stage4_hdr_content_needs_triangle.load(std::memory_order_acquire) ? "yes" : "no");
        Log(message);
    }

    if (!containsSelectedHdr) return;
    const uint64_t matchNo = candidateSrvMatches.fetch_add(1, std::memory_order_relaxed) + 1;
    if (matchNo == 1) {
        char message[224]{};
        const bool pending = g_stage4_hdr_content_needs_triangle.load(std::memory_order_acquire);
        sprintf_s(message, "Stage4.2 Candidate01 pixel-SRV MATCH detected; pendingTriangle=%s; context=%s; resource=%p.",
            pending ? "yes" : "no",
            (cmdList->get_native() != 0 && reinterpret_cast<ID3D11DeviceContext *>(static_cast<uintptr_t>(cmdList->get_native()))->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE) ? "immediate" : "deferred/unknown",
            reinterpret_cast<void *>(static_cast<uintptr_t>(selectedHdrResource)));
        Log(message);
    }

    if (!g_stage4_hdr_content_needs_triangle.load(std::memory_order_acquire)) return;
    if (!g_stage4_hdr_content_needs_triangle.exchange(false, std::memory_order_acq_rel)) return;

    uint32_t restoreRtvCount = D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT;
    resource_view currentDepthView{};
    {
        std::lock_guard<std::mutex> lock(g_stage4_state_mutex);
        const auto it = g_stage4_current_outputs.find(cmdList);
        if (it != g_stage4_current_outputs.end() && it->second.valid) {
            restoreRtvCount = std::min<uint32_t>(it->second.count, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT);
            currentDepthView = it->second.dsv;
        }
    }
    if (!DrawStage4TriangleIntoHdr(cmdList, selectedHdrView, currentDepthView, restoreRtvCount)) {
        g_stage4_hdr_content_needs_triangle.store(true, std::memory_order_release);
        static std::atomic<bool> firstRetryLogged{ false };
        if (!firstRetryLogged.exchange(true, std::memory_order_acq_rel))
            Log("Stage4.2 Candidate01 SRV match occurred, but native triangle draw failed; injection remains pending for retry.");
    }
}


Stage1DepthResourceProbe *GetStage1CurrentDepthProbe(const reshade::api::command_list *cmdList) {
    if (cmdList == nullptr) return nullptr;
    if (g_stage1_tls_command_list == cmdList) return g_stage1_tls_depth_probe;
    std::lock_guard<std::mutex> lock(g_stage1_probe_mutex);
    const auto it = g_stage1_command_depth.find(cmdList);
    Stage1DepthResourceProbe *result = it == g_stage1_command_depth.end() ? nullptr : it->second;
    g_stage1_tls_command_list = cmdList;
    g_stage1_tls_depth_probe = result;
    return result;
}

void OnStage1BindRenderTargetsAndDepthStencil(reshade::api::command_list *cmdList,
                                               uint32_t count,
                                               const reshade::api::resource_view *rtvs,
                                               reshade::api::resource_view dsv) {
    using namespace reshade::api;
    if (cmdList == nullptr || g_stage4_inside_injection) return;
    device *device = cmdList->get_device();
    if (device == nullptr) return;

    // ReShade invokes this event before the native output bind. Snapshot the outgoing
    // HDR pass first, because it is the last opportunity to draw into that HDR target
    // after its existing scene draws (including screen-space ball-outline draws).
    resource_view previousSelectedHdrView{};
    {
        std::lock_guard<std::mutex> lock(g_stage4_target_mutex);
        previousSelectedHdrView = g_stage4_selected_hdr_view;
    }
    Stage4OutputBindingSnapshot previous{};
    bool havePrevious = false;
    {
        std::lock_guard<std::mutex> lock(g_stage4_state_mutex);
        const auto it = g_stage4_current_outputs.find(cmdList);
        if (it != g_stage4_current_outputs.end() && it->second.valid) {
            previous = it->second;
            havePrevious = true;
        }
    }

    TrySelectStage4HdrTarget(device, count, rtvs, dsv);
    resource_view selectedHdrView{};
    {
        std::lock_guard<std::mutex> lock(g_stage4_target_mutex);
        selectedHdrView = g_stage4_selected_hdr_view;
    }

    Stage4OutputBindingSnapshot current{};
    current.count = std::min<uint32_t>(count, kStage2MaxRtvSlots);
    current.dsv = dsv;
    current.valid = true;
    for (uint32_t i = 0; i < current.count; ++i)
        if (rtvs != nullptr) current.rtvs[i] = rtvs[i];

    const bool previousHadSelectedHdr = havePrevious && previousSelectedHdrView.handle != 0 &&
        OutputBindingsContain(previous, previousSelectedHdrView);
    const bool currentHasSelectedHdr = OutputBindingsContain(current, previousSelectedHdrView);
    const bool selectedHdrRtvUnbound = previousHadSelectedHdr && !currentHasSelectedHdr;
    // Rocket League reuses the same 1920x1080 HDR RTV with different DSV views. A pass can
    // end when the DSV changes even though the HDR RTV stays bound. The previous check only
    // watched RTV unbinds, so it missed these boundaries and allowed the next DSV pass to
    // draw arena/effects over our cube. Treat the outgoing RTV+DSV pair as the pass identity.
    const bool selectedHdrDsvChanged = previousHadSelectedHdr && currentHasSelectedHdr &&
        previous.dsv.handle != current.dsv.handle;
    const bool leavingSelectedHdrPass = selectedHdrRtvUnbound || selectedHdrDsvChanged;

    // Re-apply the exact same per-present geometry snapshot after each outgoing HDR+DSV pass.
    // Do not re-read the TCP camera at DSV transitions: this avoids shifted copies while still
    // restoring the mesh after later subpasses that reuse the same HDR color resource.
    if (leavingSelectedHdrPass &&
        g_stage4_hdr_content_needs_triangle.load(std::memory_order_acquire)) {
        const uint64_t presentSerial = g_stage5_present_serial.load(std::memory_order_acquire);
        std::lock_guard<std::mutex> frameDrawLock(g_stage5_cube_frame_draw_mutex);

        // Cache even an empty/disabled snapshot for the current presented frame. Without
        // this serial-only guard, a scene with no active mesh retries packet validation and
        // clears the frame batches at every HDR/DSV sub-pass boundary.
        if (g_stage5_frame_vertices_serial != presentSerial) {
            g_stage5_frame_vertices_serial = presentSerial;
            g_stage5_frame_vertices_valid = false;
            g_stage5_frame_visual_active = g_visual_stream_seen.load(std::memory_order_acquire);
            g_stage5_frame_packet_sequence = 0;
            g_stage5_frame_batches.clear();

            rlmc::geometry_test::Packet cameraPacket{};
            const bool hasCamera = ReadStage4GeometryPacket(cameraPacket);
            const bool forceTestMesh = hasCamera && cameraPacket.enabled == 3u;
            if (hasCamera && cameraPacket.enabled != 0u && g_stage5_frame_visual_active && !forceTestMesh) {
                std::vector<std::shared_ptr<const ReceivedVisualSection>> sections;
                const bool haveSections = GetCurrentVisualSections(sections);
                if (haveSections) {
                    BuildMinecraftSectionBatches(cameraPacket, sections);
                    for (const auto &section : sections)
                        if (section) g_stage5_frame_packet_sequence = (std::max)(g_stage5_frame_packet_sequence, section->header.sequence);
                    static std::atomic<bool> firstSectionFrameLogged{ false };
                    if (!firstSectionFrameLogged.exchange(true, std::memory_order_relaxed)) {
                        uint64_t vertices = 0;
                        for (const auto &batch : g_stage5_frame_batches) vertices += batch.vertices.size();
                        std::unordered_set<std::string> atlasIds;
                        for (const auto &batch : g_stage5_frame_batches)
                            if (batch.textured) atlasIds.insert(batch.atlasResourceId);
                        char message[256]{};
                        sprintf_s(message, "RLMC Visual section frame ready: sections=%zu batches=%zu projectedVertices=%llu atlasResources=%zu.",
                            sections.size(), g_stage5_frame_batches.size(), static_cast<unsigned long long>(vertices), atlasIds.size());
                        Log(message);
                    }
                }
                // An empty/temporarily stale visual set is intentional: do not fall back to the
                // mock RMG1 cube once the visual-only sender has taken ownership of world geometry.
                g_stage5_frame_vertices_valid = true;
            } else if (hasCamera && cameraPacket.enabled != 0u && (!g_stage5_frame_visual_active || forceTestMesh)) {
                uint32_t projectedCount = 0;
                if (BuildStage5ProjectedVertices(cameraPacket, g_stage5_projection_scratch, projectedCount)) {
                    if (forceTestMesh) {
                        static std::atomic<bool> forceTestMeshLogged{ false };
                        if (!forceTestMeshLogged.exchange(true, std::memory_order_relaxed))
                            Log("RLMC test geometry force override active: diagnostic shape is rendered ahead of live Minecraft section meshes.");
                    }
                    Stage4ProjectedBatch batch{};
                    batch.textured = false;
                    batch.materialMode = rlmc::visual::kMaterialOpaque;
                    batch.vertices.assign(g_stage5_projection_scratch.begin(), g_stage5_projection_scratch.begin() + projectedCount);
                    g_stage5_frame_batches.push_back(std::move(batch));
                    g_stage5_frame_packet_sequence = cameraPacket.sequence;
                    g_stage5_frame_vertices_valid = true;
                }
            }
        }

        if (g_stage4_hdr_content_needs_triangle.exchange(false, std::memory_order_acq_rel)) {
            bool drawn = g_stage5_frame_vertices_valid;
            bool worldSceneDepthInitialized = false;
            for (const auto &batch : g_stage5_frame_batches) {
                if (batch.vertices.empty()) continue;
                const bool atlasReady = !batch.textured || RefreshVisualAtlasSnapshot(batch.atlasResourceId);
                if (!atlasReady) {
                    char message[256]{};
                    sprintf_s(message, "RLMC Visual: section batch references unregistered atlas '%s'; batch skipped.", batch.atlasResourceId.c_str());
                    Log(message);
                    drawn = false;
                    break;
                }
                const bool textured = batch.textured && !g_stage5_frame_atlas_rgba.empty();
                const bool batchDrawn = DrawStage4TriangleIntoHdr(cmdList, previousSelectedHdrView, previous.dsv,
                    std::min<uint32_t>(previous.count, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT),
                    batch.vertices.data(), static_cast<uint32_t>(batch.vertices.size()),
                    textured ? g_stage5_frame_atlas_rgba.data() : nullptr,
                    textured ? g_stage5_frame_atlas_width : 0u,
                    textured ? g_stage5_frame_atlas_height : 0u,
                    textured ? g_stage5_frame_atlas_revision : 0u,
                    textured, batch.materialMode, batch.atlasResourceId, !worldSceneDepthInitialized, batch.fluidSurface);
                if (!batchDrawn) { drawn = false; break; }
                worldSceneDepthInitialized = true;
            }
            if (!drawn) {
                g_stage4_hdr_content_needs_triangle.store(true, std::memory_order_release);
                static std::atomic<bool> firstPassEndSectionFailureLogged{ false };
                if (!firstPassEndSectionFailureLogged.exchange(true, std::memory_order_relaxed))
                    Log("RLMC Visual section draw failed or camera snapshot is unavailable; injection remains pending for a later HDR pass.");
            }
        }
    }

    // Keep a pending injection marker while Candidate01 is bound. The draw hook consumes
    // it immediately only in diagnostic-triangle mode; a live world-cube packet is deferred
    // to the pass-end branch above.
    if (OutputBindingsContain(current, selectedHdrView))
        g_stage4_hdr_content_needs_triangle.store(true, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(g_stage4_state_mutex);
        g_stage4_current_outputs[cmdList] = current;
    }

    if (!kEnableLegacyPipelineDiagnostics) return;

    for (uint32_t i = 0; i < count; ++i)
        if (rtvs != nullptr) LogStage1ColorTargetOnce(device, rtvs[i]);

    Stage1DepthResourceProbe *depthProbe = nullptr;
    if (dsv.handle != 0) {
        const resource depthResource = device->get_resource_from_view(dsv);
        depthProbe = GetOrCreateStage1DepthProbe(device, depthResource, dsv);
        if (depthProbe != nullptr && depthProbe->alive.load(std::memory_order_relaxed))
            depthProbe->bind_count.fetch_add(1, std::memory_order_relaxed);
    }
    {
        std::lock_guard<std::mutex> lock(g_stage1_probe_mutex);
        g_stage1_command_depth[cmdList] = depthProbe;
    }
    g_stage1_tls_command_list = cmdList;
    g_stage1_tls_depth_probe = depthProbe;

    Stage2PassProbe *passProbe = GetOrCreateStage2PassProbe(device, count, rtvs, dsv);
    {
        std::lock_guard<std::mutex> lock(g_stage2_probe_mutex);
        g_stage2_command_pass[cmdList] = passProbe;
    }
    g_stage2_tls_command_list = cmdList;
    g_stage2_tls_pass_probe = passProbe;
}

void TryStage4InjectOnActiveHdrDraw(reshade::api::command_list *cmdList) {
    using namespace reshade::api;
    if (cmdList == nullptr || g_stage4_inside_injection ||
        !g_stage4_hdr_content_needs_triangle.load(std::memory_order_acquire)) return;

    resource_view selectedHdrView{};
    {
        std::lock_guard<std::mutex> lock(g_stage4_target_mutex);
        selectedHdrView = g_stage4_selected_hdr_view;
    }
    if (selectedHdrView.handle == 0) return;

    Stage4OutputBindingSnapshot current{};
    {
        std::lock_guard<std::mutex> lock(g_stage4_state_mutex);
        const auto it = g_stage4_current_outputs.find(cmdList);
        if (it == g_stage4_current_outputs.end() || !it->second.valid) return;
        current = it->second;
    }
    if (!OutputBindingsContain(current, selectedHdrView)) return;

    // A live enabled=2 packet is a world cube, not the static diagnostic triangle.
    // Leave the pending flag set; OnStage1BindRenderTargetsAndDepthStencil will draw it
    // once the game leaves Candidate01, after the current pass's scene/outline draws.
    rlmc::geometry_test::Packet deferredPacket{};
    const bool hasGeometryPacket = ReadStage4GeometryPacket(deferredPacket);
    if (hasGeometryPacket && deferredPacket.enabled == 0u)
        return; // explicitly disabled by the sender: no Minecraft meshes and no diagnostic triangle
    if ((hasGeometryPacket && (deferredPacket.enabled == 2u || deferredPacket.enabled == 3u)) ||
        g_visual_stream_seen.load(std::memory_order_acquire)) {
        static std::atomic<bool> firstPassEndDeferralLogged{ false };
        if (!firstPassEndDeferralLogged.exchange(true, std::memory_order_acq_rel))
            Log("RLMC world geometry injection deferred until Candidate01 HDR+DSV pass exit; the same per-present snapshot (test mesh or section batches) is reused at each exit.");
        return;
    }
    if (!IsStage4PacketOnlyModeActive())
        return; // No fresh explicit packet-only signal: do not draw a diagnostic shape in menus.
    if (!g_stage4_hdr_content_needs_triangle.exchange(false, std::memory_order_acq_rel)) return;

    static std::atomic<bool> firstActiveDrawLogged{ false };
    if (!firstActiveDrawLogged.exchange(true, std::memory_order_relaxed))
        Log("Stage5 active-RT draw hook reached Candidate01 once; native injection is armed for the outgoing HDR+DSV boundary.");
    const uint32_t restoreRtvCount = std::min<uint32_t>(current.count, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT);
    // The valid mesh/visual-stream case returned above. This branch is only the tiny static
    // fallback triangle, so avoid allocating and zeroing a 524,288-vertex vector per draw.
    if (!DrawStage4TriangleIntoHdr(cmdList, selectedHdrView, current.dsv, restoreRtvCount)) {
        g_stage4_hdr_content_needs_triangle.store(true, std::memory_order_release);
        static std::atomic<bool> firstFailureLogged{ false };
        if (!firstFailureLogged.exchange(true, std::memory_order_acq_rel))
            Log("Stage5 depth-tested geometry draw attempt failed; injection remains pending for the next game draw while Candidate01 is bound.");
    }
}

bool OnStage1Draw(reshade::api::command_list *cmdList, uint32_t vertices, uint32_t instances,
                  uint32_t, uint32_t) {
    if (g_stage4_inside_injection) return false;
    TryStage4InjectOnActiveHdrDraw(cmdList);
    if (!kEnableLegacyPipelineDiagnostics) return false;
    Stage1DepthResourceProbe *probe = GetStage1CurrentDepthProbe(cmdList);
    if (probe != nullptr && probe->alive.load(std::memory_order_relaxed)) {
        probe->draw_count.fetch_add(1, std::memory_order_relaxed);
        probe->submitted_vertices_or_indices.fetch_add(static_cast<uint64_t>(vertices) * instances, std::memory_order_relaxed);
    }
    Stage2PassProbe *pass = GetStage2CurrentPassProbe(cmdList);
    if (pass != nullptr && pass->alive.load(std::memory_order_relaxed)) {
        pass->draw_count.fetch_add(1, std::memory_order_relaxed);
        pass->submitted_vertices_or_indices.fetch_add(static_cast<uint64_t>(vertices) * instances, std::memory_order_relaxed);
    }
    return false;
}

bool OnStage1DrawIndexed(reshade::api::command_list *cmdList, uint32_t indices, uint32_t instances,
                         uint32_t, int32_t, uint32_t) {
    if (g_stage4_inside_injection) return false;
    TryStage4InjectOnActiveHdrDraw(cmdList);
    if (!kEnableLegacyPipelineDiagnostics) return false;
    Stage1DepthResourceProbe *probe = GetStage1CurrentDepthProbe(cmdList);
    if (probe != nullptr && probe->alive.load(std::memory_order_relaxed)) {
        probe->indexed_draw_count.fetch_add(1, std::memory_order_relaxed);
        probe->submitted_vertices_or_indices.fetch_add(static_cast<uint64_t>(indices) * instances, std::memory_order_relaxed);
    }
    Stage2PassProbe *pass = GetStage2CurrentPassProbe(cmdList);
    if (pass != nullptr && pass->alive.load(std::memory_order_relaxed)) {
        pass->indexed_draw_count.fetch_add(1, std::memory_order_relaxed);
        pass->submitted_vertices_or_indices.fetch_add(static_cast<uint64_t>(indices) * instances, std::memory_order_relaxed);
    }
    return false;
}

bool OnStage1ClearDepthStencilView(reshade::api::command_list *cmdList, reshade::api::resource_view dsv,
                                   const float *depth, const uint8_t *, uint32_t, const reshade::api::rect *) {
    using namespace reshade::api;
    if (g_stage4_inside_injection || !kEnableLegacyPipelineDiagnostics) return false;
    if (cmdList == nullptr || dsv.handle == 0 || depth == nullptr) return false;
    device *device = cmdList->get_device();
    if (device == nullptr) return false;
    const resource resource = device->get_resource_from_view(dsv);
    Stage1DepthResourceProbe *probe = GetOrCreateStage1DepthProbe(device, resource, dsv);
    if (probe != nullptr && probe->alive.load(std::memory_order_relaxed)) {
        uint32_t bits = 0;
        std::memcpy(&bits, depth, sizeof(bits));
        probe->last_clear_depth_bits.store(bits, std::memory_order_relaxed);
        probe->clear_count.fetch_add(1, std::memory_order_relaxed);
        if (*depth <= 0.001f) probe->clear_to_zero_count.fetch_add(1, std::memory_order_relaxed);
        else if (*depth >= 0.999f) probe->clear_to_one_count.fetch_add(1, std::memory_order_relaxed);
        else probe->clear_other_count.fetch_add(1, std::memory_order_relaxed);
    }
    Stage2PassProbe *pass = GetStage2CurrentPassProbe(cmdList);
    if (pass != nullptr && pass->alive.load(std::memory_order_relaxed) &&
        pass->key.dsv_resource_handle == static_cast<uint64_t>(resource.handle)) {
        uint32_t bits = 0;
        std::memcpy(&bits, depth, sizeof(bits));
        pass->last_clear_depth_bits.store(bits, std::memory_order_relaxed);
        pass->clear_count.fetch_add(1, std::memory_order_relaxed);
        if (*depth <= 0.001f) pass->clear_to_zero_count.fetch_add(1, std::memory_order_relaxed);
        else if (*depth >= 0.999f) pass->clear_to_one_count.fetch_add(1, std::memory_order_relaxed);
        else pass->clear_other_count.fetch_add(1, std::memory_order_relaxed);
    }
    return false;
}

void OnStage1DestroyCommandList(reshade::api::command_list *cmdList) {
    if (cmdList == nullptr) return;
    {
        std::lock_guard<std::mutex> lock(g_stage4_state_mutex);
        g_stage4_current_outputs.erase(cmdList);
    }
    {
        std::lock_guard<std::mutex> lock(g_stage1_probe_mutex);
        g_stage1_command_depth.erase(cmdList);
    }
    {
        std::lock_guard<std::mutex> lock(g_stage2_probe_mutex);
        g_stage2_command_pass.erase(cmdList);
    }
    if (g_stage1_tls_command_list == cmdList) {
        g_stage1_tls_command_list = nullptr;
        g_stage1_tls_depth_probe = nullptr;
    }
    if (g_stage2_tls_command_list == cmdList) {
        g_stage2_tls_command_list = nullptr;
        g_stage2_tls_pass_probe = nullptr;
    }
}

void OnStage1DestroyResource(reshade::api::device *, reshade::api::resource resource) {
    if (resource.handle == 0) return;
    const uint64_t key = static_cast<uint64_t>(resource.handle);
    {
        std::lock_guard<std::mutex> lock(g_stage1_probe_mutex);
        const auto it = g_stage1_depth_resources.find(key);
        if (it != g_stage1_depth_resources.end()) {
            Stage1DepthResourceProbe *probe = it->second.get();
            probe->alive.store(false, std::memory_order_relaxed);
            for (auto &entry : g_stage1_command_depth)
                if (entry.second == probe) entry.second = nullptr;
            if (g_stage1_tls_depth_probe == probe) g_stage1_tls_depth_probe = nullptr;
        }
        g_stage1_ignored_small_depth_resources.erase(key);
        g_stage1_seen_color_resources.erase(key);
    }
    {
        std::lock_guard<std::mutex> lock(g_stage2_probe_mutex);
        for (auto &entry : g_stage2_passes) {
            Stage2PassProbe *pass = entry.second.get();
            bool referencesResource = pass->key.dsv_resource_handle == key;
            for (uint32_t i = 0; i < pass->key.rtv_slots && !referencesResource; ++i)
                referencesResource = pass->key.rtv_resource_handles[i] == key;
            if (referencesResource) {
                pass->alive.store(false, std::memory_order_relaxed);
                for (auto &commandEntry : g_stage2_command_pass)
                    if (commandEntry.second == pass) commandEntry.second = nullptr;
                if (g_stage2_tls_pass_probe == pass) g_stage2_tls_pass_probe = nullptr;
            }
        }
    }
}

struct Stage1DepthSnapshot {
    Stage1DepthResourceProbe *probe = nullptr;
    uint64_t binds = 0, draws = 0, indexedDraws = 0, submitted = 0, clears = 0;
    uint64_t clearZero = 0, clearOne = 0, clearOther = 0;
    float lastClear = 1.0f;
};

void ReportStage1RenderPipeline(reshade::api::effect_runtime *runtime) {
    const uint64_t now = GetTickCount64();
    if (!g_stage1_probe_header_logged.exchange(true, std::memory_order_acq_rel)) {
        uint32_t width = 0, height = 0;
        const auto device = runtime != nullptr ? runtime->get_device() : nullptr;
        if (runtime != nullptr) runtime->get_screenshot_width_and_height(&width, &height);
        char header[256]{};
        sprintf_s(header,
            "Stage1 render-pipeline probe active: API=%s (%u), screenshot=%ux%u; observing RT/DS binds, draw workload and depth clears only.",
            device != nullptr ? Stage1ApiName(device->get_api()) : "unknown",
            device != nullptr ? static_cast<unsigned>(device->get_api()) : 0u, width, height);
        Log(header);
        g_stage1_last_report_tick.store(now, std::memory_order_release);
        return;
    }
    uint64_t last = g_stage1_last_report_tick.load(std::memory_order_acquire);
    if (now < last || now - last < 5000) return;
    if (!g_stage1_last_report_tick.compare_exchange_strong(last, now, std::memory_order_acq_rel)) return;

    std::vector<Stage1DepthResourceProbe *> resources;
    {
        std::lock_guard<std::mutex> lock(g_stage1_probe_mutex);
        resources.reserve(g_stage1_depth_resources.size());
        for (auto &entry : g_stage1_depth_resources)
            if (entry.second->alive.load(std::memory_order_relaxed)) resources.push_back(entry.second.get());
    }

    std::vector<Stage1DepthSnapshot> snapshots;
    snapshots.reserve(resources.size());
    for (Stage1DepthResourceProbe *probe : resources) {
        Stage1DepthSnapshot snap{};
        snap.probe = probe;
        snap.binds = probe->bind_count.exchange(0, std::memory_order_acq_rel);
        snap.draws = probe->draw_count.exchange(0, std::memory_order_acq_rel);
        snap.indexedDraws = probe->indexed_draw_count.exchange(0, std::memory_order_acq_rel);
        snap.submitted = probe->submitted_vertices_or_indices.exchange(0, std::memory_order_acq_rel);
        snap.clears = probe->clear_count.exchange(0, std::memory_order_acq_rel);
        snap.clearZero = probe->clear_to_zero_count.exchange(0, std::memory_order_acq_rel);
        snap.clearOne = probe->clear_to_one_count.exchange(0, std::memory_order_acq_rel);
        snap.clearOther = probe->clear_other_count.exchange(0, std::memory_order_acq_rel);
        uint32_t bits = probe->last_clear_depth_bits.load(std::memory_order_relaxed);
        std::memcpy(&snap.lastClear, &bits, sizeof(bits));
        if (snap.binds || snap.draws || snap.indexedDraws || snap.clears) snapshots.push_back(snap);
    }
    std::sort(snapshots.begin(), snapshots.end(), [](const Stage1DepthSnapshot &a, const Stage1DepthSnapshot &b) {
        const uint64_t scoreA = a.draws + a.indexedDraws + a.clears * 8 + a.binds / 8;
        const uint64_t scoreB = b.draws + b.indexedDraws + b.clears * 8 + b.binds / 8;
        return scoreA > scoreB;
    });

    char header[192]{};
    sprintf_s(header, "Stage1 depth interval report: %zu live DSV candidates, showing %zu highest-activity resources (interval=~5s).",
              resources.size(), std::min<size_t>(snapshots.size(), 12));
    Log(header);
    if (snapshots.empty()) {
        Log("Stage1 depth interval report: no qualifying DSV activity seen. If this repeats in Freeplay, inspect RT/DS binding event availability and loaded ReShade add-ons.");
    }
    const size_t shown = std::min<size_t>(snapshots.size(), 12);
    for (size_t i = 0; i < shown; ++i) {
        const auto &s = snapshots[i];
        char message[360]{};
        sprintf_s(message,
            "Stage1 DSV activity[%zu]: resource=%p size=%ux%u samples=%u resourceFormat=%u viewFormat=%u usage=0x%X binds=%llu draws=%llu indexedDraws=%llu submittedVerticesOrIndices=%llu depthClears=%llu clear0=%llu clear1=%llu clearOther=%llu lastClear=%.6f",
            i, reinterpret_cast<void *>(static_cast<uintptr_t>(s.probe->resource_handle)),
            s.probe->width, s.probe->height, s.probe->samples, s.probe->resource_format,
            s.probe->view_format, s.probe->usage,
            static_cast<unsigned long long>(s.binds), static_cast<unsigned long long>(s.draws),
            static_cast<unsigned long long>(s.indexedDraws), static_cast<unsigned long long>(s.submitted),
            static_cast<unsigned long long>(s.clears), static_cast<unsigned long long>(s.clearZero),
            static_cast<unsigned long long>(s.clearOne), static_cast<unsigned long long>(s.clearOther), s.lastClear);
        Log(message);
    }
}

struct Stage2PassSnapshot {
    Stage2PassProbe *identity = nullptr;
    Stage2PassKey key{};
    Stage2ResourceMetadata depth{};
    std::array<Stage2ResourceMetadata, kStage2MaxRtvSlots> render_targets{};
    uint64_t binds = 0, draws = 0, indexedDraws = 0, submitted = 0, clears = 0;
    uint64_t clearZero = 0, clearOne = 0, clearOther = 0;
    float lastClear = 1.0f;
};

void ReportStage2ColorDepthPairs() {
    const uint64_t now = GetTickCount64();
    if (!g_stage2_probe_header_logged.exchange(true, std::memory_order_acq_rel)) {
        Log("Stage2 RT+DSV correlation active: reporting color render-target views bound at the same time as a qualifying depth-stencil view; no resources or draw calls are modified.");
        g_stage2_last_report_tick.store(now, std::memory_order_release);
        return;
    }
    uint64_t last = g_stage2_last_report_tick.load(std::memory_order_acquire);
    if (now < last || now - last < 5000) return;
    if (!g_stage2_last_report_tick.compare_exchange_strong(last, now, std::memory_order_acq_rel)) return;

    std::vector<Stage2PassSnapshot> snapshots;
    size_t liveCount = 0;
    {
        std::lock_guard<std::mutex> lock(g_stage2_probe_mutex);
        snapshots.reserve(g_stage2_passes.size());
        for (auto &entry : g_stage2_passes) {
            Stage2PassProbe *pass = entry.second.get();
            if (!pass->alive.load(std::memory_order_relaxed)) continue;
            ++liveCount;
            Stage2PassSnapshot snap{};
            snap.identity = pass;
            snap.key = pass->key;
            snap.depth = pass->depth;
            snap.render_targets = pass->render_targets;
            snap.binds = pass->bind_count.exchange(0, std::memory_order_acq_rel);
            snap.draws = pass->draw_count.exchange(0, std::memory_order_acq_rel);
            snap.indexedDraws = pass->indexed_draw_count.exchange(0, std::memory_order_acq_rel);
            snap.submitted = pass->submitted_vertices_or_indices.exchange(0, std::memory_order_acq_rel);
            snap.clears = pass->clear_count.exchange(0, std::memory_order_acq_rel);
            snap.clearZero = pass->clear_to_zero_count.exchange(0, std::memory_order_acq_rel);
            snap.clearOne = pass->clear_to_one_count.exchange(0, std::memory_order_acq_rel);
            snap.clearOther = pass->clear_other_count.exchange(0, std::memory_order_acq_rel);
            uint32_t bits = pass->last_clear_depth_bits.load(std::memory_order_relaxed);
            std::memcpy(&snap.lastClear, &bits, sizeof(bits));
            if (snap.binds || snap.draws || snap.indexedDraws || snap.clears)
                snapshots.push_back(snap);
        }
    }

    std::sort(snapshots.begin(), snapshots.end(), [](const Stage2PassSnapshot &a, const Stage2PassSnapshot &b) {
        const uint64_t scoreA = a.draws + a.indexedDraws + a.clears * 8 + a.binds / 8;
        const uint64_t scoreB = b.draws + b.indexedDraws + b.clears * 8 + b.binds / 8;
        return scoreA > scoreB;
    });

    char header[256]{};
    sprintf_s(header,
        "Stage2 RT+DSV pair report: %zu live qualifying combinations, reporting %zu highest-activity combinations (interval=~5s).",
        liveCount, std::min<size_t>(snapshots.size(), kStage2MaxReportedPasses));
    Log(header);
    if (snapshots.empty()) {
        Log("Stage2 RT+DSV pair report: no qualifying simultaneous color/depth combinations recorded in this interval.");
        return;
    }

    const size_t shown = std::min<size_t>(snapshots.size(), kStage2MaxReportedPasses);
    for (size_t i = 0; i < shown; ++i) {
        const Stage2PassSnapshot &snap = snapshots[i];
        char message[640]{};
        sprintf_s(message,
            "Stage2 PASS activity[%zu]: pair=%p dsvResource=%p dsvView=%p dsvSize=%ux%u dsvSamples=%u dsvFormat=%u/%u rtvSlots=%u binds=%llu draws=%llu indexedDraws=%llu submittedVerticesOrIndices=%llu depthClears=%llu clear0=%llu clear1=%llu clearOther=%llu lastClear=%.6f",
            i, static_cast<void *>(snap.identity),
            reinterpret_cast<void *>(static_cast<uintptr_t>(snap.depth.resource_handle)),
            reinterpret_cast<void *>(static_cast<uintptr_t>(snap.depth.view_handle)),
            snap.depth.width, snap.depth.height, snap.depth.samples,
            snap.depth.resource_format, snap.depth.view_format, snap.key.rtv_slots,
            static_cast<unsigned long long>(snap.binds), static_cast<unsigned long long>(snap.draws),
            static_cast<unsigned long long>(snap.indexedDraws), static_cast<unsigned long long>(snap.submitted),
            static_cast<unsigned long long>(snap.clears), static_cast<unsigned long long>(snap.clearZero),
            static_cast<unsigned long long>(snap.clearOne), static_cast<unsigned long long>(snap.clearOther), snap.lastClear);
        Log(message);
        for (uint32_t slot = 0; slot < snap.key.rtv_slots; ++slot) {
            const Stage2ResourceMetadata &rt = snap.render_targets[slot];
            if (!rt.valid) continue;
            char attachment[384]{};
            sprintf_s(attachment,
                "Stage2 PASS RT: pair=%p slot=%u resource=%p view=%p size=%ux%u layers=%u levels=%u samples=%u format=%u/%u usage=0x%X type=%u",
                static_cast<void *>(snap.identity), slot,
                reinterpret_cast<void *>(static_cast<uintptr_t>(rt.resource_handle)),
                reinterpret_cast<void *>(static_cast<uintptr_t>(rt.view_handle)),
                rt.width, rt.height, rt.depth_or_layers, rt.levels, rt.samples,
                rt.resource_format, rt.view_format, rt.usage, rt.type);
            Log(attachment);
        }
    }
}

uint32_t ReadU32(const uint8_t *ptr) {
    uint32_t value = 0;
    std::memcpy(&value, ptr, sizeof(value));
    return value;
}

float ReadF32(const uint8_t *ptr) {
    float value = 0.0f;
    std::memcpy(&value, ptr, sizeof(value));
    return value;
}

uint64_t ReadAtomicU64(const uint8_t *ptr) {
    // Every 64-bit stamp/header field is naturally aligned. InterlockedCompareExchange64
    // supplies an atomic read and a full memory barrier on Windows x64.
    auto *value = reinterpret_cast<volatile LONG64 *>(const_cast<uint8_t *>(ptr));
    return static_cast<uint64_t>(InterlockedCompareExchange64(value, 0, 0));
}

uint64_t UnixTimeMillis() {
    FILETIME fileTime{};
    GetSystemTimeAsFileTime(&fileTime);
    ULARGE_INTEGER ticks{};
    ticks.LowPart = fileTime.dwLowDateTime;
    ticks.HighPart = fileTime.dwHighDateTime;
    constexpr uint64_t kWindowsToUnixEpoch100ns = 116444736000000000ULL;
    if (ticks.QuadPart < kWindowsToUnixEpoch100ns) return 0;
    return (ticks.QuadPart - kWindowsToUnixEpoch100ns) / 10000ULL;
}

void CloseMappedRegion(MappedFrameRegion &region) {
    if (region.view != nullptr) { UnmapViewOfFile(region.view); region.view = nullptr; }
    if (region.readyEvent != nullptr) { CloseHandle(region.readyEvent); region.readyEvent = nullptr; }
    if (region.mapping != nullptr) { CloseHandle(region.mapping); region.mapping = nullptr; }
}

void WaitForFrameOrTimeout(const MappedFrameRegion &region, DWORD timeoutMs) {
    if (region.readyEvent != nullptr) WaitForSingleObject(region.readyEvent, timeoutMs);
    else Sleep(timeoutMs < 1 ? 1 : timeoutMs);
}

std::shared_ptr<Frame> AcquireFreeFrameBuffer() {
    // Only SharedMemoryWorker uses this pool. A use_count of 1 means the pool is the sole owner;
    // the retained history and current ReShade-present frame are therefore not being read by the GPU upload path.
    for (const auto &candidate : g_frame_pool) {
        if (candidate && candidate.use_count() == 1) return candidate;
    }
    return {};
}

bool TryOpenNamedMapping(MappedFrameRegion &out) {
    // The producer creates a pagefile-backed named mapping. The image stream never touches disk.
    HANDLE mapping = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, kMappingName);
    if (mapping == nullptr) return false;
    auto *view = static_cast<uint8_t *>(MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, kMappingBytes));
    if (view == nullptr) { CloseHandle(mapping); return false; }

    HANDLE readyEvent = OpenEventW(SYNCHRONIZE, FALSE, kReadyEventName);
    out.mapping = mapping;
    out.readyEvent = readyEvent; // optional wake event; polling remains the fallback
    out.view = view;
    return true;
}

bool HeaderIsValid(const uint8_t *view) {
    if (view == nullptr || ReadAtomicU64(view) != kMagicVersion) return false;
    return ReadU32(view + 8) == kWidth
        && ReadU32(view + 12) == kHeight
        && ReadU32(view + 16) == kLayerCount
        && ReadU32(view + 20) == kLayerBytes
        && ReadU32(view + 24) == kPayloadBytes
        && ReadU32(view + 28) == 3;
}

void SharedMemoryWorker() {
    try {
        for (auto &frame : g_frame_pool) {
            frame = std::make_shared<Frame>();
            for (auto &layer : frame->layers) layer.resize(kLayerBytes);
        }
        Log("RLMC reusable ReShade HUD+HAND frame pool initialized (3 buffers; one latest-frame image)");
    } catch (...) {
        Log("ERROR: cannot allocate reusable RLMC ReShade frame pool");
        return;
    }

    MappedFrameRegion mapped{};
    uint64_t currentEpoch = 0;
    uint64_t lastSeenSequence = 0;
    uint64_t rateStart = GetTickCount64();
    uint32_t publishedFrames = 0;
    uint64_t lastWaitingLog = 0;
    uint64_t lastHeartbeatTick = 0;
    uint64_t lastEventRetryTick = 0;

    while (!g_stop.load(std::memory_order_acquire)) {
        if (mapped.view == nullptr) {
            if (!TryOpenNamedMapping(mapped)) {
                const uint64_t now = GetTickCount64();
                if (now - lastWaitingLog >= 10000) {
                    Log("Waiting for Minecraft pagefile-backed mapping: Local\\RLMC_FrameBuffer_RLM7_v1");
                    lastWaitingLog = now;
                }
                Sleep(100);
                continue;
            }
            currentEpoch = 0;
            lastSeenSequence = 0;
            lastEventRetryTick = 0;
        }

        if (!HeaderIsValid(mapped.view)) {
            // The Minecraft producer invalidates the header while it resets its ring after restart.
            CloseMappedRegion(mapped);
            Sleep(50);
            continue;
        }

        const uint64_t epochBefore = ReadAtomicU64(mapped.view + 32);
        if (epochBefore == 0) { WaitForFrameOrTimeout(mapped, 8); continue; }
        const uint64_t heartbeatTick = GetTickCount64();
        if (mapped.readyEvent == nullptr && heartbeatTick - lastEventRetryTick >= 500) {
            mapped.readyEvent = OpenEventW(SYNCHRONIZE, FALSE, kReadyEventName);
            lastEventRetryTick = heartbeatTick;
        }
        if (heartbeatTick - lastHeartbeatTick >= 250) {
            // Keep the mapped-view null check adjacent to InterlockedExchange64 so both
            // static analysis and the API contract see a guaranteed non-null destination.
            if (mapped.view != nullptr) {
                auto *heartbeatPtr = reinterpret_cast<volatile LONG64 *>(mapped.view + 40);
                InterlockedExchange64(heartbeatPtr, static_cast<LONG64>(UnixTimeMillis()));
                lastHeartbeatTick = heartbeatTick;
            }
        }
        if (epochBefore != currentEpoch) {
            currentEpoch = epochBefore;
            lastSeenSequence = 0;
            {
                std::lock_guard<std::mutex> lock(g_frame_mutex);
                g_frame_history.clear();
            }
            Log("Attached to RLMC shared-frame ring; RLM7 header validated (1920x1080 single HUD+HAND image)");
        }

        uint64_t bestSequence = 0;
        uint64_t bestStamp = 0;
        uint32_t bestSlot = 0;
        for (uint32_t slot = 0; slot < 3; ++slot) {
            const size_t slotOffset = size_t(kHeaderBytes) + size_t(slot) * kSlotBytes;
            const uint64_t stamp = ReadAtomicU64(mapped.view + slotOffset);
            if (stamp == 0 || (stamp & 1u) != 0) continue; // empty or currently being written
            const uint64_t sequence = stamp / 2u - 1u;
            if (sequence > bestSequence) {
                bestSequence = sequence;
                bestStamp = stamp;
                bestSlot = slot;
            }
        }

        if (bestSequence == 0 || bestSequence <= lastSeenSequence) {
            WaitForFrameOrTimeout(mapped, 8);
            continue;
        }

        auto frame = AcquireFreeFrameBuffer();
        if (!frame) {
            // Do not queue stale frames. Wake again as soon as a pooled buffer is released or 8 ms elapse.
            WaitForFrameOrTimeout(mapped, 8);
            continue;
        }

        const size_t slotOffset = size_t(kHeaderBytes) + size_t(bestSlot) * kSlotBytes;
        const size_t payloadOffset = slotOffset + kSlotHeaderBytes;
        frame->epoch = epochBefore;
        frame->sequence = bestSequence;
        frame->captureUnixMillis = ReadAtomicU64(mapped.view + slotOffset + 8);
        for (uint32_t layer = 0; layer < kLayerCount; ++layer) {
            auto &destination = frame->layers[layer];
            std::memcpy(destination.data(), mapped.view + payloadOffset + size_t(layer) * kLayerBytes, kLayerBytes);
        }

        // Seqlock validation: discard the snapshot if the producer reused this slot while copied.
        const uint64_t stampAfter = ReadAtomicU64(mapped.view + slotOffset);
        const uint64_t epochAfter = ReadAtomicU64(mapped.view + 32);
        if (stampAfter != bestStamp || (stampAfter & 1u) != 0 || epochAfter != epochBefore || !HeaderIsValid(mapped.view)) {
            Sleep(1);
            continue;
        }

        {
            std::lock_guard<std::mutex> lock(g_frame_mutex);
            g_frame_history.push_back(frame);
            while (g_frame_history.size() > kFrameHistoryCount)
                g_frame_history.pop_front();
        }
        lastSeenSequence = bestSequence;
        ++publishedFrames;
        const uint64_t now = GetTickCount64();
        if (now - rateStart >= 5000) {
            char message[192]{};
            const uint64_t ageMs = frame->captureUnixMillis > 0 && UnixTimeMillis() >= frame->captureUnixMillis
                ? UnixTimeMillis() - frame->captureUnixMillis : 0;
            sprintf_s(message, "RLMC shared-memory reader: %.1f frames/s; latest captured-frame age=%llu ms; event-driven wake when available; reusable buffers active.",
                publishedFrames * 1000.0 / static_cast<double>(now - rateStart), static_cast<unsigned long long>(ageMs));
            Log(message);
            publishedFrames = 0;
            rateStart = now;
        }
    }

    CloseMappedRegion(mapped);
}

void StartReceiver() {
    bool expected = false;
    if (!g_started.compare_exchange_strong(expected, true)) return;
    g_stop.store(false, std::memory_order_release);
    Log("Stage C0.7.4 collision bridge active: RLMV v7 terrain/fluid mesh mailbox via shared memory; RLME v1 kind-3 LivingEntity AABBs feed car-vs-mob contact detection only (no Rocket League physics mutation). RLME and RLMV generations are tracked independently.");
    Log("Stage C0.8.1.12 RLCX living-proxy fix active: dirty RLME AABB proxies are flushed on every valid non-heartbeat RLMV packet once generations are synchronized, with a throttled relayed-proxy count diagnostic.");
    Log("Stage 6.3.21 add-on loaded; RLM7 reads one HUD+HAND image at 1920x1080/60 FPS, RLMV v7 reads section meshes, per-triangle collision metadata and dynamic particles from shared memory, RLME v1 reads dynamic entity/block-entity model layers from separate shared memory, and raw Minecraft camera pose is received only by the plugin on TCP 31416. RMG1 TCP 38761 is the separate Rocket League-to-ReShade projection-geometry feed.");
    std::thread(SharedMemoryWorker).detach();
    std::thread(GeometryTcpWorker).detach();
    std::thread(VisualSharedMemoryWorker).detach();
    std::thread(EntityVisualSharedMemoryWorker).detach();
}

void StopReceiver() {
    g_stop.store(true, std::memory_order_release);
}


void OnStage2DestroyResourceView(reshade::api::device *, reshade::api::resource_view view) {
    if (view.handle == 0) return;
    const uint64_t key = static_cast<uint64_t>(view.handle);
    {
        std::lock_guard<std::mutex> lock(g_stage4_target_mutex);
        if (g_stage4_selected_hdr_view.handle == view.handle) {
            g_stage4_selected_hdr_view = {};
            g_stage4_selected_hdr_resource = 0;
            Log("Stage4 selected HDR target view destroyed; waiting for recreated scene target");
        }
    }
    std::lock_guard<std::mutex> lock(g_stage2_probe_mutex);
    for (auto &entry : g_stage2_passes) {
        Stage2PassProbe *pass = entry.second.get();
        bool referencesView = pass->key.dsv_view_handle == key;
        for (uint32_t i = 0; i < pass->key.rtv_slots && !referencesView; ++i)
            referencesView = pass->key.rtv_view_handles[i] == key;
        if (referencesView) {
            pass->alive.store(false, std::memory_order_relaxed);
            for (auto &commandEntry : g_stage2_command_pass)
                if (commandEntry.second == pass) commandEntry.second = nullptr;
            if (g_stage2_tls_pass_probe == pass) g_stage2_tls_pass_probe = nullptr;
        }
    }
}

void OnStage1DestroyDevice(reshade::api::device *device)
{
    if (device != nullptr) {
        std::lock_guard<std::mutex> lock(g_stage4_renderer_mutex);
        const auto it = g_stage4_renderers.find(device);
        if (it != g_stage4_renderers.end()) {
            DestroyStage4Renderer(device, *it->second);
            g_stage4_renderers.erase(it);
        }
    }
    {
        std::lock_guard<std::mutex> lock(g_stage4_target_mutex);
        g_stage4_selected_hdr_view = {};
        g_stage4_selected_hdr_resource = 0;
    }
    {
        std::lock_guard<std::mutex> lock(g_stage4_state_mutex);
        g_stage4_current_outputs.clear();
    }
    g_stage4_hdr_content_needs_triangle.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(g_stage2_probe_mutex);
        for (auto &entry : g_stage2_passes)
            entry.second->alive.store(false, std::memory_order_relaxed);
        g_stage2_command_pass.clear();
        g_stage2_last_report_tick.store(0, std::memory_order_relaxed);
        g_stage2_probe_header_logged.store(false, std::memory_order_relaxed);
        g_stage2_tls_command_list = nullptr;
        g_stage2_tls_pass_probe = nullptr;
    }
    {
        std::lock_guard<std::mutex> lock(g_stage1_probe_mutex);
        for (auto &entry : g_stage1_depth_resources)
            entry.second->alive.store(false, std::memory_order_relaxed);
        g_stage1_command_depth.clear();
        g_stage1_seen_color_resources.clear();
        g_stage1_ignored_small_depth_resources.clear();
        g_stage1_logged_color_count = 0;
        g_stage1_logged_depth_count = 0;
        g_stage1_last_report_tick.store(0, std::memory_order_relaxed);
        g_stage1_probe_header_logged.store(false, std::memory_order_relaxed);
        g_stage1_tls_command_list = nullptr;
        g_stage1_tls_depth_probe = nullptr;
    }
    Log("Stage4 renderer and render-pipeline tracking reset after device destruction");
}

void OnReshadePresent(reshade::api::effect_runtime *runtime) {
    if (runtime == nullptr) return;
    static bool sessionStartLogged = false;
    if (!sessionStartLogged) {
        Log("Stage6.3.21 renderer started; shared Minecraft barrier-block datum Y=-63; shared section/collision lift=+10 RL units for Z-fighting clearance; same RLMV vertices feed render and collision; no mesh-only one-block correction.");
        Log("RLM7 transports one 1920x1080 HUD+HAND image at up to 60 FPS; Minecraft pose is a single raw/latest 31416 TCP stream with no prediction/interpolation/smoothing/image delay.");
        sessionStartLogged = true;
    }
    g_stage5_present_serial.fetch_add(1, std::memory_order_acq_rel);
    if (kEnableLegacyPipelineDiagnostics) {
        ReportStage1RenderPipeline(runtime);
        ReportStage2ColorDepthPairs();
    }
    StartReceiver();
    static uint64_t lastUploadedEpoch = 0;
    static uint64_t lastUploadedSequence = 0;
    std::shared_ptr<const Frame> frame;
    {
        std::lock_guard<std::mutex> lock(g_frame_mutex);
        if (!g_frame_history.empty()) frame = g_frame_history.back();
    }
    if (!frame || (frame->epoch == lastUploadedEpoch && frame->sequence == lastUploadedSequence)) return;

    const auto overlay = runtime->find_texture_variable("RLMC_Overlay.fx", kTextureNames[0]);
    if (overlay.handle == 0) return;
    runtime->update_texture(overlay, kWidth, kHeight, frame->layers[0].data());
    lastUploadedEpoch = frame->epoch;
    lastUploadedSequence = frame->sequence;
    static bool loggedUpload = false;
    if (!loggedUpload) {
        const uint64_t nowMs = UnixTimeMillis();
        const uint64_t ageMs = frame->captureUnixMillis > 0 && nowMs >= frame->captureUnixMillis
            ? nowMs - frame->captureUnixMillis : 0;
        char message[192]{};
        sprintf_s(message, "First RLM7 HUD+HAND image uploaded: 1920x1080 RGBA, sequence=%llu, captureAge=%llu ms; no world/depth textures or frame-delay selection.",
            static_cast<unsigned long long>(frame->sequence), static_cast<unsigned long long>(ageMs));
        Log(message);
        loggedUpload = true;
    }
}
}

extern "C" __declspec(dllexport) const char *NAME = "RLMC Shared Visual/Collision Mesh Bridge (Stage C0.6)";
extern "C" __declspec(dllexport) const char *DESCRIPTION = "Receives HUD+HAND over RLM7 shared memory; world sections/shared atlas over RLMV v7 shared memory; ordinary/block-entity meshes over independent RLME v1 shared memory; collision cache over RLCX v5 shared memory to RLMCViewProbe; RMG1 remains a TCP projection-test feed.";

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(module);
        if (!reshade::register_addon(module)) return FALSE;
        reshade::register_event<reshade::addon_event::reshade_present>(OnReshadePresent);
        reshade::register_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(OnStage1BindRenderTargetsAndDepthStencil);
        reshade::register_event<reshade::addon_event::draw>(OnStage1Draw);
        reshade::register_event<reshade::addon_event::draw_indexed>(OnStage1DrawIndexed);
        reshade::register_event<reshade::addon_event::clear_depth_stencil_view>(OnStage1ClearDepthStencilView);
        reshade::register_event<reshade::addon_event::destroy_command_list>(OnStage1DestroyCommandList);
        reshade::register_event<reshade::addon_event::destroy_resource>(OnStage1DestroyResource);
        reshade::register_event<reshade::addon_event::destroy_resource_view>(OnStage2DestroyResourceView);
        reshade::register_event<reshade::addon_event::destroy_device>(OnStage1DestroyDevice);
    } else if (reason == DLL_PROCESS_DETACH) {
        reshade::unregister_event<reshade::addon_event::reshade_present>(OnReshadePresent);
        reshade::unregister_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(OnStage1BindRenderTargetsAndDepthStencil);
        reshade::unregister_event<reshade::addon_event::draw>(OnStage1Draw);
        reshade::unregister_event<reshade::addon_event::draw_indexed>(OnStage1DrawIndexed);
        reshade::unregister_event<reshade::addon_event::clear_depth_stencil_view>(OnStage1ClearDepthStencilView);
        reshade::unregister_event<reshade::addon_event::destroy_command_list>(OnStage1DestroyCommandList);
        reshade::unregister_event<reshade::addon_event::destroy_resource>(OnStage1DestroyResource);
        reshade::unregister_event<reshade::addon_event::destroy_resource_view>(OnStage2DestroyResourceView);
        reshade::unregister_event<reshade::addon_event::destroy_device>(OnStage1DestroyDevice);
        StopReceiver();
        reshade::unregister_addon(module);
    }
    return TRUE;
}
