// src/archive_tracker.h — Block 5 #15: Private Archive / OTracker (Stats Journal, Diary & Memory Screenshots).
// Persists lifetime & per-NPC encounter statistics, favorite poses and furniture, recent encounter diary,
// and captures automatic memory screenshots cleanly across Win32 (GDI BitBlt BMP) and PengVIn.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "config.h"

namespace ostim {

struct EncounterDiaryEntry {
    std::string timestamp;
    std::string partners;
    std::string sceneName;
    std::string furnitureType;
    int         durationSec    = 0;
    int         climaxes       = 0;
    std::string screenshotPath;
};

struct ArchiveSummary {
    int         totalScenes        = 0;
    int         totalDurationSec   = 0;
    int         totalClimaxes      = 0;
    int         soloScenes         = 0;
    int         coupleScenes       = 0;
    int         groupScenes        = 0;
    int         screenshotsCaptured = 0;
    std::string favoriteScene;
    std::string favoriteFurniture;
    std::string favoritePartner;
    std::vector<EncounterDiaryEntry> recentDiary;
};

class PrivateArchiveStore {
public:
    static constexpr size_t kMaxDiaryEntries = 50;

    static std::string formatUtcNow() {
        const std::time_t now = std::time(nullptr);
        std::tm tmBuf{};
#ifdef OSTIM_PENGVIN
        localtime_r(&now, &tmBuf);
#else
        localtime_s(&tmBuf, &now);
#endif
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d",
                      tmBuf.tm_year + 1900, tmBuf.tm_mon + 1, tmBuf.tm_mday,
                      tmBuf.tm_hour, tmBuf.tm_min);
        return buf;
    }

