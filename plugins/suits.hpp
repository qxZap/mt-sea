// Suits -- the Boater Town wetsuit and diving suit do something (22 Dec 2026, Motor Town 0.7.21). Part of
// mt_plugin_BoaterTown.dll: included by sea.cpp, started with suits::SuitsInit(a). Settings: plugins\suits.ini.
//
// A costume in 0.7.21 is only a body mesh (Items row CostumeBodyKey -> CharacterBodyParts row), and a Buff row cannot
// carry swim speed or oxygen (EMTBuffStatModifierType: MaxStamina*, HeavyMoveSpeedPenaltyReduction* only). So this
// watches every MTCharacter and, while it wears one of our suits, scales:
//   swim speed     MTCharacterMovementComponent.SwimmingSettings.Speed / .Acceleration (MT's GetMaxSpeed in water reads
//                  Speed x SprintSpeedMultiplier) and CharacterMovement MaxSwimSpeed (unused by MT, harmless)
//   walk speed     MaxWalkSpeed and MaxWalkSpeedWithHeavyObject (sprint is MaxWalkSpeed x SprintSpeedMultiplier, so it follows)
//   oxygen         every drop of the character's native oxygen (a 0..1 float, unreflected) is scaled by depthFactor /
//                  Oxygen: a full fill lasts Oxygen x mh.characterBreathHoldSeconds (30 s) at the surface; tank suits divide
//                  that by 1 + depth/10 m (depth = SeaLevel - head). Recovery at the surface (5 s) is left alone.
// Taking the suit off puts the game's own values back. A value the game changes itself (it may set walk speed for a
// state) is taken as the new base and scaled again, so nothing compounds.
//
// The oxygen field, read from the 0.7.21 exe (22 Dec 2026): two functions drain it -- the character tick (0x145a86050,
// with the pass-out) and the in-vehicle one (0x145a87a40) -- both start `cmp [mh.characterBreathingEnabled],0 ...
// mov dword [rcx|rbx+OXY], 1.0f`. OXY (0x1040 on 0.7.21) is taken from that code by signature at start, never hardcoded; a
// game update that changes the code turns only the oxygen part off (logged). The cvar block right after the flag holds
// BreathHoldSeconds, BreathRecoverSeconds, SprintBreathMultiplier (30 / 5 / 1.5 on 0.7.21): logged.
//
// Which machine: the breath tick runs only for the LOCALLY controlled character (dc_work/update_1222/SWIM_0721_NOTES.md),
// and movement is client-authoritative, so the wearer's own game is the one that counts: single player, a listen host's own
// player, and each client on a server all just work with the plugin installed there. It runs for every character on every
// machine (harmless elsewhere; a dedicated server keeps matching movement values). No RPC, nothing replicated.
// Native values (0.7.21): SwimmingSettings.Speed 300 cm/s, Acceleration 1000; breath 30 s hold, 5 s recover, fast swim x1.5.
//
// Vertical (suits3, 23 Dec 2026). MT swims up and down with its own code, not the speed cap: its PhysSwimming override
// (exe+0x5a7a870) adds GravityZ x (1 - Depth x B) + Acceleration.Z each frame and then a vertical drag lin x v + quad x v|v|,
// B = mh.swimmingUnderwaterBuoyancy (1.0) while diving, mh.swimmingSurfaceBuoyancy (2.5) when surfacing; drags
// mh.swimmingVerticalLinearDrag 7.5 / ...QuadraticDrag 0.01. Those four are plain globals (cvar-backed floats), found by
// signature in that code. While the LOCALLY controlled character wears a suit they are scaled by the tier's DiveDrag /
// SurfaceBuoyancy / UnderwaterBuoyancy; the game's values come back when it comes off. Global per machine, but only the local
// player's own swim runs them where it counts (movement is client-authoritative). Speeds: dc_work/suits/vertical_sim.py.
//
// Fin kick (suits3): while a suited character swims and moves, a looping DefaultSlot montage ([General] FinKickMontage, default
// /Game/DC/BoaterTown/Suits/Anim/AM_BT_FinKick) plays on its mesh; the AnimBP's DefaultSlot sits after its swim state machine
// (BS_Swimming = Swimming_Idle..Swimming_Underwater), so it replaces the breaststroke. Idle = the game's own treading. If the
// asset does not ship, nothing happens (logged once).
// 24 Dec 2026 (suits3, "the diver just slides"): the asset loaded and played, but a cooked AnimSequence addresses bones by
// SKELETON INDEX and it had been keyed on the suits' 50-bone stand-in, whose order (neck/head/jaw at 5-9) is not the game's.
// It is now keyed on a game-ordered skeleton (dc_work/suits/anim/w_finkick_skel.py) and its import renamed to the game's
// skeleton at staging (suits.py patch_finkick). Montage_Play's return and any stop by the game are logged.
//
// Dive (28 Dec 2026, user: "with fins you should dive much faster, proportional"): swimming up or down with input, the local player's
// vertical drag is worked out so that the steady vertical speed is DiveSpeed x steepness (straight down or up = DiveSpeed cm/s; vanilla
// 116 down), and the speed cap follows; it eases in over ~1 s and out near the surface. No suit: [General] DiveSpeedBare. With fins the
// montage follows the heading: AM_BT_FinDive (50 deg down), AM_BT_FinDiveSteep (80), AM_BT_FinRise (55 up), arms along the line.
//
// Head lamp (suits3): tank tiers (Scuba, TechDiver, Rebreather) carry a SpotLight on the head bone that switches on by itself
// once the head is 0.5 m under the sea (off again above 0.1 m); the Explorer suit's helmet lamp is key-only; Wetsuit and
// Freediver have none. [Lamp] Key (virtual-key, default L) with Alt flips it for the local player until the next
// under/over-water change. One light per suited character, no shadows, local (each machine lights the suits it sees).
#pragma once
#include <cmath>
#include <cstring>
#include <map>
#include <string>
#include <vector>
#include "../include/mt_plugin.hpp"
#include "../include/typing.hpp"   // keys rest while the player types in the chat
#include "soft_load.hpp"

