// sea_traffic.hpp -- a boat that now and then crosses the sea, far out.
// Included by boats.cpp (the Sea plugin), inside its namespace: it uses the plugin's own helpers.
//
// The user, 26 Nov 2026: "now and then a boat passes by out on the water, so the sea is not empty -- something that is
// very rare ... it will be like a very nice detail."
//
// What the game has of its own: nothing that sails. Its content has boat MESHES (SM_FishingBoat_01 in the fishing
// village, SM_Veh_TenderBoat_01, ...) and a ship horn, but no boat vehicle class, no AI boat behaviour and no spawner:
// Content/AI holds characters, police and road vehicles only, and every Boat_*/Ship_* class in the mappings is ours.
// So the plugin makes the boat itself.
//
// It is a picture, not a thing: a mesh actor is not replicated, so every machine spawns its own and nothing has to
// agree. The boat is a mesh (no physics, no collision, no save, no mission) on a straight line that passes the player
// at MinDistanceM..MaxDistanceM, starts SpawnDistanceM before that point and is gone SpawnDistanceM after it.
//
//   [WaterTraffic] Enabled (0), IntervalMinSeconds (240) / IntervalMaxSeconds (720): the wait between boats,
//   MinDistanceM (2000) / MaxDistanceM (4000): how close it passes, SpawnDistanceM (2000): how far along its line it
//   starts and ends, Speed (12 m/s), LampScale (20: the nav lamps are 16 cm lenses, scaled up so they read as dots at
//   km range), YawOffset (0: 90 if the hull sails broadside), Class (the hull mesh's asset path).
//
// shortcut: a straight line at a fixed height -- it does not ride the swell. If the player drives at it, it does not
// shy away; it is a mesh with no collision, so nothing breaks.

