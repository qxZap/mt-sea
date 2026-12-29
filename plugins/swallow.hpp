// ---- the swallow (9 Dec 2026) ----
// The user: "a whale could perhaps swallow a small submarine. Or a shark could be able to swallow a player, very low
// chance still. And you have to go through the ass ... some puzzle kind of thing inside, so that you'd have to swim
// inside of it." Design: dc_work/sealife/SWALLOW_DESIGN.md.
//
//   approach our own copy of the creature (body + a jaw on its hinge, solid) swims in from out of sight on a curve, mouth
//           shut; the last second the head goes back, the jaw drops, the prey slides in and it shuts (r5, 20 Dec)
//   gut     the screen goes black, the player leaves the sub, and is put into the gut: one closed shell, 85 m long,
//           built under the swallow point (same XY, so the area stays streamed), with collision. The swim runs there in
//           gut mode (all water, no drowning, no drift). Glowing spots open two valves, a current pushes back, junk and a
//           chest lie in the stomach, the exit is the rear.
//   exit    black again; the creature swam on meanwhile (Carry, deep water only): the player (and the sub, seated again)
//           comes out behind its tail and it leaves fast and deeper.
// Nothing here can lose a vehicle: the sub is never moved, only hidden on this machine. The player's way back is saved
// in plugins\swallow_state.txt for the length of the stay, so a crash inside puts them back at the next load.
// Local only: the gut exists on this machine. It runs where this machine is the server (single player, a listen host);
// a client of a dedicated server would be corrected by a server that has no gut ([Swallow] Clients=1 to try it anyway).
// Between players (28 Dec 2026, after the first two-player test: the guest saw no creature at all -- a replicated actor made by the
// plugin never arrives on a guest): the host alone runs the creatures and sends their poses (boat_sync.hpp W), and every guest
// draws his own copy from them. Whoever is swallowed, and everybody else in the same submarine, is told so (E) and runs the gut on
// his own PC, all in one place, so they see each other there. While anybody is inside, the creature swims on in sight of the
// others (CARRY) and he comes out behind its tail. A guest's test key and his way out go to the host as T / O.
extern "C" int SwimIsSwimming();
extern "C" int SwimKeys();
extern "C" void SwimGutMode(int on);
extern "C" void SwimGutPush(double x, double y, double z);

