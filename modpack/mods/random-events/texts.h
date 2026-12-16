#pragma once
// On-screen texts in English and Polish. GTA SA's fonts have no Polish letters, so the Polish texts are plain ASCII.
#include "catalog.h"
#include "config.h"

namespace revents {

enum class Txt : int {
    RandomEvent,
    Complete,
    Failed,
    Over,
    Reward,
    PartnerReward,
    Paid,
    Lost,
    You,
    // prompts
    HonkOffer,
    Help50,
    Leave,
    BreakUp,
    TakeSide,
    ReturnBag,
    KeepBag,
    RunOff,
    TakeCut,
    Race,
    Pass,
    TakeHome,
    Refuse,
    NotEnoughMoney,
    // hitchhiker
    HCall,
    HDest,
    HThanks,
    HRob,
    HAmbush,
    HLeft,
    HNoSeat,
    // broken car
    BCall,
    BThanks,
    BStolen,
    // street fight
    FStart,
    FReply,
    FThanks,
    FSide,
    FPaid,
    // thief
    THelp,
    TGot,
    TThanks,
    TKept,
    TEscaped,
    // gang tax
    GDemand,
    GPlead,
    GThanks,
    GCut,
    GFight,
    // race
    RCall,
    RGo,
    RWin,
    RLose,
    // drunk
    DCall,
    DThanks,
    DSick,
    DAngry,
    DBye,
    // keys
    KThrow,
    KClean,
    KGoods,
    KHot,
    KBroken,
    Count,
};

const char* T(Txt id, Language lang);
const char* EventName(EventType t, Language lang);

}  // namespace revents
