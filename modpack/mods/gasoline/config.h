#pragma once
#include <cstdint>
#include <string>

namespace gasoline {

struct Config {
    bool enabled = true;
    bool debug = false;

    // Gameplay settings
    int timeMs = 2000;  // Base ms accumulator threshold per fuel unit (higher = slower burn)
    bool onMission = false;
    float warningVolume = 0.2f;
    float refuelVolume = 0.8f;
    bool oilLeaking = false;
    bool allowCheats = true;

    bool trackCar = true;
    bool trackBigCar = true;
    bool trackQuad = true;
    bool trackHeli = true;
    bool trackPlane = true;
    bool trackBoat = true;
    bool trackBike = true;

    // Visual settings (640x448 virtual coordinates matching GTA SA HUD)
    bool enableIndicator = true;
    int mode = 1;  // 1 = Horizontal, 2 = Vertical
    bool classicStyle = true;
    bool lineStaticColor = false;
    int lineColor = 5;  // 1=Red, 2=Green, 3=Blue, 4=Yellow, 5=White, 6=Black
    float linePosX = 146.0f;
    float linePosY = 430.0f;
    float lineSizeX = 70.0f;
    float lineSizeY = 19.0f;
    int lineAlpha = 255;
    int lineFrameAlpha = 255;

    bool showIcon = true;
    float iconSize = 9.7f;
    int iconPosition = 1;  // 1=Default/Above, 2=Under, 3=Left
    int arrowAlpha = 180;

    bool mapIcon = true;
    uint8_t mapIconR = 235;
    uint8_t mapIconG = 20;
    uint8_t mapIconB = 0;
    bool nearbyStationIcon = true;

    // Fuel canister
    bool canisterEnabled = true;
    int canisterPrice = 150;
    int canisterHoldMs = 2000;
    uint32_t canisterBuyKey = 0x45;  // 'E'
    uint32_t canisterUseKey = 0x45;  // 'E'
    float canisterIconX = 105.0f;
    float canisterIconY = 430.0f;
    float canisterIconSize = 15.0f;
};

Config LoadConfigFromText(const std::string& text);
Config LoadConfigFromFile(const std::wstring& path);
std::string KeyName(uint32_t vk);

}  // namespace gasoline