namespace swallow {

// A creature that swallows: its meshes and where its mouth is, in the mesh's own centimetres (+X = head, Z up)
struct Beast {
    const wchar_t *body, *jaw, *name;
    double hingeX, hingeZ;     // the jaw's pivot
    double mouthX, mouthZ;     // the middle of the open mouth: where the target ends up
    double throatX;            // a diver is pulled to here
    double tailX;              // the back of the body
    double open;               // degrees at full gape
    double protrude;           // cm the jaw slides forward at full gape (the shark's)
    double lunge;              // cm/s: the last rush at the prey
    double scale;              // drawn at: the shark is grown so a diver fits its gape (64 cm swim capsule, 0.9 m mouth)
    // 20 Dec 2026 r5 (the user: "spawns out of nowhere and follows me, mouth always open"): it swims in like an animal
    double cruise;             // cm/s while it comes round and when it leaves
    double turn;               // rad/s at most
    double openAt;             // cm from the mouth to the prey: the head goes back and the jaw drops from here
    double catchAt;            // cm: the prey is taken in from here
    double tilt;               // degrees the head goes back at full gape (about the jaw's hinge)
    double start;              // cm away it starts, behind the camera
    double below;              // cm under the prey it starts and leaves
    double belly;              // cm from the hinge down to its belly (mesh cm): how near the bed its head may go
    double top;                // mesh cm z of its back (the highest point): how near the surface it may go
    double seg1X, seg1Z, seg2X, seg2Z;   // r10: the tail pieces' hinges (segments.json), mesh cm
};
// numbers from dc_work/sealife/swallow/export_beasts.py (beasts.json), in the mesh's own cm (before scale). r5: gapes
// 62 -> 34 (Leviathan) and 58 -> 36 deg (shark), shown only for the last second; the head tilt does the rest.
static Beast kWhale = {L"/Game/DC/BoaterTown/SeaLife/Swallow/SM_SW_Leviathan_Body", L"/Game/DC/BoaterTown/SeaLife/Swallow/SM_SW_Leviathan_Jaw",
                       L"Leviathan", 400, -227, 932, -283, 370, -1460, 34, 0, 1150, 1.0,
                       750, 0.26, 1100, 380, 9, 9000, 1500, 400, 334, -300, 0, -950, 10};
static Beast kShark = {L"/Game/DC/BoaterTown/SeaLife/Swallow/SM_SW_Shark_Body", L"/Game/DC/BoaterTown/SeaLife/Swallow/SM_SW_Shark_Jaw",
                       L"SharkGreat", 195, -26, 245, -26, 165, -350, 36, 8, 950, 1.5,
                       520, 0.85, 650, 110, 13, 4500, 500, 120, 142, -90, 4, -250, 11};
static std::wstring kGutMesh = L"/Game/DC/BoaterTown/SeaLife/Swallow/SM_SW_Gut";
static std::wstring kValveMesh = L"/Game/DC/BoaterTown/SeaLife/Swallow/SM_SW_Valve";
static std::wstring kSpotOff = L"/Game/DC/BoaterTown/SeaLife/Swallow/SM_SW_Spot";
static std::wstring kSpotOn = L"/Game/DC/BoaterTown/SeaLife/Swallow/SM_SW_SpotLit";
static std::wstring kExitMesh = L"/Game/DC/BoaterTown/SeaLife/Swallow/SM_SW_Exit";
// r5: the stomach's treasure is real cargo, lying on its floor from the start (the 240 kg silver chest could never be
// carried, and its mesh was "taken" by swimming near it). [Swallow] Treasures = ids of BP_TR_<id>, all <= 25 kg (hand
// pickup, AGENTS "Hand pickup is MTCargo.bCanPickup"); TreasureCount of them per swallow, picked by the swallow's seed.
static std::vector<std::wstring> kTreasures;
static int kTreasureCount = 0;   // r10 (the user: no cargo in the belly): off; [Swallow] TreasureCount brings it back
static double kCarry = 20000;   // [Swallow] Carry (m in the ini): how far the creature takes you while you are inside; 0 = out where you went in
// the junk room: meshes the game or the seabed already ships, [Swallow] Junk1..JunkN
static std::vector<std::wstring> kJunk;

static bool kOn = true, kClients = false, kLogAll = true;
// 20 Dec 2026 r3 (the user: trigger the swallow whenever I like): [Swallow] TestKeys (1). The key thread (boats.cpp) sets
// testKey on a press: 1 Ctrl+Shift+L (the Leviathan: the sub you drive, or you swimming), 2 Ctrl+Shift+K (a great shark:
// you, swimming), 3 Ctrl+Shift+G (straight into the gut). Authority only (single player / host); cooldown and chance ignored.
static bool kTestKeys = true;
static volatile LONG testKey;
static double kNetRange = 150000;   // [Swallow] NetRange (m in the ini): another player this near watches it swim on with you inside
static bool remoteMode;             // this machine is a client, running its gut for the host's creature
static double kWhaleChance = 0.05, kSharkChance = 0.002, kCooldown = 3600, kTimeout = 360, kEscapeHold = 1.5;
static double kWhaleRange = 6000, kSharkRange = 2500, kSubSlow = 200, kGutDepth = 50000, kJawSign = -1;

// ---- engine functions ----
static uintptr_t fSetRelRot, fSetRelLoc, fGetPC, fExit, fTpChar, fEnter, fFade, fIsServer, fSetLoc, fLightI, fLightC, fLightR,
    cPointLight, fCapGet, cChar, fActorCol, fLightUnits, fSetTod;
static int oCapComp = -1, oCtlPawn = -1;
static bool fnsOk;
static bool fns() {
    static bool asked;
    if (asked) return fnsOk;
    asked = true;
    fSetRelRot = findFn("K2_SetRelativeRotation", "SceneComponent"); fSetRelLoc = findFn("K2_SetRelativeLocation", "SceneComponent");
    fGetPC = findFn("GetPlayerController", "GameplayStatics");
    fExit = api->find_object("Function", "ServerExitVehicle", "MotorTownPlayerController");
    fTpChar = api->find_object("Function", "ServerTeleportCharacter", "MotorTownPlayerController");
    fEnter = api->find_object("Function", "ServerEnterVehicle", "MotorTownPlayerController");
    fFade = findFn("StartCameraFade", "PlayerCameraManager");
    fIsServer = findFn("IsServer", "KismetSystemLibrary");
    fSetLoc = findFn("K2_SetActorLocation", "Actor");
    fActorCol = findFn("SetActorEnableCollision", "Actor");
    cPointLight = api->find_object("Class", "PointLightComponent", "/Script/Engine");
    fLightI = findFn("SetIntensity", "LightComponent"); fLightC = findFn("SetLightColor", "LightComponent");
    fLightR = findFn("SetAttenuationRadius", "PointLightComponent");
    fLightUnits = findFn("SetIntensityUnits", "LocalLightComponent");
    fSetTod = api->find_object("Function", "ClientSetTimeOfDay", "MotorTownPlayerController");
    fCapGet = findFn("GetUnscaledCapsuleSize", "CapsuleComponent");
    cChar = api->find_object("Class", "Character", "/Script/Engine");
    oCapComp = cChar ? off(cChar, "CapsuleComponent") : -1;
    uintptr_t cCtl = api->find_object("Class", "Controller", "/Script/Engine");
    oCtlPawn = cCtl ? off(cCtl, "Pawn") : -1;
    fnsOk = fSetRelRot && fSetRelLoc && fGetPC && fExit && fTpChar && fEnter && fSetLoc && lifeReady();
    MT_LOG("swallow: engine functions %s (fade %s, lights %s)", fnsOk ? "found" : "MISSING -- off", fFade ? "yes" : "no",
           cPointLight && fLightI ? "yes" : "no");
    return fnsOk;
}
static uintptr_t pc() {
    if (!alive(ctxVeh) || dedicatedServer()) return 0;   // player 0 is a guest there: he goes the guests' way
    struct { uintptr_t ctx; int i; uintptr_t ret; } p = {ctxVeh.o, 0, 0};
    api->process_event(gameplayCDO, fGetPC, &p);
    return p.ret;
}
static uintptr_t pawn() {
    uintptr_t c = pc();
    return c && oCtlPawn >= 0 ? get<uintptr_t>(c + oCtlPawn) : 0;
}
static uintptr_t pawnOf(uintptr_t c) { return c && oCtlPawn >= 0 ? get<uintptr_t>(c + oCtlPawn) : 0; }
static bool isServer() {
    if (!fIsServer || !alive(ctxVeh)) return true;
    struct { uintptr_t ctx; bool ret; } p = {ctxVeh.o, false};
    api->process_event(sysCDO, fIsServer, &p);
    return p.ret;
}
static bool isSub(uintptr_t v) { return v && api->is_a(classOf(v), cVeh) && classNum(classOf(v), L"Submarine", 0) > 0; }
// a dealer's vehicle (SellerComponent) that is not rented: a test drive, which the game ends ~590 m from the dealer
static uintptr_t rentalOf(uintptr_t v) { return v && oRental >= 0 ? get<uintptr_t>(v + oRental) : 0; }
static bool testDrive(uintptr_t v) { return v && oSeller >= 0 && get<uintptr_t>(v + oSeller) && !rentalOf(v); }
// a rented sub keeps its rental while it is swallowed (the game ends one whose clock runs out with the renter > 100 m off)
static void holdRental(uintptr_t v) {
    const uintptr_t rc = rentalOf(v);
    static int oLeft = rc ? off(classOf(rc), "Net_RentalTimeLeftSeconds") : -1;
    if (rc && oLeft >= 0 && get<float>(rc + oLeft) < 120) { const float k = 120; wr(rc + oLeft, &k, sizeof k); }
}

static void setActorLoc(uintptr_t a, const Vec& at);
// 9 Dec 2026: the game's ServerTeleportCharacter hung the game thread for good twice (S4, S5: a Sleep loop inside it, both
// times within a minute of the dedicated server starting on this PC). Where we have authority the pawn is moved directly.
static void tpChar(const Vec& at) {
    uintptr_t c = pc();
    if (!c) return;
    // 22 Dec: on a client too -- character movement is client-authoritative here (the RPC with bCharge 0 is refused there)
    { const uintptr_t p = pawn(); if (p && !api->is_a(classOf(p), cVeh)) { setActorLoc(p, at); return; } }   // a vehicle pawn: the RPC
    alignas(16) unsigned char q[0x40] = {0};
    memcpy(q + off(fTpChar, "AbsoluteLocation"), &at, 24);
    api->process_event(c, fTpChar, q);
}
static void exitVeh() { uintptr_t c = pc(); unsigned char q[0x10] = {0}; if (c) api->process_event(c, fExit, q); }
static void enterVeh(uintptr_t v, bool steal) {
    uintptr_t c = pc();
    if (!c || !v) return;
    alignas(16) unsigned char q[0x40] = {0};
    memcpy(q + off(fEnter, "Vehicle"), &v, 8);
    q[off(fEnter, "SeatType")] = 1;   // the driver's seat
    if (off(fEnter, "bSteal") >= 0) q[off(fEnter, "bSteal")] = steal;
    api->process_event(c, fEnter, q);
}
// a dealer's sub seats its renter through ServerRent, never through ServerEnterVehicle (S6/S9): rent after a failed enter
static void rentSeat(uintptr_t v) {
    static uintptr_t fRent = findFn("ServerRent", "MotorTownPlayerController");
    const uintptr_t c = pc();
    if (!fRent || !c || !v) return;
    alignas(16) unsigned char q[0x40] = {0};
    memcpy(q + off(fRent, "Vehicle"), &v, 8);
    api->process_event(c, fRent, q);   // RentCost 0
}
// ---- seats (10 Dec, S10b): after a swallow a rented dealer sub answered ServerEnterVehicle + ServerRent with "No driver seat
// available"; these log the seats and try every enter path the controller has, one per call, so a session shows which seats ----
static uintptr_t cSeat;
static int oSeats = -1, oNetSeats = -1, oVehId = -1, oSeatType = -1, oSeatChar = -1;
static bool seatInit() {
    if (oSeats >= 0 && oSeatType >= 0) return true;
    cSeat = api->find_object("Class", "MTSeatComponent", "/Script/MotorTown");
    oSeats = off(cVeh, "Seats"); oNetSeats = off(cVeh, "Net_Seats"); oVehId = off(cVeh, "Net_VehicleId");
    oSeatType = cSeat ? off(cSeat, "SeatType") : -1; oSeatChar = cSeat ? off(cSeat, "Net_Character") : -1;
    return oSeats >= 0 && oSeatType >= 0;
}
static uintptr_t driverSeat(uintptr_t v) {
    if (!v || !seatInit()) return 0;
    const uintptr_t d = get<uintptr_t>(v + oSeats); const int n = get<int>(v + oSeats + 8);
    for (int i = 0; i < n && i < 64; i++) { const uintptr_t s = get<uintptr_t>(d + 8 * i); if (s && get<uint8_t>(s + oSeatType) == 1) return s; }
    return 0;
}
static void seatLog(uintptr_t v, const char* tag) {
    if (!v || !seatInit()) return;
    const uintptr_t me = pawn();
    const uintptr_t d = get<uintptr_t>(v + oSeats); const int n = get<int>(v + oSeats + 8);
    for (int i = 0; i < n && i < 16; i++) {
        const uintptr_t s = get<uintptr_t>(d + 8 * i); if (!s) continue;
        const uintptr_t ch = oSeatChar >= 0 ? get<uintptr_t>(s + oSeatChar) : 0;
        MT_LOG("seats %s: %s type %d holds %s%s", tag, objName(s).c_str(), get<uint8_t>(s + oSeatType), ch ? objName(classOf(ch)).c_str() : "nobody",
               ch && ch == me ? " (us)" : "");
    }
    if (oNetSeats >= 0) {
        const uintptr_t nd = get<uintptr_t>(v + oNetSeats); const int nn = get<int>(v + oNetSeats + 8);
        for (int i = 0; i < nn && i < 16; i++) {   // FMTNetVehicleSeat: FName, AMTCharacter*, bool = 24 bytes
            const uintptr_t e = nd + 24 * i; const uintptr_t ch = get<uintptr_t>(e + 8);
            MT_LOG("seats %s: net %s holds %s%s has %d", tag, name(get<uint32_t>(e)).c_str(), ch ? objName(classOf(ch)).c_str() : "nobody",
                   ch && ch == me ? " (us)" : "", get<uint8_t>(e + 16));
        }
    }
    MT_LOG("seats %s: %s, the pawn is %s", tag, rentalOf(v) ? "rented" : "not rented", me == v ? "the vehicle" : me ? objName(classOf(me)).c_str() : "nothing");
}
struct FStr { const wchar_t* d; int n, m; };
static const char* kSeatWay[] = {"", "ServerEnterVehicle(steal)", "ServerEnterVehicleBySeatName", "ServerEnterVehicleByIdAndSeatName(no distance check)",
                                 "ServerRent", "at the driver's seat + ServerEnterVehicle"};
static void seatTry(uintptr_t v, int m) {
    const uintptr_t c = pc();
    if (!c || !v || !seatInit()) return;
    const uintptr_t ds = driverSeat(v);
    static std::wstring nm; nm.clear();
    if (ds) { const std::string a = objName(ds); nm.assign(a.begin(), a.end()); }
    FStr fs{nm.c_str(), (int)nm.size() + 1, (int)nm.size() + 1};
    alignas(16) unsigned char q[0x80] = {0};
    if (m == 1) enterVeh(v, true);
    else if (m == 2) {
        static uintptr_t f = api->find_object("Function", "ServerEnterVehicleBySeatName", "MotorTownPlayerController");
        if (!f || !ds) { MT_LOG("seat try: no %s", f ? "driver seat" : "BySeatName"); return; }
        memcpy(q + off(f, "Vehicle"), &v, 8); memcpy(q + off(f, "SeatName"), &fs, sizeof fs);
        api->process_event(c, f, q);
    } else if (m == 3) {
        static uintptr_t f = api->find_object("Function", "ServerEnterVehicleByIdAndSeatName", "MotorTownPlayerController");
        if (!f || !ds || oVehId < 0) { MT_LOG("seat try: no %s", f ? "driver seat / id" : "ByIdAndSeatName"); return; }
        const int64_t id = get<int64_t>(v + oVehId);
        memcpy(q + off(f, "VehicleId"), &id, 8); memcpy(q + off(f, "SeatName"), &fs, sizeof fs);
        q[off(f, "bCheckDistance")] = 0;
        api->process_event(c, f, q);
    } else if (m == 4) rentSeat(v);
    else if (m == 5) {
        static uintptr_t fCompLoc = findFn("K2_GetComponentLocation", "SceneComponent");
        const uintptr_t p = pawn();
        if (ds && fCompLoc && p && !api->is_a(classOf(p), cVeh)) setActorLoc(p, vec(ds, fCompLoc) + Vec{0, 0, 40});
        enterVeh(v, true);
    }
    MT_LOG("seat try %d: %s into %s's %s", m, kSeatWay[m], objName(classOf(v)).c_str(), ds ? objName(ds).c_str() : "(no driver seat)");
}
static void fade(double from, double to, double secs, bool hold) {
    if (!fFade || !alive(camMgr)) return;
    alignas(16) unsigned char q[0x40] = {0};
    float a = (float)from, b = (float)to, d = (float)secs, col[4] = {0, 0, 0, 1};
    memcpy(q + off(fFade, "FromAlpha"), &a, 4); memcpy(q + off(fFade, "ToAlpha"), &b, 4); memcpy(q + off(fFade, "Duration"), &d, 4);
    memcpy(q + off(fFade, "Color"), col, 16);
    q[off(fFade, "bShouldFadeAudio")] = 0; q[off(fFade, "bHoldWhenFinished")] = hold;
    api->process_event(camMgr.o, fFade, q);
}
static void ask(const std::string& what) {   // a guest's word to the host
    MT_LOG("swallow: to the host: %s%s", what.c_str(), bnet.up(what) && bnet.linked ? "" : " -- NOT sent, the host does not answer");
}
static void setActorLoc(uintptr_t a, const Vec& at) {
    alignas(16) unsigned char q[0x200] = {0};
    memcpy(q + off(fSetLoc, "NewLocation"), &at, 24);
    q[off(fSetLoc, "bTeleport")] = 1;
    api->process_event(a, fSetLoc, q);
}
static void relRot(uintptr_t c, double pitch, double yaw, double roll) {
    alignas(16) unsigned char q[0x200] = {0};
    double r[3] = {pitch, yaw, roll};
    memcpy(q + off(fSetRelRot, "NewRotation"), r, 24);
    q[off(fSetRelRot, "bTeleport")] = 1;
    api->process_event(c, fSetRelRot, q);
}
static void relLoc(uintptr_t c, double x, double y, double z) {
    alignas(16) unsigned char q[0x200] = {0};
    double r[3] = {x, y, z};
    memcpy(q + off(fSetRelLoc, "NewLocation"), r, 24);
    q[off(fSetRelLoc, "bTeleport")] = 1;
    api->process_event(c, fSetRelLoc, q);
}
static bool capsule(uintptr_t ch, float& r, float& h) {
    uintptr_t cap = (oCapComp >= 0 && ch && api->is_a(classOf(ch), cChar)) ? get<uintptr_t>(ch + oCapComp) : 0;
    if (!cap || !fCapGet) return false;
    alignas(16) unsigned char q[0x20] = {0};
    api->process_event(cap, fCapGet, q);
    memcpy(&r, q + off(fCapGet, "OutRadius"), 4); memcpy(&h, q + off(fCapGet, "OutHalfHeight"), 4);
    return true;
}

// ---- building pieces: an actor with static meshes, all local to it ----
struct Part { std::wstring mesh; double x, y, z, pitch, yaw, roll, s; bool solid; };
// a component under host, at a place relative to its root. The first one becomes the root.
static uintptr_t addMesh(uintptr_t host, const std::wstring& path, const FishXf& rel, bool solid) {
    uintptr_t mesh = rooted(loadAsset(path.find(L'.') == std::wstring::npos ? assetPath(std::string(path.begin(), path.end())) : path));
    if (!mesh) { MT_LOG("swallow: no mesh %ls", path.c_str()); return 0; }
    alignas(16) unsigned char p[0x100] = {0};
    memcpy(p + lf.aClass, &lf.smcCls, 8); memcpy(p + lf.aXf, &rel, sizeof rel); p[lf.aDefer] = 1;
    api->process_event(host, lf.add, p);
    uintptr_t c = 0; memcpy(&c, p + lf.aRet, 8);
    if (!c) return 0;
    unsigned char movable[0x10] = {2}, none[0x10] = {0}, m[0x20] = {0};
    api->process_event(c, lf.mobility, movable);
    if (!solid) api->process_event(c, lf.collision, none);
    memcpy(m, &mesh, 8);
    if (!dedicatedServer()) api->process_event(c, lf.setMesh, m);   // setMeshFn(): meshes crash it
    neverCull(c);
    // r5 (the user: things "pop in" chamber to chamber): the closed gut hid its own insides from the occlusion queries,
    // which lag a frame or more behind a turning camera. Nothing of ours occludes (bUseAsOccluder, jmap: mask 8).
    static int oOcc = off(api->find_object("Class", "PrimitiveComponent", "/Script/Engine"), "bUseAsOccluder");
    if (oOcc >= 0) { uint8_t b = get<uint8_t>(c + oOcc) & ~0x08; wr(c + oOcc, &b, 1); }
    alignas(16) unsigned char f[0x100] = {0};
    memcpy(f + lf.fComp, &c, 8); memcpy(f + lf.fXf, &rel, sizeof rel);
    api->process_event(host, lf.finish, f);
    return c;
}
static FishXf xf(double x, double y, double z, double pitch = 0, double yaw = 0, double s = 1) {
    FishXf r{};
    sealife::quat(yaw * sealife::PI / 180, pitch * sealife::PI / 180, false, r.q);
    r.t[0] = x; r.t[1] = y; r.t[2] = z; r.s[0] = r.s[1] = r.s[2] = s;
    return r;
}
static uintptr_t addLight(uintptr_t host, double x, double y, double z, float intensity, float radius, const float col[4]) {
    if (!cPointLight || !fLightI) return 0;
    FishXf rel = xf(x, y, z);
    alignas(16) unsigned char p[0x100] = {0};
    memcpy(p + lf.aClass, &cPointLight, 8); memcpy(p + lf.aXf, &rel, sizeof rel); p[lf.aDefer] = 1;
    api->process_event(host, lf.add, p);
    uintptr_t c = 0; memcpy(&c, p + lf.aRet, 8);
    if (!c) return 0;
    alignas(16) unsigned char f[0x100] = {0};
    memcpy(f + lf.fComp, &c, 8); memcpy(f + lf.fXf, &rel, sizeof rel);
    api->process_event(host, lf.finish, f);
    unsigned char q[0x20] = {0};
    if (fLightUnits) { q[0] = 1; api->process_event(c, fLightUnits, q); memset(q, 0, sizeof q); }   // Candelas: a made light defaults to unitless
    memcpy(q, &intensity, 4); api->process_event(c, fLightI, q);
    if (fLightR) { memset(q, 0, sizeof q); memcpy(q, &radius, 4); api->process_event(c, fLightR, q); }
    if (fLightC) { memset(q, 0, sizeof q); memcpy(q, col, 16); q[16] = 1; api->process_event(c, fLightC, q); }
    return c;
}
static void lightLevel(uintptr_t c, float intensity) {
    if (!c || !fLightI) return;
    unsigned char q[0x20] = {0};
    memcpy(q, &intensity, 4); api->process_event(c, fLightI, q);
}

// ---- the creature of one swallow ----
// r5: its state is the HEAD (the jaw's hinge) in the world, its heading and travel pitch, and the head tilt: the head goes
// back about the hinge when it gapes, so the mouth stays on the prey while the snout lifts and the jaw drops.
struct Live {
    LifeRef host, jaw, tail1, tail2, body;   // r10: the body in three pieces (front, tail1, tail2) where they ship
    const Beast* b = nullptr;
    Vec head{};
    double yaw = 0, pitch = 0, speed = 0, gape = 0, tilt = 0;   // radians, cm/s, 0..1, radians
    bool solid = false;
    // r6 (the user: it "teleports", no swimming motion): turn rates with momentum, banking, a tail beat, a smoothed bed
    double yawRate = 0, pitchRate = 0, roll = 0, beat = 0, bed = 0;
    bool bedKnown = false, breach = false, placed = false;   // breach: the shark's last rush may reach the surface (a swimmer up there)
};
// a point of the body (mesh cm, +X head, Z up) in the world, for a given head, heading and pitch (+ nose up)
static Vec bodyPoint(const Beast& b, const Vec& head, double yaw, double pitch, double lx, double lz) {
    const double dx = (lx - b.hingeX) * b.scale, dz = (lz - b.hingeZ) * b.scale, cp = cos(pitch), sp = sin(pitch);
    const double f = dx * cp - dz * sp, u = dx * sp + dz * cp;
    return {head.x + cos(yaw) * f, head.y + sin(yaw) * f, head.z + u};
}
static Vec beastPoint(const Live& L, double lx, double lz) { return bodyPoint(*L.b, L.head, L.yaw, L.pitch + L.tilt, lx, lz); }
// a local offset turned by an UE rotator (radians; FRotationMatrix rows: X, Y, Z axes)
static Vec rotated(double p, double y, double r, double lx, double ly, double lz) {
    const double cp = cos(p), sp = sin(p), cy = cos(y), sy = sin(y), cr = cos(r), sr = sin(r);
    const Vec X{cp * cy, cp * sy, sp}, Y{sr * sp * cy - cr * sy, sr * sp * sy + cr * cy, -sr * cp}, Z{-(cr * sp * cy + sr * sy), cy * sr - cr * sp * sy, cr * cp};
    return X * lx + Y * ly + Z * lz;
}
static double kBankSign = 1;   // [Swallow] BankSign: -1 if it leans OUT of its turns in game
static Vec fwdOf(double yaw, double pitch) { return {cos(pitch) * cos(yaw), cos(pitch) * sin(yaw), sin(pitch)}; }
static void beastSolid(Live& L, bool on) {   // r5: it can be bumped into; off while the mouth is open (the prey goes in there)
    if (L.solid == on || !L.host.ok() || !fActorCol) return;
    L.solid = on;
    setFlag(L.host.r.o, fActorCol, on);
}
static void poseBeast(Live& L) {
    if (!L.host.ok()) return;
    L.gape = sealife::clamp(L.gape, 0, 1);
    // r6: the whole body turns about the jaw's hinge: the head tilt, a bank into the turn, and the tail beat -- a static mesh
    // has no bones, so the beat is the body swinging about its front third: the tail sweeps, the snout barely moves. The shark
    // beats side to side, the whale (a sperm whale's flukes) up and down; harder in turns.
    const Beast& b = *L.b;
    const bool shark = &b == &kShark;
    const bool segs = L.tail1.ok() && L.tail2.ok();
    const double vk = 0.6 + 0.4 * sealife::clamp(L.speed / b.cruise, 0, 1.6);
    const double amp = ((shark ? 0.075 : 0.08) * vk + fabs(L.yawRate) * 0.08) * (segs ? 0.25 : 1);   // with a bending tail the body barely rocks
    const double by = shark ? amp * sin(L.beat) : 0, bp = shark ? 0 : amp * sin(L.beat);
    const double P = L.pitch + L.tilt + bp, Y = L.yaw + by, R = L.roll;
    const Vec origin = L.head + rotated(P, Y, R, -b.hingeX * b.scale, 0, -b.hingeZ * b.scale);
    // r7 (the user: a creature that bumps a ship pushes it): moved as a kinematic body (no teleport), so the physics gives
    // what it touches its velocity; only its first placement is a teleport
    {
        alignas(16) unsigned char q[0x200] = {0};
        const double rot[3] = {P * 180 / sealife::PI, Y * 180 / sealife::PI, R * 180 / sealife::PI};
        memcpy(q, &origin, 24); memcpy(q + lf.mRot, rot, 24); q[lf.mTeleport] = L.placed ? 0 : 1;
        api->process_event(L.host.r.o, lf.moveTo, q);
        L.placed = true;
    }
    if (segs) {   // the tail: a wave running back (tail2 lags tail1), harder with speed and in turns; the shark bends into a turn
        const double a1 = (shark ? 10 : 7) * vk * sin(L.beat), a2 = (shark ? 20 : 16) * vk * sin(L.beat - 1.0);
        const double turn = shark ? sealife::clamp(-L.yawRate * 25, -18, 18) : 0;   // degrees: the rear lags the new heading
        const double t1 = a1 + turn * 0.4, t2 = a2 + turn * 0.6, r1 = t1 * sealife::PI / 180;
        const double dx = b.seg2X - b.seg1X, dz = b.seg2Z - b.seg1Z;
        if (shark) {   // side to side: yaw about each hinge
            relRot(L.tail1.r.o, 0, t1, 0);
            relLoc(L.tail2.r.o, b.seg1X + dx * cos(r1), dx * sin(r1), b.seg1Z + dz);
            relRot(L.tail2.r.o, 0, t1 + t2, 0);
        } else {       // the whale's flukes: up and down, pitch about each hinge
            relRot(L.tail1.r.o, t1, 0, 0);
            relLoc(L.tail2.r.o, b.seg1X + dx * cos(r1) - dz * sin(r1), 0, b.seg1Z + dx * sin(r1) + dz * cos(r1));
            relRot(L.tail2.r.o, t1 + t2, 0, 0);
        }
    }
    if (L.jaw.ok()) {
        relRot(L.jaw.r.o, kJawSign * L.b->open * L.gape, 0, 0);
        if (L.b->protrude) relLoc(L.jaw.r.o, L.b->hingeX + L.b->protrude * L.gape, 0, L.b->hingeZ - 0.7 * L.b->protrude * L.gape);
    }
}
// 26 Dec 2026: every mesh of the swallow, asked for from the start of the world (boats.cpp preload), so that neither a
// creature nor the gut ever loads with the game stopped
static std::vector<std::wstring> assets() {
    std::vector<std::wstring> v;
    auto add = [&](const std::wstring& p) { v.push_back(p.find(L'.') == std::wstring::npos ? assetPath(std::string(p.begin(), p.end())) : p); };
    for (const Beast* b : {&kWhale, &kShark}) {
        const std::wstring base(b->body), stem = base.substr(0, base.size() - 4);
        add(base); add(b->jaw);
        for (auto* s : {L"Front", L"Tail1", L"Tail2"}) add(stem + s);
    }
    for (auto& p : {kGutMesh, kSpotOff, kSpotOn, kExitMesh, std::wstring(L"/Game/DC/BoaterTown/SeaLife/Swallow/SM_SW_GutOuter")}) add(p);
    for (auto& p : kJunk) add(p);
    return v;
}
static bool makeBeast(Live& L, const Beast& b, const Vec& head, double yaw, double pitch) {
    uintptr_t host = spawnActorAt(lf.actorCls, head.x, head.y, head.z);
    if (!host) return false;
    L = Live{};
    L.host = lifeRef(host);
    L.b = &b;
    // r5: solid (simple hulls, SM_SW_*_Body/_Jaw UCX): bumped into, not swum through. r10 (21 Dec 2026, the user: no tail
    // or body animation visible): the body in three pieces (segments.py) where they ship -- the front with the head, two tail
    // pieces turned on their hinges by a travelling wave; the one-piece body is the fallback
    const std::wstring base(b.body), stem = base.substr(0, base.size() - 4);   // ".../SM_SW_<Name>_" + Body
    const bool segs = loadAsset(assetPath(std::string(stem.begin(), stem.end()) + "Tail2")) != 0;
    uintptr_t body = addMesh(host, segs ? stem + L"Front" : base, xf(0, 0, 0), true);
    if (segs && body) {
        if (uintptr_t t1 = addMesh(host, stem + L"Tail1", xf(b.seg1X, 0, b.seg1Z), true)) L.tail1 = lifeRef(t1);
        if (uintptr_t t2 = addMesh(host, stem + L"Tail2", xf(b.seg2X, 0, b.seg2Z), true)) L.tail2 = lifeRef(t2);
    }
    uintptr_t jaw = body ? addMesh(host, b.jaw, xf(b.hingeX, 0, b.hingeZ), true) : 0;
    if (!body || !jaw) { destroyActor(L.host.r); L.host = {}; return false; }
    L.jaw = lifeRef(jaw); L.body = lifeRef(body);
    L.solid = true;
    setScale(host, b.scale, b.scale, b.scale);
    L.head = head; L.yaw = yaw; L.pitch = pitch; L.speed = b.cruise;
    poseBeast(L);   // a spawned actor has no root: its first mesh sat at the world origin until moved
    return true;
}
static void dropBeast(Live& L) { if (L.host.ok()) destroyActor(L.host.r); L.host = {}; L.jaw = {}; L.tail1 = {}; L.tail2 = {}; L.body = {}; }
// the sea floor under a point, asked at most twice a second per caller (bed < -1e17: none found)
static double bedAt(const Vec& at, double& lastAt, double& last) {
    if (now_s - lastAt < 0.5 && now_s >= lastAt) return last;
    lastAt = now_s;
    double z;
    last = floorUnder(Vec{at.x, at.y, sea::base - 30}, 120000, z) ? z : -1e18;
    return last;
}
static void beatStep(Live& L) { const Beast& b = *L.b; L.beat += dt * 2 * sealife::PI * (0.25 + L.speed / ((b.tailX < -1000 ? 3000 : 700) * b.scale * 0.9)) * (&b == &kShark ? 1.0 : 0.7); }   // the tail beats with its speed
// one step of swimming (r6): the heading follows a wanted one through a turn RATE with momentum (it eases into and out of
// turns), it banks with its turn, the tail beats with its speed, and the bed and the surface steer it rather than clamp it
// (the old hard clamp onto a bed sampled every 0.5 s made it jump: the "teleports")
static void swimStep(Live& L, double wantYaw, double wantPitch, double speed, double turnK, double& bedT, double& bed) {
    const Beast& b = *L.b;
    const double fz = bedAt(L.head, bedT, bed);
    if (fz > -1e17) { L.bed = L.bedKnown ? L.bed + (fz - L.bed) * (1 - exp(-dt * 1.2)) : fz; L.bedKnown = true; }
    // r7 (the user: above the water, "head down, neck up"): the WHOLE body stays under the drawn surface (sea::surface, the
    // waves) -- head and tail each with their back's height + 80 cm. Near the surface it swims level; the old roof only
    // pushed the head down, so the nose went down and the 30 m body's tail rose out of the water.
    const double belly = (b.belly + 80) * b.scale, soft = 1200 * b.scale, rsoft = 400 * b.scale;
    const double back = (b.top - b.hingeZ + 80) * b.scale, headRoof = sea::surface(L.head.x, L.head.y, sea::base) - (L.breach ? 40 : back);
    const Vec tailP = bodyPoint(b, L.head, L.yaw, L.pitch, b.tailX, b.hingeZ);
    const double tailRoof = sea::surface(tailP.x, tailP.y, sea::base) - back;
    if (L.bedKnown && L.head.z < L.bed + belly + soft) wantPitch = (std::max)(wantPitch, 0.45 * (L.bed + belly + soft - L.head.z) / soft);
    const bool headNear = L.head.z > headRoof - rsoft, tailNear = tailP.z > tailRoof - rsoft;
    if (headNear) wantPitch = (std::min)(wantPitch, -0.3 * (L.head.z - headRoof + rsoft) / rsoft);
    if (tailNear) wantPitch = (std::max)(wantPitch, 0.3 * (tailP.z - tailRoof + rsoft) / rsoft);
    if (headNear && tailNear) wantPitch = 0;
    if (L.head.z > headRoof - 1500 * b.scale && !L.breach) wantPitch = sealife::clamp(wantPitch, -0.12, 0.12);   // near the top: about level
    const double maxR = b.turn * turnK, acc = b.turn * 1.4 * dt;
    const double dy = remainder(wantYaw - L.yaw, 2 * sealife::PI);
    L.yawRate += sealife::clamp(sealife::clamp(dy * 1.3, -maxR, maxR) - L.yawRate, -acc, acc);
    L.yaw += L.yawRate * dt;
    wantPitch = sealife::clamp(wantPitch, -0.5, 0.45);
    L.pitchRate += sealife::clamp(sealife::clamp((wantPitch - L.pitch) * 1.3, -maxR * 0.7, maxR * 0.7) - L.pitchRate, -acc, acc);
    L.pitch += L.pitchRate * dt;
    L.speed += sealife::clamp(speed - L.speed, -500 * dt, 700 * dt);
    const double bankMax = &b == &kShark ? 0.5 : 0.22;
    L.roll += (sealife::clamp(kBankSign * L.yawRate * L.speed * 6.5e-4, -bankMax, bankMax) - L.roll) * (1 - exp(-dt * 2.5));
    beatStep(L);
    L.head = L.head + fwdOf(L.yaw, L.pitch) * (L.speed * dt);
    // never through the bed or out of the water: eased back at most 4 m/s (continuous), never snapped
    if (L.bedKnown && L.head.z < L.bed + belly) L.head.z += (std::min)(L.bed + belly - L.head.z, 300 * dt);
    const Vec tailN = bodyPoint(b, L.head, L.yaw, L.pitch, b.tailX, b.hingeZ);
    const double over = (std::max)(L.head.z - headRoof, tailN.z - tailRoof);
    if (over > 0) L.head.z -= (std::min)(over, 400 * dt);
}

// ---- the gut ----
// gut-local cm, +X from the hangar (where you arrive) to the exit. Same as dc_work/sealife/swallow/export_beasts.py gut().
struct Spot { double x, y, z; int valve; uintptr_t off = 0, on = 0, light = 0; bool lit = false; };
static const double kExitX = 8350, kExitRoom = 7700;   // the exit room starts at 76.5 m (exitroom ellipsoid 81 m, radius 4.5)
struct Gut {
    LifeRef host, valve[2];
    Vec o{};                                // its origin in the world
    std::vector<Spot> spots;
    std::vector<std::pair<uintptr_t, float>> fill;   // the fill lights and their own level: they pulse with the tail
    uintptr_t lootLight = 0, exitLight = 0;
    bool open[2] = {false, false};
    double openAt[2] = {0, 0};
    double pushUntil = 0;
};
static Gut gut;
// MTCargo's fields, resolved once
static int oCgKey = -2, oCgWeight, oCgPick, oCgSim, oCgCarrier, oCgMover;
static uintptr_t fCgKeyRep, fCgWeightRep, fCgSimRep;
static bool cargoFields() {
    if (oCgKey == -2) {
        uintptr_t c = api->find_object("Class", "MTCargo", "/Script/MotorTown");
        oCgKey = c ? off(c, "Net_CargoKey") : -1; oCgWeight = c ? off(c, "Net_Weight") : -1; oCgPick = c ? off(c, "bCanPickup") : -1;
        oCgSim = c ? off(c, "Net_bEnableSimulation") : -1; oCgCarrier = c ? off(c, "Net_CarrierComponent") : -1; oCgMover = c ? off(c, "Net_MovementOwnerPC") : -1;
        fCgKeyRep = api->find_object("Function", "OnRep_CargoKey", "MTCargo"); fCgWeightRep = api->find_object("Function", "OnRep_Weight", "MTCargo");
        fCgSimRep = api->find_object("Function", "OnRep_EnableSimulation", "MTCargo");
    }
    return oCgKey >= 0;
}
static bool carried(uintptr_t o) {
    return cargoFields() && ((oCgCarrier >= 0 && get<uintptr_t>(o + oCgCarrier)) || (oCgMover >= 0 && get<uintptr_t>(o + oCgMover)));
}
static void lootDrop();
static void dropGut() {
    lootDrop();   // what you carry comes out with you
    if (gut.host.ok()) destroyActor(gut.host.r);
    for (auto& v : gut.valve) if (v.ok()) destroyActor(v.r);
    gut = Gut{};
}
static uintptr_t valveActor(const Vec& at) {
    uintptr_t a = spawnActorAt(lf.actorCls, at.x, at.y, at.z);
    if (!a) return 0;
    if (!addMesh(a, kValveMesh, xf(0, 0, 0), true)) { destroyActor(refOf(a)); return 0; }
    moveActor(a, sv(at), 0, 0);   // a spawned actor has no root: its first mesh sat at the world origin
    return a;
}
// the inside wall's radius of a tunnel at gut-local x (export_beasts.py tube(): ribs every 1.4 m)
static double wallR(double x) {
    const double rad = x < 4200 ? 120 : 110, k = (std::max)(0.0, sin(x / 100 * 2 * sealife::PI / 1.4));
    return rad * (1 - 0.12 * k * k * k);
}
// the stomach's floor: the ellipsoid (4200, 0, -100), radii 1000 x 700 x 450 (export_beasts.py)
static double stomachFloor(double x, double y) { return -100 - 450 * sqrt((std::max)(0.0, 1 - pow((x - 4200) / 1000, 2) - pow(y / 700, 2))); }
// how far under its origin a mesh's lowest point lies, at scale s (StaticMesh::GetBounds, mesh-local)
static double meshBottom(const std::wstring& path, double s) {
    static uintptr_t fB = findFn("GetBounds", "StaticMesh");
    uintptr_t m = loadAsset(path.find(L'.') == std::wstring::npos ? assetPath(std::string(path.begin(), path.end())) : path);
    if (!m || !fB) return 0;
    alignas(16) unsigned char q[0x60] = {0};
    api->process_event(m, fB, q);
    double o[3], e[3]; memcpy(o, q + off(fB, "ReturnValue"), 24); memcpy(e, q + off(fB, "ReturnValue") + 24, 24);
    return (o[2] - e[2]) * s;
}
// r8 (the user: a gut treasure had NO destination, and once put down it was gone): the seabed treasures get their delivery
// from the game's own spawner -- MTCargoSpawner with bSetTargetDeliveryPoint (on in MilitarySupplyBoxEmptySpawner_01's CDO)
// makes the cargo with a target point (Dasa Treasure Office demands every Treasure<Id> row), a sender and a delivery id,
// which is also what keeps a dropped one in the world like any delivery cargo. A raw-spawned BP_TR_ actor had a cargo key
// and nothing else. So each gut treasure is the SAME spawner as on the seabed (bp_registry TreasureSpawner), spawned at
// runtime with Configs[0].CargoKey = Treasure<Id>; its cargo is seated on the floor when it appears, and the spawner's
// cooldown is then set to forever (one treasure each). 22 Dec: the config is FMTCargoSpawnerCargoConfig {CargoKey,
// SpawnCooltimeSecondsMin, SpawnCooltimeSecondsMax}; the old fixed +4 / +20/+24 came from another struct and wrote garbage
// over the key, so the spawner made nothing ("made nothing in 8 s"). Offsets now from the struct at load, as fishing.hpp.
struct Loot { Ref spawner, cargo; std::wstring id; double x, y, yaw, at = 0; bool seated = false, warned = false; };
static std::vector<Loot> loots;
static const wchar_t* kLootSpawner = L"/Game/Objects/Mission/Delivery/CargoSpawner/MilitarySupplyBoxEmptySpawner_01.MilitarySupplyBoxEmptySpawner_01_C";
static int oSpCfg = -2, oSpCargo, oSpTarget, oCfgKey = -1, oCfgMin = -1, oCfgMax = -1;
static void lootCooldown(uintptr_t sp, float lo, float hi) {
    const uintptr_t d = get<uintptr_t>(sp + oSpCfg);
    if (d && get<int>(sp + oSpCfg + 8) > 0 && oCfgMin >= 0 && oCfgMax >= 0) { wr(d + oCfgMin, &lo, 4); wr(d + oCfgMax, &hi, 4); }
}
static bool lootAt(const std::wstring& id, double x, double y, double yaw) {
    static uintptr_t fBegin = findFn("BeginDeferredActorSpawnFromClass", "GameplayStatics"), fFinish = findFn("FinishSpawningActor", "GameplayStatics");
    const uintptr_t cls = loadClass(kLootSpawner);
    if (oSpCfg == -2) {
        oSpCfg = cls ? off(cls, "Configs") : -1; oSpCargo = cls ? off(cls, "Net_Cargo") : -1; oSpTarget = cls ? off(cls, "bSetTargetDeliveryPoint") : -1;
        if (uintptr_t st = api->find_object("ScriptStruct", "MTCargoSpawnerCargoConfig", "/Script/MotorTown")) {
            oCfgKey = off(st, "CargoKey"); oCfgMin = off(st, "SpawnCooltimeSecondsMin"); oCfgMax = off(st, "SpawnCooltimeSecondsMax"); }
        MT_LOG("swallow: cargo spawner config: Configs +%x, CargoKey +%d, cooltime +%d/+%d", oSpCfg, oCfgKey, oCfgMin, oCfgMax);
    }
    const std::string key = "Treasure" + std::string(id.begin(), id.end());
    const uint32_t ni = (uint32_t)api->name_index(key.c_str());
    if (!cls || oSpCfg < 0 || oSpCargo < 0 || oCfgKey < 0 || oCfgMin < 0 || oCfgMax < 0 || !fBegin || !fFinish || !ni) {
        MT_LOG("swallow: no treasure %s (spawner class %s, cargo row %s)", key.c_str(), cls ? "ok" : "MISSING", ni ? "ok" : "NOT in the name pool");
        return false;
    }
    const double fz = stomachFloor(x, y);
    const double h = yaw * sealife::PI / 360, xfm[12] = {0, 0, sin(h), cos(h), gut.o.x + x, gut.o.y + y, gut.o.z + fz + 40, 0, 1, 1, 1, 0};
    alignas(16) unsigned char p[0x100] = {0};
    memcpy(p + off(fBegin, "WorldContextObject"), &ctxVeh.o, 8); memcpy(p + off(fBegin, "ActorClass"), &cls, 8);
    memcpy(p + off(fBegin, "SpawnTransform"), xfm, sizeof xfm); p[off(fBegin, "CollisionHandlingOverride")] = 1;
    api->process_event(gameplayCDO, fBegin, p);
    const uintptr_t sp = get<uintptr_t>((uintptr_t)p + off(fBegin, "ReturnValue"));
    if (!sp) return false;
    // before BeginPlay: its own cargo row, delivered to a point (as the seabed's), spawned at once
    const uintptr_t d = get<uintptr_t>(sp + oSpCfg);
    if (d && get<int>(sp + oSpCfg + 8) > 0) {
        const uint32_t fn[2] = {ni, 0}; wr(d + oCfgKey, fn, 8);
        const int one = 1; wr(sp + oSpCfg + 8, &one, 4);   // only this entry
    } else MT_LOG("swallow: the treasure spawner came with no config entry -- it will make nothing");
    if (oSpTarget >= 0) { const uint8_t one = 1; wr(sp + oSpTarget, &one, 1); }
    lootCooldown(sp, 0.1f, 0.2f);
    alignas(16) unsigned char q[0x100] = {0};
    memcpy(q + off(fFinish, "Actor"), &sp, 8); memcpy(q + off(fFinish, "SpawnTransform"), xfm, sizeof xfm);
    api->process_event(gameplayCDO, fFinish, q);
    Loot l; l.spawner = refOf(sp); l.id = id; l.x = x; l.y = y; l.yaw = yaw; l.at = now_s;
    loots.push_back(l);
    MT_LOG("swallow: a treasure spawner for %s on the stomach floor", key.c_str());
    return true;
}
// each frame inside: a spawner's cargo, once it is there, is seated on the floor (by its own bounds) and the spawner made
// to never spawn again; logged with its destination, so a missing one shows
static void lootTick() {
    static uintptr_t fBounds = findFn("GetActorBounds", "Actor");
    for (auto& l : loots) {
        if (l.seated || !alive(l.spawner)) continue;
        const uintptr_t c = get<uintptr_t>(l.spawner.o + oSpCargo);
        if (!c) { if (!l.warned && now_s - l.at > 8) { l.warned = true; MT_LOG("swallow: the spawner for Treasure%ls made nothing in 8 s", l.id.c_str()); } continue; }
        l.cargo = refOf(c); l.seated = true;
        lootCooldown(l.spawner.o, 1e9f, 1e9f);   // one treasure each
        cargoFields();
        static int oDest = off(api->find_object("Class", "MTCargo", "/Script/MotorTown"), "Net_DestinationActor");
        static int oDel = off(api->find_object("Class", "MTCargo", "/Script/MotorTown"), "Net_DeliveryId");
        if (carried(c)) continue;
        const double fz = stomachFloor(l.x, l.y);
        double bottom = 0;
        if (fBounds) {
            alignas(16) unsigned char q[0x60] = {0};
            api->process_event(c, fBounds, q);
            double o[3], e[3]; memcpy(o, q + off(fBounds, "Origin"), 24); memcpy(e, q + off(fBounds, "BoxExtent"), 24);
            bottom = o[2] - e[2] - vec(c, fLoc).z;
        }
        if (oCgSim >= 0 && fCgSimRep && get<uint8_t>(c + oCgSim)) { const uint8_t z = 0; wr(c + oCgSim, &z, 1); api->process_event(c, fCgSimRep, nullptr); }
        moveActor(c, sv(Vec{gut.o.x + l.x, gut.o.y + l.y, gut.o.z + fz + 2 - bottom}), l.yaw * sealife::PI / 180, 0);
        const uintptr_t dst = oDest >= 0 ? get<uintptr_t>(c + oDest) : 0;
        MT_LOG("swallow: treasure Treasure%ls is there: destination %s, delivery id %d", l.id.c_str(), dst ? objName(classOf(dst)).c_str() : "NONE",
               oDel >= 0 ? get<int>(c + oDel) : -1);
    }
}
// the gut goes: an untouched treasure goes with it; one being carried is let go by its spawner first (so the spawner's end
// cannot take it along) and stays a normal delivery cargo
static void lootDrop() {
    for (auto& l : loots) {
        if (!alive(l.spawner)) continue;
        const uintptr_t c = get<uintptr_t>(l.spawner.o + oSpCargo);
        if (c && carried(c)) { const uintptr_t z = 0; wr(l.spawner.o + oSpCargo, &z, 8); MT_LOG("swallow: treasure Treasure%ls comes out with you", l.id.c_str()); }
        else if (c) destroyActor(refOf(c));
        destroyActor(l.spawner);
    }
    loots.clear();
}
static bool buildGut(const Vec& o) {
    dropGut();
    uintptr_t host = spawnActorAt(lf.actorCls, o.x, o.y, o.z);
    if (!host) return false;
    gut.host = lifeRef(host); gut.o = o;
    if (!addMesh(host, kGutMesh, xf(0, 0, 0), true)) { dropGut(); return false; }   // the root: the shell, with collision
    // r10 (the user): a second, dark closed shell 1.4 m outside the wall (segments.py), solid too: a player who glitches
    // through the wall sees darkness, never the sea, and cannot fall out
    addMesh(host, L"/Game/DC/BoaterTown/SeaLife/Swallow/SM_SW_GutOuter", xf(0, 0, 0), true);
    moveActor(host, sv(o), 0, 0);   // the root came in at the world origin (S3, 9 Dec: the gut was never where it was built)
    // r9 (21 Dec 2026, the user): no doors between the chambers -- open channels. The spots are the progression now: the
    // first group calms the gullet's current, the second opens the way out (the exit room counts only then)
    // the spots: three before the first valve, four before the second. r5 (the user: "odd balls inside"): they floated
    // 20-50 cm off the wall; now half sunk INTO it, a glowing blister, at 0.6 the size
    const double sp[7][4] = {{2400, 0, 1, 0}, {2600, 0.9, -0.45, 0}, {2800, -0.9, -0.45, 0},
                             {6700, 0, -1, 1}, {6850, 0.95, 0.35, 1}, {7000, -0.95, 0.35, 1}, {7150, 0, 1, 1}};
    const float dim[4] = {1.0f, 0.35f, 0.2f, 1}, warm[4] = {1.0f, 0.55f, 0.35f, 1}, cold[4] = {0.3f, 0.6f, 1.0f, 1};
    for (auto& s : sp) {
        const double n = sqrt(s[1] * s[1] + s[2] * s[2]), r = wallR(s[0]) - 4;
        Spot k{s[0], s[1] / n * r, s[2] / n * r, (int)s[3]};
        k.off = addMesh(host, kSpotOff, xf(k.x, k.y, k.z, 0, 0, 0.6), false);
        k.on = addMesh(host, kSpotOn, xf(k.x, k.y, k.z, 0, 0, 0.0001), false);
        k.light = addLight(host, k.x, k.y * 0.6, k.z * 0.6, 25.0f, 500, dim);
        gut.spots.push_back(k);
    }
    // fill light: the hangar, the gullet, the stomach, the intestine (dim red), the exit (blue, through the valve)
    const double fl[4][5] = {{0, 0, 150, 300, 1400}, {2000, 0, 0, 60, 900}, {4200, 0, 200, 400, 1600}, {6200, 0, 0, 60, 900}};
    for (auto& f : fl) if (uintptr_t l = addLight(host, f[0], f[1], f[2], (float)f[3], (float)f[4], f[0] == 4200 || f[0] == 0 ? warm : dim)) gut.fill.push_back({l, (float)f[3]});
    gut.exitLight = addLight(host, 8300, 0, 0, 500.0f, 900, cold);
    addMesh(host, kExitMesh, xf(kExitX + 120, 0, 0), false);
    // the stomach: junk on its floor, each by its own lowest point (r5: they hung or sank by their pivots)
    struct J { double x, y, yaw, pitch; } js[] = {{3700, -250, 30, 4}, {4000, 300, 110, -3}, {4350, -150, 200, 6},
                                                  {4700, 250, 300, 0}, {3900, 50, 75, 8}, {4550, -350, 160, -6},
                                                  {4250, 420, 20, 3}, {4850, -50, 250, 0}};
    for (size_t i = 0; i < kJunk.size() && i < sizeof js / sizeof js[0]; i++)
        addMesh(host, kJunk[i], xf(js[i].x, js[i].y, stomachFloor(js[i].x, js[i].y) + 3 - meshBottom(kJunk[i], 1), js[i].pitch, js[i].yaw), true);
    // the treasure: real cargo, there from the start, picked up by hand (server only: a cargo is replicated)
    if (isServer() && !kTreasures.empty()) {
        sealife::Rng rng(sealife::mix((uint64_t)(o.x * 7 + o.y * 13), (uint64_t)(now_s * 10)));
        std::vector<std::wstring> pool = kTreasures;
        const double tp[4][3] = {{4500, 160, 35}, {4150, -260, 300}, {4720, -120, 120}, {3950, 200, 210}};
        for (int i = 0; i < kTreasureCount && i < 4 && !pool.empty(); i++) {
            const size_t k = (size_t)(rng.u() * pool.size()) % pool.size();
            lootAt(pool[k], tp[i][0], tp[i][1], tp[i][2]);
            pool.erase(pool.begin() + k);
        }
    }
    if (!loots.empty()) gut.lootLight = addLight(host, 4350, 0, stomachFloor(4350, 0) + 180, 180.0f, 600, warm);
    MT_LOG("swallow: the gut at %.0f %.0f %.0f: %zu spots, %zu junk, %zu treasure, valves %d %d", o.x, o.y, o.z, gut.spots.size(),
           (std::min)(kJunk.size(), (size_t)8), loots.size(), gut.valve[0].ok(), gut.valve[1].ok());
    return true;
}
// r5 (the user: chambers "open like a door and pop in"): a valve irises open over 1.2 s instead of vanishing
static void openValve(int i) {
    if (gut.open[i]) return;
    gut.open[i] = true; gut.openAt[i] = gut.valve[i].ok() ? now_s : 0;   // r9: no valve actor, nothing to animate
    if (gut.valve[i].ok()) setFlag(gut.valve[i].r.o, fActorCol, false);
    MT_LOG("swallow: spot group %d done%s", i + 1, i == 1 ? " -- the way out is open" : "");
}
static void valvesTick() {
    for (int i = 0; i < 2; i++) {
        if (!gut.open[i] || !gut.valve[i].ok() || !gut.openAt[i]) continue;
        const double k = sealife::clamp((now_s - gut.openAt[i]) / 1.2, 0, 1), s = 1 - k * k * (3 - 2 * k);
        setScale(gut.valve[i].r.o, 1, (std::max)(0.03, s), (std::max)(0.03, s));
        if (k >= 1) { setFlag(gut.valve[i].r.o, lf.hidden, true); gut.openAt[i] = 0; }
    }
}
static void lightSpot(Spot& k, bool on) {
    k.lit = on;
    if (k.on) setCompScale(k.on, on ? 0.6 : 0.0001, on ? 0.6 : 0.0001, on ? 0.6 : 0.0001);
    if (k.off) setCompScale(k.off, on ? 0.0001 : 0.6, on ? 0.0001 : 0.6, on ? 0.0001 : 0.6);
    lightLevel(k.light, on ? 300.0f : 25.0f);
}

// r5 (the user: "a gut space that feels moving"): the swimmer's own view, kept off the walls -- a wider capsule and a
// shorter, colliding camera boom while inside (the walls showed through when the camera got within the near plane)
struct ArmWas { Ref arm; float len, probe; uint8_t test; };
static std::vector<ArmWas> armsWas;
static Ref capWasOf; static float capWasR, capWasH;
static void viewInGut(bool on) {
    static uintptr_t cArm = api->find_object("Class", "SpringArmComponent", "/Script/Engine"), fCapSet = findFn("SetCapsuleSize", "CapsuleComponent");
    static int oLen = cArm ? off(cArm, "TargetArmLength") : -1, oProbe = cArm ? off(cArm, "ProbeSize") : -1, oTest = cArm ? off(cArm, "bDoCollisionTest") : -1;
    auto capSet = [](uintptr_t cap, float r, float h) {
        alignas(16) unsigned char q[0x20] = {0};
        memcpy(q + off(fCapSet, "InRadius"), &r, 4); memcpy(q + off(fCapSet, "InHalfHeight"), &h, 4); q[off(fCapSet, "bUpdateOverlaps")] = 1;
        api->process_event(cap, fCapSet, q);
    };
    if (!on) {
        for (auto& a : armsWas) if (alive(a.arm)) { wr(a.arm.o + oLen, &a.len, 4); wr(a.arm.o + oProbe, &a.probe, 4); wr(a.arm.o + oTest, &a.test, 1); }
        armsWas.clear();
        if (alive(capWasOf) && fCapSet) capSet(capWasOf.o, capWasR, capWasH);
        capWasOf = {};
        return;
    }
    const uintptr_t p = pawn();
    if (!p || api->is_a(classOf(p), cVeh)) return;
    if (cArm && oLen >= 0 && oProbe >= 0 && oTest >= 0 && fCompsByClass && armsWas.empty()) {
        CompsParm q = {cArm, 0, 0, 0};
        api->process_event(p, fCompsByClass, &q);
        for (int i = 0; q.data && i < q.num && i < 4; i++) {
            const uintptr_t c = get<uintptr_t>(q.data + 8ull * i);
            if (!c) continue;
            ArmWas a{refOf(c), get<float>(c + oLen), get<float>(c + oProbe), get<uint8_t>(c + oTest)};
            armsWas.push_back(a);
            const float len = (std::min)(a.len, 230.0f), probe = (std::max)(a.probe, 24.0f); const uint8_t t = a.test | 1;
            wr(c + oLen, &len, 4); wr(c + oProbe, &probe, 4); wr(c + oTest, &t, 1);
        }
    }
    float r, h;
    const uintptr_t cap = (oCapComp >= 0 && api->is_a(classOf(p), cChar)) ? get<uintptr_t>(p + oCapComp) : 0;
    if (cap && fCapSet && !alive(capWasOf) && capsule(p, r, h)) {
        capWasOf = refOf(cap); capWasR = r; capWasH = h;
        capSet(cap, (std::max)(r, 46.0f), (std::max)(h, 55.0f));
    }
}

// ---- the sequence ----
// r7 (20 Dec 2026): every creature is its own HUNTER (state, prey, circling, bed), so several Leviathans and sharks can be
// about at once (test keys pressed again, natural ones). The player's swallow is ONE sequence (`phase`, one gut): the
// first hunter that takes the player runs it; the others lose their prey while the player is inside and swim off.
//   hunt   out of sight behind the camera, it circles a point beside the prey (weaving in depth) until it commits, then
//          goes in; within openAt the head goes back and the jaw drops; a miss swims out and comes round again
//   pull   the prey slides into the mouth (0.35 s); only one hunter at a time, and only with no swallow running
//   close  the jaw shuts while it swims on (phase CLOSE fades out and takes the player into the gut)
//   leave  toward the open water, deep and fast; removed only once far out of sight
// While the player is inside, the swallower keeps swimming (`carry`); the player comes out behind its tail.
enum Phase { IDLE, CLOSE, DOWN, INSIDE, UP, AWAY };
static Phase phase = IDLE;
static double phaseAt, coolUntil, escapeSince;
static double kWhaleMinDepth = 2500, kSharkMinDepth = 0;   // [Swallow] WhaleMinDepth / SharkMinDepth (m): the natural trigger's; test keys ignore them
static bool probeHold;   // the probe's stand-in for holding Ctrl+Space
// probe shots of a moment: the swallow and the world held still (time dilation 0.02) while the screenshot is taken
static bool probeFrozen;
static std::string snapPull, snapAway;   // SNAP pull|away <tag>: freeze + "SHOT <tag>" mid-pull / with the creature leaving
static void freezeWorld(bool on) {
    static uintptr_t gs = api->find_object("GameplayStatics", "Default__GameplayStatics", "/Script/Engine"), fDil = findFn("SetGlobalTimeDilation", "GameplayStatics");
    const uintptr_t c = pc();
    probeFrozen = on;
    if (!gs || !fDil || !c) return;
    alignas(16) unsigned char q[0x20] = {0};
    const float d = on ? 0.02f : 1.f;
    memcpy(q + off(fDil, "WorldContextObject"), &c, 8); memcpy(q + off(fDil, "TimeDilation"), &d, 4);
    api->process_event(gs, fDil, q);
}
static void snap(std::string& tag) { freezeWorld(true); MT_LOG("SHOT %s", tag.c_str()); tag.clear(); }
static Ref sub;                 // the swallowed sub, if it was one
static Vec back{};              // where the player comes out: behind the creature's tail
static Vec target{};
static bool forced, wasSub, swallowed, wasInside, leftAway, escapeNow;   // r10: left some other way / escape key now
static double intestineSince; static bool noFadeIn;
static int reWay; static bool seatedLogged;   // the re-entry: which seat way comes next, and whether it worked
static const Beast* ate;      // the one that swallowed: the same one leaves
static Vec carryHead{}; static double carryYaw, carryPitch, carryGone, carryTurn;   // the creature while you are inside
static std::vector<uint64_t> shoalsHidden;    // the sea-life copies of the creatures we took over, kept hidden
static void say(const char* what) { MT_LOG("swallow: %s", what); }
static std::wstring statePath() { return gameDir() + L"plugins\\swallow_state.txt"; }
static void saveState() {
    FILE* f = nullptr;
    if (_wfopen_s(&f, statePath().c_str(), L"w") || !f) return;
    fprintf(f, "%.0f %.0f %.0f\n", back.x, back.y, back.z);
    fclose(f);
}
static void clearState() { DeleteFileW(statePath().c_str()); }
static void go(Phase p) { phase = p; phaseAt = now_s; }
static bool inGut() { return phase == INSIDE; }   // lit by its own lights: the depth darkness stays off
// 0.7.21: the gut is air for the game's water test (boats.cpp hookUnderwater): 150 m round its origin while you are in it
static bool gutHolds(double x, double y, double z) {
    if (phase != DOWN && phase != INSIDE && phase != UP) return false;
    const double dx = x - gut.o.x, dy = y - gut.o.y, dz = z - gut.o.z;
    return dx * dx + dy * dy + dz * dz < 15000.0 * 15000.0;
}

enum HState { HUNT, PULL, SHUT, LEAVE, CARRY };   // CARRY: somebody is inside and somebody else can see it
struct Hunter {
    Live L;
    HState st = HUNT;
    uint64_t id = 0;
    double t0 = 0, stAt = 0, commitAt = 0, circleDir = 1, weave = 0, pullAt = 0, leaveYaw = 0, carried = 0, logAt = 0, bedT = -1, bedZ = 0;
    bool committed = false, waitSaid = false, forced = false, wasSub = false, leavePicked = false, dead = false, opened = false;
    Ref sub; Vec target{}, pullFrom{};
    Ref rpc, prey;   // 22 Dec: a client's player (its controller on the host) and its diver; rpc empty = this machine's player
};
static std::vector<Hunter> hunters;
static uint64_t hunterIds, swallowerId;
static const int kMaxHunters = 6;
static Hunter* hunterById(uint64_t id) { for (auto& h : hunters) if (h.id == id && !h.dead) return &h; return nullptr; }
static const char* hName(const Hunter& h) { return h.L.b == &kShark ? "shark" : "Leviathan"; }
static void hState(Hunter& h, HState st, const char* why) {
    h.st = st; h.stAt = now_s;
    MT_LOG("swallow: %s #%llu -> %s (%s)", hName(h), (unsigned long long)h.id, st == HUNT ? "hunt" : st == PULL ? "pull" : st == SHUT ? "shut" : st == CARRY ? "carry" : "leave", why);
}
// a guest's copies of the host's creatures
struct RBeast { Live L; bsync::Pose net, shown; double at = 0; };
static std::map<uint64_t, RBeast> rbeasts;
static Live* liveOf(uint64_t id) {   // the creature, on the host or as a guest draws it
    if (Hunter* h = hunterById(id)) return &h->L;
    const auto it = rbeasts.find(id);
    return it != rbeasts.end() && it->second.L.host.ok() ? &it->second.L : nullptr;
}
static uint64_t carrier;      // the creature we are inside of, while it swims about in sight of others (0: none, it was taken away)
static bool passenger;        // we sat in the swallowed submarine without driving it
static Vec gutAt{}, gutGiven{}; static bool gutIsGiven;   // where the shared gut lies (host) / where the host says it lies (guest)
static bool aboard(uintptr_t v, uintptr_t p) {   // drives it or sits in it
    if (!v || !p || !seatInit()) return false;
    if (v == p) return true;
    const uintptr_t d = get<uintptr_t>(v + oSeats); const int n = get<int>(v + oSeats + 8);
    for (int i = 0; i < n && i < 64; i++) { const uintptr_t k = get<uintptr_t>(d + 8 * i); if (k && oSeatChar >= 0 && get<uintptr_t>(k + oSeatChar) == p) return true; }
    return false;
}
static bool inASub(uintptr_t p) { for (const Ref& v : listed) if (alive(v) && v.o != p && isSub(v.o) && aboard(v.o, p)) return true; return false; }
static uintptr_t preyOf(const Hunter& h) {
    if (h.wasSub) return alive(h.sub) ? h.sub.o : 0;
    if (h.rpc.o) return alive(h.rpc) && alive(h.prey) && pawnOf(h.rpc.o) == h.prey.o ? h.prey.o : 0;   // a client's diver, while still its pawn
    return pawn();
}

// a new hunter at its head point, heading yaw/pitch, going for what it swallows (prey 0: none, it only leaves)
static Hunter* addHunter(const Beast& b, const Vec& head, double yaw, double pitch, const Vec& tgt, bool isSubTarget, uintptr_t subActor, bool forcedOne) {
    if (!fns() || hunters.size() >= (size_t)kMaxHunters) return nullptr;
    Hunter h;
    if (!makeBeast(h.L, b, head, yaw, pitch)) { say("the creature's meshes are not there -- no swallow"); return nullptr; }
    h.id = ++hunterIds; h.t0 = h.stAt = now_s; h.target = tgt; h.wasSub = isSubTarget; h.sub = subActor ? refOf(subActor) : Ref{}; h.forced = forcedOne;
    sealife::Rng rng(sealife::mix((uint64_t)(head.x + head.y), (uint64_t)(now_s * 1000) + h.id));
    h.commitAt = (&b == &kShark ? 6 : 1.5) + rng.u() * (&b == &kShark ? 8 : 2);   // seconds of circling before it goes in (polish: the whale 1.5-3.5 s)
    h.circleDir = rng.u() < 0.5 ? -1 : 1; h.weave = rng.u() * 6.28;
    hunters.push_back(h);
    MT_LOG("swallow: %ls #%llu comes for the %s at %.0f %.0f %.0f from %.0f m (%s; %zu creature(s) about)", b.name, (unsigned long long)h.id,
           isSubTarget ? "submarine" : "diver", tgt.x, tgt.y, tgt.z, sqrt(dist2(head, tgt) + (head.z - tgt.z) * (head.z - tgt.z)) / 100,
           forcedOne ? "test key: no depth rule" : "natural", hunters.size());
    return &hunters.back();
}
// forced (a test key, the probe): out of sight behind the camera, below, heading across so it comes round on a curve.
// look = the prey's view yaw; rpc = a client's controller (on the host) when the prey is that client's
static Hunter* forceAt(uintptr_t p, bool whale, double look, uintptr_t rpc) {
    const bool inSub = isSub(p);
    const Vec at = vec(p, fLoc);
    const Beast& b = whale ? kWhale : kShark;
    const double side = fmod(now_s, 2.0) < 1 ? 1 : -1;
    const double from = look + side * 2.2;   // ~125 deg off the view: behind and to one side
    Vec head{at.x + cos(from) * b.start, at.y + sin(from) * b.start, at.z - b.below};
    double bz;
    if (floorUnder(Vec{head.x, head.y, sea::base - 30}, 120000, bz)) head.z = (std::max)(head.z, bz + (b.belly + 200) * b.scale);
    head.z = (std::min)(head.z, sea::base - 600 * b.scale);
    const double toward = atan2(at.y - head.y, at.x - head.x);
    Hunter* h = addHunter(b, head, toward - side * 1.1, 0, at, inSub, inSub ? p : 0, true);   // 63 deg off the line to you: an arc in
    if (h && rpc) { h->rpc = refOf(rpc); h->prey = refOf(p); }
    return h;
}
static bool force(bool whale) {
    if (!fns() || phase != IDLE) return false;
    uintptr_t p = pawn();
    if (!p) return false;
    const LifeEye e = eyeNow(vec(p, fLoc));
    forced = true;
    return forceAt(p, whale, atan2(e.fwd.y, e.fwd.x), 0) != nullptr;
}

// ---- 22 Dec 2026: the other players (on the host) ----
struct Remote { Ref pc, pawn, sub; Vec at{}; double since = 0; bool inside = false, forced = false; uint64_t by = 0; };   // by: the creature it is inside of
static std::vector<Remote> remotes;                     // clients' players in their own gut right now
static std::unordered_map<uintptr_t, double> remoteCool; // controller -> no natural swallow before
static std::vector<Vec> remoteAt;                       // the clients' pawns, refreshed 4x a second (who watches a leaving creature)
static Remote* remoteOf(uintptr_t c) { for (auto& r : remotes) if (r.pc.o == c) return &r; return nullptr; }
static std::vector<uintptr_t> remotePCs() {
    std::vector<uintptr_t> v;
    const uintptr_t me = pc();
    for (int i = 0; i < 64 && alive(ctxVeh); i++) {   // on a server GetPlayerController(i) walks every player's controller
        struct { uintptr_t ctx; int i; uintptr_t ret; } p = {ctxVeh.o, i, 0};
        api->process_event(gameplayCDO, fGetPC, &p);
        if (!p.ret) break;
        if (p.ret != me) v.push_back(p.ret);
    }
    return v;
}
static void remoteHide(const Remote& r, bool on) {
    for (const Ref* a : {&r.pawn, &r.sub}) if (alive(*a)) setFlag(a->o, lf.hidden, on);   // bHidden replicates: for every player
    if (!on && alive(r.pc)) if (const uintptr_t p = pawnOf(r.pc.o)) setFlag(p, lf.hidden, false);
}
static Vec gutOrigin(const Vec& at) {
    Vec o = at;
    double bed = 0;
    if (floorUnder(Vec{at.x, at.y, sea::base - 30}, 120000, bed)) o.z = (std::min)(sea::base - kGutDepth, bed - 8000);
    else o.z = sea::base - kGutDepth;
    o.z = (std::max)(o.z, sea::base - 110000);   // inside the ocean's underwater box (1.2 km)
    return o;
}
static Vec gutFor(const Vec& at) {   // the host: whoever is inside at the same time shares one place (within 1 km), so they meet there
    const bool used = !remotes.empty() || phase == DOWN || phase == INSIDE || phase == UP;
    if (!used || dist2(gutAt, at) > 100000.0 * 100000.0) gutAt = gutOrigin(at);
    return gutAt;
}
// by: the creature (0: its own gut key, it is in its gut already); pass: it only sat in the submarine
static void remoteStart(uintptr_t c, uintptr_t p, bool pass, bool forcedOne, const char* why, const Hunter* by) {
    Remote r;
    r.pc = refOf(c); r.since = now_s; r.forced = forcedOne; r.by = by ? by->id : 0;
    if (!pass && isSub(p)) r.sub = refOf(p); else r.pawn = refOf(p);
    r.at = vec(p, fLoc);
    if (by) {
        const Vec g = gutFor(r.at);
        bnet.down({r.pc.o, r.pc.idx}, "E " + std::to_string(by->id) + " " + (by->L.b == &kShark ? "1" : "0") + (pass ? " 1 " : " 0 ") +
                  std::to_string(llround(g.x)) + " " + std::to_string(llround(g.y)) + " " + std::to_string(llround(g.z)));
    }
    remoteHide(r, true);
    remotes.push_back(r);
    MT_LOG("swallow: a guest (%s%s) goes into its gut: %s, hidden for everyone at %.0f %.0f %.0f", objName(classOf(p)).c_str(), pass ? ", a passenger" : "", why, r.at.x, r.at.y, r.at.z);
}
static void remoteFree(size_t i, const char* why) {
    Remote& r = remotes[i];
    remoteHide(r, false);
    remoteCool[r.pc.o] = now_s + (r.forced ? 5 : kCooldown);
    MT_LOG("swallow: a client's player is out (%s) after %.0f s -- shown again", why, now_s - r.since);
    remotes.erase(remotes.begin() + i);
}
// each frame on the host: a client in its gut keeps its rental; it is shown again when it says so, when its pawn is back
// where it went in after being away (the gut lies 500 m down), when it never went (no plugin there?), or after the timeout
static void remotesTick() {
    for (size_t i = 0; i < remotes.size();) {
        Remote& r = remotes[i];
        const char* why = nullptr;
        if (!alive(r.pc)) why = "the player left";
        else {
            if (alive(r.sub)) holdRental(r.sub.o);
            if (const uintptr_t p = pawnOf(r.pc.o)) {
                const Vec a = vec(p, fLoc);
                const double d2 = dist2(a, r.at) + (a.z - r.at.z) * (a.z - r.at.z);
                if (d2 > 15000.0 * 15000.0) { if (!r.inside) setFlag(p, lf.hidden, false); r.inside = true; }   // in the gut: whoever is in there too sees it
                else if (r.inside && d2 < 10000.0 * 10000.0) why = "back where it was swallowed";
            }
            if (!why && !r.inside && now_s - r.since > 20) why = "it never went into a gut -- no swallow plugin on that client?";
            if (!why && now_s - r.since > kTimeout + 120) why = "timeout";
        }
        if (why) remoteFree(i, why); else i++;
    }
}
static Remote* remoteBusy(const Hunter& h) { return h.rpc.o ? remoteOf(h.rpc.o) : nullptr; }
// somebody rides in this creature: us, or a guest
static bool ridden(uint64_t id) {
    if ((phase == CLOSE || phase == DOWN || phase == INSIDE || phase == UP) && swallowerId == id) return true;
    for (auto& r : remotes) if (r.by == id) return true;
    return false;
}
// the others in a swallowed submarine go in with its driver
static void takePassengers(const Hunter& h) {
    if (!h.wasSub || !alive(h.sub)) return;
    for (uintptr_t c : remotePCs()) if (const uintptr_t p = pawnOf(c); p && p != h.sub.o && !remoteOf(c) && aboard(h.sub.o, p)) remoteStart(c, p, true, h.forced, "in the swallowed submarine", &h);
    const uintptr_t me = pawn();
    if (me && me != h.sub.o && phase == IDLE && aboard(h.sub.o, me)) {
        ate = h.L.b; wasSub = false; passenger = true; sub = {}; target = vec(h.sub.o, fLoc); forced = h.forced; wasInside = swallowed = false; swallowerId = h.id;
        MT_LOG("swallow: we sat in the submarine that was swallowed");
        go(CLOSE);
    }
}
// a guest is taken: hidden at once (the host cannot move a guest's pawn: its movement is the guest's)
static void remoteTaken(Hunter& h) {
    const uintptr_t q = preyOf(h);
    if (!q || !alive(h.rpc)) return;
    remoteStart(h.rpc.o, q, false, h.forced, h.L.b == &kShark ? "the shark took it" : "the Leviathan took it", &h);
    takePassengers(h);
}
// a guest's words: "T <L|K|G>" its test keys, "O [x y z yaw]" out of the gut, with its submarine's new place
static void onGuest(btnet::Obj pcObj, const std::vector<std::string>& w) {
    const uintptr_t c = pcObj.o;
    if (!fns() || !isServer()) return;
    if (w[0] == "O") {
        int64_t n[4] = {0, 0, 0, 0};
        const bool place = w.size() == 5 && btnet::num(w[1], -bsync::kFar, bsync::kFar, n) && btnet::num(w[2], -bsync::kFar, bsync::kFar, n + 1) && btnet::num(w[3], -bsync::kFar, bsync::kFar, n + 2) && btnet::num(w[4], -400, 400, n + 3);
        for (size_t i = 0; i < remotes.size(); i++) if (remotes[i].pc.o == c) {
            const Vec at{(double)n[0], (double)n[1], (double)n[2]};
            if (place && alive(remotes[i].sub) && dist2(at, remotes[i].at) < 300000.0 * 300000.0 && at.z < sea::base + 1000 && at.z > sea::base - 120000)
                moveActor(remotes[i].sub.o, sv(at), n[3] * sealife::PI / 180, 0);   // only its own swallowed submarine, within 3 km of where that happened
            remoteFree(i, "it says so"); break;
        }
        return;
    }
    if (w[0] != "T" || w.size() != 2 || (w[1] != "L" && w[1] != "K" && w[1] != "G")) return;
    if (!kTestKeys) { MT_LOG("swallow: a guest's test key refused -- they are off here"); return; }
    const std::string what = w[1];
    const uintptr_t p = pawnOf(c);
    const bool inSub = p && isSub(p), veh = p && api->is_a(classOf(p), cVeh);
    const bool wet = p && !veh && !inASub(p) && vec(p, fLoc).z < sea::surface(vec(p, fLoc).x, vec(p, fLoc).y, sea::base) - 50;   // a diver, as near as the host can tell
    const char* no = !p ? "no pawn" : remoteOf(c) ? "in its gut already" : (what != "G" && hunters.size() >= (size_t)kMaxHunters) ? "six creatures are about already"
                   : (veh && !inSub) ? "in a vehicle that is not a submarine" : (what == "L" && !inSub && !wet) ? "neither in a submarine nor in the water"
                   : (what == "K" && !wet) ? "not in the water" : nullptr;
    if (no) { MT_LOG("swallow: a client's test key %s: refused -- %s", what.c_str(), no); return; }
    if (what == "G") { remoteStart(c, p, false, true, "its gut key", nullptr); return; }
    static uintptr_t fCtlRot = findFn("GetControlRotation", "Controller");
    double rot[3] = {0, 0, 0};
    if (fCtlRot) api->process_event(c, fCtlRot, rot);
    MT_LOG("swallow: a client's test key %s: %s", what.c_str(), forceAt(p, what == "L", rot[1] * sealife::PI / 180, c) ? "started" : "FAILED");
}
// the gut, entered: black screen, out of the sub, into the shell
static void enterGut() {
    const Vec o = gutIsGiven ? gutGiven : isServer() ? gutFor(back) : gutOrigin(back);
    if (!buildGut(o)) { say("the gut could not be built -- straight back out"); go(UP); return; }
    saveState();
    SwimGutMode(1);
    tpChar(o + Vec{-300, 0, 100});
    escapeSince = 0; carryGone = 0; carryTurn = 0; wasInside = true;
    go(INSIDE);
}
static void leaveGut() {
    SwimGutMode(0);
    viewInGut(false);
    dropGut();
    // out behind its tail, wherever it swam to (or where you went in, with no creature to follow)
    const Beast& b = ate ? *ate : wasSub ? kWhale : kShark;
    if (swallowed) back = bodyPoint(b, carryHead, carryYaw, carryPitch, b.tailX - (wasSub ? 900 : 350) / b.scale, b.hingeZ);
    if (swallowed && wasSub && alive(sub)) {
        const Vec sp = back + Vec{-sin(carryYaw) * 500, cos(carryYaw) * 500, 0};
        moveActor(sub.o, sv(sp), carryYaw, 0);   // the sub comes out with you (it was hidden at the swallow point)
        back = sp + Vec{0, 0, 200};
    }
    // always out in open water: under the surface, over the bed (never inside the creature: behind its tail)
    double bz;
    back.z = (std::min)(back.z, sea::surface(back.x, back.y, sea::base) - 300);
    if (floorUnder(Vec{back.x, back.y, sea::base - 30}, 120000, bz)) back.z = (std::max)(back.z, bz + 300);
    if (!leftAway) tpChar(back);
    else MT_LOG("swallow: left where you are");
    if (remoteMode) {   // the host shows us again, and puts our submarine where it came out
        const Vec sp = wasSub && alive(sub) ? vec(sub.o, fLoc) : back;
        ask(swallowed && wasSub && alive(sub) ? "O " + std::to_string(llround(sp.x)) + " " + std::to_string(llround(sp.y)) + " " + std::to_string(llround(sp.z)) + " " +
            std::to_string(llround(remainder(carryYaw, 2 * sealife::PI) * 180 / sealife::PI)) : std::string("O"));
    }
    noFadeIn = leftAway; leftAway = false; intestineSince = 0;
    go(AWAY);
}
// INSIDE: the creature swims on with you in it; the swallow's own heading, depth only where the water is deep
static void carryTick(double t) {
    const Beast& b = ate ? *ate : kWhale;
    if (carrier) {   // it swims by itself, in sight of the others: we go where it goes
        if (const Live* L = liveOf(carrier)) { carryGone += L->speed * dt; carryHead = L->head; carryYaw = L->yaw; carryPitch = L->pitch; carryTurn = L->yawRate; }
        return;
    }
    if (!swallowed || kCarry <= 0) return;
    static double cbT = -1, cbZ;
    const double speed = b.cruise * 0.5;   // r10: it slows down with you inside
    const Vec next = carryHead + fwdOf(carryYaw, carryPitch) * (speed * dt);
    const double floorZ = bedAt(next, cbT, cbZ);
    // no bed found = not known (beyond what is streamed, or under land): treated as shallow, it turns rather than go there
    const bool shallow = floorZ < -1e17 || floorZ > next.z - (b.belly + 500) * b.scale;
    if (carryGone > kCarry || shallow) carryTurn = 0.35;           // far enough, or the bed comes up: it turns away
    else carryTurn *= exp(-dt * 0.5);
    carryYaw += (carryTurn + 0.04 * sin(t * 0.21)) * dt;
    carryPitch += (sealife::clamp(-0.12 + (shallow ? 0.25 : 0), -0.3, 0.2) - carryPitch) * (1 - exp(-dt * 0.4));   // deeper, gently
    if (!shallow) { carryGone += speed * dt; carryHead = next; }
    if (floorZ > -1e17) carryHead.z = (std::max)(carryHead.z, floorZ + (b.belly + 80) * b.scale);
    carryHead.z = (std::min)(carryHead.z, sea::base - 600 * b.scale);
}

// the way to the open sea: of eight headings, the one whose bed 300 m out lies deepest (land or nothing streamed: never),
// leaning away from the player so it swims off rather than past
static double openWater(const Vec& from, const Vec& player) {
    double best = -1e18, yaw = 0;
    const double away = atan2(from.y - player.y, from.x - player.x);
    for (int i = 0; i < 8; i++) {
        const double a = away + i * sealife::PI / 4;
        const Vec at{from.x + cos(a) * 30000, from.y + sin(a) * 30000, 0};
        double z;
        if (!floorUnder(Vec{at.x, at.y, sea::base - 30}, 120000, z) || z > sea::base - 1500) continue;
        const double score = (sea::base - z) + 2000 * cos(a - away);
        if (score > best) { best = score; yaw = a; }
    }
    if (best < -1e17) yaw = away;
    MT_LOG("swallow: it leaves toward %.0f deg (%s)", yaw * 180 / sealife::PI, best < -1e17 ? "no open water found: away from you" : "the open water");
    return yaw;
}
static void gapeTo(Live& L, double want, double rate) {
    L.gape += sealife::clamp(want - L.gape, -rate * dt, rate * dt);
    L.tilt = L.gape * L.b->tilt * sealife::PI / 180;
}

// one creature, one frame
static void huntTick(Hunter& h) {
    Live& L = h.L;
    if (!L.host.ok()) { h.dead = true; return; }
    const Beast& b = *L.b;
    const bool shark = &b == &kShark;
    const double ht = now_s - h.stAt;
    const uintptr_t me = pawn();
    // the player is being swallowed (by another one) or is inside: a hunter after the player has lost its prey
    if ((h.st == HUNT || h.st == PULL) && (h.rpc.o ? remoteBusy(h) != nullptr : phase != IDLE && (!h.wasSub || (h.wasSub && sub.o == h.sub.o)))) hState(h, LEAVE, "its prey is in another's gut");
    switch (h.st) {
    case HUNT: {
        const uintptr_t q = preyOf(h);
        if (!q) { hState(h, LEAVE, "no prey"); break; }
        h.target = vec(q, fLoc);
        // prey nearer the surface than its mouth may come (its whole back stays under): it goes for the point under the prey
        // its mouth can reach, and the pull sucks the prey down into it (r7: a test key always ends in a swallow)
        const Vec realTarget = h.target;
        {
            const double reach = sea::surface(h.target.x, h.target.y, sea::base) - (shark ? 40 : (b.top - b.hingeZ + 80) * b.scale) + (b.mouthZ - b.hingeZ) * b.scale - 50;
            if (h.target.z > reach) h.target.z = reach;
        }
        const Vec mouth = beastPoint(L, b.mouthX, b.mouthZ), d = h.target + mouth * -1;
        const double dist = sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
        const Vec f = fwdOf(L.yaw, L.pitch);
        const double ahead = (d.x * f.x + d.y * f.y + d.z * f.z) / (std::max)(1.0, dist);   // cos of the angle off its nose
        // the depth rule (natural only; r7: a test key always ends in a swallow): never take the prey near the surface
        const double minDepth = h.forced ? 0 : shark ? kSharkMinDepth : kWhaleMinDepth;
        // polish (23 Dec 2026, the user: the Leviathan "circles slowly ... doesn't commit"): the depth was measured from the flat
        // ocean level, and since 0.7.21 the drawn sea offshore stands metres over it (lift + swell: +9 m in the 18:50 log), so a
        // diver swimming in the top of it read as "above the sea", un-committing the hunter on every crest ("waits below until it
        // is 0 m down" with the prey 7 m down). Now measured from the drawn surface over the prey; a test key never waits.
        const bool deepEnough = h.forced || realTarget.z < sea::surface(realTarget.x, realTarget.y, sea::base) - minDepth;
        if (!deepEnough && !h.waitSaid) { h.waitSaid = true; MT_LOG("swallow: the prey is %.0f m down -- the %s waits below until it is %.0f m down", (sea::base - h.target.z) / 100, hName(h), minDepth / 100); }
        const double t = now_s - h.t0;
        if (!h.committed && deepEnough && t > h.commitAt) { h.committed = true; MT_LOG("swallow: the %s #%llu commits at %.0f m", hName(h), (unsigned long long)h.id, dist / 100); }
        if (!deepEnough) h.committed = false;
        Vec aim = h.target;
        const Vec toT = h.target + L.head * -1;
        const double flat = sqrt(toT.x * toT.x + toT.y * toT.y), yawT = atan2(toT.y, toT.x);
        if (!h.committed) {   // round a point beside / below the prey, at orbit radius, the way it is already turning
            Vec hold = h.target;
            if (!deepEnough) hold.z = sea::base - minDepth - 800 * b.scale;
            hold.z += (shark ? 350 : 500) * sin(now_s * (shark ? 0.45 : 0.2) + h.weave);
            const double R = (shark ? 1500 : 4000), a = atan2(L.head.y - hold.y, L.head.x - hold.x) + h.circleDir * (flat > R * 1.6 ? 0.25 : 0.7);
            aim = hold + Vec{cos(a) * R, sin(a) * R, 0};
        } else {            // in, weaving while still far
            const double farK = sealife::clamp((dist - b.openAt * 1.5) / 2500, 0, 1), w = now_s * (shark ? 0.55 : 0.25) + h.weave;
            aim = aim + Vec{-sin(yawT), cos(yawT), 0} * ((shark ? 1300 : 1600) * sin(w) * farK) + Vec{0, 0, (shark ? 450 : 300) * sin(w * 0.6 + 1) * farK};
        }
        const Vec hv = aim + L.head * -1;
        const bool close = h.committed && dist < b.openAt * 1.6;
        if (h.committed && dist < b.openAt * 1.2 && ahead < 0.2) {   // overshot: out, round, and in again (a pursuit would orbit for ever)
            h.committed = false; h.commitAt = t + (shark ? 4 : 2.5);   // polish: the whale swims past and is back in sooner
            MT_LOG("swallow: the %s #%llu missed -- round again", hName(h), (unsigned long long)h.id);
        }
        L.breach = close && shark;   // the shark's last rush may reach the surface (a swimmer up there); the whale never
        // slower when the prey is off its nose: a tighter turn, not an orbit round it
        // polish: the Leviathan's final approach is decisive -- committed within ~60 m it turns up to 2.6x its cruise rate (a
        // 30 m whale at 0.26 rad/s needed a ~29 m circle to come about, so the diver could always out-turn it) and keeps its
        // speed until the prey is near its nose; it still overshoots on a miss and comes round (the rule above)
        const double finalK = !shark && h.committed ? 1.0 + 1.6 * sealife::clamp(1 - (dist - b.openAt) / 5000, 0, 1) : 1.0;
        swimStep(L, atan2(hv.y, hv.x), atan2(hv.z, sqrt(hv.x * hv.x + hv.y * hv.y)),
                 close ? (ahead > 0.85 ? b.lunge : b.cruise * (shark ? 0.6 : 0.85)) : h.committed ? b.cruise * (shark ? 1.1 : 1.3) : b.cruise * 0.8,
                 close ? (shark ? 1.6 : 2.6) : finalK, h.bedT, h.bedZ);
        // the mouth: idling (a slow chew, so it is never a still picture), until it commits; then the head goes back and the
        // jaw drops in ~0.5 s
        const bool open = h.committed && dist < b.openAt && ahead > 0.6;
        gapeTo(L, open ? 1.0 : 0.05 + 0.05 * (0.5 + 0.5 * sin(now_s * 1.1 + h.weave)), open ? 2.0 : 2.5);
        if (open != h.opened) { h.opened = open; MT_LOG("swallow: the %s #%llu %s its jaw (%.0f m off, the jaw at %.0f deg)", hName(h), (unsigned long long)h.id, open ? "opens" : "shuts", dist / 100, b.open * L.gape); }
        beastSolid(L, L.gape < 0.15);   // shut: you bump into it; open: the prey goes in
        bool otherPulls = false;
        for (auto& o : hunters) if (&o != &h && !o.dead && (o.st == PULL || o.st == SHUT)) otherPulls = true;
        if ((h.rpc.o || phase == IDLE) && !otherPulls && h.committed && dist < b.catchAt + (b.openAt - b.catchAt) * 0.35 && ahead > 0.75 && L.gape > 0.5) {
            h.pullAt = now_s; h.pullFrom = realTarget; hState(h, PULL, "the prey in its mouth");
            if (h.rpc.o) { remoteTaken(h); hState(h, SHUT, "a guest swallowed"); }   // 22 Dec: hidden in its mouth; the client runs its gut
        }
        if (now_s - h.logAt > 3) {
            h.logAt = now_s;
            MT_LOG("swallow: %s #%llu %s, %.0f m from its prey (prey %.0f m down, it %.0f m down), %.0f km/h, jaw %.0f deg, bank %.0f deg", hName(h), (unsigned long long)h.id,
                   h.committed ? (close ? "going in" : "committed") : deepEnough ? "circling" : "waiting below", dist / 100, (sea::base - h.target.z) / 100,
                   (sea::base - L.head.z) / 100, L.speed * 0.036, b.open * L.gape, L.roll * 180 / sealife::PI);
        }
        if (t > (h.forced ? 120 : 60)) hState(h, LEAVE, h.committed ? "it never got its prey" : "the prey never went deep enough");
        break;
    }
    case PULL: {
        // the prey slides into the mouth over 0.35 s while it keeps coming
        swimStep(L, L.yaw, L.pitch, b.lunge * 0.8, 0.3, h.bedT, h.bedZ);
        gapeTo(L, 1.0, 2.0);
        const uintptr_t q = preyOf(h);
        const double k = sealife::clamp((now_s - h.pullAt) / 0.35, 0, 1);
        const double deep = h.wasSub ? b.throatX + (b.mouthX - b.throatX) * 0.5 : b.throatX;
        const Vec in = beastPoint(L, deep, b.mouthZ);
        if (q) setActorLoc(q, h.pullFrom + (in + h.pullFrom * -1) * (k * k * (3 - 2 * k)));
        if (!snapPull.empty() && q && k > 0.3) snap(snapPull);
        if (k >= 1 && phase == IDLE) {   // the player's swallow starts: this one is the swallower
            swallowed = true; ate = &b; wasSub = h.wasSub; sub = h.sub; target = h.target; forced = h.forced; wasInside = false;
            swallowerId = h.id;
            hState(h, SHUT, "swallowed");
            go(CLOSE);
            takePassengers(h);
        }
        break;
    }
    case SHUT:   // the jaw shuts and the head comes down while it swims on (phase CLOSE holds the prey in its throat)
        swimStep(L, L.yaw, L.pitch, b.cruise * 1.2, 0.2, h.bedT, h.bedZ);
        gapeTo(L, 0, 1 / 0.35);
        if (h.rpc.o ? ht > 1.2 : phase != CLOSE) hState(h, ridden(h.id) ? CARRY : LEAVE, "swallowed");   // a guest's: it swims on in view
        break;
    case CARRY: {   // out toward open water at half its cruise for [Swallow] Carry, then slow rounds there, until nobody is inside
        if (!ridden(h.id)) { h.leavePicked = false; hState(h, LEAVE, "nobody is inside any more"); break; }
        if (!h.leavePicked) { h.leavePicked = true; h.leaveYaw = openWater(L.head, h.target); }
        gapeTo(L, 0.05, 1.0);
        beastSolid(L, true);
        L.breach = false;
        h.carried += L.speed * dt;
        const double deepZ = L.bedKnown ? L.bed + (sea::base - L.bed) * 0.5 : sea::base - 4000;
        swimStep(L, h.carried < kCarry ? h.leaveYaw + 0.15 * sin(now_s * 0.3 + h.weave) : L.yaw + 0.5 * h.circleDir, atan2(deepZ - L.head.z, 4000.0), b.cruise * 0.5, 0.6, h.bedT, h.bedZ);
        break;
    }
    case LEAVE: {
        // toward the deepest open water round it, speeding up to 1.7x its cruise and going deep, weaving; it is only taken
        // away once far out of sight, never in view
        if (!h.leavePicked) { h.leavePicked = true; h.leaveYaw = openWater(L.head, h.rpc.o && alive(h.prey) ? vec(h.prey.o, fLoc) : me ? vec(me, fLoc) : L.head); }
        gapeTo(L, 0.05 + 0.04 * sin(now_s * 0.9 + h.weave), 1.0);
        beastSolid(L, true);
        L.breach = false;
        const double deepZ = L.bedKnown ? L.bed + (sea::base - L.bed) * 0.35 : sea::base - 6000;   // low in the column
        swimStep(L, h.leaveYaw + 0.2 * sin(now_s * 0.3 + h.weave), atan2(deepZ - L.head.z, 4000.0), b.cruise * (ht < 2 ? 1.0 : 1.7), 0.6, h.bedT, h.bedZ);
        if (!snapAway.empty() && ht > 2.0) snap(snapAway);
        if (alive(camMgr) && fCamLoc && ht > 3) {
            const Vec eye = vec(camMgr.o, fCamLoc);
            const LifeEye e = eyeNow(eye);
            const Vec c = beastPoint(L, (b.tailX + b.mouthX) / 2, b.hingeZ), dd = c + eye * -1;
            const double dist = sqrt(dd.x * dd.x + dd.y * dd.y + dd.z * dd.z), farD = (shark ? 12000 : 25000);
            const double cosA = (dd.x * e.fwd.x + dd.y * e.fwd.y + dd.z * e.fwd.z) / (std::max)(1.0, dist);
            const bool inView = acos(sealife::clamp(cosA, -1, 1)) < e.half + 0.35;
            bool watched = false;   // 22 Dec: a client nearer than the host's camera still sees it leave
            for (const Vec& ra : remoteAt) if (dist2(ra, c) + (ra.z - c.z) * (ra.z - c.z) < farD * farD * 6.25) watched = true;
            if (((dist > farD && !inView) || dist > farD * 2.5) && !watched) {   // beyond the murk, or out of the view and far
                MT_LOG("swallow: the %s #%llu is gone, %.0f m off%s", hName(h), (unsigned long long)h.id, dist / 100, inView ? "" : ", out of view");
                h.dead = true;
            }
        }
        if (ht > 300) h.dead = true;   // five minutes of being watched: enough
        break;
    }
    }
    if (h.dead) dropBeast(L); else poseBeast(L);
}

static void frame() {
    for (size_t i = 0; i < hunters.size(); i++) if (!hunters[i].dead && !probeFrozen) huntTick(hunters[i]);
    hunters.erase(std::remove_if(hunters.begin(), hunters.end(), [](const Hunter& h) { return h.dead; }), hunters.end());
    if (phase == IDLE) return;
    const double t = now_s - phaseAt;
    if (probeFrozen) { phaseAt += dt; for (auto& h : hunters) { h.stAt += dt; h.t0 += dt; if (h.pullAt) h.pullAt += dt; } return; }   // held for a probe shot
    uintptr_t p = pawn();
    if (wasSub && alive(sub)) holdRental(sub.o);
    switch (phase) {
    case CLOSE: {
        Live* L = liveOf(swallowerId);
        if (L && !passenger) {
            const Beast& b = *L->b;
            const double deep = wasSub ? b.throatX + (b.mouthX - b.throatX) * 0.5 : b.throatX;
            if (const uintptr_t q = wasSub ? (alive(sub) ? sub.o : 0) : p; q && t <= 0.6) setActorLoc(q, beastPoint(*L, deep, b.mouthZ));
            if (!wasSub && p && t > 0.6) setActorLoc(p, beastPoint(*L, b.throatX, b.mouthZ));
        }
        if (t > 0.6 && wasSub && alive(sub)) setFlag(sub.o, lf.hidden, true);   // inside: the closed mouth hides it anyway
        if (t > 0.3 && t - dt <= 0.3) fade(0, 1, 0.8, true);
        if (t > 1.3) {
            back = wasSub && alive(sub) ? vec(sub.o, fLoc) : target;
            Hunter* h = hunterById(swallowerId);
            bool watched = remoteMode || !remotes.empty();   // somebody else sees it, or is in it too: it swims on with us inside
            for (const Vec& ra : remoteAt) if (L && dist2(ra, L->head) < kNetRange * kNetRange) watched = true;
            if (L) { carryHead = L->head; carryYaw = L->yaw; carryPitch = L->pitch; swallowed = true; } else { carryHead = back; carryYaw = carryPitch = 0; swallowed = false; }
            carrier = L && watched ? swallowerId : 0;
            if (h && carrier) hState(*h, CARRY, "others are about: it swims on with you inside");
            else if (h) { h->dead = true; dropBeast(h->L); }   // under the black
            if (wasSub || passenger) exitVeh();
            go(DOWN);
        }
        break;
    }
    case DOWN:
        if (t > (wasSub || passenger ? 2.0 : 0.3)) {
            enterGut();
            if (phase == INSIDE) { viewInGut(true); fade(1, 0, 1.5, false); }
            if (remoteMode) if (const uintptr_t q = pawn()) setFlag(q, lf.hidden, false);   // the host hid us for the others; we see ourselves
        }
        break;
    case INSIDE: {
        carryTick(t);
        valvesTick();
        lootTick();
        if (!gut.host.ok()) { say("the gut is gone -- out"); leaveGut(); break; }
        if (!p) break;
        if (t > 0.5 && armsWas.empty() && !alive(capWasOf)) viewInGut(true);   // the pawn may only now be the swimmer
        const Vec at = vec(p, fLoc), l = at + gut.o * -1;
        // S9: a player who came in walking (not swimming) fell through the hangar floor -- anything outside the shell goes back
        const bool outside = l.z < -800 || l.z > 800 || fabs(l.y) > 950 || l.x < -1250 || l.x > kExitX + 600;
        // r10 (the user: teleporting out put me back in): far away = the player left some other way (a teleport, a respawn):
        // the swallow ends where they are; only a small slip out of the shell is put back in the hangar
        if (outside && (fabs(l.y) > 3500 || fabs(l.z) > 3500 || l.x < -3500 || l.x > kExitX + 3500)) {
            MT_LOG("swallow: you left the gut some other way (%.0f m off it) -- the swallow ends where you are", sqrt(l.x * l.x + l.y * l.y + l.z * l.z) / 100);
            leftAway = true;
            go(UP);
            break;
        }
        if (outside && l.x < kExitRoom) {
            MT_LOG("swallow: outside the shell at %.0f %.0f %.0f (gut-local) -- back into the hangar", l.x, l.y, l.z);
            setActorLoc(p, gut.o + Vec{0, 0, -250});
            break;
        }
        // the spots: front to back; the next one is touched within 1.3 m
        int next = -1;
        for (size_t i = 0; i < gut.spots.size(); i++) if (!gut.spots[i].lit) { next = (int)i; break; }
        for (size_t i = 0; i < gut.spots.size(); i++) {
            Spot& k = gut.spots[i];
            const double dx = l.x - k.x, dy = l.y - k.y, dz = l.z - k.z;
            if (k.lit || now_s < gut.pushUntil || dx * dx + dy * dy + dz * dz > 130 * 130) continue;   // nothing lights while it spasms
            if ((int)i == next) {
                lightSpot(k, true);
                MT_LOG("swallow: spot %zu lit", i + 1);
                bool all = true;
                for (auto& s : gut.spots) if (s.valve == k.valve && !s.lit) all = false;
                if (all) openValve(k.valve);
                if (all && k.valve == 0 && ate == &kShark) openValve(1);   // r5: the shark's gut is one puzzle (the user: hard to get out)
            } else if (now_s > gut.pushUntil) {   // the wrong one: the gut spasms, the spots of this valve go dark
                for (auto& s : gut.spots) if (s.valve == k.valve && s.lit) lightSpot(s, false);
                gut.pushUntil = now_s + 0.8;
                MT_LOG("swallow: spot %zu out of turn -- pushed back", i + 1);
            }
        }
        // the currents (cm/s, eased in swim.cpp): a spasm; a steady push in the gullet while its valve is shut; pulses in the
        // intestine until the last valve opens, then the gut squeezes you TOWARD the exit. On top, the creature's swimming:
        // a sway with its tail beat and a lean into its turns (r5, the user: the gut should feel like it moves)
        double push = 0;
        if (now_s < gut.pushUntil) push = -300;   // a wrong spot: a short shove (was -900, a 7 m throw back)
        // r11 (log 21 Dec 13:20-13:21: the swimmer stuck at x 834-841 for a minute): the gullet's push back started at x 850
        // and out-pulled the swim stroke -- the "something blocks the way". Gone: the channels are open, no current against you
        // r10 (the user: the last tube pushed me back, I could barely get out): nothing pushes against you in the intestine;
        // 20 s in it opens the way out even with spots unlit, and then a gentle push carries you to the exit
        if (l.x > 5150 && !gut.open[1]) { if (!intestineSince) intestineSince = now_s; if (now_s - intestineSince > 20) openValve(1); }
        if (l.x > 5150 && gut.open[1]) push = 100;
        const bool shark = ate == &kShark;
        const double beat = 2 * sealife::PI * now_s / (shark ? 1.3 : 3.4);
        const double calm = l.x > 5150 ? 0.2 : 1.0;   // the tube to the exit barely sways
        const double sway = calm * ((shark ? 40 : 25) * sin(beat) - sealife::clamp(carryTurn * 100, -20, 20)), heave = calm * (shark ? 10 : 15) * sin(beat * 0.5 + 1);
        SwimGutPush(push, sway, heave);
        for (auto& fl : gut.fill) lightLevel(fl.first, fl.second * (float)(0.85 + 0.15 * sin(beat + 0.7)));
        lightLevel(gut.exitLight, gut.open[1] ? (float)(900 + 500 * sin(now_s * 3)) : 500.0f);   // the way out, once open, beckons
        // out: into the exit room once the last valve is open, after the time, or Ctrl+Space held
        // generous: past the last spots once the way is open, or anywhere in the exit room at all
        const bool atExit = (gut.open[1] && l.x > 7300) || l.x > kExitRoom;
        if ((SwimKeys() & 3) == 3 || probeHold) { if (!escapeSince) escapeSince = now_s; } else escapeSince = 0;
        const bool escape = (escapeSince && now_s - escapeSince > kEscapeHold) || escapeNow;
        escapeNow = false;
        if (atExit || escape || t > kTimeout) {
            MT_LOG("swallow: out of the gut (%s) after %.0f s, the creature %.0f m on", atExit ? "the exit" : escape ? "escape" : "time", t, carryGone / 100);
            fade(0, 1, 0.6, true);
            go(UP);
        }
        static double logAt;
        if (kLogAll && now_s - logAt > 5) { logAt = now_s; MT_LOG("swallow: inside at %.0f %.0f %.0f (gut-local), swimming %d", l.x, l.y, l.z, SwimIsSwimming()); }
        break;
    }
    case UP:
        carryTick(t);
        if (t > 0.7) leaveGut();
        break;
    case AWAY: {
        // back in the sub (if it was one), the creature ahead of you leaving fast and deeper, the screen back
        if (wasInside) {
            if (t < dt * 1.5 && wasSub && alive(sub)) { setFlag(sub.o, lf.hidden, false); reWay = 0; seatedLogged = false; seatLog(sub.o, "after the gut"); }
            if (wasSub && alive(sub) && p != sub.o && t > 0.5 && t < 9 && fmod(t, 1.5) < dt) {
                if (p && !api->is_a(classOf(p), cVeh)) setActorLoc(p, vec(sub.o, fLoc) + Vec{0, 0, 150});   // at the hatch: a swimmer sinks 20 m in 3 s
                static const int kWays[] = {2, 1, 5, 3, 4};   // S11: only BySeatName seats a renter again (enter/rent/by id did not)
                const int way = kWays[reWay++ % 5];
                MT_LOG("swallow: back into the %s (try at %.1f s, now in %s)", objName(classOf(sub.o)).c_str(), t, p ? objName(classOf(p)).c_str() : "nothing");
                seatTry(sub.o, way);
            }
            if (wasSub && alive(sub) && p == sub.o && !seatedLogged) { seatedLogged = true; MT_LOG("swallow: seated again at %.1f s", t); }
            if (wasSub && alive(sub) && t >= 9 && t - dt < 9) MT_LOG("swallow: %s", p == sub.o ? "back in the sub" : "NOT back in the sub -- left swimming at its hatch");
            if (t < dt * 1.5 && !swallowed) if (!noFadeIn) fade(1, 0, 1.0, false);
            if (swallowed && t < dt * 1.5) {   // the swallower again, where it swam to, leaving (under the black)
                const Beast& b = ate ? *ate : wasSub ? kWhale : kShark;   // S9: a Leviathan that ate a diver left as a shark
                if (!carrier) if (Hunter* lh = addHunter(b, carryHead, carryYaw, carryPitch, back, false, 0, forced)) hState(*lh, LEAVE, "you are out");
                static uintptr_t fCtlRot = findFn("SetControlRotation", "Controller");   // the camera looks after it
                if (const uintptr_t c = pc(); c && fCtlRot) { double r[3] = {-8, carryYaw * 180 / sealife::PI, 0}; api->process_event(c, fCtlRot, r); }
                MT_LOG("swallow: the %ls leaves from %.0f %.0f %.0f, %.0f m from where it swallowed", b.name, carryHead.x, carryHead.y, carryHead.z, carryGone / 100);
                if (!noFadeIn) fade(1, 0, 1.0, false);
            }
        }
        if (t > (wasInside && wasSub ? 10 : 3)) {   // the sub's re-seating runs to 9 s; the creature leaves on its own
            clearState();
            wasInside = remoteMode = passenger = gutIsGiven = false; carrier = 0;
            coolUntil = now_s + (forced ? 5 : kCooldown);
            forced = false;
            go(IDLE);
            say("done");
        }
        break;
    }
    default: break;
    }
}

// ---- the chance: rolled once per approach of a Leviathan to a slow sub, or a great shark to a diver ----
static std::unordered_map<uint64_t, double> rolled;   // shoal id -> when it was last near (re-armed after 30 s away)
// rpc: a client's controller (on the host; 22 Dec) when p is that client's pawn
static void watch(uintptr_t p, uintptr_t rpc = 0) {
    if (!kOn || !p || !fns()) return;
    if (rpc ? remoteOf(rpc) || now_s < remoteCool[rpc] : phase != IDLE || now_s < coolUntil) return;
    if (!kClients && !isServer()) return;
    const bool inSub = isSub(p);
    const bool swimming = !inSub && (rpc ? !api->is_a(classOf(p), cVeh) && vec(p, fLoc).z < sea::base - 100 : SwimIsSwimming() != 0);
    if (!inSub && !swimming) return;
    if (rpc && !inSub && inASub(p)) return;   // a passenger under water is no diver
    const Vec at = vec(p, fLoc);
    if (inSub && testDrive(p)) return;   // the game would end it in the gut, 500 m from the dealer
    if (inSub) { Vec v = vec(p, fVel); if (v.x * v.x + v.y * v.y + v.z * v.z > kSubSlow * kSubSlow) return; }
    if (at.z > sea::base - (inSub ? kWhaleMinDepth : kSharkMinDepth)) return;   // r6: never at the surface, only deep
    for (auto& h : shoals) {
        const sealife::Species* S = h.s.spc();
        if (!S || h.s.fish.empty()) continue;
        if (std::find(shoalsHidden.begin(), shoalsHidden.end(), h.id) != shoalsHidden.end()) continue;   // ours already
        const bool whale = inSub && S->name == "Leviathan", shark = swimming && S->name == "SharkGreat";
        if (!whale && !shark) continue;
        const sealife::Fish& f = h.s.fish[0];
        const double d2 = dist2(ev(f.p), at) + (f.p.z - at.z) * (f.p.z - at.z), r = whale ? kWhaleRange : kSharkRange;
        if (d2 > r * r) continue;
        double& last = rolled[h.id];
        const bool fresh = now_s - last > 30;
        last = now_s;
        if (!fresh) continue;
        const double roll = sealife::Rng(sealife::mix(h.id, (uint64_t)(now_s * 1000))).u();
        MT_LOG("swallow: a %s near (%.0f m): roll %.3f against %.3f", S->name.c_str(), sqrt(d2) / 100, roll, whale ? kWhaleChance : kSharkChance);
        if (roll >= (whale ? kWhaleChance : kSharkChance)) continue;
        // ours takes its place where the sea life's copy swims, heading as it heads: the shoal's copy is hidden for good
        const Beast& b = whale ? kWhale : kShark;
        const Vec origin = ev(f.p), head = bodyPoint(b, Vec{0, 0, 0}, f.hy, f.hp, 0, 0) * -1 + origin;   // the head, from the origin
        if (Hunter* nh = addHunter(b, head, f.hy, f.hp, at, inSub, inSub ? p : 0, false)) {
            if (rpc) { nh->rpc = refOf(rpc); nh->prey = refOf(p); }
            if (h.actor.ok()) setFlag(h.actor.r.o, lf.hidden, true);
            shoalsHidden.push_back(h.id);
        }
        return;
    }
}

// a crash inside: the next load puts the player back where they were swallowed
static void repair(uintptr_t p) {
    static bool done;
    if (done || !p || sea::base == 0) return;
    done = true;
    FILE* f = nullptr;
    if (_wfopen_s(&f, statePath().c_str(), L"r") || !f) return;
    Vec r{};
    const int n = fscanf_s(f, "%lf %lf %lf", &r.x, &r.y, &r.z);
    fclose(f);
    clearState();
    const Vec at = vec(p, fLoc);
    if (n == 3 && at.z < sea::base - 20000 && fns()) {
        MT_LOG("swallow: the last session ended inside a gut -- back to %.0f %.0f %.0f", r.x, r.y, r.z);
        if (isSub(p)) exitVeh();
        tpChar(r);
    }
}

// ---- the probe script: plugins\swallow_probe.txt, one command a line (only while that file exists) ----
static std::vector<std::string> script;
static size_t step;
static double stepAt = -1, waitUntil;
static Vec probeHome{}, anchor{};
static std::vector<Ref> probeBoxes;
static Ref enterWant;
static void probeLoad() {
    FILE* f = nullptr;
    if (_wfopen_s(&f, (gameDir() + L"plugins\\swallow_probe.txt").c_str(), L"r") || !f) return;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        std::string s(line);
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
        if (!s.empty() && s[0] != '#') script.push_back(s);
    }
    fclose(f);
    MT_LOG("swallow probe: %zu lines", script.size());
}
static void logPawn(const char* tag) {
    uintptr_t p = pawn();
    if (!p) { MT_LOG("POS %s: no pawn", tag); return; }
    Vec a = vec(p, fLoc);
    float r = 0, h = 0;
    const bool cap = capsule(p, r, h);
    MT_LOG("POS %s: %s at %.0f %.0f %.0f (%.0f m under the sea), swimming %d, capsule %s %.0f x %.0f", tag, objName(classOf(p)).c_str(), a.x, a.y, a.z,
           (sea::base - a.z) / 100, SwimIsSwimming(), cap ? "" : "none", r, h);
}
static void probeStep() {
    if (script.empty() || step >= script.size() || now_s < waitUntil) return;
    if (stepAt < 0) { stepAt = now_s; uintptr_t p = pawn(); if (p) probeHome = vec(p, fLoc); }
    const std::string& s = script[step++];
    char cmd[32] = {0}, arg[64] = {0};
    double a[6] = {0};
    sscanf_s(s.c_str(), "%31s", cmd, (unsigned)sizeof cmd);
    const char* rest = s.c_str() + strlen(cmd);
    const int n = sscanf_s(rest, "%lf %lf %lf %lf %lf %lf", &a[0], &a[1], &a[2], &a[3], &a[4], &a[5]);
    sscanf_s(rest, " %63s", arg, (unsigned)sizeof arg);
    if (strcmp(cmd, "AWAIT") && strcmp(cmd, "UNTIL")) MT_LOG("PROBE %s", s.c_str());
    uintptr_t p = pawn();
    const Vec at = p ? vec(p, fLoc) : Vec{};
    const std::string c = cmd;
    if (c == "WAIT") waitUntil = now_s + a[0];
    else if (c == "SHOT") { MT_LOG("SHOT %s", arg); waitUntil = now_s + 1.5; }
    else if (c == "FREEZE") freezeWorld(a[0] != 0);
    else if (c == "SNAP") { char tag[64] = {0}; sscanf_s(rest, " %*s %63s", tag, (unsigned)sizeof tag); (std::string(arg) == "away" ? snapAway : snapPull) = tag; }
    else if (c == "AWAIT") {   // AWAIT swallow|frozen <s>: until the swallow starts / a SNAP froze the world, at most s seconds
        static size_t at0 = (size_t)-1; static double since;
        if (at0 != step) { at0 = step; since = now_s; }
        double lim = 20; sscanf_s(rest, " %*s %lf", &lim);
        const bool ok = std::string(arg) == "frozen" ? probeFrozen : phase != IDLE || !hunters.empty();
        if (!ok && now_s - since < lim) { step--; waitUntil = now_s + 0.25; }
        else { MT_LOG("PROBE await %s: %s after %.1f s", arg, ok ? "yes" : "TIMED OUT", now_s - since); at0 = (size_t)-1; }
    }
    else if (c == "POS") logPawn(arg);
    else if (c == "EXIT") { if (fns()) exitVeh(); waitUntil = now_s + 4; }
    else if (c == "SEATS") { const uintptr_t v = alive(enterWant) ? enterWant.o : (p && api->is_a(classOf(p), cVeh) ? p : 0); seatLog(v, arg); }
    else if (c == "SEATTRY") {   // SEATTRY n: one enter way (1..5) into the ENTERNEAR vehicle
        const int m = atoi(arg);
        if (alive(enterWant) && fns() && m >= 1 && m <= 5) { if (p == enterWant.o) MT_LOG("PROBE seat try %d: already in it", m); else seatTry(enterWant.o, m); }
        waitUntil = now_s + 4;
    }
    // the teleports set the anchor the next BOX lines are placed from (no wait: add WAIT)
    else if (c == "TP" && n >= 3) { anchor = {a[0], a[1], a[2]}; if (fns()) tpChar(anchor); }
    else if (c == "DOWN") { anchor = {at.x, at.y, sea::base - a[0] * 100}; if (fns()) tpChar(anchor); }   // metres under the sea
    else if (c == "UPTO") { anchor = {at.x + a[0] * 100, at.y + a[1] * 100, sea::base + a[2] * 100}; if (fns()) tpChar(anchor); }
    else if (c == "HOME") { if (fns()) tpChar(probeHome + Vec{0, 0, 100}); waitUntil = now_s + 4; }
    else if (c == "GUTMODE") SwimGutMode((int)a[0]);
    else if (c == "HOUR" && fSetTod && pc()) {   // as bus_probe: the clock, at the game's own speed and day
        static uintptr_t sky, cfg;
        if (!sky || !cfg)
            for (int i = 0, k = api->num_objects(); i < k && (!sky || !cfg); i++) {
                uintptr_t o = api->object(i);
                if (!o || isCDO(o)) continue;
                const std::string cn = objName(classOf(o));
                if (!sky && cn == "MTSunSky") sky = o;
                if (!cfg && cn == "MTTimeOfDayConfig") cfg = o;
            }
        uintptr_t sP = api->find_object("ScriptStruct", "MTTimeOfDayConfigParams", "/Script/MotorTown");
        const int oT = cfg ? off(classOf(cfg), "TimeOfDayConfig") : -1, oD = sky ? off(classOf(sky), "Day") : -1;
        struct { float tod, speed; int day; } q = {(float)a[0], oT >= 0 && sP ? get<float>(cfg + oT + off(sP, "Speed")) : 1.0f, oD >= 0 ? get<int>(sky + oD) : 0};
        api->process_event(pc(), fSetTod, &q);
    }
    else if (c == "BOX" && n >= 6) {   // a cube with collision, offset from the player, scaled (m)
        const Vec o = anchor.x || anchor.y ? anchor : at;
        uintptr_t h = spawnActorAt(lf.actorCls, o.x + a[0] * 100, o.y + a[1] * 100, o.z + a[2] * 100);
        if (h && lifeReady()) {
            FishXf r = xf(0, 0, 0); r.s[0] = a[3]; r.s[1] = a[4]; r.s[2] = a[5];
            uintptr_t m = addMesh(h, L"/Engine/BasicShapes/Cube.Cube", r, true);
            if (m) moveActor(h, sv(Vec{o.x + a[0] * 100, o.y + a[1] * 100, o.z + a[2] * 100}), 0, 0);
            MT_LOG("PROBE box %s at %.0f %.0f %.0f", m ? "made" : "FAILED", o.x + a[0] * 100, o.y + a[1] * 100, o.z + a[2] * 100);
            probeBoxes.push_back(refOf(h));
        }
    }
    else if (c == "CLEAR") { for (auto& b : probeBoxes) destroyActor(b); probeBoxes.clear(); }
    else if (c == "ENTERNEAR") {   // the nearest vehicle whose class has this in its name; "owned": no dealer's, no rent
        const bool owned = s.find(" owned") != std::string::npos;
        uintptr_t best = 0; double bd = 1e18;
        for (int i = 0, k = api->num_objects(); i < k; i++) {
            uintptr_t o = api->object(i);
            if (!o || isCDO(o) || !api->is_a(classOf(o), cVeh) || objName(classOf(o)).find(arg) == std::string::npos) continue;
            if (owned && oSeller >= 0 && get<uintptr_t>(o + oSeller)) continue;   // a dealer's: not ours
            double d = dist2(vec(o, fLoc), at);
            if (d < bd) { bd = d; best = o; }
        }
        MT_LOG("PROBE nearest %s%s: %s at %.0f m", arg, owned ? " (owned)" : "", best ? objName(classOf(best)).c_str() : "none", sqrt(bd) / 100);
        enterWant = best ? refOf(best) : Ref{};
        if (s.find(" pick") != std::string::npos) return;   // only chosen (for BUYIT)
        if (!best && owned) { script.insert(script.begin() + step, std::string("ENTERNEAR ") + arg); return; }   // none of ours: the dealer's, rented
        if (best && fns()) { Vec v = vec(best, fLoc); tpChar(v + Vec{0, 0, 250}); }
        waitUntil = now_s + 5;
        if (best) { if (!owned) script.insert(script.begin() + step, "RENTIT"); script.insert(script.begin() + step, "ENTERIT"); }   // enter, then rent: the rent seats
    }
    else if (c == "RENTIT") {   // a dealer's vehicle has no free driver seat until it is rented (S3: "No driver seat available")
        if (alive(enterWant)) rentSeat(enterWant.o);
        MT_LOG("PROBE rent asked");
        waitUntil = now_s + 3;
    }
    else if (c == "ENTERIT") { if (alive(enterWant) && fns() && p != enterWant.o) { if (p && !api->is_a(classOf(p), cVeh)) setActorLoc(p, vec(enterWant.o, fLoc) + Vec{0, 0, 150}); enterVeh(enterWant.o, true); } MT_LOG("PROBE enter: %s", p == enterWant.o ? "already in it" : "asked"); waitUntil = now_s + 4; }
    else if (c == "SWALLOW") { coolUntil = 0; MT_LOG("PROBE swallow %s", force(std::string(arg) != "shark") ? "started" : "FAILED"); }
    else if (c == "GUT") { if (fns()) { back = at; wasSub = isSub(p); sub = wasSub ? refOf(p) : Ref{}; if (wasSub) exitVeh(); forced = true; swallowed = false; ate = nullptr; go(DOWN); } }
    else if (c == "TOUCH" && gut.host.ok() && (size_t)a[0] >= 1 && (size_t)a[0] <= gut.spots.size()) {   // to a spot, 60 cm off it
        const Spot& k = gut.spots[(size_t)a[0] - 1];
        setActorLoc(p, gut.o + Vec{k.x, k.y * 0.6, k.z * 0.6});
        waitUntil = now_s + 1.5;
    }
    else if (c == "GUTAT" && gut.host.ok()) { setActorLoc(p, gut.o + Vec{a[0], a[1], a[2]}); waitUntil = now_s + 1.5; }
    else if (c == "MOVE" && n >= 3) { setActorLoc(p, Vec{a[0], a[1], a[2]}); waitUntil = now_s + 2; }   // the pawn itself (a sub too)
    else if (c == "LOAD") {   // a blocking load of one asset, logged either side: does it ever come back?
        std::string ps(arg); MT_LOG("PROBE load %s ...", ps.c_str());
        uintptr_t o = loadAsset(assetPath(ps));
        MT_LOG("PROBE load %s: %s", ps.c_str(), o ? "loaded" : "NOT FOUND");
    }
    else if (c == "HIDEUI") {   // probe shots: collapse the popups over the screen centre (the daily report, "No driver seat")
        static uintptr_t cUW = api->find_object("Class", "UserWidget", "/Script/UMG"), fVis = api->find_object("Function", "SetVisibility", "Widget");
        int k = 0;
        for (int i = 0, n = api->num_objects(); cUW && fVis && i < n; i++) {
            uintptr_t o = api->object(i);
            if (!o || isCDO(o) || !api->is_a(classOf(o), cUW)) continue;
            const std::string cn = objName(classOf(o));
            if (cn.find("Popup") == std::string::npos && cn.find("Dialog") == std::string::npos && cn.find("Message") == std::string::npos) continue;
            unsigned char v[8] = {1}; api->process_event(o, fVis, v); k++;
            MT_LOG("PROBE hide %s", cn.c_str());
        }
        MT_LOG("PROBE hid %d widget(s)", k);
    }
    else if (c == "HOLD") probeHold = a[0] != 0;
    else if (c == "CHANCE" && n >= 2) { kWhaleChance = a[0]; kSharkChance = a[1]; rolled.clear(); MT_LOG("PROBE chances whale %.3f shark %.3f", a[0], a[1]); }
    else if (c == "SPOT") {   // SPOT whale|shark|clear <m ahead>: a Leviathan / great shark shoal offered to the sea life beside the player
        probeLifeSpots.clear();
        const std::string want = std::string(arg) == "shark" ? "SharkGreat" : std::string(arg) == "whale" ? "Leviathan" : "";
        int sp = -1;
        for (size_t i = 0; i < sealife::species().size(); i++) if (sealife::species()[i].name == want) sp = (int)i;
        double ahead = 3000;
        sscanf_s(rest, " %*s %lf", &ahead);
        if (sp >= 0 && p) {
            const LifeEye e = eyeNow(at);
            const double h = atan2(e.fwd.y, e.fwd.x);
            sealife::Spot k;
            k.id = 0x5A1104ULL + (uint64_t)(now_s * 10); k.kind = sealife::BIG; k.n = 1; k.sp = sp;
            k.under0 = 0; k.under1 = 12000; k.frac = 0.5;
            k.x = k.bx = at.x + cos(h) * ahead * 100; k.y = k.by = at.y + sin(h) * ahead * 100;
            probeLifeSpots.push_back(k);
        }
        MT_LOG("PROBE spot %s: %s", arg, probeLifeSpots.empty() ? "none (cleared or no such species)" : "offered");
    }
    else if (c == "BUYIT" && alive(enterWant) && pc()) {   // the dealer's Buy: the HUD's own seller widget, its Accept()
        static uintptr_t cHud = api->find_object("Class", "MotorTownInGameHUD", "/Script/MotorTown"), fAccept = findFn("Accept", "VehicleSellerWidget");
        static uintptr_t lib = api->find_object("WidgetBlueprintLibrary", "Default__WidgetBlueprintLibrary", "/Script/UMG"), fCreate = findFn("Create", "WidgetBlueprintLibrary");
        uintptr_t hud = 0;
        for (int i = 0, k = api->num_objects(); cHud && i < k && !hud; i++) { uintptr_t o = api->object(i); if (o && !isCDO(o) && api->is_a(classOf(o), cHud)) hud = o; }
        const int oCls = hud ? off(classOf(hud), "VehicleSellerWidgetClass") : -1;
        const uintptr_t wc = oCls >= 0 ? get<uintptr_t>(hud + oCls) : 0;
        struct { uintptr_t context, cls, player, ret; } q = {pc(), wc, pc(), 0};
        if (wc && lib && fCreate && fAccept) api->process_event(lib, fCreate, &q);
        const int oV = q.ret ? off(classOf(q.ret), "Vehicle") : -1;
        if (oV >= 0) { wr(q.ret + oV, &enterWant.o, 8); unsigned char z[0x10] = {0}; api->process_event(q.ret, fAccept, z); }
        MT_LOG("PROBE buy %s: hud %s, widget class %s, widget %s, Accept %s", objName(classOf(enterWant.o)).c_str(), hud ? "yes" : "no",
               wc ? objName(wc).c_str() : "none", q.ret ? "made" : "none", oV >= 0 ? "called" : "not called");
        waitUntil = now_s + 4;
    }
    else if (c == "SEEK") {   // to 40 m from the nearest Leviathan (whale) or SharkGreat (shark) shoal, for the natural trigger
        const std::string want = std::string(arg) == "shark" ? "SharkGreat" : "Leviathan";
        int n = 0; double bd = 1e18; Vec best{};
        for (auto& h : shoals) {
            const sealife::Species* S = h.s.spc();
            if (!S || S->name != want || h.s.fish.empty()) continue;
            n++;
            const Vec f = ev(h.s.fish[0].p);
            if (dist2(f, at) < bd) { bd = dist2(f, at); best = f; }
        }
        MT_LOG("PROBE seek %s: %d shoal(s), nearest %.0f m", want.c_str(), n, n ? sqrt(bd) / 100 : -1.0);
        double d = 40; sscanf_s(rest, " %*s %lf", &d);
        if (n) setActorLoc(p, best + Vec{0, d * 100, 0});
        waitUntil = now_s + 2;
    }
    else if (c == "UNTIL") { if (phase != IDLE || !hunters.empty()) { step--; waitUntil = now_s + 1; } }   // wait for the swallow to end
    else if (c == "END") { MT_LOG("PROBE DONE"); script.clear(); }
}

