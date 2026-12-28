#pragma once

#include "decoder.h"

namespace hevc {
// Parse the unframed NAL payload (without its two-byte header).
Sequence parseSps(const uint8_t *payload, size_t size);
double vpsRate(const uint8_t *payload, size_t size);
} // namespace hevc
