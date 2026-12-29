// SPDX-License-Identifier: MIT
// The same test image plays the add-on host and a controllable pipe peer.
#include "../presentmon_client.hpp"

#include <cstdio>
#include <cstdlib>
#include <cwchar>

namespace pm = renodx::addons::dlss5::presentmon;

int Peer(DWORD target) {
  const auto signal_name = L"Local\\NR-Nexus-PM-test-" + std::to_wstring(target);
  HANDLE stopped = OpenEventW(EVENT_MODIFY_STATE, FALSE, signal_name.c_str());
  LARGE_INTEGER f{}, t{};
  QueryPerformanceFrequency(&f);
  QueryPerformanceCounter(&t);
  if (!stopped) return 9;
  HANDLE unique = CreateMutexW(nullptr, FALSE, (signal_name + L"-owner").c_str());
  if (!unique || GetLastError() == ERROR_ALREADY_EXISTS) return 13;
  char mode[16]{};
  GetEnvironmentVariableA("NR_NEXUS_FIXTURE_SOURCE", mode, sizeof(mode));
  const bool power_mode=std::string_view(mode)=="power";
  if (std::string_view(mode) == "denied") {
    std::puts("NPM1 STATUS denied 5");
    std::fflush(stdout);
  } else {
    std::printf("NPM1 HELLO %llu %lu\nNPM1 STATUS ready 0\n", static_cast<uint64_t>(f.QuadPart), target);
    if(power_mode)std::puts("NPM1 HC 1");
    std::fflush(stdout);
    Sleep(270);
    QueryPerformanceCounter(&t);  // This generation's observations occur after subscribe.
    for (unsigned n = 0; n != 25; ++n) {
      const uint64_t stamp = t.QuadPart - (25-n)*(f.QuadPart/100);
      std::printf("NPM1 P 7 %llu S 1 19 1\n", stamp-2);
      std::printf("NPM1 D 7 %llu %llu U 0 0 O -1 -1 -1 0 0 0 %llu\n",stamp-2,stamp,stamp);
    }
    std::fflush(stdout);
  }
  DWORD available = 0;
  std::string pending;
  while (PeekNamedPipe(GetStdHandle(STD_INPUT_HANDLE), nullptr, 0, nullptr, &available, nullptr)) {
    if(power_mode&&available){
      char bytes[256]{};
      DWORD count=0;
      if(!ReadFile(GetStdHandle(STD_INPUT_HANDLE),bytes,(std::min)(available,static_cast<DWORD>(sizeof(bytes))),&count,nullptr))break;
      pending.append(bytes,count);
      for(;;){
        const auto end=pending.find('\n');if(end==pending.npos)break;
        const auto demand=pm::hardware::ParseRequest(std::string_view(pending).substr(0,end));
        if(demand&&demand->enabled){
          QueryPerformanceCounter(&t);
          pm::hardware::Sample sample{.revision=demand->revision,.luid=demand->luid,.qpc=static_cast<uint64_t>(t.QuadPart),
              .milliwatts=315000,.state=pm::hardware::State::CURRENT,.provider=pm::hardware::Provider::NVML,.scope=pm::hardware::Scope::BOARD};
          if(demand->luid==99){sample.milliwatts=0;}
          const auto line=pm::hardware::SampleLine(sample);
          std::fputs(line.c_str(),stdout);
          std::fflush(stdout);
        }
        pending.erase(0,end+1);
      }
    }
    Sleep(10);
  }
  Sleep(150);  // Emulate asynchronous ETW stop before releasing ownership.
  CloseHandle(unique);
  SetEvent(stopped);
  CloseHandle(stopped);
  return 0;
}

