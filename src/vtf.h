#pragma once
#include <cstdint>
#include <string>
#include <vector>

// Decodes the largest mip level of the first frame of a Valve Texture File into RGBA8.
// Supports the formats used by L4D2 menu images: DXT1/3/5 and the common 24/32-bit layouts.
bool DecodeVtf(const std::string& data, std::vector<uint8_t>& rgba, int& width, int& height);
