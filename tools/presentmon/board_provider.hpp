// Copyright (C) 2026 NR Nexus contributors
// SPDX-License-Identifier: MIT
// Adapted from Intel PresentMon ControlLib vendor providers (MIT); see provider-sources.md.
#pragma once
#include <windows.h>
#include <array>
#include <optional>
#include <vector>
#include <memory>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <cstdint>
#include <limits>
#include <algorithm>
#include <string>
#include "../../adapter_identity.hpp"
#include "vendor/nvml/nvml.h"
#include "vendor/adlx/ADLX.h"
#include "vendor/adlx/IPerformanceMonitoring.h"
// Calling only driver exports via GetProcAddress. No ctl_api.cpp linker/export shim.
#define CTL_APIEXPORT
#include "vendor/igcl/igcl_api.h"
#undef CTL_APIEXPORT

namespace renodx::addons::dlss5::presentmon::board {
enum class State { WAITING, CURRENT, UNSUPPORTED, FAILED };
enum class Provider { NONE, NVML, ADLX, IGCL };
enum class Scope { UNKNOWN, BOARD, CHIP, MODULE };
struct Result {
    State state = State::WAITING;
    Provider provider = Provider::NONE;
    Scope scope = Scope::UNKNOWN;
    uint64_t milliwatts = 0, qpc = 0, begin_qpc = 0;
    std::array<char,96> adapter_name{};
};
using adapter_identity::DeviceIds;
struct Address {
    uint32_t bus = 0, device = 0, function = 0;
    bool operator==(const Address&) const = default;
};
struct Identity {
    DeviceIds ids;
    std::optional<Address> bdf;
    bool multi = false;
};
inline LUID UnpackLuid(uint64_t value) noexcept {
    return {static_cast<DWORD>(value), static_cast<LONG>(value >> 32)};
}
inline uint64_t PackLuid(const LUID& value) noexcept {
    return (static_cast<uint64_t>(static_cast<uint32_t>(value.HighPart)) << 32) | value.LowPart;
}
inline Identity QueryIdentity(uint64_t value) noexcept {
    // Same kernel thunks and DeviceIds ABI as the add-on's anti-spoof identity.
    using namespace adapter_identity::detail;
    Identity result;
    if (!value) return result;
    HMODULE gdi = GetModuleHandleW(L"gdi32.dll");
    if (!gdi) gdi = LoadLibraryExW(L"gdi32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!gdi) return result;
    const auto open = reinterpret_cast<OpenFn>(GetProcAddress(gdi, "D3DKMTOpenAdapterFromLuid"));
    const auto close = reinterpret_cast<CloseFn>(GetProcAddress(gdi, "D3DKMTCloseAdapter"));
    const auto query = reinterpret_cast<QueryFn>(GetProcAddress(gdi, "D3DKMTQueryAdapterInfo"));
    if (!open || !close || !query) return result;
    OpenFromLuid a{UnpackLuid(value), 0};
    if (open(&a) < 0 || !a.adapter) return result;
    QueryDeviceIds ids{};
    QueryAdapterInfo qi{a.adapter, kPhysicalAdapterDeviceIds, &ids, sizeof(ids)};
    if (query(&qi) >= 0 && ids.ids.vendor) {
        result.ids = {ids.ids.vendor, ids.ids.device, ids.ids.sub_vendor, ids.ids.sub_system,
                      ids.ids.revision, ids.ids.bus_type, true};
    }
    // Windows SDK d3dkmthk.h: KMTQAITYPE_ADAPTERADDRESS=6,
    // KMTQAITYPE_PHYSICALADAPTERCOUNT=30. Both are adapter-handle queries.
    struct { UINT BusNumber, DeviceNumber, FunctionNumber; } raw{};
    qi = {a.adapter, 6, &raw, sizeof(raw)};
    if (query(&qi) >= 0 && raw.BusNumber <= 0xff && raw.DeviceNumber <= 31 && raw.FunctionNumber <= 7) {
        result.bdf = Address{raw.BusNumber, raw.DeviceNumber, raw.FunctionNumber};
    }
    UINT count = 0;
    qi = {a.adapter, 30, &count, sizeof(count)};
    if (query(&qi) >= 0) result.multi = count > 1;
    const CloseAdapter c{a.adapter};
    close(&c);
    return result;
}
// A conflicting field never becomes a fallback match. Missing optional IDs are
// acceptable with a verified BDF, or Microsoft's native LUID where supplied.
inline bool Compatible(const DeviceIds& target, const DeviceIds& candidate) noexcept {
    return target.valid && candidate.valid && target.vendor == candidate.vendor && target.device == candidate.device
        && (!target.sub_vendor || !candidate.sub_vendor || target.sub_vendor == candidate.sub_vendor)
        && (!target.sub_system || !candidate.sub_system || target.sub_system == candidate.sub_system)
        && (!target.revision || !candidate.revision || target.revision == candidate.revision);
}
inline bool FullMatch(const DeviceIds& target, const DeviceIds& candidate) noexcept {
    return Compatible(target,candidate) && target.sub_vendor && target.sub_system
        && candidate.sub_vendor && candidate.sub_system;
}
struct Candidate {
    DeviceIds ids;
    std::optional<Address> bdf;
};
inline std::optional<size_t> SelectCandidate(const Identity& target,
                                              const std::vector<Candidate>& candidates) noexcept {
    // Complete inventory is supplied by caller. On legacy APIs without BDF,
    // a single exact full PCI identity is usable, not a model/name guess.
    if (!target.ids.valid || target.multi) return std::nullopt;
    size_t strong = 0, fallback = 0, strong_count = 0, fallback_count = 0, unresolved = 0;
    for (size_t i=0;i<candidates.size();++i) {
        const auto& c = candidates[i];
        if (!Compatible(target.ids,c.ids)) continue;
        if (target.bdf && c.bdf) {
            if (*target.bdf == *c.bdf) { strong=i; ++strong_count; }
        } else if (FullMatch(target.ids,c.ids)) {
            fallback=i; ++fallback_count;
        } else {
            ++unresolved;
        }
    }
    if (strong_count == 1) return strong; // exact BDF dominates incomplete optional candidates
    if (!strong_count && fallback_count == 1 && !unresolved) return fallback;
    return std::nullopt;
}
inline std::optional<uint64_t> MilliWatts(double watts) noexcept {
    if (!std::isfinite(watts) || watts < 0. || watts >= static_cast<double>(UINT64_MAX)/1000.) return std::nullopt;
    return static_cast<uint64_t>(watts*1000. + .5);
}
struct EnergyPair {
    double time = 0., energy = 0.;
    uint64_t qpc = 0;
    bool valid = false;
};
inline std::optional<uint64_t> EnergyDelta(const EnergyPair& previous, const EnergyPair& now) noexcept {
    if (!previous.valid || !now.valid || now.qpc <= previous.qpc ||
        !std::isfinite(now.time) || !std::isfinite(previous.time) ||
        !std::isfinite(now.energy) || !std::isfinite(previous.energy) ||
        now.time <= previous.time || now.energy < previous.energy) return std::nullopt;
    return MilliWatts((now.energy-previous.energy)/(now.time-previous.time));
}
inline uint64_t Qpc() noexcept {
    LARGE_INTEGER value{};
    return QueryPerformanceCounter(&value) ? static_cast<uint64_t>(value.QuadPart) : 0;
}
class Module {
    HMODULE module_ = nullptr;
public:
    Module() = default;
    Module(const Module&) = delete;
    Module& operator=(const Module&) = delete;
    ~Module() { Reset(); }
    void Reset() noexcept { if (module_) FreeLibrary(module_); module_ = nullptr; }
    bool LoadSystem(const wchar_t* name) noexcept {
        Reset();
        module_ = LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        return module_ != nullptr;
    }
    bool LoadNvml() {
        if (LoadSystem(L"nvml.dll")) return true;
        // NVIDIA documented old installation path is Program Files/NVIDIA
        // Corporation/NVSMI; use machine registry rather than mutable PATH.
        wchar_t root[MAX_PATH]{};
        DWORD bytes = sizeof(root);
        if (RegGetValueW(HKEY_LOCAL_MACHINE,L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion",
                         L"ProgramFilesDir", RRF_RT_REG_SZ|RRF_SUBKEY_WOW6464KEY,
                         nullptr,root,&bytes) != ERROR_SUCCESS) return false;
        if (wcslen(root)<3 || root[1]!=L':' || root[2]!=L'\\') return false;
        std::wstring path(root);
        path += L"\\NVIDIA Corporation\\NVSMI\\nvml.dll";
        module_ = LoadLibraryExW(path.c_str(),nullptr,
                                 LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_SYSTEM32);
        return module_ != nullptr;
    }
    template<class F> F Fn(const char* name) const noexcept {
        return module_ ? reinterpret_cast<F>(GetProcAddress(module_,name)) : nullptr;
    }
};
inline void CopyName(std::array<char,96>& out, const char* in, size_t limit=255) noexcept {
    out={};
    if (!in) return;
    int n=0;
    while (static_cast<size_t>(n)<(std::min)(limit,size_t{255}) && in[n]) ++n;
    if (!n) return;
    wchar_t wide[256]{};
    int count=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,in,n,wide,256);
    if (!count) count=MultiByteToWideChar(CP_ACP,0,in,n,wide,256);
    if (!count) return;
    size_t offset=0;
    for (int i=0;i<count;) {
        if (wide[i]<32 || wide[i]==127) wide[i]=L' ';
        int len=1;
        if (wide[i]>=0xd800 && wide[i]<=0xdbff && i+1<count &&
            wide[i+1]>=0xdc00 && wide[i+1]<=0xdfff) len=2;
        char encoded[4]{};
        int written=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,wide+i,len,encoded,4,nullptr,nullptr);
        if (written<=0) { encoded[0]='?';written=1; }
        if(offset+written>=out.size()) break;
        std::memcpy(out.data()+offset,encoded,written);
        offset+=written;i+=len;
    }
}
inline bool ParseNvmlBdf(const nvmlPciInfo_t& pci, Address& out) noexcept {
    unsigned domain=0,bus=0,device=0,function=0;
    char extra=0;
    // NVML busId contains the full domain, bus, device and function. Windows
    // KMT reports no domain, so enumerate all domains and require one match.
    char buf[NVML_DEVICE_PCI_BUS_ID_BUFFER_SIZE+1]{};
    std::memcpy(buf,pci.busId,sizeof(pci.busId));
    if (std::sscanf(buf,"%x:%x:%x.%x%c",&domain,&bus,&device,&function,&extra)!=4 ||
        domain!=pci.domain || bus!=pci.bus || device!=pci.device || bus>255 || device>31 || function>7) return false;
    out={bus,device,function};
    return true;
}
inline DeviceIds NvmlIds(const nvmlPciInfo_t& pci) noexcept {
    return {pci.pciDeviceId & 0xffffu, pci.pciDeviceId >>16,
            pci.pciSubSystemId & 0xffffu, pci.pciSubSystemId >>16,0,0,true};
}
inline State NvmlState(nvmlReturn_t result) noexcept {
    using R=nvmlReturn_t;
    return result==R::NVML_ERROR_NOT_SUPPORTED || result==R::NVML_ERROR_FUNCTION_NOT_FOUND
        ? State::UNSUPPORTED : State::FAILED;
}
template<class T> struct ReleaseAdlx { void operator()(T* item) const noexcept { if(item) item->Release(); } };
template<class T> using AdlxPtr=std::unique_ptr<T,ReleaseAdlx<T>>;
inline bool ReadHex(const char* text, uint32_t& out) noexcept {
    if(!text || !*text) return false;
    char* end=nullptr; unsigned long v=std::strtoul(text,&end,16);
    if (!end || *end || v>0xffffu) return false;
    out=static_cast<uint32_t>(v); return true;
}
inline Candidate AdlxCandidate(adlx::IADLXGPU* gpu, adlx::IADLMapping* map) noexcept {
    Candidate c;
    const char* s=nullptr;
    if (gpu->VendorId(&s)==ADLX_OK && ReadHex(s,c.ids.vendor) &&
        gpu->DeviceId(&s)==ADLX_OK && ReadHex(s,c.ids.device)) c.ids.valid=true;
    if (gpu->SubSystemVendorId(&s)==ADLX_OK) ReadHex(s,c.ids.sub_vendor);
    if (gpu->SubSystemId(&s)==ADLX_OK) ReadHex(s,c.ids.sub_system);
    if (gpu->RevisionId(&s)==ADLX_OK) ReadHex(s,c.ids.revision);
    adlx_int b=-1,d=-1,f=-1;
    if(map && map->BdfFromADLXGPU(gpu,&b,&d,&f)==ADLX_OK && b>=0 && b<=255 && d>=0 && d<=31 && f>=0 && f<=7)
        c.bdf = Address{static_cast<uint32_t>(b),static_cast<uint32_t>(d),static_cast<uint32_t>(f)};
    return c;
}
inline State AdlxState(ADLX_RESULT r) noexcept {
    return r==ADLX_NOT_SUPPORTED ? State::UNSUPPORTED : State::FAILED;
}
inline State IgclState(ctl_result_t r) noexcept {
    return r==CTL_RESULT_ERROR_UNSUPPORTED_FEATURE || r==CTL_RESULT_ERROR_UNSUPPORTED_VERSION
        ? State::UNSUPPORTED : State::FAILED;
}
class BoardProvider {
    using NvR=nvmlReturn_t;
    using NvInit=NvR(*)();
    using NvCount=NvR(*)(unsigned*);
    using NvHandle=NvR(*)(unsigned,nvmlDevice_t*);
    using NvPci=NvR(*)(nvmlDevice_t,nvmlPciInfo_t*);
    using NvValue=NvR(*)(nvmlDevice_t,unsigned*);
    using NvName=NvR(*)(nvmlDevice_t,char*,unsigned);
    uint64_t luid_=0, retry_qpc_=0;
    Module module_;
    Provider provider_=Provider::NONE;
    State ready_=State::WAITING;
    Scope scope_=Scope::UNKNOWN;
    std::array<char,96> name_{};
    NvInit nv_shutdown_=nullptr;
    nvmlDevice_t nv_gpu_=nullptr;
    NvValue nv_power_=nullptr;
    bool nv_average_=false;
    ADLXTerminate_Fn adlx_terminate_=nullptr;
    AdlxPtr<adlx::IADLXGPU> amd_gpu_;
    AdlxPtr<adlx::IADLXPerformanceMonitoringServices> amd_metrics_;
    ctl_api_handle_t igcl_api_=nullptr;
    decltype(&ctlClose) igcl_close_=nullptr;
    ctl_device_adapter_handle_t igcl_gpu_=nullptr;
    decltype(&ctlPowerTelemetryGet) igcl_power_=nullptr;
    EnergyPair energy_{};