// ---- a guest's side (28 Dec 2026): the host's creatures from its messages, and "you are swallowed" ----
static void hideTwin(const Vec& c) {   // this PC's own copy of a natural creature the host took over
    for (auto& h : shoals) {
        const sealife::Species* S = h.s.spc();
        if (!S || h.s.fish.empty() || (S->name != "Leviathan" && S->name != "SharkGreat")) continue;
        const Vec f = ev(h.s.fish[0].p);
        if (dist2(f, c) + (f.z - c.z) * (f.z - c.z) > 8000.0 * 8000.0) continue;
        if (std::find(shoalsHidden.begin(), shoalsHidden.end(), h.id) == shoalsHidden.end()) shoalsHidden.push_back(h.id);
    }
}
static void onPoses(const std::vector<std::string>& w) {
    std::vector<bsync::Pose> v;
    if (!fns() || isServer() || !bsync::dec(w, &v)) return;
    for (auto it = rbeasts.begin(); it != rbeasts.end();) {   // not in the message: gone
        bool here = false; for (auto& p : v) here = here || (uint64_t)p.id == it->first;
        if (here) { ++it; continue; }
        MT_LOG("swallow: the host's creature #%llu is gone", (unsigned long long)it->first);
        dropBeast(it->second.L); it = rbeasts.erase(it);
    }
    for (auto& p : v) {
        auto it = rbeasts.find((uint64_t)p.id);
        if (it == rbeasts.end()) {
            if (!softload::ready(lifeWorldActor(), assets())) continue;   // still loading: the next message is 0.1 s away
            RBeast r; r.shown = p;
            const Beast& b = p.kind ? kShark : kWhale;
            if (!makeBeast(r.L, b, Vec{p.x, p.y, p.z}, p.yaw, p.pitch)) continue;
            beastSolid(r.L, false);   // only the host's pushes things
            hideTwin(r.L.head);
            MT_LOG("swallow: the host's %ls #%lld is here at %.0f %.0f %.0f", b.name, (long long)p.id, p.x, p.y, p.z);
            it = rbeasts.emplace((uint64_t)p.id, r).first;
        }
        it->second.net = p; it->second.at = now_s;
    }
}
static void rbeastsTick() {
    for (auto it = rbeasts.begin(); it != rbeasts.end();) {
        RBeast& r = it->second; Live& L = r.L;
        if (!L.host.ok() || now_s - r.at > 5) { dropBeast(L); it = rbeasts.erase(it); continue; }   // the host stopped talking
        bsync::follow(r.shown, r.net, now_s - r.at, dt);
        L.head = {r.shown.x, r.shown.y, r.shown.z}; L.yaw = r.shown.yaw; L.pitch = r.shown.pitch; L.roll = r.shown.roll; L.tilt = r.shown.tilt; L.gape = r.shown.gape;
        L.speed = r.shown.speed; L.yawRate = r.shown.yawRate;
        beatStep(L);
        poseBeast(L);
        ++it;
    }
}
static void sendPoses() {   // the host, 8 times a second while a creature is about, once more when the last is gone
    static double at = -1e9; static bool any;
    if (hunters.empty() && !any) return;
    if (fabs(now_s - at) < 0.125) return;
    at = now_s; any = !hunters.empty();
    std::vector<bsync::Pose> v;
    for (auto& h : hunters) if (!h.dead && h.L.host.ok())
        v.push_back({(int64_t)h.id, h.L.b == &kShark, h.L.head.x, h.L.head.y, h.L.head.z, h.L.yaw, h.L.pitch, h.L.roll, h.L.tilt, h.L.gape, (std::max)(0.0, h.L.speed), h.L.yawRate});
    bnet.all(bsync::enc(v));
}
// into the gut here: b = the creature that took us (null: our own gut key), pass = we only sat in the submarine
static void startRemote(uintptr_t p, const Beast* b, uint64_t id, bool pass) {
    remoteMode = true; passenger = pass; back = target = vec(p, fLoc); wasSub = !pass && isSub(p); sub = wasSub ? refOf(p) : Ref{};
    forced = true; swallowed = false; ate = b; wasInside = false; swallowerId = id; carrier = 0;
    MT_LOG("swallow: the host's %s -- into the gut here%s", b ? (b == &kShark ? "shark swallowed us" : "Leviathan swallowed us") : "word on our gut key",
           wasSub ? " (out of the sub)" : pass ? " (out of the sub, as a passenger)" : "");
    if (b) go(CLOSE); else { if (wasSub) exitVeh(); go(DOWN); }
}
static void onEaten(const std::vector<std::string>& w) {   // "E id kind passenger x y z"
    int64_t n[6];
    if (!fns() || isServer() || w.size() != 7 || !btnet::num(w[1], 1, 1000000000, n) || !btnet::num(w[2], 0, 1, n + 1) || !btnet::num(w[3], 0, 1, n + 2)) return;
    for (int i = 3; i < 6; i++) if (!btnet::num(w[i + 1], -bsync::kFar, bsync::kFar, n + i)) return;
    const uintptr_t p = pawn();
    if (!p || phase != IDLE) { MT_LOG("swallow: the host says we are swallowed, but %s", p ? "we are already" : "we have no body now"); return; }
    startRemote(p, n[1] ? &kShark : &kWhale, (uint64_t)n[0], n[2] != 0);
    gutGiven = {(double)n[3], (double)n[4], (double)n[5]}; gutIsGiven = true;
}

