/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>

#include "../temporal/nvidia_streamline_unlock.hpp"

namespace nvidia_streamline_unlock_cases {

namespace unlock = renodx::addons::dlss5::temporal_backend::nvidia_unlock;
namespace detail = unlock::detail;

inline bool LoadImageLayout(const uint8_t* file, size_t file_size, std::vector<uint8_t>& image) {
  image.clear();
  if (!file || file_size < sizeof(IMAGE_DOS_HEADER)) return false;
  IMAGE_DOS_HEADER dos{};
  std::memcpy(&dos, file, sizeof(dos));
  if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0
      || static_cast<size_t>(dos.e_lfanew) + sizeof(IMAGE_NT_HEADERS64) > file_size) return false;
  IMAGE_NT_HEADERS64 nt{};
  std::memcpy(&nt, file + dos.e_lfanew, sizeof(nt));
  if (nt.Signature != IMAGE_NT_SIGNATURE || nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC
      || nt.FileHeader.NumberOfSections == 0 || nt.FileHeader.NumberOfSections > 96
      || nt.OptionalHeader.SizeOfImage < nt.OptionalHeader.SizeOfHeaders
      || nt.OptionalHeader.SizeOfHeaders > file_size) return false;
  const auto* sections = reinterpret_cast<const IMAGE_SECTION_HEADER*>(
      file + dos.e_lfanew + offsetof(IMAGE_NT_HEADERS64, OptionalHeader) + nt.FileHeader.SizeOfOptionalHeader);
  const size_t section_bytes = size_t{nt.FileHeader.NumberOfSections} * sizeof(IMAGE_SECTION_HEADER);
  if (reinterpret_cast<const uint8_t*>(sections + nt.FileHeader.NumberOfSections) > file + file_size
      || section_bytes > file_size - (reinterpret_cast<const uint8_t*>(sections) - file)) return false;
  image.assign(nt.OptionalHeader.SizeOfImage, 0);
  std::memcpy(image.data(), file, nt.OptionalHeader.SizeOfHeaders);
  for (uint32_t index = 0; index < nt.FileHeader.NumberOfSections; ++index) {
    const auto& section = sections[index];
    if (section.VirtualAddress > image.size() || section.SizeOfRawData > image.size() - section.VirtualAddress
        || section.PointerToRawData > file_size || section.SizeOfRawData > file_size - section.PointerToRawData) return false;
    if (section.SizeOfRawData != 0) {
      std::memcpy(image.data() + section.VirtualAddress, file + section.PointerToRawData, section.SizeOfRawData);
    }
  }
  const auto& reloc = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];
  if (reloc.VirtualAddress == 0) return false;
  if (reloc.VirtualAddress > image.size() || reloc.Size > image.size() - reloc.VirtualAddress) return false;
  const int64_t delta = static_cast<int64_t>(reinterpret_cast<uintptr_t>(image.data()))
                      - static_cast<int64_t>(nt.OptionalHeader.ImageBase);
  size_t offset = 0;
  while (offset + sizeof(IMAGE_BASE_RELOCATION) <= reloc.Size) {
    IMAGE_BASE_RELOCATION block{};
    std::memcpy(&block, image.data() + reloc.VirtualAddress + offset, sizeof(block));
    if (block.SizeOfBlock < sizeof(block) || block.SizeOfBlock > reloc.Size - offset
        || (block.SizeOfBlock & 1u) != 0) return false;
    const size_t count = (block.SizeOfBlock - sizeof(block)) / sizeof(uint16_t);
    for (size_t index = 0; index < count; ++index) {
      uint16_t entry = 0;
      std::memcpy(&entry, image.data() + reloc.VirtualAddress + offset + sizeof(block) + index * sizeof(entry), sizeof(entry));
      const uint32_t type = entry >> 12;
      if (type == IMAGE_REL_BASED_ABSOLUTE) continue;
      const uint64_t at = uint64_t{block.VirtualAddress} + (entry & 0xFFFu);
      if (type != IMAGE_REL_BASED_DIR64 || at + sizeof(uint64_t) > image.size()) return false;
      uint64_t value = 0;
      std::memcpy(&value, image.data() + at, sizeof(value));
      value = static_cast<uint64_t>(static_cast<int64_t>(value) + delta);
      std::memcpy(image.data() + at, &value, sizeof(value));
    }
    offset += block.SizeOfBlock;
  }
  return true;
}

// A copied layout keeps the absolute pointers of its source vector; rebase
// them so mutation copies exercise the same descriptor paths as loaded images.
inline bool RelocateImageLayout(std::vector<uint8_t>& image, const uint8_t* previous_base) {
  if (!previous_base || image.size() < sizeof(IMAGE_DOS_HEADER)) return false;
  IMAGE_DOS_HEADER dos{};
  std::memcpy(&dos, image.data(), sizeof(dos));
  if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0
      || static_cast<size_t>(dos.e_lfanew) + sizeof(IMAGE_NT_HEADERS64) > image.size()) return false;
  IMAGE_NT_HEADERS64 nt{};
  std::memcpy(&nt, image.data() + dos.e_lfanew, sizeof(nt));
  if (nt.Signature != IMAGE_NT_SIGNATURE || nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) return false;
  const auto& reloc = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];
  if (reloc.VirtualAddress > image.size() || reloc.Size > image.size() - reloc.VirtualAddress) return false;
  const int64_t delta = static_cast<int64_t>(reinterpret_cast<uintptr_t>(image.data()))
                      - static_cast<int64_t>(reinterpret_cast<uintptr_t>(previous_base));
  if (delta == 0) return true;
  size_t offset = 0;
  while (offset + sizeof(IMAGE_BASE_RELOCATION) <= reloc.Size) {
    IMAGE_BASE_RELOCATION block{};
    std::memcpy(&block, image.data() + reloc.VirtualAddress + offset, sizeof(block));
    if (block.SizeOfBlock < sizeof(block) || block.SizeOfBlock > reloc.Size - offset
        || (block.SizeOfBlock & 1u) != 0) return false;
    const size_t count = (block.SizeOfBlock - sizeof(block)) / sizeof(uint16_t);
    for (size_t index = 0; index < count; ++index) {
      uint16_t entry = 0;
      std::memcpy(&entry, image.data() + reloc.VirtualAddress + offset + sizeof(block) + index * sizeof(entry), sizeof(entry));
      const uint32_t type = entry >> 12;
      if (type == IMAGE_REL_BASED_ABSOLUTE) continue;
      const uint64_t at = uint64_t{block.VirtualAddress} + (entry & 0xFFFu);
      if (type != IMAGE_REL_BASED_DIR64 || at + sizeof(uint64_t) > image.size()) return false;
      uint64_t value = 0;
      std::memcpy(&value, image.data() + at, sizeof(value));
      value = static_cast<uint64_t>(static_cast<int64_t>(value) + delta);
      std::memcpy(image.data() + at, &value, sizeof(value));
    }
    offset += block.SizeOfBlock;
  }
  return true;
}

