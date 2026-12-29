/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once
#include "monitor_layout.hpp"
#include "../preset_store.hpp"
#include <windows.h>
#include <bcrypt.h>
#include <atomic>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

#pragma comment(lib, "bcrypt.lib")

namespace renodx::addons::dlss5::ui::monitor_layout {

// Same verified JSON transaction and per-user Interface directory used by
// other interface records. A file operation exists only for an explicit
// edit/selection or startup restoration of a previously selected layout.
enum class Job { LOAD, SAVE, SAVE_AS, ERASE };
struct Request {
  Job job=Job::LOAD;
  std::filesystem::path path;
  Layout layout;
  std::string id;
};
struct Result {
  Job job=Job::LOAD;
  Document document;
  std::string id;
  std::string error;
  bool ok=false;
};
inline std::string NewId() {
  unsigned char bytes[16]{};
  if(BCryptGenRandom(nullptr,bytes,static_cast<ULONG>(sizeof(bytes)),BCRYPT_USE_SYSTEM_PREFERRED_RNG)<0)return {};
  static constexpr char hex[]="0123456789abcdef";
  std::string id;id.reserve(sizeof(bytes)*2);
  for(const auto byte:bytes){id+=hex[byte>>4];id+=hex[byte&15];}
  return id;
}
inline Result Execute(Request request) {
  Result result{.job=request.job,.id=std::move(request.id)};
  try{
    if(request.path.empty()){result.error="Layout storage unavailable";return result;}
    std::vector<presets::internal::Handle> ancestors;
    if(!presets::internal::OpenDirectory(request.path.parent_path(),true,&ancestors,&result.error))return result;
    // A separate game may save its own named layout concurrently. Serialize
    // the document read/merge/verified rename, not the game or rendering.
    presets::internal::Handle lock;
    for(unsigned retry=0;retry<8;++retry){
      lock.value=CreateFileW((request.path.parent_path()/L"monitor-layouts.lock").c_str(),
          GENERIC_READ|GENERIC_WRITE,0,nullptr,OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
      if(lock.value!=INVALID_HANDLE_VALUE)break;
      if(GetLastError()!=ERROR_SHARING_VIOLATION)break;
      Sleep(20);
    }
    if(lock.value==INVALID_HANDLE_VALUE){result.error="Layout storage unavailable";return result;}
    const DWORD attributes=GetFileAttributesW(request.path.c_str());
    const bool exists=attributes!=INVALID_FILE_ATTRIBUTES;
    if(exists){
      if(!presets::ReadJsonFile(request.path,&result.document.raw,&result.error))return result;
      if(!result.document.Writable()){result.error="Layout storage unavailable";return result;}
    }else if(GetLastError()!=ERROR_FILE_NOT_FOUND){
      result.error="Layout storage unavailable";return result;
    }
    if(request.job==Job::LOAD){result.ok=true;return result;}
    std::optional<Document> next;
    if(request.job==Job::ERASE){next=result.document.Erase(result.id);}
    else{
      if(request.job==Job::SAVE_AS){
        request.layout.id=NewId();
        if(request.layout.id.empty()){result.error="Layout storage unavailable";return result;}
      }
      result.id=request.layout.id;
      next=result.document.Upsert(request.layout);
    }
    if(!next){result.error="Layout storage unavailable";return result;}
    if(!presets::WriteJsonFile(request.path,next->raw.dump(),exists,
        [&](const presets::Json& readback,std::string*){return readback==next->raw;},&result.error))return result;
    result.document=std::move(*next);
    result.ok=true;
  }catch(...){result.error="Layout storage unavailable";}
  return result;
}

class Storage {
 public:
  bool Busy() const noexcept {return busy_.load(std::memory_order_acquire);}
  bool Start(Request request) {
    if(Busy())return false;
    HMODULE module=nullptr;
    if(!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,reinterpret_cast<LPCWSTR>(Run),&module))return false;
    {
      std::scoped_lock guard(mutex_);
      if(busy_.load()||ready_.load()){FreeLibrary(module);return false;}
      request_=std::move(request);
      module_=module;busy_=true;
    }
    if(auto thread=CreateThread(nullptr,0,Run,this,0,nullptr)){
      CloseHandle(thread);return true;
    }
    busy_=false;FreeLibrary(module);return false;
  }
  std::optional<Result> Take() {
    if(!ready_.load(std::memory_order_acquire))return {};
    std::unique_lock guard(mutex_,std::try_to_lock);
    if(!guard.owns_lock()||!ready_.load())return {};
    ready_=false;
    return std::exchange(result_,Result{});
  }
 private:
  static DWORD WINAPI Run(void* context) {
    auto& self=*static_cast<Storage*>(context);
    HMODULE module;
    {
      Request request;
      {
        std::scoped_lock guard(self.mutex_);
        module=self.module_;
        request=std::move(self.request_);
      }
      auto result=Execute(std::move(request));
      {
        std::scoped_lock guard(self.mutex_);
        self.result_=std::move(result);
        self.ready_=true;
        self.busy_=false;
      }
    }
    FreeLibraryAndExitThread(module,0);
    return 0;
  }
  std::mutex mutex_;
  std::atomic<bool> busy_{false}, ready_{false};
  HMODULE module_=nullptr;
  Request request_;
  Result result_;
};
} // namespace renodx::addons::dlss5::ui::monitor_layout