static void readIni() {
    kOn = iniNum(INI, L"Swallow", L"On", 1) != 0;
    kClients = iniNum(INI, L"Swallow", L"Clients", 0) != 0;
    kWhaleChance = iniNum(INI, L"Swallow", L"WhaleChance", 0.05);
    kSharkChance = iniNum(INI, L"Swallow", L"SharkChance", 0.002);
    kCooldown = iniNum(INI, L"Swallow", L"Cooldown", 3600);
    kTimeout = iniNum(INI, L"Swallow", L"Timeout", 360);
    kEscapeHold = iniNum(INI, L"Swallow", L"EscapeHold", 1.5);
    kGutDepth = iniNum(INI, L"Swallow", L"GutDepth", 50000);
    kJawSign = iniNum(INI, L"Swallow", L"JawSign", -1);
    kLogAll = iniNum(INI, L"Swallow", L"Log", 1) != 0;
    kTestKeys = iniNum(INI, L"Swallow", L"TestKeys", 1) != 0;
    kNetRange = iniNum(INI, L"Swallow", L"NetRange", 1500) * 100;
    kCarry = iniNum(INI, L"Swallow", L"Carry", 200) * 100;
    kWhaleMinDepth = iniNum(INI, L"Swallow", L"WhaleMinDepth", 25) * 100;
    kSharkMinDepth = iniNum(INI, L"Swallow", L"SharkMinDepth", 0) * 100;
    kBankSign = iniNum(INI, L"Swallow", L"BankSign", 1);
    kTreasureCount = (int)iniNum(INI, L"Swallow", L"GutTreasures", 0);   // r11: a new key -- the old TreasureCount=3 in boats.ini is ignored (the user: no cargo inside)
    kTreasures.clear();
    {   // ids of BP_TR_<id>, comma separated; only items light enough to carry by hand (<= 25 kg)
        std::wstring tl = iniGet(INI, L"Swallow", L"Treasures");
        if (tl.empty()) tl = L"GoldenMask,JeweledCrown,MarineChronometer,PiecesOfEightStack,GoldIngot,BrassSextant,PocketWatch,JadeDragon";
        size_t a = 0;
        while (a < tl.size()) { size_t b = tl.find(L',', a); if (b == std::wstring::npos) b = tl.size(); std::wstring id = tl.substr(a, b - a);
            while (!id.empty() && id[0] == L' ') id.erase(0, 1); while (!id.empty() && id.back() == L' ') id.pop_back(); if (!id.empty()) kTreasures.push_back(id); a = b + 1; }
    }
    kJunk.clear();
    for (int i = 1; i <= 8; i++) {
        std::wstring j = iniGet(INI, L"Swallow", (L"Junk" + std::to_wstring(i)).c_str());
        if (!j.empty()) kJunk.push_back(j);
    }
    if (kJunk.empty())
        kJunk = {L"/Game/DC/Treasure/SM_TR_EngineBlockV8", L"/Game/DC/Treasure/SM_TR_Motorbike", L"/Game/DC/Treasure/SM_TR_OutboardEngine",
                 L"/Game/DC/Treasure/SM_TR_RumCask", L"/Game/DC/Treasure/SM_TR_CrateOfTools", L"/Game/DC/Treasure/SM_TR_ShipsWheel",
                 L"/Game/DC/Treasure/SM_TR_FishermanBoot", L"/Game/DC/Treasure/SM_TR_DivingHelmet"};
    probeLoad();
}