    State InitNvml(const Identity& id) {
        provider_=Provider::NVML;
        if(!module_.LoadNvml()) return State::UNSUPPORTED;
        const auto init=module_.Fn<NvInit>("nvmlInit_v2");
        const auto shutdown=module_.Fn<NvInit>("nvmlShutdown");
        const auto count=module_.Fn<NvCount>("nvmlDeviceGetCount_v2");
        const auto get=module_.Fn<NvHandle>("nvmlDeviceGetHandleByIndex_v2");
        const auto pci=module_.Fn<NvPci>("nvmlDeviceGetPciInfo_v3");
        nv_power_=module_.Fn<NvValue>("nvmlDeviceGetPowerUsage");
        if(!init || !shutdown || !count || !get || !pci || !nv_power_) return State::UNSUPPORTED;
        auto r=init();
        if(r!=NvR::NVML_SUCCESS) return NvmlState(r);
        nv_shutdown_=shutdown;
        unsigned n=0; r=count(&n);
        if(r!=NvR::NVML_SUCCESS) return NvmlState(r);
        std::vector<nvmlDevice_t> handles;
        std::vector<Candidate> candidates;
        for(unsigned j=0;j<n;++j) {
            nvmlDevice_t gpu=nullptr; nvmlPciInfo_t info{};
            r=get(j,&gpu); if(r!=NvR::NVML_SUCCESS) return NvmlState(r);
            r=pci(gpu,&info); if(r!=NvR::NVML_SUCCESS) return NvmlState(r);
            Candidate c{NvmlIds(info)};
            Address bdf{}; if(ParseNvmlBdf(info,bdf)) c.bdf=bdf;
            handles.push_back(gpu); candidates.push_back(c);
        }
        const auto match=SelectCandidate(id,candidates);
        if(!match) return State::WAITING;
        nv_gpu_=handles[*match];
        // GPU plus associated circuitry != a multi-device module/card total.
        const auto multi=module_.Fn<NvValue>("nvmlDeviceGetMultiGpuBoard");
        unsigned is_multi=0;
        if(multi && multi(nv_gpu_,&is_multi)==NvR::NVML_SUCCESS && is_multi) {
            scope_=Scope::MODULE; return State::UNSUPPORTED;
        }
        const auto name=module_.Fn<NvName>("nvmlDeviceGetName");
        char buffer[NVML_DEVICE_NAME_BUFFER_SIZE]{};
        if(name && name(nv_gpu_,buffer,sizeof(buffer))==NvR::NVML_SUCCESS) CopyName(name_,buffer,sizeof(buffer));
        // NVML public architecture API: >= Ada (8) averages over 1 second
        // (Ampere includes GA100 exception, so don't fabricate its interval).
        const auto arch=module_.Fn<NvValue>("nvmlDeviceGetArchitecture");
        unsigned architecture=0;
        nv_average_=arch && arch(nv_gpu_,&architecture)==NvR::NVML_SUCCESS && architecture>=8u && architecture<=10u;
        scope_=Scope::BOARD;
        return State::CURRENT;
    }
    State InitAdlx(const Identity& id) {
        provider_=Provider::ADLX;
        if(!module_.LoadSystem(ADLX_DLL_NAMEW)) return State::UNSUPPORTED;
        const auto ver=module_.Fn<ADLXQueryFullVersion_Fn>("ADLXQueryFullVersion");
        const auto init2=module_.Fn<ADLXInitialize2_Fn>("ADLXInitialize2");
        const auto init1=module_.Fn<ADLXInitialize_Fn>("ADLXInitialize");
        const auto terminate=module_.Fn<ADLXTerminate_Fn>("ADLXTerminate");
        if(!ver || (!init2 && !init1) || !terminate) return State::UNSUPPORTED;
        adlx_uint64 api_version=0;
        auto r=ver(&api_version);
        if(r!=ADLX_OK || !api_version) return AdlxState(r);
        // Base interfaces and used method positions are unchanged from ADLX
        // 1.0 through 2.0; use installed driver's supported version if older.
        const adlx_uint64 version=(std::min)(api_version, static_cast<adlx_uint64>(ADLX_FULL_VERSION));
        adlx::IADLXSystem* system=nullptr;
        adlx::IADLMapping* map=nullptr; // valid until ADLXTerminate
        r=init2 ? init2(version,&system,&map) : init1(version,&system);
        if(!ADLX_SUCCEEDED(r)) return AdlxState(r);
        adlx_terminate_=terminate;
        if(!system) return State::FAILED;
        adlx::IADLXGPUList* raw_list=nullptr;
        r=system->GetGPUs(&raw_list);
        AdlxPtr<adlx::IADLXGPUList> list(raw_list);
        if(r!=ADLX_OK || !list) return AdlxState(r);
        std::vector<AdlxPtr<adlx::IADLXGPU>> gpus;
        std::vector<Candidate> candidates;
        for(adlx_uint j=0;j<list->Size();++j) {
            adlx::IADLXGPU* gpu=nullptr;
            r=list->At(j,&gpu);
            AdlxPtr<adlx::IADLXGPU> owned(gpu);
            if(r!=ADLX_OK||!owned) return AdlxState(r);
            const auto c=AdlxCandidate(owned.get(),map);
            if(!c.ids.valid) return State::FAILED; // no complete inventory
            candidates.push_back(c); gpus.emplace_back(std::move(owned));
        }
        const auto match=SelectCandidate(id,candidates);
        if(!match) return State::WAITING;
        amd_gpu_=std::move(gpus[*match]);
        const char* name=nullptr;
        if(amd_gpu_->Name(&name)==ADLX_OK) CopyName(name_,name);
        adlx::IADLXPerformanceMonitoringServices* raw_metrics=nullptr;
        r=system->GetPerformanceMonitoringServices(&raw_metrics);
        amd_metrics_.reset(raw_metrics);
        if(r!=ADLX_OK||!amd_metrics_) return AdlxState(r);
        adlx::IADLXGPUMetricsSupport* raw_support=nullptr;
        r=amd_metrics_->GetSupportedGPUMetrics(amd_gpu_.get(),&raw_support);
        AdlxPtr<adlx::IADLXGPUMetricsSupport> support(raw_support);
        if(r!=ADLX_OK||!support) return AdlxState(r);
        adlx_bool supported=false;
        r=support->IsSupportedGPUTotalBoardPower(&supported);
        if(r!=ADLX_OK) return AdlxState(r);
        if(!supported) return State::UNSUPPORTED;
        scope_=Scope::BOARD; return State::CURRENT;
    }
    State InitIgcl(const Identity& id) {
        // Intel SDK terms: only select on actual kernel-reported Intel devices.
        provider_=Provider::IGCL;
        if(!module_.LoadSystem(L"ControlLib.dll")) return State::UNSUPPORTED;
        auto init=module_.Fn<decltype(&ctlInit)>("ctlInit");
        const auto close=module_.Fn<decltype(&ctlClose)>("ctlClose");
        const auto enumerate=module_.Fn<decltype(&ctlEnumerateDevices)>("ctlEnumerateDevices");
        const auto properties=module_.Fn<decltype(&ctlGetDeviceProperties)>("ctlGetDeviceProperties");
        igcl_power_=module_.Fn<decltype(&ctlPowerTelemetryGet)>("ctlPowerTelemetryGet");
        if(!init || !close || !enumerate || !properties || !igcl_power_) return State::UNSUPPORTED;
        ctl_init_args_t args{};
        args.Size=sizeof(args); args.AppVersion=CTL_IMPL_VERSION; args.flags=CTL_INIT_FLAG_USE_LEVEL_ZERO;
        auto r=init(&args,&igcl_api_);
        if(r!=CTL_RESULT_SUCCESS) return IgclState(r);
        igcl_close_=close;
        uint32_t n=0; r=enumerate(igcl_api_,&n,nullptr);
        if(r!=CTL_RESULT_SUCCESS) return IgclState(r);
        if(n==0) return State::WAITING;
        std::vector<ctl_device_adapter_handle_t> devices(n);
        r=enumerate(igcl_api_,&n,devices.data());
        if(r!=CTL_RESULT_SUCCESS) return IgclState(r);
        if(n>devices.size()) return State::FAILED;
        for(uint32_t j=0;j<n;++j) {
            ctl_device_adapter_properties_t p{};
            LUID native{};
            p.Size=sizeof(p); p.pDeviceID=&native; p.device_id_size=sizeof(native);
            r=properties(devices[j],&p);
            if(r!=CTL_RESULT_SUCCESS) return IgclState(r);
            if(p.device_type!=CTL_DEVICE_TYPE_GRAPHICS || p.device_id_size!=sizeof(native) ||
               PackLuid(native)!=luid_ || p.pci_vendor_id!=id.ids.vendor || p.pci_device_id!=id.ids.device) continue;
            if(igcl_gpu_) return State::WAITING;
            igcl_gpu_=devices[j]; CopyName(name_,p.name,sizeof(p.name));
        }
        if(!igcl_gpu_) return State::WAITING;
        scope_=Scope::BOARD; return State::CURRENT;
    }
    void Close() noexcept {
        amd_metrics_.reset(); amd_gpu_.reset();
        if(adlx_terminate_) adlx_terminate_();
        adlx_terminate_=nullptr;
        if(igcl_close_ && igcl_api_) igcl_close_(igcl_api_);
        igcl_close_=nullptr; igcl_api_=nullptr; igcl_gpu_=nullptr; igcl_power_=nullptr;
        if(nv_shutdown_) nv_shutdown_();
        nv_shutdown_=nullptr; nv_gpu_=nullptr; nv_power_=nullptr;
        nv_average_=false; energy_={}; module_.Reset();
    }
    void Start() {
        provider_=Provider::NONE; scope_=Scope::UNKNOWN; name_={};
        const auto identity=QueryIdentity(luid_);
        if(!identity.ids.valid || identity.multi) { ready_=State::WAITING; return; }
        switch(identity.ids.vendor) {
            case 0x10de: ready_=InitNvml(identity); break;
            case 0x1002: ready_=InitAdlx(identity); break;
            case 0x8086: ready_=InitIgcl(identity); break;
            default: ready_=State::UNSUPPORTED; break;
        }
        if(ready_!=State::CURRENT) Close();
    }
    State PollNvml(Result& out, uint64_t freq) noexcept {
        unsigned value=0;
        const auto r=nv_power_(nv_gpu_,&value);
        if(r!=NvR::NVML_SUCCESS) return NvmlState(r);
        out.milliwatts=value; out.qpc=Qpc(); if(!out.qpc) return State::FAILED;
        if(nv_average_ && out.qpc>=freq && freq) out.begin_qpc=out.qpc-freq;
        return State::CURRENT;
    }
    State PollAdlx(Result& out) noexcept {
        adlx::IADLXGPUMetrics* raw=nullptr;
        auto r=amd_metrics_->GetCurrentGPUMetrics(amd_gpu_.get(),&raw);
        AdlxPtr<adlx::IADLXGPUMetrics> metrics(raw);
        if(r!=ADLX_OK||!metrics) return AdlxState(r);
        adlx_double value=0.;
        r=metrics->GPUTotalBoardPower(&value);
        if(r!=ADLX_OK) return AdlxState(r);
        const auto power=MilliWatts(value);
        if(!power) return State::FAILED;
        out.milliwatts=*power; out.qpc=Qpc(); if(!out.qpc) return State::FAILED;
        return State::CURRENT;
    }
    State PollIgcl(Result& out) noexcept {
        ctl_power_telemetry_t t{}; t.Size=sizeof(t); t.Version=1;
        auto r=igcl_power_(igcl_gpu_,&t);
        if(r!=CTL_RESULT_SUCCESS) { energy_={}; return IgclState(r); }
        const auto& counter=t.totalCardEnergyCounter; const auto& time=t.timeStamp;
        // Never fall back to gpuEnergyCounter, VRAM, or PSU sums.
        if(!counter.bSupported || !time.bSupported || counter.units!=CTL_UNITS_ENERGY_JOULES ||
           time.units!=CTL_UNITS_TIME_SECONDS || time.type!=CTL_DATA_TYPE_DOUBLE) {
            energy_={}; return State::UNSUPPORTED;
        }
        double e=0.;
        switch(counter.type) {
            case CTL_DATA_TYPE_DOUBLE: e=counter.value.datadouble; break;
            case CTL_DATA_TYPE_UINT64: e=static_cast<double>(counter.value.datau64); break;
            case CTL_DATA_TYPE_INT64: e=static_cast<double>(counter.value.data64); break;
            default: energy_={}; return State::UNSUPPORTED;
        }
        const EnergyPair next{time.value.datadouble,e,Qpc(),std::isfinite(e)&&e>=0.&&std::isfinite(time.value.datadouble)};
        const auto previous=energy_; energy_=next;
        const auto power=EnergyDelta(previous,next);
        if(!power) return State::WAITING;
        out.milliwatts=*power; out.qpc=next.qpc; out.begin_qpc=previous.qpc;
        return State::CURRENT;
    }
public:
    BoardProvider()=default;
    BoardProvider(const BoardProvider&)=delete;
    BoardProvider& operator=(const BoardProvider&)=delete;
    ~BoardProvider(){Close();}
    void Reset() noexcept {Close();luid_=0;retry_qpc_=0;ready_=State::WAITING;provider_=Provider::NONE;scope_=Scope::UNKNOWN;name_={};}
    // A new demand/owner revision must not divide energy across a stopped interval.
    void ResetSampling() noexcept {
        energy_={};
        if(ready_==State::UNSUPPORTED || ready_==State::FAILED) {
            // A new explicit owner/request revision may follow a driver update.
            ready_=State::WAITING; retry_qpc_=0;
        }
    }
    // Called only by one demand-scoped worker, never from ETW or overlay draw.
    Result Read(uint64_t luid,uint64_t now_qpc,uint64_t qpc_frequency) {
        if(luid!=luid_) {Reset();luid_=luid;}
        if(!luid) return {};
        if(ready_!=State::CURRENT && ready_!=State::UNSUPPORTED && now_qpc>=retry_qpc_) {
            Close(); Start(); retry_qpc_=now_qpc+qpc_frequency*5;
        }
        Result out{.state=ready_,.provider=provider_,.scope=scope_,.qpc=now_qpc,.adapter_name=name_};
        if(ready_!=State::CURRENT) return out;
        switch(provider_) {
            case Provider::NVML: out.state=PollNvml(out,qpc_frequency); break;
            case Provider::ADLX: out.state=PollAdlx(out); break;
            case Provider::IGCL: out.state=PollIgcl(out); break;
            default: out.state=State::WAITING; break;
        }
        if(out.state==State::FAILED || out.state==State::UNSUPPORTED) {
            ready_=out.state; Close(); retry_qpc_=now_qpc+qpc_frequency*5;
        }
        return out;
    }
};
} // namespace renodx::addons::dlss5::presentmon::board
