#include "recognition.h"
#include "inline_graphics.h"
#include "multilingual_ocr.h"
#include "ocr_color.h"
#include "text_angle.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace {
class WordMetrics {
public:
    WordMetrics() {
        font_ = CreateFontW(-32, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY,
            DEFAULT_PITCH, L"Segoe UI");
        if (dc_ && font_) {
            oldFont_ = SelectObject(dc_, font_);
        }
    }

    ~WordMetrics() {
        if (oldFont_ && oldFont_ != HGDI_ERROR) {
            SelectObject(dc_, oldFont_);
        }
        if (font_) {
            DeleteObject(font_);
        }
        if (dc_) {
            DeleteDC(dc_);
        }
    }

    std::vector<TextStop> Stops(std::wstring_view text, const RECT& rect, size_t offset) const {
        const auto count = static_cast<int>(text.size());
        std::vector<int> advances(text.size());
        std::vector<WORD> types(text.size());
        SIZE size{};
        const bool measured = dc_ && GetTextExtentExPointW(dc_, text.data(), count,
            std::numeric_limits<int>::max(), nullptr, advances.data(), &size) && size.cx > 0;
        bool rightToLeft = false;
        if (GetStringTypeW(CT_CTYPE2, text.data(), count, types.data())) {
            for (const auto type : types) {
                if (type == C2_LEFTTORIGHT || type == C2_RIGHTTOLEFT) {
                    rightToLeft = type == C2_RIGHTTOLEFT;
                    break;
                }
            }
        }
        GetStringTypeW(CT_CTYPE3, text.data(), count, types.data());

        const auto from = static_cast<float>(rightToLeft ? rect.right : rect.left);
        const auto to = static_cast<float>(rightToLeft ? rect.left : rect.right);
        std::vector<TextStop> stops;
        stops.reserve(text.size() + 1);
        stops.push_back({from, offset});
        for (size_t index = 1; index < text.size(); ++index) {
            if (IS_LOW_SURROGATE(text[index]) ||
                (types[index] & (C3_NONSPACING | C3_VOWELMARK)) ||
                text[index] == L'\u200d' || text[index - 1] == L'\u200d') {
                continue;
            }
            const auto ratio = measured ? static_cast<float>(advances[index - 1]) / size.cx
                                        : static_cast<float>(index) / count;
            stops.push_back({from + (to - from) * std::clamp(ratio, 0.0f, 1.0f), offset + index});
        }
        stops.push_back({to, offset + text.size()});
        return stops;
    }

private:
    HDC dc_ = CreateCompatibleDC(nullptr);
    HFONT font_ = nullptr;
    HGDIOBJ oldFont_ = nullptr;
};

void AddFragment(std::vector<TextFragment>& fragments,
                 const std::vector<RecognizedWord>& words, const WordMetrics& metrics) {
    if (words.empty()) {
        return;
    }
    std::wstring text;
    TextLine line;
    line.words.reserve(words.size());
    for (const auto& word : words) {
        if (!text.empty()) text += L' ';
        UnionRect(&line.bounds, &line.bounds, &word.bounds);
        line.words.push_back({metrics.Stops(word.text, word.bounds, text.size()), word.bounds});
        text += word.text;
    }
    fragments.push_back({std::move(line), std::move(text)});
}

using OcrRows = std::vector<std::vector<RecognizedWord>>;

double ReadingQuality(const OcrRows& rows) {
    double score = 0;
    for (const auto& row : rows) for (const auto& word : row) {
        if (word.confidence >= 50 && word.bounds.bottom - word.bounds.top <= word.bounds.right - word.bounds.left)
            score += (word.confidence - 45) * std::min<size_t>(OcrLetterCount(word.text), 16);
    }
    return score;
}

// A tall crop can contain a perfectly ordinary list. Repeated, legible
// horizontal rows across the crop are stronger evidence than its aspect ratio.
bool HasHorizontalRows(const OcrRows& rows, int imageHeight) {
    int count = 0;
    LONG first = imageHeight, last = 0;
    for (const auto& row : rows) {
        const auto word = std::find_if(row.begin(), row.end(), [](const RecognizedWord& w) {
            const auto& b = w.bounds;
            return w.confidence >= 65 && b.right - b.left >= 2 * (b.bottom - b.top) &&
                   OcrLetterCount(w.text) >= 3;
        });
        if (word == row.end()) continue;
        const auto center = (word->bounds.top + word->bounds.bottom) / 2;
        first = std::min(first, center);
        last = std::max(last, center);
        if (++count >= 5 && last - first >= imageHeight / 2) return true;
    }
    return false;
}

bool ClearReading(const OcrRows& rows) {
    // Avoid a second, inverted pass on ordinary, confidently read text.
    // Tiny and fragmentary readings still need the orientation comparison.
    size_t letters = 0;
    for (const auto& row : rows) for (const auto& word : row) {
        if (word.confidence < 85) return false;
        letters += OcrLetterCount(word.text);
    }
    return letters >= 8;
}

// Large display capitals leave sustained, repeated edges even when page
// segmentation returns only a small caption elsewhere in the image.
bool HasMissingTitle(const Image& image, const OcrRows& rows, std::stop_token cancel) {
    if (image.pixels.size() > 1000000 || image.height < 32 || image.width < 24) return false;
    std::vector<bool> covered(image.height);
    for (const auto& row : rows) for (const auto& word : row) {
        if (word.confidence < 60) continue;
        for (int y = std::max(0L, word.bounds.top); y < std::min<LONG>(image.height, word.bounds.bottom); ++y)
            covered[y] = true;
    }
    int run = 0;
    for (int y = 0; y < image.height; ++y) {
        if (cancel.stop_requested()) return false;
        int transitions = 0;
        if (!covered[y]) {
            const auto* p = image.pixels.data() + size_t(y) * image.width;
            for (int x = 2; x < image.width; x += 2)
                transitions += std::abs(text_angle::Luma(p[x]) - text_angle::Luma(p[x - 2])) > 45;
        }
        run = transitions >= 4 ? run + 1 : 0;
        if (run >= 30) return true;
    }
    return false;
}