inline bool PeHeaderOffset(const std::vector<uint8_t>& image, uint32_t& nt_offset) {
  if (image.size() < sizeof(IMAGE_DOS_HEADER)) return false;
  IMAGE_DOS_HEADER dos{};
  std::memcpy(&dos, image.data(), sizeof(dos));
  if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0
      || static_cast<size_t>(dos.e_lfanew) + sizeof(IMAGE_NT_HEADERS64) > image.size()) return false;
  nt_offset = static_cast<uint32_t>(dos.e_lfanew);
  return true;
}

inline bool FirstExecutableSection(const std::vector<uint8_t>& image, uint32_t& rva, uint32_t& virtual_size) {
  uint32_t nt_offset = 0;
  if (!PeHeaderOffset(image, nt_offset)) return false;
  IMAGE_NT_HEADERS64 nt{};
  std::memcpy(&nt, image.data() + nt_offset, sizeof(nt));
  const size_t section_offset = size_t{nt_offset} + offsetof(IMAGE_NT_HEADERS64, OptionalHeader)
                              + nt.FileHeader.SizeOfOptionalHeader;
  if (section_offset > image.size()
      || size_t{nt.FileHeader.NumberOfSections} * sizeof(IMAGE_SECTION_HEADER) > image.size() - section_offset) {
    return false;
  }
  const auto* sections = reinterpret_cast<const IMAGE_SECTION_HEADER*>(image.data() + section_offset);
  for (uint32_t index = 0; index < nt.FileHeader.NumberOfSections; ++index) {
    const auto& section = sections[index];
    if ((section.Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0) continue;
    if (section.VirtualAddress >= image.size() || section.Misc.VirtualSize > image.size() - section.VirtualAddress) return false;
    rva = section.VirtualAddress;
    virtual_size = section.Misc.VirtualSize;
    return virtual_size != 0;
  }
  return false;
}

inline bool FlipAllAsciiPattern(std::vector<uint8_t>& image, const char* needle) {
  const size_t length = std::strlen(needle);
  bool found = false;
  for (size_t offset = 0; offset + length <= image.size(); ++offset) {
    if (std::memcmp(image.data() + offset, needle, length) != 0) continue;
    image[offset] = static_cast<uint8_t>(image[offset] ^ 0x01);
    found = true;
  }
  return found;
}

template <class Check>
void RunPolicy(Check&& check) {
  char digest[65]{};
  detail::Sha256Hex("", 0, digest);
  check(std::strcmp(digest, "E3B0C44298FC1C149AFBF4C8996FB92427AE41E4649B934CA495991B7852B855") == 0,
        "unlock SHA-256 empty vector");
  detail::Sha256Hex("abc", 3, digest);
  check(std::strcmp(digest, "BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD") == 0,
        "unlock SHA-256 abc vector");
  check(detail::Sha256Equals("abc", 3, "BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD")
            && !detail::Sha256Equals("abd", 3, "BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD"),
        "unlock SHA-256 upper-hex equality");

  using Device = detail::DeviceCapability;
  const std::array<Device, 1> ada{{{8, 9}}};
  const std::array<Device, 2> two_ada{{{8, 9}, {8, 9}}};
  const std::array<Device, 1> ampere{{{8, 6}}};
  const std::array<Device, 1> turing{{{7, 5}}};
  const std::array<Device, 1> blackwell{{{12, 0}}};
  const std::array<Device, 2> mixed{{{8, 9}, {12, 0}}};
  check(detail::AllDevicesAreAda(ada.data(), ada.size()) && detail::AllDevicesAreAda(two_ada.data(), two_ada.size()),
        "unlock arms on an Ada-only device list");
  check(!detail::AllDevicesAreAda(ampere.data(), ampere.size()) && !detail::AllDevicesAreAda(turing.data(), turing.size())
            && !detail::AllDevicesAreAda(blackwell.data(), blackwell.size())
            && !detail::AllDevicesAreAda(mixed.data(), mixed.size()),
        "unlock stays inactive on Ampere, Turing, Blackwell or mixed systems");
  check(!detail::AllDevicesAreAda(nullptr, 0), "an empty device list never arms the unlock");
  const std::array<Device, 2> ada_ampere{{{8, 9}, {8, 6}}};
  check(detail::ClassifyDeviceList(ada.data(), ada.size()) == detail::DeviceListClass::kAdaOnly
            && detail::ClassifyDeviceList(two_ada.data(), two_ada.size()) == detail::DeviceListClass::kAdaOnly
            && detail::ClassifyDeviceList(ampere.data(), ampere.size()) == detail::DeviceListClass::kNonAda
            && detail::ClassifyDeviceList(blackwell.data(), blackwell.size()) == detail::DeviceListClass::kNonAda
            && detail::ClassifyDeviceList(mixed.data(), mixed.size()) == detail::DeviceListClass::kMixedAda
            && detail::ClassifyDeviceList(ada_ampere.data(), ada_ampere.size()) == detail::DeviceListClass::kMixedAda
            && detail::ClassifyDeviceList(nullptr, 0) == detail::DeviceListClass::kEmpty,
        "platform detection distinguishes Ada-only, non-Ada, mixed and empty CUDA device lists");
  check(std::strcmp(detail::PlatformReasonName(detail::kReasonMixedAda), "mixed-ada-other") == 0
            && std::strcmp(detail::PlatformReasonName(detail::kReasonNonAda), "non-ada") == 0
            && std::strcmp(detail::PlatformReasonName(detail::kReasonUnavailable), "no-cuda-driver") == 0
            && std::strcmp(detail::PlatformReasonName(detail::kReasonActiveAdapterAda), "active-adapter-ada") == 0
            && std::strcmp(detail::PlatformReasonName(detail::kReasonActiveAdapterNonAda), "active-adapter-non-ada") == 0
            && std::strcmp(detail::PlatformReasonName(detail::kReasonActiveAdapterNoMatch), "active-adapter-no-cuda-match") == 0
            && std::strcmp(detail::PlatformReasonName(detail::kReasonActiveAdapterAmbiguous), "active-adapter-ambiguous") == 0
            && std::strcmp(detail::PlatformReasonName(detail::kReasonAdapterConflict), "adapter-conflict") == 0,
        "platform refusal reasons have stable log names");

  const auto adapter_luid = [](uint32_t low, int32_t high = 0) {
    LUID value{};
    value.LowPart = low;
    value.HighPart = high;
    return value;
  };
  const auto cuda_device = [](LUID value, int major, int minor, uint32_t nodes = 1, bool valid = true) {
    return detail::CudaDeviceInfo{.luid = value, .node_mask = nodes,
                                  .capability = detail::DeviceCapability{major, minor}, .luid_valid = valid};
  };
  const auto ada_luid = adapter_luid(0x1111);
  const auto blackwell_luid = adapter_luid(0x2222);
  const auto missing_luid = adapter_luid(0x3333);
  const std::array mixed_cuda{
      cuda_device(ada_luid, 8, 9), cuda_device(blackwell_luid, 12, 0)};
  {
    const auto ada_resolution = detail::ResolveActiveAdapter(ada_luid, mixed_cuda.data(), mixed_cuda.size());
    check(ada_resolution.kind == detail::ActiveAdapterKind::kAda && ada_resolution.matches == 1
              && ada_resolution.capability.major == 8 && ada_resolution.capability.minor == 9,
          "active adapter LUID selects its Ada CUDA device on a mixed RTX 40 + RTX 50 system");
    const auto blackwell_resolution = detail::ResolveActiveAdapter(blackwell_luid, mixed_cuda.data(), mixed_cuda.size());
    check(blackwell_resolution.kind == detail::ActiveAdapterKind::kNonAda && blackwell_resolution.matches == 1
              && blackwell_resolution.capability.major == 12 && blackwell_resolution.capability.minor == 0,
          "active Blackwell adapter stays non-Ada on a mixed RTX 40 + RTX 50 system");
    const auto missing = detail::ResolveActiveAdapter(missing_luid, mixed_cuda.data(), mixed_cuda.size());
    check(missing.kind == detail::ActiveAdapterKind::kNoMatch && missing.matches == 0,
          "an installed Ada GPU does not arm an adapter with another LUID");
    check(detail::ResolveActiveAdapter(LUID{}, mixed_cuda.data(), mixed_cuda.size()).kind
              == detail::ActiveAdapterKind::kInvalidLuid,
          "a zero adapter LUID is rejected");
    const std::array duplicate{cuda_device(ada_luid, 8, 9), cuda_device(ada_luid, 8, 9)};
    check(detail::ResolveActiveAdapter(ada_luid, duplicate.data(), duplicate.size()).kind
              == detail::ActiveAdapterKind::kAmbiguous,
          "a LUID reported by two CUDA devices fails closed");
    const std::array multi_node{cuda_device(ada_luid, 8, 9, 3)};
    check(detail::ResolveActiveAdapter(ada_luid, multi_node.data(), multi_node.size()).kind
              == detail::ActiveAdapterKind::kAmbiguous,
          "a multi-node CUDA device fails closed");
    const std::array unknown_luid{cuda_device(ada_luid, 8, 9, 1, false)};
    check(detail::ResolveActiveAdapter(ada_luid, unknown_luid.data(), unknown_luid.size()).kind
              == detail::ActiveAdapterKind::kUnavailable,
          "an unread CUDA LUID keeps the legacy decision instead of guessing");
  }
  {
    const auto resolution = [](detail::ActiveAdapterKind kind, int major = 0, int minor = 0) {
      detail::ActiveAdapterResolution value{};
      value.kind = kind;
      value.capability = detail::DeviceCapability{major, minor};
      return value;
    };
    detail::PlatformState mixed_state{};
    detail::ApplyLegacyPlatform(mixed_state, false, detail::kReasonMixedAda);
    check(mixed_state.resolved && !mixed_state.ada && mixed_state.source == detail::kSourceLegacy,
          "legacy mixed CUDA list starts inactive before a device is observed");
    detail::ApplyAdapterObservation(mixed_state, ada_luid, resolution(detail::ActiveAdapterKind::kAda, 8, 9));
    check(mixed_state.resolved && mixed_state.ada && mixed_state.source == detail::kSourceAdapter
              && mixed_state.reason == detail::kReasonActiveAdapterAda && mixed_state.active_known
              && mixed_state.active.major == 8 && mixed_state.active.minor == 9,
          "an observed Ada adapter arms a mixed RTX 40 + RTX 50 system");
    detail::ApplyAdapterObservation(mixed_state, blackwell_luid, resolution(detail::ActiveAdapterKind::kNonAda, 12, 0));
    check(mixed_state.conflict && !mixed_state.ada
              && mixed_state.reason == detail::kReasonAdapterConflict,
          "a later contradictory adapter before patching fails closed");

    detail::PlatformState blackwell_state{};
    detail::ApplyLegacyPlatform(blackwell_state, false, detail::kReasonMixedAda);
    detail::ApplyAdapterObservation(blackwell_state, blackwell_luid,
        resolution(detail::ActiveAdapterKind::kNonAda, 12, 0));
    check(blackwell_state.resolved && !blackwell_state.ada && !blackwell_state.conflict
              && blackwell_state.reason == detail::kReasonActiveAdapterNonAda && blackwell_state.active_known
              && blackwell_state.active.major == 12 && blackwell_state.active.minor == 0,
          "an observed Blackwell adapter leaves RTX 50 native behavior untouched");

    detail::PlatformState missing_state{};
    detail::ApplyLegacyPlatform(missing_state, false, detail::kReasonMixedAda);
    detail::ApplyAdapterObservation(missing_state, missing_luid, resolution(detail::ActiveAdapterKind::kNoMatch));
    check(missing_state.resolved && !missing_state.ada && !missing_state.adapter_latched
              && missing_state.reason == detail::kReasonActiveAdapterNoMatch,
          "an adapter with no matching CUDA device stays inactive without locking the selection");
    detail::ApplyAdapterObservation(missing_state, ada_luid, resolution(detail::ActiveAdapterKind::kAda, 8, 9));
    check(missing_state.ada && !missing_state.conflict && missing_state.adapter_latched
              && missing_state.reason == detail::kReasonActiveAdapterAda,
          "an unmatched adapter does not block a later Ada CUDA match");

    detail::PlatformState hybrid_legacy{};
    detail::ApplyLegacyPlatform(hybrid_legacy, true, detail::kReasonAdaOnly);
    detail::ApplyAdapterObservation(hybrid_legacy, missing_luid, resolution(detail::ActiveAdapterKind::kNoMatch));
    check(!hybrid_legacy.ada && !hybrid_legacy.conflict && !hybrid_legacy.adapter_latched
              && hybrid_legacy.reason == detail::kReasonActiveAdapterNoMatch,
          "an unmatched active adapter withdraws an unpatched legacy Ada decision");
    detail::ApplyAdapterObservation(hybrid_legacy, ada_luid, resolution(detail::ActiveAdapterKind::kAda, 8, 9));
    check(hybrid_legacy.ada && !hybrid_legacy.conflict && hybrid_legacy.adapter_latched,
          "a later Ada device after an unmatched helper device arms the unlock");

    detail::PlatformState ambiguous_state{};
    detail::ApplyLegacyPlatform(ambiguous_state, false, detail::kReasonMixedAda);
    detail::ApplyAdapterObservation(ambiguous_state, missing_luid, resolution(detail::ActiveAdapterKind::kAmbiguous));
    check(ambiguous_state.resolved && !ambiguous_state.ada && !ambiguous_state.adapter_latched
              && ambiguous_state.reason == detail::kReasonActiveAdapterAmbiguous,
          "an ambiguous CUDA match fails closed without locking a later distinct adapter");

    detail::PlatformState patched_hybrid{};
    detail::ApplyLegacyPlatform(patched_hybrid, true, detail::kReasonAdaOnly);
    patched_hybrid.patched = true;
    detail::ApplyAdapterObservation(patched_hybrid, missing_luid, resolution(detail::ActiveAdapterKind::kNoMatch));
    check(patched_hybrid.ada && !patched_hybrid.conflict && !patched_hybrid.adapter_latched,
          "an already patched legacy decision is not withdrawn by an unmatched adapter");

    detail::PlatformState unpatched_legacy{};
    detail::ApplyLegacyPlatform(unpatched_legacy, true, detail::kReasonAdaOnly);
    detail::ApplyAdapterObservation(unpatched_legacy, blackwell_luid,
        resolution(detail::ActiveAdapterKind::kNonAda, 12, 0));
    check(unpatched_legacy.resolved && !unpatched_legacy.ada
              && unpatched_legacy.reason == detail::kReasonActiveAdapterNonAda,
          "an authoritative non-Ada adapter overrides an unpatched legacy Ada decision");

    detail::PlatformState patched_legacy{};
    detail::ApplyLegacyPlatform(patched_legacy, true, detail::kReasonAdaOnly);
    patched_legacy.patched = true;
    detail::ApplyAdapterObservation(patched_legacy, blackwell_luid,
        resolution(detail::ActiveAdapterKind::kNonAda, 12, 0));
    check(patched_legacy.ada && patched_legacy.conflict,
          "a contradiction after patching stops further patches without claiming a rollback");

    detail::PlatformState patched_ada{};
    detail::ApplyLegacyPlatform(patched_ada, false, detail::kReasonMixedAda);
    detail::ApplyAdapterObservation(patched_ada, ada_luid, resolution(detail::ActiveAdapterKind::kAda, 8, 9));
    patched_ada.patched = true;
    detail::ApplyAdapterObservation(patched_ada, blackwell_luid, detail::ActiveAdapterResolution{});
    check(patched_ada.ada && patched_ada.conflict,
          "a second adapter after an Ada patch is recorded as a conflict");

    detail::PlatformState conflicting_other{};
    detail::ApplyLegacyPlatform(conflicting_other, false, detail::kReasonMixedAda);
    detail::ApplyAdapterObservation(conflicting_other, blackwell_luid,
        resolution(detail::ActiveAdapterKind::kNonAda, 12, 0));
    detail::ApplyAdapterObservation(conflicting_other, ada_luid, detail::ActiveAdapterResolution{});
    check(conflicting_other.resolved && !conflicting_other.ada && conflicting_other.conflict
              && conflicting_other.reason == detail::kReasonAdapterConflict,
          "a second adapter cannot replace a non-Ada first observation");
  }

  check(detail::AllDevicesAreAmpere(ampere.data(), ampere.size())
            && detail::AllDevicesAreTuring(turing.data(), turing.size())
            && detail::AllDevicesArePreAda(ampere.data(), ampere.size())
            && detail::AllDevicesArePreAda(turing.data(), turing.size())
            && !detail::AllDevicesAreAmpere(turing.data(), turing.size())
            && !detail::AllDevicesAreTuring(ampere.data(), ampere.size())
            && !detail::AllDevicesArePreAda(ada.data(), ada.size())
            && !detail::AllDevicesArePreAda(nullptr, 0),
        "pre-Ada device families are classified independently from Ada");
  {
    const auto pre_ampere_luid = adapter_luid(0x4444);
    const auto pre_turing_luid = adapter_luid(0x5555);
    const std::array pre_ada_cuda{
        cuda_device(pre_ampere_luid, 8, 6), cuda_device(pre_turing_luid, 7, 5),
        cuda_device(blackwell_luid, 12, 0)};
    const auto amp = detail::ResolveActiveAdapter(pre_ampere_luid, pre_ada_cuda.data(), pre_ada_cuda.size());
    const auto tur = detail::ResolveActiveAdapter(pre_turing_luid, pre_ada_cuda.data(), pre_ada_cuda.size());
    const auto bw = detail::ResolveActiveAdapter(blackwell_luid, pre_ada_cuda.data(), pre_ada_cuda.size());
    check(amp.kind == detail::ActiveAdapterKind::kAmpere && amp.capability.major == 8 && amp.capability.minor == 6
              && tur.kind == detail::ActiveAdapterKind::kTuring && tur.capability.major == 7
              && tur.capability.minor == 5 && bw.kind == detail::ActiveAdapterKind::kNonAda,
          "active LUID resolves Ampere and Turing devices independently on a mixed system");
    check(std::strcmp(detail::PlatformReasonName(detail::kReasonAmpereOnly), "ampere-only") == 0
              && std::strcmp(detail::PlatformReasonName(detail::kReasonTuringOnly), "turing-only") == 0
              && std::strcmp(detail::PlatformReasonName(detail::kReasonMixedPreAda), "mixed-pre-ada-family") == 0
              && std::strcmp(detail::PlatformReasonName(detail::kReasonActiveAdapterAmpere),
                              "active-adapter-ampere") == 0
              && std::strcmp(detail::PlatformReasonName(detail::kReasonActiveAdapterTuring),
                              "active-adapter-turing") == 0,
          "pre-Ada platform reasons have stable log names");

    detail::PlatformState pre_state{};
    detail::ApplyLegacyPlatform(pre_state, false, detail::kReasonAmpereOnly, detail::kTargetSmAmpere);
    check(pre_state.resolved && !pre_state.ada && pre_state.pre_ada_sm == detail::kTargetSmAmpere
              && detail::StateTargetSm(pre_state) == detail::kTargetSmAmpere
              && pre_state.reason == detail::kReasonAmpereOnly,
          "legacy pre-Ada fallback arms one Ampere family before a device is observed");
    detail::ActiveAdapterResolution tur_resolution{};
    tur_resolution.kind = detail::ActiveAdapterKind::kTuring;
    tur_resolution.capability = detail::DeviceCapability{7, 5};
    tur_resolution.matches = 1;
    detail::ApplyAdapterObservation(pre_state, pre_turing_luid, tur_resolution);
    check(pre_state.resolved && !pre_state.ada && pre_state.pre_ada_sm == detail::kTargetSmTuring
              && pre_state.reason == detail::kReasonActiveAdapterTuring && pre_state.active_known
              && pre_state.active.major == 7 && pre_state.active.minor == 5,
          "an observed Turing adapter selects the sm_75 target and overrides an unarmed legacy choice");
    detail::ApplyAdapterObservation(pre_state, ada_luid, detail::ActiveAdapterResolution{});
    check(pre_state.conflict && !detail::StateTargetActive(pre_state)
              && pre_state.reason == detail::kReasonAdapterConflict,
          "a contradictory adapter after an unpatched pre-Ada selection fails closed");

    detail::PlatformState mixed_pre_ada{};
    detail::ApplyLegacyPlatform(mixed_pre_ada, false, detail::kReasonMixedPreAda, 0);
    check(mixed_pre_ada.resolved && !detail::StateTargetActive(mixed_pre_ada)
              && mixed_pre_ada.reason == detail::kReasonMixedPreAda,
          "a mixed Turing + Ampere device list does not arm one process-wide target");
  }
  {
    const std::array<uint8_t, 24> requirement_record{
        0xC7, 0x44, 0x24, 0x10, 0x0B, 0x00, 0x00, 0x00,
        0xC7, 0x44, 0x24, 0x14, 0x90, 0x01, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    check(detail::FindRequirementsArchitectureImm(requirement_record.data(), requirement_record.size()) == 12,
          "pre-Ada provider requirements record resolves the Ada minimum immediate");
    auto ambiguous = requirement_record;
    ambiguous[0] = 0x00;
    check(detail::FindRequirementsArchitectureImm(ambiguous.data(), ambiguous.size()) == SIZE_MAX,
          "requirements record without the frame-generation feature store is rejected");
  }

  const auto path_contains = [](const wchar_t* path, const wchar_t* needle) {
    return detail::NameContains(path, std::wcslen(path), needle);
  };
  check(path_contains(L"C:\\game\\nvngx_DLSSG.dll", L"nvngx_dlssg")
            && detail::IsProviderPath(L"C:\\ProgramData\\NVIDIA\\NGX\\models\\dlssg\\versions\\1\\files\\abc.bin",
                                      std::wcslen(L"C:\\ProgramData\\NVIDIA\\NGX\\models\\dlssg\\versions\\1\\files\\abc.bin"))
            && detail::IsPluginPath(L"C:\\game\\sl.dlss_g.dll", std::wcslen(L"C:\\game\\sl.dlss_g.dll"))
            && detail::IsPluginPath(L"C:\\ProgramData\\NVIDIA\\NGX\\models\\sl_dlss_g_0\\versions\\1\\files\\x.dll",
                                    std::wcslen(L"C:\\ProgramData\\NVIDIA\\NGX\\models\\sl_dlss_g_0\\versions\\1\\files\\x.dll"))
            && !detail::IsProviderPath(L"C:\\game\\sl.dlss_g.dll", std::wcslen(L"C:\\game\\sl.dlss_g.dll"))
            && !detail::IsPluginPath(L"C:\\game\\nvngx_dlssg.dll", std::wcslen(L"C:\\game\\nvngx_dlssg.dll")),
        "unlock module path markers distinguish provider, plugin and OTA names");

  const uint8_t bad_lz4[] = {0xF0};
  std::array<uint8_t, 16> destination{};
  check(!detail::DecompressNvidiaLz(bad_lz4, sizeof(bad_lz4), destination.data(), destination.size()),
        "malformed LZ4 payload is rejected");
  const uint8_t bad_image[16]{};
  detail::ParsedImage parsed{};
  check(!detail::ParseImage(bad_image, sizeof(bad_image), parsed), "non-PE buffer is rejected");

  uint8_t scratch[detail::kSm89RawBytes]{};
  uint8_t output[detail::kOutputFatbinBytes]{};
  uint32_t output_size = 0;
  check(!detail::BuildTemporalFatbin(bad_image, scratch, sizeof(scratch), output, sizeof(output), output_size)
            && output_size == 0,
        "temporal rebuild refuses an unrelated source buffer");
  check(detail::kProviderProfiles[2].temporal == &detail::kTemporal3109
            && detail::kProviderProfiles[3].temporal == &detail::kTemporalLegacy
            && detail::kTemporalLegacy.output_fatbin_bytes == 127200u,
        "temporal profile table pairs 310.9 and legacy payloads");
}

template <class Check>
void RunExactProviderBinaries(Check&& check, const uint8_t* file, size_t file_size,
                              size_t profile_index, uint32_t expected_last_field) {
  const auto& profile = detail::kProviderProfiles[profile_index];
  char message[192]{};
  const auto expect = [&](bool condition, const char* suffix) {
    std::snprintf(message, sizeof(message), "%s: %s", profile.name, suffix);
    check(condition, message);
  };
  expect(detail::Sha256Equals(file, file_size, profile.sha256), "file identity matches the exact profile");
  std::vector<uint8_t> image;
  expect(LoadImageLayout(file, file_size, image), "file maps to a PE image layout");
  if (image.empty()) return;
  detail::ParsedImage parsed{};
  expect(detail::ParseImage(image.data(), image.size(), parsed), "mapped provider image parses");
  uint64_t code_hash = 0;
  expect(detail::ExecutableCodeHash(parsed, code_hash) && code_hash == profile.code_hash,
         "mapped executable code hash matches the profile");
  detail::ProviderPlan plan{};
  const bool inspected = detail::InspectProviderImage(parsed, plan);
  bool has_last_field = false;
  for (uint32_t index = 0; index < plan.fatbin_field_count; ++index) {
    if (plan.fatbin_fields[index] == expected_last_field) has_last_field = true;
  }
  expect(inspected && plan.profile == &profile && plan.temporal == profile.temporal
             && plan.arch1_rva == profile.arch1_rva && plan.arch2_rva == profile.arch2_rva
             && plan.gate_rva == profile.gate_rva && plan.gate_target_rva == profile.gate_target_rva
             && plan.fatbin_rva == profile.fatbin_rva && plan.fatbin_field_count == 8 && has_last_field
             && plan.code_hash == profile.code_hash,
         "patch plan resolves profiles gates and all eight temporal descriptors");
  detail::ProviderPlan pre_ada_plan{};
  expect(detail::InspectPreAdaProviderImage(parsed, pre_ada_plan)
             && pre_ada_plan.profile == &profile && pre_ada_plan.arch1_rva == profile.arch1_rva
             && pre_ada_plan.arch2_rva == profile.arch2_rva && pre_ada_plan.gate_rva == profile.gate_rva
             && pre_ada_plan.gate_target_rva == profile.gate_target_rva
             && pre_ada_plan.code_hash == profile.code_hash,
         "pre-Ada inspection binds the same export identity and gate sites without the Ada temporal digest");

  std::vector<uint8_t> scratch(detail::kSm89RawBytes);
  std::vector<uint8_t> output(detail::kOutputFatbinBytes);
  uint32_t output_size = 0;
  bool rebuilt_ok = false;
  if (inspected && plan.temporal != nullptr) {
    const uint8_t* source = image.data() + profile.fatbin_rva;
    const bool rebuilt = detail::BuildTemporalFatbin(source, scratch.data(), scratch.size(),
        output.data(), output.size(), output_size, *plan.temporal);
    rebuilt_ok = rebuilt && output_size == profile.temporal->output_fatbin_bytes
        && detail::Sha256Equals(output.data(), output_size, profile.temporal->output_fatbin_sha256);
    const auto& other = plan.temporal == &detail::kTemporal3109 ? detail::kTemporalLegacy : detail::kTemporal3109;
    uint32_t wrong_size = 1;
    const bool wrong_accepted = detail::BuildTemporalFatbin(source, scratch.data(), scratch.size(),
        output.data(), output.size(), wrong_size, other);
    expect(!wrong_accepted && wrong_size == 0, "wrong temporal profile rejects this fatbin");
  }
  expect(rebuilt_ok, "temporal rebuild reproduces the profile output digest");

  const auto rejects = [&](const auto& mutate, const char* suffix) {
    auto copy = image;
    const bool rebased = RelocateImageLayout(copy, image.data());
    mutate(copy);
    detail::ParsedImage tampered{};
    detail::ProviderPlan rejected{};
    expect(rebased && detail::ParseImage(copy.data(), copy.size(), tampered)
               && !detail::InspectProviderImage(tampered, rejected), suffix);
  };
  rejects([&](auto& bytes) { bytes[profile.arch1_rva + 2] = 0x91; },
          "changed first architecture compare is rejected");
  rejects([&](auto& bytes) { bytes[profile.arch2_rva + 1] = 0x91; },
          "changed second architecture compare is rejected");
  rejects([&](auto& bytes) { bytes[profile.gate_rva + 2] = 0x90; },
          "changed count-validator branch is rejected");
  rejects([&](auto& bytes) { bytes[profile.gate_target_rva] = 0x42; },
          "changed count-validator target is rejected");
  rejects([&](auto& bytes) { bytes[profile.fatbin_rva + 1024] ^= 0x55; },
          "changed temporal fatbin payload is rejected");
  if (plan.fatbin_field_count == 8) {
    rejects([&](auto& bytes) {
      const uint64_t zero = 0;
      std::memcpy(bytes.data() + plan.fatbin_fields[0] - 8, &zero, sizeof(zero));
    }, "changed temporal descriptor name is rejected");
    rejects([&](auto& bytes) {
      if (!FlipAllAsciiPattern(bytes, "NVSDK_NGX_D3D12_PopulateDeviceParameters_Impl")) bytes[0] ^= 0x01;
    }, "changed provider export identity is rejected");
  } else {
    expect(false, "temporal descriptor fields are available for mutation checks");
  }

  auto structural = image;
  bool structural_ok = RelocateImageLayout(structural, image.data());
  uint32_t nt_offset = 0, exec_rva = 0, exec_size = 0;
  structural_ok = structural_ok && PeHeaderOffset(structural, nt_offset)
      && FirstExecutableSection(structural, exec_rva, exec_size);
  if (structural_ok) {
    structural[nt_offset + 8] ^= 0x01;
    structural[exec_rva] ^= 0x01;
  }
  detail::ParsedImage structural_parsed{};
  detail::ProviderPlan structural_plan{};
  uint64_t structural_hash = 0;
  const bool structural_inspected = structural_ok
      && detail::ParseImage(structural.data(), structural.size(), structural_parsed)
      && detail::InspectProviderImage(structural_parsed, structural_plan);
  bool structural_last_field = false;
  if (structural_inspected) {
    for (uint32_t index = 0; index < structural_plan.fatbin_field_count; ++index) {
      if (structural_plan.fatbin_fields[index] == expected_last_field) structural_last_field = true;
    }
    detail::ExecutableCodeHash(structural_parsed, structural_hash);
  }
  expect(structural_inspected && structural_plan.profile == nullptr
             && structural_plan.temporal == profile.temporal
             && structural_plan.arch1_rva == profile.arch1_rva
             && structural_plan.arch2_rva == profile.arch2_rva
             && structural_plan.gate_rva == profile.gate_rva
             && structural_plan.gate_target_rva == profile.gate_target_rva
             && structural_plan.fatbin_rva == profile.fatbin_rva
             && structural_plan.fatbin_field_count == 8 && structural_last_field
             && structural_hash != profile.code_hash,
         "non-structural identity change uses the structural provider contract");
}

template <class Check>
void RunPluginStructuralVariants(Check&& check, const std::vector<uint8_t>& image,
                                 const detail::PluginPlan& plan) {
  if (plan.ceiling_rva == 0) return;
  const auto inspect_mutated = [&](const auto& mutate, detail::PluginPlan& result) {
    auto copy = image;
    const bool rebased = RelocateImageLayout(copy, image.data());
    mutate(copy);
    detail::ParsedImage parsed{};
    result = {};
    return rebased && detail::ParseImage(copy.data(), copy.size(), parsed)
        && detail::InspectPluginImage(parsed, result);
  };
  detail::PluginPlan plan3{};
  const bool accepted3 = inspect_mutated([&](auto& bytes) {
    bytes[plan.ceiling_rva + 1] = 0x03;
  }, plan3);
  check(accepted3 && plan3.profile == nullptr && plan3.ceiling_rva == plan.ceiling_rva
            && plan3.compiled_maximum == 3,
        "compiled bound 3 plugin uses the structural ceiling contract without raising the bound");
  detail::PluginPlan plan1{};
  const bool accepted1 = inspect_mutated([&](auto& bytes) {
    bytes[plan.ceiling_rva + 1] = 0x01;
  }, plan1);
  check(!accepted1, "compiled bound 1 plugin is left unpatched");
  detail::PluginPlan missing_export{};
  const bool accepted_missing_export = inspect_mutated([&](auto& bytes) {
    uint32_t nt_offset = 0;
    if (PeHeaderOffset(bytes, nt_offset)) bytes[nt_offset + 8] ^= 0x01;
    if (!FlipAllAsciiPattern(bytes, "slGetPluginFunction")) bytes[0] ^= 0x01;
  }, missing_export);
  check(!accepted_missing_export, "structural plugin without the Streamline plugin export is rejected");
}

template <class Check>
void RunExactPluginBinaries(Check&& check, const uint8_t* file, size_t file_size, size_t profile_index) {
  const auto& profile = detail::kPluginProfiles[profile_index];
  char message[192]{};
  const auto expect = [&](bool condition, const char* suffix) {
    std::snprintf(message, sizeof(message), "%s: %s", profile.name, suffix);
    check(condition, message);
  };
  expect(detail::Sha256Equals(file, file_size, profile.sha256), "file identity matches the exact profile");
  std::vector<uint8_t> image;
  expect(LoadImageLayout(file, file_size, image), "file maps to a PE image layout");
  if (image.empty()) return;
  detail::ParsedImage parsed{};
  expect(detail::ParseImage(image.data(), image.size(), parsed), "mapped plugin image parses");
  uint64_t code_hash = 0;
  expect(detail::ExecutableCodeHash(parsed, code_hash) && code_hash == profile.code_hash,
         "mapped executable code hash matches the profile");
  detail::PluginPlan plan{};
  const bool inspected = detail::InspectPluginImage(parsed, plan);
  expect(inspected && plan.profile == &profile && plan.ceiling_rva == profile.ceiling_rva
             && plan.compiled_maximum == 5 && plan.code_hash == profile.code_hash,
         "patch plan resolves the compiled ceiling clamp");
  expect(detail::InspectPluginImage(parsed), "plugin bool inspection agrees with the exact plan");

  const auto rejects = [&](const auto& mutate, const char* suffix) {
    auto copy = image;
    const bool rebased = RelocateImageLayout(copy, image.data());
    mutate(copy);
    detail::ParsedImage tampered{};
    detail::PluginPlan rejected{};
    expect(rebased && detail::ParseImage(copy.data(), copy.size(), tampered)
               && !detail::InspectPluginImage(tampered, rejected), suffix);
  };
  rejects([&](auto& bytes) { bytes[profile.ceiling_rva + 9] = 0xd2; },
          "changed plugin frame-ceiling clamp is rejected");

  auto structural = image;
  bool structural_ok = RelocateImageLayout(structural, image.data());
  uint32_t nt_offset = 0, exec_rva = 0, exec_size = 0;
  structural_ok = structural_ok && PeHeaderOffset(structural, nt_offset)
      && FirstExecutableSection(structural, exec_rva, exec_size);
  if (structural_ok) {
    structural[nt_offset + 8] ^= 0x01;
    structural[exec_rva] ^= 0x01;
  }
  detail::ParsedImage structural_parsed{};
  detail::PluginPlan structural_plan{};
  uint64_t structural_hash = 0;
  const bool structural_inspected = structural_ok
      && detail::ParseImage(structural.data(), structural.size(), structural_parsed)
      && detail::InspectPluginImage(structural_parsed, structural_plan);
  if (structural_inspected) detail::ExecutableCodeHash(structural_parsed, structural_hash);
  expect(structural_inspected && structural_plan.profile == nullptr
             && structural_plan.ceiling_rva == profile.ceiling_rva && structural_plan.compiled_maximum == 5
             && structural_hash != profile.code_hash,
         "non-structural identity change uses the structural plugin contract");
  if (profile_index == 0) RunPluginStructuralVariants(check, image, plan);
}

struct UnsupportedProviderFixture {
  const char* label;
  const char* sha256;
  uint32_t timestamp;
  uint32_t image_size;
  bool dlssg_export_identity;
};

inline constexpr UnsupportedProviderFixture kUnsupportedProviderFixtures[] = {
    {"310.2.0-ota", "245FDF1DF96E46A2303A46EC837063E662136E279E9AF60B217798EA7366D385", 0x67933382u, 7704576u, true},
    {"310.3.0-ota", "A66EE91714A7F023B10100802CCF279D4A26BF73575D7AC7A5C8770663887B9F", 0x6894F612u, 7708672u, true},
    {"310.5.0-ota", "40D78B506C5C4DD81DB972C6622D74578658C89BC411730505D6D89EAD0D6E95", 0x692DF130u, 7622656u, true},
    {"310.5.2-ota", "DA924C3AB1809285851609545DA239EFAA1718D2458C3713C1A12E9DEFDF9002", 0x69614BC9u, 7622656u, true},
    {"310.6.0-ota", "83230804A087272C6D7EB4C805AC5925CE1188C70F150CC8DBD5CD843F53946A", 0x69A9E69Cu, 7606272u, true},
    {"driver-store-ngx-runtime-310.2.1",
     "938085E985749F5B6AF3D621B6AAC7E60493F01A906F4866AABE43D1AF92DAF6", 0x67D089B2u, 9474048u, false},
};

template <class Check>
void RunUnsupportedProviderBinaries(Check&& check, const uint8_t* file, size_t file_size,
                                    const UnsupportedProviderFixture& fixture) {
  char message[192]{};
  const auto expect = [&](bool condition, const char* suffix) {
    std::snprintf(message, sizeof(message), "%s: %s", fixture.label, suffix);
    check(condition, message);
  };
  expect(detail::Sha256Equals(file, file_size, fixture.sha256), "file identity matches the unsupported fixture");
  std::vector<uint8_t> image;
  expect(LoadImageLayout(file, file_size, image), "file maps to a PE image layout");
  if (image.empty()) return;
  detail::ParsedImage parsed{};
  expect(detail::ParseImage(image.data(), image.size(), parsed), "mapped image parses");
  if (fixture.dlssg_export_identity && parsed.base != nullptr) {
    expect(parsed.nt.FileHeader.TimeDateStamp == fixture.timestamp
               && parsed.nt.OptionalHeader.SizeOfImage == fixture.image_size,
           "PE timestamp and image size match the local build");
    bool populate = false, direct_sr = false;
    expect(detail::HasExport(parsed, "NVSDK_NGX_D3D12_PopulateDeviceParameters_Impl", populate) && populate
               && detail::HasExport(parsed, "NVSDK_NGX_DirectSR_Create", direct_sr) && !direct_sr,
           "module carries the DLSS-G provider export identity");
  } else if (parsed.base != nullptr) {
    bool populate = false, direct_sr = false;
    expect(detail::HasExport(parsed, "NVSDK_NGX_D3D12_PopulateDeviceParameters_Impl", populate) && !populate
               && detail::HasExport(parsed, "NVSDK_NGX_DirectSR_Create", direct_sr) && !direct_sr,
           "NGX runtime module lacks the DLSS-G provider export identity");
  }
  detail::ProviderPlan plan{};
  expect(!detail::InspectProviderImage(parsed, plan),
         fixture.dlssg_export_identity
             ? "pre-310.7 provider without a multi-frame count gate is not patched"
             : "non-provider NGX runtime module is not patched");
}

inline constexpr uint32_t kProviderLastFields[] = {0x6765F8u, 0x6765F8u, 0x6740B8u, 0x6820C8u};
static_assert(sizeof(kProviderLastFields) / sizeof(kProviderLastFields[0])
              == sizeof(detail::kProviderProfiles) / sizeof(detail::kProviderProfiles[0]));

template <class Check>
bool RunExtraRuntimeImage(Check&& check, const uint8_t* file, size_t file_size) {
  for (size_t index = 0; index < sizeof(detail::kProviderProfiles) / sizeof(detail::kProviderProfiles[0]); ++index) {
    if (!detail::Sha256Equals(file, file_size, detail::kProviderProfiles[index].sha256)) continue;
    RunExactProviderBinaries(check, file, file_size, index, kProviderLastFields[index]);
    return true;
  }
  for (size_t index = 0; index < sizeof(detail::kPluginProfiles) / sizeof(detail::kPluginProfiles[0]); ++index) {
    if (!detail::Sha256Equals(file, file_size, detail::kPluginProfiles[index].sha256)) continue;
    RunExactPluginBinaries(check, file, file_size, index);
    return true;
  }
  for (const auto& fixture : kUnsupportedProviderFixtures) {
    if (!detail::Sha256Equals(file, file_size, fixture.sha256)) continue;
    RunUnsupportedProviderBinaries(check, file, file_size, fixture);
    return true;
  }
  return false;
}

template <class Check>
void RunLockedBinaries(Check&& check, const uint8_t* provider, size_t provider_size,
                       const uint8_t* plugin, size_t plugin_size) {
  RunExactProviderBinaries(check, provider, provider_size, 0, kProviderLastFields[0]);
  const auto& plugin_profile = detail::kPluginProfiles[0];
  char message[192]{};
  const auto plugin_expect = [&](bool condition, const char* suffix) {
    std::snprintf(message, sizeof(message), "%s: %s", plugin_profile.name, suffix);
    check(condition, message);
  };
  plugin_expect(detail::Sha256Equals(plugin, plugin_size, plugin_profile.sha256),
                "lock identity is the supported Streamline build");
  std::vector<uint8_t> plugin_image;
  plugin_expect(LoadImageLayout(plugin, plugin_size, plugin_image), "plugin file maps to a PE image layout");
  if (plugin_image.empty()) return;
  uint64_t plugin_code_hash = 0;
  detail::ParsedImage parsed_plugin{};
  detail::PluginPlan plugin_plan{};
  const bool inspected = detail::ParseImage(plugin_image.data(), plugin_image.size(), parsed_plugin)
      && detail::ExecutableCodeHash(parsed_plugin, plugin_code_hash)
      && plugin_code_hash == plugin_profile.code_hash
      && detail::InspectPluginImage(parsed_plugin, plugin_plan) && plugin_plan.profile == &plugin_profile
      && plugin_plan.ceiling_rva == plugin_profile.ceiling_rva && plugin_plan.compiled_maximum == 5
      && plugin_plan.code_hash == plugin_profile.code_hash;
  plugin_expect(inspected, "patch plan resolves the compiled frame-ceiling clamp");
  if (!inspected) return;
  auto tampered_plugin = plugin_image;
  const bool rebased = RelocateImageLayout(tampered_plugin, plugin_image.data());
  tampered_plugin[plugin_profile.ceiling_rva + 9] = 0xd2;
  detail::ParsedImage tampered_parsed{};
  detail::PluginPlan tampered_plan{};
  plugin_expect(rebased && detail::ParseImage(tampered_plugin.data(), tampered_plugin.size(), tampered_parsed)
                    && !detail::InspectPluginImage(tampered_parsed, tampered_plan),
                "changed plugin frame-ceiling clamp is rejected");

  auto structural = plugin_image;
  bool structural_ok = RelocateImageLayout(structural, plugin_image.data());
  uint32_t nt_offset = 0, exec_rva = 0, exec_size = 0;
  structural_ok = structural_ok && PeHeaderOffset(structural, nt_offset)
      && FirstExecutableSection(structural, exec_rva, exec_size);
  if (structural_ok) {
    structural[nt_offset + 8] ^= 0x01;
    structural[exec_rva] ^= 0x01;
  }
  detail::ParsedImage structural_parsed{};
  detail::PluginPlan structural_plan{};
  uint64_t structural_hash = 0;
  const bool structural_inspected = structural_ok
      && detail::ParseImage(structural.data(), structural.size(), structural_parsed)
      && detail::InspectPluginImage(structural_parsed, structural_plan);
  if (structural_inspected) detail::ExecutableCodeHash(structural_parsed, structural_hash);
  plugin_expect(structural_inspected && structural_plan.profile == nullptr
                    && structural_plan.ceiling_rva == plugin_profile.ceiling_rva
                    && structural_plan.compiled_maximum == 5 && structural_hash != plugin_profile.code_hash,
                "non-structural identity change uses the structural plugin contract");
  RunPluginStructuralVariants(check, plugin_image, plugin_plan);
}

// CPU-only but executes the real provider preparation on the locked provider
// mapped into this process (the file is unchanged on disk). The Ampere target
// is forced because the suite is expected to run on any development GPU.
template <class Check>
void RunPreAdaPreparation(Check&& check, const wchar_t* provider_path) {
  detail::g_platform_target.store(detail::kTargetSmAmpere, std::memory_order_release);
  detail::g_platform.store(detail::kPlatformPreAda, std::memory_order_release);
  detail::g_platform_source.store(detail::kSourceForced, std::memory_order_release);
  detail::g_platform_reason.store(detail::kReasonAmpereOnly, std::memory_order_release);
  // The locked provider's DllMain needs an NGX runtime; DONT_RESOLVE maps the
  // same PE image (and export table) without running it for this CPU check.
  HMODULE module = LoadLibraryExW(provider_path, nullptr,
      LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32 | LOAD_LIBRARY_SEARCH_USER_DIRS);
  if (module == nullptr) module = LoadLibraryExW(provider_path, nullptr, DONT_RESOLVE_DLL_REFERENCES);
  check(module != nullptr, "pre-Ada preparation: locked provider image maps");
  if (module == nullptr) return;
  detail::ParsedImage image{};
  const bool mapped = detail::MappedImage(module, image) && image.base != nullptr;
  detail::ProviderPlan pre_plan{};
  const bool inspected = mapped && detail::InspectPreAdaProviderImage(image, pre_plan);
  const bool patched = detail::TryPatchProvider(module, provider_path, std::wcslen(provider_path));
  const bool bytes_patched = inspected
      && image.base[pre_plan.arch1_rva + 2] == 0x60 && image.base[pre_plan.arch2_rva + 1] == 0x60
      && image.base[pre_plan.gate_rva + 2] == 0xEB && image.base[pre_plan.gate_rva + 3] == 0x04;
  const auto* gate = reinterpret_cast<const uint8_t*>(GetProcAddress(module, "NVSDK_NGX_GetGPUArchitecture"));
  // The Ampere profile lowers the provider minimum to its native id 0x170.
  const bool minimum_lowered = gate != nullptr && gate[0] == 0xB8 && gate[5] == 0xC3
      && gate[1] == 0x70 && gate[2] == 0x01 && gate[3] == 0x00 && gate[4] == 0x00;
  const auto status = unlock::Snapshot();
  check(patched && bytes_patched && minimum_lowered
            && status.provider_patched == 1 && status.midpoint_patched == 1
            && status.provider_rejected == 0 && status.midpoint_failed == 0,
        "pre-Ada preparation retargets the locked provider, lowers the minimum and commits the multi-frame gate");
}

}  // namespace nvidia_streamline_unlock_cases
