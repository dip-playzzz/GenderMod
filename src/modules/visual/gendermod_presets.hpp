#pragma once

namespace gendermod {

// A body part is one or two stacked boxes. Sizes are half-extents in blocks.
struct Layer {
    float width;       // multiplier on the preset's half width
    float height;      // multiplier on the preset's half height
    float depth;       // multiplier on the preset's half depth
    bool attachFront;  // sits on the front face of the first layer instead of being centered on it
};

struct Preset {
    const char* name;
    float halfWidth;
    float halfHeight;
    float halfDepth;
    float spacing;        // centre-to-centre, blocks
    int heightPercent;    // height on the body, % of the player's height
    float physicsScale;   // multiplies the Bounce strength
    int layerCount;
    Layer layers[2];
};

enum PresetId { Female = 0, Male = 1, Subtle = 2, Custom = 3, PresetCount = 4 };

inline constexpr Preset kPresets[PresetCount] = {
    {"Female", 0.055f, 0.055f, 0.055f, 0.19f, 64, 1.00f, 2, {{1.0f, 1.0f, 1.0f, false}, {0.55f, 0.55f, 0.50f, true}}},
    {"Male",   0.070f, 0.045f, 0.022f, 0.17f, 69, 0.25f, 1, {{1.0f, 1.0f, 1.0f, false}, {0, 0, 0, false}}},
    {"Subtle", 0.050f, 0.040f, 0.032f, 0.16f, 66, 0.50f, 1, {{1.0f, 1.0f, 1.0f, false}, {0, 0, 0, false}}},
    // Custom starts from the Female shape; the width/height/depth/spacing/height settings apply on top.
    {"Custom", 0.055f, 0.055f, 0.055f, 0.19f, 64, 1.00f, 2, {{1.0f, 1.0f, 1.0f, false}, {0.55f, 0.55f, 0.50f, true}}},
};

}  // namespace gendermod
