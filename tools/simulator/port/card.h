#pragma once

#include <cstdint>
#include <span>

namespace simulator {
std::span<const uint8_t> SamplePhoto(unsigned index);
}  // namespace simulator
