// Rental Grace -- part of plugins\mt_plugin_BoaterTown.dll since 15 Dec 2026 (was mt_plugin_RentalGrace.dll).
//
// A rented vehicle (UMTRentalComponent, Net_RentalTimeLeftSeconds counting down from Net_PaymentPeriodSeconds) is
// despawned by the game the moment its time runs out, with the player still in it -- a boat or sub at sea leaves
// them swimming (user, 23 Nov 2026). This keeps a rental alive while a player sits in it or is within NearMeters (100 m) of it:
//   1. under Threshold seconds left, rent it again through the game's own ServerRent(Vehicle, Net_Cost): the same
//      call and price as the dealer's Rent button;
//   2. if the game did not extend it (refused, no money), hold the clock at Threshold for as long as someone of ours
//      sits in it or stays near it. Once they are gone, the rental ends on its own a Threshold later, as vanilla would.
// An abandoned rental is left alone. Only acts where the game has authority (single player, listen/dedicated server):
// on a pure client the clock is the server's and our write does nothing, ServerRent goes to the server as normal.
//
// What the game itself does (disassembled 23 Nov 2026, 0.7.20 build of 16 Nov; UMTRentalComponent's tick):
//   time left (+0x118, Net_RentalTimeLeftSeconds) -= dt; at <= 0:
//     the renter's character is in the vehicle      -> it pays Net_Cost ("Rental") and the time is reset to the period;
//     else the renter's pawn is within 100 m, or the vehicle moves faster than mh.rental.preserveMoveSpeedThreshold
//       (200 cm/s)                                  -> kept, the clock goes negative;
//     else, once the clock is under -mh.rentalRemoveTimeSeconds (300) -> despawned ("abandoned rental").
// So the timer never takes an occupied rental. The user's despawns (Sea logs 22-23 Nov) all came with 3-9 min still
// on that clock, each with the player ejected or moved at the same second: something else ends them. This build logs
// every rental every 30 s and, when one ends, how (component gone, vehicle gone / EndPlay reason, where the player went)
// so the next game session names the cause.

#include <cmath>
#include <map>
#include <vector>
#include "../include/mt_plugin.hpp"