// another world: what was made went with the old one
static void forget() {
    if (phase != IDLE) SwimGutMode(0);
    hunters.clear(); shoalsHidden.clear(); loots.clear(); gut = Gut{}; phase = IDLE; probeBoxes.clear(); rolled.clear(); armsWas.clear(); capWasOf = {}; wasInside = false;
    remotes.clear(); remoteCool.clear(); remoteAt.clear(); rbeasts.clear(); remoteMode = passenger = gutIsGiven = false; carrier = 0;
}

// every frame, after the sea life moved
static void tick() {
    static uintptr_t world;
    if (alive(ctxVeh) && world != outerOf(ctxVeh.o)) { if (world) forget(); world = outerOf(ctxVeh.o); }   // another level: start over
    if (!fns()) return;
    const uintptr_t p = pawn();
    repair(p);
    if (const LONG k = InterlockedExchange(&testKey, 0); k && kTestKeys) {
        static const char* names[4] = {"", "Ctrl+Shift+L (Leviathan)", "Ctrl+Shift+K (shark)", "Ctrl+Shift+G (gut)"};
        const bool inSub = p && isSub(p), swimming = p && !inSub && SwimIsSwimming();
        const bool inOtherVeh = p && !inSub && api->is_a(classOf(p), cVeh);
        const bool client = !isServer() && !kClients;   // 22 Dec: a client asks the host, which runs the creature for everyone
        const char* no = phase != IDLE && !(k == 3 && phase == INSIDE) ? "you are being swallowed already" : !p ? "no player"
                       : (!client && k != 3 && hunters.size() >= (size_t)kMaxHunters) ? "six creatures are about already"
                       : inOtherVeh ? "you are in a vehicle that is not a submarine" : (k == 1 && !inSub && !swimming) ? "neither in a submarine nor swimming"
                       : (k == 2 && !swimming) ? "not swimming" : nullptr;
        if (k == 3 && phase == INSIDE) { escapeNow = true; MT_LOG("swallow test key %s: out of the gut now", names[k]); }   // r10: the gut key again = out
        else if (no) MT_LOG("swallow test key %s: refused -- %s", names[k], no);
        else if (client) {
            ask(k == 1 ? "T L" : k == 2 ? "T K" : "T G");
            if (k == 3) startRemote(p, nullptr, 0, false);   // the gut is ours; the host hides us for the others
        } else if (k == 3) {
            back = vec(p, fLoc); wasSub = inSub; sub = inSub ? refOf(p) : Ref{};
            if (inSub) exitVeh();
            forced = true; swallowed = false; ate = nullptr; go(DOWN);
            MT_LOG("swallow test key %s: into the gut%s", names[k], inSub ? " (out of the sub)" : "");
        } else { coolUntil = 0; MT_LOG("swallow test key %s: %s", names[k], force(k == 1) ? "started" : "FAILED"); }
    }
    probeStep();
    // r6: the sea life's own copy of a creature that swallowed stays hidden while ours is about and after (the sea life
    // shows its creatures again as they move: a second Leviathan back where the first one was looked like a teleport)
    for (size_t i = 0; i < shoalsHidden.size();) {
        if (LiveShoal* h = shoalById(shoalsHidden[i])) { if (h->actor.ok()) setFlag(h->actor.r.o, lf.hidden, true); i++; }
        else shoalsHidden.erase(shoalsHidden.begin() + i);   // the sea life let it go
    }
    frame();
    static double watchAt;
    const bool tick4 = now_s - watchAt > 0.25 || now_s < watchAt;
    if (tick4) { watchAt = now_s; watch(p); }
    if (isServer()) {   // 22 Dec: the other players -- their natural swallows, their stay in a gut
        if (tick4) {
            const std::vector<uintptr_t> pcs = remotePCs();
            remoteAt.clear();
            for (uintptr_t c : pcs) if (const uintptr_t rp = pawnOf(c)) { remoteAt.push_back(vec(rp, fLoc)); watch(rp, c); }
        }
        remotesTick();
        sendPoses();
    } else rbeastsTick();
    // 0.7.21: the game's own oxygen drains whenever a head is under the sea level, seated or not. A sub's cabin and the gut
    // are air: the breath is kept full there (the water-test hook does the same through the dry boxes; this is the backstop)
    // 23 Dec 2026: a sub's cabin breathes from the sub's own tank now (boats.cpp subOxygenTick), so only the gut is here
    if (p && (phase == DOWN || phase == INSIDE || phase == UP) && !api->is_a(classOf(p), cVeh)) airSupply(p);
}

}  // namespace swallow
