// Copyright (C) 2026 NR Nexus contributors
// SPDX-License-Identifier: MIT
// Pure CPU fixture: do not initialize a vendor library or query real hardware.
#include "board_provider.hpp"
#include <cstdio>
#include <limits>
using namespace renodx::addons::dlss5::presentmon::board;
namespace {
int checks=0,failures=0;
void Check(bool condition,const char* label) {
    ++checks;
    if(!condition){++failures;std::printf("FAIL %s\n",label);}
}
DeviceIds Gpu(uint32_t vendor,uint32_t device,uint32_t subvendor=0x1462,uint32_t subsystem=0x1001) {
    return {vendor,device,subvendor,subsystem,0,0,true};
}
}
int main() {
    const uint64_t luid=0xfee10000632abeefull;
    Check(PackLuid(UnpackLuid(luid))==luid,"LUID exact unsigned wire value");
    Identity NVIDIA{Gpu(0x10de,0x2b85),Address{19,0,0},false};
    Identity AMD{Gpu(0x1002,0x744c),Address{24,1,1},false};
    const std::vector<Candidate> inventory{
        {AMD.ids,AMD.bdf}, {NVIDIA.ids,Address{18,0,0}}, {NVIDIA.ids,NVIDIA.bdf},
        {Gpu(0x8086,0x56a0),Address{0,2,0}}};
    Check(SelectCandidate(NVIDIA,inventory)==2,"same GPU PCI model non-GPU0 matched via BDF");
    Check(SelectCandidate(AMD,inventory)==0,"mixed vendors AMD index zero exact BDF/function");
    auto duplicate=inventory;
    duplicate.push_back({NVIDIA.ids,NVIDIA.bdf});
    Check(!SelectCandidate(NVIDIA,duplicate),"duplicate complete board identities ambiguous");
    duplicate=inventory;
    duplicate.push_back({NVIDIA.ids,{}});
    Check(SelectCandidate(NVIDIA,duplicate)==2,"exact BDF outranks unrelated missing optional evidence");
    auto missing=inventory;
    missing[2].bdf={};
    Check(SelectCandidate(NVIDIA,missing)==2,"unique full-ID fallback amongst known nonmatching BDFs");
    auto no_address=NVIDIA;
    no_address.bdf={};
    Check(!SelectCandidate(no_address,inventory),"same model different BDF cannot infer when target BDF unknown");
    auto only_full=std::vector<Candidate>{{AMD.ids,{}},{NVIDIA.ids,{}},{Gpu(0x8086,0x56a0),{}}};
    Check(SelectCandidate(no_address,only_full)==1,"older vendor API unique full complete IDs");
    only_full[1].ids.sub_vendor=0;
    Check(!SelectCandidate(no_address,only_full),"missing subsystem not enough to identify model-only device");
    auto no_target=NVIDIA;no_target.ids.valid=false;
    Check(!SelectCandidate(no_target,inventory),"unidentified target never guesses adapter");
    auto linked=NVIDIA; linked.multi=true;
    Check(!SelectCandidate(linked,inventory),"linked physical board ambiguous");
    auto wrong_fn=AMD; wrong_fn.bdf=Address{24,1,0};
    Check(!SelectCandidate(wrong_fn,inventory),"BDF function is decisive, no fall back on known conflicting address");
    nvmlPciInfo_t pci{};
    pci.domain=3; pci.bus=19; pci.device=0; pci.pciDeviceId=0x2b8510de; pci.pciSubSystemId=0x10011462;
    std::strcpy(pci.busId,"00000003:13:00.0");
    Address bdf{};
    Check(ParseNvmlBdf(pci,bdf)&&bdf==Address{19,0,0},"NVML full bus id and domain syntax");
    Check(FullMatch(NVIDIA.ids,NvmlIds(pci)),"NVML PCI combined IDs unpack correctly");
    std::strcpy(pci.busId,"00000004:13:00.0");
    Check(!ParseNvmlBdf(pci,bdf),"NVML domain conflict");
    std::strcpy(pci.busId,"00000003:13:00.8");
    Check(!ParseNvmlBdf(pci,bdf),"NVML malformed function");
    Check(MilliWatts(0.)==0,"real API zero preserved");
    Check(MilliWatts(315.125)==315125,"watts to milliwatts");
    Check(!MilliWatts(-1.) && !MilliWatts(std::numeric_limits<double>::infinity()) &&
          !MilliWatts(std::numeric_limits<double>::quiet_NaN()),"invalid values never become zero");
    const EnergyPair previous{100.,1000.,1000,true},next{101.,1250.,2000,true};
    Check(EnergyDelta(previous,next)==250000,"IGCL J/s board watts -> mW");
    Check(!EnergyDelta({},next),"IGCL first sample no value");
    Check(!EnergyDelta(previous,{101.,900.,2000,true}),"energy reset no fabricated value");
    Check(!EnergyDelta(previous,{100.,1250.,2000,true}),"driver timestamp repeated no value");
    Check(!EnergyDelta(previous,{101.,1250.,900,true}),"QPC reordered no value");
    Check(EnergyDelta(previous,{101.,1000.,2000,true})==0,"valid delta zero not missing");
    Check(NvmlState(nvmlReturn_t::NVML_ERROR_NOT_SUPPORTED)==State::UNSUPPORTED,
          "NVML unsupported remains distinct from API error");
    Check(NvmlState(nvmlReturn_t::NVML_ERROR_GPU_IS_LOST)==State::FAILED,
          "device lost remains failure");
    Check(AdlxState(ADLX_NOT_SUPPORTED)==State::UNSUPPORTED,"AMD unsupported metric distinct");
    Check(IgclState(CTL_RESULT_ERROR_DEVICE_LOST)==State::FAILED,"IGCL device lost failure");
    std::array<char,96> name{};
    CopyName(name,"Powered GPU\n",13);
    Check(name[11]==' '&&name[12]==0,"adapter name cleans control characters");
    const char utf8[] = "GPU \xc3\xa9";
    CopyName(name,utf8,sizeof(utf8));
    Check(std::strcmp(name.data(),utf8)==0,"adapter name valid UTF8 retained");
    std::printf("board provider CPU checks=%d, failures=%d\n",checks,failures);
    return failures?1:0;
}
