// ---- fishing nets (20 Dec 2026, v5 design: dc_work/fishing/FISHING_DESIGN.md) ----
// The user: a net crane attachment for any boat, toggled like Maja's bull bars. The catch stays IN the net (it fills,
// visibly); hauled, it hangs as one sack on the hook and the next press releases it: the sack falls where it is and is the
// cargo -- one load of the zone's Fresh Fish, delivered at the docks. The net drags the boat, more as it fills; its edge
// spreads on the water and the floats ride the waves.
//
//   crane   BP_BT_NetCrane: a free-placed vehicle attachment (Items row, ItemType VehicleAttachment, boats only) with
//           MTInteractable InteractionParams [ToggleLight "Fishing net: out / in / release catch"] (ONE entry since
//           21 Dec AC: two opened a choice list on the first press) and an MTLightControl. The entry flips the game's own
//           replicated Net_bLightOn; every flip is one PRESS, read by the net's state: home -> deploy, out -> haul,
//           hauled with a sack -> drop it. Each press is told on screen (notice()). The blueprint has no graph; the components Slew, S1, S2, S3 are posed
//           here on every machine from that state.
//   catch   authority only: while out at trawl speed the net fills (fill 0..1 of one sack); each second of catch counts for
//           the region under the boat: Coastal (< DeepFrom), Reef (shallow, in a [Fishing.Reefs] circle), Deep (>=
//           DeepFrom). The sack is the region with the most catch. No deploy in water under MinDepth.
//   drop    a press while the sack hangs on the hook (fill >= MinDropFill), in whatever pose the crane is in: the sack
//           is RELEASED there. It becomes one cargo actor of that region's row (Net_CargoKey written, Net_Weight = 150 +
//           450 x fill kg) spawned at the hook with physics on (Net_bEnableSimulation + OnRep, the treasure items' way) and
//           falls wherever it is -- deck, cargo bed or sea. No automation, no placement: handling it is the player's job
//           (user, 20 Dec 2026). The net is empty again and the crane folds.
//   water   v7: ONE net actor (origin = the headline's middle) attached to the crane, NetOut cm astern of the hook on the
//           surface, the arm slewed to the boat's stern (sternSlew) whichever way the crane was placed; floats one instanced component riding sea::surface(x, y, sea::base); warps two components hook ->
//           doors; the catch a growing sack in the cod end. Updated at 5 Hz (20 Hz while the crane moves).
//   drag    dragScale(v): forward drag x (1 + per deployed crane DragEmpty + DragFull x fill), capped at DragMax.
//           Several cranes stack: up to MaxCranes count, the i-th fills at StackFalloff^i.
//   levers  23 Dec 2026 (Slide's attachments): the authority adds four invisible, replicated MTVehicleDoorComponents per
//           crane to the boat (socket name BTNET<slot>_A/L/E/D); a click moves the door, the game replicates
//           Net_DoorProgress, and every machine poses the crane and the net from the four door states (arm out, net
//           lowered, net expanded, deploy-all). The old ToggleLight presses on the attachment are gone.
//   panel   23 Dec c: the controls are in the plugin's own on-screen DECK CONTROLS list (deck_ui.hpp; see "the deck
//           controls" below), shared with anchor.hpp and the dive compressor. The driver seat's list (first try) and the
//           deck control panel seat (23 Dec b) both failed in game.
// Off unless plugins\fishing.ini [Fishing] Enabled=1. Hooks in boats.cpp: dc_work/fishing/fish_hook.py (4 lines).

