/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>

namespace renodx::addons::dlss5::presentmon::hardware {

// An optional extension to NPM1. The old frame protocol is untouched.
// Opt-in is carried only in the private collector's child environment.
inline constexpr wchar_t kProtocolVariable[] = L"NR_NEXUS_PRESENTMON_POWER";
inline constexpr std::string_view kCapability = "NPM1 HC 1";
inline constexpr uint64_t kSamplePeriodMs = 1000;
inline constexpr uint64_t kFreshPeriods = 3;

enum class State : uint8_t {
  INACTIVE = 0, WAITING = 1, CURRENT = 2, UNSUPPORTED = 3,
  FAILED = 4, STALE = 5, PROTOCOL_UNAVAILABLE = 6, ADAPTER_UNKNOWN = 7
};
enum class Provider : uint8_t { NONE = 0, NVML = 1, ADLX = 2, IGCL = 3 };
enum class Scope : uint8_t { UNKNOWN = 0, BOARD = 1, CHIP = 2, MODULE = 3 };
enum class Metric : uint8_t { BOARD_POWER = 1 };
enum class Unit : uint8_t { MILLIWATTS = 1 };

struct Request {
  uint64_t revision = 0, luid = 0;
  bool enabled = false;
  bool operator==(const Request&) const = default;
};

struct Sample {
  uint64_t revision = 0, luid = 0, qpc = 0, begin_qpc = 0, milliwatts = 0;
  State state = State::INACTIVE;
  Provider provider = Provider::NONE;
  Scope scope = Scope::UNKNOWN;
  // An actual device name from the collector's matching adapter. Fixed size
  // keeps publication cheap; hexadecimal on the wire prevents control text.
  std::array<char, 96> adapter_name{};
  bool operator==(const Sample&) const = default;
};

inline std::string_view ProviderName(Provider provider) noexcept {
  switch (provider) {
    case Provider::NVML: return "NVML";
    case Provider::ADLX: return "ADLX";
    case Provider::IGCL: return "IGCL";
    default: return {};
  }
}
inline bool CurrentBoardPower(const Sample& sample) noexcept {
  return sample.state == State::CURRENT && sample.scope == Scope::BOARD
      && sample.provider != Provider::NONE && sample.luid && sample.revision
      && sample.qpc && sample.begin_qpc <= sample.qpc;
}

namespace detail {
template <typename T>
bool Decimal(std::string_view value,T& result) noexcept {
  if (value.empty()) return false;
  const auto end=value.data()+value.size();
  const auto parsed=std::from_chars(value.data(),end,result);
  return parsed.ec==std::errc{} && parsed.ptr==end;
}

template <size_t N>
bool Fields(std::string_view line, std::array<std::string_view,N>& fields) noexcept {
  if (line.ends_with('\r')) line.remove_suffix(1);
  for (size_t i=0; i<N; ++i) {
    const auto separator=line.find(' ');
    if (i+1==N) {
      if (separator!=line.npos || line.empty()) return false;
      fields[i]=line;
      return true;
    }
    if (separator==0 || separator==line.npos) return false;
    fields[i]=line.substr(0,separator);
    line.remove_prefix(separator+1);
  }
  return false;
}

inline int FromHex(char ch) noexcept {
  if (ch>='0' && ch<='9') return ch-'0';
  if (ch>='A' && ch<='F') return ch-'A'+10;
  if (ch>='a' && ch<='f') return ch-'a'+10;
  return -1;
}
}  // namespace detail

inline std::string RequestLine(const Request& request) {
  char line[128]{};
  std::snprintf(line,sizeof(line),"NPM1 HQ %llu %llu %u\n",
      static_cast<unsigned long long>(request.revision),static_cast<unsigned long long>(request.luid),
      request.enabled?1u:0u);
  return line;
}

inline std::optional<Request> ParseRequest(std::string_view line) noexcept {
  if (!line.starts_with("NPM1 HQ ")) return {};
  line.remove_prefix(8);
  std::array<std::string_view,3> fields{};
  Request result;
  unsigned enabled=0;
  if (!detail::Fields(line,fields) || !detail::Decimal(fields[0],result.revision)
      || !detail::Decimal(fields[1],result.luid) || !detail::Decimal(fields[2],enabled)
      || !result.revision || enabled>1 || (enabled && !result.luid)) return {};
  result.enabled=enabled!=0;
  return result;
}

inline std::string SampleLine(const Sample& sample) {
  char numeric[256]{};
  std::snprintf(numeric,sizeof(numeric),"NPM1 H %u %llu %llu %llu %llu %u %u %u %u %llu ",
      unsigned(Metric::BOARD_POWER),static_cast<unsigned long long>(sample.revision),
      static_cast<unsigned long long>(sample.luid),static_cast<unsigned long long>(sample.qpc),
      static_cast<unsigned long long>(sample.begin_qpc),unsigned(sample.state),
      unsigned(sample.provider),unsigned(sample.scope),unsigned(Unit::MILLIWATTS),
      static_cast<unsigned long long>(sample.milliwatts));
  std::string line=numeric;
  static constexpr char hex[]="0123456789ABCDEF";
  for (size_t i=0;i+1<sample.adapter_name.size() && sample.adapter_name[i];++i) {
    const auto byte=static_cast<unsigned char>(sample.adapter_name[i]);
    line+=hex[byte>>4];
    line+=hex[byte&15];
  }
  if (line.back()==' ') line+='-';
  line+='\n';
  return line;
}

inline std::optional<Sample> ParseSample(std::string_view line) noexcept {
  if (!line.starts_with("NPM1 H ")) return {};
  line.remove_prefix(7);
  std::array<std::string_view,11> fields{};
  Sample result;
  unsigned metric=0,state=0,provider=0,scope=0,unit=0;
  if (!detail::Fields(line,fields) || !detail::Decimal(fields[0],metric)
      || metric!=unsigned(Metric::BOARD_POWER)
      || !detail::Decimal(fields[1],result.revision) || !detail::Decimal(fields[2],result.luid)
      || !detail::Decimal(fields[3],result.qpc) || !detail::Decimal(fields[4],result.begin_qpc)
      || !detail::Decimal(fields[5],state) || !detail::Decimal(fields[6],provider)
      || !detail::Decimal(fields[7],scope) || !detail::Decimal(fields[8],unit)
      || !detail::Decimal(fields[9],result.milliwatts) || unit!=unsigned(Unit::MILLIWATTS)
      || !result.revision || !result.luid || result.begin_qpc>result.qpc
      || state>unsigned(State::ADAPTER_UNKNOWN) || provider>unsigned(Provider::IGCL)
      || scope>unsigned(Scope::MODULE)) return {};
  result.state=static_cast<State>(state);
  result.provider=static_cast<Provider>(provider);
  result.scope=static_cast<Scope>(scope);
  if (result.state==State::CURRENT && (!result.qpc || result.provider==Provider::NONE)) return {};
  const auto name=fields[10];
  if (name!="-") {
    if (name.size()%2 || name.size()/2>=result.adapter_name.size()) return {};
    for (size_t i=0;i<name.size();i+=2) {
      const int hi=detail::FromHex(name[i]),lo=detail::FromHex(name[i+1]);
      if (hi<0 || lo<0) return {};
      const auto byte=static_cast<unsigned char>((hi<<4)|lo);
      if (byte<0x20 || byte==0x7f) return {};
      result.adapter_name[i/2]=static_cast<char>(byte);
    }
  }
  return result;
}

// The reader owns one power subscription. Hardware parse failures cannot
// invalidate the independent frame aggregator. A stale/other-card sample
// never becomes a current reading; true API-success zero remains zero.
class Subscription {
 public:
  void Retarget(Request request) noexcept {
    if (request==request_) return;
    request_=request;
    sample_={.revision=request.revision,.luid=request.luid,
             .state=request.enabled?State::WAITING:State::INACTIVE};
  }
  void ProtocolUnavailable() noexcept {
    if (request_.enabled && sample_.state==State::WAITING) sample_.state=State::PROTOCOL_UNAVAILABLE;
  }
  void TransportFailed() noexcept {
    if (request_.enabled) sample_.state=State::FAILED;
  }
  bool Submit(std::string_view line) noexcept {
    const auto sample=ParseSample(line);
    if (!sample) {
      if (request_.enabled) sample_.state=State::FAILED;
      return false;
    }
    if (!request_.enabled || sample->revision!=request_.revision || sample->luid!=request_.luid) return true;
    if (sample->qpc && sample_.qpc && sample->qpc<sample_.qpc) return true;
    sample_=*sample;
    return true;
  }
  Sample Read(uint64_t now,uint64_t frequency) const noexcept {
    auto result=sample_;
    if (result.state==State::CURRENT && (!frequency || now<result.qpc
        || now-result.qpc>frequency*kFreshPeriods)) result.state=State::STALE;
    return result;
  }
 private:
  Request request_{};
  Sample sample_{};
};

}  // namespace renodx::addons::dlss5::presentmon::hardware
