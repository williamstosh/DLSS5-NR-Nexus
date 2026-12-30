/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 *
 * XInput extended capabilities layout and selected USB product IDs adapted
 * from Simple DirectMedia Layer, Copyright (C) 1997-2026 Sam Lantinga.
 * SDL zlib notice:
 * This software is provided 'as-is', without any express or implied warranty.
 * In no event will the authors be held liable for any damages arising from
 * the use of this software.
 * Permission is granted to anyone to use this software for any purpose,
 * including commercial applications, and to alter it and redistribute it
 * freely, subject to the following restrictions:
 * 1. The origin of this software must not be misrepresented; you must not
 * claim that you wrote the original software. If you use this software in a
 * product, an acknowledgment in the product documentation would be
 * appreciated but is not required.
 * 2. Altered source versions must be plainly marked as such, and must not be
 * misrepresented as being the original software.
 * 3. This notice may not be removed or altered from any source distribution.
 */
#pragma once
#include "controller_buttons.hpp"
#include <windows.h>
#include <Xinput.h>
#pragma push_macro("GAMEINPUT_API_VERSION")
#undef GAMEINPUT_API_VERSION
#include "../third_party/gameinput/GameInput.h"
#pragma pop_macro("GAMEINPUT_API_VERSION")
#include <gameinput.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <memory>
#include <filesystem>
#include <string>
#include <vector>

