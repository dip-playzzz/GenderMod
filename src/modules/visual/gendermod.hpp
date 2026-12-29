#pragma once

#include "../Module.hpp"
#include <cstdint>
#include <string>

// Client-side cosmetic body model with spring physics and skin-matched colors, in the spirit
// of the Java "gender" mod. Every setting below appears in the LeviLauncher mod menu.
class GenderModModule : public Module {
public:
    GenderModModule();
    ~GenderModModule() override;

    void onInit() override;
    void onEnable() override;
    void onDisable() override;
    void loadConfig(const nlohmann::json& j) override;
    void saveConfig(nlohmann::json& j) override;

    // Who gets drawn
    bool showSelf = true;
    bool showOthers = false;   // off by default: other players never opted in

    // Body preset: 0 Female, 1 Male, 2 Subtle, 3 Custom
    int preset = 0;

    // Colors
    bool useSkinColors = true;          // take colors from the player's skin
    int skinDetail = 1;                 // 0 low (1x1), 1 medium (2x2), 2 high (4x4)
    std::string skinColor = "#FFE8B88A";   // used when skin sampling is off or fails
    float opacity = 1.0f;

    // How the parts are drawn. The parts are not lit by the game, so Auto Brightness dims them
    // at night and in rain using the sky's fog color; Color Brightness is a manual multiplier.
    int material = 0;                   // 0 opaque (selection box), 1 translucent (selection overlay)
    bool autoBrightness = true;
    float colorBrightness = 1.0f;

    // Shape (Size always applies; the rest only in the Custom preset)
    float sizeScale = 1.0f;
    float widthScale = 1.0f;
    float heightScale = 1.0f;
    float depthScale = 1.0f;
    int spacing = 19;                   // hundredths of a block, centre to centre
    int heightPercent = 64;             // % of player height

    // Physics
    bool physics = true;
    float physicsSpringStrength = 0.5f;
    float physicsDampingStrength = 0.4f;
    float physicsBounceStrength = 0.5f;
    float physicsSwayStrength = 0.5f;

    // Writes per-second statistics to the log while on
    bool diagnostics = false;

    // Rendering tests, for when nothing is visible. Try them one at a time.
    bool debugBright = false;     // solid bright magenta parts, ignores skin colors
    int debugPrimitive = 0;       // 0 triangles, 1 quads
    // (material is now a normal setting above)

private:
    bool m_subscribed = false;
};
