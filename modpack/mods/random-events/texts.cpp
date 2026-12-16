#include "texts.h"

namespace revents {
namespace {

struct Pair {
    const char* en;
    const char* pl;
};

constexpr Pair kTexts[] = {
    {"RANDOM EVENT", "ZDARZENIE LOSOWE"},
    {"Event complete", "Zdarzenie zakonczone"},
    {"Event failed", "Zdarzenie nieudane"},
    {"Event over", "Koniec zdarzenia"},
    {"+$%d", "+$%d"},
    {"Partner's event: +$%d", "Zdarzenie partnera: +$%d"},
    {"-$%d", "-$%d"},
    {"Lost $%d", "Stracono $%d"},
    {"CJ", "CJ"},
    // prompts
    {"Honk to offer a ride", "Zatrab, aby podwiezc"},
    {"Help ($50 for parts)", "Pomoz ($50 na czesci)"},
    {"Walk away", "Odejdz"},
    {"Break it up", "Rozdziel ich"},
    {"Take a side", "Stan po jednej stronie"},
    {"Return the bag", "Oddaj torebke"},
    {"Keep it", "Zatrzymaj"},
    {"Run them off", "Przegon ich"},
    {"Take a cut", "Wez dzialke"},
    {"Race", "Scigaj sie"},
    {"Pass", "Odpusc"},
    {"Take him home", "Zawiez go do domu"},
    {"Refuse", "Odmow"},
    {"You need $50.", "Potrzebujesz $50."},
    // hitchhiker
    {"Hey! Can you give me a ride?", "Hej! Podwieziesz mnie?"},
    {"Take me to the marked spot, please.", "Zawiez mnie w zaznaczone miejsce, prosze."},
    {"Thanks, man. This is for you.", "Dzieki, stary. To dla ciebie."},
    {"Nice ride. Now hand over your cash!", "Fajna fura. A teraz dawaj kase!"},
    {"Sorry, nothing personal. Get him!", "Sorry, nic osobistego. Brac go!"},
    {"Forget it, I'll walk.", "Dobra, pojde pieszo."},
    {"No room in there, forget it.", "Nie ma miejsca, niewazne."},
    // broken car
    {"Come on, you piece of junk!", "No dalej, ty kupo zlomu!"},
    {"It runs! You're a lifesaver. Take this.", "Odpalil! Ratujesz mi zycie. Wez to."},
    {"Hey! That's my car!", "Hej! To moje auto!"},
    // street fight
    {"Say that again, I dare you!", "Powtorz to, no dalej!"},
    {"You heard me!", "Slyszales!"},
    {"Thanks for stepping in.", "Dzieki, ze sie wtraciles."},
    {"Yeah! Teach him a lesson!", "Tak! Daj mu nauczke!"},
    {"Good job. Take this for the trouble.", "Dobra robota. Masz za fatyge."},
    // thief
    {"Stop! Thief! He took my bag!", "Stoj! Zlodziej! Zabral mi torebke!"},
    {"You got the bag back.", "Odzyskales torebke."},
    {"My bag! Thank you so much!", "Moja torebka! Dziekuje bardzo!"},
    {"Hey! That's mine! Police!", "Hej! To moje! Policja!"},
    {"The thief got away.", "Zlodziej uciekl."},
    // gang tax
    {"Pay up. This is our street.", "Placisz. To nasza ulica."},
    {"Please, I don't have much!", "Prosze, nie mam duzo!"},
    {"Thank you! Take what they wanted.", "Dziekuje! Wez to, czego chcieli."},
    {"Smart. Here's your cut.", "Madrze. Masz swoja dzialke."},
    {"You picked the wrong street!", "Wybrales zla ulice!"},
    // race
    {"Nice wheels. Race you to the marker?", "Niezla bryka. Scigamy sie do znacznika?"},
    {"GO!", "START!"},
    {"You won the race!", "Wygrales wyscig!"},
    {"Too slow!", "Za wolno!"},
    // drunk
    {"Heeey... buddy... take me home?", "Heeej... kolego... zawieziesz mnie do domu?"},
    {"You're... the best... here.", "Jestes... najlepszy... masz."},
    {"Oops... sorry about the seat.", "Ups... sorry za siedzenie."},
    {"Oh, too good for me, huh?!", "Za dobry dla mnie, co?!"},
    {"Fine... I'll find... someone else.", "Dobra... znajde... kogos innego."},
    // keys
    {"Take it! I never want to see that car again!", "Bierz! Nie chce wiecej widziec tego auta!"},
    {"The car is yours.", "Auto jest twoje."},
    {"There was cash in the trunk!", "W bagazniku byla kasa!"},
    {"The car was stolen!", "Auto bylo kradzione!"},
    {"No wonder he got rid of it...", "Nic dziwnego, ze sie go pozbyl..."},
};
static_assert(sizeof(kTexts) / sizeof(kTexts[0]) == static_cast<size_t>(Txt::Count));

}  // namespace

const char* T(Txt id, Language lang) {
    auto i = static_cast<size_t>(id);
    if (i >= static_cast<size_t>(Txt::Count)) return "";
    return lang == Language::Polish ? kTexts[i].pl : kTexts[i].en;
}

const char* EventName(EventType t, Language lang) {
    bool pl = lang == Language::Polish;
    switch (t) {
        case EventType::Hitchhiker: return pl ? "Autostopowicz" : "Hitchhiker";
        case EventType::BrokenCar: return pl ? "Zepsute auto" : "Broken-down car";
        case EventType::StreetFight: return pl ? "Klotnia na ulicy" : "Street fight";
        case EventType::Thief: return pl ? "Uciekajacy zlodziej" : "Running thief";
        case EventType::GangTax: return pl ? "Gangowy podatek" : "Gang tax";
        case EventType::StreetRace: return pl ? "Wyzwanie na wyscig" : "Street race challenge";
        case EventType::Drunk: return pl ? "Pijany przechodzien" : "Drunk pedestrian";
        case EventType::Keys: return pl ? "Rzucone kluczyki" : "Thrown keys";
        default: return "";
    }
}

}  // namespace revents