bool CompleteTitles(const MultilingualOcr& engine, const Image& image, OcrRows& words, std::stop_token cancel) {
    bool recoveredTitle = false;
    if (HasMissingTitle(image, words, cancel)) {
        const auto titles = engine.Recognize(image, cancel, OcrPass::Display);
        for (const auto& row : titles) for (const auto& word : row) {
            if (word.confidence < 70) continue;
            const auto overlaps = [&](const auto& existing) {
                RECT overlap{};
                return std::any_of(existing.begin(), existing.end(), [&](const auto& other) {
                    if (!IntersectRect(&overlap, &word.bounds, &other.bounds)) return false;
                    const auto area = [](RECT r) { return double(r.right-r.left) * (r.bottom-r.top); };
                    return area(overlap) >= .4 * std::min(area(word.bounds), area(other.bounds));
                });
            };
            if (std::none_of(words.begin(), words.end(), overlaps)) {
                words.push_back({word});
                recoveredTitle |= word.bounds.bottom - word.bounds.top >= 30 && word.confidence >= 85;
            }
        }
    }
    return recoveredTitle;
}

TextLayout MakeLayout(const OcrRows& words, ReadingFrame frame) {
    if (words.empty()) return {};
    const WordMetrics metrics;
    std::vector<TextFragment> fragments;
    fragments.reserve(words.size());
    for (const auto& line : words) AddFragment(fragments, line, metrics);
    return TextLayout::FromFragments(std::move(fragments), frame);
}
}

TextLayout RecognizeRegion(const MultilingualOcr& engine, const Image& capture, std::stop_token cancel) {
    if (!capture.Valid() || cancel.stop_requested()) return {};
    // The alpha byte of a screen DIB is undefined.
    const auto first = capture.pixels.front();
    size_t i = 1;
    for (; i < capture.pixels.size(); ++i) {
        if (((first ^ capture.pixels[i]) & 0xffffff) != 0) break;
        if ((i & 16383) == 0 && cancel.stop_requested()) return {};
    }
    if (i == capture.pixels.size()) return {};

    const auto cleaned = inline_graphics::MaskRepeated(capture, cancel);
    const auto& image = cleaned ? *cleaned : capture;
    ReadingFrame frame{double(image.origin.x), double(image.origin.y)};
    const double angle = text_angle::Estimate(image, cancel);
    const bool inclined = std::abs(angle) >= .5 && std::abs(angle) <= 89.5;
    // A single short token can have stronger vertical than horizontal edges.
    if (image.height <= 96 && image.width <= 1600 && (!inclined || image.width <= 2 * image.height)) {
        auto label = engine.Recognize(image, cancel, OcrPass::CompactLine);
        if (!label.empty() && (!inclined || (label.front().size() == 1 && label.front()[0].text.size() <= 3)))
            return MakeLayout(label, frame);
    }
    auto words = engine.Recognize(image, cancel);
    if (cancel.stop_requested()) return {};
    const bool recoveredTitle = !inclined && CompleteTitles(engine, image, words, cancel);
    double best = ReadingQuality(words);
    Image winningRaster;
    const auto consider = [&](double degrees, OcrPass pass, double minimum) {
        if (cancel.stop_requested()) return false;
        auto aligned = text_angle::Align(image, degrees, cancel);
        if (aligned.image.pixels.empty()) return false;
        auto candidate = engine.Recognize(aligned.image, cancel, pass);
        const auto score = ReadingQuality(candidate);
        if (score < 60 || score < minimum) return false;
        best = score;
        words = std::move(candidate);
        frame = aligned.frame;
        if (pass == OcrPass::AlignedLine) winningRaster = std::move(aligned.image);
        return true;
    };
    bool aligned = false;
    if (inclined) {
        // An already readable, lightly tilted line still needs its true baseline.
        for (double offset : {0., 180., 90., -90.}) {
            if (consider(angle + offset, OcrPass::AlignedLine, best * (aligned ? 1.04 : .94)))
                aligned = true;
        }
        if (aligned) CompleteTitles(engine, winningRaster, words, cancel);
    }
    const bool tallWord = std::any_of(words.begin(), words.end(), [](const auto &row) {
        return std::any_of(row.begin(), row.end(), [](const auto &word) {
            return word.text.size() >= 3 &&
                   word.bounds.bottom - word.bounds.top > 2 * (word.bounds.right - word.bounds.left);
        });
    });
    if (!aligned && ((image.height > image.width && !recoveredTitle) || tallWord ||
                     (words.empty() && image.height * 2 >= image.width)) &&
        !HasHorizontalRows(words, image.height)) {
        consider(90, OcrPass::Display, best * 1.12);
        consider(-90, OcrPass::Display, best * 1.12);
    }
    // Inverted type can yield a few confident but incorrect short words.
    // Compare both directions for short horizontal selections as well as empty ones.
    if (!inclined && frame.sine == 0 && (best < 65 || (std::abs(angle) < 1 &&
        words.size() <= 3 && image.pixels.size() <= 1000000 && !ClearReading(words))) && !cancel.stop_requested())
        consider(180, OcrPass::AlignedLine, best * 1.12);
    if (cancel.stop_requested()) return {};
    return MakeLayout(words, frame);
}
