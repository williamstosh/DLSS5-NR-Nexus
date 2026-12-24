/*
 * Copyright (C) 2026. SPDX-License-Identifier: MIT
 *
 * Shared in-memory unlock for NVIDIA's DLSS-G runtime on Ada (RTX 40) and,
 * with the admission hooks in nvidia_pre_ada_admission.hpp, on pre-Ada targets
 * sm_86 (RTX 30 Ampere) and sm_75 (RTX 20 Turing).
 *
 * NVIDIA's signed DLSS-G provider and Streamline DLSS-G plugin limit Ada to
 * one generated frame per base even though the multi-frame code path and the
 * sm_89 interpolation kernel are already present. Three in-memory decisions
 * block it on RTX 40:
 *
 *   nvngx_dlssg.dll (DLSS-G providers)
 *     - the architecture gate (compare against Blackwell NVAPI id 0x1b0):
 *       advertise five generated frames and enable the execution flag;
 *     - the count/index validator that keeps the five-frame profile bound only
 *       when the execution flag is set; DLSS-G 310.1-310.6 has no such gate
 *       and stays at its native 2x limit (never patched here);
 *     - the 0.5 blend constant in the Ada interpolation PTX: with more than
 *       one generated frame every frame lands at the temporal midpoint until
 *       that weight comes from the kernel's temporal parameter.
 *       Verified payloads: 310.9.x named descriptors (Kernel_EstimateIntermMvecs
 *       Scatter / EstimateIntermMvecsScatter) and 310.7/310.8 legacy
 *       main_kernel / dlfg_kernel.
 *   sl.dlss_g.dll (Streamline DLSS-G plugins)
 *     - the compiled ceiling clamp (`mov edx, N; cmp ecx, edx; cmovb edx, ecx`)
 *       that lowers the wrapper's five-frame limit to the NGX device value
 *       cached at startup. Turning the cmov destination into edx preserves the
 *       compiled bound; compiled 5 allows 6x and compiled 3 preserves up to 4x,
 *       while compiled 1 is never patched and the immediate is never raised.
 *
 * Exact builds verified against local images (DLSS-G 310.9.16 SDK/OTA, 310.9.0
 * OTA, 310.7.129 OTA; Streamline 2.14.16/2.14.0/2.12.129/2.11.0) are matched
 * by PE timestamp, image size, executable code hash and exact sites. Any other
 * provider/plugin build is admitted only through the complete structural
 * contract: provider export identity, unique architecture compare pair, unique
 * count gate and branch target, unique temporal fatbin payload digest and all
 * eight descriptor fields; plugin export identity and unique ceiling clamp.
 * Version metadata alone never authorizes a patch, and ambiguity or an unknown
 * build is rejected with its identity reported. Dynamic MFG remains governed
 * by the runtime's slDLSSGGetState capability bit (DLSS-G >= 310.9.1 and
 * Streamline >= 2.14.0 are the reference version minimums; VSync+Dynamic needs
 * >= 2.14.1, and the Nexus host never invents capability from this patch).
 *
 * Every edit is made to the mapped image only; NVIDIA verifies Authenticode
 * before mapping, and no file on disk is changed. Streamline may load, unload
 * and reload provider or plugin copies during initialization; module slots
 * follow those notifications so a reload at the same base is patched again.
 * Non-notification module enumeration holds a temporary loader reference;
 * loader-notification callbacks and the bounded process-lifetime fatbin
 * allocations are intentionally left as documented boundaries. Arming follows
 * the adapter the process actually renders on: a single observed adapter whose
 * LUID resolves to a CUDA device with compute capability sm_89 (Ada), sm_86
 * (Ampere) or sm_75 (Turing) arms the matching rewrite, while another adapter,
 * a non-matching/ambiguous adapter or a later contradictory adapter fails
 * closed. On mixed systems (RTX 40 + RTX 50, RTX 40 + RTX 20/30,
 * RTX 30 + RTX 20, NVIDIA + other-vendor iGPU) the game's active adapter
 * decides; RTX 50 native code is left untouched and a mixed Turing + Ampere
 * device list never arms one process-wide target. Before any adapter is
 * observed (modules loaded before the first device), the legacy check requires
 * every CUDA device to be sm_89 (Ada) or one pre-Ada family.
 *
 * For pre-Ada targets the provider path additionally retargets the sm_89 PTX
 * payloads to sm_86/sm_75 through the vendored MIT preparation headers in
 * nvidia_pre_ada/, hides the superseded cubins, selects the structural PTX
 * endpoint, lowers the minimum-architecture export and applies the temporal
 * correction to the retargeted interpolation kernel. The architecture compare
 * is lowered to the Turing id (0x160), and the runtime admission answers are
 * installed by the Detours hooks in nvidia_pre_ada_admission.hpp (included
 * only by the addon and the native fixture). Nothing is published into Nexus
 * capability reporting: the runtime itself answers slDLSSGGetState including
 * bIsDynamicMFGSupported, and Nexus continues to trust only that real report.
 *
 * The midpoint technique and the profile constants follow dashdogy/MFG-Unlocker
 * (MIT) and mavismmg/MFGAdaUnlock-RenoDx (MIT); see THIRD_PARTY_NOTICES.md.
 * This implementation is independent and fail-closed.
 */
#pragma once

#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "nvidia_pre_ada/ampere/architecture.hpp"
#include "nvidia_pre_ada/ampere/midpoint.hpp"
#include "nvidia_pre_ada/ampere/provider.hpp"

