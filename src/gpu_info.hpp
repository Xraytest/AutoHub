// Vulkan 物理设备探测与 ANGLE_PREFERRED_DEVICE 解析。
// MuMu Core 的 ANGLE Vulkan 后端只按 VkPhysicalDeviceProperties.deviceName 精确匹配
// 环境变量 ANGLE_PREFERRED_DEVICE；这里用同一份 Vulkan 枚举结果给界面/CLI/启动参数使用。
#pragma once
#include <windows.h>
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>
#include "json.hpp"
#include "util.hpp"

namespace hub {

struct GpuDeviceInfo {
    std::string name;
    uint32_t vendor_id = 0;
    uint32_t device_id = 0;
    uint32_t device_type = 0;   // VkPhysicalDeviceType: 1 集成 / 2 独立 / 3 虚拟 / 4 软件

    std::string type_label() const {
        switch (device_type) {
        case 1: return "核显";
        case 2: return "独显";
        case 3: return "虚拟显卡";
        case 4: return "软件渲染";
        default: return "GPU";
        }
    }

    mj::Value to_json() const {
        mj::Value v = mj::Value::object();
        v.set("name", name);
        v.set("type", (int64_t)device_type);
        v.set("type_label", type_label());
        v.set("vendor_id", (int64_t)vendor_id);
        v.set("device_id", (int64_t)device_id);
        return v;
    }
};

namespace gpu_info {

inline bool safe_device_name(const std::string& name) {
    if (name.empty() || name.size() > 200) return false;
    for (unsigned char ch : name) {
        if (ch < 32 || ch == 127 || ch == '"') return false;
    }
    return true;
}

namespace detail {
struct VkInstanceCreateInfoLayout {
    uint32_t sType;
    const void* pNext;
    uint32_t flags;
    const void* pApplicationInfo;
    uint32_t enabledLayerCount;
    const char* const* ppEnabledLayerNames;
    uint32_t enabledExtensionCount;
    const char* const* ppEnabledExtensionNames;
};
static_assert(sizeof(VkInstanceCreateInfoLayout) == 64, "Vulkan instance create info layout");

using PfnCreateInstance = int32_t (*)(const VkInstanceCreateInfoLayout*, const void*, void**);
using PfnDestroyInstance = void (*)(void*, const void*);
using PfnEnumeratePhysicalDevices = int32_t (*)(void*, uint32_t*, void**);
using PfnGetPhysicalDeviceProperties = void (*)(void*, void*);

inline void enumerate_devices(std::vector<GpuDeviceInfo>& out) {
    out.clear();
    static std::mutex load_mtx;
    static HMODULE vk = nullptr;
    static bool tried = false;
    {
        std::lock_guard<std::mutex> lk(load_mtx);
        if (!tried) {
            tried = true;
            vk = LoadLibraryW(L"vulkan-1.dll");
        }
    }
    if (!vk) return;
    auto create = reinterpret_cast<PfnCreateInstance>(GetProcAddress(vk, "vkCreateInstance"));
    auto destroy = reinterpret_cast<PfnDestroyInstance>(GetProcAddress(vk, "vkDestroyInstance"));
    auto enumerate = reinterpret_cast<PfnEnumeratePhysicalDevices>(GetProcAddress(vk, "vkEnumeratePhysicalDevices"));
    auto props = reinterpret_cast<PfnGetPhysicalDeviceProperties>(GetProcAddress(vk, "vkGetPhysicalDeviceProperties"));
    if (!create || !destroy || !enumerate || !props) return;

    VkInstanceCreateInfoLayout ci{};
    ci.sType = 1; // VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO
    void* instance = nullptr;
    if (create(&ci, nullptr, &instance) != 0 || !instance) return;

    uint32_t count = 0;
    auto rc = enumerate(instance, &count, nullptr);
    if ((rc != 0 && rc != 5) || count == 0 || count > 64) {
        destroy(instance, nullptr);
        return;
    }
    std::vector<void*> devices(count, nullptr);
    rc = enumerate(instance, &count, devices.data());
    if (rc != 0 && rc != 5) {
        destroy(instance, nullptr);
        return;
    }
    std::vector<unsigned char> buffer(2048, 0);
    for (uint32_t i = 0; i < count && i < devices.size(); ++i) {
        if (!devices[i]) continue;
        std::fill(buffer.begin(), buffer.end(), 0);
        props(devices[i], buffer.data());
        GpuDeviceInfo info;
        info.vendor_id = *reinterpret_cast<const uint32_t*>(buffer.data() + 8);
        info.device_id = *reinterpret_cast<const uint32_t*>(buffer.data() + 12);
        info.device_type = *reinterpret_cast<const uint32_t*>(buffer.data() + 16);
        const char* raw = reinterpret_cast<const char*>(buffer.data() + 20);
        size_t len = 0;
        while (len < 256 && raw[len]) ++len;
        info.name = util::trim_ascii(std::string(raw, len));
        if (!safe_device_name(info.name)) continue;
        out.push_back(std::move(info));
    }
    destroy(instance, nullptr);
}
} // namespace detail

// 结果按值返回；默认 30 秒缓存，force_refresh 用于启动/刷新按钮。
inline std::vector<GpuDeviceInfo> devices(bool force_refresh = false) {
    static std::mutex mtx;
    static std::vector<GpuDeviceInfo> cache;
    static ULONGLONG stamp = 0;
    static bool loaded = false;
    std::lock_guard<std::mutex> lk(mtx);
    const ULONGLONG now = GetTickCount64();
    if (force_refresh || !loaded || now - stamp > 30000) {
        std::vector<GpuDeviceInfo> fresh;
        detail::enumerate_devices(fresh);
        cache = std::move(fresh);
        stamp = now;
        loaded = true;
    }
    return cache;
}

inline mj::Value snapshot_json(bool force_refresh = false) {
    mj::Value arr = mj::Value::array();
    for (const auto& dev : devices(force_refresh)) arr.push(dev.to_json());
    return arr;
}

inline std::string ascii_lower(std::string s) {
    for (char& ch : s) ch = (char)std::tolower((unsigned char)ch);
    return s;
}

inline std::string available_names(const std::vector<GpuDeviceInfo>& list) {
    std::string out;
    for (const auto& dev : list) {
        if (!out.empty()) out += "、";
        out += dev.name;
    }
    return out.empty() ? std::string("无") : out;
}

// spec: 空/auto → 不指定；integrated/核显、dedicated/独显 → 按设备类型匹配；
// 其它按 deviceName 精确（其次 ASCII 大小写不敏感）匹配，返回枚举得到的规范名。
inline bool resolve(const std::string& spec_raw, std::string& device_name,
                    bool& force_dedicated, std::string& err) {
    device_name.clear();
    force_dedicated = true;
    err.clear();
    const std::string spec = util::trim_ascii(spec_raw);
    const std::string lower = ascii_lower(spec);
    if (spec.empty() || lower == "auto" || lower == "default" || spec == "自动" ||
        spec == "自动选择" || spec == "默认") {
        return true;
    }
    const auto list = devices(false);
    if (list.empty()) {
        err = "未检测到可用的 Vulkan GPU，无法指定 " + spec;
        return false;
    }
    auto pick = [&](uint32_t type, const char* label) -> bool {
        for (const auto& dev : list) {
            if (dev.device_type != type) continue;
            device_name = dev.name;
            force_dedicated = type != 1;
            return true;
        }
        err = std::string("未检测到") + label + "（当前可用: " + available_names(list) + "）";
        return false;
    };
    if (lower == "integrated" || lower == "igpu" || spec == "核显" || spec == "集成显卡")
        return pick(1, "核显");
    if (lower == "dedicated" || lower == "dgpu" || spec == "独显" || spec == "独立显卡")
        return pick(2, "独显");

    for (const auto& dev : list) {
        if (dev.name == spec) {
            device_name = dev.name;
            force_dedicated = dev.device_type != 1;
            return true;
        }
    }
    for (const auto& dev : list) {
        if (ascii_lower(dev.name) == lower) {
            device_name = dev.name;
            force_dedicated = dev.device_type != 1;
            return true;
        }
    }
    err = "未找到指定 GPU: " + spec + "（当前可用: " + available_names(list) + "）";
    return false;
}

// Intel 显卡识别（vendor 0x8086 或设备名含 Intel）。终末地（endfield/zmd）实例
// 在 MuMu ANGLE/Vulkan 下使用 Intel 驱动启动会崩溃，因此该游戏禁用 Intel 选项。
inline bool is_intel_gpu(const GpuDeviceInfo& dev) {
    return dev.vendor_id == 0x8086u || ascii_lower(dev.name).find("intel") != std::string::npos;
}

inline bool is_intel_gpu_spec(const std::string& spec_raw) {
    const std::string spec = util::trim_ascii(spec_raw);
    if (spec.empty()) return false;
    std::string name, err;
    bool force_dedicated = true;
    if (resolve(spec, name, force_dedicated, err) && !name.empty()) {
        if (ascii_lower(name).find("intel") != std::string::npos) return true;
        for (const auto& dev : devices(false)) if (dev.name == name) return is_intel_gpu(dev);
    }
    return ascii_lower(spec).find("intel") != std::string::npos;
}

inline bool game_forbids_intel_gpu(const std::string& game) {
    return game == "endfield" || game == "zmd";
}

inline bool intel_gpu_forbidden(const std::string& game, const std::string& spec) {
    return game_forbids_intel_gpu(game) && is_intel_gpu_spec(spec);
}

} // namespace gpu_info
} // namespace hub
