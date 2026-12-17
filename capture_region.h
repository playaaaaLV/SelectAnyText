#pragma once

#include <windows.h>
#include <cstdint>
#include <span>

struct Image;

RECT CaptureRegion(POINT anchor, POINT cursor, int width, int height);
Image CropForOcr(const Image& image, RECT region);
Image CropForOcr(std::span<const uint32_t> pixels, int width, int height, RECT region, POINT origin = {});
