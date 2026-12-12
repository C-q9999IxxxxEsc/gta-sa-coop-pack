#pragma once
// Station metadata, vector icons, and full GTA San Andreas song catalog for the radio HUD popup and NPC radio picker.
// Song indices match CAERadioTrackManager's station music table at 0x8C9040 (12 x 31 int32_t, sentinel 1922).
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace coop::radio_catalog {

struct StationMeta {
    int8_t id;
    const char* name;
    const char* dj;       // shown during DJ banter
    const char* genre;    // fallback subtitle
    uint32_t colorArgb;   // signature accent color
    const char* svg;      // 24x24 vector icon (M L H V C Z only, for ui::Renderer::SetIcon)
};

struct SongEntry {
    int32_t trackId;
    const char* artist;
    const char* title;
};

// Crisp 24x24 SVG icons (strictly M, L, H, V, C, Z with space before d="").
// Cassette / Boombox (Playback FM)
inline constexpr const char* kSvgBoombox =
    "<svg viewBox=\"0 0 24 24\"><path d=\"M3 7 H21 V19 H3 Z M6 10 H10 V14 H6 Z M14 10 H18 V14 H14 Z M7 4 H17 V6 H7 Z\"/></svg>";
// Star / Country Badge (K-Rose)
inline constexpr const char* kSvgStar =
    "<svg viewBox=\"0 0 24 24\"><path d=\"M12 2 L14.9 8.6 L22 9.3 L16.6 14 L18.2 21 L12 17.3 L5.8 21 L7.4 14 L2 9.3 L9.1 8.6 Z\"/></svg>";
// Lightning Bolt (K-DST Classic Rock)
inline constexpr const char* kSvgBolt =
    "<svg viewBox=\"0 0 24 24\"><path d=\"M13 2 L4 14 H11 L10 22 L20 10 H13 Z\"/></svg>";
// Vinyl / Disc (Bounce FM & Master Sounds)
inline constexpr const char* kSvgVinyl =
    "<svg viewBox=\"0 0 24 24\"><path d=\"M12 2 C17.5 2 22 6.5 22 12 C22 17.5 17.5 22 12 22 C6.5 22 2 17.5 2 12 C2 6.5 6.5 2 12 2 Z M12 9 C10.3 9 9 10.3 9 12 C9 13.7 10.3 15 12 15 C13.7 15 15 13.7 15 12 C15 10.3 13.7 9 12 9 Z\"/></svg>";
// Equalizer Bars (SF-UR House)
inline constexpr const char* kSvgEqualizer =
    "<svg viewBox=\"0 0 24 24\"><path d=\"M3 12 H6 V20 H3 Z M8 5 H11 V20 H8 Z M13 9 H16 V20 H13 Z M18 3 H21 V20 H18 Z\"/></svg>";
// Crown (Radio Los Santos)
inline constexpr const char* kSvgCrown =
    "<svg viewBox=\"0 0 24 24\"><path d=\"M3 18 L5 7 L9.5 12 L12 5 L14.5 12 L19 7 L21 18 Z M3 19 H21 V21 H3 Z\"/></svg>";
// Flame / Rock (Radio X)
inline constexpr const char* kSvgFlame =
    "<svg viewBox=\"0 0 24 24\"><path d=\"M12 2 C15 6 19 9 19 14 C19 18.4 15.9 22 12 22 C8.1 22 5 18.4 5 14 C5 11.2 6.5 8.8 8 7 C8 9 9.2 10.2 10 10.5 C9.5 7.5 10.5 4.5 12 2 Z\"/></svg>";
// Double Music Note (CSR 103.9)
inline constexpr const char* kSvgNotes =
    "<svg viewBox=\"0 0 24 24\"><path d=\"M9 17 C9 18.7 7.4 20 5.5 20 C3.6 20 2 18.7 2 17 C2 15.3 3.6 14 5.5 14 C6.4 14 7.2 14.3 7.8 14.8 V5 L21 3 V15 C21 16.7 19.4 18 17.5 18 C15.6 18 14 16.7 14 15 C14 13.3 15.6 12 17.5 12 C18.4 12 19.2 12.3 19.8 12.8 V6.2 L9.5 7.7 V17 Z\"/></svg>";
// Sun / Reggae Emblem (K-JAH West)
inline constexpr const char* kSvgSun =
    "<svg viewBox=\"0 0 24 24\"><path d=\"M12 7 C14.8 7 17 9.2 17 12 C17 14.8 14.8 17 12 17 C9.2 17 7 14.8 7 12 C7 9.2 9.2 7 12 7 Z M11 2 H13 V5 H11 Z M11 19 H13 V22 H11 Z M2 11 H5 V13 H2 Z M19 11 H22 V13 H19 Z M4.2 5.6 L5.6 4.2 L7.8 6.4 L6.4 7.8 Z M16.2 17.6 L17.6 16.2 L19.8 18.4 L18.4 19.8 Z M17.6 4.2 L19.8 6.4 L18.4 7.8 L16.2 5.6 Z M5.6 16.2 L7.8 18.4 L6.4 19.8 L4.2 17.6 Z\"/></svg>";
// Turntable / Soul Speaker (Master Sounds 98.3)
inline constexpr const char* kSvgSpeaker =
    "<svg viewBox=\"0 0 24 24\"><path d=\"M5 2 H19 V22 H5 Z M12 5 C10.9 5 10 5.9 10 7 C10 8.1 10.9 9 12 9 C13.1 9 14 8.1 14 7 C14 5.9 13.1 5 12 5 Z M12 11 C9.2 11 7 13.2 7 16 C7 18.8 9.2 21 12 21 C14.8 21 17 18.8 17 16 C17 13.2 14.8 11 12 11 Z\"/></svg>";
// Broadcast Mic / Talk (WCTR)
inline constexpr const char* kSvgBroadcast =
    "<svg viewBox=\"0 0 24 24\"><path d=\"M12 2 C14.2 2 16 3.8 16 6 V12 C16 14.2 14.2 16 12 16 C9.8 16 8 14.2 8 12 V6 C8 3.8 9.8 2 12 2 Z M5 11 H7 V12 C7 14.8 9.2 17 12 17 C14.8 17 17 14.8 17 12 V11 H19 V12 C19 15.5 16.4 18.4 13 18.9 V21 H16 V23 H8 V21 H11 V18.9 C7.6 18.4 5 15.5 5 12 Z\"/></svg>";
// Headphones (User Track Player)
inline constexpr const char* kSvgHeadphones =
    "<svg viewBox=\"0 0 24 24\"><path d=\"M12 3 C7 3 3 7 3 12 V19 C3 20.1 3.9 21 5 21 H8 V13 H5 V12 C5 8.1 8.1 5 12 5 C15.9 5 19 8.1 19 12 V13 H16 V21 H19 C20.1 21 21 20.1 21 19 V12 C21 7 17 3 12 3 Z\"/></svg>";
// Radio Off (Muted Speaker)
inline constexpr const char* kSvgMuted =
    "<svg viewBox=\"0 0 24 24\"><path d=\"M3 9 H7 L12 4 V20 L7 15 H3 Z M16 9 L17.4 7.6 L19.5 9.7 L21.6 7.6 L23 9 L20.9 11.1 L23 13.2 L21.6 14.6 L19.5 12.5 L17.4 14.6 L16 13.2 L18.1 11.1 Z\"/></svg>";

inline constexpr StationMeta kStations[14] = {
    {0,  "Police Radio",       "Dispatch",              "Emergency",        0xFF6BA6FF, kSvgBroadcast},
    {1,  "Playback FM",        "Forth Right MC",        "East Coast Rap",   0xFF42D392, kSvgBoombox},
    {2,  "K-Rose",             "Mary-Beth Maybell",     "Country",          0xFFF5A623, kSvgStar},
    {3,  "K-DST",              "Tommy 'The Nightmare'", "Classic Rock",     0xFFFFCC33, kSvgBolt},
    {4,  "Bounce FM",          "The Funktipus",         "Funk",             0xFFC77DFF, kSvgVinyl},
    {5,  "SF-UR",              "Hans Oberlander",       "House",            0xFF2EC4B6, kSvgEqualizer},
    {6,  "Radio Los Santos",   "Julio G",               "West Coast Rap",   0xFF4CD964, kSvgCrown},
    {7,  "Radio X",            "Sage",                  "Alternative Rock", 0xFFFF4D5A, kSvgFlame},
    {8,  "CSR 103.9",          "Phillip 'PM' Michaels", "New Jack Swing",   0xFFFF66B2, kSvgNotes},
    {9,  "K-JAH West",         "Marshall & Johnny",     "Reggae",           0xFF9BE564, kSvgSun},
    {10, "Master Sounds 98.3", "Johnny Parkinson",      "Rare Groove",      0xFFFF9F1C, kSvgSpeaker},
    {11, "WCTR",               "West Coast Talk Radio", "Talk Radio",       0xFF66B2FF, kSvgBroadcast},
    {12, "User Track Player",  "Custom Music",          "User Tracks",      0xFF38BDF8, kSvgHeadphones},
    {13, "Radio Off",          "",                      "",                 0xFF9AA3B2, kSvgMuted},
};

inline const StationMeta& GetStation(int8_t id) {
    if (id < 0 || id > 13) return kStations[13];
    return kStations[id];
}

// Station 1: Playback FM (CH) — 12 tracks
inline constexpr SongEntry kSongs1[] = {
    {231, "Kool G Rap & DJ Polo", "Road to the Riches"},
    {238, "Big Daddy Kane", "Warm It Up, Kane"},
    {245, "Spoonie Gee", "The Godfather"},
    {252, "Masta Ace", "Me and the Biz"},
    {259, "Slick Rick", "Children's Story"},
    {266, "Public Enemy", "Rebel Without a Pause"},
    {273, "Eric B. & Rakim", "I Know You Got Soul"},
    {280, "Rob Base & DJ E-Z Rock", "It Takes Two"},
    {287, "Gang Starr", "B.Y.S."},
    {294, "Biz Markie", "The Vapors"},
    {301, "Brand Nubian", "Brand Nubian"},
    {308, "Ultramagnetic MCs", "Critical Beatdown"},
};

// Station 2: K-Rose (CO) — 15 tracks
inline constexpr SongEntry kSongs2[] = {
    {365, "Jerry Reed", "Amos Moses"},
    {372, "Conway Twitty & Loretta Lynn", "Louisiana Woman, Mississippi Man"},
    {379, "Hank Williams", "Hey, Good Lookin'"},
    {386, "Juice Newton", "Queen of Hearts"},
    {393, "The Statler Brothers", "New York City"},
    {400, "Asleep at the Wheel", "The Letter That Johnny Walker Read"},
    {407, "The Desert Rose Band", "One Step Forward"},
    {414, "Willie Nelson", "Crazy"},
    {421, "Patsy Cline", "Three Cigarettes in an Ashtray"},
    {428, "The Statler Brothers", "Bed of Roses"},
    {435, "Mickey Gilley", "Make the World Go Away"},
    {442, "Ed Bruce", "Mammas Don't Let Your Babies Grow Up to Be Cowboys"},
    {449, "Merle Haggard", "Always Wanting You"},
    {456, "Whitey Shafer", "All My Ex's Live in Texas"},
    {463, "Eddie Rabbitt", "I Love a Rainy Night"},
};

// Station 3: K-DST (CR) — 17 tracks
inline constexpr SongEntry kSongs3[] = {
    {513, "Foghat", "Slow Ride"},
    {520, "Creedence Clearwater Revival", "Green River"},
    {527, "Heart", "Barracuda"},
    {534, "Kiss", "Strutter"},
    {541, "Toto", "Hold the Line"},
    {547, "Rod Stewart", "Young Turks"},
    {554, "Tom Petty", "Runnin' Down a Dream"},
    {561, "Joe Cocker", "Woman to Woman"},
    {564, "Humble Pie", "Get Down to It"},
    {570, "Grand Funk Railroad", "Some Kind of Wonderful"},
    {577, "Lynyrd Skynyrd", "Free Bird"},
    {584, "America", "A Horse with No Name"},
    {591, "The Who", "Eminence Front"},
    {598, "Boston", "Smokin'"},
    {605, "David Bowie", "Somebody Up There Likes Me"},
    {612, "Eddie Money", "Two Tickets to Paradise"},
    {619, "Billy Idol", "White Wedding"},
};

// Station 4: Bounce FM (DS) — 17 tracks
inline constexpr SongEntry kSongs4[] = {
    {827, "Dazz Band", "Let It Whip"},
    {834, "Fatback Band", "Yum Yum (Gimme Some)"},
    {841, "The Gap Band", "You Dropped a Bomb on Me"},
    {848, "Kool & the Gang", "Hollywood Swinging"},
    {855, "Cameo", "Candy"},
    {862, "MFSB", "Love Is the Message"},
    {869, "Johnny Harris", "Odyssey"},
    {876, "Roy Ayers", "Running Away"},
    {883, "Ohio Players", "Love Rollercoaster"},
    {890, "The Isley Brothers", "Between the Sheets"},
    {897, "Zapp", "I Can Make You Dance"},
    {904, "Rick James", "Cold Blooded"},
    {911, "Ronnie Hudson", "West Coast Poplock"},
    {918, "George Clinton", "Loopzilla"},
    {925, "Ohio Players", "Funky Worm"},
    {932, "Maze", "Twilight"},
    {939, "Lakeside", "Fantastic Voyage"},
};

// Station 5: SF-UR (HC) — 16 tracks
inline constexpr SongEntry kSongs5[] = {
    {981, "Joe Smooth", "Promised Land"},
    {986, "808 State", "Pacific 202"},
    {991, "A Guy Called Gerald", "Voodoo Ray"},
    {996, "Frankie Knuckles", "Your Love"},
    {1001, "Raze", "Break 4 Love"},
    {1006, "Cultural Vibe", "Ma Foom Bey"},
    {1011, "Jomanda", "Make My Body Rock"},
    {1016, "CeCe Rogers", "Someday"},
    {1021, "The Nightwriters", "Let the Music Use You"},
    {1026, "Mr. Fingers", "Can You Feel It?"},
    {1031, "Marshall Jefferson", "Move Your Body"},
    {1036, "Maurice", "This Is Acid"},
    {1041, "The Todd Terry Project", "Weekend"},
    {1046, "Fallout", "The Morning After"},
    {1051, "Robert Owens", "I'll Be Your Friend"},
    {1056, "The 28th Street Crew", "I Need a Rhythm"},
};

// Station 6: Radio Los Santos (MH) — 16 tracks
inline constexpr SongEntry kSongs6[] = {
    {1111, "2Pac", "I Don't Give a Fuck"},
    {1118, "Compton's Most Wanted", "Hood Took Me Under"},
    {1125, "Dr. Dre & Snoop Dogg", "Nuthin' but a 'G' Thang"},
    {1132, "Too $hort", "The Ghetto"},
    {1139, "N.W.A", "Alwayz Into Somethin'"},
    {1146, "Ice Cube", "Check Yo Self (Remix)"},
    {1152, "Kid Frost", "La Raza"},
    {1158, "Cypress Hill", "How I Could Just Kill a Man"},
    {1164, "Dr. Dre", "Fuck wit Dre Day"},
    {1169, "The D.O.C.", "It's Funky Enough"},
    {1176, "N.W.A", "Express Yourself"},
    {1183, "Ice Cube", "It Was a Good Day"},
    {1190, "Eazy-E", "Eazy-Er Said Than Dunn"},
    {1195, "Above the Law", "Murder Rap"},
    {1202, "Dr. Dre & Snoop Dogg", "Deep Cover"},
    {1208, "Da Lench Mob", "Guerrillas in tha Mist"},
};

// Station 7: Radio X (MR) — 15 tracks
inline constexpr SongEntry kSongs7[] = {
    {1259, "Helmet", "Unsung"},
    {1266, "Depeche Mode", "Personal Jesus"},
    {1273, "Faith No More", "Midlife Crisis"},
    {1280, "Danzig", "Mother"},
    {1287, "Living Colour", "Cult of Personality"},
    {1294, "Primal Scream", "Movin' on Up"},
    {1301, "Guns N' Roses", "Welcome to the Jungle"},
    {1308, "L7", "Pretend We're Dead"},
    {1315, "Ozzy Osbourne", "Hellraiser"},
    {1322, "Soundgarden", "Rusty Cage"},
    {1329, "Rage Against the Machine", "Killing in the Name"},
    {1336, "Jane's Addiction", "Been Caught Stealing"},
    {1343, "The Stone Roses", "Fools Gold"},
    {1350, "Alice in Chains", "Them Bones"},
    {1357, "Stone Temple Pilots", "Plush"},
};

// Station 8: CSR 103.9 (NJ) — 13 tracks
inline constexpr SongEntry kSongs8[] = {
    {1399, "SWV", "I'm So Into You"},
    {1406, "Soul II Soul", "Keep On Movin'"},
    {1413, "Samuelle", "So You Like What You See"},
    {1420, "Johnny Gill", "Rub You the Right Way"},
    {1427, "Ralph Tresvant", "Sensitivity"},
    {1434, "Guy", "Groove Me"},
    {1441, "Aaron Hall", "Don't Be Afraid"},
    {1448, "Boyz II Men", "Motownphilly"},
    {1455, "Bell Biv DeVoe", "Poison"},
    {1462, "Today", "I Got the Feeling"},
    {1469, "Wreckx-n-Effect", "New Jack Swing"},
    {1476, "Bobby Brown", "Don't Be Cruel"},
    {1483, "En Vogue", "My Lovin'"},
};

// Station 9: K-JAH West (RE) — 16 tracks
inline constexpr SongEntry kSongs9[] = {
    {1542, "Black Harmony", "Don't Let It Go to Your Head"},
    {1549, "Blood Sisters", "Ring My Bell"},
    {1556, "Shabba Ranks", "Wicked Inna Bed"},
    {1563, "Buju Banton", "Batty Rider"},
    {1570, "Augustus Pablo", "King Tubby Meets Rockers Uptown"},
    {1577, "Dennis Brown", "Revolution"},
    {1584, "Willi Williams", "Armagideon Time"},
    {1591, "I-Roy", "Sidewalk Killer"},
    {1598, "Toots & The Maytals", "Funky Kingston"},
    {1605, "Dillinger", "Cokane in My Brain"},
    {1612, "Toots & The Maytals", "Pressure Drop"},
    {1619, "Pliers", "Bam Bam"},
    {1625, "Barrington Levy", "Here I Come"},
    {1632, "Reggie Stepper", "Drum Pan Sound"},
    {1639, "Black Uhuru", "Great Train Robbery"},
    {1645, "Max Romeo & The Upsetters", "Chase the Devil"},
};

// Station 10: Master Sounds 98.3 (RG) — 18 tracks
inline constexpr SongEntry kSongs10[] = {
    {1706, "Charles Wright", "Express Yourself"},
    {1713, "Maceo & The Macks", "Cross the Tracks"},
    {1720, "Harlem Underground Band", "Smokin' Cheeba Cheeba"},
    {1727, "The Chakachas", "Jungle Fever"},
    {1734, "Bob James", "Nautilus"},
    {1741, "Booker T. & the MG's", "Green Onions"},
    {1748, "The Blackbyrds", "Rock Creek Park"},
    {1754, "Bobby Byrd", "Hot Pants"},
    {1761, "James Brown", "Funky President"},
    {1768, "Lyn Collins", "Rock Me Again and Again"},
    {1775, "Maceo & The Macks", "Soul Power '74"},
    {1782, "Bobby Byrd", "I Know You Got Soul"},
    {1787, "James Brown", "The Payback"},
    {1790, "Lyn Collins", "Think (About It)"},
    {1796, "The J.B.'s", "The Grunt"},
    {1803, "War", "Low Rider"},
    {1809, "Gloria Jones", "Tainted Love"},
    {1814, "Sir Joe Quarterman", "So Much Trouble in My Mind"},
};

inline const SongEntry* StationSongs(int8_t station, size_t& count) {
    switch (station) {
        case 1: count = sizeof(kSongs1) / sizeof(kSongs1[0]); return kSongs1;
        case 2: count = sizeof(kSongs2) / sizeof(kSongs2[0]); return kSongs2;
        case 3: count = sizeof(kSongs3) / sizeof(kSongs3[0]); return kSongs3;
        case 4: count = sizeof(kSongs4) / sizeof(kSongs4[0]); return kSongs4;
        case 5: count = sizeof(kSongs5) / sizeof(kSongs5[0]); return kSongs5;
        case 6: count = sizeof(kSongs6) / sizeof(kSongs6[0]); return kSongs6;
        case 7: count = sizeof(kSongs7) / sizeof(kSongs7[0]); return kSongs7;
        case 8: count = sizeof(kSongs8) / sizeof(kSongs8[0]); return kSongs8;
        case 9: count = sizeof(kSongs9) / sizeof(kSongs9[0]); return kSongs9;
        case 10: count = sizeof(kSongs10) / sizeof(kSongs10[0]); return kSongs10;
        default: count = 0; return nullptr;
    }
}

// Resolve a station's song title ("Artist - Title") from its trackId, trackType, and trackIndex.
// CAERadioTrackManager track types: 0=Ident, 1=Advert, 2=DJ, 3=Intro, 4=Song, 5=Outro, 6=None, 7=UserTrack.
inline std::string ResolveTrackLabel(int8_t station, int32_t trackId, int8_t trackType, int8_t trackIndex) {
    if (station == 13 || station <= 0) return {};
    if (station == 11) {
        if (trackType == 1) return "Commercial Break";
        return "WCTR Talk Radio";
    }
    if (station == 12) return "Custom Music";

    size_t count = 0;
    const SongEntry* songs = StationSongs(station, count);
    if (songs && count > 0) {
        // Direct match by trackId first (exact even if trackIndex isn't populated).
        for (size_t i = 0; i < count; ++i) {
            if (songs[i].trackId == trackId) {
                return std::string(songs[i].artist) + " - " + songs[i].title;
            }
        }
        // Intro (3), Song (4), Outro (5): TrackIndices[0] names the song index in this station.
        if ((trackType == 3 || trackType == 4 || trackType == 5) && trackIndex >= 0 && (size_t)trackIndex < count) {
            return std::string(songs[trackIndex].artist) + " - " + songs[trackIndex].title;
        }
    }

    const StationMeta& meta = GetStation(station);
    if (trackType == 1) return "Commercial Break";
    if (trackType == 2 && meta.dj[0]) return std::string("DJ: ") + meta.dj;
    if (trackType == 0) return meta.genre;
    return meta.genre;
}

// Pick a deterministic music trackId for an NPC car given a station (1..10) and seed.
inline int32_t PickStationSongTrackId(int8_t station, uint32_t seed) {
    size_t count = 0;
    const SongEntry* songs = StationSongs(station, count);
    if (!songs || count == 0) return -1;
    return songs[seed % count].trackId;
}

// Strip directory path and audio file extension for displaying User Track filenames cleanly.
inline std::string CleanTrackFilename(std::string_view path) {
    size_t slash = path.find_last_of("\\/");
    std::string_view name = (slash == std::string_view::npos) ? path : path.substr(slash + 1);
    size_t dot = name.rfind('.');
    if (dot != std::string_view::npos && dot > 0) name = name.substr(0, dot);
    // Replace underscores with spaces when there are no spaces already.
    std::string out(name);
    if (out.find(' ') == std::string::npos) {
        for (char& c : out)
            if (c == '_') c = ' ';
    }
    if (out.size() > 60) {
        out.resize(57);
        out += "...";
    }
    return out;
}

}  // namespace coop::radio_catalog