namespace traffic {

static const wchar_t* LAMP_PATH[3] = {L"/Game/DC/Lights/SM_DC_NavLamp_Red", L"/Game/DC/Lights/SM_DC_NavLamp_Green",
                                       L"/Game/DC/Lights/SM_DC_NavLamp_White"};
static const double PI = 3.14159265358979;

struct Boat {
    uintptr_t hull = 0;
    uintptr_t lamp[3] = {0, 0, 0};
    Ref hullR{-1, 0}, lampR[3] = {{-1, 0}, {-1, 0}, {-1, 0}};   // taken at spawn: a world change destroys them
    double x = 0, y = 0, z = 0;     // the hull's place, the world (cm)
    double dx = 1, dy = 0;           // the way it runs (unit)
    double yaw = 0;                  // its heading, degrees
    double len = 1000, wid = 400, high = 200;   // the hull's size, cm
    double travelled = 0, limit = 0, landAt = 0;
    bool live = false;
};
static Boat boat;

static bool enabled = false;
static double ivMin = 240, ivMax = 720, minM = 2000, maxM = 4000, spawnM = 2000, speed = 12, lampScale = 20, yawOff = 0;
static std::wstring hullPath = L"/Game/DC/Vehicles/SmallBoats/SM_FishingBoat_Hull";
static double nextAt = 0;
static Vec player; static double playerYaw = 0; static bool havePlayer = false;   // playerYaw in radians

static uint64_t rng = 0x9E3779B97F4A7C15ull;
static double rnd() {   // 0..1, xorshift64
    rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
    return (rng >> 11) * (1.0 / 9007199254740992.0);
}
static double between(double a, double b) { return b > a ? a + (b - a) * rnd() : a; }

// the engine bits
static uintptr_t cSMA = 0, fSetMesh = 0, fMove = 0, fScale = 0, fMobility = 0;
static int oSMC = -1, oMesh = -1, oLoc = -1, oRot = -1, oTel = -1, oScale = -1, oMob = -1;
static bool saidNoMesh = false;

static bool ready() {
    if (!cSMA) {
        cSMA = api->find_object("Class", "StaticMeshActor", "/Script/Engine");
        if (cSMA) {
            oSMC = off(cSMA, "StaticMeshComponent");
            if (oSMC < 0) oSMC = off(cSMA, "StaticMeshComponent0");
        }
        fSetMesh = api->find_object("Function", "SetStaticMesh", "StaticMeshComponent");
        if (fSetMesh) oMesh = off(fSetMesh, "NewMesh");
        fMove = api->find_object("Function", "K2_SetActorLocationAndRotation", "Actor");
        if (fMove) {
            oLoc = off(fMove, "NewLocation");
            oRot = off(fMove, "NewRotation");
            oTel = off(fMove, "bTeleport");
        }
        fScale = api->find_object("Function", "SetActorScale3D", "Actor");
        if (fScale) oScale = off(fScale, "NewScale3D");
        fMobility = api->find_object("Function", "SetMobility", "SceneComponent");
        if (fMobility) oMob = off(fMobility, "NewMobility");
    }
    return cSMA && oSMC >= 0 && fSetMesh && oMesh >= 0 && fMove && oLoc >= 0 && oRot >= 0 && oTel >= 0 && fScale &&
           oScale >= 0 && fMobility && oMob >= 0;
}

// A mesh actor with a mesh on it. The spawn transform is the FTransform (a quaternion, a translation and a scale).
static uintptr_t spawnMesh(uintptr_t mesh, double x, double y, double z, double yaw) {
    static uintptr_t fBegin = findFn("BeginDeferredActorSpawnFromClass", "GameplayStatics"),
                        fFinish = findFn("FinishSpawningActor", "GameplayStatics");
    if (!mesh || !fBegin || !fFinish || !ctxVeh.o) return 0;
    double h = yaw * PI / 360, q[4] = {0, 0, sin(h), cos(h)};
    double xf[12] = {q[0], q[1], q[2], q[3], x, y, z, 0, 1, 1, 1, 0};
    alignas(16) unsigned char p[0x100] = {0};
    memcpy(p + off(fBegin, "WorldContextObject"), &ctxVeh.o, 8);
    memcpy(p + off(fBegin, "ActorClass"), &cSMA, 8);
    memcpy(p + off(fBegin, "SpawnTransform"), xf, 96);
    p[off(fBegin, "CollisionHandlingOverride")] = 1;   // AlwaysSpawn
    api->process_event(gameplayCDO, fBegin, p);
    uintptr_t actor = get<uintptr_t>((uintptr_t)p + off(fBegin, "ReturnValue"));
    if (!actor) return 0;
    uintptr_t comp = get<uintptr_t>(actor + oSMC);
    if (comp) {
        alignas(16) unsigned char mp[0x20] = {0};
        memcpy(mp + oMesh, &mesh, 8);
        api->process_event(comp, fSetMesh, mp);
        alignas(16) unsigned char movable[0x10] = {0};
        movable[oMob] = 2;                   // ESceneComponentMobility::Movable: it has to move
        api->process_event(comp, fMobility, movable);
        neverCull(comp);                    // the map's cull volumes would drop it a little way off
    }
    alignas(16) unsigned char q2[0x100] = {0};
    memcpy(q2 + off(fFinish, "Actor"), &actor, 8);
    memcpy(q2 + off(fFinish, "SpawnTransform"), xf, 96);
    api->process_event(gameplayCDO, fFinish, q2);
    noCollision(actor);
    return actor;
}

static void moveTo(uintptr_t a, double x, double y, double z, double yaw) {
    if (!a) return;
    alignas(16) unsigned char p[0x200] = {0};
    double loc[3] = {x, y, z}, rot[3] = {0, yaw, 0};   // FRotator: pitch, yaw, roll, in degrees
    memcpy(p + oLoc, loc, 24);
    memcpy(p + oRot, rot, 24);
    p[oTel] = 1;
    if (!nanguard::okD("water traffic location", loc, 3) || !nanguard::okD("water traffic rotation", rot, 3)) return;
    api->process_event(a, fMove, p);
}

static void setScale(uintptr_t a, double s) {
    if (!a) return;
    alignas(16) unsigned char p[0x40] = {0};
    double v[3] = {s, s, s};
    memcpy(p + oScale, v, 24);
    api->process_event(a, fScale, p);
}

// The hull's size, and where it sits in the water: the mesh's own bounds, so the lamps can be put on it.
static void measure(uintptr_t hull, double base) {
    if (!fBounds) return;
    unsigned char b[0x60] = {0};   // bOnlyCollidingComponents = false: it has no collision
    api->process_event(hull, fBounds, b);
    Vec org, ext;
    memcpy(&org, b + oBOrg, 24);
    memcpy(&ext, b + oBExt, 24);
    boat.len = (ext.x > ext.y ? ext.x : ext.y) * 2;
    boat.wid = (ext.x > ext.y ? ext.y : ext.x) * 2;
    boat.high = ext.z * 2;
    // the bottom of the hull in the water: a tenth of its height under, the rest above
    boat.z += (base - boat.high * 0.1) - (org.z - ext.z);
}

// Where a nav lamp goes: 0 red (port), 1 green (starboard), 2 white (the masthead).
static void lampAt(int i, double& x, double& y, double& z) {
    double h = boat.yaw * PI / 180;
    double fwd[2] = {cos(h), sin(h)};          // the boat's nose
    double port[2] = {sin(h), -cos(h)};        // its left side (UE is left-handed, +Y right): the red light
    double side = (i == 0) ? 1 : -1;
    double along = (i == 2) ? boat.len * 0.25 : 0;
    double out = (i == 2) ? 0 : boat.wid * 0.45;
    double up = (i == 2) ? boat.high * 0.95 : boat.high * 0.55;
    x = boat.x + fwd[0] * along + port[0] * out * side;
    y = boat.y + fwd[1] * along + port[1] * out * side;
    z = boat.z + up;
}

static void despawn() {
    destroyActor(boat.hullR);   // alive() inside: never a call on a freed actor
    for (int i = 0; i < 3; i++) destroyActor(boat.lampR[i]);
    boat = Boat();
}

static bool landAtPoint(double x, double y) { return sea::base && landOver(x, y, nullptr); }

// One boat: its line passes the player at D, somewhere in front of them; it runs SpawnDistanceM to each side of that.
static bool spawn() {
    if (!ready() || !havePlayer || !alive(ctxVeh) || !sea::base) return false;
    double base = sea::base;
    if (player.z > base + 3000 || player.z < base - 62000) return false;   // the player is not at the sea
    if (!softload::ready(lifeWorldActor(), {hullPath, LAMP_PATH[0], LAMP_PATH[1], LAMP_PATH[2]})) return false;
    uintptr_t mesh = loadAsset(hullPath);
    if (!mesh) {
        if (!saidNoMesh) { saidNoMesh = true; MT_LOG("water traffic: the hull %ls is not there -- no traffic", hullPath.c_str()); }
        return false;
    }
    for (int t = 0; t < 4; t++) {   // a few tries: some lines cross land
        double D = between(minM, maxM) * 100, S = spawnM * 100;
        double a = playerYaw + between(-1.0, 1.0);          // the closest point: within ~57 deg of where they look
        double cx = player.x + cos(a) * D, cy = player.y + sin(a) * D;
        double side = rnd() < 0.5 ? 1 : -1;
        double rx = -sin(a) * side, ry = cos(a) * side;    // the line is square to the sight line
        double sx = cx - rx * S, sy = cy - ry * S;
        bool land = false;
        for (int k = 0; k <= 4 && !land; k++) land = landAtPoint(sx + rx * S * k / 2, sy + ry * S * k / 2);
        if (land) continue;
        uintptr_t hull = spawnMesh(mesh, sx, sy, base, 0);
        if (!hull) return false;
        boat = Boat();
        boat.hull = hull;
        boat.hullR = refOf(hull);
        boat.x = sx; boat.y = sy; boat.z = base;
        boat.dx = rx; boat.dy = ry;
        boat.yaw = atan2(ry, rx) * 180 / PI + yawOff;
        boat.limit = 2 * S;
        boat.landAt = now_s + 5;
        boat.live = true;
        measure(hull, base);
        moveTo(hull, boat.x, boat.y, boat.z, boat.yaw);
        for (int i = 0; i < 3; i++) {   // the nav lights: red to port, green to starboard, a white masthead
            uintptr_t lamp = spawnMesh(loadAsset(LAMP_PATH[i]), boat.x, boat.y, boat.z, boat.yaw);
            if (!lamp) continue;
            setScale(lamp, lampScale);
            boat.lamp[i] = lamp;
            boat.lampR[i] = refOf(lamp);
            double lx, ly, lz;
            lampAt(i, lx, ly, lz);
            moveTo(lamp, lx, ly, lz, boat.yaw);
        }
        MT_LOG("water traffic: a boat at %.0f %.0f, passing the player at %.0f m, %.0f m/s", sx, sy, D / 100, speed);
        return true;
    }
    return false;
}

// Where the player is, and which way they look (10 a second, from the tick).
static void notePlayer(uintptr_t pawn, uintptr_t veh) {
    uintptr_t who = pawn ? pawn : veh;
    havePlayer = enabled && who;
    if (!havePlayer) return;
    player = vec(who, fLoc);
    Vec f = vec(who, fFwd);
    playerYaw = atan2(f.y, f.x);
}

static void frame() {
    if (!enabled) {
        if (boat.live) despawn();
        return;
    }
    if (boat.live) {
        if (!alive(boat.hullR)) { despawn(); return; }
        double step = speed * 100 * dt;   // Speed is m/s, the world is cm
        boat.x += boat.dx * step;
        boat.y += boat.dy * step;
        boat.travelled += step;
        moveTo(boat.hull, boat.x, boat.y, boat.z, boat.yaw);
        for (int i = 0; i < 3; i++) {
            if (!alive(boat.lampR[i])) continue;
            double lx, ly, lz;
            lampAt(i, lx, ly, lz);
            moveTo(boat.lamp[i], lx, ly, lz, boat.yaw);
        }
        // land the spawn check missed (it was not streamed in yet): one trace 300 m ahead every 5 s
        if (now_s >= boat.landAt) {
            boat.landAt = now_s + 5;
            if (landAtPoint(boat.x + boat.dx * 30000, boat.y + boat.dy * 30000)) {
                MT_LOG("water traffic: land ahead -- the boat goes");
                despawn();
                return;
            }
        }
        if (boat.travelled > boat.limit) despawn();
        return;
    }
    if (!havePlayer || dt <= 0) return;
    if (nextAt == 0 || nextAt > now_s + ivMax + 1) {   // first frame, or the clock went back (a new world)
        rng ^= (uint64_t)GetTickCount64() * 0x2545F4914F6CDD1Dull;
        nextAt = now_s + between(ivMin, ivMax);
    }
    if (now_s < nextAt) return;
    nextAt = now_s + (spawn() ? between(ivMin, ivMax) : 60);   // no sea under the player / every line on land: in a minute
}

// The pump only runs the tick when there is something to do: the traffic is one of those things.
static bool wanted() { return enabled || boat.live; }

}  // namespace traffic
