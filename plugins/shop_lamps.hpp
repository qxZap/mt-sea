// Boat and dive shop lamps (29 Dec 2026, user: "lamps at the top make no light at all"): the buildings are placed in the levels with lamps that only glow. Each merchant near the player: the building over his
// head (its mesh by name), and its lights on that building. Every machine makes its own; nothing in the levels. Included by boater_town.cpp inside namespace boatertown.
namespace shoplamps {
static uintptr_t fAll, fTrace, fLoc, fToWorld, fKill; static uintptr_t cSMC; static int hComp = -1, oMesh = -1; static bool ok = false;
struct Lit { uintptr_t shop, host; };
static std::vector<Lit> lit;
static void init() {   // the plugin's thread
    fAll = api->find_object("Function", "GetAllActorsOfClass", "GameplayStatics"); fTrace = api->find_object("Function", "LineTraceSingle", "KismetSystemLibrary"); fLoc = api->find_object("Function", "K2_GetActorLocation", "Actor");
    fToWorld = api->find_object("Function", "K2_GetComponentToWorld", "SceneComponent"); fKill = api->find_object("Function", "K2_DestroyActor", "Actor");
    if (const uintptr_t h = api->find_object("ScriptStruct", "HitResult", "/Script/Engine")) hComp = off(h, "Component");
    cSMC = api->find_object("Class", "StaticMeshComponent", "/Script/Engine"); if (cSMC) oMesh = off(cSMC, "StaticMesh");
    ok = shoplight::init() && fAll && fTrace && fLoc && fToWorld && fKill && hComp >= 0 && oMesh >= 0;
}
static void tick(uintptr_t pawn) {   // game thread, every 2 s
    static ULONGLONG at = 0; if (!ok || GetTickCount64() - at < 4000) return; at = GetTickCount64();
    Vec me{}; call(pawn, fLoc, &me);
    lit.erase(std::remove_if(lit.begin(), lit.end(), [](const Lit& l) { if (alive(l.shop) && alive(l.host)) return false; unsigned char q[16] = {0}; if (alive(l.host)) call(l.host, fKill, q); return true; }), lit.end());   // a new world, or the merchant is gone
    for (const bool dive : {true, false}) {
        const uintptr_t cls = softload::resident(dive ? L"/Game/Objects/Item/Vendor/DiveShopStand01.DiveShopStand01_C" : L"/Game/Objects/Item/Vendor/BoatShopStand01.BoatShopStand01_C"); if (!cls) continue;
        static shoplight::Q q(fAll); q.set("WorldContextObject", pawn).set("ActorClass", cls).call(gameplayCDO);   // static: the engine reuses the array it made (garage_rule.hpp)
        struct { uintptr_t* d; int n, m; } arr{}; memcpy(&arr, q.b + off(fAll, "OutActors"), 16);
        for (int i = 0; i < arr.n && i < 64; i++) {
            const uintptr_t s = get<uintptr_t>((uintptr_t)(arr.d + i)); if (!alive(s) || std::any_of(lit.begin(), lit.end(), [&](const Lit& l) { return l.shop == s; })) continue;
            Vec p{}; call(s, fLoc, &p); if (hypot(p.x - me.x, p.y - me.y) > 12000 || fabs(p.z - me.z) > 5000) continue;
            shoplight::Q t(fTrace); t.set("WorldContextObject", pawn).set("Start", Vec{p.x, p.y, p.z + 230}).set("End", Vec{p.x, p.y, p.z + 700}).set("bTraceComplex", (uint8_t)1).set("bIgnoreSelf", (uint8_t)1).call(systemCDO);   // from over his head to the ceiling
            const int hit = off(fTrace, "OutHit"), no = t.b[off(fTrace, "ReturnValue")] && hit >= 0 ? get<int>((uintptr_t)t.b + hit + hComp, -1) : -1; const uintptr_t c = no > 0 ? api->object(no) : 0;   // a weak pointer: the object's number first
            const uintptr_t m = c && api->is_a(classOf(c), cSMC) ? get<uintptr_t>(c + oMesh) : 0; if (!m || objName(m) != (dive ? "SM_BT_DiveShop" : "SM_BT_FishingShop")) continue;   // no building of ours, or not loaded yet: the next look
            alignas(16) unsigned char w[0x80] = {0}; double xf[7]; call(c, fToWorld, w); memcpy(xf, w, sizeof xf);
            const uintptr_t h = dive ? shoplight::make(pawn, xf, shoplight::kDive) : shoplight::make(pawn, xf, shoplight::kBoat); if (!h) continue;
            lit.push_back({s, h}); MT_LOG("shop light: the %s shop at %.0f %.0f %.0f has its lamps on", dive ? "dive" : "boat", xf[4], xf[5], xf[6]);
        }
    }
}
}   // namespace shoplamps