namespace renodx::addons::dlss5::ui::controller::devices {

struct HardwareId {
  bool valid = false;
  uint16_t vendor = 0, product = 0, version = 0;
  bool operator==(const HardwareId&) const = default;
};
enum class Model { UNKNOWN, XBOX, XBOX_ONE, XBOX_SERIES, PS4, PS5, SWITCH_PRO, JOYCON_LEFT, JOYCON_RIGHT, JOYCON_PAIR, SWITCH2_PRO };
constexpr Model IdentifyModel(HardwareId id) {
  if (!id.valid) return Model::UNKNOWN;
  if (id.vendor == 0x045e) {
    switch (id.product) {
      case 0x0b12: case 0x0b13: return Model::XBOX_SERIES;
      case 0x02ea: case 0x02e0: case 0x02fd: case 0x0b20: case 0x02e3:
      case 0x0b00: case 0x0b05: case 0x0b22: return Model::XBOX_ONE;
      case 0x028e: case 0x0719: case 0x02a1: case 0x02ff: return Model::XBOX;
    }
  }
  if (id.vendor == 0x054c) {
    switch (id.product) {
      case 0x05c4: case 0x09cc: case 0x0ba0: return Model::PS4;
      case 0x0ce6: case 0x0df2: return Model::PS5;
    }
  }
  if (id.vendor == 0x057e) {
    switch (id.product) {
      case 0x2009: return Model::SWITCH_PRO;
      // Nintendo Switch 2 Pro: 057e:2069 (Linux upstream hid-ids.h).
      case 0x2069: return Model::SWITCH2_PRO;
      case 0x2006: case 0x2067: return Model::JOYCON_LEFT;
      case 0x2007: case 0x2066: return Model::JOYCON_RIGHT;
      case 0x2008: case 0x200e: case 0x2068: return Model::JOYCON_PAIR;
    }
  }
  return Model::UNKNOWN;
}
constexpr uint32_t ModelStyle(Model model) {
  switch (model) {
    case Model::PS4: return 5;
    case Model::PS5: return 2;
    case Model::SWITCH_PRO: return 3;
    case Model::SWITCH2_PRO: return 6;
    case Model::JOYCON_LEFT: case Model::JOYCON_RIGHT: case Model::JOYCON_PAIR: return 4;
    default: return 1;
  }
}
inline const char* ModelName(Model model) {
  switch (model) {
    case Model::XBOX: return "Xbox 360";
    case Model::XBOX_ONE: return "Xbox One";
    case Model::XBOX_SERIES: return "Xbox Series";
    case Model::PS4: return "DualShock 4";
    case Model::PS5: return "DualSense";
    case Model::SWITCH_PRO: return "Switch Pro";
    case Model::SWITCH2_PRO: return "Switch 2 Pro";
    case Model::JOYCON_LEFT: return "Joy-Con (L)";
    case Model::JOYCON_RIGHT: return "Joy-Con (R)";
    case Model::JOYCON_PAIR: return "Joy-Con";
    default: return "Unknown controller";
  }
}
// Optional XInput 1.4 extension as used by SDL. Its VID/PID describe the
// actual exposed slot, not an instance serial and not a hidden virtual pad.
struct CapabilitiesEx {
  XINPUT_CAPABILITIES capabilities;
  WORD vendor, product, version, reserved;
  DWORD driver_data;
};
inline HardwareId ReadHardwareId(HMODULE xinput,DWORD index) {
  using Fn=DWORD(WINAPI*)(DWORD,DWORD,DWORD,CapabilitiesEx*);
  const auto read=xinput?reinterpret_cast<Fn>(GetProcAddress(xinput,MAKEINTRESOURCEA(108))):nullptr;
  CapabilitiesEx cap{};
  if(!read||read(1,index,0,&cap)!=ERROR_SUCCESS||!cap.vendor||!cap.product)return {};
  return {true,cap.vendor,cap.product,cap.version};
}
struct Record {
  HardwareId hardware;
  std::string instance;
  std::string root;
  bool physical = false;
};
inline std::string EncodeId(const APP_LOCAL_DEVICE_ID& value) {
  if(std::ranges::all_of(value.value,[](uint8_t byte){return byte==0;})) return {};
  constexpr char hex[]="0123456789abcdef";
  std::string key;
  key.reserve(sizeof(value.value)*2);
  for(auto byte:value.value){key+=hex[byte>>4];key+=hex[byte&15];}
  return key;
}
// GameInput v0, already in the Windows SDK/system. It does not expose a
// direct slot index. Only a one-to-one model observation with no ambiguous
// connected slot/device can associate its real application-local device ID.
class GameInputIdentity {
 public:
  void Start() {
    if(attempted_)return;
    attempted_=true;
    module_=LoadLibraryExW(L"GameInput.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
    using Create=HRESULT(WINAPI*)(IGameInput**);
    const auto create=module_?reinterpret_cast<Create>(GetProcAddress(module_,"GameInputCreate")):nullptr;
    if(!create||FAILED(create(&input_))||!input_)return;
    // Connection events after this enumeration refresh the cache. No
    // repeated device enumeration is performed during ordinary rendering.
    if(FAILED(input_->RegisterDeviceCallback(nullptr,GameInputKindGamepad,GameInputDeviceConnected,
        GameInputBlockingEnumeration,this,&DeviceChanged,&token_)))token_=0;
  }
  uint64_t Generation() const { return generation_.load(std::memory_order_acquire); }
  std::vector<Record> Snapshot() {
    std::lock_guard lock(mutex_);
    return token_?records_:std::vector<Record>{};
  }
  void Shutdown(bool terminating) {
    if(terminating)return;
    if(input_&&token_){
      input_->StopCallback(token_);
      input_->UnregisterCallback(token_,UINT64_MAX);
    }
    token_=0;
    if(input_){input_->Release();input_=nullptr;}
    if(module_){FreeLibrary(module_);module_=nullptr;}
    attempted_=false;
    std::lock_guard lock(mutex_); records_.clear(); generation_.fetch_add(1);
  }
 private:
  static void CALLBACK DeviceChanged(GameInputCallbackToken,void* context,IGameInputDevice* device,uint64_t,
      GameInputDeviceStatus current,GameInputDeviceStatus) {
    auto& self=*static_cast<GameInputIdentity*>(context);
    if(!device)return;
    const auto* info=device->GetDeviceInfo();
    if(!info)return;
    const auto instance=EncodeId(info->deviceId);
    if(instance.empty())return;
    std::lock_guard lock(self.mutex_);
    std::erase_if(self.records_,[&](const Record& record){return record.instance==instance;});
    if(current&GameInputDeviceConnected){
      const auto root=EncodeId(info->deviceRootId);
      self.records_.push_back({{info->vendorId!=0&&info->productId!=0,info->vendorId,info->productId,info->revisionNumber},
          instance,root.empty()?instance:root,info->deviceFamily!=GameInputFamilyVirtual&&info->deviceFamily!=GameInputFamilyAggregate});
    }
    self.generation_.fetch_add(1,std::memory_order_release);
  }
  bool attempted_=false;
  HMODULE module_=nullptr;
  IGameInput* input_=nullptr;
  GameInputCallbackToken token_=0;
  std::mutex mutex_;
  std::vector<Record> records_;
  std::atomic_uint64_t generation_{0};
};
inline GameInputIdentity provider;

// v4 has the real XInput user index and root identity in its public API.
// The small loader uses the private Nexus deployment first; the registry
// location and architecture-specific names are from Microsoft's MIT
// GameInput.cpp loader (4.1.327). The signed runtime forwards to a newer
// installed version itself. No process-wide DLL path or service changes.
namespace gi4 = GameInput::v4;
inline HMODULE LoadGameInput4(HMODULE addon) {
  wchar_t module[32768]{};
  const DWORD size=GetModuleFileNameW(addon,module,static_cast<DWORD>(std::size(module)));
  if(size&&size<std::size(module)){
    const auto private_dir=std::filesystem::path(module).parent_path()/L"NR-Nexus"/L"gameinput"/
#ifdef _WIN64
        L"x64";
#else
        L"x86";
#endif
    const auto path=private_dir/L"GameInputRedist.dll";
    if(auto image=LoadLibraryExW(path.c_str(),nullptr,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_SYSTEM32))
      return image;
  }
  // Follow the official loader's architecture-specific installed path.
  const auto installed=[]()->HMODULE {
    const auto advapi=LoadLibraryExW(L"advapi32.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
    if(!advapi)return nullptr;
    using RegGet=decltype(&RegGetValueW);
    const auto read=reinterpret_cast<RegGet>(GetProcAddress(advapi,"RegGetValueW"));
    constexpr wchar_t name[]=
#ifdef _WIN64
        L"RedistDir";
#else
        L"RedistDirX86";
#endif
    wchar_t directory[32768]{}; DWORD bytes=sizeof(directory);
    const auto ok=read&&read(HKEY_LOCAL_MACHINE,L"SOFTWARE\\Microsoft\\GameInput",name,
        RRF_RT_REG_SZ|RRF_SUBKEY_WOW6432KEY,nullptr,directory,&bytes)==ERROR_SUCCESS;
    FreeLibrary(advapi);
    if(!ok||!directory[0])return nullptr;
    const auto path=std::filesystem::path(directory)/L"GameInputRedist.dll";
    return LoadLibraryExW(path.c_str(),nullptr,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_SYSTEM32);
  };
#ifndef _WIN64
  if(auto image=installed())return image;
#endif
  if(auto image=LoadLibraryExW(L"GameInputRedist.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32))return image;
#ifdef _WIN64
  if(auto image=installed())return image;
#endif
  return nullptr;
}
inline constexpr uint32_t MapExtended(uint32_t gamepad,uint32_t system) {
  return ((gamepad & gi4::GameInputGamepadPaddleLeft1)?kPaddleLeft1:0u)
      | ((gamepad & gi4::GameInputGamepadPaddleLeft2)?kPaddleLeft2:0u)
      | ((gamepad & gi4::GameInputGamepadPaddleRight1)?kPaddleRight1:0u)
      | ((gamepad & gi4::GameInputGamepadPaddleRight2)?kPaddleRight2:0u)
      | ((system & gi4::GameInputSystemButtonGuide)?kSystemGuide:0u)
      | ((system & gi4::GameInputSystemButtonShare)?kSystemShare:0u)
      | ((gamepad & gi4::GameInputGamepadC)?kGamepadC:0u);
}
inline constexpr uint32_t SupportedExtended(const gi4::GameInputGamepadInfo& info,
    gi4::GameInputSystemButtons system) {
  // Share and View can be alternate names of one physical button (DS4).
  // The actual reported label is the evidence, not a device-wide ban.
  if(info.viewButtonLabel==gi4::GameInputLabelShare)
    system=static_cast<gi4::GameInputSystemButtons>(system&~gi4::GameInputSystemButtonShare);
  return MapExtended(info.supportedLayout,system);
}
struct DirectRecord {
  Record identity;
  DWORD slot=XUSER_INDEX_ANY;
  std::shared_ptr<gi4::IGameInputDevice> device;
  uint32_t extended=0;
};
class GameInput4Identity {
 public:
  bool Start(HMODULE addon) {
    if(attempted_)return token_!=0;
    attempted_=true;
    module_=LoadGameInput4(addon);
    using Initialize=HRESULT(STDAPICALLTYPE*)(REFIID,void**);
    const auto initialize=module_?reinterpret_cast<Initialize>(GetProcAddress(module_,"GameInputInitialize")):nullptr;
    if(!initialize||FAILED(initialize(gi4::IID_IGameInput,reinterpret_cast<void**>(&input_)))||!input_)return false;
    if(FAILED(input_->RegisterDeviceCallback(nullptr,gi4::GameInputKindGamepad,this,&DeviceChanged,&token_)))token_=0;
    return token_!=0;
  }
  bool Available() const { return token_!=0; }
  uint64_t Generation() const {return generation_.load(std::memory_order_acquire);}
  std::optional<DirectRecord> AtSlot(DWORD slot) {
    std::lock_guard lock(mutex_);
    if(const auto* record=FindSlot(slot))return *record;
    return std::nullopt;
  }
  uint32_t ReadExtended(DWORD slot) {
    if(!Available())return 0;
    std::shared_ptr<gi4::IGameInputDevice> device;
    uint32_t supported=0;
    {
      std::lock_guard lock(mutex_);
      if(const auto* record=FindSlot(slot);record&&record->extended){
        device=record->device; supported=record->extended;
      }
    }
    if(!device)return 0;
    gi4::IGameInputReading* reading=nullptr;
    if(FAILED(input_->GetCurrentReading(gi4::GameInputKindGamepad|gi4::GameInputKindSystemButton,device.get(),&reading))||!reading)
      return 0;
    gi4::GameInputGamepadState gamepad{};
    gi4::GameInputSystemButtons system=gi4::GameInputSystemButtonNone;
    reading->GetGamepadState(&gamepad);
    reading->GetSystemButtonState(&system);
    reading->Release();
    // Only independent named controls reported by this device participate.
    // Analog-to-digital translations and unknown extra indexes stay out.
    return MapExtended(gamepad.buttons,system)&supported;
  }
  uint32_t AvailableExtended(DWORD slot) {
    if(!Available())return 0;
    std::lock_guard lock(mutex_);
    if(const auto* record=FindSlot(slot))return record->extended;
    return 0;
  }
  void Shutdown(bool terminating) {
    if(terminating)return;
    if(input_&&token_)input_->UnregisterCallback(token_);
    token_=0;
    {std::lock_guard lock(mutex_);records_.clear();}
    if(input_){input_->Release();input_=nullptr;}
    if(module_){FreeLibrary(module_);module_=nullptr;}
    attempted_=false;generation_.fetch_add(1,std::memory_order_release);
  }
 private:
  const DirectRecord* FindSlot(DWORD slot) const {
    const DirectRecord* found=nullptr;
    bool ambiguous=false;
    for(const auto& record:records_){
      if(record.slot!=slot)continue;
      if(!found||(record.identity.physical&&!found->identity.physical)){
        found=&record;ambiguous=false;
      }else if(found->identity.physical==record.identity.physical&&found->identity.root!=record.identity.root)
        ambiguous=true;
    }
    return ambiguous?nullptr:found;
  }
  static void CALLBACK DeviceChanged(gi4::GameInputCallbackToken,void* context,gi4::GameInputDeviceEvent event,
      gi4::IGameInputDevice* device) {
    if(!device|| (event!=gi4::GameInputDeviceEventConnected&&event!=gi4::GameInputDeviceEventDisconnected
        &&event!=gi4::GameInputDeviceEventXInputIndexUpdated))return;
    auto& self=*static_cast<GameInput4Identity*>(context);
    APP_LOCAL_DEVICE_ID id{},root_id{};
    device->GetDeviceId(&id);device->GetDeviceRootId(&root_id);
    const auto instance=EncodeId(id);
    if(instance.empty())return;
    std::lock_guard lock(self.mutex_);
    std::erase_if(self.records_,[&](const DirectRecord& record){return record.identity.instance==instance;});
    if(event!=gi4::GameInputDeviceEventDisconnected){
      uint32_t slot=XUSER_INDEX_ANY;
      if(!device->GetXInputDeviceIndex(&slot)||slot>=XUSER_MAX_COUNT)slot=XUSER_INDEX_ANY;
      const auto family=device->GetDeviceFamily();
      const bool physical=family!=gi4::GameInputFamilyVirtual&&family!=gi4::GameInputFamilyAggregate;
      const auto root=EncodeId(root_id);
      const auto vendor=device->GetVendorId(),product=device->GetProductId();
      gi4::GameInputGamepadInfo info{};
      device->GetGamepadInfo(&info);
      const uint32_t extended=SupportedExtended(info,device->GetSupportedSystemButtons());
      device->AddRef();
      self.records_.push_back({{{vendor!=0&&product!=0,vendor,product,device->GetRevisionNumber()},
          instance,root.empty()?instance:root,physical},slot,
          std::shared_ptr<gi4::IGameInputDevice>(device,[](gi4::IGameInputDevice* owned){owned->Release();}),extended});
    }
    self.generation_.fetch_add(1,std::memory_order_release);
  }
  bool attempted_=false;
  HMODULE module_=nullptr;
  gi4::IGameInput* input_=nullptr;
  gi4::GameInputCallbackToken token_=0;
  std::mutex mutex_;
  std::vector<DirectRecord> records_;
  std::atomic_uint64_t generation_{0};
};
inline GameInput4Identity provider4;
inline void StartPreferred(HMODULE addon) {
  if(!provider4.Start(addon))provider.Start();
}
inline void Shutdown(bool terminating) {
  provider4.Shutdown(terminating);
  provider.Shutdown(terminating);
}

inline std::string UniqueInstance(const std::array<HardwareId,XUSER_MAX_COUNT>& slots,
    const std::array<bool,XUSER_MAX_COUNT>& connected,DWORD selected,const std::vector<Record>& records) {
  if(selected>=slots.size()||!connected[selected]||!slots[selected].valid)return {};
  const auto id=slots[selected];
  const auto matches=[&](HardwareId other){return other.valid&&other.vendor==id.vendor&&other.product==id.product;};
  for(size_t slot=0;slot<slots.size();++slot)if(slot!=selected&&connected[slot]&&(!slots[slot].valid||matches(slots[slot])))return {};
  std::string found;
  for(const auto& record:records)if(matches(record.hardware)){
    if(!record.physical||record.root.empty()||(!found.empty()&&found!=record.root))return {};
    found=record.root;
  }
  return found;
}
struct Preference { uint32_t style=0; int swap=-1; };
struct ActiveIdentity {
  DWORD slot=XUSER_INDEX_ANY;
  Model model=Model::UNKNOWN;
  std::string instance;
};
inline ActiveIdentity active;
inline std::array<HardwareId,XUSER_MAX_COUNT> slot_ids{};
inline std::array<Preference,XUSER_MAX_COUNT> session_preferences{};
inline std::atomic_uint32_t detected_style{1}, device_style{0};
inline std::atomic_int device_swap{-1};
inline uint64_t identity_generation=0;
inline void ApplyPreference(Preference preference) {
  device_style=preference.style<=6?preference.style:0;
  device_swap=preference.swap>=-1&&preference.swap<=1?preference.swap:-1;
}
inline bool Refresh(HMODULE xinput,const std::array<bool,XUSER_MAX_COUNT>& connected,DWORD selected,bool topology) {
  if(selected>=XUSER_MAX_COUNT||!connected[selected]){
    for(size_t i=0;i<connected.size();++i)if(!connected[i]){
      slot_ids[i]={};session_preferences[i]={};
    }
    if(active.slot==XUSER_INDEX_ANY)return false;
    active={}; detected_style=1; ApplyPreference({}); return true;
  }
  const bool direct=provider4.Available();
  if(!direct)provider.Start();
  const auto generation=direct?provider4.Generation():provider.Generation();
  if(!topology&&selected==active.slot&&generation==identity_generation)return false;
  identity_generation=generation;
  for(size_t i=0;i<slot_ids.size();++i){
    const auto next=connected[i]?ReadHardwareId(xinput,static_cast<DWORD>(i)):HardwareId{};
    if(!connected[i]||(slot_ids[i].valid&&next!=slot_ids[i]))session_preferences[i]={};
    slot_ids[i]=next;
  }
  ActiveIdentity next{selected,IdentifyModel(slot_ids[selected]),{}};
  if(direct){
    if(const auto record=provider4.AtSlot(selected);record&&record->identity.physical){
      if(record->identity.hardware.valid)next.model=IdentifyModel(record->identity.hardware);
      next.instance=record->identity.root;
    }
  }else next.instance=UniqueInstance(slot_ids,connected,selected,provider.Snapshot());
  const bool changed=active.slot!=next.slot||active.model!=next.model||active.instance!=next.instance;
  if(changed){
    active=next; detected_style=ModelStyle(active.model);
    ApplyPreference(active.instance.empty()?session_preferences[selected]:Preference{});
  }
  return changed;
}
inline void StoreSessionPreference(Preference preference) {
  if(active.slot<XUSER_MAX_COUNT&&active.instance.empty())session_preferences[active.slot]=preference;
  ApplyPreference(preference);
}
}  // namespace renodx::addons::dlss5::ui::controller::devices