namespace fishing {

static const wchar_t* FINI = L"fishing.ini";
static bool kOn = false, kRead = false;
static std::wstring kCraneClass = L"BP_BT_NetCrane";
static double kDeployS = 4.0, kHaulS = 4.0, kRetractS = 5.0, kFoldS = 4.0;
// v9 sequence (user, 21 Dec AE): unfold -> the bundle hangs on the hook -> lowered straight down under the surface ->
// only then it opens into the towed net; haul: closes back into the bundle -> reeled up to the hook -> the crane folds
static double kLowerS = 3.0, kOpenS = 6.0, kCloseS = 5.0, kReelS = 3.0, kHangS = 1.2, kBundleDepth = 120, kOpenSpeed = 70;   // cm/s ahead to unfold
static double kFillSeconds = 300;          // one full sack at the base rate, one crane
static int kMaxCranes = 3;
static double kStackFalloff = 0.85;
static const double kMinDropFill = 0.01;   // 27 Dec (user): any catch can be released, a small one is a light, cheap sack; under 1 % the net is empty
static double kDragEmpty = 0.35, kDragFull = 0.80, kDragMax = 3.0;
// 27 Dec (user): no speed window -- the faster the tow, the faster it fills, up to twice the FillSeconds rate at 18 km/h
static double speedGain(double cmS) { return (std::min)(cmS / 250, 2.0); }
static double kMinDepth = 600, kMinDepthRoll = 250, kDeepFrom = 6000;
static double kPitchSign = -1;             // Blender theta about Y -> UE pitch (untested sign)
static double kNetOut = 1000;              // cm the headline trails behind the hook
static std::wstring kNetMesh = L"/Game/DC/BoaterTown/Fishing/SM_BT_TrawlNet.SM_BT_TrawlNet";
static std::wstring kFloatMesh = L"/Game/DC/BoaterTown/Fishing/SM_BT_NetFloat.SM_BT_NetFloat";
static std::wstring kWireMesh = L"/Game/DC/BoaterTown/Fishing/SM_BT_WireRope.SM_BT_WireRope";
// v6 (21 Dec 2026): the skinned net (SK_BT_TrawlNet) is NOT used: posing its 32 bones every tick (plus re-hanging every
// crane's hook every tick) took the game to 9 fps in deploy AA. The net is one static mesh attached to the crane, floats one instanced component, warps two components.
static const char* kRows[4] = {"FreshFish", "FreshFishReef", "FreshFishDeep", "GiantShark"};   // 3 = the giant shark (26 Dec, shark_roll.hpp): not a region
static const wchar_t* kRegionW[3] = {L"Coastal", L"Reef", L"Deep"};
static std::wstring kRowClass[4], kSackMesh[4];
struct Circle { double x, y, r, mul; };
static std::vector<Circle> kReefs, kHotspots;
// headline float spots and door positions in net space (cm): fish_models.headline_points / DOORS (UE axes)
static const int NFLOAT = 11;
static double kFloatP[NFLOAT][3];
static const double kHookAt = 35, kThroat = 35 + 80, kShackle = 35 + 101.9, kWarpSide = 5.5;   // AG: the swivel's two warp eyes (fish_models EYE_*)   // cm under the tip sheave: block top, hook
                                                                          // throat, the shackle the warps hang from   // cm under the tip sheave: the hook block's top, and its hook's throat
// crane7 (25 Dec 2026, user: "from the last arm's tip ONE rope goes down to a ring, the hook hangs from it and the two net
// lines extend from that point"): the hook gear's geometry, cm at crane scale 1. at = the whip's length (tip sheave -> the
// gear's origin, where the line enters its eye); throat = where the bundle / sack hangs, under the tip; eyeY / eyeZ = the
// two net-line eyes in the gear's own frame (+-Y, eyeZ under its origin). New = SM_BT_NetHookRing (fish_models
// hook_ring(), used once it ships), old = SM_BT_NetHook (the AG swivel under the hook). hook_check.py mirrors both.
struct HookGeo { double at, throat, eyeY, eyeZ; double shackle() const { return at + eyeZ; } };
static const HookGeo kGeoOld{kHookAt, kThroat, kWarpSide, kShackle - kHookAt};
static const HookGeo kGeoNew{60, 60 + 74, 7.66, 28.43};
static std::wstring kHookRingMesh = L"/Game/DC/BoaterTown/Fishing/SM_BT_NetHookRing.SM_BT_NetHookRing";
static const double kSheaveUp = 6;   // the tip sheave's centre over tipLocal's point (fish_models: sheave at L3 + 5, tip at L3 + 11)
static const double kFloatTau = 0.5, kFloatReach = 50;   // floats: easing (s) and how far off the headline (net cm) a wave may take them
// the tow (v8): rope stiffness (rad/s) and damping (pulls only), water drag a = -(lin + quad |v|) v, the floats' hold on
// the sea, how fast the net turns to its tow point, and how far the hook block swings for a given tension
static double kRopeW = 8, kRopeZeta = 0.9, kDragLin = 0.4, kDragQuad = 0.004, kBobW = 7, kBobZeta = 0.8, kYawRate = 2.5,
              kSwing = 900, kHookTau = 0.35;
static const double kTowStepM = 2, kTowStepDeepM = 5, kTowDeepFromM = 10, kTowMaxM = 99;   // crane2 round 3: the net depth's - / + step and its hard top (m)
static double kTowClear = 300, kTowRopeMax = 2.0, kTowWinch = 150, kTowDragPerM = 0.05;   // cm over the floor, x the net's rope, cm/s, drag +5 %/m
static double kPendDamp = 1.2;   // 1/s: [Fishing] PendulumDamping, the hanging gear's damping (crane2)
static double kNetMass = 120, kCraneMass = 450, kTowMaxG = 0.25;   // tow force = kNetMass x size^2 x (1 + 2 fill) x rope
                                                                  // tension, at the shackle; the crane's weight at its base
#include "catch_swing.hpp"
#include "shark_roll.hpp"
static SharkRule kShark;
static double rnd01() { static std::mt19937 g{std::random_device{}()}; return std::uniform_real_distribution<double>(0, 1)(g); }
static const double kDoor[2][3] = {{300, -240, -200}, {300, 240, -200}};

// poses: section directions phi (deg from up, + = forward) -- fish_models.POSES, the same numbers as showreel4
static const double P_FOLD[3] = {0, 180, 0}, P_TRAWL[3] = {-35, 285, -120}, P_LIFT[3] = {-15, 320, -20},
                    P_OVER[3] = {-5, 360, 40}, P_STOW[3] = {-5, 390, 0}, P_FOLD2[3] = {0, 540, 0};

enum State { STOWED, DEPLOYING, FISHING, HAULING, RETRACTING, HOLDING, FOLDING };
static const char* kStateName[] = {"home", "deploying", "fishing", "hauling", "retracting", "holding the catch", "folding"};
struct Crane {
    Ref actor{};
    uintptr_t light = 0, slew = 0, s[3] = {0, 0, 0};
    State st = STOWED;
    double phi[3] = {0, 180, 0}, psi = 0;
    double fill = 0, region[3] = {0, 0, 0};   // the catch: share of a sack, and seconds of catch per region
    bool lastOn = false, seen = false;        // Net_bLightOn as last read: a flip is a press
    uintptr_t hook = 0;                       // the hook block (component "Hook"), hung plumb
    double foldFrom[3] = {0, 540, 0};         // the pose the fold starts from
    Ref net{}, sack{}, rig{};                 // rig (AH): an unscaled actor at the net's point holding floats, warps, catch                        // the net in the water and the carried sack: both attached to the crane
    uintptr_t floatsIsm = 0, catchC = 0;      // components of the net rig (crane7: the net lines moved to `lines`)
    int catchRegion = 0, catchShown = -1;
    double catchSc = -1;
    uintptr_t board = 0; double boardAt = -1, trawledS = 0; bool saidFull = false;   // AJ: the catch board on the crane
    uintptr_t bag = 0;                        // the BP's folded net bundle (component "Bag"): shown only when the net is home
    uintptr_t gauge = 0; double gaugeRoll = 1e9, gaugeAt = -1;   // AL: the load gauge's needle (component "Gauge")
    uintptr_t partLight = 0;                  // AM: the boat-side switch: its Net_LightColor carries the authority's fill
    double armK = 0, lowK = 0, blend = 1;     // levers (23 Dec): arm out 0..1, bundle lowered 0..1, lower-blend after a close
    bool lastE = false, wasOpen = false, toldShallow = false;
    int kind = 0;                             // AP: 0 net crane, 1 big trawler net crane (x2.5, net x4), 2 roll net (drum, no arm)
    bool netSaid = false;
    double psiFrom = 0;
    // v8 towed net (deploy AD): the net is its own body on a rope from the hook's shackle (world space, cm, cm/s)
    Vec np{}, nv{}, lastS{}, hd{0, 0, -1};    // net headline middle, its velocity, the shackle last tick, the hook's hang
    double nyaw = 0, rope = 0, scNow = -1, tension = 0, towAt = -1, hdAt = -1, floatsAt = -1, ropeR = 0;
    bool towLive = false;
    double size = 1;                          // net size (v9): by the boat it is fitted to (NetSize, else 2x the beam)
    Vec npFrom{};
    double openNow = 0, openFrom = 1;
    Vec scNow3{-1, -1, -1};
    double openK = 0;
    int64_t vid = -1; int slot = -1; bool repose = false;          // AK: which boat (Net_VehicleId) and attachment part it is -- survives a respawn // how far it has unfolded (only while the boat moves ahead); "drive to open" told                   // the net mesh's scale as last set (per axis: it unfolds along its axes)         // how far the net is spread now / when the haul began                             // where the bundle was when the reel-up began
    uintptr_t netMesh = 0;                    // the net actor's own mesh component (hidden while it is a bundle)                    // a flip waiting out its 0.8 s before it counts as a press                       // the slew when the last move began (it turns the arm to the boat's stern)
    double floatZ[NFLOAT + 1] = {}, floatAt = -1; // floats' smoothed heights (net space) and when they were last set
    double t0 = 0, nextUpd = 0, saidAt = 0;   // real-time state clock (v6: the old dt sum ran 7x slow at 9 fps), throttle
    Ref lines{};                              // crane7: ONE free actor holding the whip and both net lines (components, world-placed)
    uintptr_t lineC[3] = {0, 0, 0};           // 0 whip (sheave -> gear eye), 1 / 2 the net lines (gear eyes -> bundle / otter boards)
    bool lineOn[3] = {false, false, false};
    const HookGeo* geo = &kGeoOld;            // crane7: the hook gear on this crane (new ring once the mesh ships)
    uintptr_t ringOn = 0;                     // the Hook component the ring mesh was put on
    double diagAt = -1;                       // round 5: the once-a-second rope / bag log
    double rLowFix = -1;                      // 24 Dec: the bundle's rope length, fixed when the net goes over
    // 24 Dec crane2: the hanging gear is a damped pendulum from the tip (bob = the shackle, or the bundle while it hangs)
    Vec pb{}, pv{}, lastP{}; double pAt = -1, pr = -1; bool pInit = false;
    double cageZ = 0;                         // the bundle's (net's) height over the sea, m, for the deck panel
    // crane2 b: the tow depth (the net's top under the sea): preset from levers P/Q, the limit here (floor, rope), the target
    // after the limit, where the winch has it (eased) and where the net really is -- m, except towD (cm, the winch)
    double towSet = 0, towWant = 0, towLimit = 0, towNow = 0, towD = 0;   // round 3: towSet = the depth asked for (- / +, the authority's)
    int64_t pN = -1, qN = -1;                 // the depth levers' presses as last counted (a press = one step)
    bool interGone = false;                   // the attachment's own interaction removed
    double sharkDeep = 0; bool sharkRolled = false, shark = false, sharkTold = false;   // 26 Dec: this haul's giant shark (sharkRoll; `shark` is published)
    int quarter = 0;                          // 27 Dec: the last quarter told
    bool ownDrum = false;                       // 27 Dec: a roll net on the fishing boat: its own drum meshes (dressRoll)
    double inK = 0; bool homeSet = false; Vec home{};   // roll net: the bag over the roller, 0 out .. 1 home; where it lies on deck (boat cm)
    double hang = 0;                          // 26 Dec: the catch, 0 lying in the net .. 1 hanging plumb as the sack
    double zFit = 1;                          // 27 Dec: the net flattened to fit shallow water
    double npitch = 0, nroll = 0, nAt = -1;   // round 4: the net's pitch / roll on the waves (eased)
};
struct Boat {
    Ref veh{}; std::vector<Crane> cranes; double depth = -1, depthAt = -1e9, seenAt = -1;
    uintptr_t lev[16][6] = {};                                  // levers (23 Dec): per attachment slot, A arm / L lower / E expand / D deploy all, P/Q tow depth (crane2)
    double cscale = -1;                                         // AP: CraneScale for this boat's class (0 = none), read once
    std::map<uintptr_t, double> strayAt;                        // crane7: a lever with no crane in its slot, since when
};
static std::vector<uintptr_t> craneClasses;                     // AP: our net attachments' classes, as scan meets them
static bool isCraneCls(uintptr_t k) { for (uintptr_t c : craneClasses) if (c == k) return true; return false; }
// AP (user GO on item 3): three items -- BP_BT_NetCrane, BP_BT_NetCraneBig (the same arm at x2.5 with the x4 net), and
// BP_BT_RollNet (a drum on the deck edge: the rope leaves over its fairlead, no arm moves)
static const double kBigScale = 2.5, kBigNet = 4.0, kRollNet = 1.5;
static int kindOf(uintptr_t cls) { const std::string n = objName(cls); return n.find("RollNet") != std::string::npos ? 2 : n.find("NetCraneBig") != std::string::npos ? 1 : 0; }
static std::vector<Boat> boats;
static std::vector<std::pair<std::string, Vec>> kFit, kDrop;
static std::vector<double> kFitYaw;                            // the entry's yaw, deg
static std::vector<std::wstring> kFitItem;                      // AP: FactoryFit's item per entry (default Attachment_BT_NetCrane); crane7: several per class
static std::wstring kSizeTable, kCraneScaleTable;   // CraneScale = Class:scale;... (AI: the trawler's crane x2.5)   // NetSize = Class:size;... (else the net's mouth is 2x the boat's beam, 1..4)   // class -> crane position (vehicle cm) for the factory fit
static double lastScan = -1e9;

static double smoother(double t) { t = t < 0 ? 0 : t > 1 ? 1 : t; return t * t * t * (t * (6 * t - 15) + 10); }
static void lerpPose(const double* a, const double* b, double t, double* out) {
    const double u = smoother(t);
    for (int i = 0; i < 3; i++) out[i] = a[i] + (b[i] - a[i]) * u;
}

static void readIni() {
    if (kRead) return;
    kRead = true;
    for (int i = 0; i < NFLOAT; i++) {                       // the mouth's top edge: radii 190 x 110 cm, centre -110
        const double a = 3.14159265358979 * (0.15 + 0.7 * i / (NFLOAT - 1));
        kFloatP[i][0] = 0; kFloatP[i][1] = cos(a) * 190; kFloatP[i][2] = -110 + sin(a) * 110;
    }
    for (int i = 0; i < 3; i++) {
        kRowClass[i] = L"/Game/DC/BoaterTown/Fishing/BP_BT_FishSack_" + std::wstring(kRegionW[i]) + L".BP_BT_FishSack_" + kRegionW[i] + L"_C";
        kSackMesh[i] = L"/Game/DC/BoaterTown/Fishing/SM_BT_FishSack_" + std::wstring(kRegionW[i]) + L".SM_BT_FishSack_" + kRegionW[i];
    }
    kRowClass[3] = L"/Game/DC/BoaterTown/Fishing/BP_BT_GiantShark.BP_BT_GiantShark_C";
    kSackMesh[3] = L"/Game/DC/BoaterTown/Fishing/SM_BT_GiantShark.SM_BT_GiantShark";
    kOn = iniNum(FINI, L"Fishing", L"Enabled", 0) != 0;
    if (!kOn) { MT_LOG("fishing: off ([Fishing] Enabled=0 in %ls)", FINI); return; }
    std::wstring c = iniGet(FINI, L"Fishing", L"CraneClass"); if (!c.empty()) kCraneClass = c;
    kFillSeconds = iniNum(FINI, L"Fishing", L"FillSeconds", kFillSeconds);
    kMaxCranes = (int)iniNum(FINI, L"Fishing", L"MaxCranes", kMaxCranes);
    kStackFalloff = iniNum(FINI, L"Fishing", L"StackFalloff", kStackFalloff);
    kDragEmpty = iniNum(FINI, L"Fishing", L"DragEmpty", kDragEmpty);
    kDragFull = iniNum(FINI, L"Fishing", L"DragFull", kDragFull);
    kDragMax = iniNum(FINI, L"Fishing", L"DragMax", kDragMax);
    kMinDepth = iniNum(FINI, L"Fishing", L"MinDepth", kMinDepth);
    kMinDepthRoll = iniNum(FINI, L"Fishing", L"MinDepthRoll", kMinDepthRoll);
    kDeepFrom = iniNum(FINI, L"Fishing", L"DeepFrom", kDeepFrom);
    kPitchSign = iniNum(FINI, L"Fishing", L"PitchSign", kPitchSign);
    kNetOut = iniNum(FINI, L"Fishing", L"NetOut", kNetOut);
    {   // AO: DropPoint = Class:x,y,z (vehicle cm) -- where a released sack appears on that boat, whatever the crane's pose:
        // the trawler's is inside its hold (MTVehicleCargoSpace, Box, centre -372,0,-34, 3.6 m tall: floor at z -215), so the
        // sack lands on the hold floor and the hold's bFixCargo takes it. Boats without one: under the hook, as before.
        std::wstring f = iniGet(FINI, L"Fishing", L"DropPoint");
        // crane2 round 3: no default -- the sack goes onto the deck under the arm (releaseSack), not into the hold
        for (size_t i = 0; i < f.size();) {
            size_t e = f.find(L';', i); if (e == std::wstring::npos) e = f.size();
            const std::wstring item = f.substr(i, e - i); const size_t c = item.find(L':');
            Vec v{}; if (c != std::wstring::npos && swscanf(item.c_str() + c + 1, L"%lf,%lf,%lf", &v.x, &v.y, &v.z) == 3)
                kDrop.push_back({std::string(item.begin(), item.begin() + c), v});
            i = e + 1;
        }
    }
    {   // FactoryFit = Class:x,y,z;Class:x,y,z -- boats of these classes that have no crane get the factory one, once
        std::wstring f = iniGet(FINI, L"Fishing", L"FactoryFit");
        // v9: on the centreline, as far forward (toward the centre of mass) as the arm still reaches past the stern:
        // fishing boat on its cargo deck (COM +20, stern -495, reach 467 -> -78), trawler 60 cm past its stern
        // AP: an optional ":Item" after the position picks the item (the trawler's is the big trawler net crane)
        // round 5 (user: "why is the attachment on the new ships different from the one on my ship?"): the trawler's factory
        // crane is the SAME item the shop sells (Attachment_BT_NetCrane, x2.5 by CraneScale), no longer the Big Trawler Net Crane
        // crane7 (user: "the trawler, the rented one too, should come with a Deck Control Unit"): the trawler's unit on the
        // aft deck, 1.9 m forward of the crane, to starboard (vehicles_boats*.json part_values Attachment1 = the same)
        // 27 Dec (user): the fishing boat comes with the Roll Net (its own drum, dressRoll) on its raised stern block, fairlead aft
        // (yaw 90), instead of the cage (vehicles_boats.json part_values = the same). Optional 4th number = the yaw.
        if (f.empty()) f = L"Boat_Fisher_Kd01_C:-310,0,97.7,90:Attachment_BT_RollNet;Boat_Trawler_Kd1_C:-1633,0,170.2:Attachment_BT_NetCrane;"
                           L"Boat_Trawler_Kd1_C:-1440,250,167.6:Attachment_BT_DeckControl";
        size_t i = 0;
        while (i < f.size()) {
            size_t e = f.find(L';', i); if (e == std::wstring::npos) e = f.size();
            const std::wstring item = f.substr(i, e - i); const size_t c = item.find(L':');
            Vec v{}; double yaw = 0; if (c != std::wstring::npos && swscanf(item.c_str() + c + 1, L"%lf,%lf,%lf,%lf", &v.x, &v.y, &v.z, &yaw) >= 3)
            {   kFit.push_back({std::string(item.begin(), item.begin() + c), v}); kFitYaw.push_back(yaw);
                const size_t c2 = item.find(L':', c + 1);
                kFitItem.push_back(c2 != std::wstring::npos ? item.substr(c2 + 1) : L"Attachment_BT_NetCrane"); }
            i = e + 1;
        }
    }
    kRopeW = iniNum(FINI, L"Fishing", L"RopeStiffness", kRopeW); kDragLin = iniNum(FINI, L"Fishing", L"DragLinear", kDragLin);
    kDragQuad = iniNum(FINI, L"Fishing", L"DragQuadratic", kDragQuad); kSwing = iniNum(FINI, L"Fishing", L"HookSwing", kSwing);
    kPendDamp = (std::max)(0.05, iniNum(FINI, L"Fishing", L"PendulumDamping", kPendDamp));
    kTowClear = iniNum(FINI, L"Fishing", L"TowFloorClearance", kTowClear); kTowRopeMax = (std::max)(1.05, iniNum(FINI, L"Fishing", L"TowRopeMax", kTowRopeMax));
    kTowWinch = (std::max)(10.0, iniNum(FINI, L"Fishing", L"TowWinchSpeed", kTowWinch)); kTowDragPerM = iniNum(FINI, L"Fishing", L"TowDragPerMeter", kTowDragPerM);
    kShark.on = iniNum(FINI, L"Fishing", L"Shark", 1) != 0; kShark.chance = iniNum(FINI, L"Fishing", L"SharkChance", kShark.chance);
    kShark.netM = iniNum(FINI, L"Fishing", L"SharkMinNetDepth", kShark.netM); kShark.waterM = iniNum(FINI, L"Fishing", L"SharkMinWaterDepth", kShark.waterM);
    kShark.force = iniNum(FINI, L"Fishing", L"SharkForce", 0) != 0;
    kNetMass = iniNum(FINI, L"Fishing", L"NetMass", kNetMass); kCraneMass = iniNum(FINI, L"Fishing", L"CraneMass", kCraneMass);
    kSizeTable = iniGet(FINI, L"Fishing", L"NetSize"); if (kSizeTable.empty()) kSizeTable = L"Boat_Trawler_Kd1_C:4";
    kCraneScaleTable = iniGet(FINI, L"Fishing", L"CraneScale"); if (kCraneScaleTable.empty()) kCraneScaleTable = L"Boat_Trawler_Kd1_C:2.5";
    for (int i = 0; i < 4; i++) {
        std::wstring k = L"Class." + std::wstring(kRows[i], kRows[i] + strlen(kRows[i]));
        std::wstring s = iniGet(FINI, L"Fishing", k.c_str());
        if (!s.empty()) kRowClass[i] = s;
    }
    auto circles = [](const wchar_t* sec, std::vector<Circle>& out) {   // N=x,y,radius cm[,multiplier]
        for (int i = 1; i <= 32; i++) {
            std::wstring s = iniGet(FINI, sec, std::to_wstring(i).c_str());
            if (s.empty()) continue;
            Circle c{0, 0, 0, 1};
            if (swscanf_s(s.c_str(), L"%lf,%lf,%lf,%lf", &c.x, &c.y, &c.r, &c.mul) >= 3) out.push_back(c);
        }
    };
    circles(L"Fishing.Reefs", kReefs);
    circles(L"Fishing.Hotspots", kHotspots);
    if (kHotspots.empty()) kHotspots.push_back({kFishX, kFishY, 200000, 2.0});   // the West Fishing Grounds
    MT_LOG("fishing: on -- a sack in %d s, %d cranes max, drag %.2f + %.2f full (max x%.1f), %zu reef / %zu hotspot circles",
           (int)kFillSeconds, kMaxCranes, kDragEmpty, kDragFull, kDragMax, kReefs.size(), kHotspots.size());
}

// ---- engine bits ----
static uintptr_t cLight, cSM, fSetScale, fIsServerF, fSimRep;
static int oPartLight = -1; static bool gPartLightArr = false;
// the part component's boat-side switch: element 0 of LightControls (one MTLightControl per crane), or the old pointer
static uintptr_t partLightOf(uintptr_t comp) {
    if (oPartLight < 0 || !comp) return 0;
    if (!gPartLightArr) return get<uintptr_t>(comp + oPartLight);
    struct Arr { uintptr_t data; int num, max; };
    const Arr a = get<Arr>(comp + oPartLight);
    return a.data && a.num > 0 && a.num < 64 ? get<uintptr_t>(a.data) : 0;
}
static int oAttParts = -1, oChild = -1, oLightOn = -1, oCargoKey = -1, oWeight = -1, oSim = -1;
static bool engineOk() {
    static int asked = 0;
    if (asked) return asked > 0;
    cLight = api->find_object("Class", "MTLightControlComponent", "/Script/MotorTown");
    cSM = api->find_object("Class", "StaticMeshComponent", "/Script/Engine");
    uintptr_t cChildComp = api->find_object("Class", "ChildActorComponent", "/Script/Engine");
    uintptr_t cCargo = api->find_object("Class", "MTCargo", "/Script/MotorTown");
    fSimRep = api->find_object("Function", "OnRep_EnableSimulation", "MTCargo");
    fSetScale = findFn("SetActorScale3D", "Actor");
    fIsServerF = findFn("IsServer", "KismetSystemLibrary");
    oAttParts = cVeh ? off(cVeh, "AttachmentPartsComponents") : -1;
    oChild = cChildComp ? off(cChildComp, "ChildActor") : -1;
    // 23 Dec 2026: the game has TArray<MTLightControlComponent*> LightControls here (720T7 and 721 mappings), not a single
    // LightControl, and its ToggleLight interaction flips THAT boat-side switch: reading "LightControl" gave -1, so no press
    // on a crane ever matched (the 23 Dec "net out does nothing", host included). Single pointer kept as a fallback.
    if (uintptr_t cPart = api->find_object("Class", "MTVehicleAttachmentPartComponent", "/Script/MotorTown")) {
        oPartLight = off(cPart, "LightControls"); gPartLightArr = oPartLight >= 0;
        if (oPartLight < 0) oPartLight = off(cPart, "LightControl"); }
    oLightOn = cLight ? off(cLight, "Net_bLightOn") : -1;
    oCargoKey = cCargo ? off(cCargo, "Net_CargoKey") : -1;
    oWeight = cCargo ? off(cCargo, "Net_Weight") : -1;
    oSim = cCargo ? off(cCargo, "Net_bEnableSimulation") : -1;
    const bool ok = cLight && cSM && oAttParts >= 0 && oChild >= 0 && oLightOn >= 0 && lifeTraceReady();
    asked = ok ? 1 : -1;
    MT_LOG("fishing: engine %s (cargo key %s, cargo physics %s)", ok ? "found" : "MISSING -- off",
           oCargoKey >= 0 ? "yes" : "no", oSim >= 0 && fSimRep ? "yes" : "no");
    return ok;
}
// crane / vehicle frames
struct Frame { Vec o, f, r, u; double s = 1; };
// 23 Dec c: the big crane's blueprint carries its x2.5 on its Base component (fish_bp.py), so the shop shows it big; the
// actor stays x1 and the crane math takes the Base's scale into the crane's frame (kGeo, set by scaleCrane)
static std::map<uintptr_t, double> kGeo;
static Frame frameOf(uintptr_t act) {
    static uintptr_t fScale3D = findFn("GetActorScale3D", "Actor");
    Frame F{vec(act, fLoc), vec(act, fFwd), vec(act, fRight), vec(act, fUp), 1};
    Vec sc{1, 1, 1};
    if (fScale3D) api->process_event(act, fScale3D, &sc);
    F.s = sc.z > 0.01 ? sc.z : 1;
    if (auto g = kGeo.find(act); g != kGeo.end()) F.s *= g->second;
    return F;
}
// round 4: a crane's frame with its REAL scale -- the world scale of its slew component (Base x blueprint x actor), not a
// guess from the actor and the Base's relative scale (which failed once and made both the gap and the giant crane)
static Frame craneF(const Crane& c) {
    Frame F = frameOf(c.actor.o);
    // no engine function GetComponentScale exists (26 Dec: the failed search cost 60-90 ms): the scale is frameOf's
    return F;
}
static Vec toLocal(const Frame& F, const Vec& w) { const Vec d = w + F.o * -1; return {dot(d, F.f) / F.s, dot(d, F.r) / F.s, dot(d, F.u) / F.s}; }
static Vec toWorld(const Frame& F, const Vec& l) { return F.o + F.f * (l.x * F.s) + F.r * (l.y * F.s) + F.u * (l.z * F.s); }
static Vec yawed(const Vec& v, double deg) { const double a = deg * 3.14159265358979 / 180; return {v.x * cos(a) - v.y * sin(a), v.x * sin(a) + v.y * cos(a), v.z}; }
static double craneScaleFor(uintptr_t veh);
#include "roll_home.hpp"

// ---- the levers (23 Dec 2026): the crane is worked from the game's own control list, Slide's way ----
// The 23 Dec session (log 18:50) shows the attachment's ToggleLight never reached the server once, host included: dozens of
// "net out" clicks, not one press line. The user pointed at Slide's attachments (SlideZone_Attachments_P), whose controls
// show in the right-side control list. How his truck crane does it (BP_TruckCrane.EnsureWatcher, BPC_CR_Rig, BPC_CR_Seat,
// read from his pak):
//   server   AddComponentByClass on the VEHICLE (replicated, unlike the attachment actor): four MTVehicleDoorComponents
//            (DoorType 8; slew/boom/jib rotate about Y, ext slides along X), a seat, an interactable, a winch;
//            SetIsReplicated(true), attached with socket names CR_slew/CR_boom/... (AttachSocketName replicates)
//   every    finds those doors by socket name, writes their door settings locally (they are not replicated), and builds
//   machine  the seat's Controls: MTControlPanelControl {ControlType Door, ComponentName = the door's object name,
//            DoorControl +1 / -1}. A click runs the game's own door control (ServerSetDoorControl), the door moves on the
//            server and Net_DoorProgress replicates; his meshes are attached to the doors and move with them.
// Here: four invisible sliding doors per crane, attached to the boat's DRIVER seat (so the game's reach check finds the
// driver right beside them), socket BTNET<slot>_<A|L|E|D>. Each is a two-state lever (2 cm in 0.02 s, so a click or a
// hold both throw it); the controls go on the driver seat. The crane logic reads the four levers on every machine.
static uintptr_t cDoor, fAddComp, fSetRep, fAttach, fToName, fToText, fDestroyComp, fPadStr, strLib, txtLib;
static int oSockName = -1, oDoorType = -1, oDoorMove = -1, oSlideVec = -1, oSlideMax = -1, oSlideSpd = -1, oDoorState = -1, oDoorSeq = -1, oCtrls = -1;
static int ctlSize = 0, oCName = -1, oCType = -1, oCComp = -1, oCConstr = -1, oCDoorCtl = -1, oCHitch = -1, oCDoor = -1;
static const char kLevKey[] = "ALEDPQ";   // lever k = its index: A arm, L lower, E expand, D deploy all; P / Q the net depth (crane2 round 3: each flip of P = +2 m, of Q = -2 m)
// (label, lever, direction) -- the order the driver sees them in
static const struct { const char* name; int k; float dir; } kCtl[8] = {
    {"Net crane: extend", 0, 1}, {"Net crane: retract", 0, -1},
    {"Net: deploy (all steps)", 3, 1}, {"Net: recover (all steps)", 3, -1},
    {"Net: lower", 1, 1}, {"Net: reel in", 1, -1},
    {"Net: expand / release catch", 2, 1}, {"Net: close", 2, -1}};
static bool leversOk() {
    static int asked = 0;
    if (asked) return asked > 0;
    cDoor = api->find_object("Class", "MTVehicleDoorComponent", "/Script/MotorTown");
    const uintptr_t cScene = api->find_object("Class", "SceneComponent", "/Script/Engine"),
                    sCtl = api->find_object("ScriptStruct", "MTControlPanelControl", "/Script/MotorTown");
    fAddComp = findFn("AddComponentByClass", "Actor"); fSetRep = findFn("SetIsReplicated", "ActorComponent");
    fAttach = findFn("K2_AttachToComponent", "SceneComponent"); fDestroyComp = findFn("K2_DestroyComponent", "ActorComponent");
    fToName = findFn("Conv_StringToName", "KismetStringLibrary"); fToText = findFn("Conv_StringToText", "KismetTextLibrary");
    fPadStr = findFn("RightPad", "KismetStringLibrary");
    strLib = api->find_object("KismetStringLibrary", "Default__KismetStringLibrary", "/Script/Engine");
    txtLib = api->find_object("KismetTextLibrary", "Default__KismetTextLibrary", "/Script/Engine");
    if (cScene) oSockName = off(cScene, "AttachSocketName");
    if (cDoor) { oDoorType = off(cDoor, "DoorType"); oDoorMove = off(cDoor, "DoorMoveType"); oSlideVec = off(cDoor, "SlidingVector");
                 oSlideMax = off(cDoor, "SlidingMaxDistance"); oSlideSpd = off(cDoor, "SlidingSpeed"); oDoorState = off(cDoor, "Net_DoorState"); oDoorSeq = off(cDoor, "Net_DoorMotionSeq"); }
    if (cSeat) oCtrls = off(cSeat, "Controls");
    if (sCtl) {
        ctlSize = get<int>(sCtl + L().struct_child_props + 8);   // PropertiesSize follows ChildProperties
        oCName = off(sCtl, "ControlName"); oCType = off(sCtl, "ControlType"); oCComp = off(sCtl, "ComponentName");
        oCConstr = off(sCtl, "ConstraintControl"); oCDoorCtl = off(sCtl, "DoorControl"); oCHitch = off(sCtl, "HitchDirection"); oCDoor = off(sCtl, "Door");
    }
    const bool ok = cDoor && cSeat && fAddComp && fSetRep && fAttach && fToName && fToText && fPadStr && strLib && txtLib && oSockName >= 0 &&
                    oDoorType >= 0 && oDoorMove >= 0 && oSlideVec >= 0 && oSlideMax >= 0 && oSlideSpd >= 0 && oDoorState >= 0 && oDoorSeq >= 0 && oCtrls >= 0 &&
                    ctlSize > 0 && ctlSize < 0x200 && oCName >= 0 && oCType >= 0 && oCComp >= 0 && oCDoorCtl >= 0 && oCDoor >= 0;
    asked = ok ? 1 : -1;
    MT_LOG("fishing: crane levers %s (door class %s, seat Controls %s, control %d bytes)", ok ? "ready" : "MISSING -- the crane cannot be worked",
           cDoor ? "yes" : "no", oCtrls >= 0 ? "yes" : "no", ctlSize);
    return ok;
}
// ---- what each lever says (28 Dec 2026, boat_sync.hpp) ----
// The authority counts the game's accepted presses (any player's, through ServerSetDoorControl) and sets a lever itself for its own
// player; the guests are told (leverSync below). Net_DoorProgress is not used: the game never moves it for these doors, and a value
// written into it here never reaches a guest (both proven in the first two-player test).
struct LevSt { int idx = -1; Ref veh{}; bsync::Lever s; };
static std::unordered_map<uintptr_t, LevSt> levSt;
static LevSt* leverSt(uintptr_t d) {
    const auto it = d ? levSt.find(d) : levSt.end();
    return it != levSt.end() && alive(Ref{it->second.idx, d}) ? &it->second : nullptr;
}
static void leverReg(uintptr_t d) { if (!leverSt(d)) levSt[d] = {refOf(d).idx, refOf(outerOf(d)), {}}; }
static bool leverOn(uintptr_t d) { const LevSt* l = leverSt(d); return l && l->s.on; }
static int64_t leverPresses(uintptr_t d) { const LevSt* l = leverSt(d); return l ? l->s.presses : -1; }
static void setLever(uintptr_t d, bool on) {   // authority only
    LevSt* l = leverSt(d);
    if (!l) return;
    if (!l->s.seen) { l->s.seen = true; l->s.seq = get<uint8_t>(d + oDoorSeq); }
    l->s.on = on; l->s.presses++;
}
// the lever's local settings: door settings are not replicated, so every machine writes them (Slide's BPC_CR_Rig does too)
static void dressLever(uintptr_t d) {
    const uint8_t type = 8, slide = 1; const double v[3] = {1, 0, 0}; const float mx = 2, sp = 100;   // Slide's DoorType 8, sliding
    leverReg(d);
    wr(d + oDoorType, &type, 1); wr(d + oDoorMove, &slide, 1); wr(d + oSlideVec, v, 24); wr(d + oSlideMax, &mx, 4); wr(d + oSlideSpd, &sp, 4);
}
static uint64_t nameOf(const std::string& s) {
    alignas(16) unsigned char q[0x40] = {0};
    const std::wstring w(s.begin(), s.end());
    struct { const wchar_t* d; int n, m; } in = {w.c_str(), (int)w.size() + 1, (int)w.size() + 1};
    memcpy(q + off(fToName, "InString"), &in, sizeof in);
    api->process_event(strLib, fToName, q);
    return get<uint64_t>((uintptr_t)q + off(fToName, "ReturnValue"));
}
// ---- the deck controls (23 Dec 2026 c): an on-screen list drawn by the plugin (deck_ui.hpp), no seat ----
// The deck control panel of 23 Dec b (a control box + interactable "Deck Controls" + ControlPanel seat, Slide's setup)
// failed in game: on the trawler the crane's own collision took the interaction (the whole arm is what the interaction
// trace hits since AH), and on a ship the box stood at the helm and answered "no seats available". So: every module
// registers its controls per boat here (panelSet), deck_ui.hpp lists them on screen ([DeckPanel] Key, default K, or a
// press on one of our attachments), and a click sends the game's own door control for the lever (ServerSetDoorControl).
// The levers and their replication are unchanged; they hang on the boat's root at the helm (the driver seat), or with
// boats.ini [DeckPanel] LeverAt=attachment at the attachment itself.
struct PanelCtl { std::string label; uintptr_t door; float dir; };
static std::map<uintptr_t, std::map<std::string, std::vector<PanelCtl>>> panelEntries;   // vehicle -> module -> controls
static std::string sockOf(uintptr_t c) { char nm[64] = {0}; return c && api->fname(c + oSockName, nm, sizeof nm) ? nm : ""; }
static FishXf xfYaw(const Vec& t, double yawDeg) {
    FishXf x{}; const double h = yawDeg * 3.14159265358979 / 360; x.q[2] = sin(h); x.q[3] = cos(h);
    x.t[0] = t.x; x.t[1] = t.y; x.t[2] = t.z; x.s[0] = x.s[1] = x.s[2] = 1; return x;
}
static uintptr_t addComp(uintptr_t veh, uintptr_t cls, const FishXf& rel) {
    alignas(16) unsigned char p[0x100] = {0};
    memcpy(p + off(fAddComp, "Class"), &cls, 8); p[off(fAddComp, "bManualAttachment")] = 1;
    memcpy(p + off(fAddComp, "RelativeTransform"), &rel, sizeof rel);
    api->process_event(veh, fAddComp, p);
    return get<uintptr_t>((uintptr_t)p + off(fAddComp, "ReturnValue"));
}
static void setRep(uintptr_t c, bool on) { alignas(16) unsigned char r[0x10] = {0}; r[off(fSetRep, "ShouldReplicate")] = on; api->process_event(c, fSetRep, r); }
static void attachSock(uintptr_t c, uintptr_t parent, const char* sock) {   // rules 0: keep the relative transform
    const uint64_t fn = nameOf(sock);
    alignas(16) unsigned char a[0x40] = {0};
    memcpy(a + off(fAttach, "Parent"), &parent, 8); memcpy(a + off(fAttach, "SocketName"), &fn, 8);
    api->process_event(c, fAttach, a);
}
static void killComp(uintptr_t c) {
    if (!c || !fDestroyComp) return;
    alignas(16) unsigned char p[0x10] = {0}; memcpy(p + off(fDestroyComp, "Object"), &c, 8); api->process_event(c, fDestroyComp, p);
}
// A new lever, made by the authority: replicated, on the boat's root, at the helm (else at `at`, a world point)
static uintptr_t addLever(uintptr_t veh, const Vec& at, const char* sock) {
    static uintptr_t fRoot = findFn("K2_GetRootComponent", "Actor"), fCL = findFn("K2_GetComponentLocation", "SceneComponent");
    static const bool atAttachment = _wcsicmp(iniGet(INI, L"DeckPanel", L"LeverAt").c_str(), L"attachment") == 0;
    uintptr_t root = 0; if (fRoot) api->process_event(veh, fRoot, &root);
    if (!root) return 0;
    Vec w = at;
    if (!atAttachment) if (const uintptr_t ds = driverSeat(veh)) if (fCL) api->process_event(ds, fCL, &w);
    const uintptr_t d = addComp(veh, cDoor, xfYaw(toLocal(frameOf(veh), w), 0));
    if (!d) return 0;
    dressLever(d); setRep(d, true); attachSock(d, root, sock);
    return d;
}
// A module's controls on this boat (empty: none); deck_ui.hpp lists every module's
static void panelSet(uintptr_t veh, const std::string& owner, const std::vector<PanelCtl>& v, bool) {
    auto& m = panelEntries[veh];
    if (v.empty()) m.erase(owner); else m[owner] = v;
    if (m.empty()) panelEntries.erase(veh);
}
// every scan, every machine: find the boat's crane levers; the authority makes missing ones and removes those of a gone
// crane; the crane's 8 controls go into the deck controls list
static void gatherLevers(Boat& b, bool auth) {
    if (!leversOk()) return;
    memset(b.lev, 0, sizeof b.lev);
    CompsParm q = {cDoor, 0, 0, 0};
    api->process_event(b.veh.o, fCompsByClass, &q);
    std::vector<std::pair<int, uintptr_t>> stray;
    for (int i = 0; q.data && i < q.num && i < 256; i++) {
        const uintptr_t d = get<uintptr_t>(q.data + 8ull * i);
        const std::string nm = sockOf(d);
        if (!d || nm.rfind("BTNET", 0) != 0) continue;
        const int s = atoi(nm.c_str() + 5); const char* u = strchr(nm.c_str(), '_');
        const char* kp = u && u[1] ? strchr(kLevKey, u[1]) : nullptr;
        const int k = kp ? (int)(kp - kLevKey) : -1;
        if (s < 0 || s >= 16 || k < 0 || k > 5) continue;
        bool has = false; for (const Crane& c : b.cranes) has = has || c.slot == s;
        if (!has) { stray.push_back({s, d}); continue; }
        if (!b.lev[s][k]) { b.lev[s][k] = d; dressLever(d); }
    }
    // crane7 (log 25 Dec 12:10-12:40): the game re-creates a boat's attachment actors now and then, and for a scan or two the
    // slot has no crane -- the levers were killed then and made again OFF, so the arm and the net went home by themselves
    // ("the net reversed itself"). A lever goes only after its slot has had no crane for 20 s.
    {   std::map<uintptr_t, double> keepAt;
        for (auto& sd : stray) {
            auto it = b.strayAt.find(sd.second);
            const double since = it != b.strayAt.end() ? it->second : now_s;
            if (auth && now_s - since > 20) {   // its crane was taken off the boat: the levers go too
                killComp(sd.second);
                MT_LOG("fishing: crane lever %d of %s removed (no crane in that slot for 20 s)", sd.first, objName(classOf(b.veh.o)).c_str());
            } else keepAt[sd.second] = since;   // kept, unused, until its crane is back
        }
        b.strayAt.swap(keepAt);
    }
    if (auth)
        for (const Crane& c : b.cranes) {
            if (c.slot < 0 || c.slot >= 16) break;
            for (int k = 0; k < 6; k++) {
                if (b.lev[c.slot][k]) continue;
                char sock[32]; snprintf(sock, sizeof sock, "BTNET%d_%c", c.slot, kLevKey[k]);   // ends in a letter: a plain FName
                const uintptr_t d = addLever(b.veh.o, vec(c.actor.o, fLoc), sock);
                if (!d) { MT_LOG("fishing: could not add a crane lever to %s", objName(classOf(b.veh.o)).c_str()); break; }
                b.lev[c.slot][k] = d;
                // crane7: a lever made again while the crane is out starts where the crane is (else it would call it home)
                const double was = k == 0 ? c.armK : k == 1 ? c.lowK : k == 2 ? c.openK : 0;
                if (was > 0.5) setLever(d, true);
                MT_LOG("fishing: crane lever %s added to %s%s", sock, objName(classOf(b.veh.o)).c_str(), was > 0.5 ? " (on: the crane is out)" : "");
            }
        }
    std::vector<PanelCtl> v;
    int nCranes = 0; for (int s = 0; s < 16; s++) if (b.lev[s][0] && b.lev[s][1] && b.lev[s][2] && b.lev[s][3]) nCranes++;
    for (int s = 0; s < 16; s++) {
        if (!b.lev[s][0] || !b.lev[s][1] || !b.lev[s][2] || !b.lev[s][3]) continue;
        for (const auto& k : kCtl) v.push_back({(nCranes > 1 ? "Crane " + std::to_string(s + 1) + " - " : std::string()) + k.name, b.lev[s][k.k], k.dir});
    }
    panelSet(b.veh.o, "crane", v, auth);
}
static bool authority() {
    if (!fIsServerF || !alive(ctxVeh)) return true;
    struct { uintptr_t ctx; bool ret; } p = {ctxVeh.o, false};
    api->process_event(sysCDO, fIsServerF, &p);
    return p.ret;
}
static uintptr_t compOf(uintptr_t actor, uintptr_t cls, const char* prefix) {
    static uintptr_t fComps = findFn("K2_GetComponentsByClass", "Actor");
    CompsParm p = {cls, 0, 0, 0};
    api->process_event(actor, fComps, &p);
    for (int i = 0; p.data && i < p.num && i < 64; i++) {
        uintptr_t c = get<uintptr_t>(p.data + 8ull * i);
        // any case: the name pool keeps the spelling it met first ("Wire" reads "wire", 27 Dec: "Base" was never found, so no crane was scaled)
        if (c && (!prefix || lower(objName(c)).rfind(lower(prefix), 0) == 0)) return c;
    }
    return 0;
}
static Ref refOf(uintptr_t o) { return {get<int>(o + L().obj_index), o}; }
// a big crane's built-in scale (its Base component's), > 1.5 only for the 23 Dec c blueprint; 1 = an old one, scaled as an actor
// a no-collision mesh actor (net, float, wire, the carried sack)
static void neverCull(uintptr_t comp);
static void actorXf(uintptr_t a, const Vec& at, double yaw, double pitch, double roll);
static void attachTo(uintptr_t child, uintptr_t parent);
static Ref meshActor(const std::wstring& mesh, const Vec& at) {
    const uintptr_t smCls = loadClass(L"/Script/Engine.StaticMeshActor"), m = loadAsset(mesh);
    if (!smCls || !m) return {};
    const uintptr_t a = spawnActorAt(smCls, at.x, at.y, at.z);
    if (!a) return {};
    // Deploy AD: SetStaticMesh and SetCollisionEnabled are COMPONENT functions -- looked up on StaticMeshActor they were
    // null, so the net actor never had a mesh in any deploy (only its added float/warp components showed). Movable first:
    // a Static component refuses SetStaticMesh at run time.
    static uintptr_t fMob = findFn("SetMobility", "StaticMeshActor"), fSM = setMeshFn(),
                     fCol = findFn("SetCollisionEnabled", "PrimitiveComponent");
    static const int oSMC = off(smCls, "StaticMeshComponent");
    const uintptr_t smc = oSMC >= 0 ? get<uintptr_t>(a + oSMC) : 0;
    if (fMob) { unsigned char q[0x10] = {2}; api->process_event(a, fMob, q); }
    if (fSM && smc) { unsigned char q[0x40] = {0}; memcpy(q + off(fSM, "NewMesh"), &m, 8); api->process_event(smc, fSM, q); }
    if (fCol && smc) { unsigned char q[0x10] = {0}; api->process_event(smc, fCol, q); }   // NoCollision
    // AK, the REAL "only visible up close": a spawned StaticMeshActor's component is Static at construction, so Jeju's
    // CullDistanceVolume_0 gives it a draw distance then -- from its bounds, which are EMPTY before SetStaticMesh: size 0
    // matches the volume's first entry (10 cm -> 1000 cm), so the net drew only within ~10 m of the camera (+ its radius).
    // Becoming Movable afterwards does not undo a cached distance. SetCullDistance(0) = never distance-culled.
    {
        static uintptr_t fCull = findFn("SetCullDistance", "PrimitiveComponent");
        static const int oCached = off(api->find_object("Class", "PrimitiveComponent", "/Script/Engine"), "CachedMaxDrawDistance");
        const float before = (smc && oCached >= 0) ? get<float>(smc + oCached) : -1;
        if (fCull && smc) { unsigned char q[0x10] = {0}; const float z = 0; memcpy(q + off(fCull, "NewCullDistance"), &z, 4); api->process_event(smc, fCull, q); }
        neverCull(smc);
        static int told = 0;
        if (told++ < 3) MT_LOG("fishing: %ls: draw distance was %.0f cm (cull volume at spawn), now %.0f (never culled)", mesh.c_str(), before,
                               (smc && oCached >= 0) ? get<float>(smc + oCached) : -1.f);
    }
    static bool said = false;
    if (!said) { said = true; MT_LOG("fishing: mesh actors: component %s, SetStaticMesh %s", smc ? "found" : "MISSING", fSM ? "found" : "MISSING"); }
    return refOf(a);
}
static void drop(Ref& r) { if (r.o) { if (alive(r)) destroyActor(r); r = {}; } }
// round 4 (user: "the full net disappears when you're a bit away"): SetCullDistance(0) does nothing when the component's
// LDMaxDrawDistance is already 0 (UE early-outs on an unchanged value), so the cull volume's CachedMaxDrawDistance (1000 cm,
// from the empty bounds at registration) stayed -- the log said "was 1000, now 1000". Write the cached distance to 0 and
// flip visibility so the render state is rebuilt with it.
static void neverCull(uintptr_t comp) {
    static const int oCached = off(api->find_object("Class", "PrimitiveComponent", "/Script/Engine"), "CachedMaxDrawDistance");
    static uintptr_t fVis = findFn("SetVisibility", "SceneComponent");
    if (!comp || oCached < 0) return;
    const float z = 0; wr(comp + oCached, &z, 4);
    if (fVis) { unsigned char q[0x10] = {0}; api->process_event(comp, fVis, q); q[off(fVis, "bNewVisibility")] = 1; api->process_event(comp, fVis, q); }
}
// round 3 (user: the hanging catch sack must have collision): query + physics, blocking only people (Pawn) and traces
// (Visibility, Camera); it ignores vehicles and physics bodies, so the boat it hangs over never collides with it
static void solidForPeople(uintptr_t actor) {
    static uintptr_t fCol = findFn("SetCollisionEnabled", "PrimitiveComponent"), fAll = findFn("SetCollisionResponseToAllChannels", "PrimitiveComponent"),
                     fOne = findFn("SetCollisionResponseToChannel", "PrimitiveComponent");
    static const int oSMC = off(loadClass(L"/Script/Engine.StaticMeshActor"), "StaticMeshComponent");
    const uintptr_t smc = oSMC >= 0 ? get<uintptr_t>(actor + oSMC) : 0;
    if (!smc || !fCol || !fAll || !fOne) return;
    { unsigned char q[0x10] = {0}; q[off(fAll, "NewResponse")] = 0; api->process_event(smc, fAll, q); }          // ECR_Ignore
    for (uint8_t ch : {(uint8_t)2, (uint8_t)3}) {                                                            // Pawn, Visibility (round 4: not the camera)
        unsigned char q[0x10] = {0}; q[off(fOne, "Channel")] = ch; q[off(fOne, "NewResponse")] = 2; api->process_event(smc, fOne, q);   // ECR_Block
    }
    { unsigned char q[0x10] = {0}; q[off(fCol, "NewType")] = 3; api->process_event(smc, fCol, q); }           // QueryAndPhysics
}
// ---- finding the cranes: the boat's attachment parts whose child actor is our class ----
static void drawAlways(uintptr_t comp, float scale);
static double craneScaleFor(uintptr_t veh);
static bool dressRoll(uintptr_t act, uintptr_t veh);
static void scaleCrane(uintptr_t act, double s);
static Vec deckSpot(uintptr_t veh, Vec l, const Tune& T);
static void clearHoistWires(uintptr_t act);
// AK (user: the net retracts by itself once you leave, then needs a double click): far from the player the game drops a
// vehicle's actor (its cold state) and respawns it, attachments and all, with the crane folded and the switch reset.
// The plugin then lost the crane's state, and its own net actors were left orphaned in the sea. Now a crane that vanishes
// with its net out is remembered by (boat id, attachment part); its net actors are removed; when the boat comes back the
// new crane starts straight in the fishing pose with the net laid astern, catch kept. The switch's state is read fresh,
// so the next click is always one press.
struct Saved { State st; double fill, region[3], trawled, psi, sharkDeep; bool sharkRolled, shark; };
static std::map<std::pair<int64_t, int>, Saved> keep;
static void netHide(Crane& c);
static void scan(bool auth) {
    // boats.cpp's tick() already holds `lock` around fishing::tick(): taking it again here threw
    // std::system_error (resource_deadlock_would_occur) and crashed the game (20 Dec 2026 23:37). Read it as it is.
    kGeo.clear();   // rebuilt lazily: a freed actor's address may come back as another crane
    const std::vector<Ref> now = listed;
    std::vector<Boat> next;
    const std::string want(kCraneClass.begin(), kCraneClass.end());
    for (const Ref& v : now) {
        if (!alive(v)) continue;
        struct Arr { uintptr_t data; int num, max; };
        const Arr a = get<Arr>(v.o + oAttParts);
        Boat b;
        b.veh = v;
        for (const Boat& old : boats) if (old.veh.o == v.o) { b = old; b.cranes.clear(); }
        if (b.seenAt < 0) b.seenAt = now_s;
        for (int i = 0; a.data && i < a.num && i < 16 && (int)b.cranes.size() < kMaxCranes; i++) {
            const uintptr_t comp = get<uintptr_t>(a.data + 8ull * i);
            const uintptr_t act = comp ? get<uintptr_t>(comp + oChild) : 0;
            if (!act) continue;
            if (!isCraneCls(classOf(act))) {
                const std::string n = objName(classOf(act));
                if (n.find(want) == std::string::npos && n.find("BP_BT_RollNet") == std::string::npos) continue;
                craneClasses.push_back(classOf(act));
            }
            Crane c;
            bool known = false;
            for (const Boat& old : boats)
                for (const Crane& oc : old.cranes) if (oc.actor.o == act) { c = oc; known = true; }   // keep its state and catch
            c.actor = refOf(act);
            c.kind = kindOf(classOf(act));
            {   // the crane's place among the boat's attachments by their part slot: a guest's list stands in its own order (29 Dec: dedicated server 1, guest 0 = no lever matched)
                static const int oPS = off(api->find_object("Class", "MTVehicleAttachmentPartComponent", "/Script/MotorTown"), "Net_PartSlot");
                c.slot = oPS < 0 ? i : 0;
                if (oPS >= 0) for (int j = 0; j < a.num && j < 256; j++) if (const uintptr_t o = get<uintptr_t>(a.data + 8ull * j)) if (o != comp && get<uint8_t>(o + oPS) < get<uint8_t>(comp + oPS)) c.slot++;
                if (c.slot > 15) c.slot = 15;
            }
            { static const int oVid = off(api->find_object("Class", "MTVehicle", "/Script/MotorTown"), "Net_VehicleId");
              c.vid = oVid >= 0 ? get<int64_t>(v.o + oVid) : -1; }
            if (!known) {   // a crane met for the first time: was it out when its boat went away?
                auto it = keep.find({c.vid, c.slot});
                if (it != keep.end()) {
                    const Saved& sv = it->second;
                    c.fill = sv.fill; for (int k = 0; k < 3; k++) c.region[k] = sv.region[k];   // the levers say where arm and net are
                    c.trawledS = sv.trawled; c.sharkDeep = sv.sharkDeep; c.sharkRolled = sv.sharkRolled; c.shark = c.sharkTold = sv.shark;
                    MT_LOG("fishing: crane %p is boat #%lld's again -- back to %s (%.0f%% full)", (void*)act, (long long)c.vid, kStateName[c.st], c.fill * 100);
                    keep.erase(it);
                }
            }
            c.light = compOf(act, cLight, nullptr);
            c.partLight = partLightOf(comp);
            c.slew = compOf(act, cSM, "Slew");
            c.bag = compOf(act, cSM, "Bag"); c.gauge = compOf(act, cSM, "Gauge");
            c.hook = compOf(act, cSM, "Hook");
            if (!known) clearHoistWires(act);
            drawAlways(c.hook, 2); drawAlways(c.bag, 2); drawAlways(compOf(act, cSM, "Base"), 2);   // they swing far off their spawn boxes
            {   // crane7: the ring gear replaces the blueprint's hook block once SM_BT_NetHookRing ships (until then: the old block)
                static uintptr_t ring = 0; static bool tried = false;
                if (!tried) { tried = true; ring = loadAsset(kHookRingMesh); MT_LOG("fishing: hook ring gear %s", ring ? "found -- the new crane end" : "not shipped -- the old hook block"); }
                static uintptr_t fSetM = setMeshFn();
                if (ring && c.hook && fSetM && c.ringOn != c.hook) {
                    alignas(16) unsigned char q[0x20] = {0}; memcpy(q + off(fSetM, "NewMesh"), &ring, 8); api->process_event(c.hook, fSetM, q);
                    c.ringOn = c.hook;
                }
                c.geo = ring && c.hook ? &kGeoNew : &kGeoOld;
            }
            if (c.kind == 0) scaleCrane(act, craneScaleFor(v.o));        // AI/AP: crane size by item, else by boat
            else if (c.kind == 2) c.ownDrum = dressRoll(act, v.o);
            c.s[0] = compOf(act, cSM, "S1"); c.s[1] = compOf(act, cSM, "S2"); c.s[2] = compOf(act, cSM, "S3");
            if (!c.interGone) {   // crane2 (user): the attachment's own "net crane controls" button goes; the deck panel is the way in
                static uintptr_t cInter = api->find_object("Class", "MTInteractableComponent", "/Script/MotorTown");
                static uintptr_t fCompsI = findFn("K2_GetComponentsByClass", "Actor");
                int n = 0;
                if (cInter && fCompsI && fDestroyComp) {
                    CompsParm q = {cInter, 0, 0, 0};
                    api->process_event(act, fCompsI, &q);
                    std::vector<uintptr_t> ic;
                    for (int k = 0; q.data && k < q.num && k < 16; k++) if (uintptr_t x = get<uintptr_t>(q.data + 8ull * k)) ic.push_back(x);
                    for (uintptr_t x : ic) { killComp(x); n++; }
                    c.interGone = true;
                }
                static int told = 0;
                if (told++ < 4) MT_LOG("fishing: crane %p: its own interaction removed (%d component(s))", (void*)act, n);
                // round 4 (user: the crane blocks the camera when looking back): every part of the crane ignores the Camera channel
                static uintptr_t cPrim = api->find_object("Class", "PrimitiveComponent", "/Script/Engine"), fOne = findFn("SetCollisionResponseToChannel", "PrimitiveComponent");
                if (cPrim && fOne && fCompsI) {
                    CompsParm q = {cPrim, 0, 0, 0};
                    api->process_event(act, fCompsI, &q);
                    std::vector<uintptr_t> pc;
                    for (int k = 0; q.data && k < q.num && k < 64; k++) if (uintptr_t x = get<uintptr_t>(q.data + 8ull * k)) pc.push_back(x);
                    for (uintptr_t x : pc) { unsigned char r[0x10] = {0}; r[off(fOne, "Channel")] = 4; r[off(fOne, "NewResponse")] = 0; api->process_event(x, fOne, r); }
                    // round 5 (user: "the cage doesn't show when deployed"): the blueprint's own parts got their draw distance from
                    // Jeju's cull volume at spawn, by their small bounds -- the Bag (the cage) lowered 10+ m away from the camera
                    // was past it. None of the crane's parts is distance-culled now.
                    for (uintptr_t x : pc) neverCull(x);
                }
            }
            b.cranes.push_back(c);
        }
        gatherLevers(b, auth);   // 23 Dec: the boat's crane levers (made by the authority) and the driver seat's controls
        next.push_back(b);   // AK: boats without a crane stay listed too (fitExisting looks at them)
    }
    // cranes gone since the last scan (boat respawned, unloaded or sold): remember an out net, remove our actors
    for (Boat& old : boats)
        for (Crane& oc : old.cranes) {
            bool still = false;
            for (const Boat& nb : next) for (const Crane& nc : nb.cranes) if (nc.actor.o == oc.actor.o) still = true;
            if (still) continue;
            if (oc.fill > 0.01 && oc.vid >= 0) {
                // AP: every state is kept, not only an out net; a move in progress resumes at its end state (the press
                // that started it is honoured, nothing else changes): out -> fishing, in -> holding (or home if empty)
                const State keepSt = (oc.st == FISHING || oc.st == DEPLOYING) ? FISHING
                                   : (oc.st == FOLDING) ? STOWED
                                   : (oc.fill >= kMinDropFill ? HOLDING : STOWED);
                Saved sv{keepSt, oc.fill, {oc.region[0], oc.region[1], oc.region[2]}, oc.trawledS, oc.psi, oc.sharkDeep, oc.sharkRolled, oc.shark};
                keep[{oc.vid, oc.slot}] = sv;
                MT_LOG("fishing: crane %p went away with its net out (boat #%lld) -- kept for when it is back", (void*)oc.actor.o, (long long)oc.vid);
            }
            netHide(oc); drop(oc.sack); drop(oc.lines);
        }
    boats.swap(next);
    for (auto it = panelEntries.begin(); it != panelEntries.end();) {   // boats gone: their controls go
        bool in = false; for (const Ref& r : now) in = in || (r.o == it->first && alive(r));
        it = in ? std::next(it) : panelEntries.erase(it);
    }
}

// ---- the water under the boat: bisection with the visibility trace, cached 3 s ----
static double depthUnder(Boat& b) {
    if (now_s - b.depthAt < 3) return b.depth;
    b.depthAt = now_s;
    const Vec o = vec(b.veh.o, fLoc);
    const std::vector<uintptr_t> ignore = {b.veh.o};
    const double top = sea::base - 200, deepest = 30000;
    if (!lifeHit({o.x, o.y, top}, {o.x, o.y, top - deepest}, &ignore)) return b.depth = deepest;
    double lo = 0, hi = deepest;
    for (int k = 0; k < 10; k++) {
        const double mid = (lo + hi) / 2;
        if (lifeHit({o.x, o.y, top}, {o.x, o.y, top - mid}, &ignore)) hi = mid; else lo = mid;
    }
    return b.depth = hi + 200;
}
static const double kSackKg = 600;   // one full sack; the row pays for this much
// what is in the net: half a sack in the small nets at full, 1 at x2, 4 on the trawler's x4
static double catchKg(const Crane& c) { return kSackKg * (std::min)(1.0, c.fill) * std::clamp(c.size * c.size / 4, 0.5, 6.0); }
static double needDepth(const Crane& c) { return c.kind == 2 ? kMinDepthRoll : kMinDepth; }   // 27 Dec: the roll net works in shallow water
// 27 Dec (user: "water too shallow: nothing tells you"): what stops this net right now, for the deck panel's red banner
static std::string netTrouble(Boat& b, const Crane& c) {
    char m[160];
    const double d = depthUnder(b), need = needDepth(c);
    if (d < need) { snprintf(m, sizeof m, "WATER TOO SHALLOW HERE: %.1f m, this net needs %.1f m", d / 100, need / 100); return m; }
    return "";
}
static std::string releaseLock(const Crane& c) {   // why "Release catch" would do nothing
    return c.fill >= kMinDropFill ? "" : "The net is empty";
}
static int regionAt(double x, double y, double depth) {
    if (depth >= kDeepFrom) return 2;
    for (const Circle& c : kReefs) if ((x - c.x) * (x - c.x) + (y - c.y) * (y - c.y) < c.r * c.r) return 1;
    return 0;
}
static double hotspotAt(double x, double y) {
    double m = 1;
    for (const Circle& c : kHotspots) if ((x - c.x) * (x - c.x) + (y - c.y) * (y - c.y) < c.r * c.r) m = (std::max)(m, c.mul);
    return m;
}
static int sackRegion(const Crane& c) { if (c.shark) return 3; int r = 0; for (int i = 1; i < 3; i++) if (c.region[i] > c.region[r]) r = i; return r; }

// crane space <-> world
static Vec craneWorld(uintptr_t act, const double* p) {
    const Vec o = vec(act, fLoc), f = vec(act, fFwd), r = vec(act, fRight), u = vec(act, fUp);
    return o + f * p[0] + r * p[1] + u * p[2];
}

// ---- the crane's pose (section directions -> hinge angles) ----
static const double L1c = 220, L2c = 200, L3c = 160, HOOKY = 90, HINGEc = 125;
static void pose(Crane& c, const double* phi) {
    for (int i = 0; i < 3; i++) c.phi[i] = phi[i];
    if (c.slew) setRelRot(c.slew, 0, c.psi, 0);
    const double a2 = phi[1] + 180, th[3] = {phi[0], a2 - phi[0], phi[2] - a2};
    for (int i = 0; i < 3; i++) if (c.s[i]) setRelRot(c.s[i], kPitchSign * th[i], 0, 0);
}

// ---- the crane's own frame (v6, 21 Dec 2026): everything of the net is a child of the crane actor ----
// One read of the crane's transform per update; positions are worked out in crane space ("crane units": world cm / the
// attachment's scale), so a child attached with KeepRelative lands exactly there and moves with the boat for free.
// The slew that turns the arm (which reaches crane -X) to the BOAT's stern, whatever way the crane was placed: the boat's
// forward in crane space. Deploy AC: the net and warps came out under the hull, i.e. along the crane's own axes.
static double sternSlew(const Frame& F, uintptr_t veh) { const Vec bf = vec(veh, fFwd); return atan2(dot(bf, F.r), dot(bf, F.f)) * 180 / 3.14159265358979; }
static double wrapDeg(double a) { while (a > 180) a -= 360; while (a <= -180) a += 360; return a; }
static const RollGeo& rollGeo(const Crane& c) { return c.ownDrum ? kRollSmall : kRollBig; }
// The hook point under S3's side sheave, read off S3 itself (its real transform, whatever PitchSign says); without an
// S3 component it falls back to the forward kinematics of fish_models.py.
static Vec tipLocal(const Crane& c, const Frame& F) {
    if (c.kind == 2) return rollGeo(c).out;                                   // AP: the roll net's fairlead, fixed
    static uintptr_t fCL = findFn("K2_GetComponentLocation", "SceneComponent"), fU = findFn("GetUpVector", "SceneComponent"),
                     fR = findFn("GetRightVector", "SceneComponent");
    if (c.s[2] && fCL && fU && fR) {
        Vec o{}, u{}, r{};
        api->process_event(c.s[2], fCL, &o); api->process_event(c.s[2], fU, &u); api->process_event(c.s[2], fR, &r);
        return toLocal(F, o + u * ((L3c + 11) * F.s) + r * (HOOKY * F.s));
    }
    const double dg = 3.14159265358979 / 180, p1 = c.phi[0] * dg, p2 = c.phi[1] * dg, p3 = c.phi[2] * dg;
    const double x = L1c * sin(p1) + L2c * sin(p2) + (L3c + 11) * sin(p3);
    const double z = HINGEc + L1c * cos(p1) + L2c * cos(p2) + (L3c + 11) * cos(p3);
    const double ps = c.psi * dg;
    return {x * cos(ps) - HOOKY * sin(ps), x * sin(ps) + HOOKY * cos(ps), z};
}

// ---- components and attachment ----
static uintptr_t addMeshComp(uintptr_t host, const std::wstring& mesh, bool instanced = false) {
    static uintptr_t fAdd = findFn("AddComponentByClass", "Actor"), fSet = setMeshFn(),
                     fCol = findFn("SetCollisionEnabled", "PrimitiveComponent"), fShadow = findFn("SetCastShadow", "PrimitiveComponent");
    static uintptr_t cSMC = api->find_object("Class", "StaticMeshComponent", "/Script/Engine"),
                     cISM = api->find_object("Class", "InstancedStaticMeshComponent", "/Script/Engine");
    const uintptr_t m = loadAsset(mesh), cls = instanced ? cISM : cSMC;
    if (!fAdd || !fSet || !m || !cls) return 0;
    alignas(16) unsigned char p[0x100] = {0};
    FishXf rel{}; rel.q[3] = 1; rel.s[0] = rel.s[1] = rel.s[2] = 1;
    memcpy(p + off(fAdd, "Class"), &cls, 8); memcpy(p + off(fAdd, "RelativeTransform"), &rel, sizeof rel);
    api->process_event(host, fAdd, p);
    uintptr_t comp = 0; memcpy(&comp, p + off(fAdd, "ReturnValue"), 8);
    if (!comp) return 0;
    { alignas(16) unsigned char q[0x20] = {0}; memcpy(q + off(fSet, "NewMesh"), &m, 8); api->process_event(comp, fSet, q); }
    if (fCol) { unsigned char q[0x10] = {0}; api->process_event(comp, fCol, q); }                  // NoCollision
    if (fShadow) { unsigned char q[0x10] = {0}; api->process_event(comp, fShadow, q); }            // no shadow: cheap
    // crane2 b (user: the tow lines must ALWAYS show): an added component registers with the 1 m wire's tiny bounds, so Jeju's
    // CullDistanceVolume_0 can give it a ~10 m draw distance (the meshActor finding of AK). Never distance-culled:
    static uintptr_t fCullC = findFn("SetCullDistance", "PrimitiveComponent");
    if (fCullC) { unsigned char q[0x10] = {0}; const float z = 0; memcpy(q + off(fCullC, "NewCullDistance"), &z, 4); api->process_event(comp, fCullC, q); }
    neverCull(comp);
    return comp;
}
static void attachTo(uintptr_t child, uintptr_t parent) {
    static uintptr_t fAtt = findFn("K2_AttachToActor", "Actor");
    if (!fAtt) return;
    alignas(16) unsigned char q[0x40] = {0};
    memcpy(q + off(fAtt, "ParentActor"), &parent, 8);   // SocketName None; Location/Rotation/Scale rules KeepRelative (0)
    api->process_event(child, fAtt, q);
}
static void relXf(uintptr_t actor, const Vec& loc, double yawDeg, double pitchDeg, double scale) {   // an actor's relative transform
    static uintptr_t fLocR = findFn("K2_SetActorRelativeLocation", "Actor"), fRotR = findFn("K2_SetActorRelativeRotation", "Actor"),
                     fScR = findFn("SetActorRelativeScale3D", "Actor");
    alignas(16) unsigned char q[0x200] = {0};
    if (fLocR) { memcpy(q + off(fLocR, "NewRelativeLocation"), &loc, 24); api->process_event(actor, fLocR, q); }
    if (fRotR) { memset(q, 0, sizeof q); const double r[3] = {pitchDeg, yawDeg, 0}; memcpy(q + off(fRotR, "NewRelativeRotation"), r, 24); api->process_event(actor, fRotR, q); }
    if (fScR) { memset(q, 0, sizeof q); const Vec sc{scale, scale, scale}; memcpy(q + off(fScR, "NewRelativeScale"), &sc, 24); api->process_event(actor, fScR, q); }
}
static void compRelXf(uintptr_t comp, const Vec& loc, double yawDeg, double pitchDeg, const Vec& scale) {
    static uintptr_t fLR = findFn("K2_SetRelativeLocationAndRotation", "SceneComponent"), fSR = findFn("SetRelativeScale3D", "SceneComponent");
    alignas(16) unsigned char q[0x200] = {0};
    if (fLR) { const double r[3] = {pitchDeg, yawDeg, 0}; memcpy(q + off(fLR, "NewLocation"), &loc, 24); memcpy(q + off(fLR, "NewRotation"), r, 24);
               if (off(fLR, "bTeleport") >= 0) q[off(fLR, "bTeleport")] = 1; api->process_event(comp, fLR, q); }
    if (fSR) { memset(q, 0, sizeof q); memcpy(q + off(fSR, "NewScale3D"), &scale, 24); api->process_event(comp, fSR, q); }
}
static void compVisible(uintptr_t comp, bool on) {
    static uintptr_t fVis = findFn("SetVisibility", "SceneComponent");
    if (!comp || !fVis) return;
    unsigned char q[0x10] = {0};
    q[off(fVis, "bNewVisibility")] = on;
    api->process_event(comp, fVis, q);
}

// ---- 24 Dec 2026: a CableComponent, registered DEFERRED ----
// NumSegments / CableWidth are read once, at registration (the Particles array, the scene proxy's vertex buffers):
// writing them after AddComponentByClass registered the cable corrupted the heap (climb_winch, 23 Dec 22:11 RenderThread
// crash). So the add is deferred, both are written, then FinishAddComponent registers it. No deferred path: no cable.
// Absolute location/rotation/scale: the caller sets its world location and EndLocation (= end - start, world axes).
static int oCabLen = -1, oCabEnd = -1;
static uintptr_t addCable(uintptr_t host, int segs, float width, const std::wstring& mat) {
    static uintptr_t cCable = api->find_object("Class", "CableComponent", "/Script/CableComponent"),
                     fAdd = findFn("AddComponentByClass", "Actor"), fFin = findFn("FinishAddComponent", "Actor"),
                     fAbs = findFn("SetAbsolute", "SceneComponent"), fMat = findFn("SetMaterial", "PrimitiveComponent");
    static const int oSeg = cCable ? off(cCable, "NumSegments") : -1, oW = cCable ? off(cCable, "CableWidth") : -1,
                     aDefer = fAdd ? off(fAdd, "bDeferredFinish") : -1;
    if (oCabLen < 0 && cCable) { oCabLen = off(cCable, "CableLength"); oCabEnd = off(cCable, "EndLocation"); }
    if (dedicatedServer() || !host || !cCable || !fAdd || !fFin || aDefer < 0 || oSeg < 0 || oW < 0 || oCabEnd < 0 ||
        off(fFin, "Component") < 0 || off(fFin, "RelativeTransform") < 0) return 0;
    alignas(16) unsigned char q[0x100] = {0};
    FishXf rel{}; rel.q[3] = 1; rel.s[0] = rel.s[1] = rel.s[2] = 1;
    memcpy(q + off(fAdd, "Class"), &cCable, 8); memcpy(q + off(fAdd, "RelativeTransform"), &rel, sizeof rel);
    q[aDefer] = 1;
    api->process_event(host, fAdd, q);
    const uintptr_t c = get<uintptr_t>((uintptr_t)q + off(fAdd, "ReturnValue"));
    if (!c || !api->is_a(classOf(c), cCable)) return 0;
    wr(c + oSeg, &segs, 4); wr(c + oW, &width, 4);                      // before registration, never after
    { static const int oIt = off(cCable, "SolverIterations"); const int it = 6; if (oIt >= 0) wr(c + oIt, &it, 4); }   // crane2: less stretch and lag
    alignas(16) unsigned char f[0x100] = {0};
    memcpy(f + off(fFin, "Component"), &c, 8); memcpy(f + off(fFin, "RelativeTransform"), &rel, sizeof rel);
    api->process_event(host, fFin, f);
    if (fAbs) { alignas(16) unsigned char r[0x10] = {0}; r[off(fAbs, "bNewAbsoluteLocation")] = 1; r[off(fAbs, "bNewAbsoluteRotation")] = 1;
                r[off(fAbs, "bNewAbsoluteScale")] = 1; api->process_event(c, fAbs, r); }
    if (fMat) if (uintptr_t m = loadAsset(mat)) { alignas(16) unsigned char r[0x20] = {0}; memcpy(r + off(fMat, "Material"), &m, 8); api->process_event(c, fMat, r); }
    return c;
}
// start -> end, world cm; length = the span x slack (1 = taut)
static void cableSpan(uintptr_t c, const Vec& a, const Vec& b, double slack) {
    static uintptr_t fWLoc = findFn("K2_SetWorldLocation", "SceneComponent");
    if (!c || oCabEnd < 0 || !fWLoc) return;
    alignas(16) unsigned char q[0x200] = {0}; memcpy(q + off(fWLoc, "NewLocation"), &a, 24);
    if (off(fWLoc, "bTeleport") >= 0) q[off(fWLoc, "bTeleport")] = 1;
    api->process_event(c, fWLoc, q);
    const Vec e = b + a * -1; wr(c + oCabEnd, &e, 24);
    if (oCabLen >= 0) { const float l = (float)(std::max)(5.0, sqrt(dot(e, e)) * slack); wr(c + oCabLen, &l, 4); }
}

// ---- 24 Dec 2026 crane2: lines and the pendulum ----
// The joint rams (24 Dec) are gone (user: "white double rods going outward plus cables" on every section). The ropes are the
// wire mesh stretched between two exact points every frame -- the CableComponent rope vanished whenever the camera looked
// toward the bow and trailed behind its own ends (verlet lag) -- so both ends are always attached and nothing is culled
// early (drawAlways). One line per span: the whip (tip -> hook block, replacing the blueprint's fixed-length Wire, which
// left a gap at the big crane) and, while the bundle hangs, the load rope (shackle -> bundle ring). No line to the open net:
// the warps carry it (the old tip -> headline cable was the "third winch line").
// crane7b (log 25 Dec 21:22: every rope component spawned, placed and visible, yet nothing drew in game): the parameter of
// USceneComponent::SetWorldScale3D is "NewScale", not "NewScale3D" (that is SetRelativeScale3D's and SetActorScale3D's).
// off() gave -1, the scale went one byte BEFORE the parameter block and the call got a ZERO scale: every rope (the
// world-placed cylinder) and the hook's bundle ("no fish cage") were scaled to nothing. Looked up, never guessed.
static int worldScaleOff(uintptr_t fn) {
    static std::map<uintptr_t, int> cache;
    if (auto it = cache.find(fn); it != cache.end()) return it->second;
    int o = off(fn, "NewScale"); if (o < 0) o = off(fn, "NewScale3D"); if (o < 0) o = 0;
    cache[fn] = o; MT_LOG("fishing: SetWorldScale3D's scale parameter at +%d", o);
    return o;
}
// the wire mesh (a 1 m line along -Z, radius 0.5 m at scale 1) as a cylinder from a to b, radius r (world cm)
static void cylinder(uintptr_t comp, const Vec& a, const Vec& b, double r) {
    static uintptr_t fSet = findFn("K2_SetWorldLocationAndRotation", "SceneComponent"), fWS = findFn("SetWorldScale3D", "SceneComponent");
    if (!comp || !fSet || !fWS) return;
    const Vec d = b + a * -1; const double L = sqrt(dot(d, d));
    if (L < 0.1) { compVisible(comp, false); return; }
    const double dg = 180 / 3.14159265358979;
    alignas(16) unsigned char q[0x200] = {0};
    const double rot[3] = {atan2(sqrt(d.x * d.x + d.y * d.y), -d.z) * dg, atan2(d.y, d.x) * dg, 0};   // -Z along a -> b
    memcpy(q + off(fSet, "NewLocation"), &a, 24); memcpy(q + off(fSet, "NewRotation"), rot, 24);
    if (off(fSet, "bTeleport") >= 0) q[off(fSet, "bTeleport")] = 1;
    api->process_event(comp, fSet, q);
    memset(q, 0, sizeof q); const Vec sc{r / 50, r / 50, L / 100};
    memcpy(q + worldScaleOff(fWS), &sc, 24); api->process_event(comp, fWS, q);
    compVisible(comp, true);
}
// crane7 (user, 25 Dec: "the rope between the 3rd arm tip and the hook ring is STILL not there"): every rope is a component
// of ONE free actor per crane (`lines`, not attached to anything), placed in world space every frame -- the way the tow lines
// on the free rig actor always showed. Round 5's line actors were ATTACHED to the crane's attachment actor and never drew
// (neither did the attached hanging sack: "no fish cage visible"); nothing of ours is attached to the crane any more.
// 0 = the whip (tip sheave -> the gear's eye), 1 / 2 = the net lines from the gear's two eyes (to the bundle, then the boards).
static bool linesReady(Crane& c, const Vec& at) {
    if (dedicatedServer()) return false;
    if (!alive(c.lines)) {
        c.lines = meshActor(kWireMesh, at);
        if (!c.lines.o) { static int told = 0; if (told++ < 3) MT_LOG("fishing: the rope actor did not spawn"); return false; }
        static const int oSMC = off(loadClass(L"/Script/Engine.StaticMeshActor"), "StaticMeshComponent");
        compVisible(oSMC >= 0 ? get<uintptr_t>(c.lines.o + oSMC) : 0, false);   // its own mesh is not a rope
        for (int i = 0; i < 3; i++) { c.lineC[i] = addMeshComp(c.lines.o, kWireMesh); drawAlways(c.lineC[i], 8); compVisible(c.lineC[i], false); c.lineOn[i] = false; }
        MT_LOG("fishing: ropes of crane %p: one free actor %p, whip %p, net lines %p %p", (void*)c.actor.o, (void*)c.lines.o, (void*)c.lineC[0], (void*)c.lineC[1], (void*)c.lineC[2]);
    }
    actorXf(c.lines.o, at, 0, 0, 0);   // first: the components are then put in world space under it
    return true;
}
// rope i from a to b (world cm), radius r0 (cm), thickened with the camera's distance (~1/1600) so it stays a line far off;
// a == nullptr hides it
static void lineSet(Crane& c, int i, const Vec* a, const Vec* b, double r0) {
    const uintptr_t comp = c.lineC[i];
    if (!comp) return;
    if (!a) { if (c.lineOn[i]) { compVisible(comp, false); c.lineOn[i] = false; } return; }
    double r = r0;
    if (alive(camMgr) && fCamLoc) { const Vec e = vec(camMgr.o, fCamLoc), m = (*a + *b) * 0.5, d = e + m * -1; r = (std::max)(r, sqrt(dot(d, d)) / 1600); }
    cylinder(comp, *a, *b, r);
    c.lineOn[i] = true;
}
// A damped pendulum hung from P (world cm): bob c.pb at length r, world gravity plus `pull` (cm/s2, the tow's tension),
// damped relative to the pivot's own motion so it settles on a steady boat and swings only when the boat rolls, pitches or
// turns. c.hd = the direction tip -> bob. easeLen: the length moves to r at a finite speed (the bundle drawn in from astern).
static void pendulum(Crane& c, const Vec& P, double r, const Vec& pull, bool easeLen) {
    const double h = c.pAt < 0 ? 0 : std::clamp(now_s - c.pAt, 0.0, 0.1); c.pAt = now_s;
    r = (std::max)(1.0, r);
    if (!c.pInit || h <= 0 || dot(c.pb + P * -1, c.pb + P * -1) > (4 * (std::max)(r, c.pr) + 3000) * (4 * (std::max)(r, c.pr) + 3000)) {
        c.pInit = true; c.pr = r; c.pb = P + c.hd * r; c.pv = Vec{0, 0, 0}; c.lastP = P; return;   // first sight / teleport
    }
    if (!easeLen || c.pr < 0) c.pr = r;
    else { const double v = (std::max)(600.0, fabs(r - c.pr) / 1.5) * h; c.pr += std::clamp(r - c.pr, -v, v); }
    const Vec vP = (P + c.lastP * -1) * (1 / h);
    const int n = (std::max)(1, (int)ceil(h * 120));
    const double hs = h / n, keep = 1 - exp(-kPendDamp * (c.fill > 0.01 ? 3 : 1) * hs);   // 27 Dec: a full bag settles in a swing or two
    for (int i = 0; i < n; i++) {
        const Vec Pi = c.lastP + (P + c.lastP * -1) * ((i + 1.0) / n);
        c.pv = c.pv + (Vec{0, 0, -981} + pull) * hs;
        c.pv = c.pv + (vP + c.pv * -1) * keep;
        c.pb = c.pb + c.pv * hs;
        const Vec d = c.pb + Pi * -1; const double L = sqrt(dot(d, d));
        const Vec u = L > 1e-3 ? d * (1 / L) : Vec{0, 0, -1};
        c.pb = Pi + u * c.pr;
        c.pv = c.pv + u * -dot(c.pv + vP * -1, u);                      // a rope: no speed along it relative to the pivot
    }
    c.lastP = P;
    const Vec d = c.pb + P * -1; const double L = sqrt(dot(d, d));
    c.hd = L > 1e-3 ? d * (1 / L) : Vec{0, 0, -1};
}

// ---- the net in the water: ONE actor attached to the crane; floats one instanced component; warps two components ----
// Cost: the v5 skinned net set 32 PoseableMesh bones in component space every tick (~7 engine calls each) and re-hung every
// crane's hook every tick; now ~20 calls at 5 Hz while fishing, 20 Hz only while the crane moves, nothing at home.
static void netBuild(Crane& c, const Frame& F) {
    c.net = meshActor(kNetMesh, F.o);
    if (!c.net.o) { MT_LOG("fishing: the net mesh %ls did not load", kNetMesh.c_str()); return; }
    { static const int oSMC2 = off(loadClass(L"/Script/Engine.StaticMeshActor"), "StaticMeshComponent"); c.netMesh = oSMC2 >= 0 ? get<uintptr_t>(c.net.o + oSMC2) : 0; }
    c.rig = meshActor(kWireMesh, F.o);                       // AH: unscaled rig: floats, warps, catch (the net mesh morphs)
    if (!c.rig.o) { MT_LOG("fishing: the net rig did not spawn"); return; }
    { static const int oSMC3 = off(loadClass(L"/Script/Engine.StaticMeshActor"), "StaticMeshComponent"); compVisible(oSMC3 >= 0 ? get<uintptr_t>(c.rig.o + oSMC3) : 0, false); }
    c.floatsIsm = addMeshComp(c.rig.o, kFloatMesh, true);    // v8: NOT attached -- the net is its own body (towUpdate)
    static uintptr_t fAddI = findFn("AddInstance", "InstancedStaticMeshComponent");
    if (c.floatsIsm && fAddI)
        for (int i = 0; i < NFLOAT; i++) {                 // crane7: no cod-end buoy (user: "a weird floating thing at the net's end")
            alignas(16) unsigned char q[0x100] = {0};
            FishXf x{}; x.q[3] = 1; x.s[0] = x.s[1] = x.s[2] = 1;
            if (i < NFLOAT) { x.t[0] = kFloatP[i][0]; x.t[1] = kFloatP[i][1]; x.t[2] = kFloatP[i][2]; }
            memcpy(q + off(fAddI, "InstanceTransform"), &x, sizeof x);
            api->process_event(c.floatsIsm, fAddI, q);
        }
    drawAlways(c.netMesh, 3); drawAlways(c.floatsIsm, 4);
    c.catchC = addMeshComp(c.rig.o, kSackMesh[0]);
    compVisible(c.catchC, false);
    c.catchRegion = 0; c.catchShown = -1;
    MT_LOG("fishing: net built on crane %p (net %p, floats %p)", (void*)c.actor.o, (void*)c.net.o, (void*)c.floatsIsm);
}
// ---- the towed net (v8, deploy AD: "it should behave like a second body winched behind the boat") ----
// The net is its own body: a point (the headline's middle) with a velocity, held to the sea by its floats, slowed by the
// water and pulled by a rope from the shackle under the hook block. The winch (automatic, no interaction) pays the rope
// out while deploying and reels it in while hauling. So it trails, swings wide when the boat turns hard, lags when it
// speeds up, and the hook block swings toward it with the tension. Every machine runs it for its own picture.
static double seaAt(const Vec& p) { return sea::base ? sea::surface(p.x, p.y, sea::base) : p.z; }
static Vec flatUnit(Vec v) { v.z = 0; const double n = sqrt(dot(v, v)); return n > 1e-6 ? v * (1 / n) : Vec{1, 0, 0}; }
static Vec tipW(const Crane& c, const Frame& F) { return toWorld(F, tipLocal(c, F)); }
static double shackleOf(const Crane& c) { return c.kind == 2 ? 0 : c.geo->shackle(); }   // AP: a roll net's rope leaves the roller itself
// a body step: rope (pulling only), drag, floats; ropeZ = how much of the rope's pull acts vertically (0 while fishing:
// the floats carry the headline; 1 while hauling: the winch lifts it)
static void towStep(Crane& c, const Vec& S, const Vec& vS, double zT, double ropeZ, double h) {
    Vec a{0, 0, 0};
    const Vec d = c.np + S * -1; const double L = sqrt(dot(d, d));
    c.tension = 0;
    if (L > c.rope && L > 1) {
        const Vec u = d * (1 / L);
        const double acc = kRopeW * kRopeW * (L - c.rope) + 2 * kRopeZeta * kRopeW * dot(c.nv + vS * -1, u);
        if (acc > 0) { c.tension = acc; a = a + Vec{-u.x * acc, -u.y * acc, -u.z * acc * ropeZ}; }
    }
    const Vec vh{c.nv.x, c.nv.y, 0}; const double sp = sqrt(dot(vh, vh));
    a = a + vh * -(kDragLin + kDragQuad * sp);
    a.z += kBobW * kBobW * (zT - c.np.z) - 2 * kBobZeta * kBobW * c.nv.z;
    c.nv = c.nv + a * h;
    c.np = c.np + c.nv * h;
}
// UE's FRotationMatrix axes of a rotator (pitch, yaw, roll in degrees)
static void rotAxes(double Pd, double Yd, double Rd, Vec& X, Vec& Y, Vec& Z) {
    const double k = 3.14159265358979 / 180, SP = sin(Pd * k), CP = cos(Pd * k), SY = sin(Yd * k), CY = cos(Yd * k), SR = sin(Rd * k), CR = cos(Rd * k);
    X = {CP * CY, CP * SY, SP};
    Y = {SR * SP * CY - CR * SY, SR * SP * SY + CR * CY, -SR * CP};
    Z = {-(CR * SP * CY + SR * SY), CY * SR - CR * SP * SY, CR * CP};
}
// the hook gear's rotator: its -Z along c.hd (the pendulum's direction), keeping the crane's yaw -- -Z = (cR sP, -sR, -cR cP)
// in the yaw frame
static void gearRot(const Crane& c, const Frame& F, double& Pd, double& Yd, double& Rd) {
    const double yc = atan2(F.f.y, F.f.x), dg = 180 / 3.14159265358979;
    const Vec fw{cos(yc), sin(yc), 0}, rt{-sin(yc), cos(yc), 0};
    const double hf = dot(c.hd, fw), hr = dot(c.hd, rt);
    Rd = asin(std::clamp(-hr, -1.0, 1.0)) * dg; Pd = atan2(hf, -c.hd.z) * dg; Yd = yc * dg;
}
// a point of the hook gear (gear frame, cm at crane scale 1; origin = where the whip enters it) in world cm
static Vec gearW(const Crane& c, const Frame& F, const Vec& l) {
    double Pd, Yd, Rd; gearRot(c, F, Pd, Yd, Rd);
    Vec X, Y, Z; rotAxes(Pd, Yd, Rd, X, Y, Z);
    return tipW(c, F) + c.hd * (c.geo->at * F.s) + (X * l.x + Y * l.y + Z * l.z) * F.s;
}
// the net line eye on the gear's +Y (side 1) or -Y (side -1)
static Vec eyeW(const Crane& c, const Frame& F, double side) {
    if (c.kind == 2) return tipW(c, F);                                  // the roll net: the rope leaves the fairlead
    return gearW(c, F, {0, side * c.geo->eyeY, -c.geo->eyeZ});
}
// the tip sheave's centre, where the whip leaves the arm (it hangs off the sheave's bottom, inside its rim)
static Vec sheaveW(const Crane& c, const Frame& F) {
    static uintptr_t fU = findFn("GetUpVector", "SceneComponent");
    const Vec T = tipW(c, F);
    if (c.kind == 2 || !c.s[2] || !fU) return T;
    Vec u{}; api->process_event(c.s[2], fU, &u);
    return T + u * (-kSheaveUp * F.s);
}
// 26 Dec (user: "from the third arm two cables, one dangling, one static"): the blueprint's own fixed line, SM_BT_HoistWire
// bolted to S3, still showed beside the whip. It was looked up by the name "Wire" and hidden; FNames compare without case and
// print the casing the pool met first, so the lookup can come back empty. Found by its MESH now, and the mesh taken off it.
static void clearHoistWires(uintptr_t act) {
    static uintptr_t fComps = findFn("K2_GetComponentsByClass", "Actor"), fSetM = setMeshFn();
    static const int oMesh = cSM ? off(cSM, "StaticMesh") : -1;
    if (!fComps || !fSetM || oMesh < 0) return;
    CompsParm p = {cSM, 0, 0, 0};
    api->process_event(act, fComps, &p);
    for (int i = 0; p.data && i < p.num && i < 64; i++) {
        const uintptr_t c = get<uintptr_t>(p.data + 8ull * i), m = c ? get<uintptr_t>(c + oMesh) : 0;
        std::string n = m ? objName(m) : ""; for (char& ch : n) ch = (char)tolower((unsigned char)ch);
        if (n != "sm_bt_hoistwire") continue;
        alignas(16) unsigned char q[0x20] = {0}; api->process_event(c, fSetM, q);
        static int told = 0;
        if (told++ < 4) MT_LOG("fishing: crane %p: the fixed hoist line (component \"%s\") taken off, the whip replaces it", (void*)act, objName(c).c_str());
    }
}
// the hook gear hangs along c.hd from the tip; bag: also hang the stowed bundle at the throat (not while it rides down on
// the net lines: towUpdate places it). The whip (rope 0) is drawn sheave -> the gear's eye, every frame, with it.
static void hangHook(Crane& c, const Frame& F, bool bag = true) {
    static uintptr_t fSet = findFn("K2_SetWorldLocationAndRotation", "SceneComponent");
    if (!fSet) return;
    const Vec T = tipW(c, F);
    double Pd, Yd, Rd; gearRot(c, F, Pd, Yd, Rd);
    auto put = [&](uintptr_t comp, double down) {
        if (!comp) return;
        alignas(16) unsigned char q[0x200] = {0};
        const Vec w = T + c.hd * (down * F.s);
        const double rot[3] = {Pd, Yd, Rd};
        memcpy(q + off(fSet, "NewLocation"), &w, 24); memcpy(q + off(fSet, "NewRotation"), rot, 24);
        if (off(fSet, "bTeleport") >= 0) q[off(fSet, "bTeleport")] = 1;
        api->process_event(comp, fSet, q);
    };
    put(c.hook, c.geo->at);
    if (bag && c.kind != 2) {   // AP: a roll net's "Bag" is its drum wrap. Round 4: at home it is the crane's size (a tow left it net-sized or shrunk)
        put(c.bag, c.geo->throat);
        static uintptr_t fWSb = findFn("SetWorldScale3D", "SceneComponent");
        if (fWSb && c.bag) { alignas(16) unsigned char q[0x40] = {0}; const Vec v{F.s, F.s, F.s}; memcpy(q + worldScaleOff(fWSb), &v, 24); api->process_event(c.bag, fWSb, q); }
    }
    const Vec J = gearW(c, F, {0, 0, 0});
    if (!linesReady(c, J)) return;
    if (c.kind != 2) { const Vec a = sheaveW(c, F); lineSet(c, 0, &a, &J, (std::max)(1.0, 1.6 * F.s)); }
    else if (!c.net.o || c.openNow <= 0.01) lineSet(c, 0, nullptr, nullptr, 0);   // 27 Dec: else towUpdate draws the roll net's warp
}
// AG: rope, warps and net vanished from some angles and distances. Their bounds are the mesh's own box under the component
// transform, and the warps are a 1 m rope stretched up to 40 m and the net a scaled shell, so occlusion and frustum tests
// on those boxes ran tight; and a component spawned at the origin can keep a stale box for a frame. Bigger bounds (cheap:
// a few primitives) and no occluder role keep them drawn whenever they are in view.
static void drawAlways(uintptr_t comp, float scale) {
    static uintptr_t fBS = findFn("SetBoundsScale", "PrimitiveComponent");
    if (!comp || !fBS) return;
    unsigned char q[0x10] = {0}; memcpy(q + off(fBS, "NewBoundsScale"), &scale, 4);
    api->process_event(comp, fBS, q);
}
// AH (user): the net UNFOLDS from the bundle -- a compressed net (about the bundle's size) opening along its axes: length
// first, then height, then width, smooth in "open" 0..1. Per-axis scale of the net mesh (x the boat's net size).
static Vec morphScale(double open, double size) {
    auto st = [](double a, double b, double f) { const double u = std::clamp((f - a) / (b - a), 0.0, 1.0); return u * u * (3 - 2 * u); };
    // AI (user: the bundle -> net change looked instant): over the first quarter the compressed net GROWS out of the
    // bundle (from 15 % of its compressed size) while the bundle shrinks away (bundleScale), so no stage snaps
    const double grow = 0.15 + 0.85 * st(0.0, 0.25, open);
    return Vec{0.08 + 0.92 * st(0.0, 0.7, open), 0.16 + 0.84 * st(0.25, 1.0, open), 0.25 + 0.75 * st(0.1, 0.85, open)} * (size * grow);
}
static double bundleScale(double open) {   // the bundle, as a fraction of its full size: gone by open 0.25
    const double u = std::clamp(open / 0.25, 0.0, 1.0);
    return 1.0 - 0.95 * u * u * (3 - 2 * u);
}
static void actorXf(uintptr_t a, const Vec& at, double yaw, double pitch, double roll) {
    static uintptr_t fLR = findFn("K2_SetActorLocationAndRotation", "Actor");
    if (!a || !fLR) return;
    alignas(16) unsigned char q[0x200] = {0};
    const double rot[3] = {pitch, yaw, roll};
    memcpy(q + off(fLR, "NewLocation"), &at, 24); memcpy(q + off(fLR, "NewRotation"), rot, 24);
    if (off(fLR, "bTeleport") >= 0) q[off(fLR, "bTeleport")] = 1;
    api->process_event(a, fLR, q);
}
static void netXf(Crane& c, const Vec& S3) {
    static uintptr_t fSc = findFn("SetActorScale3D", "Actor");
    // round 4 (user: "doesn't float convincingly"): near the surface the net rides the waves -- pitched and rolled by the
    // sea's slope over its length and mouth, eased; deep (or still a bundle) it hangs level
    {
        const double h = c.nAt < 0 ? 0 : std::clamp(now_s - c.nAt, 0.0, 0.1); c.nAt = now_s;
        double wp = 0, wr_ = 0;
        if (sea::base && c.openNow > 0.5 && c.towD < 150) {
            const double yr = c.nyaw * 3.14159265358979 / 180, Lh = 350 * (std::max)(1.0, S3.x), Wh = 200 * (std::max)(1.0, S3.y);
            const Vec fw{cos(yr), sin(yr), 0}, rt{-sin(yr), cos(yr), 0};
            const double dg = 180 / 3.14159265358979;
            wp = atan2(seaAt(c.np + fw * Lh) - seaAt(c.np + fw * -Lh), 2 * Lh) * dg;
            wr_ = -atan2(seaAt(c.np + rt * Wh) - seaAt(c.np + rt * -Wh), 2 * Wh) * dg;
        }
        const double k = 1 - exp(-3.0 * h);
        c.npitch += (std::clamp(wp, -20.0, 20.0) - c.npitch) * k; c.nroll += (std::clamp(wr_, -20.0, 20.0) - c.nroll) * k;
    }
    actorXf(c.net.o, c.np, c.nyaw, c.npitch, c.nroll); actorXf(c.rig.o, c.np, c.nyaw, c.npitch, c.nroll);
    const Vec d = S3 + c.scNow3 * -1;
    if (fSc && dot(d, d) > 1e-6) { alignas(16) unsigned char q[0x80] = {0}; memcpy(q + off(fSc, "NewScale3D"), &S3, 24); api->process_event(c.net.o, fSc, q); c.scNow3 = S3; }
}
static double sackScale(const Crane& c, const Frame& F) { return (0.5 + 0.5 * c.fill) * F.s; }
// 26 Dec (user: the raised catch "stays rotated toward the ship, then instantly becomes the hanging sack"): while the net
// closes, the catch's mouth is drawn to the lift point; once that is out of the water (c.hang, step) it swings down to hang
// plumb from it and takes the carried sack's size, so at the hook it IS the sack (sackUpdate places the same pose)
static void catchSwing(Crane& c, const Frame& F, const Vec& bow, const Vec& S3, double open) {
    static uintptr_t fSet = findFn("K2_SetWorldLocationAndRotation", "SceneComponent"), fSR = findFn("SetRelativeScale3D", "SceneComponent");
    if (!fSet || !fSR) return;
    double Pd, Yd, Rd; gearRot(c, F, Pd, Yd, Rd);
    Vec NX, NY, NZ, GX, GY, GZ; rotAxes(c.npitch, c.nyaw, c.nroll, NX, NY, NZ); rotAxes(Pd, Yd, Rd, GX, GY, GZ);
    Vec at, sc{1, 1, 1}; double r[3];
    if (c.shark) sharkPose(c.np, NX, NZ, bow, GZ, S3, smoother(c.hang), smoother(open), at, r);
    else catchPose(c.np, NX, NZ, GX, GZ, S3, c.size, c.fill, sackScale(c, F), smoother(c.hang), smoother(open), at, r, sc);
    alignas(16) unsigned char q[0x200] = {0};
    memcpy(q + off(fSet, "NewLocation"), &at, 24); memcpy(q + off(fSet, "NewRotation"), r, 24);
    if (off(fSet, "bTeleport") >= 0) q[off(fSet, "bTeleport")] = 1;
    api->process_event(c.catchC, fSet, q);
    memset(q, 0, sizeof q); memcpy(q + off(fSR, "NewScale3D"), &sc, 24); api->process_event(c.catchC, fSR, q);   // the rig is unscaled
}
// every tick while the net is off the crane. mode 0: paying out (k 0..1, placed: the winch lays it astern), 1: towed,
// 2: hauling (k 0..1, the rope reels in)
// 27 Dec: where a roll net's bag is set down (its bottom, world): on the deck inboard of the drum, traced once per haul
static Vec homeW(Boat& b, Crane& c, const Frame& F) {
    const Frame V = frameOf(b.veh.o);
    if (!c.homeSet) {
        const Tune T = tuneFor(classOf(b.veh.o));
        Vec l = toLocal(V, toWorld(F, {0, -(rollGeo(c).flange + 90), 0})); const double z0 = l.z;
        if (T.hull) { l.x = std::clamp(l.x, T.lo.x + 150, T.hi.x - 150); l.y = std::clamp(l.y, T.lo.y + 60, T.hi.y - 60); }
        l = deckSpot(b.veh.o, l, T); l.z -= 30;                          // deckSpot: 30 cm over what it hit
        if (T.hull && l.z > T.hi.z + 20) l.z = z0;                       // no deck found there: the drum's own level
        c.home = l; c.homeSet = true;
        MT_LOG("fishing: crane %p sets its catch on the deck at %.0f %.0f %.0f", (void*)c.actor.o, l.x, l.y, l.z);
    }
    return toWorld(V, c.home);
}
static void towUpdate(Crane& c, Boat& b, const Frame& F, int mode, double k) {
    if (!c.net.o) netBuild(c, F);
    if (!alive(c.net)) { c.net = {}; return; }
    const double h = c.towAt < 0 ? 0 : std::clamp(now_s - c.towAt, 0.0, 0.1); c.towAt = now_s;
    const Vec T = tipW(c, F), aft = flatUnit(vec(b.veh.o, fFwd)) * -1;
    const double sh = shackleOf(c) * F.s;
    // phases (v9): 0 lower the bundle on the rope (k = the levers' lower), 5 open it into the net (k = open), 1 tow.
    // "open" (0..1) is how far the net is spread: 0 = the compact bundle
    const double R = kNetOut * c.size, deep = kBundleDepth * sqrt(c.size);   // crane7 (user: "a rope dangles down further than it should"): 2.4 m under the sea on the trawler, was 10 m
    double sc = 1, open = 1;
    const Vec down{0, 0, -1};
    // 24 Dec: the rope to the bundle is measured once, when the net first goes over (shackle to the sea there + the working
    // depth), and kept: a fixed length off the crane, riding with the ship, never chasing the waves or the seabed
    if (c.kind == 2) { if (c.rLowFix < 0) { const Vec d = rollHaul(rollGeo(c), F, 1, seaAt(T) - deep) + T * -1; c.rLowFix = sqrt(dot(d, d)); } }
    else if (c.rLowFix < 0) { const Vec S0 = T + down * sh; c.rLowFix = (std::max)(200.0, S0.z - (seaAt(S0) - deep)); }
    const double rLow = c.rLowFix;                                          // shackle -> bundle
    Vec S;
    if (mode == 0 && c.kind == 2) {
        // 27 Dec: a roll net's bag is on the winch line, never on a pendulum (roll_home.hpp); after a close it is drawn in from where it was
        const RollGeo& G = rollGeo(c);
        const Vec tgt = rollHaul(G, F, k, seaAt(rollHaul(G, F, 1, 0)) - deep);
        if (c.blend <= 0) c.npFrom = c.np + tgt * -1;
        if (c.blend < 1) c.blend = (std::min)(1.0, c.blend + h / 2);
        c.np = tgt + c.npFrom * (1 - smoother(c.blend));
        const double in = smoother(c.inK), len = c.fill > 0.01 ? 137.5 * sackScale(c, F) / F.s : 0;
        c.hd = unitOf(Vec{0, 0, -1} * (1 - in) + F.u * -in, {0, 0, -1});
        if (c.inK > 0) {
            Vec end{0, 0, 0};                                            // empty: back round the drum
            if (len > 0) { end = toLocal(F, homeW(b, c, F)); end.z += len; }
            const Vec p = rollPath(G, end, len, 40.0 * len / 137.5, c.inK);
            c.np = toWorld(F, p) + (c.np + toWorld(F, {0, G.out.y + G.upOut, G.out.z}) * -1) * (1 - in);
        }
        S = T; c.rope = sqrt(dot(c.np + S * -1, c.np + S * -1)); c.nv = vec(b.veh.o, fVel); c.tension = 0;
        const double yw = atan2(-aft.y, -aft.x) * 180 / 3.14159265358979;
        c.nyaw = c.towLive ? c.nyaw + wrapDeg(yw - c.nyaw) * (1 - exp(-3.0 * h)) : yw;
        c.towLive = true; open = 0;
    } else if (mode == 0) {
        // crane2 (user: "swings constantly at full amplitude"): the bundle hangs as a damped pendulum from the tip, world
        // gravity, so the boat's roll swings it a little and it settles; after a close it is drawn in from astern
        if (c.blend < 1) { c.pb = c.np; c.pv = c.nv; c.pr = sqrt(dot(c.np + T * -1, c.np + T * -1)); c.blend = 1; }
        // crane7: it leaves from where it hung on the hook (the throat), so the first step down does not jump
        const double r0 = (std::max)(30.0, (c.geo->throat - shackleOf(c)) * F.s);
        c.rope = r0 + ((std::max)(r0, rLow) - r0) * smoother(k);
        pendulum(c, T, sh + c.rope, {0, 0, 0}, true);
        S = T + c.hd * sh; c.np = c.pb;
        c.nv = vec(b.veh.o, fVel); c.tension = 0;
        const double yw = atan2(-aft.y, -aft.x) * 180 / 3.14159265358979;
        c.nyaw = c.towLive ? c.nyaw + wrapDeg(yw - c.nyaw) * (1 - exp(-3.0 * h)) : yw;   // after a close it turns, never snaps
        c.towLive = true;
        open = 0;
    } else {
        // the hook block hangs at the tip, swung toward the net by the rope's tension (last step's), a damped pendulum
        const Vec dn = c.np + c.pb * -1; const double Ln = sqrt(dot(dn, dn));
        const Vec pull = Ln > 1 ? dn * ((std::min)(1.5, c.tension / kSwing) * 981 / Ln) : Vec{0, 0, 0};
        if (c.kind == 2) c.hd = {0, 0, -1}; else pendulum(c, T, sh, pull, false);   // 27 Dec: sh is 0 there -- a 1 cm pendulum, spinning
        S = T + c.hd * sh;
        if (!c.towLive || sqrt(dot(c.np + S * -1, c.np + S * -1)) > (std::max)(3 * R, 3000.0)) {   // a teleport / first sight while towing
            c.rope = R; c.np = S + aft * R; c.np.z = seaAt(c.np); c.nv = vec(b.veh.o, fVel); c.tension = 0; c.towLive = true;
            c.nyaw = atan2(-aft.y, -aft.x) * 180 / 3.14159265358979;
        } else {
            // 5 open: the winch pays out from the bundle's depth to the full rope while the floats rise and the net spreads
            // (at a standstill too: the winch lays it astern); 1 tow
            const Vec vS = h > 0 ? (S + c.lastS * -1) * (1 / h) : vec(b.veh.o, fVel);
            open = mode == 5 ? std::clamp(k, 0.0, 1.0) : 1;
            // crane2 b: the net's top is held at the tow depth (the winch's towD) and the rope paid out to reach it R astern
            const double zNet = seaAt(c.np) - c.towD, ropeOpen = sqrt(R * R + (S.z - zNet) * (S.z - zNet));
            c.rope = rLow + (ropeOpen - rLow) * open;
            const double zLow = c.kind == 2 ? seaAt(c.np) - deep : (S + down * rLow).z, zT = zLow * (1 - open) + zNet * open;
            const int n = (std::max)(1, (int)ceil(h / (1.0 / 60)));
            for (int i = 0; i < n; i++) {
                towStep(c, S, vS, zT, 0.0, h / n);
                if (mode == 5) { const Vec d = c.np + S * -1; if (sqrt(dot(d, d)) < c.rope * 0.98) c.nv = c.nv + aft * (250 * h / n); }   // the winch lays it astern
            }
            // the mouth (net +X) faces its tow point; its own path counts only while it moves TOWARD the boat's side of it
            // (crane7, user: "the net reversed itself" -- round 4 followed the net's velocity, which points astern when the
            // boat stops or backs and the net drifts on, so the whole net turned round)
            const Vec toS = S + c.np * -1;
            const double sp = sqrt(c.nv.x * c.nv.x + c.nv.y * c.nv.y);
            if (toS.x * toS.x + toS.y * toS.y > 100 * 100) {
                const double toward = atan2(toS.y, toS.x) * 180 / 3.14159265358979, along = atan2(c.nv.y, c.nv.x) * 180 / 3.14159265358979;
                const double dv = wrapDeg(along - toward);
                const double w = std::clamp((sp - 40) / 120, 0.0, 1.0) * std::clamp((60 - fabs(dv)) / 30, 0.0, 1.0) * 0.5;
                c.nyaw += wrapDeg(toward + dv * w - c.nyaw) * (1 - exp(-kYawRate * h));
            }
        }
    }
    c.lastS = S;
    Vec S3 = morphScale(open, c.size);
    {   // 27 Dec: in shallow water the net spreads flatter, its lowest point (2.9 m x its scale) half a metre over the floor
        const double fit = std::clamp((depthUnder(b) - 50 - c.towD) / (290 * c.size), 0.3, 1.0);
        c.zFit += (fit - c.zFit) * (1 - exp(-1.0 * h));                  // the depth is read every 3 s: eased
        S3.z *= c.zFit;
    }
    sc = (S3.x + S3.y + S3.z) / 3;
    c.openNow = open;
    netXf(c, S3);
    // the bundle (the BP's Bag) rides at the net's point while the net is closed; the net and its floats show once it spreads
    {
        static uintptr_t fSetW = findFn("K2_SetWorldLocationAndRotation", "SceneComponent"), fWS = findFn("SetWorldScale3D", "SceneComponent");
        const bool bundle = open < 0.25;                      // cross-scaled with the growing net (morphScale/bundleScale)
        if (c.bag && fSetW && bundle) {
            alignas(16) unsigned char q[0x200] = {0};
            double Pd, Yd, Rd; gearRot(c, F, Pd, Yd, Rd);
            const double home = mode == 0 ? 1 - smoother(k) : 0;   // 26 Dec: up at the hook it has the hook's lean and the crane's size
            const double rot[3] = {Pd * home, Yd, Rd * home};
            memcpy(q + off(fSetW, "NewLocation"), &c.np, 24); memcpy(q + off(fSetW, "NewRotation"), rot, 24);
            if (off(fSetW, "bTeleport") >= 0) q[off(fSetW, "bTeleport")] = 1;
            api->process_event(c.bag, fSetW, q);
            if (fWS) {   // world scale: the net's size out at sea, shrinking away as the net grows out of it (or the sack takes over)
                memset(q, 0, sizeof q); const double g = (c.size + (F.s - c.size) * home) * bundleScale(open) * (c.fill > 0.01 ? 1 - 0.95 * smoother(c.hang) : 1); const Vec v{g, g, g};
                memcpy(q + worldScaleOff(fWS), &v, 24); api->process_event(c.bag, fWS, q);
            }
        }
        const bool sackOnly = c.fill > 0.01 && c.hang >= 1;
        if (c.kind == 2 && c.bag && sackOnly && c.inK > 0) {             // 27 Dec: the net winds back onto the drum while its catch goes over
            const double g = 0.65 + 0.35 * smoother(c.inK); compRelXf(c.bag, {0, 0, rollGeo(c).axle * (1 - g)}, 0, 0, {1, g, g});
        }
        compVisible(c.bag, bundle && (!sackOnly || (c.kind == 2 && c.inK > 0)));
        compVisible(c.netMesh, open > 0); compVisible(c.floatsIsm, open > 0.25);
    }
    // the tow pulls the boat where the rope leaves it, and the crane weighs on it where it stands (authority: physics)
    if (authority()) {
        static uintptr_t fRoot = findFn("K2_GetRootComponent", "Actor"), fF = findFn("AddForceAtLocation", "PrimitiveComponent"),
                         fMass = findFn("GetMass", "PrimitiveComponent");
        uintptr_t root = 0; if (fRoot) api->process_event(b.veh.o, fRoot, &root);
        if (root && fF) {
            float bm = 0; if (fMass) { struct { float r; } m{}; api->process_event(root, fMass, &m); bm = m.r; }
            const Vec d = c.np + S * -1; const double L = sqrt(dot(d, d));
            double Fm = kNetMass * c.size * c.size * (1 + 2 * c.fill) * c.tension;
            if (bm > 0) Fm = (std::min)(Fm, kTowMaxG * bm * 981.0);
            auto push = [&](const Vec& f, const Vec& at) {
                alignas(16) unsigned char q[0x80] = {0};
                memcpy(q + off(fF, "Force"), &f, 24); memcpy(q + off(fF, "Location"), &at, 24);
                api->process_event(root, fF, q);
            };
            if (L > 1 && Fm > 0) push(d * (Fm / L), S);
            if (kCraneMass > 0) push(Vec{0, 0, -kCraneMass * (c.ownDrum ? 0.25 : F.s * F.s) * 981.0}, F.o);   // a bigger crane weighs more
        }
    }
    // the hook gear swings toward the net as the lines take the strain; hangHook also draws the whip to its eye
    hangHook(c, F, false);
    // crane7: the two net lines run from the gear's two eyes to the bundle's ring while it is a bundle (they lower it: no
    // third line), sliding out to the otter boards as the net spreads. The boards are kDoor x the net mesh's scale in the
    // rig's FULL rotation (round 4 pitched and rolled the net on the waves but placed the lines by its yaw alone: the
    // "net lines out of sync with the eyes"); eyes and boards come from the same transforms the gear and net were just
    // given, so every line ends on its point (hook_check.py checks it pose by pose).
    {
        Vec NX, NY, NZ; rotAxes(c.npitch, c.nyaw, c.nroll, NX, NY, NZ);
        double Pd, Yd, Rd; gearRot(c, F, Pd, Yd, Rd); Vec GX, GY, GZ; rotAxes(Pd, Yd, Rd, GX, GY, GZ);
        const double side = dot(NY, GY) >= 0 ? 1 : -1;                   // door 0 (net -Y) takes the eye on that side
        const double w = std::clamp(open / 0.25, 0.0, 1.0), ws = w * w * (3 - 2 * w);
        // 27 Dec: a roll net pulls on ONE warp that splits a third of the way out: two lines straight off the fairlead spread
        // too early and cut through the fishing boat's outboards (inner sides 30 cm off the centre line)
        const Vec Tr = tipW(c, F), bridle = Tr + (c.np + Tr * -1) * (0.35 * ws);
        if (c.kind == 2 && open > 0.01) lineSet(c, 0, &Tr, &bridle, (std::max)(2.2, 1.2 * F.s));
        for (int i = 0; i < 2; i++) {
            const double sg = i == 0 ? -1 : 1;
            const Vec eye = c.kind == 2 ? bridle : eyeW(c, F, sg * side);
            const Vec ring{0, sg * 6 * c.size, 0}, board{kDoor[i][0] * S3.x, kDoor[i][1] * S3.y, kDoor[i][2] * S3.z};
            const Vec l = ring * (1 - ws) + board * ws;
            Vec end = c.np + NX * l.x + NY * l.y + NZ * l.z;
            if (c.shark && ws < 1) {                                     // 26 Dec: closed round the giant shark, the lines hold its two bands
                Vec sa, SX, SY, SZ; double r[3]; sharkPose(c.np, NX, NZ, aft * -1, GZ, S3, smoother(c.hang), smoother(open), sa, r);
                rotAxes(r[0], r[1], r[2], SX, SY, SZ);
                end = end * ws + sharkBandAt(sa, SX, SZ, i) * (1 - ws);
            }
            if (c.kind == 2 && c.inK > 0) lineSet(c, 1 + i, nullptr, nullptr, 0);   // over the drum: off the lines
            else lineSet(c, 1 + i, &eye, &end, (std::max)(2.2, 1.2 * F.s));
        }
    }
    // floats: each rides its own wave (10 Hz), within kFloatReach of the headline
    static uintptr_t fUpd = findFn("UpdateInstanceTransform", "InstancedStaticMeshComponent");
    if (c.floatsIsm && fUpd) {                                           // every frame (no 10 Hz stepping)
        const double dtF = c.floatsAt < 0 ? 1e9 : now_s - c.floatsAt; c.floatsAt = now_s;
        // 24 Dec (user: "the net seems to have no end"): the last instance is a big cod-end buoy on the surface over the tail
        // (net_ring t=1, x -7 m x the net's length scale), so the net's length -- and it growing as it opens -- reads above water
        for (int i = 0; i < NFLOAT; i++) {                              // crane7: the cod-end buoy is gone
            Vec l{kFloatP[i][0] * S3.x, kFloatP[i][1] * S3.y, kFloatP[i][2] * S3.z};
            if (sea::base && open > 0.9) {
                const Vec w = c.np + yawed(l, c.nyaw);
                // on the headrope, lifted by the wave under it relative to the net's middle (tow_sim.py checks it)
                const double want = l.z + std::clamp(seaAt(w) - seaAt(c.np), -kFloatReach * c.size, kFloatReach * c.size);
                c.floatZ[i] += (want - c.floatZ[i]) * (1 - exp(-dtF / kFloatTau));
                l.z = c.floatZ[i];
            } else c.floatZ[i] = l.z;
            alignas(16) unsigned char q[0x100] = {0};
            const double bs = 1.0;
            FishXf x{}; x.q[3] = 1; x.s[0] = x.s[1] = x.s[2] = bs; x.t[0] = l.x; x.t[1] = l.y; x.t[2] = l.z;
            q[off(fUpd, "InstanceIndex")] = (unsigned char)i;
            memcpy(q + off(fUpd, "NewInstanceTransform"), &x, sizeof x);
            if (off(fUpd, "bMarkRenderStateDirty") >= 0) q[off(fUpd, "bMarkRenderStateDirty")] = i == NFLOAT - 1;
            if (off(fUpd, "bTeleport") >= 0) q[off(fUpd, "bTeleport")] = 1;
            api->process_event(c.floatsIsm, fUpd, q);
        }
    }
    if (c.catchShown >= 0 && fabs(sc - c.catchSc) > 0.01) { c.catchShown = -1; c.catchSc = sc; }   // re-place it as the net morphs
    if (!c.netSaid && mode == 1) {   // once per net
        c.netSaid = true;
        const Vec nw = locOfActor(c.net.o);
        MT_LOG("fishing: towed net of crane %p at %.0f cm from its body point, %.0f m astern of the shackle, rope %.0f m",
               (void*)c.actor.o, sqrt(dot(nw + c.np * -1, nw + c.np * -1)), sqrt(dot(c.np + S * -1, c.np + S * -1)) / 100, c.rope / 100);
    }
    // the catch: a sack of the region's fish grows in the cod end
    if (c.catchC) {
        const int r = sackRegion(c), shown = (int)(c.fill * 20);
        if (open < 1) c.catchShown = -1;                                 // moving: placed below, every frame
        if (shown != c.catchShown || r != c.catchRegion) {
            if (r != c.catchRegion) {
                static uintptr_t fSet = setMeshFn();
                const uintptr_t m = loadAsset(kSackMesh[r]);
                if (fSet && m) { alignas(16) unsigned char q[0x20] = {0}; memcpy(q + off(fSet, "NewMesh"), &m, 8); api->process_event(c.catchC, fSet, q); }
                c.catchRegion = r;
            }
            // 24 Dec (user: a fuller cod end with more fish): the catch sits IN the cod end (fish_models net_ring t=1: x -7 m,
            // centre z -0.30 m; the old -230 cm hung it 2 m under the net), its bottom at the tail, lying forward, swelling
            const double g = 0.25 + 0.95 * c.fill;
            if (c.shark) compRelXf(c.catchC, {-700 * S3.x, 0, -30 * S3.z - 60}, 0, 0, Vec{1, 1, 1});   // as sharkPose with the net open
            else compRelXf(c.catchC, {-700 * S3.x, 0, -30 * S3.z - 60 * g * c.size}, 0, -80, Vec{g * 1.5, g * 1.5, g * 1.1} * c.size);
            compVisible(c.catchC, c.fill > 0.01);
            c.catchShown = shown;
        }
        if (open < 1 && c.fill > 0.01) catchSwing(c, F, aft * -1, S3, open);
    }
}
static void netHide(Crane& c) { c.rLowFix = -1; drop(c.net); drop(c.rig); c.scNow3 = {-1, -1, -1}; c.openNow = 0; c.netSaid = false; c.floatAt = -1; c.towLive = false; c.towAt = -1; c.floatsAt = -1; c.scNow = -1; c.floatsIsm = 0; c.catchC = 0; }

// ---- the carried sack under the hook ----
// crane7: a FREE actor (not attached to the crane: attached actors never drew -- "no fish cage visible"), placed in world
// space every frame: its top at the hook's throat, hanging along the pendulum (-Z = c.hd), at the crane's scale
static void sackUpdate(Boat& b, Crane& c, const Frame& F, const Vec& bow) {
    if (!c.sack.o) {
        c.sack = meshActor(kSackMesh[sackRegion(c)], F.o);
        if (c.sack.o) solidForPeople(c.sack.o);
    }
    if (!alive(c.sack)) { c.sack = {}; return; }
    static uintptr_t fSc = findFn("SetActorScale3D", "Actor");
    const double s = sackScale(c, F);
    double Pd, Yd, Rd; gearRot(c, F, Pd, Yd, Rd);
    if (c.shark) {   // 26 Dec: level under the hook at its own size, slung by the two net lines; nose toward the bow
        Vec GX, GY, GZ, SX, SY, SZ, at; double r[3]; rotAxes(Pd, Yd, Rd, GX, GY, GZ);
        const Vec np = tipW(c, F) + c.hd * (c.geo->throat * F.s);
        sharkPose(np, bow, GZ, bow, GZ, {0, 0, 0}, 1, 0, at, r);
        actorXf(c.sack.o, at, r[1], r[0], r[2]); rotAxes(r[0], r[1], r[2], SX, SY, SZ);
        for (int i = 0; i < 2; i++) { const Vec eye = eyeW(c, F, i ? 1 : -1), e = sharkBandAt(at, SX, SZ, i); lineSet(c, 1 + i, &eye, &e, (std::max)(2.2, 1.2 * F.s)); }
        return;
    }
    const Vec bottom = c.kind == 2 ? homeW(b, c, F) : tipW(c, F) + c.hd * ((c.geo->throat + 137.5 * s / F.s) * F.s);   // the cargo mesh's pivot is its bottom
    actorXf(c.sack.o, bottom, Yd, Pd, Rd);
    if (fSc) { alignas(16) unsigned char q[0x40] = {0}; const Vec v{s, s, s}; memcpy(q + off(fSc, "NewScale3D"), &v, 24); api->process_event(c.sack.o, fSc, q); }
}

// ---- the catch becomes cargo ----
// the release: the sack lets go at the hook and falls, with physics, wherever it is
// v9 (user, 21 Dec AE: a released sack showed destination 0,0,0): the sack comes from the game's own cargo spawner, as the
// seabed treasures do (swallow.hpp r8) -- MilitarySupplyBoxEmptySpawner_01 with Configs[0].CargoKey = the catch row and
// bSetTargetDeliveryPoint, so the game picks a point that demands the row (a fishing dock) and gives it a delivery id.
// Spawned at the hook; when its cargo appears it gets the catch's weight and physics, and the spawner lets go and goes.
// AO (user: the released sack must have a real delivery destination). The sack comes from the game's own cargo spawner
// (MilitarySupplyBoxEmptySpawner_01, bSetTargetDeliveryPoint on), which gives the cargo its destination, sender and
// delivery id like any spawned cargo. It "never produced a cargo" (fishing 21 Dec 23:37, swallow r8): the config was
// written at the wrong offsets -- CargoKey at +4 and the cooldowns at +20/+24, from another struct. The spawner's Configs
// are FMTCargoSpawnerCargoConfig {CargoKey FName, SpawnCooltimeSecondsMin, SpawnCooltimeSecondsMax} (usmap, 3 props),
// so the key's FName index was overwritten by garbage and the spawner had nothing valid to spawn. The offsets now come
// from the struct itself at run time. The sack is placed at the hook where it hangs WHEN the cargo appears (the boat
// moves on), and if no cargo comes in 4 s, a plain sack there (no destination) rather than none.
// ---- crane2 round 3: the release (user: "Release catch must put the sack on the deck under the arm, a normal cargo the
// player picks up and straps down", and "the catch pays 0, destination 'Fresh Fish Coastal' at 0,0") ----
// The 22:04 log shows why it paid nothing: "the spawner made no FreshFish sack in 4 s -- a plain one instead". The plain
// sack is an MTCargo with only its row written: no Net_DestinationActor, so the game shows the row at 0,0 and pays 0. The
// runtime spawner never spawned because the game's MTDeliverySystem works through its own CargoSpawners list, which a
// spawner made after world load is (most likely) not on. So now: the spawner is made transient with a fresh GUID, put on
// that list in place (only into the array's spare room, never a reallocation) and taken off again before it goes; it may
// take 12 s; a plain sack that is still needed gets the nearest fishing dock that takes its row as its destination.
// Where: on the boat's deck under the hook (traced), pulled inboard into the hull's box when the arm hangs over the sea;
// one sack per 4 net-size^2 of catch, each 150 + 450 x fill kg (the row's WeightRange: one sack is a hand load).
static uintptr_t deliverySystem() {
    static Ref ds{}; static double at = -1e9;
    if (alive(ds)) return ds.o;
    if (now_s - at < 10) return 0;   // a walk over every object: not every tick
    at = now_s;
    static uintptr_t cDS = api->find_object("Class", "MTDeliverySystem", "/Script/MotorTown");
    for (int i = 0, n = api->num_objects(); cDS && i < n; i++) {
        const uintptr_t o = api->object(i);
        if (o && !isCDO(o) && api->is_a(classOf(o), cDS)) { ds = {i, o}; MT_LOG("fishing: delivery system %s", objName(o).c_str()); return o; }
    }
    return 0;
}
static int oDsSpawners() { static uintptr_t c = api->find_object("Class", "MTDeliverySystem", "/Script/MotorTown"); static int o = c ? off(c, "CargoSpawners") : -1; return o; }
// put the spawner on the delivery system's list (true: we added it) / take it off
static bool dsAdd(uintptr_t sp) {
    const uintptr_t ds = deliverySystem(); const int o = oDsSpawners();
    if (!ds || o < 0) { MT_LOG("fishing: no delivery system / CargoSpawners -- the spawner is on its own"); return false; }
    struct Arr { uintptr_t data; int num, max; }; Arr a = get<Arr>(ds + o);
    for (int i = 0; a.data && i < a.num && i < 100000; i++) if (get<uintptr_t>(a.data + 8ull * i) == sp) { MT_LOG("fishing: the spawner registered itself (%d spawners)", a.num); return false; }
    if (!a.data || a.num >= a.max) { MT_LOG("fishing: CargoSpawners has no spare room (%d / %d) -- not added", a.num, a.max); return false; }
    wr(a.data + 8ull * a.num, &sp, 8); const int n = a.num + 1; wr(ds + o + 8, &n, 4);
    MT_LOG("fishing: the spawner put on the delivery system's list by hand (%d / %d)", n, a.max);
    return true;
}
static void dsRemove(uintptr_t sp) {
    const uintptr_t ds = deliverySystem(); const int o = oDsSpawners();
    if (!ds || o < 0) return;
    struct Arr { uintptr_t data; int num, max; }; Arr a = get<Arr>(ds + o);
    for (int i = 0; a.data && i < a.num; i++)
        if (get<uintptr_t>(a.data + 8ull * i) == sp) {
            const uintptr_t last = get<uintptr_t>(a.data + 8ull * (a.num - 1)); wr(a.data + 8ull * i, &last, 8);
            const int n = a.num - 1; wr(ds + o + 8, &n, 4); return;
        }
}
// the nearest delivery point whose recipes take `row` (the fishing docks), from the delivery system's DeliveryPoints
static uintptr_t dockFor(const std::string& row, const Vec& at) {
    const uintptr_t ds = deliverySystem();
    static uintptr_t cDSy = api->find_object("Class", "MTDeliverySystem", "/Script/MotorTown"), cDP = api->find_object("Class", "MTDeliveryPoint", "/Script/MotorTown"),
                     sPC = api->find_object("ScriptStruct", "MTProductionConfig", "/Script/MotorTown");
    static const int oDPs = cDSy ? off(cDSy, "DeliveryPoints") : -1, oPCs = cDP ? off(cDP, "ProductionConfigs") : -1, oIn = sPC ? off(sPC, "InputCargos") : -1,
                     szPC = sPC ? get<int32_t>(sPC + L().struct_child_props + 8) : 0;
    const int key = api->name_index(row.c_str());
    if (!ds || oDPs < 0 || oPCs < 0 || oIn < 0 || szPC <= 0 || szPC > 0x400 || key <= 0) return 0;
    struct Arr { uintptr_t data; int num, max; };
    const Arr dps = get<Arr>(ds + oDPs);
    uintptr_t best = 0; double bd = 1e30;
    for (int i = 0; dps.data && i < dps.num && i < 20000; i++) {
        const uintptr_t dp = get<uintptr_t>(dps.data + 8ull * i);
        if (!dp) continue;
        const Arr pcs = get<Arr>(dp + oPCs);
        bool takes = false;
        for (int j = 0; pcs.data && j < pcs.num && j < 32 && !takes; j++) {
            const uintptr_t m = pcs.data + (uintptr_t)szPC * j + oIn, md = get<uintptr_t>(m);   // TMap<FName, int32>: 20-byte set elements
            for (int k = 0, n = get<int>(m + 8); md && k < n && k < 256; k++)
                if (sparseUsed(m, k) && get<int32_t>(md + 20ull * k) == key && get<int32_t>(md + 20ull * k + 4) == 0) { takes = true; break; }
        }
        if (!takes) continue;
        const Vec d = locOfActor(dp) + at * -1; const double dd = dot(d, d);
        if (dd < bd) { bd = dd; best = dp; }
    }
    return best;
}
// round 4 (user: "it spawns several sacks at once, they hit the boat's physics and the ship got shoved hard backwards"):
// each sack is its own staged release -- started 0.6 s after the one before, set down KINEMATIC 30 cm over the traced deck
// (above the hull box when the trace finds nothing: never inside the hull), held there 0.4 s and re-placed, and only then
// simulating, moving as the deck moves. The spawner no longer makes a simulating cargo (it fell where it was made).
struct Release { Ref sp, crane, veh, cargo; Vec local, at; float kg; std::string row; double yaw = 0, t0 = 0, due = 0, simAt = -1;
                 bool done = false, listed = false, started = false, simmed = false, paid = false; };
static std::vector<Release> releases;
static const wchar_t* kSackSpawner = L"/Game/Objects/Mission/Delivery/CargoSpawner/MilitarySupplyBoxEmptySpawner_01.MilitarySupplyBoxEmptySpawner_01_C";
static int oSpCfgF = -2, oSpCargoF = -1, oSpTargetF = -1, oCfgKey = -1, oCfgMin = -1, oCfgMax = -1;
static uintptr_t rawSack(Release& r);
static Vec releaseAt(const Release& r) { return alive(r.crane) ? toWorld(frameOf(r.crane.o), r.local) : r.at; }
// set the cargo down at releaseAt NOW; sim: physics on, moving exactly as the boat's deck there moves (v + w x r)
static void placeCargo(uintptr_t cargo, const Release& r, bool sim) {
    static uintptr_t fLR = findFn("K2_SetActorLocationAndRotation", "Actor"), fSetV = findFn("SetPhysicsLinearVelocity", "PrimitiveComponent"),
                     fAngV = findFn("GetPhysicsAngularVelocityInRadians", "PrimitiveComponent"), fRootC = findFn("K2_GetRootComponent", "Actor");
    const Vec at = releaseAt(r);
    alignas(16) unsigned char q[0x200] = {0}; const double rot[3] = {0, alive(r.veh) ? atan2(vec(r.veh.o, fFwd).y, vec(r.veh.o, fFwd).x) * 57.2958 + r.yaw : 0, 0};
    if (fLR) { memcpy(q + off(fLR, "NewLocation"), &at, 24); memcpy(q + off(fLR, "NewRotation"), rot, 24);
               if (off(fLR, "bTeleport") >= 0) q[off(fLR, "bTeleport")] = 1; api->process_event(cargo, fLR, q); }
    if (oSim >= 0 && fSimRep) { const uint8_t on = sim ? 1 : 0; wr(cargo + oSim, &on, 1); api->process_event(cargo, fSimRep, nullptr); }
    if (!sim || !alive(r.veh) || !fSetV || !fRootC) return;
    Vec v = vec(r.veh.o, fVel), w{};
    {   struct { uintptr_t ret; } g = {0}; api->process_event(r.veh.o, fRootC, &g);
        if (g.ret && fAngV) { alignas(16) unsigned char a[0x40] = {0}; api->process_event(g.ret, fAngV, a); memcpy(&w, a + off(fAngV, "ReturnValue"), 24); } }
    const Vec o = vec(r.veh.o, fLoc), d{at.x - o.x, at.y - o.y, at.z - o.z};
    v = v + Vec{w.y * d.z - w.z * d.y, w.z * d.x - w.x * d.z, w.x * d.y - w.y * d.x};
    struct { uintptr_t ret; } g = {0}; api->process_event(cargo, fRootC, &g);
    if (!g.ret) return;
    alignas(16) unsigned char sv[0x40] = {0}; memcpy(sv + off(fSetV, "NewVel"), &v, 24);
    api->process_event(g.ret, fSetV, sv);
}
// the deck under a vehicle-local point: traced down through the boat from its hull box's top; returns the local point
// 30 cm over the deck, or (nothing hit) 60 cm over the hull box's top -- never inside the hull
static Vec deckSpot(uintptr_t veh, Vec l, const Tune& T) {
    const Frame V = frameOf(veh);
    const double top = (T.hull ? T.hi.z : l.z) + 150, bot = T.hull ? T.lo.z - 50 : l.z - 1000;
    const Vec a = toWorld(V, {l.x, l.y, top}), b = toWorld(V, {l.x, l.y, bot});
    const std::vector<uintptr_t> none;
    if (!lifeHit(a, b, &none)) { l.z = (T.hull ? T.hi.z : l.z) + 60; MT_LOG("fishing: no deck under the sack spot -- set over the hull box"); return l; }
    double lo = 0, hi = 1;
    for (int k = 0; k < 12; k++) { const double mid = (lo + hi) / 2; if (lifeHit(a, a + (b + a * -1) * mid, &none)) hi = mid; else lo = mid; }
    l.z = top + (bot - top) * hi + 30;
    return l;
}
// a staged release starts: the game's cargo spawner (it gives the destination and the pay) or a plain sack
static void startSpawn(Release& r) {
    static uintptr_t fBegin = findFn("BeginDeferredActorSpawnFromClass", "GameplayStatics"), fFinish = findFn("FinishSpawningActor", "GameplayStatics");
    r.t0 = now_s;
    const uintptr_t cls = loadClass(kSackSpawner);
    if (oSpCfgF == -2) {
        oSpCfgF = cls ? off(cls, "Configs") : -1; oSpCargoF = cls ? off(cls, "Net_Cargo") : -1; oSpTargetF = cls ? off(cls, "bSetTargetDeliveryPoint") : -1;
        if (uintptr_t st = api->find_object("ScriptStruct", "MTCargoSpawnerCargoConfig", "/Script/MotorTown")) {
            oCfgKey = off(st, "CargoKey"); oCfgMin = off(st, "SpawnCooltimeSecondsMin"); oCfgMax = off(st, "SpawnCooltimeSecondsMax"); }
        MT_LOG("fishing: cargo spawner config: Configs +%x, CargoKey +%d, cooltime +%d/+%d, Net_Cargo +%x", oSpCfgF, oCfgKey, oCfgMin, oCfgMax, oSpCargoF);
    }
    const uint32_t ni = (uint32_t)api->name_index(r.row.c_str());
    r.at = releaseAt(r);
    if (!cls || oSpCfgF < 0 || oSpCargoF < 0 || oCfgKey < 0 || oCfgMin < 0 || oCfgMax < 0 || !fBegin || !fFinish || !ni) {
        MT_LOG("fishing: no cargo spawner (class %s, row %s) -- a plain sack", cls ? "ok" : "MISSING", ni ? "ok" : "not loaded");
        if (const uintptr_t cg = rawSack(r)) { r.cargo = refOf(cg); placeCargo(cg, r, false); r.simAt = now_s + 0.4; } else r.done = true;
        return;
    }
    const double xfm[12] = {0, 0, 0, 1, r.at.x, r.at.y, r.at.z, 0, 1, 1, 1, 0};
    alignas(16) unsigned char p[0x100] = {0};
    memcpy(p + off(fBegin, "WorldContextObject"), &ctxVeh.o, 8); memcpy(p + off(fBegin, "ActorClass"), &cls, 8);
    memcpy(p + off(fBegin, "SpawnTransform"), xfm, sizeof xfm); p[off(fBegin, "CollisionHandlingOverride")] = 1;
    api->process_event(gameplayCDO, fBegin, p);
    const uintptr_t sp = get<uintptr_t>((uintptr_t)p + off(fBegin, "ReturnValue"));
    if (!sp) { if (const uintptr_t cg = rawSack(r)) { r.cargo = refOf(cg); placeCargo(cg, r, false); r.simAt = now_s + 0.4; } else r.done = true; return; }
    const uintptr_t d = get<uintptr_t>(sp + oSpCfgF);
    if (d && get<int>(sp + oSpCfgF + 8) > 0) {
        const uint32_t fn[2] = {ni, 0}; wr(d + oCfgKey, fn, 8);
        const float lo = 0.1f, hi = 0.2f; wr(d + oCfgMin, &lo, 4); wr(d + oCfgMax, &hi, 4);
        const int one = 1; wr(sp + oSpCfgF + 8, &one, 4);         // only this entry
    } else MT_LOG("fishing: the cargo spawner came with no config entry -- it will make nothing");
    if (oSpTargetF >= 0) { const uint8_t one = 1; wr(sp + oSpTargetF, &one, 1); }
    {   // round 3: a runtime spawner as the game makes them -- transient, its own GUID; round 4: its cargo NOT simulating
        static const int oTr = off(cls, "bIsTransient"), oSimC = off(cls, "bSimulateCargo");
        const uint8_t one = 1, zero = 0;
        if (oTr >= 0) wr(sp + oTr, &one, 1);
        if (oSimC >= 0) wr(sp + oSimC, &zero, 1);
        if (uintptr_t fG = api->find_object("Function", "GenerateCargoSpawnerGuid", "MTCargoSpawner")) api->process_event(sp, fG, nullptr);
    }
    alignas(16) unsigned char q[0x100] = {0};
    memcpy(q + off(fFinish, "Actor"), &sp, 8); memcpy(q + off(fFinish, "SpawnTransform"), xfm, sizeof xfm);
    api->process_event(gameplayCDO, fFinish, q);
    r.sp = refOf(sp); r.listed = dsAdd(sp);
    MT_LOG("fishing: releasing a %s sack (%.0f kg) through the game's cargo spawner at %.0f %.0f %.0f", r.row.c_str(), r.kg, r.at.x, r.at.y, r.at.z);
}
// 26 Dec: the giant shark goes down on the deck 3.1 m from the crane's base toward midships, belly down: across the deck where
// the hull is wide enough for its 4.1 m (the trawler's aft deck lies free between the crane and the stairs), else lengthwise;
// set over the highest of what is under its nose, middle and tail
static void releaseShark(Boat& b, Crane& c) {
    const Frame V = frameOf(b.veh.o); const Tune T = tuneFor(classOf(b.veh.o)); const std::string cls = objName(classOf(b.veh.o));
    Vec l = toLocal(V, craneF(c).o);
    const double mid = T.hull ? (T.lo.x + T.hi.x) / 2 : 0;
    const bool across = !T.hull || T.hi.y - T.lo.y > kSharkLen + 80;
    l.x += l.x < mid ? 310 : -310;
    if (T.hull) {
        const double mx = across ? 150 : 250, my = across ? 240 : 120;   // half of it plus a margin inside the hull's box
        l.x = std::clamp(l.x, (std::min)(mid, T.lo.x + mx), (std::max)(mid, T.hi.x - mx));
        l.y = std::clamp(l.y, (std::min)(0.0, T.lo.y + my), (std::max)(0.0, T.hi.y - my));
    }
    for (auto& dp : kDrop) if (cls == dp.first) l = dp.second;
    double z = -1e9;
    for (double k : {-150.0, 0.0, 150.0}) z = (std::max)(z, deckSpot(b.veh.o, across ? Vec{l.x, l.y + k, l.z} : Vec{l.x + k, l.y, l.z}, T).z);
    l.z = z - 20;                                                         // deckSpot is 30 cm up: three tonnes drop 10, not 30 (it bruises)
    Release r; r.crane = b.veh; r.veh = b.veh; r.row = kRows[3]; r.kg = (float)kSharkKg; r.due = now_s; r.yaw = across ? 90 : 0; r.local = l; r.at = toWorld(V, l);
    releases.push_back(r);
    MT_LOG("fishing: the giant shark (%.0f kg) onto %s's deck at %.0f %.0f %.0f, %s", kSharkKg, cls.c_str(), l.x, l.y, l.z, across ? "across" : "lengthwise");
}
static void releaseSack(Boat& b, Crane& c) {
    const int rg = sackRegion(c);
    const Frame F = craneF(c);
    const std::string cls = objName(classOf(b.veh.o));
    // the hanging sack's bottom, in the boat's frame
    const double s = 0.5 + 0.5 * c.fill;
    Vec l = toLocal(frameOf(b.veh.o), tipW(c, F) + c.hd * ((c.geo->throat + 137.5 * s) * F.s));
    if (c.kind == 2) l = toLocal(frameOf(b.veh.o), homeW(b, c, F));                           // 27 Dec: where the bag already lies
    const Tune T = tuneFor(classOf(b.veh.o));
    if (T.hull) { l.x = std::clamp(l.x, T.lo.x + 200, T.hi.x - 200); l.y = std::clamp(l.y, T.lo.y + 150, T.hi.y - 150); }   // over the deck
    for (auto& dp : kDrop) if (cls == dp.first) l = dp.second;                                // an ini DropPoint wins
    const double all = catchKg(c);
    const int n = (std::max)(1, (int)ceil(all / kSackKg - 0.05));
    const float kg = (float)(all / n);                                                        // 27 Dec: the catch itself, however little; paid by its weight (payByWeight)
    if (c.shark) releaseShark(b, c);
    for (int k = 0; k < n && !c.shark; k++) {
        Release r; r.crane = b.veh; r.veh = b.veh; r.row = kRows[rg]; r.kg = kg; r.due = now_s + 0.6 * k;
        Vec lk{l.x + 180.0 * (k / 2), l.y + ((k % 2) ? 90.0 : -90.0) * (n > 1 ? 1 : 0), l.z};   // 1.8 m apart: two abreast, then forward
        if (T.hull) { lk.x = std::clamp(lk.x, T.lo.x + 150, T.hi.x - 150); lk.y = std::clamp(lk.y, T.lo.y + 120, T.hi.y - 120); }
        r.local = c.kind == 2 && n == 1 ? Vec{c.home.x, c.home.y, c.home.z + 10} : deckSpot(b.veh.o, lk, T);
        r.at = toWorld(frameOf(b.veh.o), r.local);
        releases.push_back(r);
    }
    if (!c.shark) MT_LOG("fishing: %d %s sack(s) of %.0f kg onto %s's deck, one every 0.6 s", n, kRows[rg], kg, cls.c_str());
    c.fill = 0; c.region[0] = c.region[1] = c.region[2] = 0; c.catchShown = -1;   // the net comes back empty
    c.shark = c.sharkRolled = c.sharkTold = false; c.sharkDeep = 0;                 // a new haul, a new roll
}
// 27 Dec 2026 (user: a small catch = a light, cheaper load): the row pays per sack, so a sack's pay is scaled by its weight against
// a full one, once, when the game has priced it. FMTShadowedInt64 = {base, shadow}, base + shadow a constant of the session
// (capitalist_economy/README.md); that plugin itself leaves our sacks alone (delivery id -1).
static bool payByWeight(uintptr_t cg, const Release& r) {
    static uintptr_t cCargo = api->find_object("Class", "MTCargo", "/Script/MotorTown");
    static const int oPay = cCargo ? off(cCargo, "Net_Payment") : -1, oOne = cCargo ? off(cCargo, "Net_SingleCargoPayment") : -1;
    if (r.paid || oPay < 0 || oOne < 0) return true;
    const int64_t was = get<int64_t>(cg + oPay);
    if (was <= 0) return false;
    const double k = std::clamp(r.kg / kSackKg, 0.0, 1.0);
    for (int o : {oPay, oOne}) {
        const int64_t base = get<int64_t>(cg + o), sum = base + get<int64_t>(cg + o + 8), v[2] = {(int64_t)llround(base * k), sum - (int64_t)llround(base * k)};
        if (base > 0) wr(cg + o, v, 16);
    }
    MT_LOG("fishing: the %s sack of %.0f kg pays %lld of %lld", r.row.c_str(), r.kg, (long long)get<int64_t>(cg + oPay), (long long)was);
    return true;
}
// each tick: start due releases; a spawner's sack, once there, gets the catch's weight and is set down kinematic; 0.4 s later
// it is set down again (the boat moved) and simulates
static void releaseTick() {
    static uintptr_t cCargo = api->find_object("Class", "MTCargo", "/Script/MotorTown"), fWRep = findFn("OnRep_Weight", "MTCargo");
    static int oDest = cCargo ? off(cCargo, "Net_DestinationActor") : -1, oDel = cCargo ? off(cCargo, "Net_DeliveryId") : -1;
    for (auto& r : releases) {
        if (r.done) continue;
        if (!r.started) { if (now_s >= r.due) { r.started = true; startSpawn(r); } continue; }
        if (r.cargo.o) {                                                   // set down, waiting to simulate
            if (!alive(r.cargo)) { r.done = true; continue; }
            if (!r.simmed && now_s >= r.simAt) { placeCargo(r.cargo.o, r, true); r.simmed = true; }
            if (r.row == kRows[3] || payByWeight(r.cargo.o, r)) r.paid = true;
            if (r.simmed && (r.paid || now_s > r.simAt + 5)) {
                if (!r.paid) MT_LOG("fishing: the %s sack shows no pay 5 s after its release -- left to the game", r.row.c_str());
                r.done = true;
            }
            continue;
        }
        if (!alive(r.sp)) { r.done = true; MT_LOG("fishing: the %s sack's spawner went away -- a plain sack instead", r.row.c_str());
                            if (const uintptr_t cg = rawSack(r)) { r.done = false; r.cargo = refOf(cg); placeCargo(cg, r, false); r.simAt = now_s + 0.4; } continue; }
        const uintptr_t cg = get<uintptr_t>(r.sp.o + oSpCargoF);
        if (!cg) {
            if (now_s - r.t0 > 12) { MT_LOG("fishing: the spawner made no %s sack in 12 s -- a plain one instead", r.row.c_str());
                                     if (r.listed) dsRemove(r.sp.o); destroyActor(r.sp); r.sp = {};
                                     if (const uintptr_t pc = rawSack(r)) { r.cargo = refOf(pc); placeCargo(pc, r, false); r.simAt = now_s + 0.4; } else r.done = true; }
            continue;
        }
        if (oWeight >= 0) { wr(cg + oWeight, &r.kg, 4); if (fWRep) api->process_event(cg, fWRep, nullptr); }
        placeCargo(cg, r, false);
        const uintptr_t z = 0; wr(r.sp.o + oSpCargoF, &z, 8);        // the spawner lets go of it, then goes
        if (r.listed) dsRemove(r.sp.o);
        destroyActor(r.sp); r.sp = {};
        r.cargo = refOf(cg); r.simAt = now_s + 0.4;
        const uintptr_t dst = oDest >= 0 ? get<uintptr_t>(cg + oDest) : 0;
        MT_LOG("fishing: the %s sack is out after %.1f s: %.0f kg, destination %s, delivery id %d", r.row.c_str(), now_s - r.t0, r.kg,
               dst ? objName(dst).c_str() : "NONE", oDel >= 0 ? get<int>(cg + oDel) : -1);
    }
    releases.erase(std::remove_if(releases.begin(), releases.end(), [](const Release& r) { return r.done; }), releases.end());
}
// no spawner sack: a plain sack actor with the row written in, and (round 3) the nearest fishing dock that takes the row as
// its destination (the game showed the row at 0,0 and paid 0 without one). Returns the cargo (set down by the caller).
// shortcut: Net_Payment is an anti-cheat shadowed int64 whose encoding is unknown, so it is left for the game to work out;
// if a plain sack still pays 0, the spawner path (above) is the one that has to work.
static uintptr_t rawSack(Release& r) {
    int rg = 0; for (int i = 0; i < 4; i++) if (r.row == kRows[i]) rg = i;
    const uintptr_t cls = loadClass(kRowClass[rg]);
    r.at = releaseAt(r);
    const uintptr_t cargo = cls ? spawnActorAt(cls, r.at.x, r.at.y, r.at.z) : 0;
    if (!cargo) { MT_LOG("fishing: the sack did not spawn"); return 0; }
    if (oSim >= 0 && fSimRep) { const uint8_t off_ = 0; wr(cargo + oSim, &off_, 1); api->process_event(cargo, fSimRep, nullptr); }   // kinematic until set down
    if (oCargoKey >= 0) { const uint32_t nm = subdash::cachedName(r.row.c_str()); wr(cargo + oCargoKey, &nm, 4); }
    {   static uintptr_t fWRep = findFn("OnRep_Weight", "MTCargo");
        if (oWeight >= 0) { wr(cargo + oWeight, &r.kg, 4); if (fWRep) api->process_event(cargo, fWRep, nullptr); } }
    {   static uintptr_t cCargo = api->find_object("Class", "MTCargo", "/Script/MotorTown");
        static const int oDest = off(cCargo, "Net_DestinationActor"), oDLoc = off(cCargo, "Net_DestinationLocation"), oSLoc = off(cCargo, "Net_SenderAbsoluteLocation");
        const uintptr_t dock = dockFor(r.row, r.at);
        if (dock && oDest >= 0) {
            wr(cargo + oDest, &dock, 8);
            const Vec dl = locOfActor(dock); if (oDLoc >= 0) wr(cargo + oDLoc, &dl, 24);
            if (oSLoc >= 0) wr(cargo + oSLoc, &r.at, 24);
        }
        MT_LOG("fishing: plain %s sack, destination %s", r.row.c_str(), dock ? objName(dock).c_str() : "NONE (no dock found)");
    }
    return cargo;
}
// ---- existing boats (deploy AD: only freshly spawned boats got the factory crane) ----
// A boat of a FactoryFit class that the scan has seen for 15 s without a crane, owned by the local player, gets the
// crane put into its first free attachment slot through the game's own MotorTownPlayerController.ServerSetVehicleParts
// (the whole part list + the new one; the game deep-copies it -- slot_fit.cpp, 28 Nov). Once per vehicle id ever
// (plugins\fishing_fitted.txt), so a crane the player takes off stays off.
static const wchar_t* kFittedFile = L"plugins\\fishing_fitted.txt";
// crane7: one key per (vehicle, item) -- a line "vid" is a crane (the file's old form), "vid Item" anything else (the unit)
static std::map<std::string, int> fitted; static bool fittedRead = false;
static void notice(const char* fmt, ...);
static bool isCraneItem(const wchar_t* w) { return wcsncmp(w, L"Attachment_BT_NetCrane", 22) == 0 || wcscmp(w, L"Attachment_BT_RollNet") == 0; }
static std::string fitKey(int64_t vid, const std::wstring& item) {
    return isCraneItem(item.c_str()) ? std::to_string(vid) : std::to_string(vid) + " " + std::string(item.begin(), item.end());
}
static void fitExisting(Boat& b) {
    if (kFit.empty() || now_s - b.seenAt < 15) return;
    const std::string cls = objName(classOf(b.veh.o));
    static uintptr_t cVehF = api->find_object("Class", "MTVehicle", "/Script/MotorTown"), stPart = api->find_object("ScriptStruct", "MTVehiclePart", "/Script/MotorTown"),
                     cCtl = api->find_object("Class", "Controller", "/Script/Engine"), fSet = findFn("ServerSetVehicleParts", "MotorTownPlayerController");
    static const int oParts = cVehF ? off(cVehF, "Net_Parts") : -1, oOwner = cVehF ? off(cVehF, "Net_OwnerPlayerState") : -1,
                     oVid = cVehF ? off(cVehF, "Net_VehicleId") : -1, oPS = cCtl ? off(cCtl, "PlayerState") : -1,
                     oSlot = stPart ? off(stPart, "Slot") : -1, oKey = stPart ? off(stPart, "Key") : -1, oId = stPart ? off(stPart, "ID") : -1,
                     oI64 = stPart ? off(stPart, "Int64Values") : -1, oStr = stPart ? off(stPart, "StringValues") : -1,
                     oVec = stPart ? off(stPart, "VectorValues") : -1, size = stPart ? get<int32_t>(stPart + L().struct_child_props + 8) : 0;
    static bool bad = false;
    if (bad) return;
    if (!fSet || oParts < 0 || oOwner < 0 || oVid < 0 || oPS < 0 || oSlot < 0 || oKey < 0 || oId < 0 || oI64 < 0 || oStr < 0 || oVec < 0 || size < 64 || size > 1024 || !fGetPC) {
        bad = true; MT_LOG("fishing: factory fit for existing boats off -- the part list layout was not found (size %d)", size); return; }
    if (!fittedRead) {
        fittedRead = true;
        if (FILE* fp = _wfopen((gameDir() + kFittedFile).c_str(), L"r")) {
            char line[160]; while (fgets(line, sizeof line, fp)) { std::string k(line); while (!k.empty() && (k.back() == '\n' || k.back() == '\r' || k.back() == ' ')) k.pop_back(); if (!k.empty()) fitted[k] = 1; }
            fclose(fp);
        }
    }
    const int64_t vid = get<int64_t>(b.veh.o + oVid);
    int fi = -1;   // the first entry for this class not fitted yet
    for (size_t k = 0; k < kFit.size() && fi < 0; k++)
        if (kFit[k].first == cls && !fitted.count(fitKey(vid, kFitItem[k])) && !(isCraneItem(kFitItem[k].c_str()) && !b.cranes.empty())) fi = (int)k;
    if (fi < 0) return;
    const std::wstring& item = kFitItem[fi];
    const Vec* at = &kFit[fi].second;
    const std::string key = fitKey(vid, item);
    auto mark = [&]() { if (fitted.emplace(key, 1).second) if (FILE* fp = _wfopen((gameDir() + kFittedFile).c_str(), L"a")) { fprintf(fp, "%s\n", key.c_str()); fclose(fp); } };
    struct { uintptr_t ctx; int i; uintptr_t ret; } pc = {b.veh.o, 0, 0};
    api->process_event(gameplayCDO, fGetPC, &pc);
    static const bool anyBoat = iniNum(FINI, L"Fishing", L"FitAnyBoatTest", 0) != 0;   // test only: rented boats too
    if (!pc.ret || (!anyBoat && get<uintptr_t>(b.veh.o + oOwner) != get<uintptr_t>(pc.ret + oPS))) return;   // only the local player's own boats
    struct TArr { uintptr_t data; int num, max; }; struct FStr { const wchar_t* d; int n, m; };
    const TArr cur = get<TArr>(b.veh.o + oParts);
    if (cur.num < 0 || cur.num > 400) return;
    std::vector<unsigned char> list((size_t)(cur.num + 1) * size, 0);
    if (cur.num) api->read(cur.data, list.data(), (size_t)cur.num * size);
    bool used[20] = {}; int64_t maxId = 0;
    for (int k = 0; k < cur.num; k++) {
        const unsigned char* e = list.data() + (size_t)k * size;
        const uint16_t sl = *(const uint16_t*)(e + oSlot); if (sl >= 217 && sl <= 236) used[sl - 217] = true;
        maxId = (std::max)(maxId, *(const int64_t*)(e + oId));
        const TArr sv = *(const TArr*)(e + oStr);   // already carries it (its child not spawned yet): leave it
        if (sv.num > 0 && sv.data) { const FStr fs = get<FStr>(sv.data); if (fs.d && fs.n > 10) { wchar_t w[64] = {0}; api->read((uintptr_t)fs.d, w, 2 * (std::min)(fs.n, 63));
            if (isCraneItem(item.c_str()) ? isCraneItem(w) : item == w) { mark(); return; } } }
    }
    int slot = -1; for (int k = 0; k < 20; k++) if (!used[k]) { slot = 217 + k; break; }
    if (slot < 0) { MT_LOG("fishing: %s has no free attachment slot -- no factory %ls", cls.c_str(), item.c_str()); mark(); return; }
    static int64_t i64[2] = {0, 8};
    static FStr str[1]; str[0] = {item.c_str(), (int)item.size() + 1, (int)item.size() + 1};   // kFitItem outlives the call
    static double vv[6];
    vv[0] = at->x; vv[1] = at->y; vv[2] = at->z; vv[3] = vv[4] = 0; vv[5] = kFitYaw[fi];   // X, Y, Z rotation (roll, pitch, yaw), as vanilla's ambulance lights
    unsigned char* e = list.data() + (size_t)cur.num * size;
    const int64_t id = maxId + 1; memcpy(e + oId, &id, 8);
    const int ni = api->name_index("DefaultAttachment");
    if (ni < 0) { MT_LOG("fishing: the name DefaultAttachment is not loaded -- no factory fit"); bad = true; return; }
    const int32_t fn[2] = {ni, 0}; memcpy(e + oKey, fn, 8);
    const uint16_t sl = (uint16_t)slot; memcpy(e + oSlot, &sl, 2);
    const TArr a1{(uintptr_t)i64, 2, 2}, a2{(uintptr_t)str, 1, 1}, a3{(uintptr_t)vv, 2, 2};
    memcpy(e + oI64, &a1, sizeof a1); memcpy(e + oStr, &a2, sizeof a2); memcpy(e + oVec, &a3, sizeof a3);
    alignas(16) unsigned char p[0x80] = {0};
    const TArr np{(uintptr_t)list.data(), cur.num + 1, cur.num + 1};
    memcpy(p + off(fSet, "Vehicle"), &b.veh.o, 8); memcpy(p + off(fSet, "NewParts"), &np, sizeof np);
    MT_LOG("fishing: %s #%lld has no %ls -- fitting the factory one into attachment slot %d (part id %lld, %d parts before)",
           cls.c_str(), (long long)vid, item.c_str(), slot, (long long)id, cur.num);
    api->process_event(pc.ret, fSet, p);
    MT_LOG("fishing: %s #%lld now has %d parts", cls.c_str(), (long long)vid, get<TArr>(b.veh.o + oParts).num);
    mark();
    notice(isCraneItem(item.c_str()) ? "Fishing net fitted to your %s (it comes with this boat)." : "Deck Control Unit fitted to your %s (it comes with this boat).", cls.c_str());
}

// 27 Dec 2026 (the mod stands alone): boats bought before today carry More Tuning's marine engine and gear (C0001_...); the
// rows are our own copies now (BT_..., the same parts). Where More Tuning is installed the old ones work and stay. Where it
// is not, their engine's asset never comes (or the game dropped the parts), so the player's own boat gets its row's
// factory engine and gear once a session through ServerSetVehicleParts, fitExisting's way. On clients too: it is an RPC.
static void marineSwap(Boat& b) {
    static std::map<int64_t, int> done;
    if (now_s - b.seenAt < 20) return;
    static uintptr_t cVeh = api->find_object("Class", "MTVehicle", "/Script/MotorTown"), stPart = api->find_object("ScriptStruct", "MTVehiclePart", "/Script/MotorTown"),
                     cCtl = api->find_object("Class", "Controller", "/Script/Engine"), cEng = api->find_object("Class", "MTEngineComponent", "/Script/MotorTown"),
                     fSet = findFn("ServerSetVehicleParts", "MotorTownPlayerController");
    static const int oParts = cVeh ? off(cVeh, "Net_Parts") : -1, oOwner = cVeh ? off(cVeh, "Net_OwnerPlayerState") : -1, oVid = cVeh ? off(cVeh, "Net_VehicleId") : -1,
                     oEng = cVeh ? off(cVeh, "EngineComponent") : -1, oData = cEng ? off(cEng, "EngineData") : -1, oPS = cCtl ? off(cCtl, "PlayerState") : -1,
                     oSlot = stPart ? off(stPart, "Slot") : -1, oKey = stPart ? off(stPart, "Key") : -1, oId = stPart ? off(stPart, "ID") : -1,
                     size = stPart ? get<int32_t>(stPart + L().struct_child_props + 8) : 0;
    if (!fSet || !fGetPC || oParts < 0 || oOwner < 0 || oVid < 0 || oEng < 0 || oData < 0 || oPS < 0 || oSlot < 0 || oKey < 0 || oId < 0 || size < 64 || size > 1024) return;
    const uintptr_t v = b.veh.o; const int64_t vid = get<int64_t>(v + oVid);
    if (vid <= 0 || done.count(vid)) return;
    const RowBoat rb = rowBoatOf(classOf(v));
    if (!rb.drive[0] || !rb.drive[1] || rb.engineKey.rfind("BT_", 0) != 0) return;
    const uintptr_t arr = get<uintptr_t>(v + oParts); const int n = get<int>(v + oParts + 8);
    if (!arr || n <= 0 || n > 400) return;                         // no list yet
    int at[2] = {-1, -1}; std::string key[2]; int64_t maxId = 0;
    for (int i = 0; i < n; i++) {
        const uintptr_t e = arr + (uintptr_t)size * i; const uint16_t sl = get<uint16_t>(e + oSlot);
        maxId = (std::max)(maxId, get<int64_t>(e + oId));
        if (sl == 2 || sl == 3) { at[sl - 2] = i; key[sl - 2] = mt::fname(e + oKey); }   // Engine, Transmission
    }
    const uintptr_t eng = get<uintptr_t>(v + oEng), data = eng ? get<uintptr_t>(eng + oData) : 0;
    const bool old = key[0].rfind("C0001_", 0) == 0;
    if (at[0] >= 0 && (!old || (data && key[0].substr(6) == objName(data)))) return;   // another engine, or More Tuning's is here and running (its asset is the key without C0001_)
    struct { uintptr_t ctx; int i; uintptr_t ret; } pc = {v, 0, 0};
    api->process_event(gameplayCDO, fGetPC, &pc);
    if (!pc.ret || !get<uintptr_t>(v + oOwner) || get<uintptr_t>(v + oOwner) != get<uintptr_t>(pc.ret + oPS)) return;   // only the local player's own boats
    done[vid] = 1;
    std::vector<unsigned char> list((size_t)(n + 2) * size, 0); api->read(arr, list.data(), (size_t)n * size);
    int num = n;
    for (int k = 0; k < 2; k++) {
        if (at[k] >= 0 && key[k].rfind("C0001_", 0) != 0) continue;   // a gear of the player's own stays
        unsigned char* e = list.data() + (size_t)(at[k] >= 0 ? at[k] : num) * size;
        if (at[k] < 0) { const int64_t id = ++maxId; const uint16_t sl = (uint16_t)(2 + k); memcpy(e + oId, &id, 8); memcpy(e + oSlot, &sl, 2); num++; }
        memcpy(e + oKey, &rb.drive[k], 8);
    }
    struct { uintptr_t data; int num, max; } np{(uintptr_t)list.data(), num, num};
    alignas(16) unsigned char p[0x80] = {0};
    memcpy(p + off(fSet, "Vehicle"), &v, 8); memcpy(p + off(fSet, "NewParts"), &np, sizeof np);
    api->process_event(pc.ret, fSet, p);
    MT_LOG("marine parts: %s #%lld had engine '%s', gear '%s' from More Tuning, which is not here -- fitted this boat's own %s and gear",
           objName(classOf(v)).c_str(), (long long)vid, key[0].c_str(), key[1].c_str(), rb.engineKey.c_str());
}

// the net's size by the boat: NetSize table first, else the mouth (3.8 m at x1) is twice the beam of the row's hull
static double netSizeFor(uintptr_t veh) {
    const std::string cls = objName(classOf(veh));
    const std::wstring w(cls.begin(), cls.end());
    size_t i = kSizeTable.find(w + L":");
    if (i != std::wstring::npos) { const double v = _wtof(kSizeTable.c_str() + i + w.size() + 1); if (v > 0.2 && v < 10) return v; }
    const Tune T = tuneFor(classOf(veh));
    if (T.hull) { const double beam = fabs(T.hi.y - T.lo.y); if (beam > 50) return std::clamp(2 * beam / 380, 1.0, 4.0); }
    return 1;
}

// AI (user: the trawler's crane far too small for its x4 bundle): a per-boat crane scale, put on the attachment actor
// itself, so the factory crane and a bought one both get it; every crane distance in this file already scales with the
// actor (Frame.s). crane_check.py CC_BOAT=trawler checks the scaled crane against the trawler's deck, hold and fittings.
static double craneScaleFor(uintptr_t veh) {
    const std::string cls = objName(classOf(veh));
    const std::wstring w(cls.begin(), cls.end());
    const size_t i = kCraneScaleTable.find(w + L":");
    if (i != std::wstring::npos) { const double v = _wtof(kCraneScaleTable.c_str() + i + w.size() + 1); if (v > 0.2 && v < 6) return v; }
    return 0;   // none: keep whatever scale the game gave it
}
// 27 Dec: the size sits on the actor's Base component, not on the actor. In the Customize menu the game writes the attachment's
// own transform every frame, scale 1 (log 17:03:47-17:04:04: "was x1.00" 27 times a second), so an actor scale flickered there.
// Nothing touches the component; everything of the crane hangs under it, and frameOf takes the size from kGeo.
static uintptr_t baseOf(uintptr_t act) {
    static std::map<uintptr_t, std::pair<int, uintptr_t>> seen;          // actor -> its object index, its Base
    const int idx = refOf(act).idx; auto& s = seen[act];
    if (s.first != idx || !s.second) s = {idx, compOf(act, cSM, "Base")};
    return s.second;
}
static void scaleCrane(uintptr_t act, double s) {
    static uintptr_t fSc = findFn("SetRelativeScale3D", "SceneComponent");
    static const int oRS = off(api->find_object("Class", "SceneComponent", "/Script/Engine"), "RelativeScale3D");
    if (!fSc || oRS < 0 || s <= 0) return;
    const uintptr_t base = baseOf(act);
    if (!base) { static bool said = false; if (!said) { said = true; MT_LOG("fishing: attachment %p has no Base component -- it stays x1", (void*)act); } return; }
    kGeo[act] = s;
    const double was = get<double>(base + oRS + 16);
    if (fabs(was - s) < 0.01) return;
    alignas(16) unsigned char q[0x40] = {0}; const Vec v{s, s, s}; memcpy(q + off(fSc, "NewScale3D"), &v, 24);
    api->process_event(base, fSc, q);
    MT_LOG("fishing: attachment %p made x%.2f for its boat (its Base was x%.2f)", (void*)act, s, was);
}
// 27 Dec (user: at x0.45 the fishing boat's roll net "is hard to see"): that boat's own drum, as big as its 42 cm deep stern
// block takes (_export_roll_s.py), put on the attachment's components once per actor -- no scaling. false = not that boat
static bool dressRoll(uintptr_t act, uintptr_t veh) {
    static uintptr_t drum = 0, wrap = 0, fSetM = setMeshFn(); static bool tried = false;
    static std::map<uintptr_t, int> done;
    if (objName(classOf(veh)) != "Boat_Fisher_Kd01_C") return false;
    if (!tried) {
        tried = true;
        drum = loadAsset(L"/Game/DC/BoaterTown/Fishing/SM_BT_RollNetDrumS.SM_BT_RollNetDrumS"); wrap = loadAsset(L"/Game/DC/BoaterTown/Fishing/SM_BT_RollNetWrapS.SM_BT_RollNetWrapS");
        MT_LOG("fishing: the fishing boat's own drum %s", drum && wrap ? "found" : "NOT shipped -- the full-size one stays");
    }
    if (!drum || !wrap || !fSetM) return false;
    const int idx = refOf(act).idx; auto d = done.find(act);
    if (d != done.end() && d->second == idx) return true;
    const uintptr_t base = baseOf(act), bag = compOf(act, cSM, "Bag"), needle = compOf(act, cSM, "Gauge");
    if (!base || !bag) return false;
    for (auto [comp, mesh] : {std::pair{base, drum}, std::pair{bag, wrap}}) {
        alignas(16) unsigned char q[0x20] = {0}; memcpy(q + off(fSetM, "NewMesh"), &mesh, 8); api->process_event(comp, fSetM, q);
    }
    if (needle) compRelXf(needle, kRollSmall.gauge, 0, 0, {1, 1, 1});
    done[act] = idx;
    return true;
}

// ---- telling the player: the game's own system message (as cb_radio does), and the log. Deploy AC: "I can't tell
// what state it is in or how to reverse it". Shown to the local player controller only.
static void notice(const char* fmt, ...) {
    char buf[256]; va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
    MT_LOG("fishing: %s", buf);   // log only: the user wants no texts on screen (27 Dec); the state is on the deck panel
}

// ---- AJ: the catch board -- a 3D text on the crane (TextRender, so it reads in first and third person), turned to the
// local camera every frame, text refreshed once a second: "62 %  1.4 t  Reef  4:12" / "FULL". Hidden at home.
static void boardUpdate(Crane& c, const Frame& F) {
    static uintptr_t cTR = api->find_object("Class", "TextRenderComponent", "/Script/Engine"),
                     fAdd = findFn("AddComponentByClass", "Actor"), fText = findFn("K2_SetText", "TextRenderComponent"),
                     fSize = findFn("SetWorldSize", "TextRenderComponent"), fCol = findFn("SetTextRenderColor", "TextRenderComponent"),
                     fToT = findFn("Conv_StringToText", "KismetTextLibrary"), fSetW = findFn("K2_SetWorldLocationAndRotation", "SceneComponent"),
                     txtCDO = api->find_object("KismetTextLibrary", "Default__KismetTextLibrary", "/Script/Engine");
    const bool show = false;   // no floating text on the crane (user, 27 Dec)
    if (!c.board) {
        if (!show || !cTR || !fAdd || !fText || !fToT || !txtCDO) return;
        alignas(16) unsigned char p[0x100] = {0};
        FishXf rel{}; rel.q[3] = 1; rel.s[0] = rel.s[1] = rel.s[2] = 1;
        memcpy(p + off(fAdd, "Class"), &cTR, 8); memcpy(p + off(fAdd, "RelativeTransform"), &rel, sizeof rel);
        api->process_event(c.actor.o, fAdd, p);
        memcpy(&c.board, p + off(fAdd, "ReturnValue"), 8);
        if (!c.board) return;
        if (fSize) { unsigned char q[0x10] = {0}; const float w = 18.f; memcpy(q + off(fSize, "Value"), &w, 4); api->process_event(c.board, fSize, q); }
    }
    compVisible(c.board, show);
    if (!show) return;
    // over the crane column, turned to face the local camera (yaw only)
    if (fSetW) {
        const Vec at = toWorld(F, {0, 0, 330});
        double yaw = 0;
        if (alive(camMgr) && fCamLoc) { const Vec e = vec(camMgr.o, fCamLoc); yaw = atan2(e.y - at.y, e.x - at.x) * 180 / 3.14159265358979; }
        alignas(16) unsigned char q[0x200] = {0}; const double rot[3] = {0, yaw, 0};
        memcpy(q + off(fSetW, "NewLocation"), &at, 24); memcpy(q + off(fSetW, "NewRotation"), rot, 24);
        api->process_event(c.board, fSetW, q);
    }
    if (now_s - c.boardAt < 1.0) return;
    c.boardAt = now_s;
    static const char* kKind[4] = {"Coastal", "Reef", "Deep sea", "GIANT SHARK"};
    const double kg = c.shark ? kSharkKg : catchKg(c);
    char buf[96];
    const int m = (int)(c.trawledS / 60), sec = (int)c.trawledS % 60;
    if (c.fill >= 1) snprintf(buf, sizeof buf, "NET FULL  %.1f t  %s  %d:%02d", kg / 1000, kKind[sackRegion(c)], m, sec);
    else snprintf(buf, sizeof buf, "%.0f %%  %.1f t  %s  %d:%02d", c.fill * 100, kg / 1000, kKind[sackRegion(c)], m, sec);
    const std::wstring w(buf, buf + strlen(buf));
    alignas(16) unsigned char a[0x40] = {0}, t[0x40] = {0};
    struct { const wchar_t* d; int n, mx; } in = {w.c_str(), (int)w.size() + 1, (int)w.size() + 1};
    memcpy(a + off(fToT, "InString"), &in, sizeof in);
    api->process_event(txtCDO, fToT, a);
    memcpy(t + off(fText, "Value"), a + off(fToT, "ReturnValue"), 16);
    api->process_event(c.board, fText, t);
    if (fCol) {   // green catching, amber full, white otherwise
        unsigned char q[0x10] = {0}; const uint8_t col[4] = {c.fill >= 1 ? (uint8_t)30 : (uint8_t)60, c.fill >= 1 ? (uint8_t)170 : (uint8_t)230,
                                                                 c.fill >= 1 ? (uint8_t)255 : (uint8_t)90, 255};   // FColor = B, G, R, A
        memcpy(q + off(fCol, "Value"), col, 4); api->process_event(c.board, fCol, q);
    }
}

// ---- the state machine (v6): real-time timers, every press acts at once, updates throttled ----
// One state per crane: the levers, the catch, the net depth and the shark are the authority's and are sent to the guests
// (leverSync below); every machine moves its own crane to where the levers say.
// AL (user): ONE load gauge -- the needle over its scale, no numbers: roll -135 = empty, +135 = full (c.fill, which a
// guest takes from the host's message).
static void gaugeUpdate(Crane& c) {
    if (!c.gauge) return;
    const double f = (std::max)(0.0, (std::min)(1.0, c.fill));
    const double want = -135 + 270 * f;
    const double roll = c.gaugeRoll > 1e8 ? want : ease(c.gaugeRoll, want, 120);   // 120 deg/s: a needle, not a jump
    if (fabs(roll - c.gaugeRoll) > 0.05) { c.gaugeRoll = roll; setRelRot(c.gauge, 0, 0, roll); }
}

// 23 Dec 2026: the levers drive it (see leversOk). Every machine reads the four replicated levers and moves toward them:
//   arm    A (or D): the arm unfolds to the trawl pose over DeploySeconds; it stays out while the net is off the hook
//   lower  L (or D), only with the arm out: the bundle goes down under the surface / is reeled back up to the hook
//   expand E (or D), only with the bundle down: it opens into the net while the boat moves ahead (at a standstill it
//          waits), and closes back into the bundle when E is off. Open fully = fishing: the catch fills (authority).
//   release  E thrown ON while the net is back on the hook with a catch: the authority releases the sack, as before.
// Only the catch is the authority's; the geometry follows the levers on each machine.
static uintptr_t localPC() {
    if (!fGetPC || !alive(ctxVeh) || dedicatedServer()) return 0;   // player 0 is a guest on a dedicated server
    struct { uintptr_t ctx; int i; uintptr_t ret; } pc = {ctxVeh.o, 0, 0};
    api->process_event(gameplayCDO, fGetPC, &pc);
    return pc.ret;
}
static void step(Boat& b, Crane& c, int idx, bool auth) {
    gaugeUpdate(c);
    const uintptr_t* lv = c.slot >= 0 && c.slot < 16 ? b.lev[c.slot] : nullptr;
    const bool A = lv && leverOn(lv[0]), Lw = lv && leverOn(lv[1]), E = lv && leverOn(lv[2]), D = lv && leverOn(lv[3]);
    const bool mine = oPawnCtrl >= 0 && get<uintptr_t>(b.veh.o + oPawnCtrl) && get<uintptr_t>(b.veh.o + oPawnCtrl) == localPC();
    // 27 Dec: also the player standing at the crane -- nobody is at the helm then, and every message went to the log only
    auto near_ = [&] { if (!gLocalPawn || dedicatedServer() || api->is_a(classOf(gLocalPawn), cVeh)) return false;
                       const Vec d = vec(gLocalPawn, fLoc) + vec(c.actor.o, fLoc) * -1; return dot(d, d) < 1500.0 * 1500.0; };
    auto tell = [&](const char* m) { if (mine || near_()) notice("%s", m); else MT_LOG("fishing: %s", m); };
    if (!c.seen) {   // first sight (new crane, re-created attachment, late join): straight to where the levers are
        c.seen = true; c.t0 = now_s; c.lastE = E;
        c.size = c.kind == 1 ? kBigNet : c.kind == 2 ? kRollNet : netSizeFor(b.veh.o);
        c.armK = (A || D || c.kind == 2) ? 1 : 0; c.lowK = c.armK >= 1 && (Lw || D) ? 1 : 0; c.openK = c.lowK >= 1 && (E || D) ? 1 : 0; c.inK = c.kind == 2 && c.lowK <= 0.001 ? 1 : 0;
        MT_LOG("fishing: crane %p found in slot %d (levers %s), net size x%.2f (mouth %.1f m, rope %.0f m)", (void*)c.actor.o, c.slot,
               lv && lv[0] ? "yes" : "not yet", c.size, 3.8 * c.size, kNetOut * c.size / 100);
    }
    // release: E alone thrown on while the net is home (with "lower" on too it is a deploy)
    if (auth && E && !c.lastE && !Lw && !D && c.lowK <= 0.001 && c.openK <= 0.001) {
        const std::string no = releaseLock(c);
        if (no.empty()) {
            const bool wasShark = c.shark;
            drop(c.sack); releaseSack(b, c); compVisible(c.bag, true);
            tell(wasShark ? "Giant shark on the deck: 3 tonnes, damage costs money. Winch or crane it level through the big hold opening and strap it down. The pier on Gapa's east end buys it."
                          : "Fishing net: catch released onto the deck. Carry the sacks into a cargo space (the hold) to strap them down.");
        } else tell((no + ".").c_str());
        setLever(lv[2], false);   // round 3: back off, or the next "Lower cage" would open the net by itself at the bottom
    }
    c.lastE = E;
    // 26 Dec: everyone near hears of the shark once, each machine for its own player (the flag is the authority's, published)
    if (c.shark && !c.sharkTold) {
        c.sharkTold = true;
        if (!dedicatedServer() && alive(camMgr) && fCamLoc) {
            const Vec d = vec(camMgr.o, fCamLoc) + vec(c.actor.o, fLoc) * -1;
            if (dot(d, d) < 15000.0 * 15000.0) notice("A GIANT SHARK is in the net! Close it and reel it in gently.");
        }
    }
    // targets, gated: the arm stays out while the net is off the hook, the bundle stays down while the net is open
    const bool netOut = c.lowK > 0.001 || c.openK > 0.001;
    const double aT = (A || D || netOut || c.kind == 2) ? 1 : 0;
    c.armK = ease(c.armK, aT, 1 / kDeployS);
    double lT = (c.armK >= 0.999 && (Lw || D)) ? 1 : 0;
    if (c.openK > 0.001) lT = 1;
    if (lT > c.lowK && c.lowK <= 0.001) {
        const double d = depthUnder(b);
        if (d < needDepth(c)) {
            lT = 0;
            if (!c.toldShallow) { c.toldShallow = true; tell(netTrouble(b, c).c_str()); }
            // 27 Dec: the levers go back, or the net went out by itself the moment the boat reached deeper water, at any speed
            if (auth && lv) for (int k = 1; k < 4; k++) if (leverOn(lv[k])) setLever(lv[k], false);
        }
    } else if (lT <= 0) c.toldShallow = false;
    c.lowK = ease(c.lowK, lT, 1 / (lT > c.lowK ? kLowerS : kReelS));
    if (c.lowK > 0.001 || c.openK > 0.001) {                             // 27 Dec: roll_home.hpp -- on a clock, no wave or swing can hold it out
        const bool dry = c.openK <= 0.001 && c.net.o && c.np.z > seaAt(c.np) - 50;
        if (c.openK > 0.001) c.hang = 0;
        else reelGate(c.kind == 2, lT > 0, dry, c.fill > 0.01, dt, kHangS, c.lowK, c.hang, c.inK);
        if (c.lowK > 0.5) c.homeSet = false;                             // a new haul finds its own spot on the deck
    } else c.hang = c.fill > 0.01 ? 1 : 0;
    const double eT = (c.lowK >= 0.999 && (E || D)) ? 1 : 0;
    if (eT > c.openK) {
        const Vec v = vec(b.veh.o, fVel), fw = vec(b.veh.o, fFwd);
        // crane2 (user: "sits at opening until the boat drives"): it opens at a standstill too, the winch laying it astern
        // (a little slower); it only CATCHES while trawling ahead
        const bool ahead = v.x * fw.x + v.y * fw.y > kOpenSpeed;
        c.openK = (std::min)(eT, c.openK + dt / (ahead ? kOpenS : kOpenS * 1.5));
    } else c.openK = (std::max)(eT, c.openK - dt / kCloseS);
    // the state, for the drag, the log and keep (derived, not stored)
    const State was = c.st;
    c.st = c.openK >= 0.999 ? FISHING : netOut ? DEPLOYING : c.fill >= kMinDropFill ? HOLDING : c.armK > 0.001 && c.kind != 2 ? RETRACTING : STOWED;   // a roll net has no arm: it said "retracting" for ever
    if (c.st != was) {
        MT_LOG("fishing: crane %p %s -> %s (levers arm %d lower %d expand %d all %d; %.0f%% full)", (void*)c.actor.o, kStateName[was], kStateName[c.st], A, Lw, E, D, c.fill * 100);
        if (c.st == FISHING) c.saidFull = false;
        if (c.st == HOLDING && was == DEPLOYING) tell(c.kind == 2 ? "Roll net: the catch is on the deck. 'Release catch' on the deck panel makes it a sack you can load." : "Fishing net: catch on the hook. 'Release catch' on the deck panel drops it onto the deck.");
    }
    // crane2 b: the tow depth. Levers P/Q pick the preset (every machine reads them); the limit is the water under the boat
    // less the net's own height and TowFloorClearance, and what TowRopeMax x the net's rope reaches; the winch (towD) pays
    // out / reels in toward it at TowWinchSpeed and holds there
    const Frame F = craneF(c);
    {
        const double R = kNetOut * c.size, hS = (std::max)(0.0, tipW(c, F).z - seaAt(tipW(c, F)));
        double lim = sqrt((std::max)(0.0, kTowRopeMax * kTowRopeMax - 1)) * R - hS;   // hypot(R, hS + d) <= TowRopeMax x R
        if (netOut) lim = (std::min)(lim, depthUnder(b) - 290 * c.size - kTowClear);   // the net's lowest point: 2.9 m x its size
        c.towLimit = (std::max)(0.0, lim) / 100;
        // round 3 (user: one simple depth control, limits silent): each press of P = deeper, of Q = shallower, counted by the
        // authority (the first look at a lever counts nothing)
        if (auth && lv) {
            auto presses = [](uintptr_t d, int64_t& was) { const int64_t n = leverPresses(d), k = was >= 0 && n > was ? (std::min)(n - was, (int64_t)20) : 0; was = n; return k; };
            for (int64_t k = presses(lv[4], c.pN); k > 0; k--) c.towSet += c.towSet >= kTowDeepFromM ? kTowStepDeepM : kTowStepM;   // 26 Dec: 5 m a press past 10 m (the shark's 45 m)
            for (int64_t k = presses(lv[5], c.qN); k > 0; k--) c.towSet -= c.towSet > kTowDeepFromM ? kTowStepDeepM : kTowStepM;
            c.towSet = std::clamp(c.towSet, 0.0, (std::min)(kTowMaxM, netOut ? c.towLimit : 1e9));   // silently: never past the limit
        }
        c.towWant = (std::min)(c.towSet, c.towLimit);
        const double want = netOut ? c.towWant * 100 : 0, m = kTowWinch * dt;
        c.towD += std::clamp(want - c.towD, -m, m);
        c.towNow = c.net.o && c.openK > 0.001 ? (std::max)(0.0, seaAt(c.np) - c.np.z) / 100 : 0;
    }
    // the arm: unfolded toward the boat's stern
    double ph[3];
    c.psi = wrapDeg(sternSlew(F, b.veh.o)) * smoother((std::min)(1.0, c.armK * 2));
    lerpPose(P_FOLD, P_TRAWL, c.armK, ph); pose(c, ph);
    // the net
    if (!netOut && c.lowK <= 0.001) {
        if (c.net.o) { netHide(c); if (c.kind == 2 && c.bag) compRelXf(c.bag, {0, 0, 0}, 0, 0, {1, 1, 1}); }   // the wrap went out as the bundle: back on the drum
        if (c.kind == 2) c.hd = F.u * -1;                                // 27 Dec: the bag lies on the deck, nothing hangs
        else pendulum(c, tipW(c, F), shackleOf(c) * F.s, {0, 0, 0}, true);   // crane2: the hook (and a held sack) swing and settle
        hangHook(c, F);
        lineSet(c, 1, nullptr, nullptr, 0); lineSet(c, 2, nullptr, nullptr, 0);   // no net out: no net lines
        if (c.fill > 0.01) { sackUpdate(b, c, F, vec(b.veh.o, fFwd)); compVisible(c.bag, c.kind == 2); }   // the bundle with the catch IS the sack
        else { drop(c.sack); compVisible(c.bag, true); }
        c.wasOpen = false;
    } else {
        drop(c.sack);
        if (c.openK <= 0.001) {
            if (c.wasOpen) { c.npFrom = c.np; c.blend = 0; c.wasOpen = false; }   // closed astern: drawn in under the hook
            towUpdate(c, b, F, 0, c.lowK);
        } else { c.wasOpen = true; towUpdate(c, b, F, c.openK >= 0.999 ? 1 : 5, c.openK); }
        // crane7: no load rope -- the two net lines from the gear's eyes carry the bundle down (towUpdate)
    }
    // crane7: every 3 s while the arm is out -- the rope actor, each rope's visibility and start, the gear's eye, the bundle
    if (c.armK > 0.5 && now_s - c.diagAt > 3) {
        c.diagAt = now_s;
        static uintptr_t fVisQ = findFn("IsVisible", "SceneComponent"), fCLd = findFn("K2_GetComponentLocation", "SceneComponent");
        auto vis = [&](uintptr_t comp) -> int { if (!comp || !fVisQ) return -1; struct { bool r; } q{}; api->process_event(comp, fVisQ, &q); return q.r; };
        auto at = [&](uintptr_t comp) { Vec v{}; if (comp && fCLd) api->process_event(comp, fCLd, &v); return v; };
        const Vec T = tipW(c, F), J = gearW(c, F, {0, 0, 0}), w0 = at(c.lineC[0]), bl = at(c.bag);
        MT_LOG("fishing: diag crane %p s %.2f gear %s arm %.2f low %.2f open %.2f | tip %.0f %.0f %.0f eye %.0f %.0f %.0f | ropes actor %s, "
               "whip vis %d from %.0f %.0f %.0f, lines vis %d %d | bag vis %d at %.0f %.0f %.0f | net %s",
               (void*)c.actor.o, F.s, c.geo == &kGeoNew ? "ring" : "old", c.armK, c.lowK, c.openK, T.x, T.y, T.z, J.x, J.y, J.z,
               alive(c.lines) ? "yes" : "NO", vis(c.lineC[0]), w0.x, w0.y, w0.z, vis(c.lineC[1]), vis(c.lineC[2]),
               vis(c.bag), bl.x, bl.y, bl.z, alive(c.net) ? "yes" : "no");
    }
    {   // the bundle's / net's height over the sea for the deck panel (it showed a made-up depth)
        const Vec p = (netOut || c.lowK > 0.001) && c.net.o ? c.np : tipW(c, F) + c.hd * (c.geo->throat * F.s);
        c.cageZ = (p.z - seaAt(p)) / 100;
    }
    // the catch (authority)
    if (auth && c.st == FISHING && c.fill < 1) {
        const Vec vel = vec(b.veh.o, fVel);
        const double sp = sqrt(vel.x * vel.x + vel.y * vel.y), depth = depthUnder(b);
        if (depth >= needDepth(c)) {
            const Vec o = vec(b.veh.o, fLoc);
            // round 4 (user: fills too quickly): x sqrt(size), was x size (the trawler's x4 net filled in ~40 s on the grounds, now ~75 s)
            const double gain = dt / kFillSeconds * speedGain(sp) * hotspotAt(o.x, o.y) * pow(kStackFalloff, idx) * sqrt(c.size);
            c.fill = (std::min)(1.0, c.fill + gain);
            c.region[regionAt(o.x, o.y, depth)] += gain;
            c.trawledS += dt;
            // 26 Dec: a very rare giant shark, only with a big arm (the trawl crane, or the net crane at the trawler's x2.5) and a deep net
            const bool big = c.kind == 1 || (c.kind == 0 && b.cscale >= 2);
            const bool was_ = c.sharkRolled;
            if (sharkRoll(kShark, big, gain, c.towNow, depth / 100, c.sharkDeep, c.sharkRolled, rnd01)) { c.shark = true; c.fill = 1; c.saidFull = true; c.catchShown = -1; }
            if (c.sharkRolled != was_) MT_LOG("fishing: crane %p giant shark roll (%.1f %%%s, net %.0f m down in %.0f m): %s", (void*)c.actor.o, kShark.chance * 100,
                                              kShark.force ? ", FORCED" : "", c.towNow, depth / 100, c.shark ? "A GIANT SHARK" : "no");
        }
        const int q4 = (int)(c.fill * 4);                                // 27 Dec (user: cannot read how full the net is): each quarter
        if (q4 > c.quarter && c.fill < 1) { char m[64]; snprintf(m, sizeof m, "Fishing net: %d %% full", q4 * 25); tell(m); }
        c.quarter = q4;
        if (c.fill >= 1 && !c.saidFull) { c.saidFull = true; tell("Fishing net: FULL -- it catches nothing more. Close it and reel it in."); }
        if (now_s - c.saidAt > 30) { c.saidAt = now_s; MT_LOG("fishing: crane %p net %.0f%% full, %.1f km/h (rate x%.2f), %.0f m of water (%s)",
            (void*)c.actor.o, c.fill * 100, sp * 0.036, speedGain(sp), depth / 100, kRows[sackRegion(c)]); }
    }
}

// The drag multiplier boats.cpp applies to a boat's fore-and-aft drag
double dragScale(uintptr_t v) {
    if (!kOn) return 1;
    double add = 0;
    for (const Boat& b : boats) {
        if (b.veh.o != v) continue;
        for (const Crane& c : b.cranes)
            if (c.st == FISHING || c.st == DEPLOYING || c.st == HAULING)   // each net, by its size; deeper = more rope and net in the water
                add += (kDragEmpty + kDragFull * c.fill) * c.size * (1 + kTowDragPerM * c.towNow);
    }
    return (std::min)(1 + add, kDragMax);
}

static double costSum = 0, costMax = 0, costAt = 0; static int costN = 0;
static void tickInner() {
    readIni();
    if (!kOn || dt <= 0 || !alive(ctxVeh) || !engineOk()) return;
    LARGE_INTEGER a, z, fq; QueryPerformanceCounter(&a);
    const bool auth = authority();
    if (auth && !releases.empty()) releaseTick();
    if (now_s - lastScan > 2) { lastScan = now_s; scan(auth); for (Boat& b : boats) if (alive(b.veh)) { if (auth) fitExisting(b); marineSwap(b); } }
    bool active = false;
    for (Boat& b : boats) {
        if (!alive(b.veh)) continue;
        // AP (user: "the big crane turned into the small one for a second"): the game re-creates the attachment actor (on
        // an interaction, a re-attach, a respawn) at the class's own scale, and scan() comes round only every 2 s. So the
        // boat's CraneScale is put on any crane actor of it EVERY tick, on every machine -- at most one frame at x1.
        if (b.cscale < 0) { b.cscale = craneScaleFor(b.veh.o); }
        if (!craneClasses.empty()) {
            struct Arr { uintptr_t data; int num, max; };
            const Arr a = get<Arr>(b.veh.o + oAttParts);
            for (int k = 0; a.data && k < a.num && k < 16; k++) {
                const uintptr_t comp = get<uintptr_t>(a.data + 8ull * k), act = comp ? get<uintptr_t>(comp + oChild) : 0;
                if (!act || !isCraneCls(classOf(act))) continue;
                const int kd = kindOf(classOf(act));
                if (kd == 0 && b.cscale > 0) scaleCrane(act, b.cscale); else if (kd == 2) dressRoll(act, b.veh.o);
            }
        }
        int i = 0;
        for (Crane& c : b.cranes) { if (alive(c.actor)) { step(b, c, i, auth); active |= c.st != STOWED; } i++; }
    }
    QueryPerformanceCounter(&z); QueryPerformanceFrequency(&fq);
    const double ms = (z.QuadPart - a.QuadPart) * 1000.0 / fq.QuadPart;
    costSum += ms; costN++; if (ms > costMax) costMax = ms;
    if (now_s - costAt > 15) {
        if (active || costMax > 0.5) MT_LOG("fishing: cost %.3f ms a tick on average, %.2f ms at most, %d ticks in %.0f s", costSum / (std::max)(1, costN), costMax, costN, now_s - costAt);
        costAt = now_s; costSum = costMax = 0; costN = 0;
    }
}

// Nothing in the fishing part may throw out of the plugin into the game: anything that does is logged and switches the
// whole part off for the session.
// ---- the levers, the catch and the net depth, between the players (28 Dec 2026, boat_sync.hpp) ----
static int64_t vehId(uintptr_t v) { static const int o = off(cVeh, "Net_VehicleId"); return o >= 0 ? get<int64_t>(v + o) : -1; }   // -1: a rented boat has none
struct Sent { Ref veh; std::string text; double at = -1e9, changed = -1e9; };
static std::unordered_map<uintptr_t, Sent> sentS;
static void leverSync() {
    if (oDoorSeq < 0 || !authority()) return;
    static double at = -1e9;
    for (auto it = levSt.begin(); it != levSt.end();) {
        const uintptr_t d = it->first;
        if (!leverSt(d)) { it = levSt.erase(it); continue; }
        if (bsync::poll(it->second.s, get<uint8_t>(d + oDoorSeq), get<uint8_t>(d + oDoorState)))
            MT_LOG("levers: %s of %s pressed through the game: %s", sockOf(d).c_str(), alive(it->second.veh) ? objName(classOf(it->second.veh.o)).c_str() : "?", it->second.s.on ? "on" : "off");
        ++it;
    }
    if (fabs(now_s - at) < 0.2) return;   // five times a second at most
    at = now_s;
    std::map<uintptr_t, bsync::BoatS> now;
    std::map<uintptr_t, bool> busy;
    for (auto& kv : levSt) if (alive(kv.second.veh)) { now[kv.second.veh.o].lev.push_back({sockOf(kv.first), kv.second.s.on}); busy[kv.second.veh.o] |= kv.second.s.on; }
    for (const Boat& b : boats) if (const auto it = now.find(b.veh.o); it != now.end())
        for (const Crane& c : b.cranes) if (c.slot >= 0 && c.slot < 16) {
            const bsync::CraneS k{c.slot, (int64_t)(std::clamp(c.fill, 0.0, 1.0) * 200), (int64_t)c.towSet, c.shark};
            it->second.cranes.push_back(k); busy[b.veh.o] |= k.fill || k.tow || k.shark;
        }
    for (auto& kv : now) {
        bsync::BoatS& b = kv.second;
        std::sort(b.lev.begin(), b.lev.end());
        std::string t; for (auto& l : b.lev) t += l.first + (l.second ? "1" : "0"); for (auto& c : b.cranes) t += " " + std::to_string(c.slot) + "," + std::to_string(c.fill) + "," + std::to_string(c.tow) + "," + std::to_string(c.shark);
        Sent& s = sentS[kv.first];
        if (!alive(s.veh)) { s = Sent{}; s.veh = refOf(kv.first); }
        if (s.text != t) { s.text = t; s.changed = now_s; }
        else if (now_s - s.at < 3 || (!busy[kv.first] && now_s - s.changed > 10)) continue;   // again every 3 s while in use: who joins or comes near later
        s.at = now_s;
        const Vec p = vec(kv.first, fLoc);
        b.vid = (std::max)((int64_t)-1, vehId(kv.first)); b.cls = objName(classOf(kv.first)); b.x = llround(p.x); b.y = llround(p.y); b.z = llround(p.z);
        bnet.all(bsync::enc(b));
    }
    for (auto it = sentS.begin(); it != sentS.end();) it = alive(it->second.veh) ? std::next(it) : sentS.erase(it);
}
static void onBoatState(const std::vector<std::string>& w) {   // a guest
    bsync::BoatS b;
    if (authority() || !bsync::dec(w, &b)) return;
    const uintptr_t v = boatBy(b.vid, b.cls, Vec{(double)b.x, (double)b.y, (double)b.z});
    if (!v) return;
    for (auto& kv : levSt) if (kv.second.veh.o == v && leverSt(kv.first)) {
        const std::string n = sockOf(kv.first);
        for (auto& l : b.lev) if (l.first == n && kv.second.s.on != l.second) { kv.second.s.on = l.second; MT_LOG("levers: the host says %s of %s is %s", n.c_str(), b.cls.c_str(), l.second ? "on" : "off"); }
    }
    for (Boat& x : boats) if (x.veh.o == v) for (Crane& c : x.cranes) for (auto& k : b.cranes)
        if (k.slot == c.slot) { c.fill = k.fill / 200.0; c.towSet = (double)k.tow; c.shark = k.shark != 0; }
}
static void tick() {
    try { tickInner(); }
    catch (const std::exception& e) { kOn = false; MT_LOG("fishing: OFF for this session -- %s", e.what()); }
    catch (...) { kOn = false; MT_LOG("fishing: OFF for this session -- an unknown C++ exception"); }
}

}  // namespace fishing
