/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <cwchar>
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
}

template <class Check>
void RunLockedBinaries(Check&& check, const uint8_t* provider, size_t provider_size,
                       const uint8_t* plugin, size_t plugin_size) {
  check(detail::Sha256Equals(provider, provider_size, detail::kProviderSha256),
        "provider lock identity is the supported DLSS-G 310.9.16 build");
  check(detail::Sha256Equals(plugin, plugin_size, detail::kPluginSha256),
        "plugin lock identity is the supported Streamline 2.14.16 build");
  std::vector<uint8_t> provider_image, plugin_image;
  check(LoadImageLayout(provider, provider_size, provider_image), "provider file maps to a PE image layout");
  check(LoadImageLayout(plugin, plugin_size, plugin_image), "plugin file maps to a PE image layout");
  if (provider_image.empty() || plugin_image.empty()) return;

  detail::ParsedImage parsed_provider{}, parsed_plugin{};
  check(detail::ParseImage(provider_image.data(), provider_image.size(), parsed_provider),
        "mapped provider image parses");
  check(detail::ParseImage(plugin_image.data(), plugin_image.size(), parsed_plugin),
        "mapped plugin image parses");
  uint64_t provider_code_hash = 0, plugin_code_hash = 0;
  check(detail::ExecutableCodeHash(parsed_provider, provider_code_hash)
            && provider_code_hash == detail::kProviderProfiles[0].code_hash,
        "mapped provider code hash identifies the SDK 310.9.16 profile");
  check(detail::ExecutableCodeHash(parsed_plugin, plugin_code_hash)
            && plugin_code_hash == detail::kPluginCodeHash,
        "mapped plugin code hash identifies the Streamline 2.14.16 profile");
  detail::ProviderPlan plan{};
  const bool provider_inspected = detail::InspectProviderImage(parsed_provider, plan);
  bool has_temporal_descriptor = false;
  for (uint32_t index = 0; index < plan.fatbin_field_count; ++index) {
    if (plan.fatbin_fields[index] == 0x6765F8u) has_temporal_descriptor = true;
  }
  check(provider_inspected && plan.profile == &detail::kProviderProfiles[0]
            && plan.fatbin_field_count == 8 && plan.fatbin_rva == 0x6A2A20u && has_temporal_descriptor,
        "provider patch plan resolves both architecture gates, the count validator and all eight temporal descriptors");
  check(detail::InspectPluginImage(parsed_plugin), "plugin patch plan resolves the compiled frame ceiling clamp");

  if (plan.fatbin_field_count != 0) {
    std::vector<uint8_t> scratch(detail::kSm89RawBytes);
    std::vector<uint8_t> output(detail::kOutputFatbinBytes);
    uint32_t output_size = 0;
    const uint8_t* src = provider_image.data() + plan.fatbin_rva;
    const bool rebuilt = detail::BuildTemporalFatbin(src, scratch.data(),
        scratch.size(), output.data(), output.size(), output_size);
    check(rebuilt && output_size == detail::kOutputFatbinBytes
              && detail::Sha256Equals(output.data(), output_size, detail::kOutputFatbinSha256),
          "temporal rebuild reproduces the verified 127504-byte fatbin digest");

    const auto rejects = [&](const auto& mutate, const char* message) {
      auto copy = provider_image;
      mutate(copy);
      detail::ParsedImage tampered{};
      detail::ProviderPlan rejected{};
      check(detail::ParseImage(copy.data(), copy.size(), tampered)
                && !detail::InspectProviderImage(tampered, rejected), message);
    };
    rejects([](auto& image) { image[detail::kArch1Rva + 2] = 0x91; }, "changed first architecture compare is rejected");
    rejects([](auto& image) { image[detail::kArch2Rva + 1] = 0x91; }, "changed second architecture compare is rejected");
    rejects([](auto& image) { image[detail::kGateRva + 2] = 0x90; }, "changed count-validator branch is rejected");
    rejects([](auto& image) { image[detail::kGateTargetRva] = 0x42; }, "changed count-validator target is rejected");
    rejects([&](auto& image) { image[plan.fatbin_rva + 1024] ^= 0x55; }, "changed temporal fatbin payload is rejected");
    auto field_copy = provider_image;
    uint64_t unrelated = 0;
    std::memcpy(&unrelated, provider_image.data() + plan.fatbin_fields[1], sizeof(unrelated));
    std::memcpy(field_copy.data() + plan.fatbin_fields[0], &unrelated, sizeof(unrelated));
    detail::ParsedImage field_parsed{};
    detail::ProviderPlan field_rejected{};
    check(detail::ParseImage(field_copy.data(), field_copy.size(), field_parsed)
              && !detail::InspectProviderImage(field_parsed, field_rejected),
          "one redirected temporal descriptor is rejected");
    auto timestamp_copy = provider_image;
    timestamp_copy[0x3c + 8] ^= 0x01;
    detail::ParsedImage timestamp_parsed{};
    detail::ProviderPlan timestamp_rejected{};
    check(detail::ParseImage(timestamp_copy.data(), timestamp_copy.size(), timestamp_parsed)
              && !detail::InspectProviderImage(timestamp_parsed, timestamp_rejected),
          "provider PE identity change is rejected");
  }

  auto tampered_plugin = plugin_image;
  tampered_plugin[detail::kPluginCeilingRva + 9] = 0xd2;
  detail::ParsedImage tampered_parsed{};
  check(detail::ParseImage(tampered_plugin.data(), tampered_plugin.size(), tampered_parsed)
            && !detail::InspectPluginImage(tampered_parsed),
        "changed plugin frame-ceiling clamp is rejected");
}