namespace renodx::addons::dlss5::temporal_backend::nvidia_unlock {

namespace detail {

// ---------------------------------------------------------------- SHA-256
struct Sha256 {
  uint32_t state[8];
  uint64_t bytes = 0;
  uint8_t block[64]{};
  size_t used = 0;
};

inline uint32_t RotateRight(uint32_t value, unsigned shift) noexcept {
  return (value >> shift) | (value << (32u - shift));
}

inline void Sha256Init(Sha256& context) noexcept {
  constexpr uint32_t initial[8]{0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                                0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
  std::memcpy(context.state, initial, sizeof(initial));
  context.bytes = 0;
  context.used = 0;
}

inline void Sha256Transform(Sha256& context, const uint8_t* data) noexcept {
  constexpr uint32_t constants[64]{
      0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
      0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
      0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
      0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
      0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
      0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
      0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
      0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};
  uint32_t words[64];
  for (size_t index = 0; index < 16; ++index) {
    words[index] = static_cast<uint32_t>(data[index * 4]) << 24
                 | static_cast<uint32_t>(data[index * 4 + 1]) << 16
                 | static_cast<uint32_t>(data[index * 4 + 2]) << 8
                 | static_cast<uint32_t>(data[index * 4 + 3]);
  }
  for (size_t index = 16; index < 64; ++index) {
    const uint32_t a = words[index - 15], b = words[index - 2];
    const uint32_t s0 = RotateRight(a, 7) ^ RotateRight(a, 18) ^ (a >> 3);
    const uint32_t s1 = RotateRight(b, 17) ^ RotateRight(b, 19) ^ (b >> 10);
    words[index] = words[index - 16] + s0 + words[index - 7] + s1;
  }
  uint32_t a = context.state[0], b = context.state[1], c = context.state[2], d = context.state[3];
  uint32_t e = context.state[4], f = context.state[5], g = context.state[6], h = context.state[7];
  for (size_t index = 0; index < 64; ++index) {
    const uint32_t s1 = RotateRight(e, 6) ^ RotateRight(e, 11) ^ RotateRight(e, 25);
    const uint32_t choice = (e & f) ^ (~e & g);
    const uint32_t temp1 = h + s1 + choice + constants[index] + words[index];
    const uint32_t s0 = RotateRight(a, 2) ^ RotateRight(a, 13) ^ RotateRight(a, 22);
    const uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
    const uint32_t temp2 = s0 + majority;
    h = g; g = f; f = e; e = d + temp1;
    d = c; c = b; b = a; a = temp1 + temp2;
  }
  context.state[0] += a; context.state[1] += b; context.state[2] += c; context.state[3] += d;
  context.state[4] += e; context.state[5] += f; context.state[6] += g; context.state[7] += h;
}

inline void Sha256Update(Sha256& context, const void* data, size_t size) noexcept {
  const auto* bytes = static_cast<const uint8_t*>(data);
  context.bytes += size;
  if (context.used != 0) {
    const size_t take = (std::min)(sizeof(context.block) - context.used, size);
    std::memcpy(context.block + context.used, bytes, take);
    context.used += take;
    bytes += take;
    size -= take;
    if (context.used == sizeof(context.block)) {
      Sha256Transform(context, context.block);
      context.used = 0;
    }
  }
  while (size >= sizeof(context.block)) {
    Sha256Transform(context, bytes);
    bytes += sizeof(context.block);
    size -= sizeof(context.block);
  }
  if (size != 0) {
    std::memcpy(context.block, bytes, size);
    context.used = size;
  }
}

inline void Sha256Final(Sha256& context, uint8_t digest[32]) noexcept {
  const uint64_t bits = context.bytes * 8;
  const uint8_t one = 0x80;
  Sha256Update(context, &one, 1);
  const uint8_t zero = 0;
  while (context.used != 56) Sha256Update(context, &zero, 1);
  uint8_t length[8];
  for (size_t index = 0; index < 8; ++index) length[index] = static_cast<uint8_t>(bits >> (56 - index * 8));
  Sha256Update(context, length, 8);
  for (size_t index = 0; index < 8; ++index) {
    digest[index * 4 + 0] = static_cast<uint8_t>(context.state[index] >> 24);
    digest[index * 4 + 1] = static_cast<uint8_t>(context.state[index] >> 16);
    digest[index * 4 + 2] = static_cast<uint8_t>(context.state[index] >> 8);
    digest[index * 4 + 3] = static_cast<uint8_t>(context.state[index]);
  }
}

inline void Sha256Hex(const void* data, size_t size, char digest[65]) noexcept {
  Sha256 context;
  Sha256Init(context);
  Sha256Update(context, data, size);
  uint8_t raw[32];
  Sha256Final(context, raw);
  constexpr char digits[] = "0123456789ABCDEF";
  for (size_t index = 0; index < 32; ++index) {
    digest[index * 2] = digits[raw[index] >> 4];
    digest[index * 2 + 1] = digits[raw[index] & 15];
  }
  digest[64] = '\0';
}

inline bool Sha256Equals(const void* data, size_t size, const char* expected_upper) noexcept {
  char digest[65];
  Sha256Hex(data, size, digest);
  return std::memcmp(digest, expected_upper, 64) == 0;
}

// ------------------------------------------------------------ image helpers
__declspec(noinline) inline bool SafeCopy(void* destination, const void* source, size_t bytes) noexcept {
  if (!destination || !source || bytes == 0) return false;
  __try {
    std::memcpy(destination, source, bytes);
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}

template <typename T>
inline bool SafeRead(const void* address, T& value) noexcept {
  return SafeCopy(&value, address, sizeof(T));
}

inline uint16_t ReadU16(const uint8_t* bytes) noexcept {
  uint16_t value = 0;
  std::memcpy(&value, bytes, sizeof(value));
  return value;
}
inline uint32_t ReadU32(const uint8_t* bytes) noexcept {
  uint32_t value = 0;
  std::memcpy(&value, bytes, sizeof(value));
  return value;
}
inline uint64_t ReadU64(const uint8_t* bytes) noexcept {
  uint64_t value = 0;
  std::memcpy(&value, bytes, sizeof(value));
  return value;
}

struct ParsedImage {
  const uint8_t* base = nullptr;
  size_t bytes = 0;
  IMAGE_NT_HEADERS64 nt{};
  const IMAGE_SECTION_HEADER* sections = nullptr;
  uint32_t section_count = 0;
};

inline bool ParseImage(const uint8_t* base, size_t bytes, ParsedImage& image) noexcept {
  image = {};
  if (!base || bytes < sizeof(IMAGE_DOS_HEADER)) return false;
  IMAGE_DOS_HEADER dos{};
  if (!SafeRead(base, dos) || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0
      || static_cast<size_t>(dos.e_lfanew) > bytes - sizeof(IMAGE_NT_HEADERS64)) return false;
  const auto* nt_address = base + dos.e_lfanew;
  IMAGE_NT_HEADERS64 nt{};
  if (!SafeRead(nt_address, nt) || nt.Signature != IMAGE_NT_SIGNATURE
      || nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC
      || nt.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64
      || nt.FileHeader.NumberOfSections == 0 || nt.FileHeader.NumberOfSections > 96) return false;
  const size_t section_offset = static_cast<size_t>(dos.e_lfanew) + offsetof(IMAGE_NT_HEADERS64, OptionalHeader)
                                + nt.FileHeader.SizeOfOptionalHeader;
  const size_t section_bytes = size_t{nt.FileHeader.NumberOfSections} * sizeof(IMAGE_SECTION_HEADER);
  if (section_offset > bytes || section_bytes > bytes - section_offset) return false;
  if (nt.OptionalHeader.SizeOfImage < sizeof(IMAGE_NT_HEADERS64)
      || nt.OptionalHeader.SizeOfImage > bytes) return false;
  image.base = base;
  image.bytes = nt.OptionalHeader.SizeOfImage;
  image.nt = nt;
  image.sections = reinterpret_cast<const IMAGE_SECTION_HEADER*>(base + section_offset);
  image.section_count = nt.FileHeader.NumberOfSections;
  return true;
}

inline bool RangeReadable(const void* address, size_t size) noexcept {
  if (!address || size == 0) return false;
  uintptr_t current = reinterpret_cast<uintptr_t>(address);
  const uintptr_t end = current + size;
  if (end < current) return false;
  while (current < end) {
    MEMORY_BASIC_INFORMATION memory{};
    if (VirtualQuery(reinterpret_cast<LPCVOID>(current), &memory, sizeof(memory)) != sizeof(memory)
        || memory.State != MEM_COMMIT) return false;
    const DWORD protection = memory.Protect & 0xFFu;
    if (protection == 0 || protection == PAGE_NOACCESS || (memory.Protect & PAGE_GUARD) != 0) return false;
    const uintptr_t region_end = reinterpret_cast<uintptr_t>(memory.BaseAddress) + memory.RegionSize;
    if (region_end <= current) return false;
    current = region_end < end ? region_end : end;
  }
  return true;
}

// FNV-1a 64 over executable sections after undoing DIR64 relocations to the
// preferred image base. The value is independent of the load address and
// matches the executable identities published for the reference profiles.
inline bool ExecutableCodeHash(const ParsedImage& image, uint64_t& hash) noexcept {
  hash = 0xcbf29ce484222325ull;
  if (image.base == nullptr) return false;
  const auto& reloc_directory = image.nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];
  if (reloc_directory.VirtualAddress > image.bytes
      || reloc_directory.Size > image.bytes - reloc_directory.VirtualAddress) return false;
  size_t scratch_size = 0;
  for (uint32_t index = 0; index < image.section_count; ++index) {
    const auto& section = image.sections[index];
    if ((section.Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0) continue;
    if (section.VirtualAddress > image.bytes
        || section.Misc.VirtualSize > image.bytes - section.VirtualAddress) return false;
    scratch_size = (std::max)(scratch_size, size_t{section.Misc.VirtualSize});
  }
  if (scratch_size == 0) return true;
  auto* scratch = static_cast<uint8_t*>(VirtualAlloc(nullptr, scratch_size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
  if (scratch == nullptr) return false;
  const uint64_t delta = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(image.base))
                       - image.nt.OptionalHeader.ImageBase;
  bool ok = true;
  for (uint32_t section_index = 0; section_index < image.section_count && ok; ++section_index) {
    const auto& section = image.sections[section_index];
    if ((section.Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0) continue;
    const size_t section_size = section.Misc.VirtualSize;
    if (!SafeCopy(scratch, image.base + section.VirtualAddress, section_size)) {
      ok = false;
      break;
    }
    size_t offset = 0;
    while (offset + sizeof(IMAGE_BASE_RELOCATION) <= reloc_directory.Size) {
      IMAGE_BASE_RELOCATION block{};
      if (!SafeRead(image.base + reloc_directory.VirtualAddress + offset, block)
          || block.SizeOfBlock < sizeof(IMAGE_BASE_RELOCATION) || block.SizeOfBlock > reloc_directory.Size - offset
          || (block.SizeOfBlock & 1u) != 0) {
        ok = false;
        break;
      }
      const size_t entries = (block.SizeOfBlock - sizeof(IMAGE_BASE_RELOCATION)) / sizeof(uint16_t);
      for (size_t index = 0; index < entries; ++index) {
        uint16_t entry = 0;
        if (!SafeRead(image.base + reloc_directory.VirtualAddress + offset + sizeof(IMAGE_BASE_RELOCATION)
                          + index * sizeof(uint16_t), entry)) {
          ok = false;
          break;
        }
        const uint64_t at = uint64_t{block.VirtualAddress} + (entry & 0x0FFFu);
        if (at < section.VirtualAddress || at >= uint64_t{section.VirtualAddress} + section_size) continue;
        const uint16_t type = entry >> 12;
        if (type == IMAGE_REL_BASED_ABSOLUTE) continue;
        const uint64_t inside = at - section.VirtualAddress;
        if (type != IMAGE_REL_BASED_DIR64 || inside + sizeof(uint64_t) > section_size) {
          ok = false;
          break;
        }
        uint64_t value = 0;
        std::memcpy(&value, scratch + inside, sizeof(value));
        value -= delta;
        std::memcpy(scratch + inside, &value, sizeof(value));
      }
      if (!ok) break;
      offset += block.SizeOfBlock;
    }
    if (!ok) break;
    for (size_t index = 0; index < section_size; ++index) {
      hash ^= scratch[index];
      hash *= 0x100000001b3ull;
    }
  }
  VirtualFree(scratch, 0, MEM_RELEASE);
  return ok;
}

inline bool RvaInImage(const ParsedImage& image, uint32_t rva, size_t size) noexcept {
  return rva <= image.bytes && size <= image.bytes - rva;
}

inline bool SectionRange(const ParsedImage& image, const IMAGE_SECTION_HEADER& section,
                         uint32_t& rva, size_t& size) noexcept {
  if (section.VirtualAddress >= image.bytes) return false;
  const size_t requested = (std::max)(size_t{section.Misc.VirtualSize}, size_t{section.SizeOfRawData});
  rva = section.VirtualAddress;
  size = (std::min)(requested, image.bytes - rva);
  return size != 0;
}

inline bool RangeBytes(const ParsedImage& image, uint32_t rva, size_t size, uint8_t* out) noexcept {
  if (!RvaInImage(image, rva, size)) return false;
  return SafeCopy(out, image.base + rva, size);
}

inline bool BytesMatch(const ParsedImage& image, uint32_t rva, const uint8_t* expected, size_t size) noexcept {
  uint8_t actual[16]{};
  if (size > sizeof(actual) || !RangeBytes(image, rva, size, actual)) return false;
  return std::memcmp(actual, expected, size) == 0;
}

inline size_t CountExecPattern(const ParsedImage& image, const uint8_t* pattern, size_t pattern_size,
                               uint32_t ignored_rva, uint32_t& matched_rva) noexcept {
  size_t count = 0;
  matched_rva = 0;
  for (uint32_t index = 0; index < image.section_count; ++index) {
    const auto& section = image.sections[index];
    if ((section.Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0) continue;
    uint32_t rva = 0;
    size_t size = 0;
    if (!SectionRange(image, section, rva, size) || !RangeReadable(image.base + rva, size)) return 8;
    const auto* bytes = image.base + rva;
    for (size_t offset = 0; offset + pattern_size <= size; ++offset) {
      if (std::memcmp(bytes + offset, pattern, pattern_size) != 0) continue;
      if (rva + offset == ignored_rva || count == 0) matched_rva = rva + static_cast<uint32_t>(offset);
      ++count;
      if (count > 4) return count;
    }
  }
  return count;
}

inline bool ImageStringEquals(const ParsedImage& image, uint64_t address, const char* expected) noexcept {
  const uintptr_t base = reinterpret_cast<uintptr_t>(image.base);
  if (address < base) return false;
  const uintptr_t end = base + image.bytes;
  if (end < base || address >= end) return false;
  const size_t length = std::strlen(expected);
  if (length + 1 > end - address) return false;
  char buffer[64]{};
  if (length + 1 > sizeof(buffer) || !SafeCopy(buffer, reinterpret_cast<const void*>(address), length + 1)) return false;
  return std::memcmp(buffer, expected, length + 1) == 0;
}

inline bool HasExport(const ParsedImage& image, const char* name, bool& found) noexcept {
  found = false;
  const auto& directory = image.nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
  if (!directory.VirtualAddress) return true;
  if (directory.VirtualAddress >= image.bytes
      || directory.Size > image.bytes - directory.VirtualAddress
      || directory.Size < sizeof(IMAGE_EXPORT_DIRECTORY)) return false;
  IMAGE_EXPORT_DIRECTORY exports{};
  if (!SafeCopy(&exports, image.base + directory.VirtualAddress, sizeof(exports))) return false;
  if (exports.NumberOfNames > 4096 || exports.NumberOfFunctions > 65536) return false;
  if (!RvaInImage(image, exports.AddressOfNames, size_t{exports.NumberOfNames} * sizeof(uint32_t))) return false;
  for (uint32_t index = 0; index < exports.NumberOfNames; ++index) {
    uint32_t name_rva = 0;
    if (!SafeCopy(&name_rva, image.base + exports.AddressOfNames + index * sizeof(uint32_t), sizeof(name_rva))) return false;
    if (name_rva >= image.bytes || image.bytes - name_rva < 2) continue;
    char buffer[96]{};
    size_t used = 0;
    const size_t limit = (std::min)(sizeof(buffer) - 1, image.bytes - name_rva);
    while (used < limit) {
      uint8_t value = 0;
      if (!SafeRead(image.base + name_rva + used, value)) return false;
      buffer[used++] = static_cast<char>(value);
      if (value == 0) break;
    }
    buffer[limit] = '\0';
    if (std::strcmp(buffer, name) != 0) continue;
    found = true;
    break;
  }
  return true;
}

// ----------------------------------------------------------- profile tables
inline constexpr char kProviderSha256[] = "8D59D49B36410DD6B62FEF2503A5871D347415BD85D943FA0848563A95DD50C7";
inline constexpr char kOtaProviderSha256[] = "CADEE1AA6DB3907BABDC3285DA2AEBC4553D92B89C38BA3EAE8ABD8BBA1BEA72";
inline constexpr char kProvider31090Sha256[] = "C64928FDB7C48A57722EA8EEF2662171EDC323473ADEA66C29A206A23F1A2BED";
inline constexpr char kProvider3107129Sha256[] = "20C18281E88F376BD6A0C1AB5ECFCB6F1BED931B928F956299D3489703B84CC3";
inline constexpr uint32_t kProviderTimestamp = 0x6AB69977u;
inline constexpr uint32_t kProviderImageSize = 7618560u;  // 0x744000
inline constexpr uint32_t kProviderFatbinRva = 0x6A2A20u;

inline constexpr uint32_t kSourceFatbinBytes = 98704u;
inline constexpr char kSourceFatbinSha256[] = "FBA7599CC9CDC1EED947AD5ADB94436052E8C17AD7FD268C2590AB36A0C731E9";
inline constexpr uint32_t kSm120EntryBytes = 28144u;
inline constexpr uint32_t kSm89Offset = 16u + kSm120EntryBytes;
inline constexpr uint32_t kSm89HeaderBytes = 104u;
inline constexpr uint32_t kSm120RawBytes = 90732u;
inline constexpr uint32_t kSm89CompressedBytes = 30402u;
inline constexpr uint32_t kSm89PayloadBytes = 30408u;
inline constexpr uint32_t kSm89RawBytes = 99626u;
inline constexpr char kPtxSha256[] = "D1EB7A60C57915238AA228511DA16386F95AAAA5A0D1C1B7903F1DA8FB9519B4";
inline constexpr uint32_t kOutputFatbinBytes = 127504u;
inline constexpr char kOutputFatbinSha256[] = "579ACF3317ED39B45AC0ABBC70F4DC812A53AE0F8B11E528B7B5542681E8BEF4";
inline constexpr size_t kTemporalMidpointCount = 104;
inline constexpr size_t kTemporalDirectionCount = kTemporalMidpointCount / 2;
inline constexpr char kTemporalEntryName[] = "Kernel_EstimateIntermMvecsScatter";
inline constexpr char kTemporalDescriptorName[] = "EstimateIntermMvecsScatter";
inline constexpr char kTemporalParameter[] = "Kernel_EstimateIntermMvecsScatter_param_0";
inline constexpr char kJoinLabel[] = "$L__BB0_3:";
inline constexpr char kMidpointBits[] = "0f3F000000";
inline constexpr char kMulPrefix[] = "mul.ftz.f32 ";
inline constexpr char kTemporalInput[] =
    "ld.param.f32 %f134, [Kernel_EstimateIntermMvecsScatter_param_0+32];\r\n"
    "mov.f32 %f135, 0f3F800000;\r\n"
    "sub.ftz.f32 %f136, %f135, %f134;\r\n";
inline constexpr char kCurrToPrev[] = "%f136";
inline constexpr char kPrevToCurr[] = "%f134";

// DLSS-G 310.7/310.8 (legacy descriptor and PTX names); 310.9.1 keeps the 310.9
// payload and names above. Keep each payload's exact digest and header contract.
inline constexpr uint32_t kLegacySourceFatbinBytes = 98408u;
inline constexpr char kLegacySourceFatbinSha256[] = "5A8E0284AAB8AC14FC82B0504BBEEF25D2FCE1D13A1C11D8BDB3F91FEE8145FC";
inline constexpr uint32_t kLegacySm120EntryBytes = 28128u;
inline constexpr uint32_t kLegacySm120PayloadBytes = 28024u;
inline constexpr uint32_t kLegacySm120CompressedBytes = 28017u;
inline constexpr uint32_t kLegacySm120RawBytes = 90490u;
inline constexpr uint32_t kLegacySm89PayloadBytes = 30384u;
inline constexpr uint32_t kLegacySm89CompressedBytes = 30379u;
inline constexpr uint32_t kLegacySm89RawBytes = 99362u;
inline constexpr char kLegacyPtxSha256[] = "46C05996A2EF199BBE39378681734ED5EE757655DE70410D9900D85BA91222F1";
inline constexpr uint32_t kLegacyOutputFatbinBytes = 127200u;
inline constexpr char kLegacyOutputFatbinSha256[] = "19FB3CD5500BFD1FC88F96C36B381E096D6AB1DFC7B1DB02A04D40A00849104B";
inline constexpr char kLegacyTemporalEntryName[] = "main_kernel";
inline constexpr char kLegacyTemporalDescriptorName[] = "dlfg_kernel";
inline constexpr char kLegacyTemporalInput[] =
    "ld.param.f32 %f134, [main_kernel_param_0+32];\r\n"
    "mov.f32 %f135, 0f3F800000;\r\n"
    "sub.ftz.f32 %f136, %f135, %f134;\r\n";

struct TemporalProfile {
  const char* name;
  const char* descriptor_name;
  const char* entry_name;
  const char* temporal_input;
  uint32_t source_fatbin_bytes;
  const char* source_fatbin_sha256;
  uint32_t sm120_entry_bytes;
  uint32_t sm120_payload_bytes;
  uint32_t sm120_compressed_bytes;
  uint32_t sm120_raw_bytes;
  uint32_t sm89_header_bytes;
  uint32_t sm89_payload_bytes;
  uint32_t sm89_compressed_bytes;
  uint32_t sm89_raw_bytes;
  const char* ptx_sha256;
  uint32_t output_fatbin_bytes;
  const char* output_fatbin_sha256;
};

inline constexpr TemporalProfile kTemporal3109{
    "310.9", kTemporalDescriptorName, kTemporalEntryName, kTemporalInput,
    kSourceFatbinBytes, kSourceFatbinSha256,
    kSm120EntryBytes, 28040u, 28040u, kSm120RawBytes,
    kSm89HeaderBytes, kSm89PayloadBytes, kSm89CompressedBytes, kSm89RawBytes,
    kPtxSha256, kOutputFatbinBytes, kOutputFatbinSha256};
inline constexpr TemporalProfile kTemporalLegacy{
    "310.7-legacy", kLegacyTemporalDescriptorName, kLegacyTemporalEntryName, kLegacyTemporalInput,
    kLegacySourceFatbinBytes, kLegacySourceFatbinSha256,
    kLegacySm120EntryBytes, kLegacySm120PayloadBytes, kLegacySm120CompressedBytes, kLegacySm120RawBytes,
    kSm89HeaderBytes, kLegacySm89PayloadBytes, kLegacySm89CompressedBytes, kLegacySm89RawBytes,
    kLegacyPtxSha256, kLegacyOutputFatbinBytes, kLegacyOutputFatbinSha256};
inline constexpr const TemporalProfile* kTemporalProfiles[] = {&kTemporal3109, &kTemporalLegacy};

struct ProviderProfile {
  const char* name;
  const char* sha256;
  uint32_t timestamp;
  uint32_t image_size;
  uint64_t code_hash;
  uint32_t arch1_rva;
  uint32_t arch2_rva;
  uint32_t gate_rva;
  uint32_t gate_target_rva;
  uint32_t fatbin_rva;
  const TemporalProfile* temporal;
};

// Exact builds verified against local images: SDK and OTA 310.9.16 share a PE
// timestamp and image size but differ in code hash, gate addresses and body
// layout; 310.9.0 uses the 310.9 temporal payload at another fatbin RVA; 310.7.129
// uses the legacy main_kernel payload. Other builds sharing the complete
// structural contract are inspected without a version-only shortcut below.
inline constexpr ProviderProfile kProviderProfiles[] = {
    {"310.9.16-sdk", kProviderSha256, kProviderTimestamp, kProviderImageSize, 0x271265bff0e6ceb7ull,
     0x16952u, 0x36395u, 0x626b2u, 0x627bdu, kProviderFatbinRva, &kTemporal3109},
    {"310.9.16-ota", kOtaProviderSha256, kProviderTimestamp, kProviderImageSize, 0xdd8907b9b05a303full,
     0x16962u, 0x363b5u, 0x626d2u, 0x627ddu, kProviderFatbinRva, &kTemporal3109},
    {"310.9.0-ota", kProvider31090Sha256, 0x6A8745ADu, 7565312u, 0xbe345258bca023c6ull,
     0x16872u, 0x35e6fu, 0x618f2u, 0x619fdu, 0x6977A0u, &kTemporal3109},
    {"310.7.129-ota", kProvider3107129Sha256, 0x6A7FB2C9u, 7622656u, 0x3bd61c418cacd0d1ull,
     0x1a99cu, 0x39ecfu, 0x65762u, 0x6586du, 0x6a52e0u, &kTemporalLegacy},
};
inline constexpr uint8_t kArch1Before[] = {0x81, 0xfd, 0xb0, 0x01, 0x00, 0x00};
inline constexpr uint8_t kArch2Before[] = {0x3d, 0xb0, 0x01, 0x00, 0x00};
inline constexpr uint8_t kBlackwellImmediate[] = {0xb0, 0x01, 0x00, 0x00};
inline constexpr uint8_t kGateBefore[] = {0x84, 0xd2, 0x0f, 0x84, 0x03, 0x01, 0x00, 0x00,
                                          0xbe, 0x05, 0x00, 0x00, 0x00};
inline constexpr uint8_t kGateTargetBytes[] = {0x41, 0x83, 0xf8, 0x01};
inline constexpr uint8_t kGateAfter[] = {0xeb, 0x04};

// SDK build addresses kept as named constants for the test vectors.
inline constexpr uint32_t kArch1Rva = kProviderProfiles[0].arch1_rva;
inline constexpr uint32_t kArch2Rva = kProviderProfiles[0].arch2_rva;
inline constexpr uint32_t kGateRva = kProviderProfiles[0].gate_rva;
inline constexpr uint32_t kGateTargetRva = kProviderProfiles[0].gate_target_rva;

inline constexpr char kPluginSha256[] = "3ED9538DF724993BEA8A050195A6A78B9C8C8A566D5B05ADE477AAB3C390E90F";
inline constexpr char kPlugin2140Sha256[] = "73B8A78A275B5A3DB58038A4FF701A1FB4049DB5C379EAB9473A09FA856BA84E";
inline constexpr char kPlugin212129Sha256[] = "EE12FB6825564A024709EC7A41A110E43479C45A08B7C1E85892F4BF2B2640CA";
inline constexpr char kPlugin2110Sha256[] = "86E55063193A5C82D804ACB2DCD843D4F285CF78AE6A6E58CB156ED654F04342";
inline constexpr uint32_t kPluginTimestamp = 0x6AC513F6u;
inline constexpr uint32_t kPluginImageSize = 643072u;  // 0x9D000
inline constexpr uint64_t kPluginCodeHash = 0xc65031e00e065c12ull;
inline constexpr uint32_t kPluginCeilingRva = 0x59602u;
inline constexpr uint8_t kPluginCeilingBefore[] = {0xba, 0x05, 0x00, 0x00, 0x00, 0x3b, 0xca, 0x0f, 0x42, 0xd1};
inline constexpr uint8_t kPluginCeiling3Before[] = {0xba, 0x03, 0x00, 0x00, 0x00, 0x3b, 0xca, 0x0f, 0x42, 0xd1};
inline constexpr uint8_t kPluginPatchedByte = 0xd2;

struct PluginProfile {
  const char* name;
  const char* sha256;
  uint32_t timestamp;
  uint32_t image_size;
  uint64_t code_hash;
  uint32_t ceiling_rva;
};

// Verified Streamline DLSS-G wrapper builds. All four compile the ceiling
// clamp with mov edx, 5. Newer or older wrappers with the same unique clamp
// instruction are handled structurally (compiled 5 keeps 6x, compiled 3
// preserves at most 4x); compiled bounds 1 or other values are left unpatched
// and the compiled immediate is never raised implicitly.
inline constexpr PluginProfile kPluginProfiles[] = {
    {"2.14.16", kPluginSha256, kPluginTimestamp, kPluginImageSize, kPluginCodeHash, kPluginCeilingRva},
    {"2.14.0", kPlugin2140Sha256, 0x6A8DB8C8u, 638976u, 0x32c874e22811b4cbull, 0x59512u},
    {"2.12.129", kPlugin212129Sha256, 0x6A80BE60u, 618496u, 0x8476633d01f4247eull, 0x57ccau},
    {"2.11.0", kPlugin2110Sha256, 0x69C2CC92u, 573440u, 0x1f90d0c8dbc661e7ull, 0x5236fu},
};

inline bool ExecutableSectionContains(const ParsedImage& image, uint32_t rva, size_t size) noexcept {
  if (size == 0) return false;
  for (uint32_t index = 0; index < image.section_count; ++index) {
    const auto& section = image.sections[index];
    if ((section.Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0) continue;
    uint32_t section_rva = 0;
    size_t section_size = 0;
    if (!SectionRange(image, section, section_rva, section_size)) continue;
    if (rva >= section_rva && rva - section_rva <= section_size && size <= section_size - (rva - section_rva)) {
      return true;
    }
  }
  return false;
}

// Structural fallback used when the exact build table has no entry. It accepts
// only the complete reviewed provider contract: the export identity is checked
// separately, the executable image holds exactly one 6-byte and one 5-byte
// compare against the Blackwell architecture id, and the unique count-validator
// pattern targets the reviewed count==1 check. Newer 310.x builds that keep
// this shape do not need a new literal profile; ambiguity or any changed byte
// refuses the module.
inline bool ScanGenericArchSites(const ParsedImage& image, uint32_t& arch1_rva, uint32_t& arch2_rva) noexcept {
  uint32_t wide = 0, narrow = 0;
  size_t wide_count = 0, narrow_count = 0;
  for (uint32_t index = 0; index < image.section_count; ++index) {
    const auto& section = image.sections[index];
    if ((section.Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0) continue;
    uint32_t section_rva = 0;
    size_t section_size = 0;
    if (!SectionRange(image, section, section_rva, section_size)) continue;
    if (!RangeReadable(image.base + section_rva, section_size)) return false;
    const auto* bytes = image.base + section_rva;
    for (size_t offset = 0; offset < section_size; ++offset) {
      if (offset + sizeof(kArch2Before) <= section_size && bytes[offset] == 0x3d
          && std::memcmp(bytes + offset + 1, kBlackwellImmediate, sizeof(kBlackwellImmediate)) == 0) {
        if (++narrow_count != 1) return false;
        narrow = section_rva + static_cast<uint32_t>(offset);
      }
      if (offset + sizeof(kArch1Before) <= section_size && bytes[offset] == 0x81
          && bytes[offset + 1] >= 0xf8 && bytes[offset + 1] <= 0xff
          && std::memcmp(bytes + offset + 2, kBlackwellImmediate, sizeof(kBlackwellImmediate)) == 0) {
        if (++wide_count != 1) return false;
        wide = section_rva + static_cast<uint32_t>(offset);
      }
    }
  }
  if (wide_count != 1 || narrow_count != 1) return false;
  arch1_rva = wide;
  arch2_rva = narrow;
  return true;
}

inline bool ScanGenericGateSite(const ParsedImage& image, uint32_t& gate_rva, uint32_t& target_rva) noexcept {
  uint32_t matched = 0;
  if (CountExecPattern(image, kGateBefore, sizeof(kGateBefore), UINT32_MAX, matched) != 1) return false;
  int32_t displacement = 0;
  if (!RangeBytes(image, matched + 4, sizeof(displacement), reinterpret_cast<uint8_t*>(&displacement))) return false;
  const int64_t target = static_cast<int64_t>(matched) + 8 + static_cast<int64_t>(displacement);
  if (target <= 0 || target > static_cast<int64_t>(UINT32_MAX)) return false;
  const auto target32 = static_cast<uint32_t>(target);
  if (!ExecutableSectionContains(image, target32, sizeof(kGateTargetBytes))
      || !BytesMatch(image, target32, kGateTargetBytes, sizeof(kGateTargetBytes))) return false;
  gate_rva = matched;
  target_rva = target32;
  return true;
}

inline bool ExactProviderSitesMatch(const ParsedImage& image, const ProviderProfile& profile) noexcept {
  if (!BytesMatch(image, profile.arch1_rva, kArch1Before, sizeof(kArch1Before))
      || !BytesMatch(image, profile.arch2_rva, kArch2Before, sizeof(kArch2Before))
      || !BytesMatch(image, profile.gate_rva, kGateBefore, sizeof(kGateBefore))
      || !BytesMatch(image, profile.gate_target_rva, kGateTargetBytes, sizeof(kGateTargetBytes))) return false;
  int32_t displacement = 0;
  if (!RangeBytes(image, profile.gate_rva + 4, sizeof(displacement),
                  reinterpret_cast<uint8_t*>(&displacement))) return false;
  if (static_cast<uint64_t>(profile.gate_rva) + 8 + static_cast<int64_t>(displacement)
      != profile.gate_target_rva) return false;
  uint32_t matched = 0;
  if (CountExecPattern(image, kArch1Before, sizeof(kArch1Before), profile.arch1_rva, matched) != 1
      || matched != profile.arch1_rva) return false;
  if (CountExecPattern(image, kArch2Before, sizeof(kArch2Before), profile.arch2_rva, matched) != 1
      || matched != profile.arch2_rva) return false;
  if (CountExecPattern(image, kGateBefore, sizeof(kGateBefore), profile.gate_rva, matched) != 1
      || matched != profile.gate_rva) return false;
  return true;
}

struct ProviderPlan {
  const ProviderProfile* profile = nullptr;  // exact table match, or nullptr for the structural contract
  const TemporalProfile* temporal = nullptr;
  uint64_t code_hash = 0;
  uint32_t arch1_rva = 0;
  uint32_t arch2_rva = 0;
  uint32_t gate_rva = 0;
  uint32_t gate_target_rva = 0;
  uint32_t fatbin_rva = 0;
  std::array<uint32_t, 8> fatbin_fields{};
  uint32_t fatbin_field_count = 0;
};

inline bool InspectProviderImage(const ParsedImage& image, ProviderPlan& plan) noexcept {
  plan = {};
  if (image.base == nullptr || image.bytes < sizeof(IMAGE_NT_HEADERS64)
      || image.nt.OptionalHeader.SizeOfImage != image.bytes) return false;
  uint64_t code_hash = 0;
  if (!ExecutableCodeHash(image, code_hash)) return false;
  const ProviderProfile* profile = nullptr;
  for (const auto& candidate : kProviderProfiles) {
    if (candidate.timestamp == image.nt.FileHeader.TimeDateStamp
        && candidate.image_size == static_cast<uint32_t>(image.bytes)
        && candidate.code_hash == code_hash) {
      profile = &candidate;
      break;
    }
  }
  bool populate = false, direct_sr = false;
  if (!HasExport(image, "NVSDK_NGX_D3D12_PopulateDeviceParameters_Impl", populate) || !populate
      || !HasExport(image, "NVSDK_NGX_DirectSR_Create", direct_sr) || direct_sr) return false;
  if (profile != nullptr) {
    if (profile->temporal == nullptr || !ExactProviderSitesMatch(image, *profile)) return false;
    plan.profile = profile;
    plan.temporal = profile->temporal;
    plan.arch1_rva = profile->arch1_rva;
    plan.arch2_rva = profile->arch2_rva;
    plan.gate_rva = profile->gate_rva;
    plan.gate_target_rva = profile->gate_target_rva;
    plan.fatbin_rva = profile->fatbin_rva;
  } else {
    if (!ScanGenericArchSites(image, plan.arch1_rva, plan.arch2_rva)
        || !ScanGenericGateSite(image, plan.gate_rva, plan.gate_target_rva)) return false;
  }
  plan.code_hash = code_hash;

  const uintptr_t base_address = reinterpret_cast<uintptr_t>(image.base);
  for (uint32_t index = 0; index < image.section_count; ++index) {
    const auto& section = image.sections[index];
    if ((section.Characteristics & IMAGE_SCN_MEM_READ) == 0
        || (section.Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0) continue;
    uint32_t section_rva = 0;
    size_t section_size = 0;
    if (!SectionRange(image, section, section_rva, section_size)
        || !RangeReadable(image.base + section_rva, section_size)) continue;
    const auto* bytes = image.base + section_rva;
    for (size_t offset = 0; offset + sizeof(uint64_t) <= section_size; offset += sizeof(uint64_t)) {
      uint64_t value = 0;
      std::memcpy(&value, bytes + offset, sizeof(value));
      if (value < base_address) continue;
      const uint64_t fatbin_rva64 = value - base_address;
      if (fatbin_rva64 > image.bytes || image.bytes - fatbin_rva64 < 16) continue;
      const uint32_t fatbin_rva = static_cast<uint32_t>(fatbin_rva64);
      const auto* fatbin = image.base + fatbin_rva;
      if (!RangeReadable(fatbin, 16)) continue;
      if (ReadU32(fatbin) != 0xBA55ED50u || ReadU16(fatbin + 6) != 16u) continue;
      const uint64_t declared = ReadU64(fatbin + 8);
      if (declared > 0xFFFFFFFFull - 16u) continue;
      const uint64_t total = declared + 16u;
      if (total > image.bytes) continue;
      const TemporalProfile* matched_temporal = nullptr;
      for (const TemporalProfile* candidate : kTemporalProfiles) {
        if (candidate->source_fatbin_bytes != total) continue;
        if (fatbin_rva64 > image.bytes - candidate->source_fatbin_bytes) continue;
        if (!RangeReadable(fatbin, candidate->source_fatbin_bytes)) continue;
        if (!Sha256Equals(fatbin, candidate->source_fatbin_bytes, candidate->source_fatbin_sha256)) continue;
        matched_temporal = candidate;
        break;
      }
      if (matched_temporal == nullptr) continue;
      if (profile != nullptr) {
        if (fatbin_rva != profile->fatbin_rva || matched_temporal != profile->temporal) return false;
      } else if (plan.fatbin_field_count != 0
                 && (plan.temporal != matched_temporal || plan.fatbin_rva != fatbin_rva)) {
        return false;
      }
      const uint32_t field_rva = section_rva + static_cast<uint32_t>(offset);
      if (field_rva < 8) continue;
      const uint32_t descriptor_rva = field_rva - 8;
      if (!RvaInImage(image, descriptor_rva, 48)) continue;
      uint64_t name_pointer = 0, entry_pointer = 0;
      uint32_t supplied_size = 0;
      if (!SafeRead(image.base + descriptor_rva, name_pointer)
          || !SafeRead(image.base + descriptor_rva + 0x18, entry_pointer)
          || !SafeRead(image.base + descriptor_rva + 0x10, supplied_size)) continue;
      if (!ImageStringEquals(image, name_pointer, matched_temporal->descriptor_name)
          || !ImageStringEquals(image, entry_pointer, matched_temporal->entry_name)) continue;
      if (supplied_size != 0 && supplied_size != matched_temporal->source_fatbin_bytes) continue;
      if (profile == nullptr && plan.fatbin_field_count == 0) {
        plan.temporal = matched_temporal;
        plan.fatbin_rva = fatbin_rva;
      }
      bool duplicate = false;
      for (uint32_t field = 0; field < plan.fatbin_field_count; ++field) {
        if (plan.fatbin_fields[field] == field_rva) { duplicate = true; break; }
      }
      if (duplicate) continue;
      if (plan.fatbin_field_count == plan.fatbin_fields.size()) return false;
      plan.fatbin_fields[plan.fatbin_field_count++] = field_rva;
    }
  }
  if (plan.fatbin_field_count != plan.fatbin_fields.size() || plan.temporal == nullptr) return false;
  if (profile != nullptr && (plan.temporal != profile->temporal || plan.fatbin_rva != profile->fatbin_rva)) {
    return false;
  }
  return true;
}

// Pre-Ada providers are retargeted and temporally corrected by the vendored
// structural preparation, so this inspection only binds the reviewed export
// identity and architecture/count gate sites. It deliberately does not require
// the Ada temporal fatbin digest, which belongs to the Ada-only rewrite.
inline bool InspectPreAdaProviderImage(const ParsedImage& image, ProviderPlan& plan) noexcept {
  plan = {};
  if (image.base == nullptr || image.bytes < sizeof(IMAGE_NT_HEADERS64)
      || image.nt.OptionalHeader.SizeOfImage != image.bytes) return false;
  uint64_t code_hash = 0;
  if (!ExecutableCodeHash(image, code_hash)) return false;
  const ProviderProfile* profile = nullptr;
  for (const auto& candidate : kProviderProfiles) {
    if (candidate.timestamp == image.nt.FileHeader.TimeDateStamp
        && candidate.image_size == static_cast<uint32_t>(image.bytes)
        && candidate.code_hash == code_hash) {
      profile = &candidate;
      break;
    }
  }
  bool populate = false, direct_sr = false;
  if (!HasExport(image, "NVSDK_NGX_D3D12_PopulateDeviceParameters_Impl", populate) || !populate
      || !HasExport(image, "NVSDK_NGX_DirectSR_Create", direct_sr) || direct_sr) return false;
  if (profile != nullptr) {
    if (!ExactProviderSitesMatch(image, *profile)) return false;
    plan.profile = profile;
    plan.temporal = profile->temporal;
    plan.arch1_rva = profile->arch1_rva;
    plan.arch2_rva = profile->arch2_rva;
    plan.gate_rva = profile->gate_rva;
    plan.gate_target_rva = profile->gate_target_rva;
    plan.fatbin_rva = profile->fatbin_rva;
  } else {
    if (!ScanGenericArchSites(image, plan.arch1_rva, plan.arch2_rva)
        || !ScanGenericGateSite(image, plan.gate_rva, plan.gate_target_rva)) return false;
  }
  plan.code_hash = code_hash;
  return true;
}

inline bool DecompressNvidiaLz(const uint8_t* input, size_t input_size,
                               uint8_t* output, size_t output_size) noexcept {
  if (!input || !output || input_size == 0 || output_size == 0) return false;
  size_t input_offset = 0, output_offset = 0;
  while (input_offset < input_size) {
    const uint8_t token = input[input_offset++];
    size_t literal = token >> 4;
    if (literal == 15) {
      uint8_t extension = 0;
      do {
        if (input_offset >= input_size) return false;
        extension = input[input_offset++];
        if (literal > SIZE_MAX - extension) return false;
        literal += extension;
      } while (extension == 0xFF);
    }
    if (literal > input_size - input_offset || literal > output_size - output_offset) return false;
    std::memcpy(output + output_offset, input + input_offset, literal);
    input_offset += literal;
    output_offset += literal;
    if (input_offset == input_size) break;
    if (input_size - input_offset < 2) return false;
    const size_t distance = size_t{input[input_offset]} | (size_t{input[input_offset + 1]} << 8);
    input_offset += 2;
    if (distance == 0 || distance > output_offset) return false;
    size_t match = 4 + (token & 0x0F);
    if ((token & 0x0F) == 15) {
      uint8_t extension = 0;
      do {
        if (input_offset >= input_size) return false;
        extension = input[input_offset++];
        if (match > SIZE_MAX - extension) return false;
        match += extension;
      } while (extension == 0xFF);
    }
    if (match > output_size - output_offset) return false;
    for (size_t index = 0; index < match; ++index) {
      output[output_offset + index] = output[output_offset + index - distance];
    }
    output_offset += match;
  }
  return input_offset == input_size && output_offset == output_size;
}

// Rewrites the temporal interpolation kernel's PTX and truncates the fatbin
// after the sm_89 PTX entry. Scratch must hold profile.sm89_raw_bytes bytes;
// output must hold profile.output_fatbin_bytes bytes.
inline bool BuildTemporalFatbin(const uint8_t* source, uint8_t* scratch, size_t scratch_size,
                                uint8_t* output, size_t output_capacity, uint32_t& output_size,
                                const TemporalProfile& profile) noexcept {
  output_size = 0;
  if (!source || !scratch || !output || scratch_size < profile.sm89_raw_bytes
      || output_capacity < profile.output_fatbin_bytes) return false;
  if (profile.sm89_header_bytes != kSm89HeaderBytes
      || profile.sm120_entry_bytes != kSm89HeaderBytes + profile.sm120_payload_bytes) return false;
  const uint32_t sm89_offset = 16u + profile.sm120_entry_bytes;
  if (profile.sm89_raw_bytes == 0 || profile.source_fatbin_bytes < sm89_offset + profile.sm89_header_bytes
      || profile.temporal_input == nullptr || profile.temporal_input[0] == '\0') return false;
  if (ReadU32(source) != 0xBA55ED50u || ReadU16(source + 6) != 16u
      || ReadU64(source + 8) + 16u != profile.source_fatbin_bytes) return false;
  if (!Sha256Equals(source, profile.source_fatbin_bytes, profile.source_fatbin_sha256)) return false;
  const uint8_t* const sm120 = source + 16;
  const uint8_t* const sm89 = source + sm89_offset;
  if (ReadU16(sm120) != 1 || ReadU32(sm120 + 4) != kSm89HeaderBytes
      || ReadU64(sm120 + 8) != profile.sm120_payload_bytes
      || ReadU32(sm120 + 16) != profile.sm120_compressed_bytes || ReadU32(sm120 + 28) != 120
      || ReadU64(sm120 + 40) != 0x2041 || ReadU64(sm120 + 56) != profile.sm120_raw_bytes) return false;
  if (ReadU16(sm89) != 1 || ReadU32(sm89 + 4) != profile.sm89_header_bytes
      || ReadU64(sm89 + 8) != profile.sm89_payload_bytes
      || ReadU32(sm89 + 16) != profile.sm89_compressed_bytes || ReadU32(sm89 + 28) != 89
      || ReadU64(sm89 + 40) != 0x2041 || ReadU64(sm89 + 56) != profile.sm89_raw_bytes) return false;
  if (!DecompressNvidiaLz(sm89 + profile.sm89_header_bytes, profile.sm89_compressed_bytes,
                          scratch, profile.sm89_raw_bytes)) return false;
  if (!Sha256Equals(scratch, profile.sm89_raw_bytes, profile.ptx_sha256)) return false;

  const char* const text = reinterpret_cast<const char*>(scratch);
  constexpr size_t label_length = sizeof(kJoinLabel) - 1;
  const size_t raw_size = profile.sm89_raw_bytes;
  size_t label = SIZE_MAX;
  for (size_t offset = 0; offset + label_length <= raw_size; ++offset) {
    if (std::memcmp(text + offset, kJoinLabel, label_length) != 0) continue;
    if (label != SIZE_MAX) return false;
    label = offset;
  }
  if (label == SIZE_MAX) return false;
  size_t insertion = label + label_length;
  while (insertion < raw_size && text[insertion] != '\n') ++insertion;
  if (insertion >= raw_size) return false;
  ++insertion;

  std::array<size_t, kTemporalMidpointCount> midpoints{};
  size_t midpoint_count = 0;
  constexpr size_t midpoint_length = sizeof(kMidpointBits) - 1;
  constexpr size_t mul_length = sizeof(kMulPrefix) - 1;
  for (size_t offset = 0; offset + midpoint_length < raw_size; ++offset) {
    if (std::memcmp(text + offset, kMidpointBits, midpoint_length) != 0 || text[offset + midpoint_length] != ';') continue;
    size_t line = offset;
    while (line > 0 && text[line - 1] != '\n') --line;
    if (offset - line < mul_length || std::memcmp(text + line, kMulPrefix, mul_length) != 0) continue;
    if (midpoint_count == midpoints.size()) return false;
    midpoints[midpoint_count++] = offset;
  }
  if (midpoint_count != kTemporalMidpointCount || midpoints[0] <= insertion) return false;

  std::memcpy(output, source, sm89_offset + profile.sm89_header_bytes);
  size_t destination = sm89_offset + profile.sm89_header_bytes;
  const auto append = [&](const void* bytes, size_t count) noexcept -> bool {
    if (count > profile.output_fatbin_bytes - destination) return false;
    if (count != 0) std::memcpy(output + destination, bytes, count);
    destination += count;
    return true;
  };
  const size_t temporal_input_size = std::strlen(profile.temporal_input);
  if (!append(scratch, insertion) || !append(profile.temporal_input, temporal_input_size)) return false;
  size_t source_offset = insertion;
  for (size_t index = 0; index < midpoint_count; ++index) {
    const size_t marker = midpoints[index];
    if (marker < source_offset || !append(scratch + source_offset, marker - source_offset)) return false;
    const char* scale = index < kTemporalDirectionCount ? kCurrToPrev : kPrevToCurr;
    if (!append(scale, 5)) return false;
    source_offset = marker + midpoint_length;
  }
  if (!append(scratch + source_offset, raw_size - source_offset)) return false;

  const size_t ptx_size = destination - (sm89_offset + profile.sm89_header_bytes);
  const size_t padded = (ptx_size + 7u) & ~size_t{7u};
  const size_t final_size = sm89_offset + profile.sm89_header_bytes + padded;
  if (final_size != profile.output_fatbin_bytes
      || padded > profile.output_fatbin_bytes - (sm89_offset + profile.sm89_header_bytes)) return false;
  std::memset(output + destination, 0, padded - ptx_size);
  const uint64_t padded64 = padded, flags = 0x41u, zero64 = 0;
  const uint32_t zero32 = 0;
  uint8_t* const header = output + sm89_offset;
  std::memcpy(header + 8, &padded64, sizeof(padded64));
  std::memcpy(header + 16, &zero32, sizeof(zero32));
  std::memcpy(header + 40, &flags, sizeof(flags));
  std::memcpy(header + 56, &zero64, sizeof(zero64));
  const uint64_t outer = final_size - 16u;
  std::memcpy(output + 8, &outer, sizeof(outer));
  if (!Sha256Equals(output, final_size, profile.output_fatbin_sha256)) return false;
  output_size = static_cast<uint32_t>(final_size);
  return true;
}

// Default helper for the 310.9 temporal payload (SDK and driver OTA builds).
inline bool BuildTemporalFatbin(const uint8_t* source, uint8_t* scratch, size_t scratch_size,
                                uint8_t* output, size_t output_capacity, uint32_t& output_size) noexcept {
  return BuildTemporalFatbin(source, scratch, scratch_size, output, output_capacity, output_size, kTemporal3109);
}

// The plugin's compiled ceiling clamp is `mov edx, 5; cmp ecx, edx; cmovb
// edx, ecx`. Turning only the cmov destination into edx (ModRM D1 -> D2) stops
// it lowering the compiled maximum while leaving the immediate as the hard
// bound. Compiled bounds 5 and 3 are recognized uniquely; 1 is not patched.
inline bool ScanGenericPluginCeiling(const ParsedImage& image, uint32_t& ceiling_rva,
                                     uint32_t& compiled_maximum) noexcept {
  uint32_t matched5 = 0, matched3 = 0;
  const size_t count5 = CountExecPattern(image, kPluginCeilingBefore, sizeof(kPluginCeilingBefore),
                                         UINT32_MAX, matched5);
  const size_t count3 = CountExecPattern(image, kPluginCeiling3Before, sizeof(kPluginCeiling3Before),
                                         UINT32_MAX, matched3);
  if (count5 == 1 && count3 == 0) {
    ceiling_rva = matched5;
    compiled_maximum = 5;
    return true;
  }
  if (count3 == 1 && count5 == 0) {
    ceiling_rva = matched3;
    compiled_maximum = 3;
    return true;
  }
  return false;
}

struct PluginPlan {
  const PluginProfile* profile = nullptr;  // exact table match, or nullptr for the structural contract
  uint32_t ceiling_rva = 0;
  uint32_t compiled_maximum = 0;
  uint64_t code_hash = 0;
};

inline bool InspectPluginImage(const ParsedImage& image, PluginPlan& plan) noexcept {
  plan = {};
  if (image.base == nullptr || image.bytes < sizeof(IMAGE_NT_HEADERS64)
      || image.nt.OptionalHeader.SizeOfImage != image.bytes) return false;
  uint64_t code_hash = 0;
  if (!ExecutableCodeHash(image, code_hash)) return false;
  const PluginProfile* profile = nullptr;
  for (const auto& candidate : kPluginProfiles) {
    if (candidate.timestamp == image.nt.FileHeader.TimeDateStamp
        && candidate.image_size == static_cast<uint32_t>(image.bytes)
        && candidate.code_hash == code_hash) {
      profile = &candidate;
      break;
    }
  }
  if (profile != nullptr) {
    if (!BytesMatch(image, profile->ceiling_rva, kPluginCeilingBefore, sizeof(kPluginCeilingBefore))) return false;
    uint32_t matched = 0;
    if (CountExecPattern(image, kPluginCeilingBefore, sizeof(kPluginCeilingBefore), profile->ceiling_rva, matched) != 1
        || matched != profile->ceiling_rva) return false;
    plan.profile = profile;
    plan.ceiling_rva = profile->ceiling_rva;
    plan.compiled_maximum = 5;
    plan.code_hash = code_hash;
    return true;
  }
  bool plugin_export = false;
  if (!HasExport(image, "slGetPluginFunction", plugin_export) || !plugin_export) return false;
  uint32_t ceiling = 0, compiled = 0;
  if (!ScanGenericPluginCeiling(image, ceiling, compiled)) return false;
  plan.ceiling_rva = ceiling;
  plan.compiled_maximum = compiled;
  plan.code_hash = code_hash;
  return true;
}

inline bool InspectPluginImage(const ParsedImage& image) noexcept {
  PluginPlan plan{};
  return InspectPluginImage(image, plan);
}

// ------------------------------------------------------------- platform
struct DeviceCapability {
  int major = 0;
  int minor = 0;
};

enum class DeviceListClass : uint8_t {
  kEmpty = 0,
  kAdaOnly,
  kMixedAda,
  kNonAda,
};

inline DeviceListClass ClassifyDeviceList(const DeviceCapability* devices, size_t count) noexcept {
  if (devices == nullptr || count == 0) return DeviceListClass::kEmpty;
  bool ada = false;
  bool other = false;
  for (size_t index = 0; index < count; ++index) {
    if (devices[index].major == 8 && devices[index].minor == 9) {
      ada = true;
    } else {
      other = true;
    }
  }
  if (!ada) return DeviceListClass::kNonAda;
  return other ? DeviceListClass::kMixedAda : DeviceListClass::kAdaOnly;
}

inline bool AllDevicesAreAda(const DeviceCapability* devices, size_t count) noexcept {
  return ClassifyDeviceList(devices, count) == DeviceListClass::kAdaOnly;
}

// RTX 30 (Ampere consumer/datacenter workstation) is sm_86; RTX 20 (Turing)
// is sm_75. A process-wide kernel preparation targets one SM family, so a
// legacy decision before the first device requires every CUDA device to belong
// to the same pre-Ada family.
inline bool AllDevicesAreAmpere(const DeviceCapability* devices, size_t count) noexcept {
  if (devices == nullptr || count == 0) return false;
  for (size_t index = 0; index < count; ++index) {
    if (devices[index].major != 8 || devices[index].minor != 6) return false;
  }
  return true;
}

inline bool AllDevicesAreTuring(const DeviceCapability* devices, size_t count) noexcept {
  if (devices == nullptr || count == 0) return false;
  for (size_t index = 0; index < count; ++index) {
    if (devices[index].major != 7 || devices[index].minor != 5) return false;
  }
  return true;
}

inline bool AllDevicesArePreAda(const DeviceCapability* devices, size_t count) noexcept {
  if (devices == nullptr || count == 0) return false;
  for (size_t index = 0; index < count; ++index) {
    const bool ampere = devices[index].major == 8 && devices[index].minor == 6;
    const bool turing = devices[index].major == 7 && devices[index].minor == 5;
    if (!ampere && !turing) return false;
  }
  return true;
}

enum PlatformReason : uint8_t {
  kReasonUnavailable = 0,
  kReasonCudaInitFailed,
  kReasonNoDevices,
  kReasonQueryFailed,
  kReasonNonAda,
  kReasonMixedAda,
  kReasonAdaOnly,
  kReasonActiveAdapterAda,
  kReasonActiveAdapterNonAda,
  kReasonActiveAdapterNoMatch,
  kReasonActiveAdapterAmbiguous,
  kReasonAdapterConflict,
  kReasonAmpereOnly,
  kReasonTuringOnly,
  kReasonMixedPreAda,
  kReasonActiveAdapterAmpere,
  kReasonActiveAdapterTuring,
};

inline std::atomic_uint8_t g_platform_reason{kReasonUnavailable};
inline std::atomic_uint32_t g_platform_device_count{0};
inline std::atomic_uint32_t g_platform_ada_count{0};
inline std::atomic<int> g_platform_other_major{0};
inline std::atomic<int> g_platform_other_minor{0};

inline const char* PlatformReasonName(uint8_t reason) noexcept {
  switch (reason) {
    case kReasonAdaOnly: return "ada-only";
    case kReasonMixedAda: return "mixed-ada-other";
    case kReasonNonAda: return "non-ada";
    case kReasonNoDevices: return "no-cuda-devices";
    case kReasonCudaInitFailed: return "cuda-init-failed";
    case kReasonQueryFailed: return "cuda-query-failed";
    case kReasonActiveAdapterAda: return "active-adapter-ada";
    case kReasonActiveAdapterNonAda: return "active-adapter-non-ada";
    case kReasonActiveAdapterNoMatch: return "active-adapter-no-cuda-match";
    case kReasonActiveAdapterAmbiguous: return "active-adapter-ambiguous";
    case kReasonAdapterConflict: return "adapter-conflict";
    case kReasonAmpereOnly: return "ampere-only";
    case kReasonTuringOnly: return "turing-only";
    case kReasonMixedPreAda: return "mixed-pre-ada-family";
    case kReasonActiveAdapterAmpere: return "active-adapter-ampere";
    case kReasonActiveAdapterTuring: return "active-adapter-turing";
    case kReasonUnavailable:
    default: return "no-cuda-driver";
  }
}

inline void SetPlatformDetection(uint8_t reason, uint32_t count = 0, uint32_t ada = 0,
                                 int other_major = 0, int other_minor = 0) noexcept {
  g_platform_reason.store(reason, std::memory_order_relaxed);
  g_platform_device_count.store(count, std::memory_order_relaxed);
  g_platform_ada_count.store(ada, std::memory_order_relaxed);
  g_platform_other_major.store(other_major, std::memory_order_relaxed);
  g_platform_other_minor.store(other_minor, std::memory_order_relaxed);
}

inline bool LuidEqual(const LUID& left, const LUID& right) noexcept {
  return left.LowPart == right.LowPart && left.HighPart == right.HighPart;
}

inline bool LuidZero(const LUID& luid) noexcept {
  return luid.LowPart == 0 && luid.HighPart == 0;
}

// One CUDA device as reported by cuDeviceGetLuid/cuDeviceComputeCapability.
// node_mask is the CUdevice's single-node mask; anything other than 1 cannot
// identify one adapter unambiguously.
struct CudaDeviceInfo {
  LUID luid{};
  uint32_t node_mask = 0;
  DeviceCapability capability{};
  bool luid_valid = false;
};

enum class ActiveAdapterKind : uint8_t {
  kAda = 0,
  kNonAda,
  kNoMatch,
  kAmbiguous,
  kInvalidLuid,
  kUnavailable,
  kAmpere,
  kTuring,
};

struct ActiveAdapterResolution {
  ActiveAdapterKind kind = ActiveAdapterKind::kUnavailable;
  DeviceCapability capability{};
  uint32_t matches = 0;
};

// Resolve the observed render adapter by its exact LUID. A missing CUDA LUID,
// duplicate match or multi-node device fails closed instead of guessing.
inline ActiveAdapterResolution ResolveActiveAdapter(const LUID& adapter,
    const CudaDeviceInfo* devices, size_t count) noexcept {
  ActiveAdapterResolution result{};
  if (LuidZero(adapter)) {
    result.kind = ActiveAdapterKind::kInvalidLuid;
    return result;
  }
  if (devices == nullptr || count == 0) {
    result.kind = ActiveAdapterKind::kNoMatch;
    return result;
  }
  bool all_luids = true;
  uint32_t matches = 0;
  DeviceCapability matched{};
  bool multi_node = false;
  for (size_t index = 0; index < count; ++index) {
    if (!devices[index].luid_valid) {
      all_luids = false;
      continue;
    }
    if (!LuidEqual(devices[index].luid, adapter)) continue;
    ++matches;
    matched = devices[index].capability;
    if (devices[index].node_mask != 1) multi_node = true;
  }
  result.matches = matches;
  if (!all_luids) {
    result.kind = ActiveAdapterKind::kUnavailable;
    return result;
  }
  if (matches == 0) {
    result.kind = ActiveAdapterKind::kNoMatch;
    return result;
  }
  if (matches > 1 || multi_node) {
    result.kind = ActiveAdapterKind::kAmbiguous;
    return result;
  }
  result.capability = matched;
  if (matched.major == 8 && matched.minor == 9) {
    result.kind = ActiveAdapterKind::kAda;
  } else if (matched.major == 8 && matched.minor == 6) {
    result.kind = ActiveAdapterKind::kAmpere;
  } else if (matched.major == 7 && matched.minor == 5) {
    result.kind = ActiveAdapterKind::kTuring;
  } else {
    result.kind = ActiveAdapterKind::kNonAda;
  }
  return result;
}

using CuInit = int(WINAPI*)(unsigned int);
using CuDeviceGetCount = int(WINAPI*)(int*);
using CuDeviceGet = int(WINAPI*)(int*, int);
using CuDeviceComputeCapability = int(WINAPI*)(int*, int*, int);
using CuDeviceGetLuid = int(WINAPI*)(char*, unsigned int*, int);

constexpr size_t kMaxCudaDevices = 64;

struct CudaSnapshot {
  bool queried = false;
  bool luids_complete = false;
  uint8_t failure_reason = kReasonUnavailable;
  uint32_t count = 0;
  uint32_t ada_count = 0;
  int other_major = 0;
  int other_minor = 0;
  DeviceListClass list_class = DeviceListClass::kEmpty;
  std::array<CudaDeviceInfo, kMaxCudaDevices> devices{};
};

inline CudaSnapshot QueryCudaDevices() noexcept {
  CudaSnapshot snapshot{};
  HMODULE cuda = LoadLibraryExW(L"nvcuda.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (cuda == nullptr) return snapshot;
  const auto initialize = reinterpret_cast<CuInit>(GetProcAddress(cuda, "cuInit"));
  const auto get_count = reinterpret_cast<CuDeviceGetCount>(GetProcAddress(cuda, "cuDeviceGetCount"));
  const auto get_device = reinterpret_cast<CuDeviceGet>(GetProcAddress(cuda, "cuDeviceGet"));
  const auto get_capability = reinterpret_cast<CuDeviceComputeCapability>(GetProcAddress(cuda, "cuDeviceComputeCapability"));
  const auto get_luid = reinterpret_cast<CuDeviceGetLuid>(GetProcAddress(cuda, "cuDeviceGetLuid"));
  if (initialize && get_count && get_device && get_capability) {
    if (initialize(0) != 0) {
      snapshot.failure_reason = kReasonCudaInitFailed;
    } else {
      int count = 0;
      if (get_count(&count) != 0 || count <= 0) {
        snapshot.failure_reason = kReasonNoDevices;
      } else if (static_cast<size_t>(count) > snapshot.devices.size()) {
        snapshot.failure_reason = kReasonQueryFailed;
      } else {
        bool complete = true;
        bool luids = get_luid != nullptr;
        for (int ordinal = 0; ordinal < count; ++ordinal) {
          int device = 0;
          auto& entry = snapshot.devices[static_cast<size_t>(ordinal)];
          if (get_device(&device, ordinal) != 0
              || get_capability(&entry.capability.major, &entry.capability.minor, device) != 0) {
            complete = false;
            break;
          }
          if (get_luid != nullptr) {
            char bytes[sizeof(LUID)]{};
            unsigned int nodes = 0;
            if (get_luid(bytes, &nodes, device) == 0 && nodes != 0) {
              std::memcpy(&entry.luid, bytes, sizeof(LUID));
              entry.node_mask = nodes;
              entry.luid_valid = true;
            } else {
              luids = false;
            }
          }
        }
        if (!complete) {
          snapshot.failure_reason = kReasonQueryFailed;
        } else {
          snapshot.queried = true;
          snapshot.luids_complete = luids;
          snapshot.count = static_cast<uint32_t>(count);
          std::array<DeviceCapability, kMaxCudaDevices> capabilities{};
          for (int ordinal = 0; ordinal < count; ++ordinal) {
            const auto& capability = snapshot.devices[static_cast<size_t>(ordinal)].capability;
            capabilities[static_cast<size_t>(ordinal)] = capability;
            if (capability.major == 8 && capability.minor == 9) {
              ++snapshot.ada_count;
            } else if (snapshot.other_major == 0 && snapshot.other_minor == 0) {
              snapshot.other_major = capability.major;
              snapshot.other_minor = capability.minor;
            }
          }
          snapshot.list_class = ClassifyDeviceList(capabilities.data(), static_cast<size_t>(count));
          if (snapshot.list_class == DeviceListClass::kAdaOnly) {
            snapshot.failure_reason = kReasonAdaOnly;
          } else if (AllDevicesAreAmpere(capabilities.data(), static_cast<size_t>(count))) {
            snapshot.failure_reason = kReasonAmpereOnly;
          } else if (AllDevicesAreTuring(capabilities.data(), static_cast<size_t>(count))) {
            snapshot.failure_reason = kReasonTuringOnly;
          } else if (AllDevicesArePreAda(capabilities.data(), static_cast<size_t>(count))) {
            snapshot.failure_reason = kReasonMixedPreAda;
          } else {
            snapshot.failure_reason = snapshot.list_class == DeviceListClass::kMixedAda
                ? kReasonMixedAda : kReasonNonAda;
          }
        }
      }
    }
  }
  FreeLibrary(cuda);
  return snapshot;
}


inline bool NameContains(const wchar_t* text, size_t length, const wchar_t* needle) noexcept {
  if (!text || !needle || *needle == L'\0') return false;
  size_t needle_length = 0;
  while (needle[needle_length] != L'\0') ++needle_length;
  if (needle_length > length) return false;
  for (size_t start = 0; start + needle_length <= length; ++start) {
    size_t index = 0;
    for (; index < needle_length; ++index) {
      wchar_t value = text[start + index];
      if (value >= L'A' && value <= L'Z') value = static_cast<wchar_t>(value - L'A' + L'a');
      if (value != needle[index]) break;
    }
    if (index == needle_length) return true;
  }
  return false;
}

inline bool IsProviderPath(const wchar_t* path, size_t length) noexcept {
  return NameContains(path, length, L"nvngx_dlssg") || NameContains(path, length, L"\\models\\dlssg\\");
}

inline bool IsPluginPath(const wchar_t* path, size_t length) noexcept {
  return NameContains(path, length, L"sl.dlss_g") || NameContains(path, length, L"\\models\\sl_dlss_g_");
}

struct UnicodeName {
  USHORT length = 0;
  USHORT maximum = 0;
  wchar_t* buffer = nullptr;
};

struct DllLoadedData {
  ULONG flags = 0;
  const UnicodeName* full_name = nullptr;
  const UnicodeName* base_name = nullptr;
  void* base = nullptr;
  ULONG image_size = 0;
};

union DllNotificationData {
  DllLoadedData loaded;
  DllLoadedData unloaded;
};

using DllNotificationFunction = void(CALLBACK*)(ULONG, const DllNotificationData*, void*);
using LdrRegisterDllNotificationFn = LONG(NTAPI*)(ULONG, DllNotificationFunction, void*, void**);
using LdrUnregisterDllNotificationFn = LONG(NTAPI*)(void*);

// ------------------------------------------------------------ patch engine
struct CodeEdit {
  uint32_t rva;
  std::array<uint8_t, 4> before{};
  std::array<uint8_t, 4> after{};
  uint8_t size = 0;
};

inline bool ApplyCodeEdit(HMODULE module, const CodeEdit& edit) noexcept {
  if (module == nullptr || edit.size == 0 || edit.size > edit.before.size()) return false;
  uint8_t* const address = reinterpret_cast<uint8_t*>(module) + edit.rva;
  MEMORY_BASIC_INFORMATION memory{};
  if (VirtualQuery(address, &memory, sizeof(memory)) != sizeof(memory)
      || memory.AllocationBase != module || memory.State != MEM_COMMIT || memory.Type != MEM_IMAGE) return false;
  const auto offset = static_cast<size_t>(address - static_cast<uint8_t*>(memory.BaseAddress));
  if (offset >= memory.RegionSize || edit.size > memory.RegionSize - offset) return false;
  const DWORD old_protection = memory.Protect & 0xFFu;
  if (old_protection != PAGE_EXECUTE_READ && old_protection != PAGE_EXECUTE) return false;
  if (std::memcmp(address, edit.before.data(), edit.size) != 0) return false;
  DWORD changed = 0;
  if (!VirtualProtect(address, edit.size, PAGE_EXECUTE_READWRITE, &changed)) return false;
  std::memcpy(address, edit.after.data(), edit.size);
  FlushInstructionCache(GetCurrentProcess(), address, edit.size);
  DWORD ignored = 0;
  const bool protected_again = VirtualProtect(address, edit.size, memory.Protect, &ignored) != FALSE;
  bool applied = protected_again && std::memcmp(address, edit.after.data(), edit.size) == 0;
  if (applied) return true;
  // Roll back only our own replacement bytes.
  DWORD rollback_change = 0;
  if (VirtualProtect(address, edit.size, PAGE_EXECUTE_READWRITE, &rollback_change)) {
    std::memcpy(address, edit.before.data(), edit.size);
    FlushInstructionCache(GetCurrentProcess(), address, edit.size);
    DWORD rollback_ignored = 0;
    VirtualProtect(address, edit.size, memory.Protect, &rollback_ignored);
  }
  return false;
}

inline bool RestoreCodeEdit(HMODULE module, const CodeEdit& edit) noexcept {
  CodeEdit reverse = edit;
  reverse.before = edit.after;
  reverse.after = edit.before;
  return ApplyCodeEdit(module, reverse);
}

inline bool PublishFatbinField(HMODULE module, uint32_t field_rva, uintptr_t expected, void* replacement,
                               bool& replacement_visible) noexcept {
  replacement_visible = false;
  if (module == nullptr || replacement == nullptr) return false;
  auto* slot = reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(module) + field_rva);
  MEMORY_BASIC_INFORMATION memory{};
  if (VirtualQuery(slot, &memory, sizeof(memory)) != sizeof(memory)
      || memory.AllocationBase != module || memory.State != MEM_COMMIT || memory.Type != MEM_IMAGE) return false;
  const auto offset = static_cast<size_t>(reinterpret_cast<uint8_t*>(slot) - static_cast<uint8_t*>(memory.BaseAddress));
  if (offset > memory.RegionSize || sizeof(void*) > memory.RegionSize - offset) return false;
  uintptr_t current = 0;
  if (!SafeRead(slot, current) || current != expected) return false;
  DWORD old_protection = 0;
  if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old_protection)) return false;
  void* observed = InterlockedCompareExchangePointer(reinterpret_cast<void* volatile*>(slot), replacement,
                                                     reinterpret_cast<void*>(expected));
  if (observed != reinterpret_cast<void*>(expected)) {
    DWORD ignored = 0;
    VirtualProtect(slot, sizeof(void*), memory.Protect, &ignored);
    replacement_visible = observed == replacement;
    return replacement_visible;
  }
  DWORD ignored = 0;
  const bool protected_again = VirtualProtect(slot, sizeof(void*), memory.Protect, &ignored) != FALSE;
  uintptr_t published = 0;
  const bool visible = SafeRead(slot, published) && published == reinterpret_cast<uintptr_t>(replacement);
  replacement_visible = visible;
  if (protected_again && visible) return true;
  // Roll back if the replacement became visible.
  DWORD rollback_change = 0;
  if (VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &rollback_change)) {
    InterlockedCompareExchangePointer(reinterpret_cast<void* volatile*>(slot), reinterpret_cast<void*>(expected), replacement);
    DWORD rollback_ignored = 0;
    VirtualProtect(slot, sizeof(void*), memory.Protect, &rollback_ignored);
  }
  return false;
}

inline bool UnpublishFatbinField(HMODULE module, uint32_t field_rva, void* replacement, uintptr_t expected) noexcept {
  auto* slot = reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(module) + field_rva);
  MEMORY_BASIC_INFORMATION memory{};
  if (VirtualQuery(slot, &memory, sizeof(memory)) != sizeof(memory)
      || memory.AllocationBase != module || memory.State != MEM_COMMIT || memory.Type != MEM_IMAGE) return false;
  uintptr_t current = 0;
  if (!SafeRead(slot, current) || current != reinterpret_cast<uintptr_t>(replacement)) return false;
  DWORD old_protection = 0;
  if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old_protection)) return false;
  void* observed = InterlockedCompareExchangePointer(reinterpret_cast<void* volatile*>(slot),
                                                     reinterpret_cast<void*>(expected), replacement);
  DWORD ignored = 0;
  const bool protected_again = VirtualProtect(slot, sizeof(void*), memory.Protect, &ignored) != FALSE;
  uintptr_t restored = 0;
  return observed == replacement && protected_again && SafeRead(slot, restored) && restored == expected;
}

// -------------------------------------------------------------- bookkeeping
constexpr uint8_t kPlatformUnknown = 0, kPlatformDetecting = 1, kPlatformAda = 2, kPlatformOther = 3,
                  kPlatformPreAda = 4;
constexpr uint8_t kTargetSmNone = 0, kTargetSmTuring = 75, kTargetSmAmpere = 86, kTargetSmAda = 89;
constexpr uint8_t kSourceNone = 0, kSourceLegacy = 1, kSourceAdapter = 2, kSourceForced = 3;

inline std::atomic_uint8_t g_platform{kPlatformUnknown};
inline std::atomic_uint8_t g_platform_target{kTargetSmNone};
inline std::atomic_uint8_t g_platform_source{kSourceNone};
inline std::atomic_bool g_adapter_observed{false};
inline std::atomic_bool g_adapter_latched{false};
inline std::atomic_uint32_t g_adapter_luid_low{0};
inline std::atomic_int32_t g_adapter_luid_high{0};
inline std::atomic_bool g_adapter_conflict{false};
inline std::atomic_bool g_adapter_sm_known{false};
inline std::atomic<int> g_adapter_sm_major{0};
inline std::atomic<int> g_adapter_sm_minor{0};
inline std::atomic_uint32_t g_adapter_matches{0};
inline std::atomic_bool g_patched_any{false};
inline std::mutex g_platform_mutex;
inline std::atomic_bool g_notification_registered{false};
inline std::atomic_bool g_scan_done{false};
inline std::atomic_bool g_unrecovered{false};
inline std::atomic_uint32_t g_record_failures{0};
inline std::atomic_uint32_t g_generation{0};
inline std::atomic_uint32_t g_logged_generation{0};
inline std::atomic_bool g_platform_logged{false};
inline std::atomic_bool g_conflict_logged{false};
using LogSink = void (*)(bool warning, const char* message) noexcept;
using ActivationSink = void (*)(uint8_t target_sm) noexcept;
using UnloadSink = void (*)(uintptr_t base) noexcept;
inline std::atomic<LogSink> g_log_sink{nullptr};
inline std::atomic<ActivationSink> g_activation_sink{nullptr};
inline std::atomic<UnloadSink> g_unload_sink{nullptr};
inline std::atomic_uint8_t g_activation_notified{kTargetSmNone};
inline void* g_notification_cookie = nullptr;

// Pure process-lifetime platform decision. Legacy is the pre-device fallback
// (every CUDA device sm_89, or every device one pre-Ada family); the first
// observed adapter LUID is authoritative, and any later different adapter LUID
// is a conflict that fails closed.
struct PlatformState {
  bool resolved = false;
  bool ada = false;
  uint8_t pre_ada_sm = 0;  // kTargetSmAmpere or kTargetSmTuring while a pre-Ada target is armed
  uint8_t source = kSourceNone;
  bool adapter_observed = false;
  bool adapter_latched = false;
  LUID adapter{};
  bool conflict = false;
  uint8_t reason = kReasonUnavailable;
  DeviceCapability active{};
  bool active_known = false;
  uint32_t matches = 0;
  bool patched = false;
};

inline bool StateTargetActive(const PlatformState& state) noexcept {
  return state.ada || state.pre_ada_sm != 0;
}

inline uint8_t StateTargetSm(const PlatformState& state) noexcept {
  if (state.ada) return kTargetSmAda;
  return state.pre_ada_sm;
}

inline void SetStateTarget(PlatformState& state, uint8_t target_sm) noexcept {
  state.ada = target_sm == kTargetSmAda;
  state.pre_ada_sm = (target_sm == kTargetSmAmpere || target_sm == kTargetSmTuring) ? target_sm : 0;
}

inline void ApplyLegacyPlatform(PlatformState& state, bool ada_only, uint8_t reason,
                                uint8_t pre_ada_sm = 0) noexcept {
  if (state.source == kSourceForced || state.source == kSourceAdapter || state.resolved) return;
  state.resolved = true;
  state.ada = ada_only;
  state.pre_ada_sm = (ada_only || (pre_ada_sm != kTargetSmAmpere && pre_ada_sm != kTargetSmTuring)) ? 0 : pre_ada_sm;
  state.source = kSourceLegacy;
  state.reason = ada_only ? kReasonAdaOnly
      : state.pre_ada_sm == kTargetSmAmpere ? kReasonAmpereOnly
      : state.pre_ada_sm == kTargetSmTuring ? kReasonTuringOnly : reason;
}

inline void ApplyAdapterObservation(PlatformState& state, const LUID& adapter,
    const ActiveAdapterResolution& resolution) noexcept {
  if (state.source == kSourceForced || LuidZero(adapter)) return;
  if (state.adapter_latched) {
    if (LuidEqual(state.adapter, adapter)) return;
    // A later contradictory adapter cannot replace an already selected program.
    // Before patching, fail closed; after patching, stop further patches.
    state.conflict = true;
    if (!StateTargetActive(state) || !state.patched) {
      state.resolved = true;
      SetStateTarget(state, 0);
      state.source = kSourceAdapter;
      state.reason = kReasonAdapterConflict;
    }
    return;
  }
  state.adapter_observed = true;
  state.adapter = adapter;
  state.matches = resolution.matches;
  const auto latch = [&] {
    state.adapter_latched = true;
    if (resolution.kind == ActiveAdapterKind::kAda || resolution.kind == ActiveAdapterKind::kNonAda
        || resolution.kind == ActiveAdapterKind::kAmpere || resolution.kind == ActiveAdapterKind::kTuring) {
      state.active = resolution.capability;
      state.active_known = true;
    }
  };
  const auto target = [&](uint8_t target_sm) {
    latch();
    state.resolved = true;
    SetStateTarget(state, target_sm);
    state.source = kSourceAdapter;
  };
  switch (resolution.kind) {
    case ActiveAdapterKind::kAda:
      target(kTargetSmAda);
      state.reason = kReasonActiveAdapterAda;
      break;
    case ActiveAdapterKind::kAmpere:
      target(kTargetSmAmpere);
      state.reason = kReasonActiveAdapterAmpere;
      break;
    case ActiveAdapterKind::kTuring:
      target(kTargetSmTuring);
      state.reason = kReasonActiveAdapterTuring;
      break;
    case ActiveAdapterKind::kNonAda:
      latch();
      if (StateTargetActive(state) && state.patched) {
        state.conflict = true;
      } else {
        state.resolved = true;
        SetStateTarget(state, 0);
        state.source = kSourceAdapter;
        state.reason = kReasonActiveAdapterNonAda;
      }
      break;
    case ActiveAdapterKind::kNoMatch:
    case ActiveAdapterKind::kAmbiguous:
      // A non-CUDA / ambiguous adapter does not lock the selection: a helper
      // device on another vendor can appear before the game's NVIDIA device.
      // It still withdraws an unpatched legacy target decision so nothing is
      // patched while the active adapter is unidentified.
      state.active_known = false;
      if (StateTargetActive(state) && state.patched) break;
      state.resolved = true;
      SetStateTarget(state, 0);
      state.source = kSourceAdapter;
      state.reason = resolution.kind == ActiveAdapterKind::kNoMatch
          ? kReasonActiveAdapterNoMatch : kReasonActiveAdapterAmbiguous;
      break;
    case ActiveAdapterKind::kUnavailable:
    case ActiveAdapterKind::kInvalidLuid:
    default:
      // Without a usable per-adapter CUDA identity the legacy decision stays
      // in force; a missing optional CUDA export does not disable a pure target.
      state.matches = 0;
      break;
  }
}

// Calls the registered admission-hook installer once per armed target and
// runs any loaded-module scan requested by the same state change.
inline void NotifyActivationSink() noexcept {
  const uint8_t sm = g_platform_target.load(std::memory_order_acquire);
  const auto sink = g_activation_sink.load(std::memory_order_acquire);
  if (sink == nullptr) return;
  if (sm != kTargetSmAmpere && sm != kTargetSmTuring && sm != kTargetSmAda) return;
  uint8_t expected = g_activation_notified.load(std::memory_order_relaxed);
  while (expected != sm) {
    if (g_activation_notified.compare_exchange_weak(expected, sm, std::memory_order_acq_rel)) {
      sink(sm);
      return;
    }
  }
}

constexpr uint8_t kKindProvider = 1, kKindPlugin = 2;
constexpr uint8_t kOutcomePending = 0, kOutcomePatched = 1, kOutcomeRejected = 2, kTraceUnloaded = 3;

// One slot per currently loaded module this code has examined. Unloaded
// modules are forgotten so a reload at the same base is examined again;
// rejected builds stay recorded only while their module remains mapped.
struct ModuleSlot {
  std::atomic<uintptr_t> base{0};
  std::atomic<uint8_t> kind{0};
  std::atomic<uint8_t> outcome{kOutcomePending};
  std::atomic<uint8_t> stage{0};
  void* allocation = nullptr;  // published temporal fatbin, owned for process lifetime
  std::atomic<uint32_t> identity_timestamp{0};
  std::atomic<uint32_t> identity_size{0};
  std::atomic<uint64_t> identity_hash{0};
  // Written code sites: provider arch1 compare + count gate; plugin ceiling
  // clamp in site1. Stored so an exact or structural patch can be verified
  // without re-deriving a profile on rescan.
  std::atomic<uint32_t> patched_site1{0};
  std::atomic<uint32_t> patched_site2{0};
  // Architecture compare low byte written by the provider patch (0x90 Ada,
  // 0x60 pre-Ada); used to verify ownership on rescan without a profile.
  std::atomic_uint8_t patched_arch{0};
};
inline std::array<ModuleSlot, 32> g_slots{};

// Tiny diagnostic trail for the last module decisions (test tooling and
// failure triage). Fixed-size and lock-free so it is safe under the loader
// lock.
struct ModuleTrace {
  uintptr_t base = 0;
  uint32_t image_size = 0;
  uint8_t kind = 0;     // 1 provider, 2 plugin
  uint8_t outcome = 0;  // 1 patched, 2 rejected, 3 unloaded
  uint8_t stage = 0;    // 0 ok; failing step for rejected modules
  uint8_t reserved = 0;
  uint32_t path_length = 0;
  wchar_t path[160]{};
};
inline std::array<ModuleTrace, 64> g_trace{};
inline std::atomic_uint32_t g_trace_count{0};

inline void RecordTrace(HMODULE module, uint8_t kind, uint8_t outcome, uint8_t stage,
                        const wchar_t* path = nullptr, size_t path_length = 0) noexcept {
  const uint32_t index = g_trace_count.fetch_add(1, std::memory_order_acq_rel);
  if (index >= g_trace.size()) return;
  MEMORY_BASIC_INFORMATION memory{};
  const uint32_t image_size = VirtualQuery(module, &memory, sizeof(memory)) == sizeof(memory)
      ? static_cast<uint32_t>(memory.RegionSize) : 0;
  ModuleTrace entry{};
  entry.base = reinterpret_cast<uintptr_t>(module);
  entry.image_size = image_size;
  entry.kind = kind;
  entry.outcome = outcome;
  entry.stage = stage;
  if (path != nullptr && path_length != 0) {
    const size_t copy = (std::min)(path_length, std::size(entry.path) - 1);
    for (size_t position = 0; position < copy; ++position) entry.path[position] = path[position];
    entry.path[copy] = L'\0';
    entry.path_length = static_cast<uint32_t>(copy);
  }
  g_trace[index] = entry;
}

inline ModuleSlot* FindSlot(uintptr_t base) noexcept {
  if (base == 0) return nullptr;
  for (auto& slot : g_slots) {
    if (slot.base.load(std::memory_order_acquire) == base) return &slot;
  }
  return nullptr;
}

inline void ReleaseSlot(ModuleSlot& slot) noexcept {
  slot.kind.store(0, std::memory_order_release);
  slot.outcome.store(kOutcomePending, std::memory_order_release);
  slot.stage.store(0, std::memory_order_release);
  slot.allocation = nullptr;
  slot.patched_site1.store(0, std::memory_order_relaxed);
  slot.patched_site2.store(0, std::memory_order_relaxed);
  slot.patched_arch.store(0, std::memory_order_relaxed);
  slot.base.store(0, std::memory_order_release);  // base is the claim word; clear last
}

inline void MarkRejected(ModuleSlot& slot, HMODULE module, uint8_t kind, uint8_t stage,
                         const wchar_t* path, size_t path_length) noexcept {
  slot.stage.store(stage, std::memory_order_release);
  slot.outcome.store(kOutcomeRejected, std::memory_order_release);
  RecordTrace(module, kind, kOutcomeRejected, stage, path, path_length);
  g_generation.fetch_add(1, std::memory_order_release);
}

inline void MarkPatched(ModuleSlot& slot, HMODULE module, uint8_t kind, uint64_t identity_hash,
                        uint32_t site1_rva, uint32_t site2_rva, void* allocation,
                        const wchar_t* path, size_t path_length, uint8_t expected_arch = 0) noexcept {
  g_patched_any.store(true, std::memory_order_release);
  slot.identity_hash.store(identity_hash, std::memory_order_relaxed);
  slot.patched_site1.store(site1_rva, std::memory_order_relaxed);
  slot.patched_site2.store(site2_rva, std::memory_order_relaxed);
  slot.patched_arch.store(expected_arch, std::memory_order_relaxed);
  slot.allocation = allocation;
  slot.stage.store(0, std::memory_order_release);
  slot.outcome.store(kOutcomePatched, std::memory_order_release);
  RecordTrace(module, kind, kOutcomePatched, 0, path, path_length);
  g_generation.fetch_add(1, std::memory_order_release);
}

// Toolhelp snapshot entries and GetModuleHandleW results do not hold a loader
// reference. A transient NGX provider or Streamline plug-in can unmap (and its
// base be reused) between enumeration and inspection. Callers outside the
// loader lock hold one temporary reference across path lookup, inspection and
// publication; loader-notification callbacks run under the loader lock and
// must not take or drop references there.
class ScopedModuleReference {
 public:
  explicit ScopedModuleReference(HMODULE module) noexcept {
    HMODULE retained = nullptr;
    if (module != nullptr
        && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                              reinterpret_cast<LPCWSTR>(module), &retained)
        && retained == module) {
      module_ = retained;
    } else if (retained != nullptr) {
      FreeLibrary(retained);
    }
  }
  ~ScopedModuleReference() {
    if (module_ != nullptr) FreeLibrary(module_);
  }
  ScopedModuleReference(const ScopedModuleReference&) = delete;
  ScopedModuleReference& operator=(const ScopedModuleReference&) = delete;
  explicit operator bool() const noexcept { return module_ != nullptr; }
  HMODULE get() const noexcept { return module_; }

 private:
  HMODULE module_ = nullptr;
};

inline bool MappedImage(HMODULE module, ParsedImage& image) noexcept {
  image = {};
  if (module == nullptr) return false;
  MEMORY_BASIC_INFORMATION memory{};
  if (VirtualQuery(module, &memory, sizeof(memory)) != sizeof(memory)
      || memory.AllocationBase != module || memory.State != MEM_COMMIT || memory.Type != MEM_IMAGE) return false;
  IMAGE_DOS_HEADER dos{};
  if (!SafeRead(module, dos) || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0
      || dos.e_lfanew > 0x100000) return false;
  IMAGE_NT_HEADERS64 nt{};
  if (!SafeRead(reinterpret_cast<const uint8_t*>(module) + dos.e_lfanew, nt)
      || nt.Signature != IMAGE_NT_SIGNATURE || nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC
      || nt.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64
      || nt.OptionalHeader.SizeOfImage < sizeof(IMAGE_NT_HEADERS64)
      || nt.OptionalHeader.SizeOfImage > 256u * 1024u * 1024u) return false;
  return ParseImage(reinterpret_cast<const uint8_t*>(module), nt.OptionalHeader.SizeOfImage, image);
}

// Returns a claimed slot when the module should be examined, or nullptr when
// the module is already handled, is being handled, or no slot is free. A stale
// record is dropped when its module was unloaded or its patched bytes are
// gone, so a reload at the same base is patched again. A published temporal
// fatbin is never freed here: descriptor tables in a mapped image may still
// reference it until that module is unmapped, and the buffer is small.
inline ModuleSlot* PrepareSlot(HMODULE module, uint8_t kind) noexcept {
  const auto base = reinterpret_cast<uintptr_t>(module);
  if (base == 0) return nullptr;
  if (ModuleSlot* existing = FindSlot(base)) {
    const uint8_t current_kind = existing->kind.load(std::memory_order_acquire);
    const uint8_t outcome = existing->outcome.load(std::memory_order_acquire);
    if (current_kind == 0 || outcome == kOutcomePending) return nullptr;
    bool still_owned = false;
    if (outcome == kOutcomePatched && current_kind == kind) {
      ParsedImage image{};
      const uint32_t site1 = existing->patched_site1.load(std::memory_order_relaxed);
      const uint32_t site2 = existing->patched_site2.load(std::memory_order_relaxed);
      if (site1 != 0 && MappedImage(module, image)) {
        if (kind == kKindPlugin) {
          uint8_t byte = 0;
          still_owned = RangeBytes(image, site1 + 9, 1, &byte) && byte == kPluginPatchedByte;
        } else {
          uint8_t arch = 0;
          const uint8_t expected_arch = existing->patched_arch.load(std::memory_order_relaxed);
          still_owned = site2 != 0 && expected_arch != 0
              && RangeBytes(image, site1 + 2, 1, &arch) && arch == expected_arch
              && BytesMatch(image, site2 + 2, kGateAfter, sizeof(kGateAfter));
        }
      }
    }
    if (still_owned) return nullptr;
    ReleaseSlot(*existing);
  }
  for (auto& candidate : g_slots) {
    uintptr_t expected = 0;
    if (!candidate.base.compare_exchange_strong(expected, base, std::memory_order_acq_rel,
                                                std::memory_order_acquire)) {
      if (expected == base) return nullptr;
      continue;
    }
    candidate.kind.store(0, std::memory_order_release);
    candidate.outcome.store(kOutcomePending, std::memory_order_release);
    candidate.stage.store(0, std::memory_order_release);
    candidate.allocation = nullptr;
    candidate.identity_timestamp.store(0, std::memory_order_relaxed);
    candidate.identity_size.store(0, std::memory_order_relaxed);
    candidate.identity_hash.store(0, std::memory_order_relaxed);
    candidate.patched_site1.store(0, std::memory_order_relaxed);
    candidate.patched_site2.store(0, std::memory_order_relaxed);
    candidate.patched_arch.store(0, std::memory_order_relaxed);
    candidate.kind.store(kind, std::memory_order_release);
    return &candidate;
  }
  g_record_failures.fetch_add(1, std::memory_order_relaxed);
  return nullptr;
}

inline void PreAdaKernelLog(const char* message, bool warning) noexcept {
  if (message == nullptr) return;
  char text[768]{};
  std::snprintf(text, sizeof(text), "Streamline MFG unlock: pre-Ada kernel: %s", message);
  if (const auto sink = g_log_sink.load(std::memory_order_acquire)) {
    try {
      sink(warning, text);
    } catch (...) {
    }
  }
}

inline void PreAdaAdmissionLog(const char* message, bool warning) noexcept {
  if (message == nullptr) return;
  char text[768]{};
  std::snprintf(text, sizeof(text), "Streamline MFG unlock: pre-Ada: %s", message);
  if (const auto sink = g_log_sink.load(std::memory_order_acquire)) {
    try {
      sink(warning, text);
    } catch (...) {
    }
  }
}

// The provider's own requirements records store the frame-generation minimum
// architecture as one `mov dword [rsp+disp], imm32` next to the feature id.
// Matching the two exact eight-byte stores mirrors the reviewed pre-Ada
// admission work (dashdogy/MFG-Unlocker, mavismmg/MFGAdaUnlock-RenoDx); an
// absent or ambiguous shape is left untouched.
inline size_t FindRequirementsArchitectureImm(const uint8_t* code, size_t size) noexcept {
  if (code == nullptr || size < 8) return SIZE_MAX;
  size_t found = SIZE_MAX;
  unsigned architectures = 0;
  for (size_t i = 0; i + 8 <= size; ++i) {
    if (code[i] != 0xC7 || code[i + 1] != 0x44 || code[i + 2] != 0x24) continue;
    const uint32_t value = static_cast<uint32_t>(code[i + 4]) | (static_cast<uint32_t>(code[i + 5]) << 8)
        | (static_cast<uint32_t>(code[i + 6]) << 16) | (static_cast<uint32_t>(code[i + 7]) << 24);
    if (value != 0x190 && value != 0x170 && value != 0x160) continue;
    ++architectures;
    const uint8_t feature_disp = static_cast<uint8_t>(code[i + 3] - 4);
    for (size_t j = 0; j + 8 <= i; ++j) {
      if (code[j] == 0xC7 && code[j + 1] == 0x44 && code[j + 2] == 0x24 && code[j + 3] == feature_disp
          && code[j + 4] == 0x0B && code[j + 5] == 0 && code[j + 6] == 0 && code[j + 7] == 0) {
        found = i + 4;
      }
    }
  }
  return architectures == 1 ? found : SIZE_MAX;
}

inline void LowerPreAdaRequirementsRecords(HMODULE module) noexcept {
  for (const char* name : {"NVSDK_NGX_D3D11_GetFeatureRequirements", "NVSDK_NGX_D3D12_GetFeatureRequirements",
                           "NVSDK_NGX_VULKAN_GetFeatureRequirements"}) {
    auto* code = reinterpret_cast<uint8_t*>(GetProcAddress(module, name));
    if (code == nullptr) continue;
    DWORD64 image = 0;
    const auto* function = RtlLookupFunctionEntry(reinterpret_cast<DWORD64>(code), &image, nullptr);
    if (function == nullptr || image != reinterpret_cast<DWORD64>(module)) continue;
    const uint64_t offset = reinterpret_cast<DWORD64>(code) - image;
    if (function->EndAddress <= offset) continue;
    const size_t size = (std::min)(static_cast<size_t>(function->EndAddress - offset), size_t{0x600});
    uint8_t buffer[0x600]{};
    if (size < 8 || !SafeCopy(buffer, code, size)) continue;
    const size_t at = FindRequirementsArchitectureImm(buffer, size);
    if (at == SIZE_MAX || at + 4 > size) continue;
    uint32_t record = 0;
    std::memcpy(&record, buffer + at, sizeof(record));
    if (record != 0x190) continue;
    const CodeEdit edit{.rva = static_cast<uint32_t>(offset + at),
                        .before = {0x90, 0x01, 0x00, 0x00},
                        .after = {0x60, 0x01, 0x00, 0x00}, .size = 4};
    ApplyCodeEdit(module, edit);
  }
}

// Provider preparation for pre-Ada targets: retarget the sm_89 PTX payloads
// (and hide their cubins), apply the temporal (midpoint) correction to the
// retargeted interpolation kernel, then lower the multi-frame gate to the
// Turing architecture id (0x160) so 3x-6x are advertised. Every committed step
// is rolled back if a later one fails. The provider must still be pristine
// for the initial inspection; the vendored preparation owns the kernel edits.
inline bool PreparePreAdaProvider(HMODULE module, ModuleSlot& slot, const ProviderPlan& plan,
                                  const wchar_t* path, size_t path_length) noexcept {
  const uint8_t sm = g_platform_target.load(std::memory_order_acquire);
  if (sm != kTargetSmTuring && sm != kTargetSmAmpere) {
    MarkRejected(slot, module, kKindProvider, 7, path, path_length);
    return false;
  }
  mfgunlock::ampere::architecture::Configure(sm == kTargetSmTuring
      ? mfgunlock::ampere::Architecture::kTuring : mfgunlock::ampere::Architecture::kAmpere);
  mfgunlock::ampere::provider::g_startup_log_observer.store(&PreAdaKernelLog, std::memory_order_relaxed);
  slot.identity_hash.store(plan.code_hash, std::memory_order_relaxed);
  if (!mfgunlock::ampere::provider::PrepareProvider(module)) {
    MarkRejected(slot, module, kKindProvider, 7, path, path_length);
    return false;
  }
  std::vector<mfgunlock::ampere::midpoint::Patch> patches;
  void* allocation = nullptr;
  std::string detail;
  if (!mfgunlock::ampere::midpoint::Apply(module, patches, allocation, detail)) {
    char line[512]{};
    std::snprintf(line, sizeof(line), "temporal correction unavailable: %s", detail.c_str());
    PreAdaKernelLog(line, true);
    const bool provider_restored = mfgunlock::ampere::provider::RestoreProvider(module);
    bool temporal_restored = true;
    if (allocation != nullptr || !patches.empty()) {
      temporal_restored = mfgunlock::ampere::midpoint::Restore(patches, allocation);
    }
    if (!provider_restored || !temporal_restored) g_unrecovered.store(true, std::memory_order_release);
    MarkRejected(slot, module, kKindProvider, 8, path, path_length);
    return false;
  }
  std::array<CodeEdit, 3> edits{};
  edits[0] = {.rva = plan.arch1_rva + 2, .before = {0xb0}, .after = {0x60}, .size = 1};
  edits[1] = {.rva = plan.arch2_rva + 1, .before = {0xb0}, .after = {0x60}, .size = 1};
  edits[2] = {.rva = plan.gate_rva + 2, .before = {0x0f, 0x84},
              .after = {kGateAfter[0], kGateAfter[1]}, .size = 2};
  size_t applied = 0;
  for (; applied < edits.size(); ++applied) {
    if (!ApplyCodeEdit(module, edits[applied])) break;
  }
  if (applied != edits.size()) {
    bool code_restored = true;
    while (applied-- > 0) {
      if (!RestoreCodeEdit(module, edits[applied])) code_restored = false;
    }
    const bool temporal_restored = mfgunlock::ampere::midpoint::Restore(patches, allocation);
    const bool provider_restored = mfgunlock::ampere::provider::RestoreProvider(module);
    if (!code_restored || !temporal_restored || !provider_restored) {
      g_unrecovered.store(true, std::memory_order_release);
    }
    MarkRejected(slot, module, kKindProvider, 9, path, path_length);
    return false;
  }
  LowerPreAdaRequirementsRecords(module);
  MarkPatched(slot, module, kKindProvider, plan.code_hash, plan.arch1_rva, plan.gate_rva, allocation,
              path, path_length, 0x60);
  return true;
}

// TryPatchProvider/TryPatchPlugin require their module to stay mapped for the
// whole call: either a loader-notification callback (loader lock held) or a
// ScopedModuleReference taken by the caller before path-based classification.
inline bool TryPatchProvider(HMODULE module, const wchar_t* path = nullptr, size_t path_length = 0) noexcept {
  const uint8_t platform = g_platform.load(std::memory_order_acquire);
  const bool ada = platform == kPlatformAda;
  const uint8_t pre_ada_sm = platform == kPlatformPreAda ? g_platform_target.load(std::memory_order_acquire) : 0;
  const bool pre_ada = pre_ada_sm == kTargetSmAmpere || pre_ada_sm == kTargetSmTuring;
  if ((!ada && !pre_ada) || g_adapter_conflict.load(std::memory_order_acquire)) return false;
  ModuleSlot* slot = PrepareSlot(module, kKindProvider);
  if (slot == nullptr) return false;
  ParsedImage image;
  if (!MappedImage(module, image)) {
    ReleaseSlot(*slot);
    return false;
  }
  slot->identity_timestamp.store(image.nt.FileHeader.TimeDateStamp, std::memory_order_relaxed);
  slot->identity_size.store(static_cast<uint32_t>(image.bytes), std::memory_order_relaxed);
  ProviderPlan plan;
  const bool inspected = pre_ada ? InspectPreAdaProviderImage(image, plan) : InspectProviderImage(image, plan);
  if (!inspected) {
    uint64_t code_hash = 0;
    if (ExecutableCodeHash(image, code_hash)) slot->identity_hash.store(code_hash, std::memory_order_relaxed);
    MarkRejected(*slot, module, kKindProvider, 1, path, path_length);
    return false;
  }
  if (pre_ada) return PreparePreAdaProvider(module, *slot, plan, path, path_length);
  uint8_t* scratch = static_cast<uint8_t*>(VirtualAlloc(nullptr, kSm89RawBytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
  uint8_t* output = static_cast<uint8_t*>(VirtualAlloc(nullptr, kOutputFatbinBytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
  if (scratch == nullptr || output == nullptr) {
    if (scratch != nullptr) VirtualFree(scratch, 0, MEM_RELEASE);
    if (output != nullptr) VirtualFree(output, 0, MEM_RELEASE);
    slot->identity_hash.store(plan.code_hash, std::memory_order_relaxed);
    MarkRejected(*slot, module, kKindProvider, 2, path, path_length);
    return false;
  }
  uint32_t rebuilt_size = 0;
  if (plan.temporal == nullptr
      || !BuildTemporalFatbin(image.base + plan.fatbin_rva, scratch, kSm89RawBytes, output, kOutputFatbinBytes,
                              rebuilt_size, *plan.temporal)) {
    VirtualFree(scratch, 0, MEM_RELEASE);
    VirtualFree(output, 0, MEM_RELEASE);
    slot->identity_hash.store(plan.code_hash, std::memory_order_relaxed);
    MarkRejected(*slot, module, kKindProvider, 3, path, path_length);
    return false;
  }
  VirtualFree(scratch, 0, MEM_RELEASE);
  DWORD ignored = 0;
  if (!VirtualProtect(output, rebuilt_size, PAGE_READONLY, &ignored)) {
    VirtualFree(output, 0, MEM_RELEASE);
    slot->identity_hash.store(plan.code_hash, std::memory_order_relaxed);
    MarkRejected(*slot, module, kKindProvider, 4, path, path_length);
    return false;
  }

  std::array<CodeEdit, 3> edits{};
  edits[0] = {.rva = plan.arch1_rva + 2, .before = {0xb0}, .after = {0x90}, .size = 1};
  edits[1] = {.rva = plan.arch2_rva + 1, .before = {0xb0}, .after = {0x90}, .size = 1};
  edits[2] = {.rva = plan.gate_rva + 2, .before = {0x0f, 0x84},
              .after = {kGateAfter[0], kGateAfter[1]}, .size = 2};
  size_t applied = 0;
  for (; applied < edits.size(); ++applied) {
    if (!ApplyCodeEdit(module, edits[applied])) break;
  }
  const auto rollback_code = [&](size_t count) noexcept {
    bool restored = true;
    while (count-- > 0) {
      if (!RestoreCodeEdit(module, edits[count])) restored = false;
    }
    if (!restored) g_unrecovered.store(true, std::memory_order_release);
    return restored;
  };
  if (applied != edits.size()) {
    rollback_code(applied);
    VirtualFree(output, 0, MEM_RELEASE);
    slot->identity_hash.store(plan.code_hash, std::memory_order_relaxed);
    MarkRejected(*slot, module, kKindProvider, 5, path, path_length);
    return false;
  }

  const uintptr_t base_address = reinterpret_cast<uintptr_t>(module);
  const uintptr_t original_fatbin = base_address + plan.fatbin_rva;
  uint32_t published = 0;
  bool visible_allocation = false;
  for (uint32_t index = 0; index < plan.fatbin_field_count; ++index) {
    bool visible = false;
    if (PublishFatbinField(module, plan.fatbin_fields[index], original_fatbin, output, visible)) {
      ++published;
      continue;
    }
    visible_allocation = visible;
    break;
  }
  if (published != plan.fatbin_field_count) {
    bool rolled_back = true;
    for (uint32_t index = 0; index < published; ++index) {
      if (!UnpublishFatbinField(module, plan.fatbin_fields[index], output, original_fatbin)) rolled_back = false;
    }
    rollback_code(edits.size());
    if (rolled_back && !visible_allocation) {
      VirtualFree(output, 0, MEM_RELEASE);
    } else {
      g_unrecovered.store(true, std::memory_order_release);
    }
    slot->identity_hash.store(plan.code_hash, std::memory_order_relaxed);
    MarkRejected(*slot, module, kKindProvider, 6, path, path_length);
    return false;
  }
  MarkPatched(*slot, module, kKindProvider, plan.code_hash, plan.arch1_rva, plan.gate_rva, output,
              path, path_length, 0x90);
  return true;
}

inline bool TryPatchPlugin(HMODULE module, const wchar_t* path = nullptr, size_t path_length = 0) noexcept {
  const uint8_t platform = g_platform.load(std::memory_order_acquire);
  if ((platform != kPlatformAda && platform != kPlatformPreAda)
      || g_adapter_conflict.load(std::memory_order_acquire)) return false;
  ModuleSlot* slot = PrepareSlot(module, kKindPlugin);
  if (slot == nullptr) return false;
  ParsedImage image;
  if (!MappedImage(module, image)) {
    ReleaseSlot(*slot);
    return false;
  }
  slot->identity_timestamp.store(image.nt.FileHeader.TimeDateStamp, std::memory_order_relaxed);
  slot->identity_size.store(static_cast<uint32_t>(image.bytes), std::memory_order_relaxed);
  PluginPlan plan;
  if (!InspectPluginImage(image, plan)) {
    uint64_t code_hash = 0;
    if (ExecutableCodeHash(image, code_hash)) slot->identity_hash.store(code_hash, std::memory_order_relaxed);
    MarkRejected(*slot, module, kKindPlugin, 1, path, path_length);
    return false;
  }
  slot->identity_hash.store(plan.code_hash, std::memory_order_relaxed);
  const CodeEdit edit{.rva = plan.ceiling_rva + 9, .before = {0xd1}, .after = {kPluginPatchedByte}, .size = 1};
  if (!ApplyCodeEdit(module, edit)) {
    MarkRejected(*slot, module, kKindPlugin, 2, path, path_length);
    return false;
  }
  MarkPatched(*slot, module, kKindPlugin, plan.code_hash, plan.ceiling_rva, 0, nullptr, path, path_length);
  return true;
}

inline void HandleUnloaded(HMODULE module, const wchar_t* path, size_t path_length) noexcept {
  if (module == nullptr) return;
  if (const auto sink = g_unload_sink.load(std::memory_order_acquire)) {
    sink(reinterpret_cast<uintptr_t>(module));
  }
  ModuleSlot* slot = FindSlot(reinterpret_cast<uintptr_t>(module));
  if (slot == nullptr) return;
  const uint8_t kind = slot->kind.load(std::memory_order_acquire);
  if (kind == 0) return;
  // The code edits disappear with the unmapped image, so nothing is restored.
  // A published fatbin allocation is intentionally not freed: descriptor
  // tables could still reference it until the image is unmapped, and the
  // loader lock offers no safe reclamation point. Bounded by provider loads.
  ReleaseSlot(*slot);
  RecordTrace(module, kind, kTraceUnloaded, 0, path, path_length);
  g_generation.fetch_add(1, std::memory_order_release);
}

inline void CALLBACK OnDllNotification(ULONG reason, const DllNotificationData* data, void*) noexcept {
  // Runs with the loader lock held: the notifying module stays mapped for this
  // callback, and taking/dropping loader references here could deadlock. Keep
  // this path allocation- and loader-API-free; non-notification discovery in
  // ScanLoadedModules holds the temporary module reference instead.
  constexpr ULONG kLoaded = 1, kUnloaded = 2;
  if (data == nullptr || data->loaded.base == nullptr || (reason != kLoaded && reason != kUnloaded)) return;
  const auto* full = data->loaded.full_name;
  const auto* base = data->loaded.base_name;
  const auto matches = [](const UnicodeName* name, auto&& predicate) noexcept {
    return name != nullptr && name->buffer != nullptr && name->length != 0
        && (name->length & 1u) == 0 && predicate(name->buffer, size_t{name->length} / sizeof(wchar_t));
  };
  const auto module = static_cast<HMODULE>(data->loaded.base);
  if (reason == kUnloaded) {
    const wchar_t* path = nullptr;
    size_t path_length = 0;
    if (matches(full, [](const wchar_t*, size_t) noexcept { return true; })) {
      path = full->buffer;
      path_length = size_t{full->length} / sizeof(wchar_t);
    } else if (matches(base, [](const wchar_t*, size_t) noexcept { return true; })) {
      path = base->buffer;
      path_length = size_t{base->length} / sizeof(wchar_t);
    }
    HandleUnloaded(module, path, path_length);
    return;
  }
  const uint8_t platform = g_platform.load(std::memory_order_acquire);
  const bool pre_ada = platform == kPlatformPreAda;
  if ((platform != kPlatformAda && !pre_ada) || g_adapter_conflict.load(std::memory_order_acquire)) return;
  const wchar_t* path = nullptr;
  size_t path_length = 0;
  const auto pick = [&](const auto& predicate) noexcept {
    if (matches(full, predicate)) {
      path = full->buffer;
      path_length = size_t{full->length} / sizeof(wchar_t);
      return true;
    }
    if (matches(base, predicate)) {
      path = base->buffer;
      path_length = size_t{base->length} / sizeof(wchar_t);
      return true;
    }
    return false;
  };
  if (pre_ada) {
    // Loader-notification dispatch runs under the loader lock. Only the
    // single-byte plugin ceiling clamp belongs there; provider kernel
    // preparation is deferred to the LoadLibrary hook or the safe scan.
    if (pick([](const wchar_t* text, size_t length) noexcept { return IsPluginPath(text, length); })) {
      TryPatchPlugin(module, path, path_length);
    }
    return;
  }
  if (pick([](const wchar_t* text, size_t length) noexcept { return IsProviderPath(text, length); })) {
    TryPatchProvider(module, path, path_length);
  } else if (pick([](const wchar_t* text, size_t length) noexcept { return IsPluginPath(text, length); })) {
    TryPatchPlugin(module, path, path_length);
  }
}

inline bool RegisterNotification() noexcept {
  if (g_notification_registered.load(std::memory_order_acquire)) return true;
  HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
  const auto register_notification = ntdll
      ? reinterpret_cast<LdrRegisterDllNotificationFn>(GetProcAddress(ntdll, "LdrRegisterDllNotification")) : nullptr;
  if (!register_notification) return false;
  void* cookie = nullptr;
  const LONG status = register_notification(0, &OnDllNotification, nullptr, &cookie);
  if (status < 0 || cookie == nullptr) return false;
  g_notification_cookie = cookie;
  g_notification_registered.store(true, std::memory_order_release);
  return true;
}

// Resolves a module handle obtained from a snapshot or GetModuleHandleW only
// after acquiring a loader reference. The reference pins the image for path
// lookup and patching; a handle whose base was unmapped or reused before the
// reference was acquired fails to resolve (or resolves to a different base)
// and is skipped rather than reading or patching a stale image.
inline void InspectScannedModule(HMODULE module) noexcept {
  ScopedModuleReference retained(module);
  if (!retained) return;
  const HMODULE live = retained.get();
  wchar_t path[1024]{};
  const DWORD length = GetModuleFileNameW(live, path, static_cast<DWORD>(std::size(path)));
  if (length == 0 || length >= std::size(path)) return;
  if (IsProviderPath(path, length)) {
    TryPatchProvider(live, path, length);
  } else if (IsPluginPath(path, length)) {
    TryPatchPlugin(live, path, length);
  }
}

inline void ScanLoadedModules() noexcept {
  const uint8_t platform = g_platform.load(std::memory_order_acquire);
  if ((platform != kPlatformAda && platform != kPlatformPreAda)
      || g_adapter_conflict.load(std::memory_order_acquire)) return;
  const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
  if (snapshot != INVALID_HANDLE_VALUE) {
    MODULEENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (Module32FirstW(snapshot, &entry)) {
      do {
        InspectScannedModule(entry.hModule);
      } while (Module32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
  }
  if (const HMODULE provider = GetModuleHandleW(L"nvngx_dlssg.dll")) InspectScannedModule(provider);
  if (const HMODULE plugin = GetModuleHandleW(L"sl.dlss_g.dll")) InspectScannedModule(plugin);
}

inline bool LogPending() noexcept {
  return g_generation.load(std::memory_order_acquire) != g_logged_generation.load(std::memory_order_acquire)
      || !g_platform_logged.load(std::memory_order_acquire);
}

// Caller holds g_platform_mutex. The platform decision is mirrored into
// lock-free atomics because OnDllNotification runs under the loader lock and
// must only read atomics.
inline PlatformState ReadPlatformStateLocked() noexcept {
  PlatformState state{};
  const uint8_t platform = g_platform.load(std::memory_order_acquire);
  state.resolved = platform == kPlatformAda || platform == kPlatformPreAda || platform == kPlatformOther;
  state.ada = platform == kPlatformAda;
  state.pre_ada_sm = platform == kPlatformPreAda ? g_platform_target.load(std::memory_order_acquire) : 0;
  state.source = g_platform_source.load(std::memory_order_acquire);
  if (state.source == kSourceNone && state.resolved) state.source = kSourceForced;
  state.adapter_observed = g_adapter_observed.load(std::memory_order_acquire);
  state.adapter_latched = g_adapter_latched.load(std::memory_order_acquire);
  state.adapter.LowPart = g_adapter_luid_low.load(std::memory_order_relaxed);
  state.adapter.HighPart = g_adapter_luid_high.load(std::memory_order_relaxed);
  state.conflict = g_adapter_conflict.load(std::memory_order_acquire);
  state.reason = g_platform_reason.load(std::memory_order_relaxed);
  state.active_known = g_adapter_sm_known.load(std::memory_order_relaxed);
  state.active.major = g_adapter_sm_major.load(std::memory_order_relaxed);
  state.active.minor = g_adapter_sm_minor.load(std::memory_order_relaxed);
  state.matches = g_adapter_matches.load(std::memory_order_relaxed);
  state.patched = g_patched_any.load(std::memory_order_acquire);
  return state;
}

// Caller holds g_platform_mutex.
inline void PublishPlatformStateLocked(const PlatformState& state) noexcept {
  const uint8_t target = state.resolved ? StateTargetSm(state) : kTargetSmNone;
  const uint8_t platform = !state.resolved ? kPlatformUnknown
      : state.ada ? kPlatformAda
      : state.pre_ada_sm != 0 ? kPlatformPreAda : kPlatformOther;
  g_platform_target.store(target, std::memory_order_release);
  g_platform.store(platform, std::memory_order_release);
  g_platform_source.store(state.source, std::memory_order_release);
  g_platform_reason.store(state.reason, std::memory_order_relaxed);
  g_adapter_observed.store(state.adapter_observed, std::memory_order_release);
  g_adapter_latched.store(state.adapter_latched, std::memory_order_release);
  g_adapter_luid_low.store(state.adapter.LowPart, std::memory_order_relaxed);
  g_adapter_luid_high.store(state.adapter.HighPart, std::memory_order_relaxed);
  g_adapter_conflict.store(state.conflict, std::memory_order_release);
  g_adapter_sm_known.store(state.active_known, std::memory_order_relaxed);
  g_adapter_sm_major.store(state.active.major, std::memory_order_relaxed);
  g_adapter_sm_minor.store(state.active.minor, std::memory_order_relaxed);
  g_adapter_matches.store(state.matches, std::memory_order_relaxed);
  g_platform_logged.store(false, std::memory_order_release);
  g_generation.fetch_add(1, std::memory_order_release);
}

// Caller holds g_platform_mutex. Registers the notification and claims the
// one-time scan once the platform is armed. Returns whether the caller must
// run ScanLoadedModules outside the mutex.
inline bool PrepareArmedLocked() noexcept {
  const uint8_t platform = g_platform.load(std::memory_order_acquire);
  if ((platform != kPlatformAda && platform != kPlatformPreAda)
      || g_adapter_conflict.load(std::memory_order_acquire)) return false;
  if (!g_notification_registered.load(std::memory_order_acquire)) RegisterNotification();
  return !g_scan_done.exchange(true, std::memory_order_acq_rel);
}

inline void ApplyLegacySnapshot(PlatformState& state, const CudaSnapshot& snapshot) noexcept {
  SetPlatformDetection(snapshot.failure_reason, snapshot.count, snapshot.ada_count,
                       snapshot.other_major, snapshot.other_minor);
  uint8_t pre_ada_sm = 0;
  if (snapshot.queried && snapshot.count != 0) {
    size_t ampere = 0, turing = 0;
    for (uint32_t index = 0; index < snapshot.count; ++index) {
      const auto& capability = snapshot.devices[index].capability;
      if (capability.major == 8 && capability.minor == 6) ++ampere;
      else if (capability.major == 7 && capability.minor == 5) ++turing;
    }
    if (ampere == snapshot.count) pre_ada_sm = kTargetSmAmpere;
    else if (turing == snapshot.count) pre_ada_sm = kTargetSmTuring;
  }
  ApplyLegacyPlatform(state, snapshot.queried && snapshot.list_class == DeviceListClass::kAdaOnly,
                      snapshot.failure_reason, pre_ada_sm);
}

inline std::atomic_bool g_pre_ada_arch_hook{false};
inline std::atomic_uint32_t g_pre_ada_support_hooks{0};
inline std::atomic_uint32_t g_pre_ada_requirements_hooks{0};
inline std::atomic_uint32_t g_pre_ada_init_hooks{0};

}  // namespace detail

inline void SetLogSink(void (*sink)(bool warning, const char* message) noexcept) noexcept {
  detail::g_log_sink.store(sink, std::memory_order_release);
  detail::g_platform_logged.store(false, std::memory_order_release);
  detail::g_conflict_logged.store(false, std::memory_order_release);
  detail::g_generation.fetch_add(1, std::memory_order_release);
}

// Installs runtime admission hooks (NVAPI architecture answer, Streamline
// dlss_g admission, NGX feature requirements) once a target is armed. The
// sink must be registered before providers or Streamline load; it is invoked
// after the platform mutex is released so it may call the loader and Detours.
inline void SetActivationSink(void (*sink)(uint8_t target_sm) noexcept) noexcept {
  detail::g_activation_sink.store(sink, std::memory_order_release);
  detail::g_activation_notified.store(detail::kTargetSmNone, std::memory_order_release);
  detail::NotifyActivationSink();
}

// Optional notification for modules that carry Detours entry-point hooks so
// an unloaded and reloaded image can be hooked again at the same base.
inline void SetUnloadSink(void (*sink)(uintptr_t base) noexcept) noexcept {
  detail::g_unload_sink.store(sink, std::memory_order_release);
}

inline void Initialize() noexcept {
  bool scan_now = false;
  {
    std::lock_guard lock(detail::g_platform_mutex);
    auto state = detail::ReadPlatformStateLocked();
    if (state.source == detail::kSourceForced
        || state.source == detail::kSourceAdapter || state.resolved) {
      scan_now = detail::PrepareArmedLocked();
    } else {
      detail::g_platform.store(detail::kPlatformDetecting, std::memory_order_release);
      const detail::CudaSnapshot snapshot = detail::QueryCudaDevices();
      detail::ApplyLegacySnapshot(state, snapshot);
      detail::PublishPlatformStateLocked(state);
      scan_now = detail::PrepareArmedLocked();
    }
  }
  detail::NotifyActivationSink();
  if (scan_now) detail::ScanLoadedModules();
}

// Record the adapter LUID of an actual D3D12/Vulkan/ReShade device. Called from
// device creation and Streamline session creation before providers load. The
// first observed adapter is authoritative; a later different LUID is a
// process-lifetime conflict and fails closed. Zero LUIDs are ignored so a
// missing property never replaces the legacy check.
inline void ObserveAdapter(const LUID& adapter) noexcept {
  if (detail::LuidZero(adapter)) return;
  bool scan_now = false;
  {
    std::lock_guard lock(detail::g_platform_mutex);
    auto state = detail::ReadPlatformStateLocked();
    if (state.source == detail::kSourceForced) return;
    const uint8_t was_target = detail::StateTargetSm(state);
    bool changed = false;
    detail::CudaSnapshot snapshot{};
    bool snapshot_ready = false;
    if (!state.resolved) {
      snapshot = detail::QueryCudaDevices();
      snapshot_ready = true;
      detail::g_platform.store(detail::kPlatformDetecting, std::memory_order_release);
      detail::ApplyLegacySnapshot(state, snapshot);
      changed = true;
    }
    if (state.adapter_latched) {
      if (!detail::LuidEqual(state.adapter, adapter)) {
        detail::ApplyAdapterObservation(state, adapter, {});
        changed = true;
      }
    } else {
      if (!snapshot_ready) {
        snapshot = detail::QueryCudaDevices();
        snapshot_ready = true;
      }
      detail::ActiveAdapterResolution resolution{};
      if (!snapshot.luids_complete) {
        resolution.kind = detail::ActiveAdapterKind::kUnavailable;
      } else {
        resolution = detail::ResolveActiveAdapter(adapter, snapshot.devices.data(), snapshot.count);
      }
      detail::ApplyAdapterObservation(state, adapter, resolution);
      changed = true;
    }
    if (changed) {
      if (detail::StateTargetSm(state) != was_target) detail::g_scan_done.store(false, std::memory_order_release);
      detail::PublishPlatformStateLocked(state);
    }
    scan_now = detail::PrepareArmedLocked();
  }
  detail::NotifyActivationSink();
  if (scan_now) detail::ScanLoadedModules();
}

inline void Shutdown() noexcept {
  if (detail::g_notification_registered.load(std::memory_order_acquire) && detail::g_notification_cookie != nullptr) {
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    const auto unregister_notification = ntdll
        ? reinterpret_cast<detail::LdrUnregisterDllNotificationFn>(GetProcAddress(ntdll, "LdrUnregisterDllNotification"))
        : nullptr;
    if (unregister_notification && unregister_notification(detail::g_notification_cookie) >= 0) {
      detail::g_notification_cookie = nullptr;
      detail::g_notification_registered.store(false, std::memory_order_release);
      detail::g_scan_done.store(false, std::memory_order_release);
    }
  }
}

struct Status {
  bool initialized = false;
  bool ada_only = false;
  bool pre_ada = false;
  uint8_t target_sm = 0;
  bool pre_ada_arch_hook = false;
  uint32_t pre_ada_support_hooks = 0;
  uint32_t pre_ada_requirements_hooks = 0;
  uint32_t pre_ada_init_hooks = 0;
  uint8_t reason = detail::kReasonUnavailable;
  uint8_t source = detail::kSourceNone;
  bool adapter_observed = false;
  bool adapter_conflict = false;
  bool active_adapter_sm_known = false;
  int active_adapter_major = 0;
  int active_adapter_minor = 0;
  uint32_t active_adapter_matches = 0;
  LUID adapter{};
  bool notification_registered = false;
  bool unrestored = false;
  uint32_t provider_patched = 0;
  uint32_t provider_rejected = 0;
  uint32_t plugin_patched = 0;
  uint32_t plugin_rejected = 0;
  uint32_t midpoint_patched = 0;
  uint32_t midpoint_failed = 0;
  uint32_t record_failures = 0;
  uint32_t rejected_provider_timestamp = 0;
  uint32_t rejected_provider_size = 0;
  uint64_t rejected_provider_hash = 0;
  uint32_t rejected_provider_stage = 0;
  uint32_t rejected_plugin_timestamp = 0;
  uint32_t rejected_plugin_size = 0;
  uint64_t rejected_plugin_hash = 0;
  uint32_t rejected_plugin_stage = 0;
};

// Counts describe modules that are currently mapped: transient copies that
// were unloaded no longer appear.
inline Status Snapshot() noexcept {
  const uint8_t platform = detail::g_platform.load(std::memory_order_acquire);
  Status status{};
  status.initialized = platform == detail::kPlatformAda || platform == detail::kPlatformPreAda
      || platform == detail::kPlatformOther;
  status.ada_only = platform == detail::kPlatformAda;
  status.pre_ada = platform == detail::kPlatformPreAda;
  status.target_sm = (status.ada_only || status.pre_ada)
      ? detail::g_platform_target.load(std::memory_order_acquire) : 0;
  status.pre_ada_arch_hook = detail::g_pre_ada_arch_hook.load(std::memory_order_acquire);
  status.pre_ada_support_hooks = detail::g_pre_ada_support_hooks.load(std::memory_order_relaxed);
  status.pre_ada_requirements_hooks = detail::g_pre_ada_requirements_hooks.load(std::memory_order_relaxed);
  status.pre_ada_init_hooks = detail::g_pre_ada_init_hooks.load(std::memory_order_relaxed);
  status.reason = detail::g_platform_reason.load(std::memory_order_relaxed);
  status.source = detail::g_platform_source.load(std::memory_order_acquire);
  status.adapter_observed = detail::g_adapter_observed.load(std::memory_order_acquire);
  status.adapter_conflict = detail::g_adapter_conflict.load(std::memory_order_acquire);
  status.active_adapter_sm_known = detail::g_adapter_sm_known.load(std::memory_order_relaxed);
  status.active_adapter_major = detail::g_adapter_sm_major.load(std::memory_order_relaxed);
  status.active_adapter_minor = detail::g_adapter_sm_minor.load(std::memory_order_relaxed);
  status.active_adapter_matches = detail::g_adapter_matches.load(std::memory_order_relaxed);
  status.adapter.LowPart = detail::g_adapter_luid_low.load(std::memory_order_relaxed);
  status.adapter.HighPart = detail::g_adapter_luid_high.load(std::memory_order_relaxed);
  status.notification_registered = detail::g_notification_registered.load(std::memory_order_acquire);
  status.unrestored = detail::g_unrecovered.load(std::memory_order_acquire);
  status.record_failures = detail::g_record_failures.load(std::memory_order_relaxed);
  for (const auto& slot : detail::g_slots) {
    const uintptr_t base = slot.base.load(std::memory_order_acquire);
    if (base == 0) continue;
    const uint8_t kind = slot.kind.load(std::memory_order_acquire);
    const uint8_t outcome = slot.outcome.load(std::memory_order_acquire);
    const uint8_t stage = slot.stage.load(std::memory_order_acquire);
    if (outcome == detail::kOutcomePatched) {
      if (kind == detail::kKindProvider) {
        ++status.provider_patched;
        ++status.midpoint_patched;
      } else if (kind == detail::kKindPlugin) {
        ++status.plugin_patched;
      }
    } else if (outcome == detail::kOutcomeRejected) {
      if (kind == detail::kKindProvider) {
        ++status.provider_rejected;
        if (stage >= 2) ++status.midpoint_failed;
        if (status.rejected_provider_hash == 0 && status.rejected_provider_size == 0) {
          status.rejected_provider_timestamp = slot.identity_timestamp.load(std::memory_order_relaxed);
          status.rejected_provider_size = slot.identity_size.load(std::memory_order_relaxed);
          status.rejected_provider_hash = slot.identity_hash.load(std::memory_order_relaxed);
          status.rejected_provider_stage = stage;
        }
      } else if (kind == detail::kKindPlugin) {
        ++status.plugin_rejected;
        if (status.rejected_plugin_hash == 0 && status.rejected_plugin_size == 0) {
          status.rejected_plugin_timestamp = slot.identity_timestamp.load(std::memory_order_relaxed);
          status.rejected_plugin_size = slot.identity_size.load(std::memory_order_relaxed);
          status.rejected_plugin_hash = slot.identity_hash.load(std::memory_order_relaxed);
          status.rejected_plugin_stage = stage;
        }
      }
    }
  }
  return status;
}

inline uint32_t ModuleTraceCount() noexcept {
  return (std::min)(detail::g_trace_count.load(std::memory_order_acquire),
                    static_cast<uint32_t>(detail::g_trace.size()));
}

inline bool ModuleTraceAt(uint32_t index, detail::ModuleTrace& entry) noexcept {
  if (index >= ModuleTraceCount()) return false;
  entry = detail::g_trace[index];
  return true;
}

inline bool LogPending() noexcept {
  return detail::g_log_sink.load(std::memory_order_acquire) != nullptr
      && (detail::g_generation.load(std::memory_order_acquire) != detail::g_logged_generation.load(std::memory_order_acquire)
          || !detail::g_platform_logged.load(std::memory_order_acquire));
}

inline void FlushLog() noexcept {
  if (!LogPending()) return;
  const auto sink = detail::g_log_sink.load(std::memory_order_acquire);
  const uint32_t generation = detail::g_generation.load(std::memory_order_acquire);
  detail::g_logged_generation.store(generation, std::memory_order_release);
  if (sink == nullptr) return;
  const Status status = Snapshot();
  char message[768]{};
  if (!status.initialized) {
    std::snprintf(message, sizeof(message), "Streamline MFG unlock: initializing");
    detail::g_platform_logged.store(true, std::memory_order_release);
    sink(false, message);
    return;
  }
  const bool active_reason = status.reason == detail::kReasonActiveAdapterAda
      || status.reason == detail::kReasonActiveAdapterAmpere
      || status.reason == detail::kReasonActiveAdapterTuring
      || status.reason == detail::kReasonActiveAdapterNonAda
      || status.reason == detail::kReasonActiveAdapterNoMatch
      || status.reason == detail::kReasonActiveAdapterAmbiguous
      || status.reason == detail::kReasonAdapterConflict;
  if (!status.ada_only && !status.pre_ada) {
    if (!detail::g_platform_logged.exchange(true, std::memory_order_acq_rel)) {
      const char* reason_name = detail::PlatformReasonName(status.reason);
      if (status.adapter_observed && (active_reason || status.adapter_conflict)) {
        if (status.active_adapter_sm_known) {
          std::snprintf(message, sizeof(message),
                        "Streamline MFG unlock: inactive (reason=%s active_luid=%08X:%08X active_sm=%d.%d; "
                        "the active render adapter must resolve to one sm_89 Ada, sm_86 Ampere or sm_75 Turing device; "
                        "native runtime behavior unchanged)",
                        reason_name, static_cast<unsigned long>(status.adapter.HighPart),
                        static_cast<unsigned long>(status.adapter.LowPart),
                        status.active_adapter_major, status.active_adapter_minor);
        } else {
          std::snprintf(message, sizeof(message),
                        "Streamline MFG unlock: inactive (reason=%s active_luid=%08X:%08X cuda_matches=%u; "
                        "the active render adapter must resolve to one sm_89 Ada, sm_86 Ampere or sm_75 Turing device; "
                        "native runtime behavior unchanged)",
                        reason_name, static_cast<unsigned long>(status.adapter.HighPart),
                        static_cast<unsigned long>(status.adapter.LowPart), status.active_adapter_matches);
        }
      } else if (status.reason == detail::kReasonMixedAda || status.reason == detail::kReasonNonAda
                 || status.reason == detail::kReasonMixedPreAda) {
        std::snprintf(message, sizeof(message),
                      "Streamline MFG unlock: inactive (reason=%s cuda_devices=%u ada_sm89=%u first_other_sm=%d.%d; "
                      "one RTX architecture family is required because the rewrite is process-wide; "
                      "native runtime behavior unchanged)",
                      reason_name, detail::g_platform_device_count.load(std::memory_order_relaxed),
                      detail::g_platform_ada_count.load(std::memory_order_relaxed),
                      detail::g_platform_other_major.load(std::memory_order_relaxed),
                      detail::g_platform_other_minor.load(std::memory_order_relaxed));
      } else {
        std::snprintf(message, sizeof(message),
                      "Streamline MFG unlock: inactive (reason=%s; an Ada, Ampere or Turing platform was not detected; "
                      "native runtime behavior unchanged)", reason_name);
      }
      sink(false, message);
    }
    return;
  }
  detail::g_platform_logged.store(true, std::memory_order_release);
  int used = std::snprintf(message, sizeof(message),
                           "Streamline MFG unlock [%s]: platform=%s notification=%d provider=%u patched/%u rejected "
                           "plugin=%u patched/%u rejected temporal=%u patched/%u failed unrestored=%d source=%s",
                           status.ada_only ? "Ada" : (status.target_sm == detail::kTargetSmAmpere ? "Ampere" : "Turing"),
                           status.ada_only ? "ada-only" : "pre-ada",
                           status.notification_registered ? 1 : 0, status.provider_patched, status.provider_rejected,
                           status.plugin_patched, status.plugin_rejected, status.midpoint_patched,
                           status.midpoint_failed, status.unrestored ? 1 : 0,
                           detail::PlatformReasonName(status.reason));
  if (used > 0 && static_cast<size_t>(used) + 160 < sizeof(message) && status.pre_ada) {
    used += std::snprintf(message + used, sizeof(message) - static_cast<size_t>(used),
                          " target_sm=%u hooks(arch=%d support=%u requirements=%u init=%u)",
                          static_cast<unsigned>(status.target_sm), status.pre_ada_arch_hook ? 1 : 0,
                          status.pre_ada_support_hooks, status.pre_ada_requirements_hooks,
                          status.pre_ada_init_hooks);
  }
  if (used > 0 && static_cast<size_t>(used) + 96 < sizeof(message) && status.adapter_observed) {
    used += std::snprintf(message + used, sizeof(message) - static_cast<size_t>(used),
                          " active_luid=%08X:%08X%s", static_cast<unsigned long>(status.adapter.HighPart),
                          static_cast<unsigned long>(status.adapter.LowPart),
                          status.adapter_conflict ? " conflict=1" : "");
  }
  if (used > 0 && static_cast<size_t>(used) + 128 < sizeof(message) && status.provider_rejected != 0) {
    std::snprintf(message + used, sizeof(message) - static_cast<size_t>(used),
                  "; rejected provider build ts=0x%08X size=%u code=0x%016llX stage=%u",
                  status.rejected_provider_timestamp, status.rejected_provider_size,
                  static_cast<unsigned long long>(status.rejected_provider_hash), status.rejected_provider_stage);
  }
  sink(!status.notification_registered || status.unrestored, message);
  if (status.adapter_conflict && !detail::g_conflict_logged.exchange(true, std::memory_order_acq_rel)) {
    std::snprintf(message, sizeof(message),
                  "Streamline MFG unlock: adapter conflict after arming (active_luid=%08X:%08X); "
                  "no further modules are patched",
                  static_cast<unsigned long>(status.adapter.HighPart),
                  static_cast<unsigned long>(status.adapter.LowPart));
    sink(true, message);
  }
}

}  // namespace renodx::addons::dlss5::temporal_backend::nvidia_unlock
