#pragma once

#include "caption_ocr.h"

#include <optional>
#include <unordered_map>

namespace inline_graphics {
using caption::Distance;
using caption::Rgb;

struct Island {
    int left, top, right, bottom;
    int width() const { return right - left; }
    int height() const { return bottom - top; }
};

inline std::optional<uint32_t> GraphicPaint(Island icon, const auto &pixel, const auto &ink) {
    // A broad flat patch of paint distinguishes artwork from thin glyph strokes.
    int solid = 0, foreground = 0;
    uint32_t paint = 0;
    std::vector<int> squares(icon.width() + 1);
    for (int yy = icon.top; yy < icon.bottom; ++yy) {
        int diagonal = 0;
        for (int xx = icon.left; xx < icon.right; ++xx) {
            const int col = xx - icon.left + 1, previous = squares[col];
            const auto p = pixel(xx, yy) & 0xffffff;
            squares[col] = 0;
            if (ink(xx, yy)) {
                ++foreground;
                squares[col] = 1;
                if (xx > icon.left && yy > icon.top && (pixel(xx - 1, yy) & 0xffffff) == p &&
                    (pixel(xx, yy - 1) & 0xffffff) == p && (pixel(xx - 1, yy - 1) & 0xffffff) == p)
                    squares[col] += std::min({diagonal, previous, squares[col - 1]});
                if (squares[col] > solid) {
                    solid = squares[col];
                    paint = p;
                }
            }
            diagonal = previous;
        }
    }
    if (solid < std::max(3, icon.height() / 3) || foreground < icon.width() * icon.height() * .55) return {};
    return paint;
}

// Only inspect isolated, repeated artwork alongside text on flat backgrounds.
// The unmodified capture remains the coordinate system for all OCR boxes.
inline std::optional<Image> MaskRepeated(const Image &image, std::stop_token cancel) {
    const int w = image.width, h = image.height;
    if (w < 20 || h < 20) return {};
    const size_t step = std::max<size_t>(1, image.pixels.size() / 2048);
    uint32_t background = 0;
    int votes = 0, samples = 0, matches = 0;
    for (size_t i = 0; i < image.pixels.size(); i += step) {
        const auto color = image.pixels[i] & 0xffffff;
        if (!votes) background = color;
        votes += color == background ? 1 : -1;
        ++samples;
    }
    for (size_t i = 0; i < image.pixels.size(); i += step)
        matches += (image.pixels[i] & 0xffffff) == background;
    if (matches < samples * .60) return {};

    const auto pixel = [&](int x, int y) { return image.pixels[size_t(y) * w + x]; };
    const auto bg = Rgb(background);
    const auto ink = [&](int x, int y) { return Distance(Rgb(pixel(x, y)), bg) > 32; };
    const auto occupied = [&](int y) {
        for (int x = 0; x < w; ++x)
            if (ink(x, y)) return true;
        return false;
    };
    std::unordered_map<uint64_t, std::vector<Island>> groups;
    for (int y = 0; y < h;) {
        if (cancel.stop_requested()) return {};
        if (!occupied(y)) {
            ++y;
            continue;
        }
        const int top = y++;
        while (y < h && occupied(y)) {
            if (cancel.stop_requested()) return {};
            ++y;
        }
        if (y - top < 8 || y - top > 96) continue;
        std::vector<Island> islands;
        for (int x = 0; x < w; ++x) {
            int first = y, last = top;
            for (int yy = top; yy < y; ++yy)
                if (ink(x, yy)) {
                    first = std::min(first, yy);
                    last = yy + 1;
                }
            if (first == y) continue;
            if (islands.empty() || islands.back().right != x) {
                islands.push_back({x, first, x + 1, last});
            } else {
                auto &box = islands.back();
                box.right = x + 1;
                box.top = std::min(box.top, first);
                box.bottom = std::max(box.bottom, last);
            }
        }
        if (islands.size() < 2) continue;
        for (bool reverse : {false, true}) {
            const auto part = [&](size_t i) { return islands[reverse ? islands.size() - 1 - i : i]; };
            const auto edge = part(0);
            size_t index = 0;
            // A small tree connector can form part of the same recurring graphic.
            if (islands.size() >= 3 && edge.height() * 2 <= part(1).height() &&
                edge.width() >= edge.height() &&
                std::abs(edge.top + edge.bottom - part(1).top - part(1).bottom) <= part(1).height() / 2 &&
                edge.width() < part(1).width() &&
                std::max(edge.left, part(1).left) - std::min(edge.right, part(1).right) <=
                    part(1).height() / 2)
                index = 1;
            const auto icon = part(index);
            const int size = icon.height();
            if (size < 8 || icon.width() < size * .65 || icon.width() > size * 1.6) continue;
            const auto next = part(index + 1);
            const int gap = reverse ? icon.left - next.right : next.left - icon.right;
            if (gap < 2 || gap > size * 2) continue;
            const auto paint = GraphicPaint(icon, pixel, ink);
            if (!paint) continue;
            const int left = reverse ? std::max(0, next.right - 4 * size) : next.left;
            const int right = reverse ? next.right : std::min(w, next.left + 4 * size);
            int nearbyInk = 0, samePaint = 0, textTop = y, textBottom = top;
            for (int yy = top; yy < y; ++yy)
                for (int xx = left; xx < right; ++xx) {
                    if (!ink(xx, yy)) continue;
                    ++nearbyInk;
                    textTop = std::min(textTop, yy);
                    textBottom = yy + 1;
                    samePaint += Distance(Rgb(pixel(xx, yy)), Rgb(*paint)) <= 32;
                }
            if (nearbyInk < size * 2 || samePaint * 8 > nearbyInk || size < (textBottom - textTop) * .7)
                continue;

            const Island box{std::min(icon.left, edge.left), std::min(icon.top, edge.top),
                             std::max(icon.right, edge.right), std::max(icon.bottom, edge.bottom)};
            uint64_t hash = (uint64_t(box.width()) << 32) | box.height();
            for (int yy = box.top; yy < box.bottom; ++yy)
                for (int xx = box.left; xx < box.right; ++xx)
                    hash = (hash ^ (pixel(xx, yy) & 0xffffff)) * 1099511628211ULL;
            auto &occurrences = groups[hash];
            if (occurrences.empty() || occurrences.back().bottom <= top) occurrences.push_back(box);
        }
    }
    std::optional<Image> cleaned;
    for (const auto &[hash, boxes] : groups) {
        if (cancel.stop_requested()) return {};
        if (boxes.size() < 3) continue;
        if (!cleaned) cleaned = image;
        for (const auto &box : boxes)
            for (int yy = box.top; yy < box.bottom; ++yy)
                std::fill_n(cleaned->pixels.begin() + size_t(yy) * w + box.left, box.width(), background);
    }
    return cleaned;
}
} // namespace inline_graphics
