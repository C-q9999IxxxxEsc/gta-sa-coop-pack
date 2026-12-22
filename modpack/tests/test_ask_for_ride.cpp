#include <cassert>
#include <cmath>
#include <cstdio>

#include "../mods/self-driving/game_sa.h"
#include "ride.h"

using namespace askride;

int main() {
    const Config cfg = ParseConfigText(
        "[General]\n"
        "BoardingTimeoutSeconds=90 ; clamped to 60\n"
        "AllowCops=true\n"
        "[Keys]\n"
        "AskRideKey=G\n"
        "PullOverKey= host \n"
        "ExitKey=SPACE\n");
    assert(cfg.enabled && cfg.allowCops && !cfg.allowRivalGangs);
    assert(std::fabs(cfg.boardingTimeoutSeconds - 60.0f) < 0.01f);
    assert(cfg.askRideKey == 'G' && cfg.exitKey == 0x20);
    assert(cfg.hurryKey == kUseHostKey && cfg.pullOverKey == kUseHostKey);

    assert(CanOfferRide(false, true, true, true, 0) == true);
    assert(CanOfferRide(false, true, true, true, 1) == true);
    assert(CanOfferRide(false, true, true, true, 2) == false);
    assert(CanOfferRide(false, true, true, true, 6) == false);
    assert(CanOfferRide(true, true, true, true, 0) == false);
    assert(CanOfferRide(false, false, true, true, 0) == false);
    assert(CanOfferRide(false, true, false, true, 0) == false);
    assert(CanOfferRide(false, true, true, false, 0) == false);

    assert(EvaluateDriverResponse(selfdrive::sa::PED_TYPE_CIVMALE, false, false, false, false) == DriverResponse::Accept);
    assert(EvaluateDriverResponse(selfdrive::sa::PED_TYPE_COP, false, false, false, false) == DriverResponse::RefuseCop);
    assert(EvaluateDriverResponse(selfdrive::sa::PED_TYPE_COP, false, false, true, false) == DriverResponse::Accept);
    assert(EvaluateDriverResponse(7, true, false, false, false) == DriverResponse::RefuseRivalGang);
    assert(EvaluateDriverResponse(7, true, false, false, true) == DriverResponse::Accept);
    assert(EvaluateDriverResponse(8, true, true, false, false) == DriverResponse::Accept);
    std::puts("AskForRide C++ unit tests: OK");
    return 0;
}
