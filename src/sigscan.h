// src/sigscan.h — Wildcard byte-pattern scanner over the executable sections of a mapped PE32+ image.
// Read-only and standalone (no game, no ViceHook). Every read is bounds-checked against the section and
// the image, pages are checked with VirtualQuery before they are touched (PAGE_GUARD is never tripped),
// and copies run under SEH. A pattern is resolved only when it matches exactly ONCE.
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace ostim::sigscan {

static constexpr size_t kMaxPatternLen = 128;
static constexpr int    kMaxSections   = 96;
static constexpr size_t kChunkSize     = 0x100000;

inline bool guardedCopy(void* dst, uintptr_t src, size_t n) {
    __try {
        std::memcpy(dst, reinterpret_cast<const void*>(src), n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

struct Pattern {
    uint8_t  bytes[kMaxPatternLen] = {};
    uint8_t  mask[kMaxPatternLen]  = {};  // 0xFF = must match, 0x00 = wildcard
    uint32_t len    = 0;
    uint32_t anchor = 0;                  // offset of two adjacent fixed bytes used as the fast filter
};

// Bytes that occur everywhere in x64 code make poor filters.
inline int byteRarity(uint8_t b) {
    switch (b) {
        case 0x00: case 0xFF: case 0x48: case 0x8B: case 0x89: case 0xCC: return 0;
        case 0x0F: case 0x24: case 0x41: case 0x4C: case 0x44: case 0x83: case 0xE8: case 0xC3:
        case 0x56: case 0x57: case 0x53: case 0x55: case 0xEC: case 0x8D: case 0x85: case 0xC0:
        case 0x01: case 0x10: case 0x20: case 0x28: case 0x74: case 0x75: return 1;
        default: return 2;
    }
}

// Parses "48 8B ?? 0D". Returns false on malformed text, a bad length, or no two adjacent fixed bytes.
inline bool parsePattern(const char* text, Pattern& out) {
    out = Pattern{};
    if (!text) return false;
    auto hex = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    Pattern pat;
    for (const char* p = text; *p;) {
        if (*p == ' ') {
            ++p;
            continue;
        }
        if (pat.len >= kMaxPatternLen) return false;
        if (p[0] == '?' && p[1] == '?') {
            pat.mask[pat.len++] = 0x00;
        } else {
            const int hi = hex(p[0]);
            const int lo = (hi >= 0) ? hex(p[1]) : -1;
            if (lo < 0) return false;
            pat.bytes[pat.len]  = static_cast<uint8_t>(hi * 16 + lo);
            pat.mask[pat.len++] = 0xFF;
        }
        p += 2;
        if (*p && *p != ' ') return false;
    }
    int best = -1;
    for (uint32_t i = 0; i + 1 < pat.len; ++i) {
        if (!pat.mask[i] || !pat.mask[i + 1]) continue;
        const int score = byteRarity(pat.bytes[i]) + byteRarity(pat.bytes[i + 1]);
        if (score > best) {
            best       = score;
            pat.anchor = i;
        }
    }
    if (best < 0) return false;
    out = pat;
    return true;
}

struct Section {
    uint32_t rva  = 0;
    uint32_t size = 0;
    bool     exec = false;
};

struct Image {
    uintptr_t base  = 0;
    uint32_t  stamp = 0;
    uint32_t  size  = 0;  // SizeOfImage
    int       sectionCount = 0;
    Section   sections[kMaxSections] = {};

    bool inExec(uint32_t rva) const {
        for (int i = 0; i < sectionCount; ++i) {
            const Section& s = sections[i];
            if (s.exec && rva >= s.rva && rva - s.rva < s.size) return true;
        }
        return false;
    }
};

// Reads the headers; section ranges are clipped to SizeOfImage.
inline bool parseImage(uintptr_t base, Image& out) {
    out = Image{};
    IMAGE_DOS_HEADER   dos{};
    IMAGE_NT_HEADERS64 nt{};
    if (base < 0x10000 || !guardedCopy(&dos, base, sizeof(dos)) || dos.e_magic != IMAGE_DOS_SIGNATURE ||
        dos.e_lfanew < 0x40 || dos.e_lfanew > 0x1000 ||
        !guardedCopy(&nt, base + static_cast<uintptr_t>(dos.e_lfanew), sizeof(nt)) ||
        nt.Signature != IMAGE_NT_SIGNATURE || nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
        nt.FileHeader.NumberOfSections == 0 || nt.FileHeader.NumberOfSections > kMaxSections) {
        return false;
    }
    out.base  = base;
    out.stamp = nt.FileHeader.TimeDateStamp;
    out.size  = nt.OptionalHeader.SizeOfImage;
    const uintptr_t table = base + static_cast<uintptr_t>(dos.e_lfanew) +
                            offsetof(IMAGE_NT_HEADERS64, OptionalHeader) + nt.FileHeader.SizeOfOptionalHeader;
    for (int i = 0; i < nt.FileHeader.NumberOfSections; ++i) {
        IMAGE_SECTION_HEADER sh{};
        if (!guardedCopy(&sh, table + static_cast<uintptr_t>(i) * sizeof(sh), sizeof(sh))) return false;
        if (sh.VirtualAddress >= out.size) continue;
        const uint32_t want = static_cast<uint32_t>(sh.Misc.VirtualSize ? sh.Misc.VirtualSize : sh.SizeOfRawData);
        Section& s = out.sections[out.sectionCount++];
        s.rva  = sh.VirtualAddress;
        s.size = std::min(want, out.size - s.rva);
        s.exec = (sh.Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0;
    }
    return true;
}

// End of the memory region at `at` (clipped to `end`) and whether it may be read.
inline uintptr_t regionEnd(uintptr_t at, uintptr_t end, bool& readable) {
    readable = false;
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(reinterpret_cast<const void*>(at), &mbi, sizeof(mbi))) return end;
    constexpr DWORD kRead = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ |
                            PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    readable = mbi.State == MEM_COMMIT && (mbi.Protect & kRead) != 0 && (mbi.Protect & PAGE_GUARD) == 0;
    return std::min(end, reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize);
}

// Calls fn(buf, bytesInBuf, startLimit, rvaOfBuf) for consecutive chunks of every readable run of the
// executable sections. Only starts < startLimit belong to a chunk, so overlaps are never counted twice.
// Returns the number of executable bytes that could NOT be read (0 = all code was seen).
template <class Fn>
inline uint64_t forEachExecChunk(const Image& img, size_t overlap, Fn&& fn) {
    uint64_t skipped = 0;
    std::vector<uint8_t> buf(kChunkSize + overlap);
    for (int i = 0; i < img.sectionCount; ++i) {
        const Section& s = img.sections[i];
        if (!s.exec || s.size == 0) continue;
        uintptr_t       cur = img.base + s.rva;
        const uintptr_t end = cur + s.size;
        while (cur < end) {
            bool readable = false;
            uintptr_t runEnd = regionEnd(cur, end, readable);
            if (!readable) {
                skipped += runEnd - cur;
                cur = runEnd;
                continue;
            }
            while (runEnd < end) {  // merge neighbouring regions that only differ in protection
                const uintptr_t next = regionEnd(runEnd, end, readable);
                if (!readable) break;
                runEnd = next;
            }
            while (cur < runEnd) {
                const size_t left = runEnd - cur;
                const size_t step = std::min(left, kChunkSize);
                const size_t n    = std::min(left, kChunkSize + overlap);
                if (guardedCopy(buf.data(), cur, n)) {
                    fn(static_cast<const uint8_t*>(buf.data()), n, step, static_cast<uint32_t>(cur - img.base));
                } else {
                    skipped += step;
                }
                cur += step;
            }
        }
    }
    return skipped;
}

struct Match {
    uint32_t count = 0;  // saturates at 2 ("not unique")
    uint32_t rva   = 0;  // first match
};

inline bool matchesAt(const uint8_t* p, const Pattern& pat) {
    for (uint32_t i = 0; i < pat.len; ++i) {
        if ((p[i] ^ pat.bytes[i]) & pat.mask[i]) return false;
    }
    return true;
}

// Scans all patterns in one pass. Patterns with len == 0 are ignored. Returns unreadable executable bytes.
inline uint64_t scan(const Image& img, const Pattern* pats, Match* out, int count) {
    std::vector<uint8_t> flag(0x10000, uint8_t{0});
    for (int i = 0; i < count; ++i) {
        out[i] = Match{};
        if (pats[i].len == 0) continue;
        uint16_t key = 0;
        std::memcpy(&key, pats[i].bytes + pats[i].anchor, 2);
        flag[key] = 1;
    }
    const uint8_t* const flags = flag.data();
    return forEachExecChunk(img, kMaxPatternLen - 1,
                            [&](const uint8_t* buf, size_t n, size_t limit, uint32_t rva) {
        for (size_t pos = 0; pos + 1 < n; ++pos) {
            uint16_t key = 0;
            std::memcpy(&key, buf + pos, 2);
            if (!flags[key]) continue;
            for (int i = 0; i < count; ++i) {
                const Pattern& p = pats[i];
                if (p.len == 0 || out[i].count >= 2 || pos < p.anchor) continue;
                const size_t start = pos - p.anchor;
                if (start >= limit || start + p.len > n || !matchesAt(buf + start, p)) continue;
                if (out[i].count++ == 0) out[i].rva = rva + static_cast<uint32_t>(start);
            }
        }
    });
}

}  // namespace ostim::sigscan
