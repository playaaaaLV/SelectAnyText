#include "capture_region.h"
#include "screen.h"

#include <algorithm>

RECT CaptureRegion(POINT anchor, POINT cursor, int width, int height) {
    if (width <= 0 || height <= 0) return {};
    return {std::clamp(std::min(anchor.x, cursor.x), 0L, static_cast<LONG>(width)),
        std::clamp(std::min(anchor.y, cursor.y), 0L, static_cast<LONG>(height)),
        std::clamp(std::max(anchor.x, cursor.x), 0L, static_cast<LONG>(width)),
        std::clamp(std::max(anchor.y, cursor.y), 0L, static_cast<LONG>(height))};
}

Image CropForOcr(const Image& image, RECT region) {
    return CropForOcr(image.pixels, image.width, image.height, region, image.origin);
}

Image CropForOcr(std::span<const uint32_t> pixels, int width, int height, RECT region, POINT origin) {
    const RECT bounds{0, 0, width, height};
    RECT crop{};
    if (width <= 0 || height <= 0 || pixels.size() != static_cast<size_t>(width) * height ||
        !IntersectRect(&crop, &bounds, &region)) return {};
    Image result{crop.right - crop.left, crop.bottom - crop.top};
    result.origin = {origin.x + crop.left, origin.y + crop.top};
    result.pixels.reserve(static_cast<size_t>(result.width) * result.height);
    for (int row = 0; row < result.height; ++row) {
        const auto start = pixels.data() + static_cast<size_t>(crop.top + row) * width + crop.left;
        result.pixels.insert(result.pixels.end(), start, start + result.width);
    }
    return result;
}
