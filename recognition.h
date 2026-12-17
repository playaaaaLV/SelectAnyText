#pragma once

#include "multilingual_ocr.h"
#include "text_layout.h"

TextLayout RecognizeRegion(const MultilingualOcr& engine, const Image& capture, std::stop_token cancel = {});