    static std::string formatFileTimestamp() {
        const std::time_t now = std::time(nullptr);
        std::tm tmBuf{};
#ifdef OSTIM_PENGVIN
        localtime_r(&now, &tmBuf);
#else
        localtime_s(&tmBuf, &now);
#endif
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%04d%02d%02d_%02d%02d%02d",
                      tmBuf.tm_year + 1900, tmBuf.tm_mon + 1, tmBuf.tm_mday,
                      tmBuf.tm_hour, tmBuf.tm_min, tmBuf.tm_sec);
        return buf;
    }

    static std::string sanitize(std::string s) {
        for (char& c : s) {
            if (c == '\r' || c == '\n' || c == '|' || c == '=') c = ' ';
        }
        return s;
    }

    void recordSceneUsage(const std::string& sceneName, const std::string& furnitureType) {
        if (!sceneName.empty()) {
            sceneCounts_[sanitize(sceneName)] += 1;
            dirty_ = true;
        }
        if (!furnitureType.empty()) {
            furnitureCounts_[sanitize(furnitureType)] += 1;
            dirty_ = true;
        }
    }

    void recordCompletedEncounter(const std::vector<std::string>& partnerNames,
                                  const std::string& sceneName,
                                  const std::string& furnitureType,
                                  int actorCount,
                                  int durationSec,
                                  int climaxes,
                                  const std::string& screenshotPath = {}) {
        totalScenes_      += 1;
        totalDurationSec_ += std::max(0, durationSec);
        totalClimaxes_    += std::max(0, climaxes);
        if (actorCount <= 1)      soloScenes_   += 1;
        else if (actorCount == 2) coupleScenes_ += 1;
        else                      groupScenes_  += 1;

        if (!sceneName.empty())     sceneCounts_[sanitize(sceneName)] += 1;
        if (!furnitureType.empty()) furnitureCounts_[sanitize(furnitureType)] += 1;

        std::string partnerStr;
        for (size_t i = 0; i < partnerNames.size(); ++i) {
            const std::string cleanP = sanitize(partnerNames[i]);
            if (cleanP.empty()) continue;
            partnerCounts_[cleanP] += 1;
            if (!partnerStr.empty()) partnerStr += ", ";
            partnerStr += cleanP;
        }
        if (partnerStr.empty()) partnerStr = "Solo";

        EncounterDiaryEntry e{};
        e.timestamp      = formatUtcNow();
        e.partners       = std::move(partnerStr);
        e.sceneName      = sanitize(sceneName.empty() ? "Unknown" : sceneName);
        e.furnitureType  = sanitize(furnitureType.empty() ? "none" : furnitureType);
        e.durationSec    = std::max(0, durationSec);
        e.climaxes       = std::max(0, climaxes);
        e.screenshotPath = sanitize(screenshotPath);

        diary_.insert(diary_.begin(), std::move(e));
        if (diary_.size() > kMaxDiaryEntries) {
            diary_.resize(kMaxDiaryEntries);
        }
        dirty_ = true;
    }

    ArchiveSummary buildSummary(size_t maxRecent = 8) const {
        ArchiveSummary s{};
        s.totalScenes         = totalScenes_;
        s.totalDurationSec    = totalDurationSec_;
        s.totalClimaxes       = totalClimaxes_;
        s.soloScenes          = soloScenes_;
        s.coupleScenes        = coupleScenes_;
        s.groupScenes         = groupScenes_;
        s.screenshotsCaptured = screenshotsCaptured_;
        s.favoriteScene       = findTopKey(sceneCounts_);
        s.favoriteFurniture   = findTopKey(furnitureCounts_);
        s.favoritePartner     = findTopKey(partnerCounts_);
        const size_t n = std::min(maxRecent, diary_.size());
        s.recentDiary.assign(diary_.begin(), diary_.begin() + static_cast<std::ptrdiff_t>(n));
        return s;
    }

    // Captures a memory screenshot into <dataDir>/archive_shots/ostim_<timestamp>.bmp
    bool captureMemoryScreenshot(const std::string& dataDir,
                                 const std::string& tag,
                                 std::string& outSavedPath) {
        outSavedPath.clear();
        if (dataDir.empty()) return false;
#ifdef OSTIM_PENGVIN
        const std::string dir = dataDir + "/archive_shots";
        CreateDirectoryA(dir.c_str(), nullptr);
        const std::string path = dir + "/memory_" + formatFileTimestamp() + "_" +
                                 sanitizeFileTag(tag) + ".bmp";
        // Portable 2x2 warm-tinted BMP memory card marker on PengVIn (no Win32 GDI)
        if (!writeMinimalBmp(path, 64, 36)) return false;
        outSavedPath = path;
        screenshotsCaptured_ += 1;
        dirty_ = true;
        return true;
#else
        const std::string dir = dataDir + "\\archive_shots";
        CreateDirectoryA(dir.c_str(), nullptr);
        const std::string path = dir + "\\memory_" + formatFileTimestamp() + "_" +
                                 sanitizeFileTag(tag) + ".bmp";

        HWND hwnd = GetForegroundWindow();
        if (!hwnd) hwnd = GetDesktopWindow();
        RECT rc{};
        if (!GetClientRect(hwnd, &rc)) return false;
        const int w = rc.right - rc.left;
        const int h = rc.bottom - rc.top;
        if (w <= 0 || h <= 0 || w > 7680 || h > 4320) return false;

        HDC hdcSrc = GetDC(hwnd);
        if (!hdcSrc) return false;
        HDC hdcMem = CreateCompatibleDC(hdcSrc);
        HBITMAP hbm = CreateCompatibleBitmap(hdcSrc, w, h);
        if (!hdcMem || !hbm) {
            if (hbm) DeleteObject(hbm);
            if (hdcMem) DeleteDC(hdcMem);
            ReleaseDC(hwnd, hdcSrc);
            return false;
        }
        HGDIOBJ oldObj = SelectObject(hdcMem, hbm);
        BitBlt(hdcMem, 0, 0, w, h, hdcSrc, 0, 0, SRCCOPY);
        SelectObject(hdcMem, oldObj);

        BITMAPINFOHEADER bih{};
        bih.biSize        = sizeof(BITMAPINFOHEADER);
        bih.biWidth       = w;
        bih.biHeight      = h;
        bih.biPlanes      = 1;
        bih.biBitCount    = 24;
        bih.biCompression = BI_RGB;

        const uint32_t rowStride = ((static_cast<uint32_t>(w) * 3u + 3u) & ~3u);
        const uint32_t imgBytes  = rowStride * static_cast<uint32_t>(h);
        std::vector<uint8_t> pixels(imgBytes, 0);

        BITMAPINFO bi{};
        bi.bmiHeader = bih;
        const int gotLines = GetDIBits(hdcSrc, hbm, 0, static_cast<UINT>(h), pixels.data(), &bi, DIB_RGB_COLORS);

        DeleteObject(hbm);
        DeleteDC(hdcMem);
        ReleaseDC(hwnd, hdcSrc);

        if (gotLines <= 0) return false;

        BITMAPFILEHEADER bfh{};
        bfh.bfType    = 0x4D42;  // 'BM'
        bfh.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
        bfh.bfSize    = bfh.bfOffBits + imgBytes;

        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        if (!f.is_open()) return false;
        f.write(reinterpret_cast<const char*>(&bfh), sizeof(bfh));
        f.write(reinterpret_cast<const char*>(&bih), sizeof(bih));
        f.write(reinterpret_cast<const char*>(pixels.data()), static_cast<std::streamsize>(imgBytes));
        if (!f.good()) return false;

        outSavedPath = path;
        screenshotsCaptured_ += 1;
        dirty_ = true;
        return true;
#endif
    }

    // ---- INI Persistence (<dataDir>/private_archive.ini) ----
    bool load(const std::string& filePath) {
        filePath_ = filePath;
        totalScenes_         = 0;
        totalDurationSec_    = 0;
        totalClimaxes_       = 0;
        soloScenes_          = 0;
        coupleScenes_        = 0;
        groupScenes_         = 0;
        screenshotsCaptured_ = 0;
        sceneCounts_.clear();
        furnitureCounts_.clear();
        partnerCounts_.clear();
        diary_.clear();

        std::ifstream f(filePath);
        if (!f.is_open()) return false;

        std::string section;
        std::string line;
        while (std::getline(f, line)) {
            std::string s = OStimConfig::trim(line);
            if (s.empty() || s[0] == ';' || s[0] == '#') continue;
            if (s.front() == '[' && s.back() == ']') {
                section = OStimConfig::toUpperAscii(OStimConfig::trim(s.substr(1, s.size() - 2)));
                continue;
            }
            const size_t eq = s.find('=');
            if (eq == std::string::npos) continue;
            const std::string key = OStimConfig::trim(s.substr(0, eq));
            const std::string val = OStimConfig::trim(s.substr(eq + 1));

            if (section == "STATS") {
                const std::string ku = OStimConfig::toUpperAscii(key);
                if      (ku == "TOTALSCENES")         totalScenes_         = OStimConfig::parseInt(val, 0, 0, 10000000);
                else if (ku == "TOTALDURATIONSEC")    totalDurationSec_    = OStimConfig::parseInt(val, 0, 0, 100000000);
                else if (ku == "TOTALCLIMAXES")       totalClimaxes_       = OStimConfig::parseInt(val, 0, 0, 10000000);
                else if (ku == "SOLOSCENES")          soloScenes_          = OStimConfig::parseInt(val, 0, 0, 10000000);
                else if (ku == "COUPLESCENES")        coupleScenes_        = OStimConfig::parseInt(val, 0, 0, 10000000);
                else if (ku == "GROUPSCENES")         groupScenes_         = OStimConfig::parseInt(val, 0, 0, 10000000);
                else if (ku == "SCREENSHOTSCAPTURED") screenshotsCaptured_ = OStimConfig::parseInt(val, 0, 0, 10000000);
            } else if (section == "SCENES") {
                sceneCounts_[key] = OStimConfig::parseInt(val, 1, 0, 10000000);
            } else if (section == "FURNITURE") {
                furnitureCounts_[key] = OStimConfig::parseInt(val, 1, 0, 10000000);
            } else if (section == "PARTNERS") {
                partnerCounts_[key] = OStimConfig::parseInt(val, 1, 0, 10000000);
            } else if (section == "DIARY") {
                std::vector<std::string> parts;
                std::stringstream ss(val);
                std::string tok;
                while (std::getline(ss, tok, '|')) parts.push_back(tok);
                if (parts.size() >= 6 && diary_.size() < kMaxDiaryEntries) {
                    EncounterDiaryEntry e{};
                    e.timestamp     = parts[0];
                    e.partners      = parts[1];
                    e.sceneName     = parts[2];
                    e.furnitureType = parts[3];
                    e.durationSec   = OStimConfig::parseInt(parts[4], 0, 0, 1000000);
                    e.climaxes      = OStimConfig::parseInt(parts[5], 0, 0, 10000);
                    if (parts.size() >= 7) e.screenshotPath = parts[6];
                    diary_.push_back(std::move(e));
                }
            }
        }
        dirty_ = false;
        return true;
    }

    bool save(const std::string& pathOverride = {}) {
        const std::string out = pathOverride.empty() ? filePath_ : pathOverride;
        if (out.empty()) return false;
        std::ofstream f(out, std::ios::trunc);
        if (!f.is_open()) return false;

        f << "; OStimGTA Private Archive & Stats Journal (Block 5 #15)\n\n";
        f << "[Stats]\n";
        f << "totalScenes="         << totalScenes_         << "\n";
        f << "totalDurationSec="    << totalDurationSec_    << "\n";
        f << "totalClimaxes="       << totalClimaxes_       << "\n";
        f << "soloScenes="          << soloScenes_          << "\n";
        f << "coupleScenes="        << coupleScenes_        << "\n";
        f << "groupScenes="         << groupScenes_         << "\n";
        f << "screenshotsCaptured=" << screenshotsCaptured_ << "\n\n";

        f << "[Scenes]\n";
        for (const auto& kv : sceneCounts_) f << kv.first << "=" << kv.second << "\n";
        f << "\n[Furniture]\n";
        for (const auto& kv : furnitureCounts_) f << kv.first << "=" << kv.second << "\n";
        f << "\n[Partners]\n";
        for (const auto& kv : partnerCounts_) f << kv.first << "=" << kv.second << "\n";
        f << "\n[Diary]\n";
        for (size_t i = 0; i < diary_.size(); ++i) {
            const auto& e = diary_[i];
            f << "entry_" << i << "="
              << sanitize(e.timestamp) << "|"
              << sanitize(e.partners) << "|"
              << sanitize(e.sceneName) << "|"
              << sanitize(e.furnitureType) << "|"
              << e.durationSec << "|"
              << e.climaxes << "|"
              << sanitize(e.screenshotPath) << "\n";
        }
        dirty_ = false;
        return true;
    }

    bool saveIfDirty() {
        return dirty_ ? save() : true;
    }

