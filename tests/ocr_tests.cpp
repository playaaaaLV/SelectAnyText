#include "multilingual_ocr.h"
#include "inline_graphics.h"
#include "capture_region.h"
#include "transfer.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iostream>
#include <stdexcept>

namespace {
void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

Image Render(const std::vector<std::wstring>& phrases, bool dark, bool mixed = false,
             int repetitions = 1, int fontSize = 32, int width = 1000, int height = 0) {
    const auto lineCount = static_cast<int>(phrases.size()) * repetitions;
    const auto lineHeight = fontSize + 20;
    Image image{width, height ? height : 24 + lineHeight * lineCount};
    image.pixels.resize(static_cast<size_t>(image.width) * image.height);
    const auto dc = CreateCompatibleDC(nullptr);
    BITMAPINFO info{};
    info.bmiHeader = {sizeof(BITMAPINFOHEADER), image.width, -image.height, 1, 32, BI_RGB};
    void* pixels = nullptr;
    const auto bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
    const auto font = CreateFontW(-fontSize, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
        DEFAULT_PITCH, L"Segoe UI");
    Check(dc && bitmap && font, "Cannot render OCR fixture");
    const auto oldBitmap = SelectObject(dc, bitmap);
    const auto oldFont = SelectObject(dc, font);
    SetDCBrushColor(dc, dark ? RGB(24,24,24) : RGB(248,248,248));
    const RECT area{0,0,image.width,image.height};
    FillRect(dc, &area, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    SetBkMode(dc, TRANSPARENT);
    for (int line = 0; line < lineCount; ++line) {
        const bool lightPanel = mixed && line == lineCount - 1;
        if (lightPanel) {
            const RECT panel{0, 12 + line * lineHeight, image.width, image.height};
            SetDCBrushColor(dc, RGB(248,248,248));
            FillRect(dc, &panel, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        }
        SetTextColor(dc, dark && !lightPanel ? RGB(248,248,248) : RGB(24,24,24));
        const auto& phrase = phrases[line % phrases.size()];
        TextOutW(dc, 24, 12 + line * lineHeight, phrase.data(), static_cast<int>(phrase.size()));
    }
    GdiFlush();
    std::memcpy(image.pixels.data(), pixels, image.pixels.size() * sizeof(uint32_t));
    SelectObject(dc, oldFont);
    SelectObject(dc, oldBitmap);
    DeleteObject(font);
    DeleteObject(bitmap);
    DeleteDC(dc);
    return image;
}

Image Sample(bool dark, bool mixed = false, int repetitions = 1) {
    return Render({L"Copy this text", L"Привет, мир!", L"Labdien, kā klājas?"}, dark, mixed, repetitions);
}

void CheckGraphicMask() {
    for (bool dark : {false,true}) {
        const auto plain = Render({L"0  File (42)", L"+  Item_1", L"•  Price: 0.01"}, dark, false, 2, 20, 200);
        Check(!inline_graphics::MaskRepeated(plain, {}), "Text, digits or bullets mistaken for artwork");
        auto decorated = plain;
        const uint32_t paint = dark ? 0x96aaff : 0x993355;
        for (int line = 0; line < 6; ++line) {
            const int left = 4 + line%3;
            const int top = 14 + line*40;
            for (int y = top; y < top+15; ++y)
                for (int x = left; x < left+15; ++x)
                    decorated.pixels[y*plain.width+x] = paint;
            if (line == 0) Check(!inline_graphics::MaskRepeated(decorated, {}),
                                 "An isolated colored token must be preserved");
        }
        const auto masked = inline_graphics::MaskRepeated(decorated, {});
        Check(masked && masked->pixels == plain.pixels, "Mask changed adjacent text or missed recurring artwork");
    }
}

Image ColoredSample(uint32_t color) {
    auto image = Sample(false);
    const auto glyphs = image.pixels;
    for (int y = 0; y < image.height; ++y) for (int x = 0; x < image.width; ++x) {
        const auto i = static_cast<size_t>(y) * image.width + x;
        const unsigned background = 70 + (x / 13 + y / 7) % 160;
        const unsigned ink = (248 - std::min(248u, glyphs[i] & 255)) * 255 / 224;
        uint32_t pixel = 0;
        for (int shift = 0; shift < 24; shift += 8) {
            pixel |= (((color >> shift & 255) * ink + background * (255 - ink)) / 255) << shift;
        }
        image.pixels[i] = pixel;
    }
    return image;
}

Image SmallScreenText(bool dark) {
    return Render({
        L"Остаётся одно существенное ограничение: нынешний EXE не подписан и может вызывать SmartScreen.",
        L"Исходники приведены в порядок, история очищена, описание и лицензии включены.",
        L"Store Web Installer: Microsoft, MSIX, v1.0.",
        L"Labdien, kā klājas? Āboli, ķirši, ģimene, ļaudis, šodien, ūdens, žurnāls."
    }, dark, false, 1, 16, 3840, 2160);
}

std::wstring Text(const std::vector<std::vector<RecognizedWord>>& lines) {
    std::wstring text;
    for (const auto& line : lines) {
        for (const auto& word : line) {
            if (!text.empty()) text += L' ';
            text += word.text;
        }
    }
    return text;
}

void CheckContains(const std::wstring& text, std::wstring_view expected, const char* message) {
    if (text.find(expected) == text.npos) {
        const auto bytes = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
            nullptr, 0, nullptr, nullptr);
        std::string utf8(bytes, '\0');
        WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
            utf8.data(), bytes, nullptr, nullptr);
        std::cerr << "Recognized: " << utf8 << '\n';
        throw std::runtime_error(message);
    }
}

void CheckLanguages(const std::wstring& text) {
    CheckContains(text, L"Copy this text", "English recognition changed");
    CheckContains(text, L"Привет, мир!", "Russian recognition changed");
    CheckContains(text, L"Labdien, kā klājas?", "Latvian recognition changed");
}

OcrResult Wait(OcrWorker& worker) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (std::chrono::steady_clock::now() < until) {
        if (auto result = worker.TakeResult()) return std::move(*result);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    throw std::runtime_error("OCR worker timed out");
}

Image Label(const std::wstring& text, int size, bool dark, int margin) {
    const auto source = Render({text}, dark, false, 1, size, 480);
    RECT ink{source.width, source.height, 0, 0};
    for (int y = 0; y < source.height; ++y) for (int x = 0; x < source.width; ++x) {
        if (std::abs(int(source.pixels[0] & 255) - int(source.pixels[y*source.width+x] & 255)) <= 55)
            continue;
        ink = {std::min<LONG>(x, ink.left), std::min<LONG>(y, ink.top),
               std::max<LONG>(x+1, ink.right), std::max<LONG>(y+1, ink.bottom)};
    }
    InflateRect(&ink, margin, margin);
    return CropForOcr(source, ink);
}

void CheckLabels(OcrWorker& worker) {
    for (const auto* expected : {L"API", L"7", L"42", L"ZX-81", L"SKU_42", L"SKU 42", L"USB-C",
                                 L"192.168.0.1", L"v1.3.2", L"C++17", L"ШИМ", L"Блок 12", L"Rīga"}) {
        for (int size : {14,26}) {
            auto image = Label(expected, size, size == 14, 1);
            const POINT origin{523, 207};
            image.origin = origin;
            const POINT end{origin.x + image.width, origin.y + image.height};
            worker.Submit(15, std::move(image));
            const auto result = Wait(worker);
            const auto selection = result.layout.Select(end, origin);
            CheckContains(selection.text, expected, "A tightly selected short label changed");
            Check(selection.text == expected && selection.highlights.size() == 1 &&
                  result.layout.frame.cosine == 1, "Short label gained extra text or wrong orientation");
            const auto b = selection.highlights.front();
            Check(b.left <= origin.x + 2 && b.top <= origin.y + 2 &&
                  b.right >= end.x - 2 && b.bottom >= end.y - 2 &&
                  b.left >= origin.x - 2 && b.top >= origin.y - 2 &&
                  b.right <= end.x + 2 && b.bottom <= end.y + 3,
                  "Scaled label did not map back to the original ink");
        }
    }
    for (const bool dark : {false,true}) {
        auto faint = Label(L"API", 26, dark, 2);
        for (auto& pixel : faint.pixels) {
            const auto gray = 110u + (pixel & 255) / 6;
            pixel = gray * 0x010101;
        }
        worker.Submit(19, std::move(faint));
        const auto result = Wait(worker);
        Check(!result.error && result.layout.text == L"API", "Low-contrast label changed");
    }
    worker.Submit(16, Image{100, 40, std::vector<uint32_t>(4000, 0xff282828)});
    const auto blank = Wait(worker);
    Check(!blank.error && blank.layout.text.empty(), "Blank selection created text");
}

void CheckOblique(OcrWorker& worker, const Image& label, double degrees) {
    Image crop{340, 340, {}, {431, 122}};
    crop.pixels.assign(size_t(crop.width) * crop.height, label.pixels[0]);
    const double theta = degrees * std::acos(-1.) / 180, c = std::cos(theta), s = std::sin(theta);
    for (int y = 0; y < crop.height; ++y) for (int x = 0; x < crop.width; ++x) {
        const double dx = x - 170., dy = y - 170.;
        const long u = std::lround(c * dx + s * dy + label.width * .5);
        const long v = std::lround(-s * dx + c * dy + label.height * .5);
        if (u >= 0 && u < label.width && v >= 0 && v < label.height)
            crop.pixels[y * crop.width + x] = label.pixels[v * label.width + u];
    }
    worker.Submit(9, std::move(crop));
    auto result = Wait(worker);
    auto selection = result.layout.Select({431,122}, {771,462});
    CheckContains(selection.text, L"Vertical label", "Deskewed text changed");
    if (degrees == 180.) {
        Check(result.layout.frame.cosine < -.999, "Upside-down label lost its reading direction");
        return;
    }
    Check(selection.polygons.size() == 1, "Expected a single inclined band");
    const auto& p = selection.polygons.front();
    const double dx = p[1].x - p[0].x, dy = p[1].y - p[0].y;
    Check((dx * c + dy * s) / std::hypot(dx, dy) > .999, "Band has the wrong reading angle");
    // Verify the actual painted geometry covers the source glyphs at the crop offset.
    int misses = 0, ink = 0;
    for (int y = 0; y < label.height; ++y) for (int x = 0; x < label.width; ++x) {
        if ((label.pixels[y * label.width + x] & 255) > 80) continue;
        const double sx = 601 + c * (x - label.width * .5) - s * (y - label.height * .5);
        const double sy = 292 + s * (x - label.width * .5) + c * (y - label.height * .5);
        ++ink;
        for (size_t i = 0; i < p.size(); ++i) {
            const auto q = p[(i+1) % 4];
            if ((q.x-p[i].x)*(sy-p[i].y) < (q.y-p[i].y)*(sx-p[i].x)) { ++misses; break; }
        }
    }
    Check(ink && misses * 100 < ink, "Band misses source glyphs");
}
}