namespace suits {
using namespace mt;

static const wchar_t* INI = L"suits.ini";
// One entry per tier; every colourway of a tier is the same suit (mesh SK_BT_<Tier>_<Colour>, body key BT_<Tier>_<Colour>).
// depth: a tank suit -- each breath at depth d takes (1 + d/10 m) times the surface gas (the user's rule, 22 Dec 2026);
// breath-hold suits breathe nothing under water, so depth does not change them. Defaults = dc_work/suits/oxygen_sim.py.
// drag / surf / under: multipliers on the vertical swim globals (see the header); dive / rise cm/s from vertical_sim.py
// (vanilla: dive 116, rise 161).
// lamp: 0 none, 1 the head lamp model + key, 2 key only (the lamp is part of the suit). Always off until the key (26 Dec 2026)
// refill: real minutes for a tank suit to refill from empty at the surface (0 = the game's own 5 s); the compressor fills at once
struct Suit { const char* tier; const wchar_t* section; float swim, accel, oxygen, walk; bool depth; float drag, surf, under; bool kick = true; int lamp = 0; float refill = 0; float dive = 150; };
static Suit kSuits[] = {
    // 24 Dec 2026 (suits3, user: "far too fast"): swim x1.05-1.15 (was 1.25-1.6, 4.8 m/s seen); fins beat bare skin but
    // modestly, tank suits trade fin speed for bulk.
    // 28 Dec 2026 (user: "much faster" with fins): level x1.3-1.5 (the wetsuit has none: 1.1), last number = DiveSpeed cm/s straight down or up (vanilla 116).
    {"Wetsuit", L"Wetsuit", 1.1f, 1.05f, 1.5f, 0.97f, false, 0.95f, 1.15f, 1.03f, true, 0, 0.f, 170.f},
    {"Freediver", L"Freediver", 1.5f, 1.3f, 3.f, 0.85f, false, 0.8f, 0.9f, 0.99f, true, 0, 0.f, 430.f},
    {"Scuba", L"Scuba", 1.35f, 1.15f, 60.f, 0.65f, true, 0.9f, 0.8f, 1.f, true, 1, 3.f, 350.f},
    {"TechDiver", L"TechDiver", 1.3f, 1.15f, 150.f, 0.55f, true, 0.88f, 0.8f, 1.f, true, 1, 6.f, 330.f},
    {"Rebreather", L"Rebreather", 1.3f, 1.15f, 400.f, 0.5f, true, 0.88f, 0.8f, 1.f, true, 1, 12.f, 330.f},
    // 24 Dec 2026: the explorer (climbing) suit -- no swim/oxygen effect, no fins; boots: walk x1.05. climb_winch.hpp's key.
    {"Explorer", L"Explorer", 1.f, 1.f, 1.f, 1.05f, false, 1.f, 1.f, 1.f, false, 2},
};
static double kSeaLevel = -22374;   // the ocean's flat surface on Jeju (MTEnv GlobalOceanHeight), cm
static double kHeadUp = 65;         // head above the character's location (capsule centre), cm
static const int kN = (int)(sizeof kSuits / sizeof *kSuits);

static uintptr_t cChar;
static int oMove = -1, oMesh = -1, oParts = -1, oSlotsArr = -1, oEntKey = -1, entSize = 0, oSkAsset = -1;
static int oSwim = -1, oSwimSpeed = -1, oSwimAccel = -1, oMaxSwim = -1, oWalk = -1, oHeavyWalk = -1;
static int oOxy = -1, oRoot = -1, oRelLoc = -1, oCtrl = -1;
// vertical swim globals: underwater buoyancy, surface buoyancy, linear drag, quadratic drag (0 = not found)
static uintptr_t gVert[4];
static uintptr_t fLocal;   // Pawn::IsLocallyControlled
// fin kick
static std::wstring kKickPath = L"/Game/DC/BoaterTown/Suits/Anim/AM_BT_FinKick.AM_BT_FinKick";
static bool kKick = true;
static uintptr_t kickMontage, sysCDO, fPath, fRef, fLoad, fGetAnim, fMPlay, fMStop, fMIsPlaying, fMRate, fMNext;
static int oMode = -1, oVel = -1, oDownedWater = -1;
static bool kickTried;
// head lamp
static uintptr_t fLVolScatter, fLVolShadow;
static int lampsAlive;
static uintptr_t cSpot, fAddComp, fFinishComp, fAttach, fSetVis, fLIntensity, fLUnits, fLReach, fLInner, fLOuter, fLColor, fLShadows;
static float kLampCd = 4000, kLampReach = 2500, kLampCone = 30;
static int kLampKey = 'L';
// the lamp model (25 Dec): SM_BT_HeadLamp in the character mesh's space; its lens (slot 1) glows while on
static uintptr_t cSMC, fSetMob, fSetSM, fSetMat, fSetColl, fSetCastShadow, fSetCull, lampMesh, lensOn, lensOff;
static bool lampAssetsTried;
static bool kLampAlt = false, lampKeyWas;
static bool focused() { DWORD pid = 0; GetWindowThreadProcessId(GetForegroundWindow(), &pid); return pid == GetCurrentProcessId(); }

// "SK_BT_Scuba_Teal" / "BT_Scuba_Teal" -> the Scuba tier: the name is the prefix, then the end or "_".
static int tierOf(const std::string& n, const char* pre) {
    size_t L = strlen(pre);
    if (n.compare(0, L, pre) != 0) return -1;
    for (int i = 0; i < kN; i++) {
        size_t t = strlen(kSuits[i].tier);
        if (n.compare(L, t, kSuits[i].tier) == 0 && (n.size() == L + t || n[L + t] == '_')) return i;
    }
    return -1;
}

struct Scaled { float base = 0, wrote = 0; bool on = false; };
struct State { int idx; int suit = -1; Scaled f[5]; float oxy = -1; bool airRestore = false; std::string airKey; int kicking = 0; bool moving = false; uintptr_t lamp = 0, model = 0; int lampIdx = -1, modelIdx = -1; bool lampOn = false, flip = false, modelShown = true; float tank = -1; double dry = 0; };
static std::map<uintptr_t, State> chars;          // MTCharacter -> state; game thread only
static std::vector<uintptr_t> found;              // from the scan thread
static SRWLOCK lock = SRWLOCK_INIT;

// Which of our suits the character wears: its body mesh asset by name, else a customization slot naming our body key
// (a dedicated server may not set meshes).
static int worn(uintptr_t c) {
    if (oMesh >= 0 && oSkAsset >= 0)
        if (uintptr_t m = get<uintptr_t>(c + oMesh))
            if (uintptr_t a = get<uintptr_t>(m + oSkAsset)) {
                int i = tierOf(objName(a), "SK_BT_");
                if (i >= 0) return i;
            }
    if (oParts >= 0 && oSlotsArr >= 0 && entSize > 0) {
        uintptr_t arr = get<uintptr_t>(c + oParts + oSlotsArr); int n = get<int>(c + oParts + oSlotsArr + 8);
        for (int k = 0; arr && k < n && k < 16; k++) {
            int i = tierOf(fname(arr + (uintptr_t)k * entSize + oEntKey), "BT_");
            if (i >= 0) return i;
        }
    }
    return -1;
}

// What decided worn(): "mesh" (the suit is drawn) or "slots" (only the body key is set: a mesh that never loaded shows
// the old body while the stats change).
static const char* wornBy(uintptr_t c, int s) {
    if (s < 0) return "-";
    if (oMesh >= 0 && oSkAsset >= 0)
        if (uintptr_t m = get<uintptr_t>(c + oMesh))
            if (uintptr_t a = get<uintptr_t>(m + oSkAsset))
                if (tierOf(objName(a), "SK_BT_") == s) return "mesh";
    return "slots (mesh not drawn)";
}

// The suit a character wears, as this part last saw it (-1 none / not seen yet). Game thread only (climb_winch.hpp).
inline int suitOn(uintptr_t c) { auto it = chars.find(c); return it == chars.end() ? -1 : it->second.suit; }

// One float field: scale while on, restore when off; a game write since our last one becomes the new base.
static void field(uintptr_t at, Scaled& s, float mult, bool on) {
    float cur = get<float>(at);
    if (on) {
        if (!s.on || cur != s.wrote) s.base = cur;
        s.wrote = s.base * mult; s.on = true;
        wr(at, &s.wrote, 4);
    } else if (s.on) {
        if (cur == s.wrote) wr(at, &s.base, 4);   // untouched by the game since: put its value back
        s.on = false;
    }
}

// The five movement fields, relative to the movement component (-1 = not found).
static void moveOffsets(int o[5]) {
    o[0] = oSwimSpeed >= 0 ? oSwim + oSwimSpeed : -1; o[1] = oSwimAccel >= 0 ? oSwim + oSwimAccel : -1;
    o[2] = oMaxSwim; o[3] = oWalk; o[4] = oHeavyWalk;
}

static Scaled vert[4];   // the vertical globals, scaled for the local suited player only

// suits4 (25 Dec 2026). The game's breath tick (0.7.21 exe+0x5a87a40, disassembled): under water
// oxy -= dt x sprint / BreathHoldSeconds; otherwise oxy = min(oxy + dt / BreathRecoverSeconds, 1) -- every frame. The
// suits3 refill pulled the field back at 20 Hz while the game pushed it up at 5 s per fill in between, so the bar sawed
// up and down ("fights its own recharging"). Now, while the local player wears a tank suit, BreathRecoverSeconds itself
// is set to the suit's RefillMinutes x 60: the game refills smoothly at the suit's rate and we never write on a rise.
static uintptr_t gRecover;   // mh.characterBreathRecoverSeconds (cvar-backed float), 0 = not found
static Scaled recS;
// One look at the oxygen field. last = what we left there (-1 none), ox = what is there now; drainF scales a drop (depth /
// suit). clampRefill only when the recover global could not be found (the old 20 Hz clamp). Returns what to leave there.
inline float oxyStep(float last, float ox, double drainF, bool clampRefill, double refillPerSec, double dt) {
    if (last < 0) return ox;
    if (ox < last) { float k = (float)(last - (last - ox) * drainF); return k < 0 ? 0.f : k; }
    if (clampRefill && ox > last) { float k = (float)(last + dt * refillPerSec); return k < ox ? k : ox; }
    return ox;
}

// 26 Dec 2026 (the user: the breath bar was up all the time aboard, a tank suit refills over minutes). The local player's tank
// is kept here; the game's field shows it only while breathing from it and kShowS after, then reads full, so the bar hides.
// last/ox as above, floor_ = one plain breath: what a surfaced diver always has again. Returns what to leave in the field.
constexpr double kShowS = 3;
inline float tankStep(float& tank, double& dry, float last, float ox, double drainF, double refillPerSec, float floor_, double dt) {
    if (tank < 0) tank = ox, last = ox;
    if (last >= 0 && ox < last) { dry = 0; tank = (float)(tank - (last - ox) * drainF); return tank = tank < 0 ? 0.f : tank; }
    dry += dt; tank = (float)(tank + dt * refillPerSec);
    if (dry >= kShowS && tank < floor_) tank = floor_;
    if (tank > 1) tank = 1;
    return dry >= kShowS ? 1.f : tank;
}

// The tank's air, kept per player name + tier across sessions in plugins\suits_air.txt (the game has no field for it;
// its saves are never touched). Line: tier <TAB> 0..1 <TAB> player name. Game thread only.
static std::map<std::string, float> air;       // "tier\tname" -> 0..1
static bool airDirty; static DWORD airSaved;
inline std::string airKey(const char* tier, const std::string& name) { return std::string(tier) + "\t" + name; }
inline void airParse(const std::string& line, std::map<std::string, float>& m) {
    size_t a = line.find('\t'), b = a == std::string::npos ? a : line.find('\t', a + 1);
    if (b == std::string::npos || b + 1 >= line.size()) return;
    float v = (float)atof(line.c_str() + a + 1);
    if (v >= 0 && v <= 1) m[line.substr(0, a) + "\t" + line.substr(b + 1)] = v;
}
inline std::string airLine(const std::string& key, float v) {
    size_t a = key.find('\t'); char n[32]; snprintf(n, sizeof n, "%.5f", v);
    return key.substr(0, a) + "\t" + n + "\t" + key.substr(a + 1);
}
static std::wstring airPath() { return gameDir() + L"plugins\\suits_air.txt"; }
static void airLoad() {
    FILE* f = _wfopen(airPath().c_str(), L"rb"); if (!f) return;
    char b[512];
    while (fgets(b, sizeof b, f)) { std::string l(b); while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back(); airParse(l, air); }
    fclose(f);
}
static void airSave() {
    std::wstring p = airPath(), t = p + L".tmp";
    FILE* f = _wfopen(t.c_str(), L"wb"); if (!f) return;
    for (auto& [k, v] : air) { std::string l = airLine(k, v) + "\n"; fwrite(l.data(), 1, l.size(), f); }
    if (fclose(f) == 0) MoveFileExW(t.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING);
    airDirty = false; airSaved = GetTickCount();
}
// The player's name: Pawn.PlayerState.PlayerNamePrivate (FString), "" while not replicated yet.
static int oPS = -1, oPSName = -1;
static std::string playerName(uintptr_t c) {
    if (oPS < 0 || oPSName < 0) return "player";   // no name field: one tank per tier on this PC
    uintptr_t ps = get<uintptr_t>(c + oPS); if (!ps) return "";
    uintptr_t d = get<uintptr_t>(ps + oPSName); int n = get<int>(ps + oPSName + 8);
    if (!d || n <= 1 || n > 256) return "player";
    std::wstring w(n, 0); rd(d, w.data(), n * 2);
    std::string out; for (wchar_t ch : w) if (ch && ch != '\t' && ch != '\n' && ch != '\r') out += ch < 128 ? (char)ch : '?';
    return out.empty() ? "player" : out;
}

static uintptr_t loadAsset(const wchar_t* path) {   // same route as climb_winch.hpp (KismetSystemLibrary, blocking)
    if (!fPath || !fRef || !fLoad || !sysCDO) return 0;
    int pIn = off(fPath, "PathString"), pRet = off(fPath, "ReturnValue"), rIn = off(fRef, "SoftObjectPath"), rRet = off(fRef, "ReturnValue"),
        lIn = off(fLoad, "Asset"), lRet = off(fLoad, "ReturnValue");
    if (pIn < 0 || pRet < 0 || rIn < 0 || rRet < 0 || lIn < 0 || lRet < 0) return 0;
    alignas(16) unsigned char a[0x80] = {0}, b[0x80] = {0}, c[0x80] = {0};
    int n = (int)wcslen(path) + 1;
    struct { const wchar_t* d; int n, m; } fs = {path, n, n};
    memcpy(a + pIn, &fs, sizeof fs);
    api->process_event(sysCDO, fPath, a);
    memcpy(b + rIn, a + pRet, 0x40 < rRet - rIn ? 0x40 : rRet - rIn);
    api->process_event(sysCDO, fRef, b);
    memcpy(c + lIn, b + rRet, 0x40 < lRet - lIn ? 0x40 : lRet - lIn);
    api->process_event(sysCDO, fLoad, c);
    return rooted(get<uintptr_t>((uintptr_t)c + lRet));
}

static bool locallyControlled(uintptr_t c) {
    if (!fLocal) return false;
    alignas(16) unsigned char q[0x10] = {0};
    api->process_event(c, fLocal, q);
    return q[off(fLocal, "ReturnValue")] != 0;
}

// The fin montages for one character: want 1 = kick (swimming along), 2 = tread (swimming, still: small slow down-pushes),
// 0 = none. speed = its velocity (cm/s); the kick's rate follows it, gently (25 Dec: 0.6-1.4 read "snappy").
static uintptr_t treadMontage;
static std::wstring kTreadPath = L"/Game/DC/BoaterTown/Suits/Anim/AM_BT_FinTread.AM_BT_FinTread";
static std::wstring kDivePath[3] = {L"/Game/DC/BoaterTown/Suits/Anim/AM_BT_FinDive.AM_BT_FinDive", L"/Game/DC/BoaterTown/Suits/Anim/AM_BT_FinDiveSteep.AM_BT_FinDiveSteep", L"/Game/DC/BoaterTown/Suits/Anim/AM_BT_FinRise.AM_BT_FinRise"};
static uintptr_t finClip[6];   // 1 kick, 2 tread, 3 down 50 deg, 4 down 80, 5 up 55
static uintptr_t fMPos;
static void finKick(uintptr_t c, State& st, int want, double speed) {
    if (!kKick || !fGetAnim || !fMPlay || oMesh < 0) return;
    if (want && !kickTried) {
        if (!softload::ready(c, {kKickPath, kTreadPath, kDivePath[0], kDivePath[1], kDivePath[2]})) return;   // asked for; next pass
        kickTried = true;
        kickMontage = loadAsset(kKickPath.c_str());
        treadMontage = loadAsset(kTreadPath.c_str());
        finClip[1] = kickMontage; finClip[2] = treadMontage;
        for (int k = 0; k < 3; k++) finClip[3 + k] = softload::resident(kDivePath[k]) ? loadAsset(kDivePath[k].c_str()) : 0;
        MT_LOG("suits: dive montages %s / %s / %s", finClip[3] ? "loaded" : "not shipped", finClip[4] ? "loaded" : "not shipped", finClip[5] ? "loaded" : "not shipped");
        MT_LOG("suits: fin kick montage %s, tread montage %s", kickMontage ? "loaded" : "not shipped",
               treadMontage ? "loaded" : "not shipped (the game's own treading stays)");
    }
    if (want > 2 && !finClip[want]) want = 1;
    uintptr_t want_m = want ? finClip[want] : 0;
    uintptr_t cur = st.kicking ? finClip[st.kicking] : 0;
    if (!want_m && !cur) return;
    uintptr_t mesh = get<uintptr_t>(c + oMesh);
    if (!mesh) return;
    alignas(16) unsigned char q[0x40] = {0};
    api->process_event(mesh, fGetAnim, q);
    uintptr_t ai = get<uintptr_t>((uintptr_t)q + off(fGetAnim, "ReturnValue"));
    if (!ai) return;
    if (want_m && oDownedWater >= 0 && get<uint8_t>(ai + oDownedWater)) want_m = 0;   // drowned pose wins
    float rate = want == 1 ? (float)(0.7 + 0.3 * (speed > 400 ? 1.0 : speed / 400)) : want > 2 ? (float)(0.8 + 0.4 * (speed > 450 ? 1.0 : speed / 450)) : 1.f;
    float at = 0;   // from one stroke into the other at the same point of the kick
    if (cur && want_m && cur != want_m && want != 2 && st.kicking != 2 && fMPos) {
        memset(q, 0, sizeof q); memcpy(q + off(fMPos, "Montage"), &cur, 8); api->process_event(ai, fMPos, q);
        at = get<float>((uintptr_t)q + off(fMPos, "ReturnValue")); if (!(at > 0 && at < 1.9f)) at = 0;
    }
    if (cur && cur != want_m) {   // stop the one playing (a new montage in the slot also blends the old out)
        memset(q, 0, sizeof q);
        float blend = 0.4f;
        memcpy(q + off(fMStop, "InBlendOutTime"), &blend, 4);
        memcpy(q + off(fMStop, "Montage"), &cur, 8);
        api->process_event(ai, fMStop, q);
        st.kicking = 0;
    }
    if (!want_m) return;
    memset(q, 0, sizeof q); memcpy(q + off(fMIsPlaying, "Montage"), &want_m, 8);
    api->process_event(ai, fMIsPlaying, q);
    if (!q[off(fMIsPlaying, "ReturnValue")]) {
        memset(q, 0, sizeof q);
        memcpy(q + off(fMPlay, "MontageToPlay"), &want_m, 8);
        memcpy(q + off(fMPlay, "InPlayRate"), &rate, 4);
        if (at > 0 && off(fMPlay, "InTimeToStartMontageAt") >= 0) memcpy(q + off(fMPlay, "InTimeToStartMontageAt"), &at, 4);
        if (off(fMPlay, "bStopAllMontages") >= 0) q[off(fMPlay, "bStopAllMontages")] = 0;
        api->process_event(ai, fMPlay, q);
        {   // 0 = it did not start (skeleton mismatch); a restart of the same one = the game stopped it
            float len = off(fMPlay, "ReturnValue") >= 0 ? get<float>((uintptr_t)q + off(fMPlay, "ReturnValue")) : -1;
            static int starts, stops; static DWORD lastLog;
            starts++; if (st.kicking == want) stops++;
            if (starts == 1 || len == 0 || GetTickCount() - lastLog > 30000) {
                lastLog = GetTickCount();
                MT_LOG("suits: fin %s started (Montage_Play %.2f s%s); %d starts, %d of them after the game stopped it",
                       want == 1 ? "kick" : want == 2 ? "tread" : want == 5 ? "rise" : "dive", len, len == 0 ? " = DID NOT START" : "", starts, stops);
            }
        }
        // loop: the montage's one section ("Default") runs into itself
        static int oSecs = -2, oSecName = -1;
        if (oSecs == -2) {
            oSecs = off(classOf(want_m), "CompositeSections");
            if (uintptr_t sSec = api->find_object("ScriptStruct", "CompositeSection", "/Script/Engine")) oSecName = off(sSec, "SectionName");
        }
        uintptr_t secs = oSecs >= 0 && get<int>(want_m + oSecs + 8) > 0 ? get<uintptr_t>(want_m + oSecs) : 0;
        if (fMNext && secs && oSecName >= 0) {
            uint64_t sec = get<uint64_t>(secs + oSecName);
            memset(q, 0, sizeof q);
            memcpy(q + off(fMNext, "SectionNameToChange"), &sec, 8);
            memcpy(q + off(fMNext, "NextSection"), &sec, 8);
            memcpy(q + off(fMNext, "Montage"), &want_m, 8);
            api->process_event(ai, fMNext, q);
        }
    } else if (fMRate && want != 2) {
        memset(q, 0, sizeof q);
        memcpy(q + off(fMRate, "Montage"), &want_m, 8);
        memcpy(q + off(fMRate, "NewPlayRate"), &rate, 4);
        api->process_event(ai, fMRate, q);
    }
    st.kicking = want;
}

// The head bone's FName, read from the mesh itself (25 Dec, in game: name_index("head") stayed 0 -- the pool holds the name
// in the casing it first met, and the lookup is case-sensitive). GetBoneName over the bones, compared case-insensitively.
static uintptr_t fBoneName, fNumBones;
static void headBone(uintptr_t mesh, int32_t out[2]) {
    static int32_t found[2] = {0, 0};
    out[0] = found[0]; out[1] = found[1];
    if (found[0] > 0 || !fBoneName || !mesh) return;
    int n = 80;
    if (fNumBones) { alignas(16) unsigned char q[0x10] = {0}; api->process_event(mesh, fNumBones, q); n = get<int>((uintptr_t)q + off(fNumBones, "ReturnValue")); }
    for (int i = 0; i < n && i < 400; i++) {
        alignas(16) unsigned char q[0x20] = {0}; memcpy(q + off(fBoneName, "BoneIndex"), &i, 4);
        api->process_event(mesh, fBoneName, q);
        uintptr_t r = (uintptr_t)q + off(fBoneName, "ReturnValue");
        std::string nm = fname(r);
        for (auto& ch : nm) ch = (char)tolower((unsigned char)ch);
        if (nm == "head") {
            found[0] = get<int32_t>(r); found[1] = get<int32_t>(r + 4); out[0] = found[0]; out[1] = found[1];
            MT_LOG("suits: head bone is #%d of %d (name %d/%d)", i, n, found[0], found[1]);
            return;
        }
    }
    static bool said; if (!said) { said = true; MT_LOG("suits: no 'head' bone among %d on the suit mesh -- no head lamp", n); }
}

static void setLens(uintptr_t model, bool on) {   // the lamp model's lens: glowing while the light is on
    uintptr_t mt = on ? lensOn : lensOff;
    if (!fSetMat || !mt) return;
    alignas(16) unsigned char m[0x20] = {0}; int32_t slot = 1;
    memcpy(m + off(fSetMat, "ElementIndex"), &slot, 4); memcpy(m + off(fSetMat, "Material"), &mt, 8);
    api->process_event(model, fSetMat, m);
}

// suits5 (25 Dec 2026, user: "I can still see the headlamp in first person"): the local player's camera within 60 cm of
// its head = first person; the lamp model (band included) is hidden for it then. Local only (SetVisibility on a component
// this machine made), so others and third person still see it; the light stays.
static int oPCM = -1;
static uintptr_t fCamLoc;
static bool firstPerson(uintptr_t c) {
    if (oCtrl < 0 || oPCM < 0 || !fCamLoc || oRoot < 0 || oRelLoc < 0) return false;
    uintptr_t pc = get<uintptr_t>(c + oCtrl), cm = pc ? get<uintptr_t>(pc + oPCM) : 0, root = get<uintptr_t>(c + oRoot);
    if (!cm || !root) return false;
    alignas(16) unsigned char q[0x20] = {0};
    api->process_event(cm, fCamLoc, q);
    double cam[3]; memcpy(cam, q + off(fCamLoc, "ReturnValue"), 24);
    double dx = cam[0] - get<double>(root + oRelLoc), dy = cam[1] - get<double>(root + oRelLoc + 8),
           dz = cam[2] - (get<double>(root + oRelLoc + 16) + kHeadUp);
    return dx * dx + dy * dy + dz * dz < 60.0 * 60.0;
}

// The head lamp of one suited character: made once (SpotLight on the mesh's head bone), then shown/hidden.
static void headLamp(uintptr_t c, State& st, int lampMode, bool local) {
    if (!cSpot || oMesh < 0) return;
    if (st.lamp && api->object(st.lampIdx) != st.lamp) st.lamp = 0, st.lampOn = false;   // went with a mesh rebuild
    if (st.model && api->object(st.modelIdx) != st.model) st.model = 0;
    if (lampMode == 1 && !lampAssetsTried && softload::ready(c, {L"/Game/DC/BoaterTown/Suits/SM_BT_HeadLamp.SM_BT_HeadLamp",
            L"/Game/DC/BoaterTown/Suits/M_BT_LampLensOn.M_BT_LampLensOn", L"/Game/DC/BoaterTown/Suits/M_BT_LampLensOff.M_BT_LampLensOff"})) {
        lampAssetsTried = true;
        lampMesh = loadAsset(L"/Game/DC/BoaterTown/Suits/SM_BT_HeadLamp.SM_BT_HeadLamp");
        lensOn = loadAsset(L"/Game/DC/BoaterTown/Suits/M_BT_LampLensOn.M_BT_LampLensOn");
        lensOff = loadAsset(L"/Game/DC/BoaterTown/Suits/M_BT_LampLensOff.M_BT_LampLensOff");
        MT_LOG("suits: head lamp model %s (lens on %s, off %s)", lampMesh ? "loaded" : "NOT SHIPPED -- the light works, no lamp is drawn",
               lensOn ? "y" : "n", lensOff ? "y" : "n");
    }
    if (lampMode == 1 && !st.model && lampMesh && cSMC && fSetSM) {   // the model: worn the whole time the suit is
        uintptr_t mesh = get<uintptr_t>(c + oMesh);
        int32_t head[2]; headBone(mesh, head);
        if (mesh && head[0] > 0) {
            // the head bone's inverse rest transform: the model's own (character mesh) space follows the head
            double xf[12] = {0.707107, 0, 0, 0.707107, 0, 156.911, 0.484, 0, 1, 1, 1, 0};
            alignas(16) unsigned char p[0x140] = {0}, a[0x40] = {0}, f[0x140] = {0}, q[0x20] = {0};
            memcpy(p + off(fAddComp, "Class"), &cSMC, 8); p[off(fAddComp, "bManualAttachment")] = 1;
            memcpy(p + off(fAddComp, "RelativeTransform"), xf, 96); p[off(fAddComp, "bDeferredFinish")] = 1;
            api->process_event(c, fAddComp, p);
            if (uintptr_t m = get<uintptr_t>((uintptr_t)p + off(fAddComp, "ReturnValue"))) {
                memcpy(a + off(fAttach, "Parent"), &mesh, 8); memcpy(a + off(fAttach, "SocketName"), head, 8);
                api->process_event(m, fAttach, a);
                if (fSetMob) { memset(q, 0, sizeof q); q[0] = 2; api->process_event(m, fSetMob, q); }          // Movable
                memset(q, 0, sizeof q); memcpy(q, &lampMesh, 8); api->process_event(m, fSetSM, q);
                if (fSetColl) { memset(q, 0, sizeof q); api->process_event(m, fSetColl, q); }               // NoCollision
                if (fSetCastShadow) { memset(q, 0, sizeof q); api->process_event(m, fSetCastShadow, q); }
                memcpy(f + off(fFinishComp, "Component"), &m, 8); f[off(fFinishComp, "bManualAttachment")] = 1;
                memcpy(f + off(fFinishComp, "RelativeTransform"), xf, 96);
                api->process_event(c, fFinishComp, f);
                if (fSetCull) { memset(q, 0, sizeof q); api->process_event(m, fSetCull, q); }                // 0 = never culled
                st.model = m; st.modelIdx = get<int>(m + L().obj_index); st.modelShown = true;
                setLens(m, st.lamp && st.lampOn);
                MT_LOG("suits: head lamp model attached for #%d", st.idx);
            }
        }
    }
    if (st.model && fSetVis) {   // shown while a lamp suit is worn
        bool sh = lampMode == 1 && !(local && firstPerson(c));
        if (sh != st.modelShown) { unsigned char q[0x10] = {0}; q[0] = sh; api->process_event(st.model, fSetVis, q); st.modelShown = sh; }
    }
    if (local && lampMode && kLampKey) {
        bool k = focused() && typing::down(kLampKey) && (!kLampAlt || typing::down(VK_MENU));
        if (k && !lampKeyWas) {
            st.flip = !st.flip;
            MT_LOG("suits: lamp key pressed -> lamp %s", st.flip ? "on" : "off");
        }
        lampKeyWas = k;
    }
    bool want = lampMode && st.flip;
    if (want && !st.lamp) {
        uintptr_t mesh = get<uintptr_t>(c + oMesh);
        if (!mesh) return;
        int32_t head[2]; headBone(mesh, head);
        if (head[0] <= 0) {   // the skeleton's bone names are in the pool once a character is drawn
            static bool said; if (!said) { said = true; MT_LOG("suits: head lamp waits -- the head bone was not found yet"); }
            return;
        }
        // head bone frame (vanilla rest pose): +Z = forward, +Y = down. Beam 10 deg down, lamp 12 cm forward, 8 cm up.
        // lens positions from headlamp.py (head-local: 1 cm in front of the lens): dive lamp 16.6 up / 17.4 forward, the
        // Explorer helmet lamp 18 up / 17.9 forward
        double xf[12] = {0, -0.69636, 0.12279, 0.70711, 0, lampMode == 2 ? -18.05 : -16.65, lampMode == 2 ? 18.93 : 18.43, 0, 1, 1, 1, 0};
        alignas(16) unsigned char p[0x140] = {0}, a[0x40] = {0}, f[0x140] = {0}, q[0x20] = {0};
        memcpy(p + off(fAddComp, "Class"), &cSpot, 8); p[off(fAddComp, "bManualAttachment")] = 1;
        memcpy(p + off(fAddComp, "RelativeTransform"), xf, 96); p[off(fAddComp, "bDeferredFinish")] = 1;
        api->process_event(c, fAddComp, p);
        uintptr_t l = get<uintptr_t>((uintptr_t)p + off(fAddComp, "ReturnValue"));
        if (!l) return;
        memcpy(a + off(fAttach, "Parent"), &mesh, 8); memcpy(a + off(fAttach, "SocketName"), head, 8);   // rules 0: KeepRelative
        api->process_event(l, fAttach, a);
        // cheap (25 Dec, a light in the underwater volumetric fog is costly): no shadows, no volumetric scattering or volumetric
        // shadow, a modest reach; no IES, no light function (a made SpotLight has none)
        if (fLShadows) { memset(q, 0, sizeof q); api->process_event(l, fLShadows, q); }
        if (fLVolScatter) { memset(q, 0, sizeof q); api->process_event(l, fLVolScatter, q); }              // 0
        if (fLVolShadow) { memset(q, 0, sizeof q); api->process_event(l, fLVolShadow, q); }
        memcpy(f + off(fFinishComp, "Component"), &l, 8); f[off(fFinishComp, "bManualAttachment")] = 1;
        memcpy(f + off(fFinishComp, "RelativeTransform"), xf, 96);
        api->process_event(c, fFinishComp, f);
        if (fLUnits) { memset(q, 0, sizeof q); q[0] = 1; api->process_event(l, fLUnits, q); }              // Candelas
        memset(q, 0, sizeof q); memcpy(q, &kLampCd, 4); api->process_event(l, fLIntensity, q);
        if (fLReach) { memset(q, 0, sizeof q); memcpy(q, &kLampReach, 4); api->process_event(l, fLReach, q); }
        float inner = kLampCone * 0.5f;
        if (fLOuter) { memset(q, 0, sizeof q); memcpy(q, &kLampCone, 4); api->process_event(l, fLOuter, q); }
        if (fLInner) { memset(q, 0, sizeof q); memcpy(q, &inner, 4); api->process_event(l, fLInner, q); }
        if (fLColor) { memset(q, 0, sizeof q); const float col[4] = {1.f, 0.96f, 0.88f, 1.f}; memcpy(q, col, 16); q[16] = 1; api->process_event(l, fLColor, q); }
        st.lamp = l; st.lampIdx = get<int>(l + L().obj_index); st.lampOn = true;
        lampsAlive++;
        if (st.model) setLens(st.model, true);   // the first switch-on made the light but left the lens dark
        MT_LOG("suits: head lamp made for #%d (%s) -- %d head lamp light(s) made this session", st.idx, local ? "the local player" : "another character", lampsAlive);
    }
    if (st.lamp && want != st.lampOn) {
        unsigned char q[0x10] = {0}; q[0] = want; q[1] = 0;
        api->process_event(st.lamp, fSetVis, q);
        st.lampOn = want;
        if (st.model) setLens(st.model, want);
        if (local) MT_LOG("suits: head lamp %s", want ? "on" : "off");
    }
}

static double tickDt = 0.05;   // seconds since the last tick (the refill rate)

// ---- the dive (28 Dec 2026) ----
static int oAcc = -1; static float kDiveBare = 150;
struct Dive { double eff = 0, drag = 1, speed = 1; };   // eased effort 0..1; what to multiply the game's vertical drag and speed cap by
static Dive dv; static int mineIdx = -1;
// The multiplier on the vertical drag that makes |az| settle at `v` cm/s: |az| = D (lin v + quad v^2).
inline double dragFor(double az, double v, double lin, double quad) { const double k = lin * v + quad * v * v; return k > 1 ? fabs(az) / k : 1; }
// dirZ -1..1 the way it swims, az its upward acceleration, vz its speed up, depth cm under the surface (big = unknown), 300 = the game's own cap
inline void diveStep(Dive& d, double dirZ, double az, double vz, double depth, double dive, double level, double drag0, double lin, double quad, double dt) {
    const double s = fabs(dirZ); double want = s > 0.15 ? 1 : 0;
    if (dirZ > 0) want *= fmin(1, fmax(0, (depth - 100) / 200));   // up: let go before the surface, or it shoots out of the water
    d.eff += (want - d.eff) * (1 - exp(-dt / 0.2));
    const double vt = fmax(60, dive * s);
    double D = s > 0.15 ? dragFor(az, vt, lin, quad) : drag0;
    if (fabs(vz) > vt) D *= pow(fabs(vz) / vt, 3);   // buoyancy helps on the way up: held at the same speed
    D = fmin(fmax(D, 0.1), 2.0);
    d.drag += (drag0 + (D - drag0) * d.eff - d.drag) * (1 - exp(-dt / 0.12));
    d.speed = level + (fmax(level, dive / 300) - level) * s * d.eff;
}
// The montage for a heading: pitch in degrees (+ up), now = the one playing.
inline int finPose(double pitch, int now) {
    if (pitch < (now == 4 ? -60 : -68)) return 4;
    if (pitch < (now == 3 || now == 4 ? -20 : -30)) return 3;
    if (pitch > (now == 5 ? 22 : 32)) return 5;
    return 1;
}
inline bool diveCheck() {   // the game's own movement, stepped at 60 fps: does it reach the speed asked for, ease in, and stay there?
    auto run = [](double dir, double dive, double under, double t, double* at1) {
        Dive d; double v = 0; const double lin = 7.5, quad = 0.01;
        for (int i = 0; i < (int)(t * 60); i++) {
            if (i % 3 == 0) diveStep(d, dir, dir * 1000, v, 1e4, dive, 1.4, 0.95, lin, quad, 0.05);
            v += (under + dir * 1000) / 60; v -= (v > 0 ? 1 : -1) * fmin(fabs(v), d.drag * (lin * fabs(v) + quad * v * v) / 60);
            if (at1 && i == 20) *at1 = v;
        }
        return v;
    };
    double early = 0; const double down = run(-1, 430, 0, 6, &early), half = run(-0.5, 430, 0, 6, nullptr), up = run(1, 430, 1470, 6, nullptr);
    return fabs(down + 430) < 45 && fabs(half + 215) < 30 && up > 380 && up < 560 && early > -300 &&
           finPose(-80, 1) == 4 && finPose(-45, 1) == 3 && finPose(0, 3) == 1 && finPose(50, 1) == 5 && finPose(-25, 3) == 3 && finPose(-25, 1) == 1;
}
static void tick(void*) {
    {   static DWORD last; DWORD now = GetTickCount(); if (last) tickDt = (now - last) / 1000.0; if (tickDt > 0.5) tickDt = 0.5; last = now; }
    {   // merge the scan
        AcquireSRWLockExclusive(&lock);
        for (uintptr_t c : found) chars.try_emplace(c, State{get<int>(c + L().obj_index)});
        found.clear();
        ReleaseSRWLockExclusive(&lock);
    }
    int o[5]; moveOffsets(o);
    static unsigned turn; turn++;
    int localSuit = -1;   // the tier the locally controlled character wears, for the vertical globals
    for (auto it = chars.begin(); it != chars.end();) {
        uintptr_t c = it->first; State& st = it->second;
        if (api->object(st.idx) != c || classOf(c) == 0) {
            if (st.suit >= 0) MT_LOG("suits: #%d went away wearing %s", st.idx, kSuits[st.suit].tier);
            if (!st.airKey.empty() && airDirty) airSave();
            it = chars.erase(it); continue;
        }
        if (st.suit < 0 && !st.lamp && !st.model && st.idx != mineIdx && (st.idx + turn) % 8) { ++it; continue; }   // perf 26 Dec: ~700 residents in no suit were read every tick (0.1 ms)
        int s = worn(c);
        uintptr_t mv = get<uintptr_t>(c + oMove);
        if (s != st.suit) {
            // #index and controller: tells the player's own character from a controller-less copy (the vendor's preview
            // model is suspected, 23 Dec 2026: six tier changes in 10 s, none on the character that then swam)
            MT_LOG("suits: %s #%d (%s) %s %s via %s", objName(c).c_str(), st.idx,
                   oCtrl >= 0 && get<uintptr_t>(c + oCtrl) ? "controlled" : "no controller", s >= 0 ? "puts on" : "takes off",
                   s >= 0 ? kSuits[s].tier : (st.suit >= 0 ? kSuits[st.suit].tier : "?"), wornBy(c, s));
            if (s >= 0 && st.suit >= 0 && mv)   // straight from one suit into the other: the game's values back first
                for (int k = 0; k < 5; k++) if (o[k] >= 0) field(mv + o[k], st.f[k], 1, false);
            if (!st.airKey.empty() && airDirty) airSave();   // taking a tank suit off: keep its air now
            st.airKey.clear(); st.airRestore = s >= 0 && kSuits[s].depth;
            st.suit = s; st.flip = false; st.tank = -1;
        }
        const Suit* su = s >= 0 ? &kSuits[s] : nullptr;
        if (oPS >= 0 && get<uintptr_t>(c + oPS) && locallyControlled(c)) mineIdx = st.idx; else if (mineIdx == st.idx) mineIdx = -1;
        double pitch = 0; bool deep = false;   // the way it swims, and whether the whole body is under water
        if (mv && oMode >= 0 && oVel >= 0 && get<uint8_t>(mv + oMode) == 4) {
            const double vx = get<double>(mv + oVel), vy = get<double>(mv + oVel + 8), vz = get<double>(mv + oVel + 16), sp = sqrt(vx * vx + vy * vy + vz * vz);
            double z = 0; if (uintptr_t root = oRoot >= 0 ? get<uintptr_t>(c + oRoot) : 0) z = get<double>(root + oRelLoc + 16);
            // the surface the game's swim last found (exe: 0x14 before SwimmingSettings); checked, else the still sea
            double surf = oSwim >= 0x14 ? get<float>(mv + oSwim - 0x14) : 0; if (!(surf > z - 300 && surf < z + 60000) || !surf) surf = kSeaLevel;
            const double depth = surf - z; deep = depth > 130;
            double dz = sp > 120 ? vz / sp : 0, az = 1000 * dz;
            if (st.idx == mineIdx && oAcc >= 0) {
                const double ax = get<double>(mv + oAcc), ay = get<double>(mv + oAcc + 8), a2 = get<double>(mv + oAcc + 16), a = sqrt(ax * ax + ay * ay + a2 * a2);
                if (a > 50) { dz = a2 / a; az = a2; } else if (sp < 60) dz = 0;   // no keys: only a dive already under way counts
                const bool haveV = gVert[2] && gVert[3];
                diveStep(dv, dz, az, vz, depth, su ? su->dive : kDiveBare, su ? su->swim : 1, su ? su->drag : 1,
                         haveV ? (vert[2].on ? vert[2].base : get<float>(gVert[2])) : 7.5, haveV ? (vert[3].on ? vert[3].base : get<float>(gVert[3])) : 0.01, tickDt);
                static DWORD said; if (dv.eff > 0.8 && GetTickCount() - said > 5000) {
                    said = GetTickCount(); const uintptr_t mesh = oMesh >= 0 ? get<uintptr_t>(c + oMesh) : 0, root = get<uintptr_t>(c + oRoot);
                    MT_LOG("suits: %s dives %s, steepness %.2f: %.0f cm/s up/down, %.0f in all (asked %.0f), drag x%.2f, %.0f cm deep; body pitch by the game: actor %.0f, mesh %.0f/%.0f", su ? su->tier : "bare skin", dz < 0 ? "down" : "up",
                           fabs(dz), vz, sp, (su ? su->dive : kDiveBare) * fabs(dz), dv.drag, depth, root ? get<double>(root + oRelLoc + 24) : 0, mesh ? get<double>(mesh + oRelLoc + 24) : 0, mesh ? get<double>(mesh + oRelLoc + 40) : 0);
                }
            }
            pitch = asin(dz < -1 ? -1 : dz > 1 ? 1 : dz) * 57.2957795;
        } else if (st.idx == mineIdx) dv = Dive{};
        const bool swims = st.idx == mineIdx && dv.eff > 0.01;
        if (mv) {
            float m[5] = {swims ? (float)dv.speed : su ? su->swim : 1, su ? su->accel : 1, su ? su->swim : 1, su ? su->walk : 1, su ? su->walk : 1};
            for (int k = 0; k < 5; k++) if (o[k] >= 0) field(mv + o[k], st.f[k], m[k], su != nullptr || (swims && k == 0));
        }
        bool local = su && locallyControlled(c);
        if (local && localSuit < 0) localSuit = s;
        if (su || st.lamp || st.model) {
            headLamp(c, st, su ? su->lamp : 0, local);
        }
        if (mv && oMode >= 0 && oVel >= 0) {   // fin kick: swimming (MOVE_Swimming = 4) and moving
            double vx = get<double>(mv + oVel), vy = get<double>(mv + oVel + 8), vz = get<double>(mv + oVel + 16);
            double sp = sqrt(vx * vx + vy * vy + vz * vz);
            // moving with hysteresis (start 70, stop 30 cm/s): flipping kick/tread at one threshold restarted the kick often
            st.moving = sp > (st.moving ? 30 : 70);
            bool swim = su && su->kick && get<uint8_t>(mv + oMode) == 4;
            finKick(c, st, !swim ? 0 : !st.moving ? 2 : deep && sp > 100 ? finPose(pitch, st.kicking) : 1, sp);
        }
        if (local && su->depth && gRecover && su->refill > 0) {   // the game refills at the suit's rate (see oxyStep)
            float b = recS.on ? recS.base : get<float>(gRecover);
            if (b > 0) field(gRecover, recS, su->refill * 60.f / b, true);
        }
        if (oOxy >= 0) {
            float ox = get<float>(c + oOxy, -1.f);
            if (ox >= 0 && ox <= 1.0001f) {
                if (su && local && su->depth && st.airRestore) {   // put on / re-joined: the tank's air from last time
                    std::string n = playerName(c);
                    if (!n.empty()) {
                        st.airKey = airKey(su->tier, n); st.airRestore = false;
                        auto a = air.find(st.airKey);
                        if (a != air.end()) { st.tank = a->second; st.dry = kShowS; st.oxy = ox; MT_LOG("suits: %s tank %.0f%% (kept from last time)", su->tier, st.tank * 100); }
                    }
                }
                if (su) {
                    double f = 1.0 / su->oxygen;
                    if (su->depth && oRoot >= 0 && st.oxy > ox) {
                        double z = 0;
                        if (uintptr_t root = get<uintptr_t>(c + oRoot)) z = get<double>(root + oRelLoc + 16);
                        double d = (kSeaLevel - (z + kHeadUp)) / 100;   // metres under the surface
                        if (d > 0 && d < 2000) f *= 1 + d / 10;
                    }
                    const bool own = local && su->depth && su->refill > 0;
                    bool clamp = su->depth && su->refill > 0 && !(local && gRecover);
                    float keep = own ? tankStep(st.tank, st.dry, st.oxy, ox, f, 1.0 / (su->refill * 60.0), 1 / su->oxygen, tickDt)
                                     : oxyStep(st.oxy, ox, f, clamp, clamp ? 1.0 / (su->refill * 60.0) : 0, tickDt);
                    if (keep != ox) { wr(c + oOxy, &keep, 4); ox = keep; }
                }
                st.oxy = ox;
                if (!st.airKey.empty()) {
                    float& a = air[st.airKey];
                    const float now = st.tank >= 0 ? st.tank : ox;
                    if (fabsf(a - now) > 0.0005f) { a = now; airDirty = true; }
                }
            }
        }
        ++it;
    }
    const Suit* ls = localSuit >= 0 ? &kSuits[localSuit] : nullptr;
    float vm[4] = {ls ? ls->under : 1, ls ? ls->surf : 1, ls ? ls->drag : 1, ls ? ls->drag : 1};
    const bool diving = mineIdx >= 0 && dv.eff > 0.01;
    if (diving) vm[2] = vm[3] = (float)dv.drag;
    for (int k = 0; k < 4; k++) if (gVert[k]) field(gVert[k], vert[k], vm[k], ls != nullptr || (diving && k > 1));
    if (gRecover && !(ls && ls->depth && ls->refill > 0)) field(gRecover, recS, 1, false);   // the game's 5 s back
    if (airDirty && GetTickCount() - airSaved > 5000) airSave();
}

static DWORD WINAPI run(LPVOID) {
    if (!api->wait_engine(INFINITE)) return 0;
    uintptr_t cMove = 0;
    for (;;) {
        if (api->stopping()) return 0;
        cChar = api->find_object("Class", "MTCharacter", "/Script/MotorTown");
        cMove = api->find_object("Class", "MTCharacterMovementComponent", "/Script/MotorTown");
        if (cChar && cMove && api->game_thread_ready()) break;
        Sleep(2000);
    }
    uintptr_t cAChar = api->find_object("Class", "Character", "/Script/Engine");
    uintptr_t cCMC = api->find_object("Class", "CharacterMovementComponent", "/Script/Engine");
    uintptr_t cSkin = api->find_object("Class", "SkinnedMeshComponent", "/Script/Engine");
    uintptr_t sSwim = api->find_object("ScriptStruct", "MTSwimmingSettings", "/Script/MotorTown");
    uintptr_t sEntry = api->find_object("ScriptStruct", "MTCharacterCustomizationSlotEntry", "/Script/MotorTown");
    uintptr_t sParts = api->find_object("ScriptStruct", "MTCharacterCustomizationParts", "/Script/MotorTown");
    oMove = off(cAChar, "CharacterMovement"); oMesh = off(cAChar, "Mesh");
    oRoot = off(api->find_object("Class", "Actor", "/Script/Engine"), "RootComponent");
    oRelLoc = off(api->find_object("Class", "SceneComponent", "/Script/Engine"), "RelativeLocation");
    if (oRelLoc < 0) oRoot = -1;   // no depth then: tank suits drain as at the surface
    // UE 5.5: SkeletalMeshAsset is USkeletalMeshComponent's; the skinned base only has SkinnedAsset (same object). The
    // 18:50 log read 'asset +ffffffff': it was looked up on the base, so the mesh test never ran.
    if (uintptr_t cSkel = api->find_object("Class", "SkeletalMeshComponent", "/Script/Engine")) oSkAsset = off(cSkel, "SkeletalMeshAsset");
    if (oSkAsset < 0 && cSkin) oSkAsset = off(cSkin, "SkinnedAsset");
    oCtrl = off(api->find_object("Class", "Pawn", "/Script/Engine"), "Controller");
    oParts = off(cChar, "Net_CustomizationParts");
    oSlotsArr = sParts ? off(sParts, "Slots") : -1;
    oEntKey = sEntry ? off(sEntry, "PartKey") : -1;
    entSize = sEntry ? get<int>(sEntry + L().struct_child_props + 8) : 0;   // PropertiesSize follows ChildProperties
    oSwim = off(cMove, "SwimmingSettings");
    oSwimSpeed = sSwim && oSwim >= 0 ? off(sSwim, "Speed") : -1;
    oSwimAccel = sSwim && oSwim >= 0 ? off(sSwim, "Acceleration") : -1;
    oMaxSwim = off(cCMC, "MaxSwimSpeed"); oWalk = off(cCMC, "MaxWalkSpeed"); oHeavyWalk = off(cMove, "MaxWalkSpeedWithHeavyObject");
    // the oxygen field and the breath cvars, from the code that resets it (see the header)
    auto hit = find_sig("83 3D ?? ?? ?? ?? 00 48 8B D9 0F 29 74 24 40 0F 28 F1 75 ?? C7 81 ?? ?? ?? ?? 00 00 80 3F");
    float hold = 0, rec = 0, spr = 0;
    if (hit.size() == 1) {
        oOxy = get<int>(hit[0] + 22);
        uintptr_t enabled = hit[0] + 7 + get<int>(hit[0] + 2);
        hold = get<float>(enabled + 4); rec = get<float>(enabled + 8); spr = get<float>(enabled + 12);
        if (rec > 0 && rec < 600) gRecover = enabled + 8;   // the refill reads exactly this (exe+0x5a87bc1)
        if (oOxy < 0x100 || oOxy > 0x4000) oOxy = -1;
    }
    // the vertical swim globals, from MT's PhysSwimming override (see the header): two movss loads of the buoyancies, then
    // the quadratic and linear drag loads further on
    auto va = find_sig("80 BB ?? ?? 00 00 00 8B 83 ?? ?? 00 00 F3 0F 11 83 ?? ?? 00 00 89 83 ?? ?? 00 00 74 ?? 80 BB ?? ?? 00 00 00 75 ?? F3 0F 10 05 ?? ?? ?? ?? EB ?? F3 0F 10 05");
    auto vb = find_sig("F3 0F 10 0D ?? ?? ?? ?? F3 0F 5F C8 F3 44 0F 10 2D ?? ?? ?? ?? F3 44 0F 5F E8");
    if (va.size() == 1 && vb.size() == 1) {
        gVert[0] = va[0] + 0x2e + get<int>(va[0] + 0x2a);   // mh.swimmingUnderwaterBuoyancy
        gVert[1] = va[0] + 0x38 + get<int>(va[0] + 0x34);   // mh.swimmingSurfaceBuoyancy
        gVert[2] = vb[0] + 0x15 + get<int>(vb[0] + 0x11);   // mh.swimmingVerticalLinearDrag
        gVert[3] = vb[0] + 0x08 + get<int>(vb[0] + 0x04);   // mh.swimmingVerticalQuadraticDrag
        float u = get<float>(gVert[0]), sb = get<float>(gVert[1]), ld = get<float>(gVert[2]), qd = get<float>(gVert[3]);
        if (!(u > 0 && u < 10 && sb > 0 && sb < 20 && ld >= 0 && ld < 100 && qd >= 0 && qd < 1)) memset(gVert, 0, sizeof gVert);
        MT_LOG("suits: vertical swim %s (underwater buoyancy %.2f, surface %.2f, drag %.2f + %.3f v)", gVert[0] ? "on" : "OFF (values look wrong)",
               u, sb, ld, qd);
    } else MT_LOG("suits: vertical swim OFF (%d/%d signature matches: the game's swim code changed)", (int)va.size(), (int)vb.size());
    fLocal = api->find_object("Function", "IsLocallyControlled", "Pawn");
    oPCM = off(api->find_object("Class", "PlayerController", "/Script/Engine"), "PlayerCameraManager");
    fCamLoc = api->find_object("Function", "GetCameraLocation", "PlayerCameraManager");
    if (fCamLoc && off(fCamLoc, "ReturnValue") < 0) fCamLoc = 0;
    MT_LOG("suits: first-person lamp hiding %s", oPCM >= 0 && fCamLoc ? "on" : "OFF (camera manager not found)");
    oPS = off(api->find_object("Class", "Pawn", "/Script/Engine"), "PlayerState");
    oPSName = off(api->find_object("Class", "PlayerState", "/Script/Engine"), "PlayerNamePrivate");
    airLoad();
    MT_LOG("suits: tank refill %s; tank air kept in plugins\\suits_air.txt (%d entr%s, name field %s)",
           gRecover ? "through mh.characterBreathRecoverSeconds" : "by the 20 Hz clamp (recover cvar not found)", (int)air.size(),
           air.size() == 1 ? "y" : "ies", oPS >= 0 && oPSName >= 0 ? "ok" : "MISSING: one tank per tier");
    // fin kick
    oMode = off(cCMC, "MovementMode"); oVel = off(api->find_object("Class", "MovementComponent", "/Script/Engine"), "Velocity");
    if (uintptr_t cAI = api->find_object("Class", "MTAnimInstance", "/Script/MotorTown")) oDownedWater = off(cAI, "bIsDownedInWater");
    sysCDO = api->find_object("KismetSystemLibrary", "Default__KismetSystemLibrary", "/Script/Engine");
    fPath = api->find_object("Function", "MakeSoftObjectPath", "KismetSystemLibrary");
    fRef = api->find_object("Function", "Conv_SoftObjPathToSoftObjRef", "KismetSystemLibrary");
    fLoad = api->find_object("Function", "LoadAsset_Blocking", "KismetSystemLibrary");
    fGetAnim = api->find_object("Function", "GetAnimInstance", "SkeletalMeshComponent");
    fMPlay = api->find_object("Function", "Montage_Play", "AnimInstance");
    fMStop = api->find_object("Function", "Montage_Stop", "AnimInstance");
    fMIsPlaying = api->find_object("Function", "Montage_IsPlaying", "AnimInstance");
    fMRate = api->find_object("Function", "Montage_SetPlayRate", "AnimInstance");
    fMNext = api->find_object("Function", "Montage_SetNextSection", "AnimInstance");
    fMPos = api->find_object("Function", "Montage_GetPosition", "AnimInstance"); if (fMPos && (off(fMPos, "Montage") < 0 || off(fMPos, "ReturnValue") < 0)) fMPos = 0;
    oAcc = off(cCMC, "Acceleration"); if (!diveCheck()) MT_LOG("SELF-CHECK FAILED: suits dive");
    if (!fMPlay || !fMStop || !fMIsPlaying || off(fMPlay, "MontageToPlay") < 0 || off(fMPlay, "InPlayRate") < 0 ||
        off(fMStop, "InBlendOutTime") < 0 || off(fMStop, "Montage") < 0 || off(fMIsPlaying, "Montage") < 0 || !fGetAnim) fGetAnim = 0;
    if (fMRate && (off(fMRate, "Montage") < 0 || off(fMRate, "NewPlayRate") < 0)) fMRate = 0;
    if (fMNext && (off(fMNext, "SectionNameToChange") < 0 || off(fMNext, "NextSection") < 0 || off(fMNext, "Montage") < 0)) fMNext = 0;
    if (!fGetAnim && kKick) MT_LOG("suits: fin kick OFF (montage functions not found)");
    // head lamp
    cSpot = api->find_object("Class", "SpotLightComponent", "/Script/Engine");
    fAddComp = api->find_object("Function", "AddComponentByClass", "Actor");
    fFinishComp = api->find_object("Function", "FinishAddComponent", "Actor");
    fAttach = api->find_object("Function", "K2_AttachToComponent", "SceneComponent");
    fSetVis = api->find_object("Function", "SetVisibility", "SceneComponent");
    fLIntensity = api->find_object("Function", "SetIntensity", "LightComponent");
    fLUnits = api->find_object("Function", "SetIntensityUnits", "LocalLightComponent");
    auto fnIn = [](const char* n, std::initializer_list<const char*> cls) { for (auto c : cls) if (uintptr_t f = api->find_object("Function", n, c)) return f; return (uintptr_t)0; };
    // 25 Dec: on 0.7.21 these live on LocalLightComponent / LightComponentBase (the 02:19 log: "reach n, shadows n")
    fLReach = fnIn("SetAttenuationRadius", {"LocalLightComponent", "PointLightComponent"});
    fLVolScatter = fnIn("SetVolumetricScatteringIntensity", {"LightComponent", "LightComponentBase"});
    fLVolShadow = fnIn("SetCastVolumetricShadow", {"LightComponent", "LightComponentBase"});
    fLInner = api->find_object("Function", "SetInnerConeAngle", "SpotLightComponent");
    fLOuter = api->find_object("Function", "SetOuterConeAngle", "SpotLightComponent");
    fLColor = api->find_object("Function", "SetLightColor", "LightComponent");
    fLShadows = fnIn("SetCastShadows", {"LightComponent", "LightComponentBase"});
    fBoneName = api->find_object("Function", "GetBoneName", "SkinnedMeshComponent");
    fNumBones = api->find_object("Function", "GetNumBones", "SkinnedMeshComponent");
    if (fBoneName && (off(fBoneName, "BoneIndex") < 0 || off(fBoneName, "ReturnValue") < 0)) fBoneName = 0;
    if (fNumBones && off(fNumBones, "ReturnValue") < 0) fNumBones = 0;
    if (!fBoneName) { cSpot = 0; MT_LOG("suits: head lamp OFF -- SkinnedMeshComponent.GetBoneName not found"); }
    cSMC = api->find_object("Class", "StaticMeshComponent", "/Script/Engine");
    fSetMob = api->find_object("Function", "SetMobility", "SceneComponent");
    fSetSM = api->find_object("Function", "SetStaticMesh", "StaticMeshComponent");
    fSetMat = api->find_object("Function", "SetMaterial", "PrimitiveComponent");
    fSetColl = api->find_object("Function", "SetCollisionEnabled", "PrimitiveComponent");
    fSetCastShadow = api->find_object("Function", "SetCastShadow", "PrimitiveComponent");
    fSetCull = api->find_object("Function", "SetCullDistance", "PrimitiveComponent");
    if (fSetMat && (off(fSetMat, "ElementIndex") < 0 || off(fSetMat, "Material") < 0)) fSetMat = 0;
    MT_LOG("suits: head lamp model %s", cSMC && fSetSM ? "ready" : "OFF (StaticMeshComponent / SetStaticMesh not found)");
    // 25 Dec (in game: "head lamp OFF (engine functions not found)"): the "head" FName was asked for here, before any character
    // had loaded its skeleton, so it was not in the name pool yet. It is now looked up when a lamp is made. Name what is missing.
    std::string miss;
    for (auto [v, n] : {std::pair{cSpot, "SpotLightComponent"}, {fAddComp, "AddComponentByClass"}, {fFinishComp, "FinishAddComponent"},
                        {fAttach, "K2_AttachToComponent"}, {fSetVis, "SetVisibility"}, {fLIntensity, "SetIntensity"}})
        if (!v) miss += std::string(" ") + n;
    if (fAttach && off(fAttach, "SocketName") < 0) miss += " K2_AttachToComponent.SocketName";
    if (!miss.empty()) cSpot = 0;
    MT_LOG("suits: head lamp %s (%.0f cd, %.0f m, cone %.0f deg, key %s0x%02X '%c'; optional: units %s, reach %s, cone %s/%s, colour %s, shadows %s, volumetric %s/%s)",
           cSpot ? "ready" : ("OFF, missing:" + miss).c_str(), kLampCd, kLampReach / 100, kLampCone, kLampAlt ? "Alt+" : "", kLampKey,
           (char)kLampKey, fLUnits ? "y" : "n", fLReach ? "y" : "n", fLInner ? "y" : "n", fLOuter ? "y" : "n", fLColor ? "y" : "n", fLShadows ? "y" : "n", fLVolScatter ? "y" : "n", fLVolShadow ? "y" : "n");
    if (oMove < 0 || (oMesh < 0 && oParts < 0)) { MT_LOG("suits: FAILED, character offsets not found -- off"); return 0; }
    MT_LOG("suits ready: oxygen %s (+%x; breath hold %.0f s, recover %.0f s, fast-swim x%.2f), swim +%x/+%x max +%x, walk +%x heavy +%x, "
           "mesh +%x asset +%x, slots +%x/+%x (entry %d, key +%x)",
           oOxy >= 0 ? "on" : "OFF (the game's code changed)", oOxy, hold, rec, spr, oSwimSpeed >= 0 ? oSwim + oSwimSpeed : -1,
           oSwimAccel >= 0 ? oSwim + oSwimAccel : -1, oMaxSwim, oWalk, oHeavyWalk, oMesh, oSkAsset, oParts, oSlotsArr, entSize, oEntKey);
    for (auto& s : kSuits)
        MT_LOG("suits: %s swim x%.2f accel x%.2f oxygen x%.0f (%.0f s at the surface%s) walk x%.2f, vertical drag x%.2f buoyancy surface x%.2f under x%.2f",
               s.tier, s.swim, s.accel, s.oxygen, s.oxygen * hold, s.depth ? ", / (1 + depth/10 m) below" : ", any depth", s.walk,
               s.drag, s.surf, s.under);
    DWORD lastScan = 0;
    for (;;) {
        if (api->stopping()) return 0;
        Sleep(50);   // 20 Hz: an oxygen drop between two looks is ~0.2% of a breath
        if (GetTickCount() - lastScan > 2000) {   // the object table walk, off the game thread
            lastScan = GetTickCount();
            std::vector<uintptr_t> f;
            for (int i = 0, n = api->num_objects(); i < n; i++) {
                uintptr_t ob = api->object(i);
                if (ob && !isCDO(ob) && api->is_a(classOf(ob), cChar)) f.push_back(ob);
            }
            AcquireSRWLockExclusive(&lock); found.swap(f); ReleaseSRWLockExclusive(&lock);
        }
        api->run_on_game_thread(tick, nullptr);
    }
}

inline int SuitsInit(const MtApi* a) {
    if (!attach(a)) return 1;
    if (iniDisabled(INI)) return 0;
    for (auto& s : kSuits) {
        s.swim = (float)iniNum(INI, s.section, L"SwimSpeed", s.swim);
        s.accel = (float)iniNum(INI, s.section, L"SwimAcceleration", s.accel);
        s.oxygen = (float)iniNum(INI, s.section, L"Oxygen", s.oxygen);
        s.walk = (float)iniNum(INI, s.section, L"WalkSpeed", s.walk);
        s.drag = (float)iniNum(INI, s.section, L"DiveDrag", s.drag);
        s.surf = (float)iniNum(INI, s.section, L"SurfaceBuoyancy", s.surf);
        s.under = (float)iniNum(INI, s.section, L"UnderwaterBuoyancy", s.under);
        s.refill = (float)iniNum(INI, s.section, L"RefillMinutes", s.refill);
        s.dive = (float)fmin(900, fmax(60, iniNum(INI, s.section, L"DiveSpeed", s.dive)));
        if (s.drag < 0.2f) s.drag = 0.2f;          // drag 0 would let the vertical speed run away
        if (s.surf < 0.5f) s.surf = 0.5f;          // under 1/2.5 the surface buoyancy would sink a surfacing swimmer
        if (s.oxygen < 1) s.oxygen = 1;            // never drowns faster than without the suit
        if (s.walk < 0.2f) s.walk = 0.2f;
    }
    kDiveBare = (float)fmin(900, fmax(60, iniNum(INI, L"General", L"DiveSpeedBare", kDiveBare)));
    kSeaLevel = iniNum(INI, L"General", L"SeaLevel", kSeaLevel);
    kKick = iniInt(INI, L"General", L"FinKick", 1) != 0;
    kLampCd = (float)iniNum(INI, L"Lamp", L"Candela", kLampCd);
    kLampReach = (float)iniNum(INI, L"Lamp", L"ReachCm", kLampReach);
    kLampCone = (float)iniNum(INI, L"Lamp", L"ConeDeg", kLampCone);
    kLampKey = iniInt(INI, L"Lamp", L"Key", kLampKey);
    kLampAlt = iniInt(INI, L"Lamp", L"Alt", 0) != 0;
    for (auto& s : kSuits) s.lamp = iniInt(INI, s.section, L"HeadLamp", s.lamp);
    std::wstring kp = iniGet(INI, L"General", L"FinKickMontage");
    if (!kp.empty()) kKickPath = kp;
    std::wstring tp = iniGet(INI, L"General", L"FinTreadMontage");
    if (!tp.empty()) kTreadPath = tp;
    CloseHandle(CreateThread(nullptr, 0, run, nullptr, 0, nullptr));
    return 0;
}

// The dive air compressor (deck_ui.hpp, in boats.cpp's namespace, 23 Dec 2026 c): fills the character's oxygen while it
// wears a tank suit. Game thread. 1 filled, 0 not a tank suit (or not seen yet), -1 the oxygen field is unknown.
inline int topUpAir(uintptr_t c) {
    if (oOxy < 0 || !c) return -1;
    auto it = chars.find(c);
    if (it == chars.end() || it->second.suit < 0 || !kSuits[it->second.suit].depth) return 0;
    const float full = 1.f; wr(c + oOxy, &full, 4); it->second.oxy = full; if (it->second.tank >= 0) it->second.tank = full;
    if (!it->second.airKey.empty()) { air[it->second.airKey] = full; airDirty = true; }
    return 1;
}

// The tank suit's air for the deck panel (24 Dec 2026): 0..1, -1 when not a tank suit or the oxygen field is unknown. Game thread.
inline double airOf(uintptr_t c) {
    if (oOxy < 0 || !c) return -1;
    auto it = chars.find(c);
    if (it == chars.end() || it->second.suit < 0 || !kSuits[it->second.suit].depth) return -1;
    return it->second.tank >= 0 ? it->second.tank : get<float>(c + oOxy, -1.f);
}

}  // namespace suits

extern "C" int BT_SuitsTopUpAir(uintptr_t c) { return suits::topUpAir(c); }
// 26 Dec 2026: a tank suit's full refill in seconds (its RefillMinutes), -1 without one: the sub's cabin fills it at that rate.
extern "C" double BT_SuitsRefillSeconds(uintptr_t c) {
    auto it = suits::chars.find(c);
    if (it == suits::chars.end() || it->second.suit < 0 || !suits::kSuits[it->second.suit].depth) return -1;
    return suits::kSuits[it->second.suit].refill > 0 ? suits::kSuits[it->second.suit].refill * 60.0 : 5.0;
}
extern "C" double BT_SuitsAirOf(uintptr_t c) { return suits::airOf(c); }   // C linkage: callable from boats.cpp's namespace
