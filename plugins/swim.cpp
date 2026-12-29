// Swim -- on foot in water you swim instead of walking on the bottom, as plugins\mt_plugin_Swim.dll.
//
// The user, 2026-11-11: boats are sold moored in the water, "make the player float". 2026-11-12: grown into swimming:
// "an animation for swimming, generic on all characters ... dive in or dive out ... something that would cost your
// stamina ... oxygen ... floating up, being dependent on the material of the water".
//   water   any WaterBody: the sea, lakes, rivers (a lake or river only inside its bounds and where it has depth).
//           Salt water floats you higher (FloatDepth) than fresh (FreshFloatDepth); a river's current carries you.
//           At sea you ride the Boats plugin's swell (same formula, same clock), so you bob with the boats.
//   in      deeper than the float line, walking or falling -> the character's movement goes to flying (no gravity);
//           input moves it along the water, the plugin owns the vertical
//   dive    hold Ctrl: down at DiveSpeed. Underwater: Space swims up, no key drifts up (buoyancy, less in fresh water)
//   out     Space at the surface -> a jump of JumpOut cm/s; or walking up a beach puts you back on your feet
//   fix     the character can still stand on a vehicle the game destroyed (a spawn at BoaterTown drops the player off
//           the vehicle it just destroyed). The game reads that base when the movement mode changes -- the crash of
//           12/13 Nov (IndexToObject(-1) in the dumps). The base is cleared before the mode changes, and the game gets
//           a frame of falling first, so it re-sweeps its floor on the way.
//   perf    the surface under the player is asked for when the player moves, not every frame: the query cost the
//           frame 30 ms (the loader's "slow game-thread work" log).
//   oxygen  Oxygen seconds with the head under; refills at the surface. Beeps at 50% / 25% / 10%; at 0 you black out:
//           pulled to the surface and no diving until it is back to 30%. (No health in the game to take from yet.)
//   stamina Shift swims faster (SprintScale) for Stamina seconds, recovering when you don't
//   anim    the montages from qxZap_Swim_P (crawl moving, tread still, dive under), played on the character's own anim
//           blueprint through the emote slot, so it works on every character. No pak: you glide upright as before.
//
// Settings: plugins\swim.ini, [General] Disabled; [Swim] FloatDepth (60 cm: capsule centre under a salt surface),
// FreshFloatDepth (72), Speed (300 cm/s), SprintScale (1.6), Stamina (20 s), JumpOut (900), DiveSpeed (220),
// RiseSpeed (260), Drift (60 cm/s up when idle under salt water; fresh 2/3 of it), Oxygen (60 s), Swell (90 cm, only when the ocean has no wave list; otherwise the game's own waves, as Boats),
// DiveKey (17 = Ctrl, a Windows virtual-key code), CrawlMontage / TreadMontage / DiveMontage / DiveInMontage /
// SurfaceMontage / ClimbOutMontage / DuckDiveMontage / HoverMontage / TurnLeftMontage / TurnRightMontage (object paths).
//   states  surface: tread (still) / crawl (moving); Ctrl at the surface: duck-dive; under: stroke, hover (still),
//           turn left/right (a lean, from 45 deg/s of yaw); back at the surface: surfacing, then tread.
//   others  nothing is sent. The game already replicates a swimmer's position and Flying mode (the server takes both
//           from the client), so each machine with the plugin and the pak plays crawl / tread / dive on the other
//           players itself (animateOthers). MTCharacter.EmoteMontage is NOT replicated: nothing to route through it.
//   torch   2026-11-22, the user: "so that way the flashlight is always pointing forward". The game aims a held flashlight
//           after DefaultSlot (AnimBP_MTCharacter, "Hand IK"): right arm, forearm, then Hand_R's -Z (the beam: socket
//           Hand_R_Hold, pitch -90) at the point the camera looks at, the hand clamped to 50 deg. From a crawl's arm that
//           clamp left the beam 25-114 deg to the LEFT. So with a flashlight the <name>_Torch montages play (right arm
//           held out ahead) and aimTorch moves the IK's target to the swimmer's heading and pitch, with no clamp.
// shortcut: others get the three loops only (no one-shots, no turn lean), and see nothing without plugin and pak;
// send the state through an RPC if that has to change.
// shortcut: feedback is beeps; an oxygen/stamina bar needs a HUD widget.

#include <cmath>
#include <vector>
#include <mutex>
#include <set>
#include "../include/mt_plugin.hpp"
#include "../include/typing.hpp"   // keys rest while the player types in the chat
#include "soft_load.hpp"
#include "nan_guard.hpp"
#include "sea_waves.hpp"