using namespace mt;
// 15 Dec 2026: linked into mt_plugin_BoaterTown.dll (the one plugin); its own namespace keeps Try/Seen apart from
// the other parts' types of the same name.
namespace rentalgrace {

static const wchar_t* INI = L"rental_grace.ini";
static float kThreshold = 30.f;
static bool kHold = false;
static bool kPay = true;
static double kNearCm = 10000;   // a player this close (any pawn: on foot, swimming, another vehicle) counts as using it

static uintptr_t cRental, cVeh, cPC, cSeat, fRent;
static int oVid = -1, oVehRental = -1, oRenterPC = -1, oPer = -1;
static int oLeft = -1, oCost = -1, oSeats = -1, oSeatChar = -1, oPawn = -1, oRoot = -1, oRelLoc = -1, pVeh = -1, pCost = -1, psize = 0;

struct Try { float leftAtTry; bool held; };
static std::map<uintptr_t, Try> tries;   // rental component -> what we did last; game thread only
static std::vector<uintptr_t> due;       // rental components under the threshold, from the scan thread
static SRWLOCK dueLock = SRWLOCK_INIT;

// Every rental we have seen, for the 30 s status line and the "ended" line. Game thread only.
struct Seen { uintptr_t v; int vIdx; std::string cls; long long id; float left; std::string use; DWORD lastLog; };
static std::map<uintptr_t, Seen> seen;

struct Vec { double x, y, z; };
// An actor's location: its root component's RelativeLocation, which is world space for an unattached root.
static bool where(uintptr_t a, Vec& out) {
    uintptr_t root = a ? get<uintptr_t>(a + oRoot) : 0;
    return root && rd(root + oRelLoc, &out, sizeof out);
}

// The player controllers, found by the scan thread (an object-table walk per rental would cost the game thread).
static std::vector<uintptr_t> pcs;
static std::vector<uintptr_t> pcsNext;

static bool alive(uintptr_t o, int idx) { return o && api->object(idx) == o; }

// The local players' pawns and where they are, for the log.
static std::string players() {
    std::string out; char b[160];
    for (uintptr_t o : pcs) {
        uintptr_t pawn = get<uintptr_t>(o + oPawn); Vec p{};
        if (pawn && where(pawn, p)) sprintf_s(b, "%s at %.0f %.0f %.0f; ", objName(classOf(pawn)).c_str(), p.x, p.y, p.z);
        else sprintf_s(b, "no pawn; ");
        out += b;
    }
    return out;
}

// How v is in use, for the log: "seated", "driving", "near 12 m", or "away 840 m".
static std::string useOf(uintptr_t v) {
    uintptr_t arr = get<uintptr_t>(v + oSeats); int n = get<int>(v + oSeats + 8), seated = 0;
    for (int i = 0; i < n && i < 64; i++)
        if (uintptr_t s = get<uintptr_t>(arr + 8ull * i)) if (get<uintptr_t>(s + oSeatChar)) seated++;
    Vec vp{}; double best = -1;
    bool driving = false;
    if (where(v, vp))
        for (uintptr_t o : pcs) {
            uintptr_t pawn = get<uintptr_t>(o + oPawn); Vec pp{};
            if (pawn == v) driving = true;
            if (pawn && where(pawn, pp)) {
                double d = sqrt((pp.x - vp.x) * (pp.x - vp.x) + (pp.y - vp.y) * (pp.y - vp.y) + (pp.z - vp.z) * (pp.z - vp.z)) / 100;
                if (best < 0 || d < best) best = d;
            }
        }
    char b[96];
    sprintf_s(b, "%d seated%s, nearest player %.0f m", seated, driving ? " (driving)" : "", best);
    return b;
}

static int __cdecl onEndPlay(uintptr_t obj, uintptr_t, void* parms, void*) {
    for (auto& [rc, s] : seen)
        if (s.v == obj)
            MT_LOG("%s #%lld: EndPlay reason %u (0 destroyed, 1 level change, 3 removed from world, 4 quit), rental clock %.0f s, %s | players: %s",
                   s.cls.c_str(), s.id, parms ? *(uint8_t*)parms : 255, s.left, s.use.c_str(), players().c_str());
    return 0;
}

static std::string fstr(uintptr_t at) {   // FString: TCHAR* data, int32 num (with the NUL)
    uintptr_t d = get<uintptr_t>(at); int n = get<int>(at + 8);
    if (!d || n <= 0 || n > 512) return "";
    std::wstring w(n, 0); rd(d, w.data(), n * 2);
    std::string out; for (wchar_t c : w) if (c) out += c < 128 ? (char)c : '?';
    return out;
}

// The moments a rental might end with: the player put out of a seat, respawned or teleported, a vehicle removed, a
// message shown. Logged with every rental's state, so the line that comes with a "RENTAL ENDED" names the trigger.
static int __cdecl onEvent(uintptr_t obj, uintptr_t func, void* parms, void*) {
    std::string fn = objName(func), extra;
    uintptr_t p = (uintptr_t)parms;
    char b[200] = "";
    bool isRentalVehicle = false;
    for (auto& [rc, s] : seen) if (s.v == obj) isRentalVehicle = true;
    if (fn == "MulticastSeatExit" || fn == "MulticastResetVehicle") {
        if (!isRentalVehicle) return 0;   // every vehicle's seats: only ours matter
        if (fn == "MulticastSeatExit") extra = fname(p);
    } else if (fn == "ClientRespawnCharacter" || fn == "ClientTeleportedCharacter") {
        Vec v{}; rd(p, &v, sizeof v); sprintf_s(b, "to %.0f %.0f %.0f", v.x, v.y, v.z); extra = b;
    } else if (fn == "ClientVehicleRemovedFromWorld") {
        sprintf_s(b, "vehicle id %lld", (long long)get<int64_t>(p)); extra = b;
    } else if (fn.find("LocalizedInternal") != std::string::npos) {
        extra = fstr(p) + " / " + fstr(p + 16);
    }
    if (seen.empty() && fn.find("Message") != std::string::npos) return 0;   // messages only matter with a rental out
    std::string st;
    for (auto& [rc, s] : seen) { sprintf_s(b, "%s #%lld clock %.0f s; ", s.cls.c_str(), s.id, get<float>(rc + oLeft)); st += b; }
    MT_LOG("event %s on %s %s | rentals: %s| players: %s", fn.c_str(), objName(classOf(obj)).c_str(), extra.c_str(),
           st.empty() ? "none " : st.c_str(), players().c_str());
    return 0;
}

// The player controller using v: its pawn is the vehicle (driving), sits in a seat, or is within NearMeters.
static uintptr_t occupantPC(uintptr_t v) {
    std::vector<uintptr_t> chars;
    uintptr_t arr = get<uintptr_t>(v + oSeats); int n = get<int>(v + oSeats + 8);
    for (int i = 0; i < n && i < 64; i++)
        if (uintptr_t s = get<uintptr_t>(arr + 8ull * i))
            if (uintptr_t c = get<uintptr_t>(s + oSeatChar)) chars.push_back(c);
    Vec vp{}; bool haveV = kNearCm > 0 && where(v, vp);
    if (chars.empty() && !haveV) return 0;
    for (uintptr_t o : pcs) {
        uintptr_t pawn = get<uintptr_t>(o + oPawn);
        if (pawn == v) return o;
        for (uintptr_t c : chars) if (c == pawn) return o;
        Vec pp{};
        if (haveV && pawn && where(pawn, pp)) {
            double dx = pp.x - vp.x, dy = pp.y - vp.y, dz = pp.z - vp.z;
            if (dx * dx + dy * dy + dz * dz < kNearCm * kNearCm) return o;
        }
    }
    return 0;
}

static void act(void*) {
    std::vector<uintptr_t> list;
    AcquireSRWLockExclusive(&dueLock); list.swap(due); pcs = pcsNext; ReleaseSRWLockExclusive(&dueLock);
    { std::vector<uintptr_t> live; for (uintptr_t o : pcs) if (alive(o, get<int>(o + L().obj_index))) live.push_back(o); pcs.swap(live); }
    DWORD now = GetTickCount();
    // the ones gone since the last look
    for (auto it = seen.begin(); it != seen.end();) {
        uintptr_t rc = it->first; Seen& s = it->second;
        bool rcAlive = api->object(get<int>(rc + L().obj_index)) == rc && classOf(rc) == cRental;
        bool vAlive = alive(s.v, s.vIdx);
        bool stillOn = rcAlive && vAlive && (oVehRental < 0 || get<uintptr_t>(s.v + oVehRental) == rc);
        if (stillOn) { ++it; continue; }
        MT_LOG("%s #%lld: RENTAL ENDED -- component %s, vehicle %s; last clock %.0f s, last seen %s | players now: %s",
               s.cls.c_str(), s.id, rcAlive ? "alive" : "gone", vAlive ? (rcAlive ? "alive, no longer pointing at it" : "alive") : "gone",
               s.left, s.use.c_str(), players().c_str());
        tries.erase(rc);
        it = seen.erase(it);
    }
    for (uintptr_t rc : list) {
        if (api->object(get<int>(rc + L().obj_index)) != rc) continue;
        uintptr_t v = outerOf(rc);
        if (!v || !api->is_a(classOf(v), cVeh)) continue;
        auto [it, fresh] = seen.try_emplace(rc, Seen{v, get<int>(v + L().obj_index), objName(classOf(v)),
                                                     oVid >= 0 ? (long long)get<int64_t>(v + oVid) : -1, 0, "", 0});
        Seen& s = it->second;
        s.left = get<float>(rc + oLeft); s.use = useOf(v);
        if (fresh || now - s.lastLog >= 30000) {
            s.lastLog = now;
            MT_LOG("%s #%lld: rental clock %.0f s (period %.0f, cost %lld), renter PC %s, %s",
                   s.cls.c_str(), s.id, s.left, oPer >= 0 ? get<float>(rc + oPer) : -1.f, (long long)get<int64_t>(rc + oCost),
                   oRenterPC >= 0 && get<uintptr_t>(rc + oRenterPC) ? "set" : "none", s.use.c_str());
        }
    }
    // Hold=0 (default): the game itself charges and renews an occupied rental at 0 (and keeps one within 100 m); holding
    // the clock at 30 s stopped that renewal, so the user rode for free (23 Nov). Only the logging above runs.
    if (!kHold) return;
    for (uintptr_t rc : list) {
        if (seen.find(rc) == seen.end() || get<float>(rc + oLeft) >= kThreshold) continue;
        if (api->object(get<int>(rc + L().obj_index)) != rc) continue;   // destroyed since the scan
        uintptr_t v = outerOf(rc);
        float left = get<float>(rc + oLeft);
        if (!v || left >= kThreshold) { tries.erase(rc); continue; }
        uintptr_t pc = occupantPC(v);
        if (!pc) { tries.erase(rc); continue; }   // nobody in it or near it: let it end
        auto it = tries.find(rc);
        if (it == tries.end() && kPay && fRent) {
            int64_t cost = get<int64_t>(rc + oCost);
            std::vector<uint8_t> buf(psize);
            memcpy(buf.data() + pVeh, &v, 8); memcpy(buf.data() + pCost, &cost, 8);
            api->process_event(pc, fRent, buf.data());
            float after = get<float>(rc + oLeft);
            MT_LOG("%s: %.0f s left, in use -> ServerRent(cost %lld): now %.0f s",
                   objName(classOf(v)).c_str(), left, (long long)cost, after);
            tries[rc] = {left, false};
            if (after > left + 1) { tries.erase(rc); continue; }
            it = tries.find(rc);
        }
        // not extended by the game (or paying is off): hold the clock while in use
        if (it == tries.end()) it = tries.emplace(rc, Try{left, false}).first;
        if (!it->second.held) MT_LOG("%s: holding the rental at %.0f s while in use", objName(classOf(v)).c_str(), kThreshold);
        it->second.held = true;
        float hold = kThreshold;
        wr(rc + oLeft, &hold, sizeof hold);
    }
}

static DWORD WINAPI run(LPVOID) {
    if (!api->wait_engine(INFINITE)) return 0;
    for (;;) {   // the classes load with the world
        if (api->stopping()) return 0;
        cRental = api->find_object("Class", "MTRentalComponent", "/Script/MotorTown");
        cVeh = api->find_object("Class", "MTVehicle", "/Script/MotorTown");
        cPC = api->find_object("Class", "PlayerController", "/Script/Engine");
        cSeat = api->find_object("Class", "MTSeatComponent", "/Script/MotorTown");
        fRent = api->find_object("Function", "ServerRent", "MotorTownPlayerController");
        if (cRental && cVeh && cPC && cSeat && api->game_thread_ready()) break;
        Sleep(2000);
    }
    oLeft = off(cRental, "Net_RentalTimeLeftSeconds"); oCost = off(cRental, "Net_Cost");
    oPer = off(cRental, "Net_PaymentPeriodSeconds"); oRenterPC = off(cRental, "Server_RenterPC");
    oVid = off(cVeh, "Net_VehicleId"); oVehRental = off(cVeh, "RentalComponent");
    oSeats = off(cVeh, "Seats"); oSeatChar = off(cSeat, "Net_Character");
    oPawn = off(api->find_object("Class", "Controller", "/Script/Engine"), "Pawn");
    oRoot = off(api->find_object("Class", "Actor", "/Script/Engine"), "RootComponent");
    oRelLoc = off(api->find_object("Class", "SceneComponent", "/Script/Engine"), "RelativeLocation");
    if (oRoot < 0 || oRelLoc < 0) { MT_LOG("no actor location offsets: seated players only"); kNearCm = 0; }
    if (fRent) {
        pVeh = off(fRent, "Vehicle"); pCost = off(fRent, "RentCost");
        psize = get<int>(fRent + L().struct_child_props + 8);
        if (pVeh < 0 || pCost < 0 || pVeh + 8 > psize || pCost + 8 > psize) { MT_LOG("ServerRent layout unknown: hold only"); fRent = 0; }
    }
    if (oLeft < 0 || oCost < 0 || oSeats < 0 || oSeatChar < 0 || oPawn < 0) {
        MT_LOG("FAILED: offsets left %x cost %x seats %x seatchar %x pawn %x -- off", oLeft, oCost, oSeats, oSeatChar, oPawn);
        return 0;
    }
    const char* ep[] = {"ReceiveEndPlay"};
    bool watching = api->watch_functions(ep, 1, onEndPlay, nullptr) != 0;
    const char* ev[] = {"ClientForceExitFromSeat", "ClientRespawnCharacter", "ClientTeleportedCharacter",
                        "ClientVehicleRemovedFromWorld", "ClientShowSystemMessageLocalizedInternal",
                        "ClientShowPopupMessageLocalizedInternal", "ClientShowErrorMessage", "ClientResetVehicleAt",
                        "MulticastSeatExit", "MulticastResetVehicle"};
    MT_LOG("event watch %s", api->watch_functions(ev, (int)(sizeof ev / sizeof *ev), onEvent, nullptr) ? "on" : "not registered");
    MT_LOG("EndPlay watch %s; offsets: clock +%x period +%x cost +%x renter +%x, vehicle rental +%x id +%x",
           watching ? "on" : "not registered", oLeft, oPer, oCost, oRenterPC, oVehRental, oVid);
    MT_LOG("Rental Grace ready: threshold %.0f s, near %.0f m, pay %d, ServerRent %s (vehicle +%x cost +%x of %d)",
           kThreshold, kNearCm / 100, kPay, fRent ? "found" : "missing", pVeh, pCost, psize);
    for (;;) {
        if (api->stopping()) return 0;
        Sleep(2000);
        // off the game thread: the object table walk is the slow part, and reads are guarded
        std::vector<uintptr_t> found, pcFound;
        for (int i = 0, n = api->num_objects(); i < n; i++) {
            uintptr_t o = api->object(i);
            if (!o || isCDO(o)) continue;
            if (api->is_a(classOf(o), cPC)) { pcFound.push_back(o); continue; }
            if (classOf(o) != cRental) continue;
            float left = get<float>(o + oLeft, 1e9f);
            found.push_back(o);   // every rental: the status log and the "ended" check want them all
        }
        static bool any = false;   // keep looking one more round after the last one goes, to log its end
        if (found.empty() && !any) continue;
        any = !found.empty();
        AcquireSRWLockExclusive(&dueLock); due.swap(found); pcsNext.swap(pcFound); ReleaseSRWLockExclusive(&dueLock);
        api->run_on_game_thread(act, nullptr);
    }
}

}  // namespace rentalgrace

// Started from sea.cpp's PluginInit (the one Boater Town plugin, 15 Dec 2026).
extern "C" int RentalGraceInit(const MtApi* a) {
    using namespace rentalgrace;
    if (!attach(a)) return 1;
    if (iniDisabled(INI)) return 0;
    kThreshold = (float)iniNum(INI, L"Rental", L"ThresholdSeconds", 30);
    if (kThreshold < 10) kThreshold = 10;   // the scan runs every 2 s: leave it room to act
    kNearCm = iniNum(INI, L"Rental", L"NearMeters", 100) * 100;
    kPay = iniInt(INI, L"Rental", L"PayToExtend", 1) != 0;
    kHold = iniInt(INI, L"Rental", L"Hold", 0) != 0;
    CloseHandle(CreateThread(nullptr, 0, run, nullptr, 0, nullptr));
    return 0;
}
