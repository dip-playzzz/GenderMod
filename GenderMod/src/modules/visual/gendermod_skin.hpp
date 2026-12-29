#pragma once

#include <array>
#include <cstdint>

// Samples the chest area of a standard Minecraft skin so the body parts can take the
// player's real skin colors. Pure functions, no game dependencies.
//
// Standard 64x64 layout (scaled for 128/256 wide skins):
//   torso front, base layer : x 20..27, y 20..31
//   torso front, jacket     : same x, y + 16
// The chest patch used here is 4x4 texels per side: x 24..27 (player's left, seen on the
// viewer's right) or x 20..23 (player's right), rows y 21..24.
namespace gendermod::skin {

constexpr int kMaxCells = 4;   // up to 4x4 colored cells per face

struct Patch {
    bool valid = false;
    int n = 1;                                      // cells per side (1, 2 or 4)
    std::uint32_t average = 0xFFE8B88A;             // ARGB
    std::array<std::uint32_t, kMaxCells * kMaxCells> cell{};   // row-major, top-left as seen from the front
};

struct Rgb { float r = 0, g = 0, b = 0; float weight = 0; };

// side: 0 = player's left, 1 = player's right. n must be 1, 2 or 4.
inline bool samplePatch(const std::uint8_t* rgba, std::uint32_t width, std::uint32_t height,
                        int side, int n, Patch& out) {
    out = Patch{};
    if (!rgba || n < 1 || n > kMaxCells || (kMaxCells % n) != 0) return false;
    if (width < 64 || width % 64 != 0 || height < width / 2 || width > 1024) return false;
    const std::uint32_t s = width / 64;
    const std::uint32_t x0 = (side == 0 ? 24u : 20u) * s;
    const std::uint32_t y0 = 21u * s;
    const std::uint32_t patchSize = 4u * s;
    const bool hasJacket = height >= 64u * s;
    if (y0 + patchSize > height || x0 + patchSize > width) return false;

    auto texel = [&](std::uint32_t x, std::uint32_t y, float& r, float& g, float& b, float& a) {
        const std::uint8_t* p = rgba + (static_cast<std::size_t>(y) * width + x) * 4;
        r = p[0]; g = p[1]; b = p[2]; a = p[3] / 255.0f;
        if (hasJacket) {
            const std::uint8_t* q = rgba + (static_cast<std::size_t>(y + 16u * s) * width + x) * 4;
            const float oa = q[3] / 255.0f;
            if (oa > 0.0f) {
                r = r * (1.0f - oa) + q[0] * oa;
                g = g * (1.0f - oa) + q[1] * oa;
                b = b * (1.0f - oa) + q[2] * oa;
                a = a + (1.0f - a) * oa;
            }
        }
    };

    const std::uint32_t cellSize = patchSize / static_cast<std::uint32_t>(n);
    Rgb total;
    for (int cy = 0; cy < n; ++cy) {
        for (int cx = 0; cx < n; ++cx) {
            Rgb sum;
            for (std::uint32_t dy = 0; dy < cellSize; ++dy) {
                for (std::uint32_t dx = 0; dx < cellSize; ++dx) {
                    float r, g, b, a;
                    texel(x0 + cx * cellSize + dx, y0 + cy * cellSize + dy, r, g, b, a);
                    sum.r += r * a; sum.g += g * a; sum.b += b * a; sum.weight += a;
                }
            }
            total.r += sum.r; total.g += sum.g; total.b += sum.b; total.weight += sum.weight;
            auto& dst = out.cell[static_cast<std::size_t>(cy * n + cx)];
            if (sum.weight <= 0.01f) { dst = 0; continue; }   // fully transparent: filled in below
            dst = 0xFF000000u | (static_cast<std::uint32_t>(sum.r / sum.weight + 0.5f) << 16)
                              | (static_cast<std::uint32_t>(sum.g / sum.weight + 0.5f) << 8)
                              |  static_cast<std::uint32_t>(sum.b / sum.weight + 0.5f);
        }
    }
    if (total.weight <= 0.01f) return false;   // nothing opaque in the chest area
    out.average = 0xFF000000u | (static_cast<std::uint32_t>(total.r / total.weight + 0.5f) << 16)
                              | (static_cast<std::uint32_t>(total.g / total.weight + 0.5f) << 8)
                              |  static_cast<std::uint32_t>(total.b / total.weight + 0.5f);
    for (int i = 0; i < n * n; ++i) if (out.cell[static_cast<std::size_t>(i)] == 0) out.cell[static_cast<std::size_t>(i)] = out.average;
    out.n = n;
    out.valid = true;
    return true;
}

}  // namespace gendermod::skin
