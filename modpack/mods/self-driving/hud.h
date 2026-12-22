#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace selfdrive {

struct HudPanel {
    std::string title;  // empty hides the panel
    std::string badge;
    uint32_t badgeColor{};
    std::vector<std::pair<std::string, std::string>> actions;  // key, label
};

struct HudToast {
    std::string text;
    uint32_t color{};
    uint32_t untilMs{};
};

void DrawHud(const HudPanel& panel, const HudToast& toast);

}  // namespace selfdrive