template <class Check>
void RunOtaProviderBinaries(Check&& check, const uint8_t* provider, size_t provider_size) {
  check(detail::Sha256Equals(provider, provider_size, detail::kOtaProviderSha256),
        "driver OTA provider identity is the supported DLSS-G 310.9.16 OTA build");
  std::vector<uint8_t> image;
  check(LoadImageLayout(provider, provider_size, image), "OTA provider file maps to a PE image layout");
  if (image.empty()) return;
  detail::ParsedImage parsed{};
  check(detail::ParseImage(image.data(), image.size(), parsed), "mapped OTA provider image parses");
  uint64_t code_hash = 0;
  check(detail::ExecutableCodeHash(parsed, code_hash) && code_hash == detail::kProviderProfiles[1].code_hash,
        "mapped OTA provider code hash identifies the OTA 310.9.16 profile");
  detail::ProviderPlan plan{};
  const bool inspected = detail::InspectProviderImage(parsed, plan);
  bool has_temporal_descriptor = false;
  for (uint32_t index = 0; index < plan.fatbin_field_count; ++index) {
    if (plan.fatbin_fields[index] == 0x6765F8u) has_temporal_descriptor = true;
  }
  check(inspected && plan.profile == &detail::kProviderProfiles[1]
            && plan.fatbin_field_count == 8 && plan.fatbin_rva == 0x6A2A20u && has_temporal_descriptor,
        "OTA provider patch plan resolves the shifted gates, count validator and all eight temporal descriptors");
  const detail::ProviderProfile& profile = detail::kProviderProfiles[1];
  if (plan.fatbin_field_count == 0 || plan.profile != &profile) return;
  std::vector<uint8_t> scratch(detail::kSm89RawBytes);
  std::vector<uint8_t> output(detail::kOutputFatbinBytes);
  uint32_t output_size = 0;
  check(detail::BuildTemporalFatbin(image.data() + plan.fatbin_rva, scratch.data(), scratch.size(),
                                    output.data(), output.size(), output_size)
            && output_size == detail::kOutputFatbinBytes
            && detail::Sha256Equals(output.data(), output_size, detail::kOutputFatbinSha256),
        "OTA temporal rebuild reproduces the verified 127504-byte fatbin digest");
  const auto rejects = [&](const auto& mutate, const char* message) {
    auto copy = image;
    mutate(copy);
    detail::ParsedImage tampered{};
    detail::ProviderPlan rejected{};
    check(detail::ParseImage(copy.data(), copy.size(), tampered)
              && !detail::InspectProviderImage(tampered, rejected), message);
  };
  rejects([&](auto& bytes) { bytes[profile.arch1_rva + 2] = 0x91; },
          "changed OTA first architecture compare is rejected");
  rejects([&](auto& bytes) { bytes[profile.arch2_rva + 1] = 0x91; },
          "changed OTA second architecture compare is rejected");
  rejects([&](auto& bytes) { bytes[profile.gate_rva + 2] = 0x90; },
          "changed OTA count-validator branch is rejected");
  rejects([&](auto& bytes) { bytes[profile.gate_target_rva] = 0x42; },
          "changed OTA count-validator target is rejected");
  rejects([&](auto& bytes) { bytes[0x2000] ^= 0x01; },
          "an unknown provider code identity is rejected");
}

}  // namespace nvidia_streamline_unlock_cases
