#pragma once

#include "multilingual_ocr.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>

namespace compact_line {
// A narrow crop can leave page segmentation without any margin or baseline.
// Only treat a single band on a uniform background as a label.
struct Band {
    RECT ink;
    int background;
    int contrast;
};

inline std::optional<Band> Find(const std::vector<unsigned char>& gray, int w, int h) {
    if (w < 3 || h < 6 || w > 1600 || h > 96) return {};
    std::array<int, 256> border{};
    for (int x = 0; x < w; ++x) {
        ++border[gray[x]];
        ++border[gray[(h - 1) * w + x]];
    }
    for (int y = 1; y < h - 1; ++y) {
        ++border[gray[y*w]];
        ++border[gray[y*w+w-1]];
    }
    const auto peak = std::max_element(border.begin(), border.end());
    if (*peak * 2 < 2 * (w + h - 2)) return {};
    const int bg = int(peak - border.begin());
    const auto [low, high] = std::minmax_element(gray.begin(), gray.end());
    const int contrast = std::max(bg - *low, *high - bg);
    if (contrast < 16 || std::min(bg - *low, *high - bg) > contrast / 4) return {};
    RECT box{w, h, 0, 0};
    int ink = 0, gap = 0;
    for (int y = 0; y < h; ++y) {
        int left = w, right = 0;
        for (int x = 0; x < w; ++x) {
            if (std::abs(gray[y*w+x] - bg) * 4 < contrast) continue;
            left = std::min(left, x);
            right = x + 1;
            ++ink;
        }
        if (left == w) continue;
        if (box.bottom) gap = std::max<int>(gap, y - box.bottom);
        box = {std::min<LONG>(left, box.left), std::min<LONG>(y, box.top),
               std::max<LONG>(right, box.right), y + 1};
    }
    const int width = box.right - box.left, height = box.bottom - box.top;
    if (height < 6 || height > 40 || width < 3 || width * 2 < height ||
        gap > std::max(2, height / 7) || ink < 8 || ink * 4 > width * height * 3) return {};
    return Band{box, bg, contrast};
}

// Some models report a space even when a thin baseline stroke connects
// two identifiers. Require visible ink across the gap, below both bodies.
inline void JoinUnderscores(std::vector<RecognizedWord>& row, const Band& band,
                            const std::vector<unsigned char>& gray, int w) {
    const int height = band.ink.bottom - band.ink.top;
    for (size_t i = 1; i < row.size();) {
        auto& a = row[i-1];
        const auto& b = row[i];
        const int left = a.bounds.right, right = b.bounds.left, gap = right - left;
        if (gap < 3 || gap > height || a.text.back() == L'_' || b.text.front() == L'_') {
            ++i;
            continue;
        }
        int first = band.ink.bottom, last = 0;
        for (int y = band.ink.top; y < band.ink.bottom; ++y) {
            int count = 0;
            for (int x = left; x < right; ++x)
                count += std::abs(gray[y*w+x] - band.background) * 4 >= band.contrast;
            if (count * 2 < gap) continue;
            first = std::min(first, y);
            last = y + 1;
        }
        if (last == band.ink.bottom && last - first <= std::max(1, height / 8) &&
            first >= std::min(a.bounds.bottom, b.bounds.bottom) && gap >= height / 3) {
            a.text += L'_';
            a.text += b.text;
            a.confidence = std::min(a.confidence, b.confidence);
            UnionRect(&a.bounds, &a.bounds, &b.bounds);
            a.bounds.bottom = last;
            row.erase(row.begin() + i);
        } else {
            ++i;
        }
    }
}

// Resampling can change the apparent script of a short word. Compare the
// original pixels once, never infer a spelling from a dictionary or a code.
inline void CheckScript(std::vector<RecognizedWord>& row, const auto& nativeScan) {
    const auto alphabetic = [](const RecognizedWord& word) {
        return word.text.size() >= 4 && std::all_of(word.text.begin(), word.text.end(),
            [](wchar_t c) { return IsCharAlphaW(c) != FALSE; });
    };
    const auto uncertain = [&](const auto& word) { return word.confidence < 92 && alphabetic(word); };
    if (std::none_of(row.begin(), row.end(), uncertain)) return;
    const auto native = nativeScan();
    if (native.size() != 1 || native.front().size() != row.size()) return;
    for (size_t i = 0; i < row.size(); ++i) {
        auto& word = row[i];
        const auto& other = native.front()[i];
        if (!uncertain(word) || !alphabetic(other) || word.text.size() != other.text.size() ||
            other.confidence < 90 || other.confidence + 1 < word.confidence) continue;
        const auto& a = word.bounds;
        const auto& b = other.bounds;
        if (std::abs(a.left - b.left) <= 2 && std::abs(a.right - b.right) <= 2 &&
            std::abs(a.top - b.top) <= 2 && std::abs(a.bottom - b.bottom) <= 2) word = other;
    }
}

inline std::vector<std::vector<RecognizedWord>> Read(const std::vector<unsigned char>& gray, int w, int h,
                                                     const auto& scan, std::stop_token cancel) {
    const auto band = Find(gray, w, h);
    if (!band) return {};
    const int height = band->ink.bottom - band->ink.top;
    const int scale = height <= 14 ? 3 : height <= 26 ? 2 : 1;
    constexpr int pad = 12;
    const int sw = w * scale + 2 * pad, sh = h * scale + 2 * pad;
    // Keep the original grayscale range for high-contrast antialiased letters.
    const int bg = band->contrast < 100 ? 255 : std::max(band->background, 255 - band->background);
    const auto sample = [&](int x, int y) -> double {
        if (x < 0 || x >= w || y < 0 || y >= h) return bg;
        const int p = gray[y*w+x];
        if (band->contrast < 100) return 255 - std::abs(p - band->background) * 255 / band->contrast;
        return band->background < 128 ? 255 - p : p;
    };
    std::vector<unsigned char> raster(size_t(sw) * sh, static_cast<unsigned char>(bg));
    for (int y = 0; y < h * scale; ++y) {
        if (cancel.stop_requested()) return {};
        const double sy = (y + .5) / scale - .5;
        const int iy = int(std::floor(sy));
        for (int x = 0; x < w * scale; ++x) {
            const double sx = (x + .5) / scale - .5;
            const int ix = int(std::floor(sx));
            const auto row = [&](int yy) { return std::lerp(sample(ix, yy), sample(ix+1, yy), sx - ix); };
            raster[(y+pad)*sw+x+pad] = static_cast<unsigned char>(
                std::lround(std::lerp(row(iy), row(iy+1), sy - iy)));
        }
    }
    auto rows = scan(raster, sw, sh, 7);
    if (rows.size() != 1 || rows.front().empty() || cancel.stop_requested()) return {};
    RECT covered{};
    for (auto& word : rows.front()) {
        if (word.confidence < 60 || (word.text.size() == 1 && word.confidence < 75)) return {};
        auto& b = word.bounds;
        b = {std::max(0L, (b.left - pad) / scale), std::max(0L, (b.top - pad) / scale),
             std::min<LONG>(w, (b.right - pad + scale - 1) / scale),
             std::min<LONG>(h, (b.bottom - pad + scale - 1) / scale)};
        if (IsRectEmpty(&b)) return {};
        UnionRect(&covered, &covered, &b);
    }
    const int tolerance = std::max(2, height / 4);
    if (covered.left > band->ink.left + tolerance || covered.right < band->ink.right - tolerance ||
        covered.top > band->ink.top + tolerance || covered.bottom < band->ink.bottom - tolerance) return {};
    JoinUnderscores(rows.front(), *band, gray, w);
    if (scale > 1) CheckScript(rows.front(), [&] { return scan(gray, w, h, 3); });
    if (cancel.stop_requested()) return {};
    return rows;
}
}
