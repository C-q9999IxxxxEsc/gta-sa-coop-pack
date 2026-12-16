#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace revents {

struct HudAction {
    std::string key;
    std::string label;
};

struct HudModel {
    // the event's name at the top when it starts
    std::string bannerTitle, bannerName;
    uint32_t bannerUntil = 0;
    // one spoken line at the bottom
    std::string speaker, line;
    uint32_t speakerRgb = 0xE6E6E6;
    uint32_t lineUntil = 0;
    // the choices while the player can make one
    std::string promptTitle;
    std::vector<HudAction> actions;
    // the result (reward, failure) on the right
    std::string toast;
    uint32_t toastRgb = 0x8ED498;
    uint32_t toastUntil = 0;

    void Say(const std::string& who, const std::string& text, uint32_t rgb, uint32_t now, uint32_t ms = 3500) {
        speaker = who;
        line = text;
        speakerRgb = rgb;
        lineUntil = now + ms;
    }
    void Toast(const std::string& text, uint32_t rgb, uint32_t now, uint32_t ms = 4000) {
        toast = text;
        toastRgb = rgb;
        toastUntil = now + ms;
    }
    void ClearPrompt() {
        promptTitle.clear();
        actions.clear();
    }
};

void RenderHud(const HudModel& hud, uint32_t now);

}  // namespace revents