int wmain(int argc, wchar_t** argv) {
  if (argc == 2 && std::wstring_view(argv[1]) == L"--live-target") {
    pm::client::Attach(GetModuleHandleW(nullptr));
    pm::client::Target capture{.chain=1,.hwnd=1,.epoch=1};
    DWORD available = 0;
    while (PeekNamedPipe(GetStdHandle(STD_INPUT_HANDLE), nullptr, 0, nullptr, &available, nullptr)) {
      pm::client::Observe(capture);
      Sleep(20);
    }
    pm::client::Stop(true);
    for (unsigned i=0; i<400; ++i) {
      AcquireSRWLockShared(&pm::client::internal::state.lock);
      const bool running = pm::client::internal::state.running;
      ReleaseSRWLockShared(&pm::client::internal::state.lock);
      if (!running) return 0;
      Sleep(20);
    }
    return 20;
  }
  if (argc >= 3 && std::wcscmp(argv[1],L"--pid")==0) return Peer(std::wcstoul(argv[2],nullptr,10));
  const auto name = L"Local\\NR-Nexus-PM-test-" + std::to_wstring(GetCurrentProcessId());
  HANDLE stopped = CreateEventW(nullptr, FALSE, FALSE, name.c_str());
  pm::client::Attach(GetModuleHandleW(nullptr));
  pm::client::Target target{.chain=47,.hwnd=19,.epoch=1,.detailed=true};  // Proxy identity, not ETW's native address.
  const auto await = [&](const auto& condition) {
    for (unsigned n=0; n!=200; ++n) {
      const auto reading=pm::client::Observe(target);
      if (condition(reading.metrics)) return true;
      Sleep(10);
    }
    return false;
  };
  if (!await([](const auto& m) {return m.chain==7 && m.attributed && m.fresh && m.fps && *m.fps>99.9 && *m.fps<100.1 && !m.latest_complete_multiplier;})) return 2;
  const auto await_reading=[&](const auto& condition){
    for(unsigned n=0;n<200;++n){
      if(condition(pm::client::Observe(target)))return true;
      Sleep(10);
    }
    return false;
  };
  // An old peer has no hardware handshake; frame measurements remain live.
  target.board_power=true;target.adapter_luid=10;
  if(!await_reading([](const auto& r){return r.metrics.attributed&&r.metrics.fps&&
      r.board_power.state==pm::hardware::State::PROTOCOL_UNAVAILABLE;}))return 21;
  pm::client::Stop();
  if(WaitForSingleObject(stopped,1500)!=WAIT_OBJECT_0)return 22;
  SetEnvironmentVariableA("NR_NEXUS_FIXTURE_SOURCE","power");
  if(!await_reading([](const auto& r){return r.metrics.attributed&&r.metrics.fps&&
      pm::hardware::CurrentBoardPower(r.board_power)&&r.board_power.milliwatts==315000;}))return 23;
  const auto frame_revision=pm::client::internal::state.target_revision.load();
  target.adapter_luid=99;
  if(!await_reading([](const auto& r){return r.metrics.attributed&&r.metrics.fps&&
      pm::hardware::CurrentBoardPower(r.board_power)&&r.board_power.luid==99&&r.board_power.milliwatts==0;}))return 24;
  target.board_power=false;
  if(!await_reading([](const auto& r){return r.metrics.attributed&&r.metrics.fps&&
      r.board_power.state==pm::hardware::State::INACTIVE;}))return 25;
  if(pm::client::internal::state.target_revision.load()!=frame_revision)return 26;
  SetEnvironmentVariableA("NR_NEXUS_FIXTURE_SOURCE","denied");
  target.detailed = false;  // Change the subscribed providers without overlapping old/new loggers.
  if (!await([](const auto& m) {return m.state==pm::SourceState::DENIED && !m.fps;})) return 6;
  if (WaitForSingleObject(stopped,1500)!=WAIT_OBJECT_0) return 3;
  SetEnvironmentVariableA("NR_NEXUS_FIXTURE_SOURCE",nullptr);
  pm::client::Stop();
  target.chain = 7;
  if (!await([](const auto& m) {return m.chain==7 && m.attributed && m.fps;})) return 7;  // Exact native identity, new session.
  if (WaitForSingleObject(stopped,1500)!=WAIT_OBJECT_0) return 8;
  pm::client::Stop();
  SetEnvironmentVariableA("NR_NEXUS_FIXTURE_SOURCE","denied");
  if (!await([](const auto& m) {return m.state==pm::SourceState::DENIED && m.status_code==5 && !m.fps;})) return 4;
  pm::client::Stop(true);
  if (WaitForSingleObject(stopped,1500)!=WAIT_OBJECT_0) return 5;
  // The previous phase can already have signalled this auto-reset event. Join
  // final retirement before the harness releases the executable fixture.
  for (unsigned i=0;;++i) {
    AcquireSRWLockShared(&pm::client::internal::state.lock);
    const bool running=pm::client::internal::state.running;
    ReleaseSRWLockShared(&pm::client::internal::state.lock);
    if (!running) break;
    if (i==300) return 10;
    Sleep(10);
  }
  CloseHandle(stopped);
  std::puts("PRESENTMON_SESSION: scoped helper transport, measured FPS, denied state, repeat toggle, non-overlapping providers and EOF shutdowns passed.");
  return 0;
}
