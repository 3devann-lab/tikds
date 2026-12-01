#pragma once
#include <stdint.h>

// all UI colors live here
namespace theme {

// 0xRRGGBB -> citro2d ABGR8888
constexpr uint32_t rgb(uint32_t rrggbb, uint8_t alpha = 0xFF) {
	return ((uint32_t) alpha << 24) | ((rrggbb & 0xFF) << 16) | (rrggbb & 0xFF00) | ((rrggbb >> 16) & 0xFF);
}
constexpr uint32_t with_alpha(uint32_t abgr, uint8_t alpha) {
	return (abgr & 0x00FFFFFF) | ((uint32_t) alpha << 24);
}

struct Palette {
	uint32_t background;
	uint32_t surface;
	uint32_t surface_raised;
	uint32_t accent;
	uint32_t accent2;
	uint32_t text;
	uint32_t text_secondary;
	uint32_t error;
};

constexpr Palette DARK = {
	rgb(0x0E0E12),
	rgb(0x1C1C24),
	rgb(0x2A2A36),
	rgb(0xFF4F8B),
	rgb(0x3FE0D0),
	rgb(0xF5F5F7),
	rgb(0xA0A0AE),
	rgb(0xFF5A5A),
};

constexpr Palette LIGHT = {
	rgb(0xF5F5F7),
	rgb(0xFFFFFF),
	rgb(0xE4E4EA),
	rgb(0xE0306E),
	rgb(0x0FA898),
	rgb(0x16161C),
	rgb(0x5A5A66),
	rgb(0xD93030),
};

const Palette &current();

} // namespace theme