// The swim half of the Sea plugin (2026-11-15: the user asked for Swim and Boats in one DLL -- one sea state,
// one scan, one place to fix a bug in). Its own namespace, so the two halves can share a DLL.
namespace swim {

using namespace mt;

static const wchar_t* INI = L"swim.ini";
struct Vec { double x, y, z; };
struct FStr { const wchar_t* data; int num, max; };
enum : uint8_t { MOVE_Walking = 1, MOVE_Falling = 3, MOVE_Swimming = 4, MOVE_Flying = 5 };
// 0.7.21: the game swims by itself (MTCharacterMovementComponent.SwimmingSettings + its own physics volume, oxygen, anims).
// [Swim] Native (1): with the game's swim present this part no longer takes the character over in open water; it keeps
// the swallow's gut (neutral buoyancy, currents, escape keys) and the swimmer's wake on the drawn sea.
static bool kNative = true, gameSwims = false, kDryHullWalk = false, kGutNative = true;   // polish: [Swim] GutNative
static volatile LONG nativeNow;   // the local character is in the game's own Swimming mode (for the swallow's trigger)

static uintptr_t cChar, cBody, cOcean, cRiver, fPawn, gameplayCDO, systemCDO, fLoc, fBodyComp, fSurface, fSetMode, fBounds, fMesh,
    fAnimInst, fPlay, fStop, fIsPlaying, fPath, fRef, fLoad, fSetBase;
static uintptr_t nSpray, fSpawnNiagara, niagaraCDO;
static int oNiLoc = -1, oNiRot = -1, oNiScale = -1, oNiDestroy = -1, oNiActive = -1, oNiPool = -1, oNiPreCull = -1;
static int oNiCtx = -1, oNiSys = -1, oNiRet = -1;
static double lastSpray, sprayCount, sprayCost;
static int oAccel = -1;   // seethru5: CharacterMovement Acceleration (the movement input; -1 = not reflected, WASD keys used)
static int oCMC = -1, oMode = -1, oVel = -1, oFly = -1, oSurfOut = -1, oSurfIncl = -1, oSurfVel = -1, oSurfDepth = -1, oCharMesh = -1,
    oMoveBase = -1, oPlayRet = -1, oCap = -1;
static double kDepth, kFresh, kSpeed, kSprint, kStamina, kJump, kDive, kRise, kDrift, kOxygen, kSwell, kLean, kSprayEvery;
static double floatDepth = 0;  // how far under the surface the capsule's centre sits: measured off the body
static int kDiveKey;
static volatile LONG queued, jump, keys;  // keys: 1 dive, 2 up (Space held), 4 sprint
static bool ours, saidBase;
static float flyWas;
static int oFallDist = -1;

// One water body. The surface answer is kept: the game's own query is not cheap (it cost the frame 30 ms in the loader
// log), the sea's level never changes (the waves are added from the game's own wave list) and a lake's does not either.
struct Water {
    uintptr_t o; int idx; bool sea, river; Vec lo, hi;
    uintptr_t comp;       // its WaterBodyComponent, asked once
    double z = 0, depth = 0, at = -1e9;  // the surface here, and when it was read
    Vec flow{}; bool bounds = false, ok = false;  // ok: the query answered
};
static std::vector<Water> waters;  // game thread only
static volatile LONG haveWater;

static double clampd(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }
static double nowS() { LARGE_INTEGER c, f; QueryPerformanceCounter(&c); QueryPerformanceFrequency(&f); return (double)c.QuadPart / f.QuadPart; }

// ---- is that object still there? ----
// The game destroys a vehicle and the character's movement base keeps pointing at it (a spawn at BoaterTown drops the
// player off the vehicle it just destroyed). The pointer still looks fine -- the object is dead but not collected yet --
// and the game reads it and makes a weak pointer of an index of -1: the crash of 12/13 Nov (IndexToObject(-1) in the
// dumps, 1-3 s after Swim switched the movement mode). The loader keeps the object array up to date: a destroyed
// object reads back as 0, so this asks the array and not the pointer.
static bool alive(uintptr_t o) {
    if (!o) return false;
    int i = get<int>(o + L().obj_index, -1);
    if (i < 0) return false;  // a destroyed object has no index any more
    return api->object(i) == o && !(get<uint32_t>(o + L().obj_flags) & 0x40000000u);   // nor garbage awaiting GC (RF_MirroredGarbage)
}

// ---- the same object as before? ----
// 2026-11-19, the user: "the game eventually crashes because of the plugin -- a null reference, probably because the
// character is re-initialised once in a while on some actions". The plugin used to keep raw pointers across frames
// (the last pawn, its movement component, its mesh) and write into them after alive(), which only asks whether *an*
// object sits at that address. UE reuses freed addresses, so a recycled one passed, and the plugin then wrote fly speed,
// a movement mode or a rotation into whatever lived there now. A Ref remembers the index AND the class, and nothing is
// written through one that does not still match both.
struct Ref { int idx = -1; uintptr_t o = 0, cls = 0; };
static Ref refOf(uintptr_t o) { return o ? Ref{get<int>(o + L().obj_index, -1), o, classOf(o)} : Ref{}; }
static bool same(const Ref& r) {
    return r.o && r.idx >= 0 && api->object(r.idx) == r.o && get<int>(r.o + L().obj_index, -1) == r.idx && classOf(r.o) == r.cls
           && !(get<uint32_t>(r.o + L().obj_flags) & 0x40000000u);
}

// Is the game holding this character? Sitting in a seat (a passenger seat keeps the character as the pawn), carried by
// another character, on a ladder, or attached to anything: the game owns its movement then, and a swim takeover -- or a
// plugin still writing a flying velocity every frame -- fights the seat code for the same component. The fields are
// optional: one that is not found counts as "not held".
static int oNetSeat = -1, oCarrier = -1, oLadder = -1, oAttachParent = -1;
static bool held(uintptr_t ch, uintptr_t cmc, const char** why) {
    if (oNetSeat >= 0 && get<uintptr_t>(ch + oNetSeat)) { *why = "seated"; return true; }
    if (oCarrier >= 0 && get<uintptr_t>(ch + oCarrier)) { *why = "carried"; return true; }
    if (oLadder >= 0 && get<int>(cmc + oLadder + 4)) { *why = "on a ladder"; return true; }  // FWeakObjectPtr: a serial is set
    uintptr_t cap = oCap >= 0 ? get<uintptr_t>(ch + oCap) : 0;
    if (cap && oAttachParent >= 0 && get<uintptr_t>(cap + oAttachParent)) { *why = "attached"; return true; }
    return false;
}

// Clear a movement base that points at a destroyed object, and let the game redo its based movement.
static void clearDeadBase(uintptr_t cmc) {
    if (oMoveBase < 0) return;
    uintptr_t base = get<uintptr_t>(cmc + oMoveBase);
    if (!base || alive(base)) return;
    MT_LOG("swim: the movement base is a destroyed object (%s, index %d) -- clearing it", objName(base).c_str(),
           get<int>(base + L().obj_index, -1));
    if (fSetBase) {
        struct { uintptr_t b; bool force; } q = {0, true};
        api->process_event(cmc, fSetBase, &q);
    } else {
        // The game has no SetBase to call (2026-11-14: it is not a function in this build), so the pointer is cleared
        // directly. The game re-finds the floor on the falling frame that follows.
        uintptr_t none = 0;
        wr(cmc + oMoveBase, &none, sizeof none);
    }
}

// The body leans with the water (2026-11-14: "it floats ok, but is not synced with the waves"). The swimmer went up
// and down with the swell but never leaned, so it did not read as part of the sea. The mesh is tilted -- the capsule
// stays upright, so the movement and the camera are untouched -- and the angle comes from the wave's slope in the
// character's own frame. A hull does the same thing, in the Boats plugin.
static int oMeshRot = -1, oCapRot = -1;
static int kTrace = 0;
static int kAnim = 1;
// What the plugin is about to do, said out loud every frame. The crash of 16 Nov 17:47 and of 17 Nov 20:44 is in
// the game's own code, with no plugin frame on the stack -- so the only way to know which of our writes caused it
// is to have said which one it was. Off by default; plugins\swim.ini [Swim] Trace=1 turns it on.
#define TRACE(what) do { if (kTrace) MT_LOG("swim trace: %s", what); } while (0)
static double meshBase[3] = {0, 0, 0}, tiltPitch, tiltRoll;
static Ref meshRef;  // the mesh meshBase was read from: the rotation goes back to that mesh and no other
static Ref lastPawn, swimCmc;  // the pawn seen last frame; the movement component the swim took over
static double leftAt = -1e9;   // when the swim last ended by a jump or a walk out
static bool rotOk = true;

static void readRot(uintptr_t obj, int at, double* v) {
    v[0] = v[1] = v[2] = 0;
    if (!obj || at < 0) return;
    for (int i = 0; i < 3; i++) v[i] = get<double>(obj + at + 8 * i);
    // FRotator is three doubles (Pitch, Yaw, Roll). If the game kept it as floats, this reads nonsense -- and a
    // nonsense tilt would turn the character on its side, so it is checked once.
    if (rotOk && (v[0] > 400 || v[0] < -400 || v[1] > 400 || v[1] < -400 || v[2] > 400 || v[2] < -400)) {
        rotOk = false;
        MT_LOG("swim: the rotation is not a double -- the body will not lean with the water");
    }
}
static void writeRot(uintptr_t obj, int at, const double* v) {
    if (!obj || at < 0) return;
    for (int i = 0; i < 3; i++) wr(obj + at + 8 * i, &v[i], 8);
}

// put the body straight again, whatever way the swim ended
static void restoreLean() {
    if (same(meshRef)) writeRot(meshRef.o, oMeshRot, meshBase);
    meshRef = {};
    tiltPitch = tiltRoll = 0;
}

// How deep the water sits on the body (2026-11-14: "character floating on top, not floating in the water"). The float
// line is a height on the *body* -- a chest deep -- measured off the character's own mesh, so a short character and a
// tall one both sit right. The old fixed 60 cm under the surface was right for one body only.
static int oBOrg = -1, oBExt = -1;
static double kWaterLine = 0.72;  // where the water sits, as a fraction of the body from the feet (the chest)
// waves3 (the user: hips too high, wants the head up and the legs angled down into the water): [Swim] BodyPitch, degrees
// the body is turned head-up while swimming at the surface (not under it), on top of any Lean. The character mesh is
// yawed -90 inside its capsule, so head-up is its ROLL; a mesh that is not yawed takes it as pitch. 0 = off.
static double kBodyPitch = 0;
// r4 (1 Dec 2026, after three guessed axes): the head-up pose is MEASURED. While swimming at the surface the plugin reads
// the world height of the head and the pelvis (GetSocketLocation on the character mesh) and finds, by trying, which
// rotation axis of the mesh lifts the head over the pelvis: a baseline, then +12 deg on pitch, then +12 deg on roll, 0.4 s
// each; the axis that changes head-minus-pelvis the most wins, with its sign. Then a controller eases the angle on that
// axis until the head sits [Swim] HeadRise cm (30) over the pelvis, within -10..45 deg. And the float depth is nudged
// so the chest (spine_03) sits [Swim] ChestAbove cm (5) over the water, within +-40 cm of the measured float line.
// HeadRise=0 turns the controller off (BodyPitch, the old fixed angle, then applies as before); ChestAbove=-999 leaves
// the float depth alone. A log line every 3 s: the axis, the angle, the head, pelvis, chest and water heights.
// If no axis moves the head over the pelvis (the crawl animation itself is flat), that is said once and nothing turns.
static double kHeadRise = 30, kChestAbove = 5;
static bool kSurfacePin = true;   // seethru (18 Dec 2026): the swimmer held on the float line at the surface
// seethru2 (18 Dec 2026): the surface follow's own smooth state (pinZ/pinV, critically damped toward the float line), and
// the entry plunge: entryVz (cm/s, < 0 while going down) braked by entryDecel to a stop at a shallow dip, then entryRise
// floats the swimmer up on a spring until the surface follow takes over.
static bool pinOn; static double pinZ, pinV;
static double entryVz, entryDecel; static bool entryRise;
static uint32_t nHead, nPelvis, nChest;     // the bones' names, looked up on the swim thread (resolveExtra)
static int poseAxis = -1, poseSign = 1;     // -1 not found yet, -2 none moves it; 0 pitch, 2 roll
static int posePhase;                       // the axis test: 0 baseline, 1 pitch, 2 roll
static double posePhaseAt, poseBase0, poseTestP, poseAngle, poseCtlAt, poseSaidAt, floatBase;
static uintptr_t poseMesh;
static bool boneZ(uintptr_t mesh, uint32_t name, double& z) {
    static uintptr_t fSock = api->find_object("Function", "GetSocketLocation", "SceneComponent");
    static int pIn = fSock ? off(fSock, "InSocketName") : -1, pRet = fSock ? off(fSock, "ReturnValue") : -1;
    if (!fSock || pIn < 0 || pRet < 0 || !name || !mesh) return false;
    alignas(16) unsigned char q[0x40] = {0};
    struct { uint32_t idx, num; } fn{name, 0};
    memcpy(q + pIn, &fn, 8);
    api->process_event(mesh, fSock, q);
    double v[3]; memcpy(v, q + pRet, 24);
    if (v[0] == 0 && v[1] == 0 && v[2] == 0) return false;
    z = v[2];
    return true;
}
extern "C" void SeaWakeSwimmer(double x, double y, double vx, double vy);   // boats.cpp: the wake ring
extern "C" void SeaWakeSplash(double x, double y, double impact);

// The water line on this body: the capsule's centre has to sit this far under the surface.
static double floatDepthFor(uintptr_t ch, double capZ) {
    if (!ch || !fBounds || oBOrg < 0 || oBExt < 0) {
        MT_LOG("swim: the body's bounds are not available -- the water stays %.0f cm under the surface", kDepth);
        return kDepth;
    }
    unsigned char p[0x60] = {0};
    p[0] = 0;  // bOnlyCollidingComponents = false: the whole body, mesh and all
    api->process_event(ch, fBounds, p);
    double org[3], ext[3];
    memcpy(org, p + oBOrg, 24);
    memcpy(ext, p + oBExt, 24);
    double feet = org[2] - ext[2], head = org[2] + ext[2];
    if (head - feet < 20 || head - feet > 400) {
        MT_LOG("swim: the body's bounds are odd (%.0f..%.0f) -- the water stays %.0f cm under the surface", feet, head, kDepth);
        return kDepth;
    }
    double chest = feet + kWaterLine * (head - feet);
    double d = chest - capZ;
    MT_LOG("swim: the body is %.0f cm tall, the water sits %.0f cm over the feet, so the capsule's centre goes %.0f cm under the surface",
           head - feet, kWaterLine * (head - feet), d);
    return d > 0 ? d : kDepth;
}

// A stage of the tick that took too long: what the loader calls a slow game-thread job.
static void slowStage(const char* what, double ms) {
    if (ms > 4.0) MT_LOG("swim: %s took %.1f ms", what, ms);
}

// the Boats plugin's swell, copied so a swimmer rides the same sea (same waves, same clock: QPC is per machine)
static double swell(double x, double y, double t) {
    if (kSwell <= 0) return 0;
    static const struct { double len, dir, share; } W[4] = {{9000, 0.2, 0.45}, {3200, 0.7, 0.3}, {1300, 1.25, 0.15}, {700, -0.9, 0.1}};
    double z = 0;
    for (auto& w : W) {
        double k = 2 * 3.14159265 / w.len, om = sqrt(980 * k);
        z += w.share * sin(k * (x * cos(w.dir) + y * sin(w.dir)) - om * t);
    }
    return kSwell * z;
}

// vertical speed towards the float line, gently (no bounce at 60 fps)
static double holdSpeed(double z, double target) { return clampd((target - z) * 4.0, -400, 400); }

// what the swimmer does this frame, given where they are; pure so the demo can check it.
// ride is the water's own motion here (cm/s): it goes into the velocity, so the swimmer rides the wave exactly the
// way a hull does, instead of chasing the surface and lagging it by tens of centimetres (2026-11-14).
struct Step { double vz; bool blackout; };
static Step vertical(double z, double line, bool dive, bool up, bool blackedOut, bool fresh, double ride) {
    if (blackedOut) return {clampd((line - z) * 4.0, 0, 400) + ride, true};
    if (dive) return {-kDive + ride, false};
    if (z > line - 30) return {holdSpeed(z, line) + ride, false};  // at the surface
    if (up) return {kRise + ride, false};
    return {kDrift * (fresh ? 2.0 / 3 : 1) + ride, false};
}

static void setMode(uintptr_t cmc, uint8_t m) {
    struct { uint8_t mode, custom; } p = {m, 0};
    api->process_event(cmc, fSetMode, &p);
}

static uintptr_t loadAsset(const std::wstring& path) {
    if (softload::gone(path)) return 0;
    if (!fPath || !fRef || !fLoad) return 0;
    unsigned char a[0x80] = {0}, b[0x80] = {0}, c[0x80] = {0};
    FStr s{path.c_str(), (int)path.size() + 1, (int)path.size() + 1};
    int in = off(fRef, "SoftObjectPath"), load = off(fLoad, "Asset"), got = off(fLoad, "ReturnValue");
    memcpy(a + off(fPath, "PathString"), &s, sizeof s);
    api->process_event(systemCDO, fPath, a);
    memcpy(b + in, a + off(fPath, "ReturnValue"), off(fRef, "ReturnValue") - in);
    api->process_event(systemCDO, fRef, b);
    memcpy(c + load, b + off(fRef, "ReturnValue"), got - load);
    api->process_event(systemCDO, fLoad, c);
    uintptr_t out = 0;
    memcpy(&out, c + got, 8);
    if (!out || kept(out)) return out;
    // 16-20 Nov: the montages were cached unkept, a GC purged them and one was played: the engine crashed on it in
    // UAnimInstance::UpdateMontageEvaluationData (stack hash E2C52A6B). Not kept = not used.
    static bool said;
    if (!said) { said = true; MT_LOG("swim: the loader cannot keep assets (api v%u: needs v%d and 'keep() on' in its log) -- no montage or spray is used", api->version, MT_KEEP_ROOTS_VERSION); }
    return 0;
}

// ---- animation: one montage at a time on the character's own anim instance ----
// 2026-11-19: + the underwater set (DuckDive, Hover, TurnL/R), shipped in the same pak. A pak without them falls back to the
// old set (fallbackOf), so this DLL works with the 12 Nov pak too.
enum Anim { A_None, A_Crawl, A_Tread, A_Dive, A_DiveIn, A_Surface, A_ClimbOut, A_DuckDive, A_Hover, A_TurnL, A_TurnR, A_N,
            A_ALL = 2 * A_N };  // A_N + x = x with the flashlight arm
static const double kOneShot[A_N] = {0, 0, 0, 0, 1.0, 0.8, 0.8, 1.0, 0, 0, 0};  // seconds a one-shot runs before the loops take over again
static double oneShotEnd;
static uintptr_t montage[A_ALL];
static int montageIdx[A_ALL];
static bool montagesTried;
static Anim playing = A_None;
// 29 Nov 2026: one asset per call (the 20 synchronous loads in one go were a 392 ms game-thread job at world load,
// Loader 18:56:52). The swim thread asks for the next one every ~100 ms once a world has water; loadMontages() still
// takes the rest at once when a swim starts before they are all in.
static int loadStep = 0, loadGot = 0, loadArm = 0;
static volatile bool montagesWanted;
static bool loadMontageStep() {   // true: all tried
    if (montagesTried) return true;
    // The animation is off: the montages are not loaded at all, so the game's animation system is never touched.
    if (!kAnim) { MT_LOG("swim: the animation is off (plugins\\swim.ini [Swim] Animation=0): no montage is loaded or played"); montagesTried = true; return true; }
    static const wchar_t* keyN[A_N] = {nullptr, L"CrawlMontage", L"TreadMontage", L"DiveMontage", L"DiveInMontage", L"SurfaceMontage", L"ClimbOutMontage",
                                L"DuckDiveMontage", L"HoverMontage", L"TurnLeftMontage", L"TurnRightMontage"};
    static const wchar_t* def[A_N] = {nullptr, L"/Game/Swim/Anims/Swim_Crawl_Montage.Swim_Crawl_Montage",
                               L"/Game/Swim/Anims/Swim_Tread_Montage.Swim_Tread_Montage", L"/Game/Swim/Anims/Swim_Dive_Montage.Swim_Dive_Montage",
                               L"/Game/Swim/Anims/Swim_DiveIn_Montage.Swim_DiveIn_Montage", L"/Game/Swim/Anims/Swim_Surface_Montage.Swim_Surface_Montage",
                               L"/Game/Swim/Anims/Swim_ClimbOut_Montage.Swim_ClimbOut_Montage",
                               L"/Game/Swim/Anims/Swim_DuckDive_Montage.Swim_DuckDive_Montage", L"/Game/Swim/Anims/Swim_Hover_Montage.Swim_Hover_Montage",
                               L"/Game/Swim/Anims/Swim_TurnL_Montage.Swim_TurnL_Montage", L"/Game/Swim/Anims/Swim_TurnR_Montage.Swim_TurnR_Montage"};
    const int a = 1 + loadStep / 2;
    const bool torch = loadStep % 2 != 0;
    loadStep++;
    {
        wchar_t b[512] = {0};
        GetPrivateProfileStringW(L"Swim", keyN[a], def[a], b, 512, (gameDir() + L"plugins\\" + INI).c_str());
        if (!torch) {
            montage[a] = loadAsset(b);
            if (montage[a]) montageIdx[a] = get<int>(montage[a] + L().obj_index, -1);
            loadGot += montage[a] != 0;
        }
        std::wstring t = b;  // .../X_Montage.X_Montage -> .../X_Torch_Montage.X_Torch_Montage
        int named = 0;
        for (size_t at = 0; (at = t.find(L"_Montage", at)) != std::wstring::npos; at += 14, named++) t.replace(at, 8, L"_Torch_Montage");
        if (torch && montage[a] && named) {
            const int ta = A_N + a;
            montage[ta] = loadAsset(t);
            if (montage[ta]) montageIdx[ta] = get<int>(montage[ta] + L().obj_index, -1);
            loadArm += montage[ta] != 0;
        }
    }
    if (1 + loadStep / 2 < A_N) return false;
    montagesTried = true;
    const int got = loadGot, arm = loadArm;
    if (got) MT_LOG("swim animations: %d of %d with the flashlight arm%s", arm, got, arm < got ? " (an older qxZap_Swim_P: the beam is still aimed, the arm strokes)" : "");
    MT_LOG("swim animations: %d of %d loaded%s", got, (int)A_N - 1, got ? "" : " (no qxZap_Swim_P, or they cannot be kept: gliding upright)");
    return true;
}
static void loadMontages() { while (!loadMontageStep()) {} }
static bool montageAlive(Anim a) { return montage[a] && api->object(montageIdx[a]) == montage[a]; }
// the old pak has no underwater set: dive for hover and turns, nothing extra for the duck-dive
static Anim usable(Anim a) {
    if (montageAlive(a)) return a;
    return a == A_Hover || a == A_TurnL || a == A_TurnR ? A_Dive : a;
}
static Anim base(Anim a) { return (Anim)(a % A_N); }
static Anim forHand(Anim a, bool torch) {
    Anim t = (Anim)(base(a) + A_N);
    return torch && montageAlive(t) ? t : base(a);
}
static bool underwaterAnim(Anim v) { Anim a = base(v); return a == A_Dive || a == A_Hover || a == A_TurnL || a == A_TurnR; }

// The skeleton a montage or a mesh belongs to. A montage on a skeleton the character does not have starts all the
// same and shows nothing -- that is a swimming animation that "does not kick in" on some characters (2026-11-14).
static std::string skeletonOf(uintptr_t o) {
    if (!o) return "";
    int at = off(classOf(o), "Skeleton");
    if (at < 0) return "";
    uintptr_t sk = get<uintptr_t>(o + at);
    return sk ? objName(sk) : "";
}
static std::string meshSkeleton(uintptr_t mesh) {
    if (!mesh) return "";
    int at = off(classOf(mesh), "SkinnedAsset");  // SkeletalMeshAsset is not in the cooked game ("miss:" in the loader log)
    if (at < 0) return "";
    uintptr_t asset = get<uintptr_t>(mesh + at);
    return skeletonOf(asset);
}
static uintptr_t animInstance(uintptr_t ch) {
    uintptr_t mesh = oCharMesh >= 0 ? get<uintptr_t>(ch + oCharMesh) : 0, ai = 0;
    // The character can be destroyed under us (a death, a respawn): a call on a dead object is the crash we are here for.
    if (!mesh || !alive(mesh)) return 0;
    if (fAnimInst) api->process_event(mesh, fAnimInst, &ai);
    return alive(ai) ? ai : 0;
}
// Holding a flashlight? By the held item's row name, which every machine has and which still reads when the game drops the
// hand IK (a character small on screen).
// shortcut: a name with "flashlight" in it (the game's three have); read the item row's HandIKType if a modded torch is called otherwise.
static int oHeldKey = -1;
static bool holdsTorch(uintptr_t ch) {
    if (oHeldKey < 0) return false;
    std::string k = fname(ch + oHeldKey);
    for (auto& c : k) c = (char)tolower((unsigned char)c);
    return k.find("flashlight") != std::string::npos;
}

static void stopPlaying(uintptr_t ai) {
    if (playing == A_None || !montageAlive(playing)) return;
    struct { float blend; uintptr_t m; } s = {0.3f, montage[playing]};
    api->process_event(ai, fStop, &s);
}
static void play(uintptr_t ch, Anim a) {
    if (!fPlay || !fStop) return;
    if (!kAnim) { playing = A_None; return; }   // the animation is off: the game's animation system is not ours to touch
    TRACE("the montage");
    uintptr_t ai = animInstance(ch);
    if (!ai) return;
    if (a != A_None) a = forHand(a, holdsTorch(ch));
    // 2026-11-12, "I don't get the floating animation at all times": the game stops a montage (landing, a jump, an
    // emote) without telling us, so ask whether ours still runs instead of trusting what we last started
    if (a == playing && (a == A_None || !fIsPlaying || !montageAlive(a))) return;
    if (a == playing) {
        struct { uintptr_t m; bool ret; } q = {montage[a], false};
        api->process_event(ai, fIsPlaying, &q);
        if (q.ret) return;
        // the game stopped our montage (a landing, a jump, an emote of its own): say so, and start it again
        static double lastStopLog;
        if (nowS() - lastStopLog > 2.0) { lastStopLog = nowS(); MT_LOG("swim: the game stopped the swim montage -- playing it again"); }
    }
    if (a == A_None || !montageAlive(a)) {
        stopPlaying(ai);
        playing = A_None;
        return;
    }
    if (a != playing) stopPlaying(ai);  // stopAll is false below, and a loop that is not stopped never ends
    // stopAll = false: the game's own montages (the seat exit at the harbour) are not ours to kill -- the
    // plugin stops its own where it needs to. Stopping them left the game's animation state half-way, and the
    // game crashed in its own code a second later (2026-11-16 17:47 and 2026-11-17 20:44: the same crash, the
    // same game function, both times right after the swim took over the character).
    struct { uintptr_t m; float rate; uint8_t ret; float start; bool stopAll; float out; } p = {montage[a], 1.0f, 0, 0.0f, false, 0};
    api->process_event(ai, fPlay, &p);
    playing = a;
    // Montage_Play returns the length it started (0 = it did not start: the skeleton does not have it, or the slot is
    // busy). Say so once, or the swim looks like it has no animation at all.
    if (oPlayRet >= 0) {
        float len = 0;
        memcpy(&len, (unsigned char*)&p + oPlayRet, 4);
        static double lastFailLog;
        if (len <= 0 && nowS() - lastFailLog > 5.0) { lastFailLog = nowS(); MT_LOG("swim: the montage %d did not start", (int)a); }
    }
}

// ---- the flashlight's aim ----
// UAnimInstance::UpdateAnimation runs NativeUpdateAnimation (MTAnimInstance writes the IK's target there: the capsule +
// the look rotation x 20 m) and then BlueprintUpdateAnimation, through ProcessEvent: the loader's hook. That is the one
// moment a write to the target is neither overwritten nor late, so it is done in that watch, from this frame's numbers.
// Only that anim instance's own values are written. The game rewrites the target and the two switches every update;
// the two LookAt numbers are this plugin's to give back, and they are, at the first update that is not a swim.
static int oIkHand = -1, oIkTarget = -1, oIkLook = -1, oLookBone = -1, oLookClamp = -1, oLookEase = -1, oCompLoc = -1;
static bool aimWatched;
struct Aim {
    Ref ch, ai, mesh;
    bool top = true;      // at the surface: level, unless diving
    double ride = 0;      // the water's share of the vertical speed
    double seen = -1e9;   // when the swim last said so
    double pitch = 0, at = 0;
    uintptr_t node = 0;   // the LookAt whose numbers are changed, and what they were
    float clamp = 0, ease = 0;
};
static std::vector<Aim> aims;  // game thread only

// The beam's pitch: the way the swimmer moves. Under 90 cm/s of vertical it is drift, the float spring or the swell, not
// a dive, and from 150 cm/s on it is exactly the direction of travel.
static double beamPitch(bool top, double vz, double flat) {
    if (top && vz > -90) return 0;
    double k = clampd((fabs(vz) - 90) / 60, 0, 1);
    return k > 0 ? k * atan2(vz, flat) * 57.29577951308232 : 0;
}
// heading in degrees (world yaw), pitch + up
static Vec aimPoint(Vec from, double heading, double pitch) {
    const double h = heading * 3.14159265358979 / 180, p = pitch * 3.14159265358979 / 180, far_ = 20000;  // 200 m: the hand's own offset is then 0.3 deg
    return {from.x + far_ * cos(p) * cos(h), from.y + far_ * cos(p) * sin(h), from.z + far_ * sin(p)};
}
static void untune(Aim& a) {
    if (a.node && same(a.ai)) {
        wr(a.node + oLookClamp, &a.clamp, 4);
        wr(a.node + oLookEase, &a.ease, 4);
    }
    a.node = 0;
}
// The offset of a property whose name ends in _<number>. api->field_offset cannot find those: an FName keeps the number
// apart and the loader's lookup compares the bare name, so all eleven "AnimGraphNode_LookAt*" read as one.
static int numberedField(uintptr_t cls, const char* name_) {
    uintptr_t f = get<uintptr_t>(cls + L().struct_child_props);
    for (int n = 0; f && n < 4096; n++, f = get<uintptr_t>(f + L().field_next))
        if (_stricmp(fname(f + L().field_name).c_str(), name_) == 0) return get<int>(f + L().field_offset, -1);
    return -1;
}
// LookAt_5 of the cooked AnimBP: the last bone control, Hand_R onto the target (clamp 50 deg, 1 s of easing). Taken only
// if it still is the Hand_R node, so a game update that renumbers the nodes changes nothing.
static void tune(Aim& a) {
    if (a.node || oLookBone < 0 || oLookClamp < 0 || oLookEase < 0) return;
    static uintptr_t knownCls;
    static int oNode = -1;
    if (a.ai.cls != knownCls) { knownCls = a.ai.cls; oNode = numberedField(knownCls, "AnimGraphNode_LookAt_5"); }
    if (oNode < 0) return;
    uintptr_t node = a.ai.o + oNode;
    if (_stricmp(fname(node + oLookBone).c_str(), "Hand_R") != 0) return;
    a.clamp = get<float>(node + oLookClamp);
    a.ease = get<float>(node + oLookEase);
    float whole = 180, none = 0;
    wr(node + oLookClamp, &whole, 4);
    wr(node + oLookEase, &none, 4);
    a.node = node;
    static bool said;
    if (!said) { said = true; MT_LOG("swim: the flashlight is aimed along the swim (Hand_R node at +%x, clamp %.0f lifted while swimming)", oNode, a.clamp); }
}
static int aimTorch(uintptr_t obj, uintptr_t, void*, void*) {  // every character's anim update: cheap until it is ours
    for (size_t i = 0; i < aims.size(); i++) {
        Aim& a = aims[i];
        if (a.ai.o != obj) continue;
        const double t = nowS();
        uintptr_t ch = a.ch.o, cmc = same(a.ch) ? get<uintptr_t>(ch + oCMC) : 0;
        const char* why;
        const bool swims = cmc && same(a.ai) && same(a.mesh) && t - a.seen < 1 && get<uint8_t>(cmc + oMode) == MOVE_Flying && !held(ch, cmc, &why);
        if (!swims) {  // out of the water, a seat, gone: everything as it was
            untune(a);
            if (i + 1 != aims.size()) aims[i] = aims.back();
            aims.pop_back();
            return 0;
        }
        if (!holdsTorch(ch)) { untune(a); return 0; }
        uintptr_t cap = get<uintptr_t>(ch + oCap);
        if (!alive(cap)) return 0;
        double capRot[3], meshRot[3];
        readRot(cap, oCapRot, capRot);
        readRot(a.mesh.o, oMeshRot, meshRot);
        Vec v = get<Vec>(cmc + oVel);
        const double want = beamPitch(a.top, v.z - a.ride, sqrt(v.x * v.x + v.y * v.y));
        a.pitch = a.at > 0 ? a.pitch + (want - a.pitch) * clampd((t - a.at) * 8, 0, 1) : want;
        a.at = t;
        tune(a);
        // the mesh's yaw + 90 (its forward is +Y): the heading, also on another player's smoothed mesh
        Vec to = aimPoint(get<Vec>(cap + oCompLoc), capRot[1] + meshRot[1] + 90, a.pitch);
        wr(obj + oIkTarget, &to, sizeof to);
        uint8_t yes = 1, no = 0;
        wr(obj + oIkHand, &yes, 1);  // also when the game saves it on a character small on screen
        wr(obj + oIkLook, &no, 1);   // the look IK bends spine and head towards the camera, and the arm hangs from them
        return 0;
    }
    return 0;
}
// The swim says who swims: the player every tick, the others five times a second.
static void aimAt(uintptr_t ch, bool top, double ride) {
    if (!kAnim || !aimWatched || oCap < 0 || oCapRot < 0 || oMeshRot < 0 || oCompLoc < 0 || oIkTarget < 0 || oIkHand < 0 || oIkLook < 0) return;
    uintptr_t mesh = oCharMesh >= 0 ? get<uintptr_t>(ch + oCharMesh) : 0, ai = animInstance(ch);
    if (!ai) return;
    Aim* a = nullptr;
    for (auto& x : aims) if (x.ch.o == ch) { a = &x; break; }
    if (!a) { aims.push_back(Aim{}); a = &aims.back(); }
    if (a->ai.o != ai || !same(a->ai) || !same(a->ch)) {  // a new body: the old one's numbers first
        untune(*a);
        *a = Aim{};
        a->ch = refOf(ch);
        a->ai = refOf(ai);
    }
    a->mesh = refOf(mesh);
    a->top = top;
    a->ride = ride;
    a->seen = nowS();
}
static void aimEnd(uintptr_t ch) {  // the next anim update gives the numbers back
    for (auto& a : aims) if (a.ch.o == ch) a.seen = -1e9;
}

// ---- water under the player ----
// 2026-11-12: walking all ~520k objects on the game thread stalled it 36-40 ms every 10 s. The walk now runs on the
// plugin's own thread (it only reads); the game thread gets the few water bodies found and asks their bounds.
static std::mutex foundLock;
static std::vector<std::pair<int, uintptr_t>> foundBodies;
static void scanWaters() {  // plugin thread
    std::vector<std::pair<int, uintptr_t>> f;
    static bool saidWater;
    std::set<std::string> waterClasses;
    for (int i = 0, n = api->num_objects(); i < n; i++) {
        uintptr_t o = api->object(i);
        if (!o) continue;
        if (!isCDO(o) && api->is_a(classOf(o), cBody)) f.push_back({i, o});
        if (!saidWater && waterClasses.size() < 60) {  // what the game itself has for water
            std::string cn = objName(classOf(o));
            if (cn.find("Water") != std::string::npos || cn.find("Swim") != std::string::npos) waterClasses.insert(cn);
        }
    }
    sea::scanSeaMeshes();
    if (!saidWater && !waterClasses.empty()) {
        saidWater = true;
        std::string all;
        for (auto& c : waterClasses) all += c + " ";
        MT_LOG("the game's own water classes: %s", all.c_str());
    }
    std::lock_guard<std::mutex> g(foundLock);
    foundBodies.swap(f);
}
static void findWaters() {  // game thread
    std::vector<std::pair<int, uintptr_t>> f;
    { std::lock_guard<std::mutex> g(foundLock); f = foundBodies; }
    std::vector<Water> w;
    w.reserve(f.size());
    for (auto& [i, o] : f) {
        if (api->object(i) != o) continue;  // gone since the scan
        Water x{o, i, cOcean && api->is_a(classOf(o), cOcean), cRiver && api->is_a(classOf(o), cRiver), {}, {}};
        // What we learned about this body last time: a lake does not move, and its bounds and its component cost a
        // call each. Keep them.
        for (auto& old : waters)
            if (old.o == o) { x.lo = old.lo; x.hi = old.hi; x.bounds = old.bounds; x.comp = old.comp; break; }
        if (!x.bounds && fBounds) {
            struct { bool only; Vec org, ext; bool child; } b = {false, {}, {}, false};
            api->process_event(o, fBounds, &b);
            x.lo = {b.org.x - b.ext.x, b.org.y - b.ext.y, b.org.z - b.ext.z - 200};
            x.hi = {b.org.x + b.ext.x, b.org.y + b.ext.y, b.org.z + b.ext.z + 200};
            x.bounds = true;
        }
        w.push_back(x);
    }
    waters.swap(w);
    if (!montagesTried && !waters.empty()) montagesWanted = true;  // load before the first swim, one asset a job (the swim thread)
    static uintptr_t wavesFor;
    for (auto& x : waters)
        if (x.sea && (x.o != wavesFor || sea::list.empty())) {  // again if it is empty: the classes may not have been there yet
            wavesFor = x.o;
            bool ok = sea::load(x.o);
            MT_LOG(ok ? "sea: following the game's %zu waves" : "sea: no wave list on the ocean (%zu): own swell", sea::list.size());
            if (ok) sea::logList();
            break;
        }
    // the ocean's own level: the water that is drawn (2026-11-14: the query answers the collision surface, which sits
    // above the mesh, so the swimmer stood on it and looked like it floated on top of the water)
    {
        std::vector<int> m;
        { std::lock_guard<std::mutex> g(sea::meshLock); m = sea::foundMeshes; }
        for (int i : m) {
            uintptr_t o = api->object(i);
            if (!o) continue;
            double v[3] = {0, 0, 0};
            if (!sea::compLocation(o, v)) continue;
            uintptr_t outer = outerOf(o);
            bool ours = false;
            for (auto& w : waters)
                if (w.sea && w.o == outer) ours = true;  // the mesh of the sea itself, not the zone's or a lake's
            if (ours && sea::base == 0) {
                sea::base = v[2];
                MT_LOG("sea: the drawn water is at %.0f (the mesh at %.0f %.0f %.0f)", v[2], v[0], v[1], v[2]);
            }
        }
    }
    InterlockedExchange(&haveWater, waters.empty() ? 0 : 1);
}

struct Surface { bool ok, sea, river; double z; Vec flow; };

// Ask one water body for its surface here. withDepth asks for the ground under the point too (a lake's edge: wade).
// The answer is kept in the body: the sea's level never changes and a lake's does not either.
static bool queryWater(Water& w, Vec at, bool withDepth) {
    w.at = nowS();  // even when it fails: a body that never answers must not be asked every frame
    w.ok = false;
    if (!alive(w.comp)) {
        uintptr_t c = 0;
        api->process_event(w.o, fBodyComp, &c);
        w.comp = c;
    }
    if (!w.comp) return false;
    unsigned char sp[0xa0] = {0};
    memcpy(sp, &at, sizeof at);
    if (oSurfIncl >= 0) sp[oSurfIncl] = withDepth ? 1 : 0;
    api->process_event(w.comp, fSurface, sp);
    Vec s; memcpy(&s, sp + oSurfOut, sizeof s);
    if (s.x == 0 && s.y == 0 && s.z == 0) return false;
    w.z = s.z;
    if (oSurfDepth >= 0) memcpy(&w.depth, sp + oSurfDepth, 4);
    if (w.river && oSurfVel >= 0) memcpy(&w.flow, sp + oSurfVel, sizeof(Vec));
    w.ok = true;
    return true;
}

// The surface under the player. The query is kept between calls: it cost the frame 30 ms in the loader log, and the
// answer only changes when the player moves.
static Surface surfaceAt(Vec at) {
    Surface best{false, false, false, -1e18, {}};
    static Vec lastAt{};
    double now = nowS();
    double dx = at.x - lastAt.x, dy = at.y - lastAt.y;
    bool moved = dx * dx + dy * dy > 50.0 * 50.0;
    for (auto& w : waters) {
        if (!alive(w.o)) continue;
        if (!w.sea && (at.x < w.lo.x || at.x > w.hi.x || at.y < w.lo.y || at.y > w.hi.y || at.z < w.lo.z || at.z > w.hi.z)) continue;
        bool stale = now - w.at > (w.sea ? 60.0 : 10.0) || (moved && now - w.at > 1.0);
        if (stale && !queryWater(w, at, !w.sea)) continue;
        if (!w.ok) continue;  // the body did not answer: it is not a surface
        if (!w.sea && w.depth < 80) continue;  // a lake's edge: wade
        if (w.z <= best.z) continue;
        best = {true, w.sea, w.river, w.z, w.flow};
    }
    lastAt = at;
    return best;
}

// Is there really sea under this point? The sea's surface height is the same everywhere, so ground lower than it
// (2026-11-12: a spot inland at 231542 -179122) read as "in the sea": swimming started on dry land and the game refused
// to let the player into vehicles or the dealer. Ask the ocean for its depth here (the costly query, so only before
// starting to swim, at most twice a second) and swim only where it is deep enough.
static bool gutMode;   // 9 Dec 2026: the swallow's gut, hundreds of metres down -- water, whatever the ocean says
static int gutKeys;            // the swim keys this frame: 1 Ctrl (down), 2 Space (up), 4 Shift
static double gutPush[3];      // cm/s: the gut's current this frame (0 = none)
static bool seaHere(Vec at) {
    if (gutMode) return true;
    static double lastAsk, lastAnswer;
    static Vec lastAt{};
    double now = nowS();
    double dx = at.x - lastAt.x, dy = at.y - lastAt.y;
    // The answer is about the ground under this point: it only holds for the place it was asked at. The old code kept it
    // for half a second whatever the position, so a spot inland read as sea and swimming started on dry land.
    if (now - lastAsk < 0.5 && dx * dx + dy * dy < 50.0 * 50.0) return lastAnswer > 0;
    lastAsk = now;
    lastAt = at;
    lastAnswer = 0;
    if (oSurfDepth < 0 || oSurfIncl < 0) return true;  // shortcut: no depth field -> the old height-only test
    for (auto& w : waters) {
        if (!w.sea || !alive(w.o)) continue;
        uintptr_t comp = 0;
        if (!alive(w.comp)) {
            api->process_event(w.o, fBodyComp, &comp);
            w.comp = comp;
        } else comp = w.comp;
        if (!comp) continue;
        unsigned char sp[0xa0] = {0};
        memcpy(sp, &at, sizeof at);
        sp[oSurfIncl] = 1;
        api->process_event(comp, fSurface, sp);
        float d = 0; memcpy(&d, sp + oSurfDepth, 4);
        lastAnswer = d;
        static int saidDeep = -1;
        if ((d >= 80) != saidDeep) { saidDeep = d >= 80; MT_LOG("sea depth at %.0f %.0f: %.0f cm (%s)", at.x, at.y, d, saidDeep ? "swim" : "dry land under sea level: no swimming"); }
        return d >= 80;
    }
    return false;
}

// ---- breath and stamina, seconds ----
static double oxygen = -1, stamina = -1, lastT;
static bool blackedOut;
static int warned;  // 0 none, 1 50%, 2 25%, 3 10%
static void beep(int hz, int n) {
    CloseHandle(CreateThread(nullptr, 0, [](LPVOID p) -> DWORD {
        int hz = (int)((intptr_t)p >> 8), n = (int)((intptr_t)p & 0xff);
        for (int i = 0; i < n; i++) { Beep(hz, 110); Sleep(70); }
        return 0;
    }, (LPVOID)(intptr_t)((hz << 8) | n), 0, nullptr));
}
static void breathe(bool under, double dt) {
    if (gutMode) under = false;   // the gut is all water and the swallow is no way to drown
    if (kOxygen <= 0) return;  // Oxygen=0: unlimited air, no beeps (the user, 20 Nov: everybody has infinite oxygen for now)
    if (oxygen < 0) oxygen = kOxygen;
    if (under && !blackedOut) {
        oxygen = clampd(oxygen - dt, 0, kOxygen);
        double share = oxygen / kOxygen;
        int lvl = share <= 0.1 ? 3 : share <= 0.25 ? 2 : share <= 0.5 ? 1 : 0;
        if (lvl > warned) { warned = lvl; beep(lvl == 3 ? 400 : 700, lvl); }
        if (oxygen <= 0) { blackedOut = true; beep(250, 4); MT_LOG("out of air: back to the surface"); }
    } else {
        oxygen = clampd(oxygen + dt * kOxygen / 6, 0, kOxygen);  // a full breath back in 6 s
        if (oxygen > kOxygen * 0.5) warned = 0;
        if (blackedOut && oxygen >= kOxygen * 0.3) { blackedOut = false; MT_LOG("breath back"); }
    }
}

static void oneShot(uintptr_t ch, Anim a) {
    if (!montageAlive(a)) return;
    if (base(playing) == a) playing = A_None;  // force a fresh start even if the same one-shot ran last
    play(ch, a);
    oneShotEnd = nowS() + kOneShot[a];
}

// 22 Nov 2026 ("the swim animation goes on and off"): 27 of the 37 swims in that day's log ended in "jumped out of the
// water" in open sea -- Space at the surface threw the player 9 m/s up, they fell straight back in, and the swim took over
// again 1-2 s later: swim, fall, swim, every few seconds. A jump out now needs something to climb onto: ground within
// [Swim] ClimbDown cm under the swimmer, or something solid within ClimbReach cm ahead at arm's height (a quay, a hull,
// a ladder). In open water Space just keeps you at the surface.
static double kClimbDown = 250, kClimbReach = 200;
// 22 Nov 2026 b (user: "I cannot jump anymore in the water ... it didn't work out the first time"; log 12:08:57: "nothing
// to climb" then "jumped out" a moment later, 12:08:48: jumped out and fell straight back in). Two faults: the traces ran on
// the Visibility channel, which several boat hulls ignore (vehicles_boats.json: Visibility=Ignore), so a hull counted only
// from some angles; and a hit only said "something is there" -- the jump went straight up from beside it and came back
// down into the water. Now: Visibility only for ground under you (a beach); for a quay or a hull, traces for objects
// (static, dynamic, physics, vehicle) look DOWN onto the top of what is ahead, ClimbReach cm out, and the jump is aimed at
// that top: high enough to clear it, forward far enough to land on it. Too high to reach: no jump, and it says so.
struct Climb { int kind = 0; Vec dir{}; double dist = 0, top = 0; };   // kind 0 none, 1 ground under you, 2 a ledge ahead
static Climb somethingToClimb(uintptr_t ch, Vec at, double yawDeg, double waterZ) {
    Climb c;
    static uintptr_t ksl = api->find_object("KismetSystemLibrary", "Default__KismetSystemLibrary", "/Script/Engine");
    static uintptr_t fT = api->find_object("Function", "LineTraceSingle", "KismetSystemLibrary");
    static uintptr_t fO = api->find_object("Function", "LineTraceSingleForObjects", "KismetSystemLibrary");
    static uintptr_t sHit = api->find_object("ScriptStruct", "HitResult", "/Script/Engine");
    if (!ksl || !fT) { c.kind = 1; return c; }   // no trace: the old behaviour
    static int pCtx = off(fT, "WorldContextObject"), pS = off(fT, "Start"), pE = off(fT, "End"), pCh = off(fT, "TraceChannel"),
               pSelf = off(fT, "bIgnoreSelf"), pRet = off(fT, "ReturnValue");
    if (pCtx < 0 || pS < 0 || pE < 0 || pRet < 0) { c.kind = 1; return c; }
    auto hit = [&](Vec a, Vec b) {
        alignas(16) unsigned char q[0x400] = {0};
        memcpy(q + pCtx, &ch, 8); memcpy(q + pS, &a, 24); memcpy(q + pE, &b, 24);
        if (pCh >= 0) q[pCh] = 0;   // Visibility
        if (pSelf >= 0) q[pSelf] = 1;
        api->process_event(ksl, fT, q);
        return q[pRet] != 0;
    };
    if (hit(at, Vec{at.x, at.y, at.z - kClimbDown})) { c.kind = 1; return c; }
    static int oCtx = fO ? off(fO, "WorldContextObject") : -1, oS = fO ? off(fO, "Start") : -1, oE = fO ? off(fO, "End") : -1,
               oTy = fO ? off(fO, "ObjectTypes") : -1, oCx = fO ? off(fO, "bTraceComplex") : -1, oHit = fO ? off(fO, "OutHit") : -1,
               oSelf = fO ? off(fO, "bIgnoreSelf") : -1, oRet = fO ? off(fO, "ReturnValue") : -1, hImp = sHit ? off(sHit, "ImpactPoint") : -1;
    if (oCtx < 0 || oS < 0 || oE < 0 || oTy < 0 || oHit < 0 || oRet < 0 || hImp < 0) return c;
    static uint8_t types[] = {0, 1, 3, 4};   // ObjectTypeQuery1/2/4/5: WorldStatic, WorldDynamic, PhysicsBody, Vehicle
    auto hitObj = [&](Vec a, Vec b, double* z) {
        alignas(16) unsigned char q[0x400] = {0};
        memcpy(q + oCtx, &ch, 8); memcpy(q + oS, &a, 24); memcpy(q + oE, &b, 24);
        struct { void* d; int n, m; } arr{types, 4, 4};
        memcpy(q + oTy, &arr, sizeof arr);
        if (oCx >= 0) q[oCx] = 1;   // the hull's own walk collision is its mesh
        if (oSelf >= 0) q[oSelf] = 1;
        api->process_event(ksl, fO, q);
        if (q[oRet] && z) { Vec p; memcpy(&p, q + oHit + hImp, 24); *z = p.z; }
        return q[oRet] != 0;
    };
    double y = yawDeg * 3.14159265358979 / 180.0, reachTop = at.z + 300;
    for (double da : {0.0, -0.5, 0.5})
        for (double dist : {kClimbReach * 0.35, kClimbReach * 0.6, kClimbReach}) {
            Vec d{cos(y + da), sin(y + da), 0}, p{at.x + d.x * dist, at.y + d.y * dist, 0};
            double top = 0;
            // down onto what is ahead, stopping 35 cm over the water (the sea's own collision box would answer otherwise)
            if (!hitObj(Vec{p.x, p.y, reachTop + 80}, Vec{p.x, p.y, waterZ + 35}, &top) || top > reachTop) continue;
            // and the way there open just over that top (not a ledge behind a wall)
            if (hitObj(Vec{at.x, at.y, top + 110}, Vec{p.x, p.y, top + 110}, nullptr)) continue;
            c.kind = 2; c.dir = d; c.dist = dist; c.top = top;
            return c;
        }
    return c;
}

// ---- the swimmer's hitbox (9 Dec 2026) ----
// The user: "changing the hitbox whenever the player is swimming", so a swimmer fits the whale's gut tunnels. The
// character's collision is its CapsuleComponent (radius ~34, half-height ~88-96 cm standing). While the swim has the
// character it is SwimRadius x SwimHalfHeight (32 x 55: 1.1 m instead of ~1.8). SetCapsuleSize keeps the capsule's
// centre where it is, and the mesh hangs off that centre, so nothing moves: the float line (measured from the centre)
// and the climb-out checks (from the centre) are unchanged. Given back on every way out of the swim; walking or jumping
// out, the actor is lifted by the half-height difference first, so the regrown capsule's bottom does not start in the
// beach. Local player only: the server takes a swimmer's position from the client.
static double kCapRadius = 32, kCapHalf = 50;   // 28 Dec 2026: 1.0 m tall (was 1.1), so a swimmer fits through a 1.2 m opening
static uintptr_t fCapSize, fCapGet, fSetLoc;
static Ref capRef;
static float capR0, capH0;
static bool capSmall;
static bool capFns() {
    if (!fCapSize) fCapSize = api->find_object("Function", "SetCapsuleSize", "CapsuleComponent");
    if (!fCapGet) fCapGet = api->find_object("Function", "GetUnscaledCapsuleSize", "CapsuleComponent");
    if (!fSetLoc) fSetLoc = api->find_object("Function", "K2_SetActorLocation", "Actor");
    return fCapSize && fCapGet;
}
static bool capGet(uintptr_t cap, float& r, float& h) {
    unsigned char p[0x20] = {0};
    api->process_event(cap, fCapGet, p);
    r = get<float>((uintptr_t)p + off(fCapGet, "OutRadius")); h = get<float>((uintptr_t)p + off(fCapGet, "OutHalfHeight"));
    return r > 0 && h > 0;
}
static void capSet(uintptr_t cap, float r, float h) {
    unsigned char p[0x20] = {0};
    memcpy(p + off(fCapSize, "InRadius"), &r, 4); memcpy(p + off(fCapSize, "InHalfHeight"), &h, 4);
    p[off(fCapSize, "bUpdateOverlaps")] = 1;
    api->process_event(cap, fCapSize, p);
}
static void capShrink(uintptr_t ch) {
    if (kCapHalf <= 0 || oCap < 0 || capSmall || !capFns()) return;
    uintptr_t cap = get<uintptr_t>(ch + oCap);
    float r, h;
    if (!alive(cap) || !capGet(cap, r, h)) return;
    if (h <= kCapHalf) return;   // already that small (another plugin, a crouch)
    const float nr = (float)(kCapRadius < r ? kCapRadius : r), nh = (float)(kCapHalf > nr ? kCapHalf : nr);
    capSet(cap, nr, nh);
    float r2, h2; capGet(cap, r2, h2);
    capRef = refOf(cap); capR0 = r; capH0 = h; capSmall = true;
    MT_LOG("swim: hitbox %.0f x %.0f cm -> %.0f x %.0f cm (radius x half-height) while swimming", r, h, r2, h2);
}
// lift: the character walks or jumps out, so its feet are on something: lifted by the half-height difference first
static void capRestore(uintptr_t ch, bool lift) {
    if (!capSmall) return;
    capSmall = false;
    if (!same(capRef)) { MT_LOG("swim: the swimmer's capsule is gone -- nothing to give back"); return; }
    float r, h;
    capGet(capRef.o, r, h);
    if (lift && ch && fSetLoc && h < capH0) {
        Vec at{}; api->process_event(ch, fLoc, &at);
        at.z += capH0 - h;
        unsigned char p[0x200] = {0};
        memcpy(p + off(fSetLoc, "NewLocation"), &at, sizeof at);
        if (off(fSetLoc, "bTeleport") >= 0) p[off(fSetLoc, "bTeleport")] = 1;
        if (nanguard::okD("swimmer location", &at.x, 3)) api->process_event(ch, fSetLoc, p);
    }
    capSet(capRef.o, capR0, capH0);
    float r2, h2; capGet(capRef.o, r2, h2);
    MT_LOG("swim: hitbox back to %.0f x %.0f cm%s", r2, h2, lift ? " (lifted out of the ground first)" : "");
}
// 28 Dec 2026 (user: small places while swimming): the GAME's own swim gets the small capsule too. It moves with sweeps, so nothing
// passes through a wall. Given back once out of the water and only where the standing body fits: on the ground lifted by the difference,
// in the air in place, else lifted. Up to 0.5 s of falling (off a crest) keeps it.
static bool capRoom(uintptr_t ch, Vec at, double r, double h) {
    static uintptr_t f = api->find_object("Function", "CapsuleTraceSingleByProfile", "KismetSystemLibrary"), cdo = api->find_object("KismetSystemLibrary", "Default__KismetSystemLibrary", "/Script/Engine");
    if (!f || !cdo || off(f, "ProfileName") < 0) return true;   // cannot ask: as before, no room test
    alignas(16) unsigned char p[0x400] = {0}; Vec to = at; to.z += 1; const float fr = (float)r, fh = (float)h; const uint64_t prof = (uint32_t)api->name_index("Pawn");
    memcpy(p + off(f, "WorldContextObject"), &ch, 8); memcpy(p + off(f, "Start"), &at, 24); memcpy(p + off(f, "End"), &to, 24);
    memcpy(p + off(f, "Radius"), &fr, 4); memcpy(p + off(f, "HalfHeight"), &fh, 4); memcpy(p + off(f, "ProfileName"), &prof, 8); p[off(f, "bIgnoreSelf")] = 1;
    api->process_event(cdo, f, p);
    return !p[off(f, "ReturnValue")];
}
static void capNative(uintptr_t ch, uint8_t mode, Vec at, double t) {
    static double outAt = 0, saidAt = 0;
    if (mode == MOVE_Swimming) { capShrink(ch); outAt = 0; return; }
    if (!capSmall) return;
    if (!outAt) outAt = t;
    if (mode == MOVE_Falling && t - outAt < 0.5) return;
    const double up = capH0 - kCapHalf; Vec hi = at; hi.z += up + 2;
    const bool lifted = capRoom(ch, hi, capR0 - 1, capH0 - 1), here = !lifted || mode == MOVE_Falling ? capRoom(ch, at, capR0 - 1, capH0 - 1) : false;
    if (here && mode == MOVE_Falling) capRestore(ch, false);
    else if (lifted) capRestore(ch, true);
    else if (t - saidAt > 5) { saidAt = t; MT_LOG("swim: out of the water with no room to stand -- the small hitbox stays"); }
}
extern "C" int SwimIsSwimming();
extern "C" void SwimGutMode(int on);

static void leave(uintptr_t ch, uintptr_t cmc, bool jumpOut, const Climb* to = nullptr) {
    aimEnd(ch);
    clearDeadBase(cmc);  // the game reads the base when the mode changes: a dead one is the crash of 12/13 Nov
    restoreLean();  // the body stops leaning with the water
    capRestore(ch, true);
    wr(cmc + oFly, &flyWas, sizeof flyWas);
    setMode(cmc, MOVE_Falling);
    if (jumpOut) {
        Vec v = get<Vec>(cmc + oVel);
        v.z = kJump;
        if (to && to->kind == 2) {   // aimed: the feet (~90 cm under the centre) clear the top by 40 cm, then forward onto it
            Vec at{}; api->process_event(ch, fLoc, &at);
            double rise = to->top - at.z + 130;
            v.z = clampd(sqrt(2 * 980 * (rise > 50 ? rise : 50)), 450, kJump * 1.15);
            double vh = clampd((to->dist + 60) / (v.z / 980), 200, 600);
            v.x = to->dir.x * vh; v.y = to->dir.y * vh;
            MT_LOG("swim: climbing out onto a top %.0f cm over the water, %.0f cm ahead (up %.0f, forward %.0f cm/s)",
                   to->top - at.z - 50, to->dist, v.z, vh);
        }
        if (nanguard::okD("swimmer velocity", &v.x, 3, 1e6)) wr(cmc + oVel, &v, sizeof v);
    }
    if (jumpOut && montageAlive(A_ClimbOut)) oneShot(ch, A_ClimbOut);  // plays out on land by itself
    else play(ch, A_None);
    ours = false;
    swimCmc = {};
    leftAt = nowS();
    MT_LOG("%s", jumpOut ? "jumped out of the water" : "walked out of the water");
}

// Entry guard (2026-11-13: five game crashes, each 1-3 s after "swimming at" / "jumped out of the water" -- three at
// BoaterTown's garage spot over open sea, where a spawn drops the player off the vehicle it just destroyed. Switching
// the movement mode straight away left the character's floor / movement base on that destroyed component, and the
// game then made a weak pointer of it). Swimming starts only after the player has been under the water line for 0.4 s
// straight -- falling ticks re-sweep the floor first -- and not within 2 s of the pawn changing (out of a vehicle, a
// spawn) or of a jump of more than 5 m in one tick (a teleport). And no jumping out in the first second of swimming.
static double pawnChangedAt = -1e9, candidateSince = 0, swimSince = 0;
static Vec lastAt{};

// The movement the swim still owes back. When the swim ends because the pawn changed (into a vehicle, a respawn) or the
// game took the character (a seat), nothing is written to it then: the game is busy re-initialising that character, and
// the old code's SetMovementMode(Falling) on a character the game had just seated is what fought it. The debt is paid
// the next time that same movement component is the player's, free, and still flying.
static Ref owedCmc;
static float owedFly;
static void owe(float fly) { if (same(swimCmc)) { owedCmc = swimCmc; owedFly = fly; } swimCmc = {}; }
static void payBack(uintptr_t cmc, bool free) {
    if (!owedCmc.o) return;
    if (!same(owedCmc)) { owedCmc = {}; return; }  // destroyed: nothing to give back
    if (owedCmc.o != cmc || !free) return;         // not the player's again yet, or still held by the game
    wr(cmc + oFly, &owedFly, sizeof owedFly);
    if (get<uint8_t>(cmc + oMode) == MOVE_Flying) setMode(cmc, MOVE_Falling);
    MT_LOG("swim: the movement of the character the swim had is given back now that it is free again");
    owedCmc = {};
}

// The swim stops without touching the character's movement: the game has it (a seat, a new pawn).
static void dropSwim(const char* why) {
    if (!ours) return;
    capRestore(0, false);   // seated or a new pawn: the game places it, so no lift
    owe(flyWas);
    if (same(lastPawn)) { aimEnd(lastPawn.o); play(lastPawn.o, A_None); }  // our loop never ends by itself: it would swim on in the seat
    meshRef = {};  // its rotation was never changed with Lean=0; with a lean, the game resets the mesh on seating anyway
    tiltPitch = tiltRoll = 0;
    ours = false; playing = A_None; oneShotEnd = 0;
    MT_LOG("swim: %s while swimming -- the swim lets go and leaves the character to the game", why);
}

// ---- the other players ----
// What a remote player's body shows, from what the game replicates. The margins take the swell (+-55 cm in the logs)
// and the float line (~55 cm under the surface).
static Anim othersAnim(bool flying, double z, double surf, double flat) {
    if (!flying || z > surf + 100) return A_None;
    if (z < surf - 200) return flat > 60 ? A_Dive : A_Hover;
    return flat > 60 ? A_Crawl : A_Tread;
}
static uintptr_t fGameState;
static int oPlayers = -1, oPawnOf = -1;
struct Other { Ref ch; Anim anim; };
static std::vector<Other> others;
static void animateOthers(double t, uintptr_t ctx, uintptr_t me) {
    static double last;
    if (!kAnim || !fGameState || oPlayers < 0 || oPawnOf < 0 || t - last < 0.2 || !montageAlive(A_Tread)) return;
    last = t;
    struct { uintptr_t ctx, ret; } g = {ctx, 0};
    api->process_event(gameplayCDO, fGameState, &g);
    if (!alive(g.ret)) return;
    uintptr_t list = get<uintptr_t>(g.ret + oPlayers);
    int n = get<int>(g.ret + oPlayers + 8);
    for (int i = 0; list && i < n && i < 256; i++) {
        uintptr_t ps = get<uintptr_t>(list + 8ull * i), ch = alive(ps) ? get<uintptr_t>(ps + oPawnOf) : 0;
        if (ch == me || !alive(ch) || !api->is_a(classOf(ch), cChar)) continue;
        bool known = false;
        for (auto& o : others) known |= o.ch.o == ch && same(o.ch);
        if (!known) others.push_back({refOf(ch), A_None});
    }
    const Anim mine = playing;  // play() works on `playing`: each player's is lent to it
    for (size_t i = 0; i < others.size();) {
        Other& o = others[i];
        if (!same(o.ch)) { o = others.back(); others.pop_back(); continue; }
        uintptr_t ch = o.ch.o, cmc = get<uintptr_t>(ch + oCMC);
        Anim want = A_None;
        const char* why;
        if (ch != me && alive(cmc) && get<uint8_t>(cmc + oMode) == MOVE_Flying && !held(ch, cmc, &why)) {
            Vec at{};
            api->process_event(ch, fLoc, &at);
            Surface s = surfaceAt(at);
            Vec v = get<Vec>(cmc + oVel);
            if (s.ok) want = othersAnim(true, at.z, s.z, sqrt(v.x * v.x + v.y * v.y));
        }
        if (want != A_None) aimAt(ch, want == A_Crawl || want == A_Tread, 0);
        else if (o.anim != A_None) aimEnd(ch);
        if (want != A_None || o.anim != A_None) {
            playing = o.anim;
            play(ch, want == A_None ? A_None : usable(want));
            o.anim = playing;
        }
        i++;
    }
    playing = mine;
}

static void spawnSpray(uintptr_t ch, Vec at, double surfZ);  // the game's own water spray
// ---- drift (23 Dec 2026): the water carries the game's swimmer ----
// The user: "the waves should also push horizontally, in the wave direction, both swimmers and boats". The water's own motion
// at the swimmer (sea::current: the swell's orbital velocity, which circles a floating body with each wave, and the Stokes
// drift, the mean push in the wave direction; both die away with depth) carries the body as a force on the movement's
// Velocity (smooth, 23 Dec: it was a position move each tick, which read as teleporting). [Swim] WaveOrbit / WaveDrift scale the two
// (1 = physical, 0 = off). And the swell's vertical ACCELERATION goes into the movement's Velocity.z (the change of the water's
// rise rate since the last tick), so the game's own float moves with the water instead of chasing it ([Swim] WaveRide).
static double kOrbit = 1, kDriftSw = 1, kRideSw = 1;
static double rideWas = 0; static bool carryOn = false;
static double carrySaid = 0, carriedM = 0, alongSum = 0, uSum = 0;
static int topCapped = 0;   // ticks the rise was held to the water's own
static void carry(uintptr_t ch, uintptr_t cmc, Vec at, double t, double dt) {
    const double base = sea::base != 0 ? sea::base : -22374.0, depth = sea::surface(at.x, at.y, base) - at.z;
    if (dt <= 0 || depth > 3000 || sea::dryHere(at.x, at.y, at.z, 0)) { carryOn = false; return; }
    double ox, oy, sx, sy;
    sea::current(at.x, at.y, depth > 60 ? depth - 60 : 0, sea::zoneClock, ox, oy, sx, sy);   // from the chest, ~60 cm over the capsule centre
    const double ux = ox * kOrbit + sx * kDriftSw, uy = oy * kOrbit + sy * kDriftSw;
    // smooth (23 Dec 2026, the user: "snappy, like my character wants to teleport ... a FORCE pushing the player"): the body was
    // moved by u x dt with K2_SetActorLocation every tick, beside the game's own movement. Now the water is a force on the
    // movement's Velocity: each horizontal axis is pushed toward the water's velocity at 3 x its speed per second (u = 1 m/s
    // reaches it in ~1/3 s), never past it -- the gut's currents' rule -- so the game integrates the motion itself, its brake
    // cannot eat a steady drift (the push renews every tick) and a swimmer stroking faster keeps their own speed.
    Vec v = get<Vec>(cmc + oVel);
    auto push = [&](double& c, double want) {
        if (want < 0 && c > want) c = (std::max)(want, c + want * 3 * dt);
        if (want > 0 && c < want) c = (std::min)(want, c + want * 3 * dt);
    };
    push(v.x, ux); push(v.y, uy);
    const double uu = sqrt(ux * ux + uy * uy);
    if (uu > 1) { alongSum += (v.x * ux + v.y * uy) / uu; uSum += uu; }
    carriedM += uu * dt / 100;
    const double T = sea::zoneClock, ride = (sea::swellHeight(at.x, at.y, T + 0.05) - sea::swellHeight(at.x, at.y, T - 0.05)) / 0.1;
    // top (23 Dec 2026, the user: "moving forward I sometimes float a bit above the water"; "at the top I should just stay
    // at the top, not pushed above or below"). At the top the handed surface (boats.cpp wsDetour) already moves with the
    // swell, so the swell's acceleration fed in here pushed the body a second time and lifted it off the water: it now
    // acts only with the chest under (> 1 m down). And with the capsule centre less than 40 cm under the drawn water
    // (the chest out of it) the body may rise no faster than the water itself: no upward push beyond following the surface.
    if (kRideSw > 0 && carryOn && depth > 160 && depth < 300) v.z += (ride - rideWas) * kRideSw;
    // smooth: over the water the rise is eased down to the water's own (10/s) instead of cut to it in one tick
    if (depth < 40 && v.z > ride) { v.z -= (v.z - ride) * (1 - exp(-10 * dt)); topCapped++; }
    if (nanguard::okD("swimmer water push", &v.x, 3, 1e6)) wr(cmc + oVel, &v, sizeof v);
    rideWas = ride; carryOn = true;
    if (t - carrySaid > 10) {
        carrySaid = t;
        MT_LOG("swim drift: orbital %.0f cm/s, Stokes drift %.1f cm/s toward %.0f deg, rise %+.0f cm/s, chest %.0f cm under; water ran %.1f m in 10 s, the body moved with it at %.0f%% (force, no position moves)",
               sqrt(ox * ox + oy * oy) * kOrbit, sqrt(sx * sx + sy * sy) * kDriftSw, atan2(sy, sx) * 57.29577951308232, ride, depth - 60, carriedM,
               uSum > 0 ? 100 * alongSum / uSum : 0.0);
        if (topCapped) MT_LOG("swim top: the rise eased to the water's own speed on %d tick(s) in 10 s (the body was over the water)", topCapped);
        carriedM = 0; topCapped = 0; alongSum = uSum = 0;
    }
}

static void tick(void*) {
    InterlockedExchange(&queued, 0);
    static const bool ded = [] { wchar_t exe[MAX_PATH] = {0}; GetModuleFileNameW(nullptr, exe, MAX_PATH); return wcsstr(exe, L"MotorTownServer") != nullptr; }();
    if (ded) return;   // player 0 is a guest on a dedicated server: his own machine moves him
    LONG wantJump = InterlockedExchange(&jump, 0), k = keys;
    double t = nowS(), dt = lastT > 0 ? clampd(t - lastT, 0, 0.1) : 0;
    lastT = t;
    double tA = nowS();
    struct { uintptr_t ctx; int i; uintptr_t ret; } p = {waters.empty() ? 0 : waters[0].o, 0, 0};
    if (!p.ctx || api->object(waters[0].idx) != p.ctx) { ours = false; return; }
    api->process_event(gameplayCDO, fPawn, &p);
    animateOthers(t, p.ctx, p.ret);
    if (!p.ret || !api->is_a(classOf(p.ret), cChar)) {
        // In a vehicle, or the world went away. The character is the game's now: let go, give the movement back later.
        dropSwim("the pawn changed");
        capRestore(0, false);   // the game's swim had the small hitbox
        lastPawn = refOf(p.ret);
        return;
    }
    // Everything is asked for again every frame, from the pawn down: nothing from an earlier frame is used to write with.
    uintptr_t ch = p.ret, cmc = get<uintptr_t>(ch + oCMC);
    if (!alive(ch) || !cmc || !alive(cmc)) { dropSwim("the character went away"); return; }
    if (ours && (!same(swimCmc) || swimCmc.o != cmc)) dropSwim("the character was replaced");  // a respawn, a new body
    const char* why = "";
    bool isHeld = held(ch, cmc, &why);
    payBack(cmc, !isHeld);
    if (isHeld) {
        if (ours) dropSwim(why);   // a passenger seat keeps the character as the pawn: only this check sees it
        capRestore(0, false);
        static double lastHeldLog;
        if (t - lastHeldLog > 5) { lastHeldLog = t; MT_LOG("swim: the game holds the character (%s): no swimming until it lets go", why); }
        candidateSince = 0;
        pawnChangedAt = t;         // after the seat: the same settling time as a new pawn
        lastPawn = refOf(ch);
        return;
    }
    TRACE("the pawn");
    double tB = nowS(); slowStage("the pawn", (tB - tA) * 1000);
    Vec at{};
    api->process_event(ch, fLoc, &at);
    {
        double dx = at.x - lastAt.x, dy = at.y - lastAt.y, dz = at.z - lastAt.z;
        // A fall into the water is not a teleport (2026-11-14: the player fell 5 m into the sea before the swim took
        // over, because the hold below waited for a "pawn change" that the fall itself caused). Only a new pawn or a
        // jump sideways counts now.
        if (ch != lastPawn.o || !same(lastPawn) || dx * dx + dy * dy > 500.0 * 500.0) { pawnChangedAt = t; candidateSince = 0; }
        lastPawn = refOf(ch); lastAt = at;
    }
    double tC = nowS(); slowStage("the location", (tC - tB) * 1000);
    if (kNative && gameSwims && (!gutMode || kGutNative)) {
        // 0.7.21: the game's own swim owns the character in open water. A takeover left from the gut ends here; the only
        // thing added is the wake ring of a swimmer at the drawn surface (boats.cpp).
        if (ours) { leave(ch, cmc, false); MT_LOG("swim: back to the game's own swimming"); }
        const bool swimming = get<uint8_t>(cmc + oMode) == MOVE_Swimming;
        InterlockedExchange(&nativeNow, swimming ? 1 : 0);
        if (capSmall && !same(capRef)) capRestore(0, false);   // a new body
        capNative(ch, get<uint8_t>(cmc + oMode), at, t);
        if (gutMode) {
            // polish (23 Dec 2026, the user: in the gut "the player WALKS slowly instead of swimming"): our own gut swim flew the
            // character (MOVE_Flying) with no swim animation loaded -- an upright glide that read as walking. The gut is water
            // for the game now (boats.cpp wsDetour answers it), so the GAME swims there with its own animation; this only adds
            // the gut's currents (eased toward their speed, never past it) and holds it neutral when no up/down key is held.
            // [Swim] GutNative=0 brings back our own gut swim.
            const uint8_t m = get<uint8_t>(cmc + oMode);
            if (m == MOVE_Walking || m == MOVE_Flying) setMode(cmc, MOVE_Falling);   // the game's next mode update finds the water
            gutKeys = (int)(keys & 7);
            if (swimming) {
                Vec v = get<Vec>(cmc + oVel);
                if (!(gutKeys & 3)) v.z *= (std::max)(0.0, 1 - dt * 3);   // neutral: no drift into the roof or the floor
                for (int i = 0; i < 3; i++) {
                    double* c = i == 0 ? &v.x : i == 1 ? &v.y : &v.z;
                    const double want = gutPush[i];
                    if (want < 0 && *c > want) *c = (std::max)(want, *c + want * 3 * dt);
                    if (want > 0 && *c < want) *c = (std::min)(want, *c + want * 3 * dt);
                }
                if (nanguard::okD("gut swimmer velocity", &v.x, 3, 1e6)) wr(cmc + oVel, &v, sizeof v);
            }
            gutPush[0] = gutPush[1] = gutPush[2] = 0;
            static double saidGut;
            if (t - saidGut > 5) { saidGut = t; MT_LOG("swim: the gut, the game swims (mode %d) at %.0f %.0f %.0f", (int)m, at.x, at.y, at.z); }
            return;
        }
        if (swimming && sea::dryHere(at.x, at.y, at.z, 0)) {
            // the water-test hook (boats.cpp) should keep the game from swimming in a dry hull; if its swim decides by other
            // means this says so, and [Swim] DryHullWalk=1 drops the character out of it (off by default: it would fight)
            static double saidAt;
            if (t - saidAt > 5) { saidAt = t; MT_LOG("swim: the GAME swims the character inside a dry hull at %.0f %.0f %.0f%s", at.x, at.y, at.z, kDryHullWalk ? " -- set falling" : ""); }
            if (kDryHullWalk) setMode(cmc, MOVE_Falling);
        }
        if (swimming && capFns()) carry(ch, cmc, at, t, dt); else carryOn = false;   // drift: the water carries the swimmer
        // the wake: keyed off the GAME's movement mode (CharacterMovementComponent.MovementMode == MOVE_Swimming) and the
        // speed through the water (its Velocity, 0.6 m/s and up), capsule centre within 1.5 m under the still sea --
        // vanilla swimming draws none. Local player only: boats.cpp keeps one swimmer trail chain.
        // 23 Dec 2026 (user: wakes while submerged): measured against the DRAWN sea, not the flat level -- under a lifted
        // crest the capsule was within 1.5 m of -22374 yet metres under the water the player sees
        if (swimming && at.z > sea::surface(at.x, at.y, sea::base != 0 ? sea::base : -22374.0) - 150) {
            const Vec v = get<Vec>(cmc + oVel);
            if (v.x * v.x + v.y * v.y > 3600) {
                static double saidWake;
                if (t - saidWake > 30) { saidWake = t; MT_LOG("swim: wake for the game's swimmer (mode Swimming, %.1f m/s at %.0f %.0f)", sqrt(v.x * v.x + v.y * v.y) / 100, at.x, at.y); }
                SeaWakeSwimmer(at.x, at.y, v.x, v.y);
            }
        }
        return;
    }
    InterlockedExchange(&nativeNow, 0);
    Surface s = surfaceAt(at);
    TRACE("the water surface");
    double tD = nowS(); slowStage("the water surface", (tD - tC) * 1000);
    // A line a second, whatever the swimmer is doing: where the character is, where the water is and what the float line
    // is, so a swim that does not start says why (2026-11-16: "swimming does not work anymore" and the log said
    // nothing at all -- not even that the water was found).
    {
        static double lastSaid;
        if (t - lastSaid > 1) {
            lastSaid = t;
            MT_LOG("swim: at %.0f %.0f %.0f, the water is %s, the surface %.0f, the mode is %d%s",
                   at.x, at.y, at.z, s.ok ? (s.sea ? "the sea" : s.river ? "a river" : "a lake") : "not found", s.ok ? s.z : 0,
                   (int)get<uint8_t>(cmc + oMode), ours ? " (swimming)" : "");
        }
    }
    if (!s.ok) { if (ours) leave(ch, cmc, false); breathe(false, dt); return; }
    // 23 Nov 2026 (user: "I can swim in there"): inside a boat's dry hull or the sub's cabin (sea::dryHere, the boxes the
    // water is not drawn in) there is no sea: no swim, and a swim that drifted in lets go
    if (sea::dryHere(at.x, at.y, at.z, 0)) {
        static bool saidDry;
        if (!saidDry || ours) MT_LOG("swim: inside a boat's dry hull at %.0f %.0f %.0f: no swimming", at.x, at.y, at.z);
        saidDry = true;
        if (ours) leave(ch, cmc, false);
        breathe(false, dt); candidateSince = 0; return;
    }
    if (s.sea && !sea::list.empty()) sea::update(ch);
    // The one height model (2026-11-14): the game's flat surface for the body plus the game's own waves. The boats
    // float on the same one, so a swimmer and a boat stand at the same height in the same water.
    // the sea's level: the drawn one when we know it (the query answers the collision surface, which is higher)
    double baseZ = s.z;
    if (s.sea && sea::base != 0 && fabs(sea::base - s.z) < 500.0) {
        baseZ = sea::base;
        if (!saidBase) { saidBase = true; MT_LOG("sea: the drawn water is %.0f cm below the collision surface", s.z - sea::base); }
    }
    double surf = s.sea ? (sea::list.empty() ? baseZ + swell(at.x, at.y, t) : sea::surface(at.x, at.y, baseZ)) : s.z;
    double depth = s.sea ? floatDepth : kFresh;
    double line = surf - depth;
    uint8_t mode = get<uint8_t>(cmc + oMode);
    if (!ours) {
        breathe(false, dt);
        // seethru2 (18 Dec 2026, user: "when I drop in the water it takes a while till I'm in swim animation or floating; I
        // always dive"): a fall or jump in (going down faster than 2 m/s) is taken as the chest reaches the water -- the
        // capsule centre 10 cm over the float line, measured with the body's last float depth -- with no 0.15 s wait. Before,
        // it had to be 10 cm UNDER the line and then fell on for 0.15 s (1.5 m at 10 m/s), so every entry started as a dive.
        const double vzIn = get<Vec>(cmc + oVel).z;
        const bool plunging = mode == MOVE_Falling && vzIn < -200;
        const double lineIn = s.sea ? surf - (floatDepth > 0 ? floatDepth : kDepth) : line;
        bool candidate = (mode == MOVE_Walking || mode == MOVE_Falling || (gutMode && mode == MOVE_Swimming)) && (plunging ? at.z < lineIn + 10 : at.z < line - 10) && (!s.sea || seaHere(at));
        if (!candidate) { candidateSince = 0; return; }
        if (candidateSince == 0) candidateSince = t;
        // 0.15 s for the game to find its floor. After a pawn change (out of a vehicle, a spawn) it waits 0.5 s -- but
        // only while the character is on its feet: a fall into the water is the one moment we want to take over at once
        // (2026-11-14: the swimmer fell a metre and a half into the sea before the swim took over)
        // 2026-11-19: and 0.35 s after any pawn change or seat exit, falling or not. The game re-initialises the character
        // then (the seat lets go, the exit montage, the collision with the vehicle it left), and every swim-related crash
        // of 16-19 Nov came 1-3 s after a takeover that followed a seat exit, a spawn or a jump out.
        // 2026-11-19 23:43: 0.35 s was too short -- a teleport out of the tug's seat into the sea took over 1 s later and
        // the game crashed ~2 s on (same game frames as 17 Nov 20:44/21:11). Wait 2 s after any pawn change or jump.
        // 2026-11-20 16:47: crash (stack = 19 Nov 12:37's) ~2 s after the game teleported the player out of the submarine into
        // the sea -- the 12:37 one also followed an eject (a rental speedboat taken away). The game is still settling an
        // ejected character at 2 s: wait 4.
        if (t - pawnChangedAt < 4.0 && mode == MOVE_Falling && at.z < lineIn) {
            // seethru2: the 4 s crash guard after a seat exit stays, but the body no longer sinks through it (a jump off a
            // boat went metres down): only its fall speed is written (still the game's Falling mode, no mode change),
            // braked to a stop under the water and then floated up toward the chest line
            Vec bv = get<Vec>(cmc + oVel);
            bv.z = bv.z < 0 ? bv.z * (std::max)(0.0, 1 - dt * 6) : bv.z;
            bv.z = (std::max)(bv.z, clampd((lineIn - at.z) * 2.0, 0, 200));
            if (nanguard::okD("swimmer velocity", &bv.x, 3, 1e6)) wr(cmc + oVel, &bv, sizeof bv);
        }
        if (t - candidateSince < (plunging ? 0.0 : 0.15) || t - pawnChangedAt < 4.0 || t - leftAt < 0.5) return;
        // The character can still stand on a vehicle the game destroyed (a spawn at BoaterTown drops the player off the
        // vehicle it just destroyed). The game reads that base when the movement mode changes -- the crash of 12/13 Nov.
        // Clear it, and let the game re-sweep the floor in a frame of falling before we fly.
        clearDeadBase(cmc);
        if (mode != MOVE_Falling) {
            setMode(cmc, MOVE_Falling);
                    return;
        }
        {
            flyWas = get<float>(cmc + oFly);
            swimSince = t;
            ours = true;
            swimCmc = refOf(cmc);
            if (!montagesTried) loadMontages();
            { Vec iv = get<Vec>(cmc + oVel); SeaWakeSplash(at.x, at.y, -iv.z);    // wake3: the splash going in (impact speed)
              // seethru2: the plunge -- a jump (4-8 m/s) dips 0.5-1 m, a big fall up to 3 m, braked evenly, then floats up
              const double vi = -iv.z;
              entryRise = false; pinOn = false;
              if (vi > 200) { const double dip = clampd(vi / 8, 50, 300); entryVz = -vi; entryDecel = vi * vi / (2 * dip); }
              else { entryVz = 0; entryRise = at.z < line - 30; } }
            MT_LOG("swimming at %.0f %.0f (%s, surface %.0f, base %s)", at.x, at.y, s.sea ? "sea" : s.river ? "river" : "lake", surf,
                   oMoveBase >= 0 && get<uintptr_t>(cmc + oMoveBase) ? (alive(get<uintptr_t>(cmc + oMoveBase)) ? "alive" : "destroyed") : "none");
            setMode(cmc, MOVE_Flying);
            // 2026-11-12, "the swimming animation doesn't instantly activate": no dive-in one-shot here -- it starts from
            // standing, and by the time we see the water the player is already in it. The loop starts this frame.
            oneShotEnd = 0;
            playing = A_None;
            {
                uintptr_t mesh = oCharMesh >= 0 ? get<uintptr_t>(ch + oCharMesh) : 0;
                {
                    std::string mine = meshSkeleton(mesh), theirs = skeletonOf(montage[A_Tread]);
                    if (!mine.empty() && !theirs.empty() && mine != theirs)
                        MT_LOG("swim: the montage is on the skeleton %s but this character has %s -- the animation will not show",
                               theirs.c_str(), mine.c_str());
                    else if (!mine.empty())
                        MT_LOG("swim: the character and the montage are on the same skeleton (%s)", mine.c_str());
                }
                readRot(mesh, oMeshRot, meshBase);
                meshRef = refOf(mesh);
                tiltPitch = tiltRoll = 0;
                floatDepth = floatDepthFor(ch, at.z);
                floatBase = floatDepth;   // r4: the chest nudge stays within 40 cm of this
                capShrink(ch);            // after the float line: it is measured off the standing body
                if (oFallDist >= 0) { float zero = 0; wr(ch + oFallDist, &zero, 4); }  // no fall damage for the dive
            }
            TRACE("the takeover: the mode and the montage");
            aimAt(ch, at.z > line - 30, 0);
            play(ch, at.z > line - 30 || entryVz < 0 || entryRise ? A_Tread : A_Dive);   // seethru2: an entry treads, never dives
        }
        return;
    }
    if (mode != MOVE_Flying) {  // the game took the movement back
        capRestore(ch, false);
        ours = false;
        aimEnd(ch);
        play(ch, A_None);
        wr(cmc + oFly, &flyWas, sizeof flyWas);  // cmc is this frame's and the swim's own (checked above)
        restoreLean();
        swimCmc = {};
        return;
    }
    clearDeadBase(cmc);  // the vehicle under the player can be destroyed while they swim
    bool atTop = at.z > line - 30, under = at.z + 70 < surf;  // head ~70 cm over the capsule centre
    breathe(under, dt);
    // The splash: the game's own water spray, where the swimmer breaks the water. It is spawned at the drawn surface
    // (the wave's own height), so it sits in the water the player sees.
    if (atTop && kSprayEvery > 0 && t - lastSpray > kSprayEvery) {
        lastSpray = t;
        TRACE("the spray");
        double t0 = nowS();
        spawnSpray(ch, at, surf);
        sprayCost += nowS() - t0;
        sprayCount++;
        if (sprayCount >= 20) {
            MT_LOG("swim: %.0f splashes so far, %.2f ms of game-thread time for them", sprayCount, sprayCost * 1000);
            sprayCount = sprayCost = 0;
        }
    }
    // the height model in numbers, once a second: the waves have to move (2026-11-14: they stood still)
    static double lastHeightLog;
    if (t - lastHeightLog > 1.0) {
        lastHeightLog = t;
        MT_LOG("swim: the water here is %.0f (the game's %.0f + the waves %+.0f, clock %s %.1f), the float line %.0f, the swimmer at %.0f",
               surf, s.z, surf - s.z, sea::clock, sea::t, line, at.z);
    }
    if (stamina < 0) stamina = kStamina;
    // lean with the water
    if (s.sea && !sea::list.empty() && rotOk && (kLean > 0 || kBodyPitch != 0 || kHeadRise > 0)) {
        uintptr_t mesh = oCharMesh >= 0 ? get<uintptr_t>(ch + oCharMesh) : 0;
        uintptr_t cap = oCap >= 0 ? get<uintptr_t>(ch + oCap) : 0;
        if (mesh && mesh == meshRef.o && same(meshRef)) {
            double gx, gy;
            sea::slope(at.x, at.y, gx, gy);
            double cr[3];
            readRot(cap, oCapRot, cr);
            double yaw = cr[1] * 3.14159265358979 / 180.0, c = cos(yaw), s = sin(yaw);
            double aF = gx * c + gy * s;   // the slope along the way the character faces
            double aR = -gx * s + gy * c;  // and to the right
            double p = -atan(aF) * 57.29577951308232, r = atan(aR) * 57.29577951308232;
            if (fabs(p) > kLean) p = p > 0 ? kLean : -kLean;
            if (fabs(r) > kLean) r = r > 0 ? kLean : -kLean;
            if (kHeadRise > 0 && !underwaterAnim(playing)) {   // r4: head up at the surface, measured
                if (mesh != poseMesh) { poseMesh = mesh; poseAxis = -1; posePhase = 0; posePhaseAt = t; poseAngle = 0; }
                double hz = 0, pz = 0;
                const bool want = poseAxis == -1 || (poseAxis >= 0 && t - poseCtlAt > 0.25);   // the bones are read only when needed
                const bool bones = want && boneZ(mesh, nHead, hz) && boneZ(mesh, nPelvis, pz);
                if (bones && poseAxis == -1) {   // find the axis: a baseline, then pitch, then roll
                    if (t - posePhaseAt > 0.4) {
                        const double d = hz - pz;
                        if (posePhase == 0) { poseBase0 = d; posePhase = 1; }
                        else if (posePhase == 1) { poseTestP = d; posePhase = 2; }
                        else {
                            const double gP = poseTestP - poseBase0, gR = d - poseBase0;
                            if (fabs(gP) < 2 && fabs(gR) < 2) {
                                poseAxis = -2;
                                MT_LOG("swim pose: no axis of the mesh moves the head over the pelvis (pitch %+.1f cm, roll %+.1f cm for 12 deg) -- the crawl animation keeps the body flat; nothing turned", gP, gR);
                            } else {
                                poseAxis = fabs(gP) >= fabs(gR) ? 0 : 2;
                                poseSign = (poseAxis == 0 ? gP : gR) > 0 ? 1 : -1;
                                MT_LOG("swim pose: head-up is the mesh's %s, sign %+d (12 deg moved head minus pelvis: pitch %+.1f cm, roll %+.1f cm; flat it was %.1f cm)",
                                       poseAxis == 0 ? "PITCH" : "ROLL", poseSign, gP, gR, poseBase0);
                            }
                        }
                        posePhaseAt = t;
                    }
                    if (posePhase == 1) p += 12; else if (posePhase == 2) r += 12;   // the test turn
                } else if (poseAxis >= 0) {
                    if (bones && t - poseCtlAt > 0.25) {   // the controller: head poseRise over the pelvis
                        poseCtlAt = t;
                        const double err = kHeadRise - (hz - pz);
                        poseAngle += poseSign * err * 0.4;
                        poseAngle = poseAngle < -10 ? -10 : poseAngle > 45 ? 45 : poseAngle;
                        double cz;
                        if (kChestAbove > -900 && boneZ(mesh, nChest, cz)) {   // the chest just over the water
                            floatDepth += (cz - (surf + kChestAbove)) * 0.3;
                            floatDepth = floatDepth < floatBase - 40 ? floatBase - 40 : floatDepth > floatBase + 40 ? floatBase + 40 : floatDepth;
                        }
                        if (t - poseSaidAt > 3) {
                            poseSaidAt = t;
                            MT_LOG("swim pose: %s %+.1f deg, head %.0f, pelvis %.0f (head %+.0f cm over it, want %.0f), chest %.0f, water %.0f, float depth %.0f (measured %.0f)",
                                   poseAxis == 0 ? "pitch" : "roll", poseAngle, hz, pz, hz - pz, kHeadRise, boneZ(mesh, nChest, cz) ? cz : 0.0, surf, floatDepth, floatBase);
                        }
                    }
                    if (poseAxis == 0) p += poseAngle; else r += poseAngle;
                }
            } else if (kBodyPitch != 0 && !underwaterAnim(playing)) {   // the old fixed angle, with HeadRise=0
                const bool yawed = fabs(fabs(meshBase[1]) - 90) < 15;
                if (yawed) p += kBodyPitch; else r += kBodyPitch;
            }
            double k = dt * 6 > 1 ? 1 : dt * 6;
            tiltPitch += (p - tiltPitch) * k;
            tiltRoll += (r - tiltRoll) * k;
            double v[3] = {meshBase[0] + tiltPitch, meshBase[1], meshBase[2] + tiltRoll};
            TRACE("the lean");
            writeRot(mesh, oMeshRot, v);
        }
    }
    bool sprint = (k & 4) && stamina > 0;
    stamina = clampd(stamina + (sprint ? -dt : dt * 0.5), 0, kStamina);
    float fly = (float)(kSpeed * (sprint ? kSprint : 1));
    TRACE("the fly speed");
    wr(cmc + oFly, &fly, sizeof fly);
    // a beach or ramp pushed us up out of the water. Measured against the higher of the wave line and the still-water line
    // (2026-11-20, "the animation comes and goes": a swell trough dropped the wave line 30-40 cm under the swimmer, the
    // swim let go mid-ocean -- "walked out of the water" every 10-60 s -- and took over again half a second later)
    if (at.z > (line > baseZ - depth ? line : baseZ - depth) + 60) { leave(ch, cmc, false); return; }
    if (wantJump && atTop && !blackedOut && t - swimSince > 1) {  // not in the first second: the in-and-out flicker
        uintptr_t cap = oCap >= 0 ? get<uintptr_t>(ch + oCap) : 0;
        double cr[3] = {0, 0, 0};
        if (cap) readRot(cap, oCapRot, cr);
        Climb c = somethingToClimb(ch, at, cr[1], s.z > surf ? s.z : surf);
        if (c.kind) { leave(ch, cmc, true, &c); return; }
        static double saidAt;
        if (t - saidAt > 2) { saidAt = t; MT_LOG("swim: Space at the surface, nothing within reach to climb onto (face a quay or a deck under ~3 m) -- staying in the water"); }
    }
    double ride = (s.sea && !sea::list.empty()) ? sea::rate(at.x, at.y) : 0;  // the water's own motion here
    Step st = vertical(at.z, line, (k & 1) != 0, (k & 2) != 0, blackedOut, !s.sea, ride);
    // seethru2: the entry plunge, then a spring up to the surface (no slow drift). Any key, the gut or a blackout ends it.
    if ((k & 3) || gutMode || blackedOut || !s.sea) { entryVz = 0; entryRise = false; }
    if (entryVz < 0) {
        st.vz = entryVz + ride;
        entryVz = (std::min)(0.0, entryVz + entryDecel * dt);
        if (entryVz >= 0) entryRise = true;
    } else if (entryRise) {
        if (atTop) entryRise = false;
        else st.vz = clampd((line - at.z) * 2.5, 60, 250) + ride;
    }
    if (gutMode && !(k & 3)) st.vz = 0;   // the gut: neutral, no drift up into its roof
    gutKeys = k;
    Vec v = get<Vec>(cmc + oVel);
    v.z = st.vz;
    if (gutMode)   // the gut's currents (boats.cpp's swallow): eased toward the current's speed, never past it (a force would pile up)
        for (int i = 0; i < 3; i++) {
            double* c = i == 0 ? &v.x : i == 1 ? &v.y : &v.z;
            const double want = gutPush[i];
            if (want < 0 && *c > want) *c = (std::max)(want, *c + want * 3 * dt);
            if (want > 0 && *c < want) *c = (std::min)(want, *c + want * 3 * dt);
        }
    gutPush[0] = gutPush[1] = gutPush[2] = 0;
    // seethru4 (18 Dec 2026, user: "I start very fast but glide, instead of instant swimming"): the run/jump speed went into
    // the water with the body, and the flying mode keeps any speed over MaxFlySpeed (it only stops adding to it), so the
    // swimmer slid on for seconds. Horizontal speed over the swim speed now decays at 8/s (to swim speed in ~0.3-0.4 s).
    if (!gutMode) {
        const double hs = sqrt(v.x * v.x + v.y * v.y);
        if (hs > fly && hs > 1) {
            const double want = fly + (hs - fly) * exp(-8.0 * dt), k8 = want / hs;
            v.x *= k8; v.y *= k8;
        }
    }
    // seethru5 (18 Dec 2026, user: with W let go "I should go straight into a smooth floating position, not keep going
    // forward on momentum"): the flying mode barely brakes, so with no movement input the horizontal speed now dies at 6/s
    // (~95% gone in 0.5 s); the anim then picks treading water by itself (under 60 cm/s). Input = the movement's own
    // Acceleration (any binding, gamepad too), else WASD/arrows. Waves (vertical) and the river current (added below) act.
    if (!gutMode) {
        bool moving = (k & 8) != 0;
        if (oAccel >= 0) { const Vec a = get<Vec>(cmc + oAccel); moving = a.x * a.x + a.y * a.y > 1.0; }
        if (!moving) { const double d = exp(-6.0 * dt); v.x *= d; v.y *= d; }
    }
    if (s.river) { v.x += s.flow.x * dt * 2; v.y += s.flow.y * dt * 2; }  // the current carries you (eased, no snap)
    TRACE("the velocity");
    if (nanguard::okD("swimmer velocity", &v.x, 3, 1e6)) wr(cmc + oVel, &v, sizeof v);
    // seethru (18 Dec 2026, user: crests "not syncing up fast enough" -- the eased speed lagged the 3-4 m/s spectrum swell
    // by 20-70 cm, 13:05 log); seethru2 (user: the snap read as "teleporting", wants "a curvature"): at the surface the
    // body is now driven along its own smooth curve -- a critically damped spring (8 rad/s) toward the float line with the
    // water's own vertical speed fed forward, so it tracks the swell with ~2 cm of lag and no step. It starts from where
    // the body is and how fast it moves, so engaging it is seamless. Not while diving, rising from an entry, in the gut or
    // blacked out, nor over 80 cm off the line (a climb). [Swim] SurfacePin=0 turns it off.
    const bool pinNow = kSurfacePin && s.sea && !gutMode && !blackedOut && !(k & 1) && entryVz >= 0 && !entryRise &&
                        at.z > line - 30 && fabs(at.z - line) < 80 && dt > 0 && capFns() && fSetLoc;
    if (pinNow) {
        // smooth (23 Dec 2026): the spring only sets the vertical VELOCITY, from where the body really is; the movement
        // integrates it (it used to set the position too, a teleport each tick)
        if (!pinOn) pinV = v.z;
        pinZ = at.z;
        const double w = 8, h = (std::min)(dt, 0.05);
        pinV += (w * w * (line - pinZ) + 2 * w * (ride - pinV)) * h;   // semi-implicit Euler: stable at any frame rate here
        v.z = pinV;
        if (nanguard::okD("swimmer velocity", &v.x, 3, 1e6)) wr(cmc + oVel, &v, sizeof v);
    }
    pinOn = pinNow;
    double flat = sqrt(v.x * v.x + v.y * v.y);
    if (atTop && s.sea) SeaWakeSwimmer(at.x, at.y, v.x, v.y);   // wake3: a thin trail while swimming at the surface
    aimAt(ch, atTop, ride);
    double tE = nowS(); slowStage("the swimming itself", (tE - tD) * 1000);
    // How fast the swimmer turns (deg/s, + = right: UE's yaw grows clockwise seen from above), smoothed, for the turn lean.
    static double yawWas = 1e9, yawRate = 0;
    {
        uintptr_t cap = oCap >= 0 ? get<uintptr_t>(ch + oCap) : 0;
        double cr[3]; readRot(cap, oCapRot, cr);
        if (yawWas < 1e8 && dt > 0) {
            double d = cr[1] - yawWas;
            while (d > 180) d -= 360;
            while (d < -180) d += 360;
            yawRate += (d / dt - yawRate) * clampd(dt * 8, 0, 1);
        }
        yawWas = cr[1];
    }
    if (entryVz < 0 || entryRise) atTop = true;   // seethru2: an entry treads water, it is not a dive
    if (t < oneShotEnd) return;  // a dive-in / duck-dive / surfacing still running
    if (atTop && underwaterAnim(playing)) { oneShot(ch, A_Surface); return; }
    // Ctrl at the surface: the duck-dive, head first under (the vertical speed above already takes the body down)
    if (atTop && !underwaterAnim(playing) && base(playing) != A_DuckDive && (k & 1) && montageAlive(A_DuckDive)) { oneShot(ch, A_DuckDive); return; }
    Anim want;
    if (atTop) want = flat > 60 ? A_Crawl : A_Tread;
    else if (flat < 60 && fabs(v.z) < 120) want = A_Hover;   // still under water: hover
    else {
        // a turn leans in from 45 deg/s and lets go under 20 (no flicker between the stroke and the lean)
        bool turning = base(playing) == A_TurnL || base(playing) == A_TurnR ? fabs(yawRate) > 20 : fabs(yawRate) > 45;
        want = turning ? (yawRate > 0 ? A_TurnR : A_TurnL) : A_Dive;
    }
    play(ch, usable(want));
}

// The game's own water spray (NS_WaterSpray_Point), spawned at a point on the water.
static void spawnSpray(uintptr_t ch, Vec at, double surfZ) {
    if (!fSpawnNiagara || !niagaraCDO || oNiSys < 0 || oNiLoc < 0) return;
    if (!nSpray) {
        if (!softload::ready(ch, {L"/Game/Particles/Environment/Water/NS_WaterSpray_Point.NS_WaterSpray_Point"})) return;
        nSpray = loadAsset(L"/Game/Particles/Environment/Water/NS_WaterSpray_Point.NS_WaterSpray_Point");
        if (!nSpray) {  // the path may have moved in a game update: find it by name
            for (int i = 0, n = api->num_objects(); i < n; i++) {
                uintptr_t o = api->object(i);
                if (o && objName(o) == "NS_WaterSpray_Point" && kept(o)) { nSpray = o; break; }
            }
        }
        if (!nSpray) return;
        MT_LOG("swim: the water spray is loaded (%s)", objName(nSpray).c_str());
    }
    unsigned char p[0x80] = {0};
    if (oNiCtx >= 0) memcpy(p + oNiCtx, &ch, sizeof ch);
    if (oNiSys >= 0) memcpy(p + oNiSys, &nSpray, sizeof nSpray);
    if (oNiLoc >= 0) { double loc[3] = {at.x, at.y, surfZ}; memcpy(p + oNiLoc, loc, 24); }
    if (oNiScale >= 0) { double sc[3] = {1, 1, 1}; memcpy(p + oNiScale, sc, 24); }
    if (oNiDestroy >= 0) p[oNiDestroy] = 1;   // the spray destroys itself
    if (oNiActive >= 0) p[oNiActive] = 1;
    api->process_event(niagaraCDO, fSpawnNiagara, p);
}

static bool gameFocused() {
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}

// Every class, function and field swimming needs; false while any is missing. Asked again for up to 2 minutes: the
// Water module's classes are not always there the moment the engine is (2026-11-13 17:18: ready 3 s after start,
// "functions or fields not found", no swimming that session).
static void resolveExtra();  // the optional fields, looked up until they turn up

static bool resolveAll() {
    cChar = api->find_object("Class", "Character", "/Script/Engine");
    uintptr_t cCMC = api->find_object("Class", "CharacterMovementComponent", "/Script/Engine");
    uintptr_t cMove = api->find_object("Class", "MovementComponent", "/Script/Engine");
    cBody = api->find_object("Class", "WaterBody", "/Script/Water");
    cOcean = api->find_object("Class", "WaterBodyOcean", "/Script/Water");
    cRiver = api->find_object("Class", "WaterBodyRiver", "/Script/Water");
    fPawn = api->find_object("Function", "GetPlayerPawn", "GameplayStatics");
    gameplayCDO = api->find_object("GameplayStatics", "Default__GameplayStatics", "/Script/Engine");
    systemCDO = api->find_object("KismetSystemLibrary", "Default__KismetSystemLibrary", "/Script/Engine");
    fLoc = api->find_object("Function", "K2_GetActorLocation", "Actor");
    fBounds = api->find_object("Function", "GetActorBounds", "Actor");
    fBodyComp = api->find_object("Function", "GetWaterBodyComponent", "WaterBody");
    fSurface = api->find_object("Function", "GetWaterSurfaceInfoAtLocation", "WaterBodyComponent");
    fSetMode = api->find_object("Function", "SetMovementMode", "CharacterMovementComponent");
    // SetBase is declared on the movement component (MovementComponent / PawnMovementComponent); the character one
    // has no own copy, so the lookup failed there and a destroyed base could not be cleared (2026-11-14)
    fSetBase = api->find_object("Function", "SetBase", "CharacterMovementComponent");
    if (!fSetBase) fSetBase = api->find_object("Function", "SetBase", "PawnMovementComponent");
    if (!fSetBase) fSetBase = api->find_object("Function", "SetBase", "MovementComponent");
    fAnimInst = api->find_object("Function", "GetAnimInstance", "SkeletalMeshComponent");
    fPlay = api->find_object("Function", "Montage_Play", "AnimInstance");
    fStop = api->find_object("Function", "Montage_Stop", "AnimInstance");
    fIsPlaying = api->find_object("Function", "Montage_IsPlaying", "AnimInstance");
    fPath = api->find_object("Function", "MakeSoftObjectPath", "KismetSystemLibrary");
    fRef = api->find_object("Function", "Conv_SoftObjPathToSoftObjRef", "KismetSystemLibrary");
    fLoad = api->find_object("Function", "LoadAsset_Blocking", "KismetSystemLibrary");
    if (cChar) { oCMC = off(cChar, "CharacterMovement"); oCharMesh = off(cChar, "Mesh"); }
    if (fBounds) { oBOrg = off(fBounds, "Origin"); oBExt = off(fBounds, "BoxExtent"); }
    resolveExtra();
    if (fPlay) oPlayRet = off(fPlay, "ReturnValue");
    fGameState = api->find_object("Function", "GetGameState", "GameplayStatics");
    if (uintptr_t c = api->find_object("Class", "GameStateBase", "/Script/Engine")) oPlayers = off(c, "PlayerArray");
    if (uintptr_t c = api->find_object("Class", "PlayerState", "/Script/Engine")) oPawnOf = off(c, "PawnPrivate");
    if (cCMC) { oMode = off(cCMC, "MovementMode"); oFly = off(cCMC, "MaxFlySpeed"); oMoveBase = off(cCMC, "MovementBase"); }
    if (uintptr_t m = api->find_object("Class", "MTCharacterMovementComponent", "/Script/MotorTown")) gameSwims = off(m, "SwimmingSettings") >= 0;
    if (cMove) oVel = off(cMove, "Velocity");
    if (cCMC) oAccel = off(cCMC, "Acceleration");
    if (fSurface) {
        oSurfOut = off(fSurface, "OutWaterSurfaceLocation"); oSurfIncl = off(fSurface, "bIncludeDepth");
        oSurfVel = off(fSurface, "OutWaterVelocity"); oSurfDepth = off(fSurface, "OutWaterDepth");
    }
    return cChar && cCMC && cMove && cBody && fPawn && gameplayCDO && fLoc && fBodyComp && fSurface && fSetMode &&
           oCMC >= 0 && oMode >= 0 && oFly >= 0 && oVel >= 0 && oSurfOut >= 0;
}

// The optional things, looked up until they turn up: the engine loads its classes lazily, and a name that is not
// there yet stays "not there" forever if it is only asked for once. This runs on the plugin's own thread: a lookup
// walks every object in the game (2026-11-15: two seconds of it, and it must never happen on the game thread).
static void resolveAim() {
    if (oIkTarget < 0) {
        if (uintptr_t c = api->find_object("Class", "MTAnimInstance", "/Script/MotorTown")) {
            oIkHand = off(c, "bUseIK_HandR"); oIkLook = off(c, "bUseIK_Look"); oIkTarget = off(c, "IKEffector_HandR");
        }
    }
    if (oCompLoc < 0)
        if (uintptr_t c = api->find_object("Class", "SceneComponent", "/Script/Engine")) oCompLoc = off(c, "RelativeLocation");
    if (oHeldKey < 0) {
        uintptr_t c = api->find_object("Class", "MTCharacter", "/Script/MotorTown");
        uintptr_t st = api->find_object("ScriptStruct", "MTHoldingItem", "/Script/MotorTown");
        int held_ = c ? off(c, "Net_HoldingItem") : -1, key = st ? off(st, "ItemKey") : -1;
        if (held_ >= 0 && key >= 0) oHeldKey = held_ + key;
    }
    if (oLookClamp < 0) {
        if (uintptr_t st = api->find_object("ScriptStruct", "AnimNode_LookAt", "/Script/AnimGraphRuntime")) {
            oLookBone = off(st, "BoneToModify"); oLookEase = off(st, "InterpolationTime"); oLookClamp = off(st, "LookAtClamp");
        }
    }
    if (!aimWatched) {
        static const char* const update[] = {"BlueprintUpdateAnimation"};
        aimWatched = api->watch_functions(update, 1, aimTorch, nullptr) != 0;
    }
}
static void resolveExtra() {
    if (!nHead) nHead = (uint32_t)api->name_index("head");       // r4: the bones the pose is measured on (swim thread)
    if (!nPelvis) nPelvis = (uint32_t)api->name_index("pelvis");
    if (!nChest) nChest = (uint32_t)api->name_index("spine_03");
    if (oMoveBase >= 0 && oFallDist >= 0 && oCap >= 0 && oMeshRot >= 0 && oNetSeat >= 0 && oCarrier >= 0 && oLadder >= 0 &&
        oAttachParent >= 0 && aimWatched && oIkTarget >= 0 && oHeldKey >= 0 && oLookClamp >= 0 && oCompLoc >= 0) return;
    // what tells that the game holds the character (held()): MotorTown's own seat / carrier / ladder fields
    if (oNetSeat < 0 || oCarrier < 0 || oLadder < 0) {
        uintptr_t cMT = api->find_object("Class", "MTCharacter", "/Script/MotorTown");
        uintptr_t cMTMove = api->find_object("Class", "MTCharacterMovementComponent", "/Script/MotorTown");
        if (cMT) { oNetSeat = off(cMT, "Net_Seat"); oCarrier = off(cMT, "Net_CarrierCharacter"); }
        if (cMTMove) oLadder = off(cMTMove, "Ladder");
    }
    if (oAttachParent < 0) {
        uintptr_t cScene = api->find_object("Class", "SceneComponent", "/Script/Engine");
        if (cScene) oAttachParent = off(cScene, "AttachParent");
    }
    resolveAim();
    uintptr_t cCMC = api->find_object("Class", "CharacterMovementComponent", "/Script/Engine");
    uintptr_t cMesh = api->find_object("Class", "SkeletalMeshComponent", "/Script/Engine");
    uintptr_t cCap = api->find_object("Class", "CapsuleComponent", "/Script/Engine");
    if (cChar) {
        if (oFallDist < 0) oFallDist = off(cChar, "CurrentFallDistance");
        if (oCap < 0) oCap = off(cChar, "CapsuleComponent");
    }
    if (cCMC && oMoveBase < 0) oMoveBase = off(cCMC, "MovementBase");
    if (!fSetBase) {
        fSetBase = api->find_object("Function", "SetBase", "CharacterMovementComponent");
        if (!fSetBase) fSetBase = api->find_object("Function", "SetBase", "PawnMovementComponent");
        if (!fSetBase) fSetBase = api->find_object("Function", "SetBase", "MovementComponent");
    }
    if (cMesh && oMeshRot < 0) oMeshRot = off(cMesh, "RelativeRotation");
    if (cCap && oCapRot < 0) oCapRot = off(cCap, "RelativeRotation");
    // the game's own water spray, for the splash around the swimmer (2026-11-15: "nice waves around the player, small
    // effects of how it's cracking the water")
    if (!fSpawnNiagara) {
        fSpawnNiagara = api->find_object("Function", "SpawnSystemAtLocation", "NiagaraFunctionLibrary");
        niagaraCDO = api->find_object("NiagaraFunctionLibrary", "Default__NiagaraFunctionLibrary", "/Script/Niagara");
        if (fSpawnNiagara) {
            oNiCtx = off(fSpawnNiagara, "WorldContextObject");
            oNiSys = off(fSpawnNiagara, "SystemTemplate");
            oNiLoc = off(fSpawnNiagara, "Location");
            oNiRot = off(fSpawnNiagara, "Rotation");
            oNiScale = off(fSpawnNiagara, "Scale");
            oNiDestroy = off(fSpawnNiagara, "bAutoDestroy");
            oNiActive = off(fSpawnNiagara, "bAutoActivate");
            oNiPool = off(fSpawnNiagara, "PoolingMethod");
            oNiPreCull = off(fSpawnNiagara, "PreCullDistance");
            oNiRet = off(fSpawnNiagara, "ReturnValue");
        }
    }
    if (oMoveBase >= 0 && oFallDist >= 0 && oCap >= 0 && oMeshRot >= 0 && oNetSeat >= 0 && oCarrier >= 0 && oLadder >= 0 &&
        oAttachParent >= 0)
        MT_LOG("swim: everything optional is found now (the movement base, the fall distance, the rotation, seat/carrier/ladder/attachment)");
}

static DWORD WINAPI run(LPVOID) {
    if (!api->wait_engine(INFINITE)) return 0;
    int tries = 0;
    while (!resolveAll()) {
        if (++tries >= 120) { MT_LOG("FAILED: functions or fields not found after 2 minutes -- no swimming"); return 0; }
        Sleep(1000);
    }
    if (tries) MT_LOG("swim: everything found after %d s", tries);
    if (!fPlay || !fStop || !fAnimInst || oCharMesh < 0 || !systemCDO) MT_LOG("swim animations off: anim functions not found");
    if (!fSetBase || oMoveBase < 0)
        MT_LOG("swim: %s not found -- a destroyed movement base cannot be cleared",
               !fSetBase ? "SetBase" : "MovementBase");
    sea::declareSea();  // sea.ini: the wave set the mod wants (empty = the game's own)
    MT_LOG("swim: the flashlight aim %s", aimWatched && oIkTarget >= 0 && oHeldKey >= 0 && oCompLoc >= 0
           ? (oLookClamp >= 0 ? "is on" : "is on, but the hand keeps the game's 50 deg clamp") : "is waiting for the game's classes");
    if (kNative && gameSwims) MT_LOG("Swim ready: the game swims by itself (0.7.21) -- this part keeps only the swallow's gut and the swimmer's wake ([Swim] Native=1)");
    else MT_LOG("Swim ready: float %.0f cm under salt water, %.0f fresh; Ctrl dives, Space up/out, Shift faster%s", kDepth, kFresh,
                gameSwims ? " (Native=0: ours, over the game's own swim -- they will fight)" : "");
    bool spaceWas = false;
    for (int beat = 0;; beat++) {
        if (api->stopping()) return 0;   // the game is closing: this thread ends with it
        if (beat % (haveWater ? 1800 : 300) == 0 && api->game_thread_ready()) {  // 30 s (5 s until a world has water): levels stream
            scanWaters();
            api->run_on_game_thread([](void*) { findWaters(); }, nullptr);
        }
        if (montagesWanted && !montagesTried && beat % 6 == 0 && api->game_thread_ready())   // ~100 ms: the next montage
            api->run_on_game_thread([](void*) { loadMontageStep(); }, nullptr);
        if (beat % 300 == 0) {  // every 5 s, on this thread: the water's classes, the clock's subsystem, the fields
            sea::resolveClasses();
            sea::waterSubsystem();
            resolveExtra();
        }
        bool f = gameFocused(), space = f && typing::down(VK_SPACE);
        LONG k = (f && typing::down(kDiveKey) ? 1 : 0) | (space ? 2 : 0) | (f && typing::down(VK_SHIFT) ? 4 : 0);
        if (f) for (int vk : {(int)'W', (int)'A', (int)'S', (int)'D', VK_UP, VK_DOWN, VK_LEFT, VK_RIGHT}) if (typing::down(vk)) { k |= 8; break; }   // seethru5: a move key (fallback)
        InterlockedExchange(&keys, k);
        if (space && !spaceWas) InterlockedExchange(&jump, 1);
        spaceWas = space;
        if (haveWater && api->game_thread_ready() && !InterlockedCompareExchange(&queued, 1, 0)) api->run_on_game_thread(tick, nullptr);
        Sleep(16);
    }
}

static void demo() {
    auto closeTo = [](double a, double b) { return fabs(a - b) < 0.001; };  // "near" is a Windows keyword
    double d = kDive, r = kRise, dr = kDrift;
    kDive = 220; kRise = 260; kDrift = 60;
    bool ok = holdSpeed(-100, 0) == 400 && holdSpeed(0, 0) == 0 && holdSpeed(10, 0) == -40;
    ok &= closeTo(vertical(0, 0, true, false, false, false, 0).vz, -220);     // Ctrl dives, even from the surface
    ok &= closeTo(vertical(-500, 0, false, true, false, false, 0).vz, 260);   // Space swims up
    ok &= closeTo(vertical(-500, 0, false, false, false, true, 0).vz, 40);    // fresh water lifts less
    ok &= closeTo(vertical(-500, 0, true, false, true, false, 0).vz, 400);    // blacked out: up, whatever the keys
    ok &= closeTo(vertical(-10, 0, false, false, false, false, 0).vz, 40);    // at the surface: held to the line
    ok &= closeTo(vertical(-500, 0, false, false, false, false, 30).vz, 90);  // the water's own motion is ridden
    ok &= swell(0, 0, 0) == 0 || kSwell > 0;
    ok &= !alive(0);  // nothing is alive that is not there
    ok &= othersAnim(false, -50, 0, 200) == A_None && othersAnim(true, 150, 0, 200) == A_None;  // not swimming, or over the water
    ok &= othersAnim(true, -55, 0, 200) == A_Crawl && othersAnim(true, -110, 0, 0) == A_Tread;  // a swell does not dive it
    ok &= othersAnim(true, -300, 0, 200) == A_Dive && othersAnim(true, -300, 0, 0) == A_Hover;
    ok &= beamPitch(true, 80, 0) == 0 && beamPitch(true, 300, 100) == 0 && beamPitch(false, 60, 0) == 0;   // swell, drift: level
    ok &= closeTo(beamPitch(false, -600, 0), -90) && closeTo(beamPitch(true, -600, 600), -45) && closeTo(beamPitch(false, 300, 300), 45);
    Vec tip = aimPoint(Vec{0, 0, 0}, 90, 0);
    ok &= closeTo(tip.x, 0) && closeTo(tip.y, 20000) && closeTo(tip.z, 0);
    ok &= base((Anim)(A_N + A_Crawl)) == A_Crawl && underwaterAnim((Anim)(A_N + A_Hover));
    ok &= !same(Ref{}) && !refOf(0).o;  // an empty Ref never matches, so nothing is written through it
    kDive = d; kRise = r; kDrift = dr;
    if (!ok) MT_LOG("SELF-CHECK FAILED: swim");
}

extern "C" int SwimIsSwimming() { return ours || nativeNow ? 1 : 0; }   // 0.7.21: the game's own swim counts too
extern "C" int SwimKeys() { return ours ? gutKeys : gutMode ? (int)(keys & 7) : 0; }   // in the gut even while the game swims
extern "C" void SwimGutPush(double x, double y, double z) { gutPush[0] = x; gutPush[1] = y; gutPush[2] = z; }
extern "C" void SwimGutMode(int on) { if (gutMode != (on != 0)) MT_LOG("swim: gut mode %s", on ? "on" : "off"); gutMode = on != 0; }

int SwimInit(const MtApi* a) {
    if (!attach(a)) return 1;
    if (iniDisabled(INI)) return 0;
    demo();
    kDepth = iniNum(INI, L"Swim", L"FloatDepth", 60);
    kFresh = iniNum(INI, L"Swim", L"FreshFloatDepth", 72);
    kSpeed = iniNum(INI, L"Swim", L"Speed", 300);
    kSprint = iniNum(INI, L"Swim", L"SprintScale", 1.6);
    kStamina = iniNum(INI, L"Swim", L"Stamina", 20);
    kJump = iniNum(INI, L"Swim", L"JumpOut", 900);
    kClimbDown = iniNum(INI, L"Swim", L"ClimbDown", 250);
    kClimbReach = iniNum(INI, L"Swim", L"ClimbReach", 200);
    kDive = iniNum(INI, L"Swim", L"DiveSpeed", 220);
    kRise = iniNum(INI, L"Swim", L"RiseSpeed", 260);
    kDrift = iniNum(INI, L"Swim", L"Drift", 60);
    kOxygen = iniNum(INI, L"Swim", L"Oxygen", 60);
    kSwell = iniNum(INI, L"Swim", L"Swell", 90);
    // Where the water sits on the body, as a fraction of the body's height from the feet. Breath of the Wild floats at
    // 78% (its water_effective_height 1.4 of a 1.8 body), Skyrim at 90% (fSwimHeightScale 0.9). 0.78 is the chest.
    kWaterLine = iniNum(INI, L"Swim", L"WaterLine", 0.78);
    // The lean with the wave, in degrees. The games heave without tilting (Valheim zeroes the angular velocity,
    // BotW stiffens pitch and roll), so this is off unless it is asked for.
    kLean = iniNum(INI, L"Swim", L"Lean", 0);
    kBodyPitch = iniNum(INI, L"Swim", L"BodyPitch", 0);
    kHeadRise = iniNum(INI, L"Swim", L"HeadRise", 30);      // r4: cm of head over pelvis at the surface; 0 = off
    kSurfacePin = iniNum(INI, L"Swim", L"SurfacePin", 1) != 0;
    kChestAbove = iniNum(INI, L"Swim", L"ChestAbove", 5);   // r4: cm of chest over the water; -999 = leave the depth alone
    kTrace = iniNum(INI, L"Swim", L"Trace", 0);   // every frame says what it is about to do (a crash says which)
    kAnim = iniNum(INI, L"Swim", L"Animation", 1);   // 0 = no montage at all: the body glides upright
    // The splash (the game's own water spray around the swimmer) is off for now: the user, 2026-11-15, "splashes is
    // very odd for the time being, let's drop it for now". Set SprayEvery to a number of seconds to bring it back.
    kSprayEvery = iniNum(INI, L"Swim", L"SprayEvery", 0);
    kDiveKey = (int)iniNum(INI, L"Swim", L"DiveKey", VK_CONTROL);
    kCapRadius = iniNum(INI, L"Swim", L"SwimRadius", 32);      // 9 Dec 2026: the swimmer's hitbox; SwimHalfHeight 0 = off
    kCapHalf = iniNum(INI, L"Swim", L"SwimHalfHeight", 50);
    kNative = iniNum(INI, L"Swim", L"Native", 1) != 0;
    kOrbit = (std::max)(0.0, iniNum(INI, L"Swim", L"WaveOrbit", 1));     // drift: the swell's orbital motion carries the swimmer
    kDriftSw = (std::max)(0.0, iniNum(INI, L"Swim", L"WaveDrift", 1));   // drift: the Stokes drift (the mean push with the waves)
    kRideSw = (std::max)(0.0, iniNum(INI, L"Swim", L"WaveRide", 1));     // drift: the swell's rise fed into the game's float
    kGutNative = iniNum(INI, L"Swim", L"GutNative", 1) != 0;   // polish 23 Dec: the game swims in the gut (0 = our own fly-swim there)
    kDryHullWalk = iniNum(INI, L"Swim", L"DryHullWalk", 0) != 0;   // 0.7.21: the game's own swim in open water (0 = ours, as on 0.7.20)
    CloseHandle(CreateThread(nullptr, 0, run, nullptr, 0, nullptr));
    return 0;
}
}  // namespace swim