int main() {
    try {
        CheckGraphicMask();
        const MultilingualOcr engine;
        if (!engine) {
            std::cout << "OCR checks require the bundled runtime and eng/lav/rus models beside this executable.\n";
            return 77;
        }
        CheckLanguages(Text(engine.Recognize(Sample(false))));
        Check(engine.Recognize(Image{640,480,{1}}).empty(), "Truncated raster reached OCR");
        const auto twoLines = Render({L"Menu", L"Open"}, false, false, 1, 16, 120);
        Check(engine.Recognize(twoLines, {}, OcrPass::CompactLine).empty(),
              "The short-label pass flattened multiple rows");
        Image tile{48, 48, std::vector<uint32_t>(48*48, 0xeeeeee)};
        for (int y = 8; y < 40; ++y) std::fill_n(tile.pixels.begin() + y*48+8, 32, 0x222222);
        Check(engine.Recognize(tile, {}, OcrPass::CompactLine).empty(),
              "A solid square was mistaken for a short label");
        CheckLanguages(Text(engine.Recognize(Sample(true))));
        CheckLanguages(Text(engine.Recognize(Sample(true, true, 3))));
        for (const auto color : {0xffd200u, 0x00dcffu, 0xe628c8u}) {
            CheckLanguages(Text(engine.Recognize(ColoredSample(color))));
        }

        std::stop_source cancelled;
        cancelled.request_stop();
        Check(engine.Recognize(Sample(true), cancelled.get_token()).empty(), "Pre-cancelled scan ran");
        std::stop_source active;
        const auto dense = Sample(true, false, 10);
        std::jthread cancel([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(75));
            active.request_stop();
        });
        Check(engine.Recognize(dense, active.get_token()).empty(), "Cancelled scan returned partial text");
        CheckLanguages(Text(engine.Recognize(Sample(false))));

        const auto owner = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0,
            HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
        Check(owner != nullptr, "Cannot create OCR test owner");
        {
            OcrWorker worker(owner, WM_APP + 1);
            worker.Submit(1, Sample(false));
            Check(Wait(worker).error == nullptr, "Worker warmup failed");
            CheckLabels(worker);
            // Leave a completed result unread, then replace it. The old
            // notification must not expose the stale result after Submit.
            MSG message{};
            while (PeekMessageW(&message, owner, WM_APP+1, WM_APP+1, PM_REMOVE)) {}
            worker.Submit(17, Sample(false));
            const auto deadline = GetTickCount64() + 10000;
            while (!PeekMessageW(&message, owner, WM_APP+1, WM_APP+1, PM_REMOVE)) {
                Check(GetTickCount64() < deadline, "Missing worker completion notification");
                Sleep(1);
            }
            worker.Submit(18, Sample(true));
            const auto newest = Wait(worker);
            Check(newest.captureId == 18 && !newest.error, "Previously completed job survived Submit");
            auto list = Render({L"Check directory", L"Background task", L"File uploaded"},
                               false, false, 10, 16, 300);
            worker.Submit(11, std::move(list));
            const auto upright = Wait(worker);
            Check(!upright.error && upright.layout.lines.size() == 30 &&
                  upright.layout.frame.cosine == 1, "Tall list lost rows or changed orientation");
            for (const bool dark : {false, true}) {
                worker.Submit(10, SmallScreenText(dark));
                const auto small = Wait(worker);
                Check(!small.error, "Small screen text recognition failed");
                const auto text = small.layout.Select({0,0}, {3840,2160}).text;
                CheckContains(text, L"Остаётся одно существенное ограничение:",
                    "Small Russian text lost letters or punctuation on a large screen");
                CheckContains(text, L"порядок, история очищена,", "Small-text commas were lost");
                CheckContains(text, L"Store Web Installer: Microsoft", "English product names were changed");
                CheckContains(text, L"v1.0.", "Small-text version was changed");
                CheckContains(text, L"Labdien, kā klājas?", "Small Latvian text lost diacritics");
            }
            // Exercise the actual clipboard layout at a nonzero crop origin.
            const auto label = Render({L"Vertical label"}, false, false, 1, 36, 260, 68);
            for (double degrees : {-147.5, -32., 4.5, 48., 112., 179., 180.}) CheckOblique(worker, label, degrees);
            for (const int direction : {-1, 1}) {
                Image strip{label.height, label.width, {}, {83, 121}};
                strip.pixels.resize(label.pixels.size());
                for (int y = 0; y < label.height; ++y) for (int x = 0; x < label.width; ++x) {
                    const int rx = direction > 0 ? label.height - 1 - y : y;
                    const int ry = direction > 0 ? x : label.width - 1 - x;
                    strip.pixels[ry * strip.width + rx] = label.pixels[y * label.width + x];
                }
                worker.Submit(8, std::move(strip));
                const auto rotated = Wait(worker);
                Check(!rotated.error, "Vertical OCR failed");
                const auto selection = rotated.layout.Select({83,121}, {151,381});
                Check(selection.text == L"Vertical label" && selection.highlights.size() == 1,
                    "Rotated selection lost text, ordering or line geometry");
                const auto box = selection.highlights.front();
                Check(box.left >= 83 && box.right <= 151 && box.top >= 121 && box.bottom <= 381 &&
                    box.bottom-box.top > 3*(box.right-box.left), "Vertical highlight is misplaced");
                Check(rotated.layout.Select({0,0}, {80,380}).text.empty(),
                    "Selection outside the rotated caption must be empty");
            }
            worker.Submit(2, dense);
            std::this_thread::sleep_for(std::chrono::milliseconds(75));
            worker.Submit(3, Sample(true));
            auto result = Wait(worker);
            Check(result.captureId == 3 && !result.error, "Superseded scan produced a result");
            CheckLanguages(result.layout.Select({0,0}, {1000,180}).text);
            worker.Submit(5, dense);
            std::this_thread::sleep_for(std::chrono::milliseconds(75));
            worker.Cancel();
            Check(!worker.TakeResult(), "Cancelled region left a result queued");
            worker.Submit(6, Sample(false));
            const auto recovered = Wait(worker);
            Check(recovered.captureId == 6 && !recovered.error, "Explicit cancellation did not recover");
            CheckLanguages(recovered.layout.Select({0,0}, {1000,180}).text);
            worker.Submit(4, dense);
            std::this_thread::sleep_for(std::chrono::milliseconds(75));
            // Destruction must cancel active OCR before joining its worker thread.
        }
        DestroyWindow(owner);
        std::cout << "OCR checks passed for labels, colors, rotation, 4K, cancellation and shutdown\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