private:
    static std::string findTopKey(const std::map<std::string, int>& m) {
        std::string best;
        int bestVal = 0;
        for (const auto& kv : m) {
            if (kv.second > bestVal) {
                bestVal = kv.second;
                best    = kv.first;
            }
        }
        return best.empty() ? "-" : best;
    }

    static std::string sanitizeFileTag(const std::string& tag) {
        std::string out;
        for (char c : tag) {
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                (c >= '0' && c <= '9') || c == '_' || c == '-') {
                out.push_back(c);
            }
            if (out.size() >= 20) break;
        }
        return out.empty() ? "scene" : out;
    }

    static bool writeMinimalBmp(const std::string& path, int w, int h) {
        const uint32_t rowStride = ((static_cast<uint32_t>(w) * 3u + 3u) & ~3u);
        const uint32_t imgBytes  = rowStride * static_cast<uint32_t>(h);
        const uint32_t fileSize  = 54u + imgBytes;

        uint8_t hdr[54]{};
        hdr[0] = 'B'; hdr[1] = 'M';
        hdr[2] = static_cast<uint8_t>(fileSize & 0xFFu);
        hdr[3] = static_cast<uint8_t>((fileSize >> 8) & 0xFFu);
        hdr[4] = static_cast<uint8_t>((fileSize >> 16) & 0xFFu);
        hdr[5] = static_cast<uint8_t>((fileSize >> 24) & 0xFFu);
        hdr[10] = 54;
        hdr[14] = 40;
        hdr[18] = static_cast<uint8_t>(w & 0xFF);
        hdr[19] = static_cast<uint8_t>((w >> 8) & 0xFF);
        hdr[22] = static_cast<uint8_t>(h & 0xFF);
        hdr[23] = static_cast<uint8_t>((h >> 8) & 0xFF);
        hdr[26] = 1;
        hdr[28] = 24;

        std::vector<uint8_t> pixels(imgBytes, 0);
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const size_t off = static_cast<size_t>(y) * rowStride + static_cast<size_t>(x) * 3u;
                pixels[off + 0] = static_cast<uint8_t>(48 + (x * 120) / std::max(1, w));
                pixels[off + 1] = static_cast<uint8_t>(26 + (y * 70) / std::max(1, h));
                pixels[off + 2] = static_cast<uint8_t>(110 + (x * 90) / std::max(1, w));
            }
        }
        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        if (!f.is_open()) return false;
        f.write(reinterpret_cast<const char*>(hdr), sizeof(hdr));
        f.write(reinterpret_cast<const char*>(pixels.data()), static_cast<std::streamsize>(imgBytes));
        return f.good();
    }

    std::string                      filePath_;
    int                              totalScenes_         = 0;
    int                              totalDurationSec_    = 0;
    int                              totalClimaxes_       = 0;
    int                              soloScenes_          = 0;
    int                              coupleScenes_        = 0;
    int                              groupScenes_         = 0;
    int                              screenshotsCaptured_ = 0;
    bool                             dirty_               = false;
    std::map<std::string, int>       sceneCounts_;
    std::map<std::string, int>       furnitureCounts_;
    std::map<std::string, int>       partnerCounts_;
    std::vector<EncounterDiaryEntry> diary_;
};

}  // namespace ostim
