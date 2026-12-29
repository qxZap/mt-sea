// ---- deck controls on screen, and the dive air compressor (23 Dec 2026 c; panel rework 24 Dec 2026) ----
// 24 Dec rework (user: "pressing K doesn't do shit, it's just the ugly menu"; "the control unit, F on it doesn't do shit"):
//   F        the attachment's own interaction never reaches any hook in 0.7.21 (FISHING_DESIGN 22: Server_ToggleLight is
//            not called for an attachment press), so the Server_ToggleLight watch of 23 Dec c never fired. Now the local
//            interact key ([DeckPanel] UseKey, default F) is read directly: on foot within [DeckPanel] UseReach (3.5 m) of a
//            Deck Control Unit attachment (BP_BT_DeckControl) opens that boat's panel.
//   29 Dec   F opens only the unit he looks at (f_look.hpp, lookedAt): one decision for all of them, the weather radar included.
//   K        gone (round 4, 24 Dec night: "F is the only key"): F at one of our attachments (within 4.5 m) opens its page;
//            Esc and X close.
//   panel    an ECU-tuning-look window (colours of dc_work/deck_ui_design/deck_ui.html): title bar to drag, Back and X,
//            K / Esc close. Overview = the hull seen from above (its box from the boat's tune) with every attachment where
//            it sits, the unit's reach ([DeckPanel] UnitReach, 30 m = the game's own door-access range) dashed; out of
//            reach = grey and not operable; plus a list. A click opens the attachment's page: its controls as button
//            pairs (the lever's current side lit, locked ones say why), progress bars, no catch info.
//   action   MotorTownPlayerController.ServerSetDoorControl. Read from the 0.7.21 exe (24 Dec): its implementation
//            (exe+0x5cc2ac0) runs ValidateDoorAccess (exe+0x5d09d00): the door's owner must be a vehicle the player may
//            use (exe+0x5c76640) and the player's pawn within 30 m of the VEHICLE'S ORIGIN (exe+0x5cdaed0, constant 3000,
//            log "ValidateDoorAccess too far"). So a client further than 30 m from the boat's origin is refused: the panel
//            says so before sending. The authority still sets a refused lever directly (logged), as before.
// The dive air compressor (BP_BT_DiveCompressor, [Compressor] Class): a lever BTAIR_A ("start" / "stop"). While it runs,
// the LOCAL character within its hose ([Compressor] Reach, 3000 cm) wearing a tank suit breathes from it (suits.hpp
// BT_SuitsTopUpAir, every quarter second); the page shows that character's suit air (BT_SuitsAirOf).
// Drawing: AHUD.ReceiveDrawHUD watched, sub_dash.hpp's canvas functions (lines as filled bars, the engine's Roboto).
// Input while open: UI-only input mode with the mouse cursor, keys and the left button read with GetAsyncKeyState.
// Settings: boats.ini [DeckPanel] Key, UseKey, UseReach, UnitReach, Scale, TextScale, LeverAt; [Compressor] Class, Reach.
// shortcut: needs sub_dash's canvas functions; with [SubDash] Disabled=1 the panel draws nothing (logged).
// shortcut: the window has a fixed layout (no scrolling); more than ~7 attachments on one boat overflow the list card.
extern "C" int BT_SuitsTopUpAir(uintptr_t character);   // suits.hpp (sea.cpp; C linkage across the namespaces): 1 filled, 0 no tank suit, -1 oxygen not found
extern "C" double BT_SuitsAirOf(uintptr_t character);   // suits.hpp: the tank suit's air 0..1, -1 no tank suit / unknown

namespace deckui {
using subdash::Col;

static bool kRead = false, kOpen = false;
static int kUseKey = 'F', kUseKey2 = 'X';   // F opens, X (and Esc) close (round 4: no K)
static double kScale = 1, kText = 1, kReach = 3000, kUnitReach = 3000, kUseReach = 350, kAttReach = 450;   // kAttReach: F at an attachment (round 4)
static std::wstring kAirClass = L"BP_BT_DiveCompressor", kUnitClass = L"BP_BT_DeckControl";
// crane7 (user: a rented trawler must be usable): boat classes whose net crane counts as a Deck Control Unit while no unit
// is fitted (the dealer's copies come without one until the vehicle tables are rebuilt with the factory unit)
static std::wstring kBuiltInUnit = L"Boat_Trawler_Kd1_C";

static void say(const std::string& s);
static int vkOf(const std::wstring& k, int def) {
    if (k.empty()) return def;
    if (k.size() == 1 && iswalnum(k[0])) return towupper(k[0]);
    if ((k[0] == L'F' || k[0] == L'f') && k.size() <= 3) { const int n = _wtoi(k.c_str() + 1); if (n >= 1 && n <= 12) return VK_F1 + n - 1; }
    return def;
}
static void readIni() {
    if (kRead) return;
    kRead = true;
    kUseKey = vkOf(iniGet(INI, L"DeckPanel", L"UseKey"), 'F');
    kUseKey2 = vkOf(iniGet(INI, L"DeckPanel", L"UseKey2"), 'X');
    kScale = (std::max)(0.5, (std::min)(3.0, iniNum(INI, L"DeckPanel", L"Scale", 1)));
    kText = (std::max)(0.5, (std::min)(3.0, iniNum(INI, L"DeckPanel", L"TextScale", 1)));
    kUseReach = (std::max)(100.0, iniNum(INI, L"DeckPanel", L"UseReach", kUseReach));
    kUnitReach = (std::max)(300.0, iniNum(INI, L"DeckPanel", L"UnitReach", kUnitReach));
    if (auto w = iniGet(INI, L"Compressor", L"Class"); !w.empty()) kAirClass = w;
    if (auto w = iniGet(INI, L"DeckPanel", L"UnitClass"); !w.empty()) kUnitClass = w;
    if (auto w = iniGet(INI, L"DeckPanel", L"BuiltInUnit"); !w.empty()) kBuiltInUnit = w == L"none" ? L"" : w;
    kReach = (std::max)(300.0, iniNum(INI, L"Compressor", L"Reach", kReach));
    MT_LOG("deck controls: key 0x%02X opens the panel at a Deck Control Unit (%.1f m) or an attachment's page (%.1f m); Esc / 0x%02X close; "
           "unit reach %.0f m; dive air reach %.0f m", kUseKey, kUseReach / 100, kAttReach / 100, kUseKey2, kUnitReach / 100, kReach / 100);
}

// ---- the boats' gear, scanned every 2 s ----
struct Air { Ref veh{}, att{}; uintptr_t lever = 0; };
static std::vector<Air> airs;
static std::multimap<uintptr_t, Ref> units;   // boat -> its Deck Control Unit attachment actors (the trawler comes with one, a second may be fitted)
static std::multimap<uintptr_t, Ref> radars;  // boat -> its weather radars: mt_plugin_StormWeather opens them at F, the unit's list opens the same page

// ---- the panel's state ----
enum Kind { CRANE, ANCHOR, AIR, UNIT, RADAR };
struct Item { Kind kind; Ref act; Vec at; bool reach; int bi, ci; };   // at: boat-local cm; bi/ci: index into fishing::boats/cranes, anchor::as, airs
static std::vector<Item> items;
static Ref boat{};
static bool hasUnit = false;
static uintptr_t directAct = 0;          // the attachment he pressed F at himself: always in reach
static uintptr_t unitAct = 0;            // the Deck Control Unit he opened: only its reach counts, however many the boat has
static uintptr_t pageAct = 0;            // the open attachment page (its actor), 0 = overview
static double winX = -1, winY = -1, winW = 0, winH = 0;   // canvas px; -1 = centre it
static double canvasW = 1920, canvasH = 1080, mx = -1, my = -1;
static bool dragging = false; static double dragDX = 0, dragDY = 0;
enum { H_TITLE = 1, H_CLOSE, H_BACK, H_ITEM, H_CTL, H_RADAR };   // H_RADAR: the weather map (deck_radar.hpp)
struct Hit { double x0, y0, x1, y1; int what, arg; };
static std::vector<Hit> hits;
struct Ctl { uintptr_t door; float dir; std::string label, lock; std::vector<uintptr_t> also; std::vector<std::pair<uintptr_t, float>> more; };   // also: more levers sent the same way (Recover all); more: levers sent their own way (crane2 b: the tow depth presets)
static std::vector<Ctl> ctls;            // the open page's buttons, from the last draw
static std::string status, airLine;
static double statusAt = -1e9, airPct = -1;
struct Pending { uintptr_t door; float dir; double at; std::string label; double until; };
static std::vector<Pending> pend;
static std::string trouble; static bool tooShallow = false;   // the open net page: what stops the net now (fishing.hpp netTrouble)

static void say(const std::string& s) { status = s; statusAt = now_s; MT_LOG("deck controls: %s", s.c_str()); }

// ---- input mode: UI only with the cursor while open ----
static void inputMode(bool ui) {
    static uintptr_t lib = api->find_object("WidgetBlueprintLibrary", "Default__WidgetBlueprintLibrary", "/Script/UMG");
    const uintptr_t pc = fishing::localPC();
    if (!lib || !pc) return;
    if (uintptr_t f = findFn(ui ? "SetInputMode_UIOnlyEx" : "SetInputMode_GameOnly", "WidgetBlueprintLibrary")) {
        alignas(16) unsigned char a[64] = {0}; const int o = off(f, "PlayerController"), fl = off(f, "bFlushInput");
        if (o >= 0) memcpy(a + o, &pc, 8);
        if (fl >= 0) a[fl] = 1;
        if (const int ml = off(f, "InMouseLockMode"); ml >= 0) a[ml] = 2;   // LockAlways: the cursor stays in the window (24 Dec test: it left for the next monitor)
        api->process_event(lib, f, a);
    }
    // the camera turned with the mouse while open (24 Dec test): no look input while the panel is up
    if (uintptr_t f = findFn(ui ? "SetIgnoreLookInput" : "ResetIgnoreLookInput", "Controller")) { unsigned char a[8] = {1}; api->process_event(pc, f, a); }
}
// The mouse cursor (in game 24 Dec 13:37: opened with F, no cursor). bShowMouseCursor / bEnableClickEvents are bitfield
// bools: their (byte, mask) come from the FBoolProperty (mang_crowd.hpp's way: located once on PrimitiveComponent::
// bNeverDistanceCull, mask 8). While open they are re-written every frame; if something (the game's own interaction
// after the F press) clears the cursor bit, the UI input mode is set again (at most once a second, logged once).
static int boolField(uintptr_t cls, const char* name, uint8_t& mask) {
    static int at = -2;
    if (at == -2) {
        at = -1;
        uintptr_t prim = api->find_object("Class", "PrimitiveComponent", "/Script/Engine");
        uintptr_t fp = prim ? api->field(prim, "bNeverDistanceCull") : 0;
        uint8_t b[0xA0];
        if (fp && rd(fp, b, sizeof b))
            for (int k = 0x20; k + 4 <= (int)sizeof b; k++)
                if (b[k] == 1 && b[k + 1] == 0 && b[k + 2] == 8 && b[k + 3] == 8) { at = k; break; }
    }
    uintptr_t fp = cls ? api->field(cls, name) : 0;
    uint8_t q[4];
    if (at < 0 || !fp || !rd(fp + at, q, 4) || q[0] != 1 || !q[2] || (q[2] & (q[2] - 1))) return -1;
    mask = q[2];
    return api->field_offset(cls, name) + q[1];
}
static double openAt = -1e9;
static bool radarOn;   // deck_radar.hpp
static void cursorBits(bool on) {   // returns nothing; writes bShowMouseCursor, bEnableClickEvents, bEnableMouseOverEvents
    static uintptr_t cPC = api->find_object("Class", "PlayerController", "/Script/Engine");
    static uint8_t m[3] = {0, 0, 0};
    static const int o[3] = {boolField(cPC, "bShowMouseCursor", m[0]), boolField(cPC, "bEnableClickEvents", m[1]), boolField(cPC, "bEnableMouseOverEvents", m[2])};
    static bool told = false, toldReset = false;
    static double reAt = -1e9;
    if (!told) { told = true; MT_LOG("deck controls: cursor bits bShowMouseCursor %+d/%02X, click %+d/%02X, over %+d/%02X", o[0], m[0], o[1], m[1], o[2], m[2]); }
    const uintptr_t pc = fishing::localPC();
    if (!pc) return;
    for (int i = 0; i < 3; i++) {
        if (o[i] < 0) continue;
        const uint8_t b = get<uint8_t>(pc + o[i]), want = on ? (uint8_t)(b | m[i]) : (uint8_t)(b & ~m[i]);
        if (i == 0 && on && !(b & m[0]) && now_s - openAt > 0.2 && now_s - reAt > 1) {   // someone cleared it: input mode again
            reAt = now_s; inputMode(true);
            if (!toldReset) { toldReset = true; MT_LOG("deck controls: the game cleared bShowMouseCursor while the panel was open -- set again"); }
        }
        if (want != b) wr(pc + o[i], &want, 1);
    }
}
// crane2 (user: Esc closed the panel AND opened the game's menu): while the panel is open the game window's Esc messages
// are swallowed by a window subclass (the game reads keys from WM_KEYDOWN; GetAsyncKeyState, which closes the panel, still
// sees the key). Installed on open, removed by the tick after closing if it is still the outermost one (else it stays as a pass-through).
// 29 Dec: X too, it closes the panel AND was the game's X (the hold hatch opened, the attachment editor came up)
// 28 Dec: the press that closed the panel stays ours until it is let go -- the tick sees Esc before the game reads its message
static WNDPROC escOld = nullptr; static HWND escWnd = nullptr; static bool eatEsc = false; static double eatAt = 0;
static LRESULT CALLBACK escProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    static bool xAte = false;   // the game acts on the RELEASE of X: ours when the press was ours, the game's otherwise (or it takes the key for held)
    if (m == WM_KEYUP && w == (WPARAM)kUseKey2) { if (!xAte) return CallWindowProcW(escOld, h, m, w, l); xAte = eatEsc = false; return 0; }
    if (m == WM_KEYDOWN && w == (WPARAM)kUseKey2 && (kOpen || eatEsc)) xAte = true;
    if ((kOpen || eatEsc) && ((m == WM_KEYDOWN || m == WM_KEYUP) && (w == VK_ESCAPE || w == (WPARAM)kUseKey2) || m == WM_CHAR && w == 27)) { if (m == WM_KEYUP) eatEsc = false; return 0; }
    return CallWindowProcW(escOld, h, m, w, l);
}
static void escHook(bool on) {
    if (on && !escWnd) {
        HWND h = GetForegroundWindow(); DWORD pid = 0; GetWindowThreadProcessId(h, &pid);
        if (!h || pid != GetCurrentProcessId()) return;
        escOld = (WNDPROC)SetWindowLongPtrW(h, GWLP_WNDPROC, (LONG_PTR)escProc);
        if (escOld) { escWnd = h; MT_LOG("deck controls: Esc is the panel's while it is open"); }
    } else if (!on && escWnd) {
        if (IsWindow(escWnd) && (WNDPROC)GetWindowLongPtrW(escWnd, GWLP_WNDPROC) == escProc) { SetWindowLongPtrW(escWnd, GWLP_WNDPROC, (LONG_PTR)escOld); escWnd = nullptr; }
    }
}
static void setOpen(bool on) {
    if (on == kOpen) return;
    kOpen = on; dragging = false; openAt = now_s; radarOn = false;
    if (on) escHook(true);
    inputMode(on);
    cursorBits(on);
    MT_LOG("deck controls: %s", on ? ("open on " + objName(classOf(boat.o)) + (hasUnit ? " (unit)" : " (one attachment)")).c_str() : "closed");
}

// ---- which boat: the one driven, else the one whose hull box (+margin) the character stands in ----
static bool inBox(uintptr_t v, const Vec& at, double m) {
    const Vec l = fishing::toLocal(fishing::frameOf(v), at);
    const Tune T = tuneFor(classOf(v));
    return T.hull ? l.x > T.lo.x - m && l.x < T.hi.x + m && l.y > T.lo.y - m && l.y < T.hi.y + m && l.z > T.lo.z - m && l.z < T.hi.z + m + 300
                  : dot(l, l) < (3000.0 + m) * (3000.0 + m);
}
static bool stillAboard() {   // the open panel stays while you drive the boat or stand within its box + 15 m
    const uintptr_t p = gLocalPawn;
    if (!p || !alive(boat)) return false;
    if (api->is_a(classOf(p), cVeh)) return p == boat.o;
    return inBox(boat.o, vec(p, fLoc), 1500);
}

// ---- running a control: the game's door control, checked a moment later ----
struct Later { double at; Ctl c; };
static std::vector<Later> later;
static void act(const Ctl& c) {
    if (c.label == "Release catch" && fishing::leverOn(c.door)) {   // fishing.hpp releases on E switching ON: off first, on a moment later
        Ctl off_ = c; off_.dir = -1; off_.label = "Release catch (reset)"; later.push_back({now_s + 0.5, c}); act(off_); return;
    }
    static uintptr_t f = findFn("ServerSetDoorControl", "MotorTownPlayerController");
    const uintptr_t pc = fishing::localPC();
    const bool auth = fishing::authority();
    if (auth && c.door) {
        // the authority sets the lever at once; the guests are told (fishing.hpp leverSync)
        fishing::setLever(c.door, c.dir > 0);
        for (uintptr_t d : c.also) if (d && fishing::leverOn(d) != (c.dir > 0)) fishing::setLever(d, c.dir > 0);
        for (auto& m : c.more) if (m.first) fishing::setLever(m.first, m.second > 0);
        say(c.label);
        return;
    }
    if (!f || !pc || !c.door) { say("cannot send: no door control function or player controller"); return; }
    if (!auth && gLocalPawn && gLocalPawn != boat.o) {   // ValidateDoorAccess: the pawn within 30 m of the boat's origin
        const Vec d = vec(gLocalPawn, fLoc) + vec(boat.o, fLoc) * -1;
        const double m = sqrt(dot(d, d)) / 100;
        if (m > 29.5) { char b[200]; snprintf(b, sizeof b, "Too far from the boat's centre (%.0f m, the game allows 30 m): move toward the middle or the helm.", m); say(b); return; }
    }
    alignas(16) unsigned char q[0x20] = {0};
    memcpy(q + off(f, "Door"), &c.door, 8); memcpy(q + off(f, "Control"), &c.dir, 4);
    api->process_event(pc, f, q);
    for (auto& m : c.more) if (m.first && fishing::leverOn(m.first) != (m.second > 0)) {   // the tow depth: each lever its own way
        alignas(16) unsigned char r[0x20] = {0};
        memcpy(r + off(f, "Door"), &m.first, 8); memcpy(r + off(f, "Control"), &m.second, 4);
        api->process_event(pc, f, r);
    }
    for (uintptr_t d : c.also) {   // Recover all: the single steps go off too, or a step lever left on keeps its part out (fishing.hpp: targets are step OR all)
        if (!d || fishing::leverOn(d) == (c.dir > 0)) continue;   // 27 Dec: "Full deploy" sent only the arm from a client
        memcpy(q + off(f, "Door"), &d, 8); api->process_event(pc, f, q);
        pend.push_back({d, c.dir, now_s + 0.2, c.label, now_s + 4});
    }
    pend.push_back({c.door, c.dir, now_s + 0.2, c.label, now_s + 4});
    say(c.label + " ...");
}
static void checkPending() {   // a guest: the host's word on each press (fishing.hpp onBoatState)
    for (auto it = pend.begin(); it != pend.end();) {
        if (now_s < it->at) { ++it; continue; }
        const bool live = fishing::leverSt(it->door) != nullptr;   // the lever may have gone with its attachment
        if (live && fishing::leverOn(it->door) != (it->dir > 0)) {
            if (now_s < it->until) { it->at = now_s + 0.2; ++it; continue; }
            if (it->label == "Release catch") { it = pend.erase(it); continue; }   // the host puts this lever back at once: its state says nothing (29 Dec: "refused" with three sacks on the deck)
            say(it->label + (bnet.linked ? ": refused. The owner decides who may use it (party?), and only within 30 m."
                                         : ": no answer. The host needs the same version of this mod."));
        } else if (live) say(it->label + ": done");
        it = pend.erase(it);
    }
}

// ---- the dive air compressor: lever, controls, and the local diver's air ----
static double airScan = -1e9, airAt = -1e9;
static void airScanBoats(bool auth) {
    using namespace fishing;
    std::vector<Air> next;
    const std::string want(kAirClass.begin(), kAirClass.end()), unit(kUnitClass.begin(), kUnitClass.end());
    units.clear(); radars.clear();
    for (const Ref& v : listed) {
        if (!alive(v) || onDisplay(v.o)) continue;
        Air a; a.veh = v;
        struct Arr { uintptr_t data; int num, max; };
        const Arr at = get<Arr>(v.o + oAttParts);
        for (int i = 0; at.data && i < at.num && i < 16; i++) {
            const uintptr_t comp = get<uintptr_t>(at.data + 8ull * i), act = comp ? get<uintptr_t>(comp + oChild) : 0;
            if (!act) continue;
            const std::string n = objName(classOf(act));
            if (n.find(unit) != std::string::npos) units.insert({v.o, fishing::refOf(act)});
            if (n.find(want) != std::string::npos) a.att = fishing::refOf(act);
            if (n.find("BP_BT_WeatherRadar") != std::string::npos) radars.insert({v.o, fishing::refOf(act)});
        }
        // shortcut: the built-in unit IS the crane actor (same marker spot on the overview); a fitted unit takes over
        if (!units.count(v.o) && !kBuiltInUnit.empty() && objName(classOf(v.o)) == std::string(kBuiltInUnit.begin(), kBuiltInUnit.end()))
            for (const auto& fb : fishing::boats) if (fb.veh.o == v.o && !fb.cranes.empty() && alive(fb.cranes[0].actor)) units.insert({v.o, fb.cranes[0].actor});
        uintptr_t stray = 0;
        CompsParm q = {cDoor, 0, 0, 0};
        api->process_event(v.o, fCompsByClass, &q);
        for (int i = 0; q.data && i < q.num && i < 256; i++) {
            const uintptr_t d = get<uintptr_t>(q.data + 8ull * i);
            if (!d || sockOf(d) != "BTAIR_A") continue;
            if (a.att.o && !a.lever) { a.lever = d; dressLever(d); } else stray = d;
        }
        if (auth && stray) { killComp(stray); MT_LOG("dive air: lever of %s removed (no compressor fitted)", objName(classOf(v.o)).c_str()); }
        if (auth && a.att.o && !a.lever) {
            a.lever = addLever(v.o, vec(a.att.o, fLoc), "BTAIR_A");
            MT_LOG("dive air: lever BTAIR_A %s %s", a.lever ? "added to" : "could NOT be added to", objName(classOf(v.o)).c_str());
        }
        std::vector<PanelCtl> c;
        if (a.lever) c = {{"Dive air compressor: start", a.lever, 1.f}, {"Dive air compressor: stop", a.lever, -1.f}};
        panelSet(v.o, "air", c, auth);
        if (a.att.o) next.push_back(a);
    }
    airs.swap(next);
}
static void airTick() {
    static bool toldSuit = false, onAir = false;
    airLine.clear();
    const uintptr_t p = gLocalPawn;
    airPct = p && !api->is_a(classOf(p), cVeh) ? BT_SuitsAirOf(p) : -1;
    if (!p || api->is_a(classOf(p), cVeh)) { onAir = false; return; }
    const Vec me = vec(p, fLoc);
    double best = 1e18; bool running = false;
    for (const Air& a : airs) {
        if (!alive(a.att) || !fishing::leverOn(a.lever)) continue;
        running = true;
        const Vec d = vec(a.att.o, fLoc) + me * -1;
        best = (std::min)(best, sqrt(dot(d, d)));
    }
    if (!running) { onAir = false; return; }
    char b[128];
    if (best > kReach) { snprintf(b, sizeof b, "%.0f m from the compressor (hose %.0f m)", best / 100, kReach / 100); airLine = b; onAir = false; return; }
    const int r = BT_SuitsTopUpAir(p);
    if (r == 0 && !toldSuit) { toldSuit = true; fishing::notice("Dive air: put on a tank suit (Scuba, Tech Diver or Rebreather) to breathe from the compressor's hose."); }
    snprintf(b, sizeof b, r > 0 ? "On the hose, %.0f m from the compressor" : "Within the hose (%.0f m) -- needs a tank suit", best / 100); airLine = b;
    if (r > 0 && !onAir) MT_LOG("dive air: the local diver breathes from a compressor %.0f m away", best / 100);
    onAir = r > 0;
}

// ---- the open boat's attachments, rebuilt every frame while open ----
static bool radarThere();   // deck_radar.hpp
static void buildItems() {
    items.clear();
    if (!alive(boat)) return;
    const fishing::Frame F = fishing::frameOf(boat.o);
    auto add = [&](Kind k, const Ref& a, int bi, int ci) { if (alive(a)) items.push_back({k, a, fishing::toLocal(F, vec(a.o, fLoc)), true, bi, ci}); };
    for (int i = 0; i < (int)fishing::boats.size(); i++) if (fishing::boats[i].veh.o == boat.o)
        for (int j = 0; j < (int)fishing::boats[i].cranes.size(); j++) add(CRANE, fishing::boats[i].cranes[j].actor, i, j);
    for (int i = 0; i < (int)anchor::as.size(); i++) if (anchor::as[i].veh.o == boat.o) add(ANCHOR, anchor::as[i].att, i, 0);
    for (int i = 0; i < (int)airs.size(); i++) if (airs[i].veh.o == boat.o) add(AIR, airs[i].att, i, 0);
    const auto [w0, w1] = radars.equal_range(boat.o);
    if (radarThere()) for (auto w = w0; w != w1; ++w) add(RADAR, w->second, 0, 0);
    Vec at{}; double nearest = 1e18;                                 // where the unit he uses stands; opened at an attachment's own page: the unit nearest to him
    const auto [u0, u1] = units.equal_range(boat.o);
    {
        const uintptr_t me = gLocalPawn; const Vec my = me ? vec(me, fLoc) : Vec{}; Ref used{};
        for (auto u = u0; u != u1; ++u) if (alive(u->second)) {
            const Vec w = vec(u->second.o, fLoc), d = w + my * -1; const double q = u->second.o == unitAct ? -1 : dot(d, d);
            if (q < nearest) { nearest = q; at = w; used = u->second; }
        }
        hasUnit = used.o != 0; if (hasUnit) add(UNIT, used, 0, 0);
    }
    if (hasUnit) {
        for (Item& it : items) {
            const Vec p = vec(it.act.o, fLoc);
            it.reach = it.kind == UNIT || it.act.o == directAct || [&] { const Vec d = p + at * -1; return dot(d, d) <= kUnitReach * kUnitReach; }();
        }
    } else for (Item& it : items) it.reach = it.act.o == pageAct;   // no unit: only the attachment it was opened at
}
// the indexes are from buildItems (tick); fishing / anchor rescans can reshuffle their vectors before the HUD draws
static bool okItem(const Item& it) {
    if (it.kind == CRANE) return it.bi < (int)fishing::boats.size() && it.ci < (int)fishing::boats[it.bi].cranes.size() && fishing::boats[it.bi].cranes[it.ci].actor.o == it.act.o;
    if (it.kind == ANCHOR) return it.bi < (int)anchor::as.size() && anchor::as[it.bi].att.o == it.act.o;
    if (it.kind == AIR) return it.bi < (int)airs.size() && airs[it.bi].att.o == it.act.o;
    return true;
}
static const Item* pageItem() { for (const Item& it : items) if (it.act.o == pageAct && it.kind != UNIT && it.kind != RADAR && okItem(it)) return &it; return nullptr; }
static const char* kindName(Kind k) { return k == CRANE ? "Net crane" : k == ANCHOR ? "Anchor" : k == AIR ? "Dive air compressor" : k == RADAR ? "Weather Radar" : "Deck Control Unit"; }
static std::string itemName(const Item& it) {
    if (it.kind == CRANE) {
        const int n = it.ci + 1, all = (int)fishing::boats[it.bi].cranes.size();
        const int kd = fishing::boats[it.bi].cranes[it.ci].kind;
        std::string s = kd == 2 ? "Roll net" : kd == 1 ? "Big net crane" : "Net crane";
        return all > 1 ? s + " " + std::to_string(n) : s;
    }
    if (it.kind == ANCHOR) { const char z = anchor::as[it.bi].size; return std::string("Anchor ") + (z == 'S' ? "(small)" : z == 'L' ? "(large)" : "(medium)"); }
    return kindName(it.kind);
}
static std::string itemState(const Item& it) {
    if (!it.reach) return "out of the unit's reach";
    if (it.kind == CRANE) {
        const auto& c = fishing::boats[it.bi].cranes[it.ci];
        return c.openK >= 0.999 ? "net open" : c.lowK > 0.001 || c.openK > 0.001 ? "net in the water" : c.kind == 2 ? (c.fill > 0.01 ? "catch on deck" : "net on the drum") : c.armK >= 0.999 ? "arm out" : c.armK > 0.001 ? "moving" : "stowed";
    }
    if (it.kind == ANCHOR) return anchor::kPhase[anchor::as[it.bi].ph];
    if (it.kind == AIR) return fishing::leverOn(airs[it.bi].lever) ? "running" : "stopped";
    return it.kind == RADAR ? "weather map" : "";
}
// F: the one unit the player looks at (f_look.hpp), over all our units on boats and the caller's own (`extra`), or 0
static bool wallBetween(const flook::P& a, const flook::P& b, uintptr_t unit) {
    const uintptr_t ign[2] = {gLocalPawn, unit}; struct { const uintptr_t* d; int n, m; } list{ign, 2, 2};
    alignas(16) unsigned char q[0x400] = {0};
    memcpy(q + pTrCtx, &gLocalPawn, 8); memcpy(q + pTrStart, &a, 24); memcpy(q + pTrEnd, &b, 24);
    if (pTrCh >= 0) q[pTrCh] = 0;           // Visibility
    if (pTrCx >= 0) q[pTrCx] = 1;
    if (pTrIgnore >= 0) memcpy(q + pTrIgnore, &list, sizeof list);
    api->process_event(kslCDO, fTrace, q);
    return q[pTrRet] != 0;
}
static uintptr_t lookedAt(const uintptr_t* extra, int n) {
    static uintptr_t cSM = api->find_object("Class", "StaticMeshComponent", "/Script/Engine"), fRot = findFn("GetCameraRotation", "PlayerCameraManager"), fLB = findFn("GetLocalBounds", "StaticMeshComponent"),
        fXf = findFn("K2_GetComponentToWorld", "SceneComponent"), fVis = findFn("IsVisible", "SceneComponent");
    static const int oMin = fLB ? off(fLB, "Min") : -1, oMax = fLB ? off(fLB, "Max") : -1, oXf = fXf ? off(fXf, "ReturnValue") : -1;
    const uintptr_t me = gLocalPawn;
    if (!me || api->is_a(classOf(me), cVeh) || !fRot || !fCamLoc || !alive(camMgr) || !lifeTraceReady()) return 0;
    auto P = [](const Vec& v) { return flook::P{v.x, v.y, v.z}; };
    const flook::P eye = P(vec(camMgr.o, fCamLoc)), head = P(vec(me, fLoc) + Vec{0, 0, 60}); const Vec ro = vec(camMgr.o, fRot);
    const double D = 0.017453292519943295; const flook::P dir{cos(ro.x * D) * cos(ro.y * D), cos(ro.x * D) * sin(ro.y * D), sin(ro.x * D)};
    std::vector<flook::Box> boxes;
    auto add = [&](uintptr_t act, double reach) {
        const flook::P at = P(vec(act, fLoc));
        if (flook::len(at - head) > 3500) return;                    // a big crane reaches far from its own origin
        const size_t before = boxes.size();
        CompsParm q = {cSM, 0, 0, 0}; if (cSM) api->process_event(act, fCompsByClass, &q);
        for (int i = 0; q.data && i < q.num && i < 64 && oMin >= 0 && oMax >= 0 && oXf >= 0; i++) {
            const uintptr_t c = get<uintptr_t>(q.data + 8ull * i); if (!c) continue;
            if (fVis) { unsigned char v[8] = {0}; api->process_event(c, fVis, v); if (!v[0]) continue; }
            alignas(16) unsigned char b[0x80] = {0}, t[0x100] = {0}; Vec lo, hi, w, sc; double r[4];
            api->process_event(c, fLB, b); memcpy(&lo, b + oMin, 24); memcpy(&hi, b + oMax, 24);
            api->process_event(c, fXf, t); memcpy(r, t + oXf, 32); memcpy(&w, t + oXf + 32, 24); memcpy(&sc, t + oXf + 64, 24);
            if (!(hi.x > lo.x)) continue;                            // no mesh
            auto turn = [&](flook::P v) {                            // v turned by the quaternion r
                const flook::P u{r[0], r[1], r[2]}; auto x = [](flook::P a, flook::P b) { return flook::P{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; };
                const flook::P k = x(u, v) * 2; return v + k * r[3] + x(u, k); };
            boxes.push_back({act, reach, P(w) + turn({(lo.x + hi.x) / 2 * sc.x, (lo.y + hi.y) / 2 * sc.y, (lo.z + hi.z) / 2 * sc.z}), {turn({1, 0, 0}), turn({0, 1, 0}), turn({0, 0, 1})},
                             {fabs((hi.x - lo.x) / 2 * sc.x), fabs((hi.y - lo.y) / 2 * sc.y), fabs((hi.z - lo.z) / 2 * sc.z)}});
        }
        if (boxes.size() == before) boxes.push_back({act, reach, at + flook::P{0, 0, 25}, {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}, {25, 25, 25}});
    };
    std::map<uintptr_t, double> all;                                 // unit -> reach; the control unit first: it may be a crane as well
    for (auto& u : units) if (alive(u.second)) all.insert({u.second.o, kUseReach});
    for (auto& b : fishing::boats) for (auto& c : b.cranes) if (alive(c.actor)) all.insert({c.actor.o, kAttReach});
    for (auto& a : anchor::as) if (alive(a.att)) all.insert({a.att.o, kAttReach});
    for (auto& a : airs) if (alive(a.att)) all.insert({a.att.o, kAttReach});
    for (auto& r : radars) if (alive(r.second)) all.insert({r.second.o, 350});
    for (int i = 0; i < n; i++) all.insert({extra[i], 350});
    for (auto& a : all) add(a.first, a.second);
    return flook::pick(boxes, eye, dir, head, wallBetween);
}
static uintptr_t boatOf(uintptr_t unit, bool& whole) {              // the boat an own unit is on; whole = it is the Deck Control Unit
    whole = true; for (auto& u : units) if (u.second.o == unit) return u.first;
    whole = false;
    for (auto& b : fishing::boats) for (auto& c : b.cranes) if (c.actor.o == unit) return b.veh.o;
    for (auto& a : anchor::as) if (a.att.o == unit) return a.veh.o;
    for (auto& a : airs) if (a.att.o == unit) return a.veh.o;
    return 0;
}
static void openOn(uintptr_t v, uintptr_t page, uintptr_t unit = 0) {
    unitAct = unit; directAct = page;
    boat = {get<int>(v + L().obj_index), v}; pageAct = page;
    buildItems();
    setOpen(true);
}

// ---- drawing helpers (canvas px; colours given as sRGB hex, the canvas takes linear) ----
static Col hx(uint32_t rgb, float a = 1) {
    auto ch = [](uint32_t v) { return (float)pow(v / 255.0, 2.2); };
    return Col{ch(rgb >> 16 & 255), ch(rgb >> 8 & 255), ch(rgb & 255), a};
}
static const Col C_PANEL = hx(0x181a1e), C_CARD = hx(0x303338), C_WELL = hx(0x141518), C_BTN = hx(0x4b4d55), C_BTNH = hx(0x5a5d66),
                 C_ACC = hx(0xd08635), C_KNOB = hx(0xffa638), C_TXT = hx(0xf2f3f5), C_DIM = hx(0xb4b8c0), C_FAINT = hx(0x7c8088),
                 C_LOCK = hx(0x26282d), C_LOCKT = hx(0x6b6f77), C_BLUE = hx(0x5aa8ff), C_RED = hx(0xc2453a), C_HULL = hx(0x2a2d33),
                 C_EDGE = hx(0xa9aeb6), C_TRACK = hx(0x595d65), C_NOTE = hx(0xe8a35a), C_ROW = hx(0x2a2c31), C_ROWH = hx(0x3b3e44),
                 C_SHADOW{0, 0, 0, 0.45f};
static double K = 1;   // canvas px per design px (1080p)
static bool over(double x0, double y0, double x1, double y1) { return mx >= x0 && mx <= x1 && my >= y0 && my <= y1; }
// K2_DrawLine's thick line has square caps reaching thickness/2 past each end (in game 24 Dec 13:37: every card came out
// its own height too wide), so a box is a line along its longer side, shortened by half the thickness at each end
static void rect(double x0, double y0, double x1, double y1, Col c) {
    const double w = x1 - x0, h = y1 - y0;
    if (w <= 0 || h <= 0) return;
    if (w >= h) subdash::line(x0 + h / 2, (y0 + y1) / 2, (std::max)(x1 - h / 2, x0 + h / 2 + 0.01), (y0 + y1) / 2, h, c);
    else subdash::line((x0 + x1) / 2, y0 + w / 2, (x0 + x1) / 2, (std::max)(y1 - w / 2, y0 + w / 2 + 0.01), w, c);
}
static void rrect(double x0, double y0, double x1, double y1, double r, Col c) {   // opaque colours only: the pieces overlap
    r = (std::min)(r, (std::min)(x1 - x0, y1 - y0) / 2);
    rect(x0 + r, y0, x1 - r, y1, c); rect(x0, y0 + r, x0 + r, y1 - r, c); rect(x1 - r, y0 + r, x1, y1 - r, c);
    subdash::disc(x0 + r, y0 + r, r, c, 12); subdash::disc(x1 - r, y0 + r, r, c, 12); subdash::disc(x0 + r, y1 - r, r, c, 12); subdash::disc(x1 - r, y1 - r, r, c, 12);
}
// maxW > 0: cut to about that many px (~7 px a character at z 1; shortcut: an estimate, not measured)
static void txt(const char* s, double x, double y, double sc, Col c, bool centre = false, double maxW = 0) {
    using namespace subdash;
    if (!font || !*s) return;
    const double z = sc * K * kText * 1.6;   // Roboto at scale 1 is ~13 px tall: x1.6 gives the mockup's sizes
    const int cap = maxW > 0 ? (std::max)(4, (int)(maxW / (7 * z))) : 199;
    wchar_t w[200]; int n = 0;
    for (; s[n] && n < 199 && n < cap; n++) w[n] = (unsigned char)s[n];
    if (s[n] && n >= 3 && n == cap) w[n - 1] = w[n - 2] = w[n - 3] = L'.';
    w[n] = 0;
    Buf p; p.set(pX_Font, font); p.set(pX_Text, FStr{w, n + 1, n + 1}); p.set(pX_Pos, V2{x, y}); p.set(pX_Scale, V2{z, z});
    p.set(pX_Col, c); p.set(pX_Kern, 0.0f); p.set(pX_Sh, Col{0, 0, 0, 0}); p.set(pX_ShOff, V2{0, 0});
    p.set(pX_CX, centre); p.set(pX_CY, true); p.set(pX_Out, false); p.set(pX_OutC, Col{0, 0, 0, 1});
    api->process_event(canvas, fText, p.b);
}
static void hit(double x0, double y0, double x1, double y1, int what, int arg = 0) { hits.push_back({x0, y0, x1, y1, what, arg}); }
// a button; returns nothing, registers its hit. style: 0 normal, 1 lit (the lever's side), 2 locked
static void button(double x0, double y0, double x1, double y1, const char* label, int style, int what, int arg, double sc = 0.8) {
    const bool h = over(x0, y0, x1, y1);
    const Col bg = style == 1 ? C_ACC : style == 2 ? C_LOCK : h ? C_BTNH : C_BTN;
    rrect(x0, y0, x1, y1, 6 * K, bg);
    if (style == 2) {   // a small padlock before the label
        const double lx = x0 + 16 * K, ly = (y0 + y1) / 2;
        rect(lx - 5 * K, ly - 1 * K, lx + 5 * K, ly + 7 * K, C_LOCKT);
        subdash::line(lx - 3 * K, ly - 1 * K, lx - 3 * K, ly - 5 * K, 2 * K, C_LOCKT); subdash::line(lx + 3 * K, ly - 1 * K, lx + 3 * K, ly - 5 * K, 2 * K, C_LOCKT);
        subdash::line(lx - 4 * K, ly - 5 * K, lx + 4 * K, ly - 5 * K, 2 * K, C_LOCKT);
    }
    txt(label, (x0 + x1) / 2 + (style == 2 ? 8 * K : 0), (y0 + y1) / 2, sc, style == 2 ? C_LOCKT : C_TXT, true, x1 - x0 - (style == 2 ? 30 : 12) * K);
    hit(x0, y0, x1, y1, what, arg);
}
static void bar(double x0, double y, double x1, double t, Col fill) {   // progress track with a knob
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    rrect(x0, y - 3 * K, x1, y + 3 * K, 3 * K, C_TRACK);
    if (t > 0.005) rrect(x0, y - 3 * K, x0 + (x1 - x0) * t, y + 3 * K, 3 * K, fill);   // crane2: no knob -- a status bar, not a slider
}
// line icons, centred on (x, y), size s (half-width)
static void icon(Kind k, double x, double y, double s, Col c) {
    const double t = (std::max)(1.5, s * 0.16);
    auto L2 = [&](double ax, double ay, double bx, double by) { subdash::line(x + ax * s, y + ay * s, x + bx * s, y + by * s, t, c); };
    if (k == CRANE) { L2(-0.6, 0.9, -0.6, -0.8); L2(-0.6, -0.8, 0.8, -0.5); L2(0.8, -0.5, 0.8, 0.2); L2(-0.9, 0.9, -0.3, 0.9); rect(x + 0.55 * s, y + 0.2 * s, x + 1.05 * s, y + 0.6 * s, c); }
    else if (k == ANCHOR) {
        L2(0, -0.55, 0, 0.85); L2(-0.45, -0.25, 0.45, -0.25);
        for (int i = 0; i < 6; i++) { const double a0 = 3.1416 * i / 6, a1 = 3.1416 * (i + 1) / 6; L2(-0.75 * cos(a0), 0.15 + 0.7 * sin(a0), -0.75 * cos(a1), 0.15 + 0.7 * sin(a1)); }
        subdash::disc(x, y - 0.75 * s, 0.2 * s, c, 10);
    } else if (k == AIR) { L2(-0.45, -0.5, 0.45, -0.5); L2(0.45, -0.5, 0.45, 0.9); L2(0.45, 0.9, -0.45, 0.9); L2(-0.45, 0.9, -0.45, -0.5); L2(-0.15, -0.8, 0.15, -0.8); L2(0, -0.8, 0, -0.5); L2(0, 0.0, 0, 0.5); L2(-0.25, 0.25, 0.25, 0.25); }
    else if (k == RADAR) {   // a scope: the ring, the sweep, an echo
        for (int i = 0; i < 16; i++) { const double a0 = 0.3927 * i, a1 = a0 + 0.3927; L2(0.9 * cos(a0), 0.9 * sin(a0), 0.9 * cos(a1), 0.9 * sin(a1)); }
        L2(0, 0, 0.6, -0.6); subdash::disc(x - 0.35 * s, y + 0.2 * s, 0.2 * s, c, 10);
    }
    else { L2(-0.8, -0.6, 0.8, -0.6); L2(0.8, -0.6, 0.8, 0.4); L2(0.8, 0.4, -0.8, 0.4); L2(-0.8, 0.4, -0.8, -0.6); L2(0, 0.4, 0, 0.8); L2(-0.4, 0.8, 0.4, 0.8); L2(-0.5, -0.25, 0.1, -0.25); L2(-0.5, 0.05, 0.4, 0.05); }
}
static void badge(const Item& it, double x, double y, double r, bool hov) {   // the round attachment marker of the hull view
    const Col ring = it.kind == UNIT ? C_BLUE : !it.reach ? C_FAINT : hov ? C_KNOB : C_ACC;
    subdash::disc(x, y, r + (hov ? 3 * K : 0), ring, 28);
    subdash::disc(x, y, r - 3 * K, C_WELL, 28);
    icon(it.kind, x, y, r * 0.48, it.reach ? C_TXT : C_FAINT);
}

// ---- the overview: the hull from above + the list ----
static void drawOverview(double x, double y, double w, double h) {
    const double listW = 270 * K, gap = 14 * K;
    const double cx0 = x, cx1 = x + w - listW - gap, cy0 = y, cy1 = y + h;
    rrect(cx0, cy0, cx1, cy1, 10 * K, C_CARD);
    char b[160];
    snprintf(b, sizeof b, "Top view  -  bow to the right");
    txt(b, cx0 + 16 * K, cy0 + 21 * K, 0.7, C_DIM);
    const double vx0 = cx0 + 14 * K, vy0 = cy0 + 40 * K, vx1 = cx1 - 14 * K, vy1 = cy1 - 14 * K;
    rect(vx0, vy0, vx1, vy1, C_WELL);
    // the hull box (boat-local cm), else the attachments' spread
    const Tune T = tuneFor(classOf(boat.o));
    Vec lo = T.lo, hi = T.hi;
    if (!T.hull) { lo = {-800, -300, 0}; hi = {800, 300, 0}; for (const Item& it : items) { lo.x = (std::min)(lo.x, it.at.x - 200); hi.x = (std::max)(hi.x, it.at.x + 200); lo.y = (std::min)(lo.y, it.at.y - 200); hi.y = (std::max)(hi.y, it.at.y + 200); } }
    const double Lx = hi.x - lo.x, By = hi.y - lo.y;
    const double s = (std::min)((vx1 - vx0 - 40 * K) / (std::max)(Lx, 100.0), (vy1 - vy0 - 110 * K) / (std::max)(By, 100.0));
    const double ox = (vx0 + vx1) / 2 - (lo.x + hi.x) / 2 * s, oy = (vy0 + vy1) / 2 - (lo.y + hi.y) / 2 * s;
    auto SX = [&](double lx) { return ox + lx * s; };
    auto SY = [&](double ly) { return oy + ly * s; };
    // hull shape: straight sides, a curved bow over the front 28 %
    const double bow = lo.x + Lx * 0.72, half = By / 2, mid = (lo.y + hi.y) / 2;
    auto halfAt = [&](double lx) { if (lx <= bow) return half; const double u = (lx - bow) / (hi.x - bow); return half * sqrt((std::max)(0.0, 1 - u * u)); };
    const int strips = 56;
    for (int i = 0; i < strips; i++) {   // filled as vertical strips
        const double a = lo.x + Lx * i / strips, c2 = lo.x + Lx * (i + 1) / strips, hw = halfAt((a + c2) / 2) * 0.985;
        if (hw > 0) rect(SX(a), SY(mid - hw), SX(c2) + 1, SY(mid + hw), C_HULL);
    }
    double px = SX(lo.x), pyT = SY(mid - half), pyB = SY(mid + half);
    subdash::line(px, pyT, px, pyB, 2.5 * K, C_EDGE);
    for (int i = 1; i <= 40; i++) {
        const double lx = lo.x + Lx * i / 40, hw = halfAt(lx), nx = SX(lx);
        subdash::line(px, pyT, nx, SY(mid - hw), 2.5 * K, C_EDGE); subdash::line(px, pyB, nx, SY(mid + hw), 2.5 * K, C_EDGE);
        px = nx; pyT = SY(mid - hw); pyB = SY(mid + hw);
    }
    // the unit's reach, dashed, clipped to the view
    const Item* unit = nullptr; for (const Item& it : items) if (it.kind == UNIT) unit = &it;
    if (unit) {
        const double ux = SX(unit->at.x), uy = SY(unit->at.y), r = kUnitReach * s;
        for (int i = 0; i < 96; i += 2) {
            const double a0 = 6.2832 * i / 96, a1 = 6.2832 * (i + 1) / 96;
            const double ax = ux + r * cos(a0), ay = uy + r * sin(a0), bx = ux + r * cos(a1), by = uy + r * sin(a1);
            if (ax > vx0 && ax < vx1 && bx > vx0 && bx < vx1 && ay > vy0 && ay < vy1 && by > vy0 && by < vy1) subdash::line(ax, ay, bx, by, 2 * K, C_BLUE);
        }
    }
    // the attachments
    const double rr = 24 * K;
    for (int i = 0; i < (int)items.size(); i++) {
        const Item& it = items[i];
        if (!okItem(it)) continue;
        const double ix = (std::max)(vx0 + rr, (std::min)(vx1 - rr, SX(it.at.x))), iy = (std::max)(vy0 + rr + 30 * K, (std::min)(vy1 - rr - 30 * K, SY(it.at.y)));
        const bool clickable = it.kind != UNIT && it.reach, hv = clickable && over(ix - rr, iy - rr, ix + rr, iy + rr);
        badge(it, ix, iy, rr, hv);
        const std::string nm = itemName(it);   // the label away from the hull's middle line, so neighbours rarely collide
        const double ly = it.at.y < (lo.y + hi.y) / 2 ? iy - rr - 14 * K : iy + rr + 16 * K;
        txt(nm.c_str(), ix, ly, 0.72, it.kind == UNIT ? C_BLUE : it.reach ? C_TXT : C_FAINT, true);
        if (clickable) hit(ix - rr, iy - rr, ix + rr, iy + rr, H_ITEM, i);
    }
    // the list
    const double lx0 = cx1 + gap, lx1 = x + w;
    rrect(lx0, cy0, lx1, cy1, 10 * K, C_CARD);
    txt("Attachments", lx0 + 16 * K, cy0 + 22 * K, 0.95, C_TXT);
    double ry = cy0 + 46 * K; int shown = 0;
    for (int i = 0; i < (int)items.size(); i++) {
        const Item& it = items[i];
        if (it.kind == UNIT || !okItem(it)) continue;
        if (ry + 60 * K > cy1 - 60 * K) break;
        const bool hv = it.reach && over(lx0 + 10 * K, ry, lx1 - 10 * K, ry + 54 * K);
        rrect(lx0 + 10 * K, ry, lx1 - 10 * K, ry + 54 * K, 8 * K, hv ? C_ROWH : C_ROW);
        subdash::disc(lx0 + 34 * K, ry + 27 * K, 17 * K, C_WELL, 20);
        icon(it.kind, lx0 + 34 * K, ry + 27 * K, 9 * K, it.reach ? C_TXT : C_FAINT);
        txt(itemName(it).c_str(), lx0 + 60 * K, ry + 18 * K, 0.8, it.reach ? C_TXT : C_FAINT, false, lx1 - lx0 - 100 * K);
        txt(itemState(it).c_str(), lx0 + 60 * K, ry + 38 * K, 0.62, it.reach ? C_DIM : C_FAINT, false, lx1 - lx0 - 100 * K);
        if (it.reach) { txt(">", lx1 - 26 * K, ry + 27 * K, 0.9, C_DIM, true); hit(lx0 + 10 * K, ry, lx1 - 10 * K, ry + 54 * K, H_ITEM, i); }
        ry += 60 * K; shown++;
    }
    if (!shown) txt("No net crane, anchor or compressor fitted.", lx0 + 16 * K, ry + 14 * K, 0.65, C_DIM, false, lx1 - lx0 - 30 * K);
    txt("Click an attachment to work it.", lx0 + 16 * K, cy1 - 42 * K, 0.6, C_FAINT, false, lx1 - lx0 - 30 * K);
    snprintf(b, sizeof b, "Reach of the unit: %.0f m", kUnitReach / 100);
    txt(b, lx0 + 16 * K, cy1 - 20 * K, 0.6, C_FAINT, false, lx1 - lx0 - 30 * K);
}

// ---- an attachment's page: sections of (label, value, bar, two buttons) ----
static double secY;
static void section(double x, double w, const char* label, const char* value, double t, Ctl a, Ctl b, bool aOn, bool bOn) {
    txt(label, x, secY + 12 * K, 0.9, C_DIM, false, w - 100 * K);
    if (value && *value) txt(value, x + w - 90 * K, secY + 12 * K, 0.95, C_TXT);
    double y = secY + 34 * K;
    if (t >= 0) { bar(x + 4 * K, y, x + w - 4 * K, t, C_ACC); y += 18 * K; }
    const double bw = (w - 12 * K) / 2;
    for (int i = 0; i < 2; i++) {
        Ctl& c = i ? b : a;
        const int idx = (int)ctls.size();
        ctls.push_back(c);
        const bool on = i ? bOn : aOn;
        button(x + i * (bw + 12 * K), y, x + i * (bw + 12 * K) + bw, y + 36 * K, c.label.c_str(), !c.lock.empty() ? 2 : on ? 1 : 0, H_CTL, idx);
    }
    y += 36 * K;
    std::string note = !a.lock.empty() ? a.lock : b.lock;
    if (!note.empty()) { txt(note.c_str(), x, y + 13 * K, 0.7, C_NOTE, false, w); y += 22 * K; }
    secY = y + 14 * K;
    subdash::line(x, secY - 7 * K, x + w, secY - 7 * K, 1 * K, hx(0x3a3d43));
}
static double pageNeed = 0;   // the page body height the last draw used (design px), so the window fits its content
static double pageHeight(const Item& it) { return pageNeed > 0 ? pageNeed : it.kind == CRANE ? 470 : it.kind == ANCHOR ? 200 : 230; }
static void drawPage(const Item& it, double x, double y, double w, double h) {
    rrect(x, y, x + w, y + h, 10 * K, C_CARD);
    const double px = x + 18 * K, pw = w - 36 * K;
    secY = y + 12 * K;
    char v[64];
    if (it.kind == CRANE) {
        const auto& B = fishing::boats[it.bi];
        const auto& c = B.cranes[it.ci];
        const uintptr_t* lv = c.slot >= 0 && c.slot < 16 ? B.lev[c.slot] : nullptr;
        if (!lv || !lv[0] || !lv[1] || !lv[2] || !lv[3]) { txt("The crane's levers are not ready yet (the host makes them).", px, secY + 20 * K, 0.85, C_NOTE); return; }
        const bool A = fishing::leverOn(lv[0]), Lw = fishing::leverOn(lv[1]), E = fishing::leverOn(lv[2]), D = fishing::leverOn(lv[3]);
        const bool netOut = c.lowK > 0.001 || c.openK > 0.001, roll = c.kind == 2;
        snprintf(v, sizeof v, "%.0f %%", c.armK * 100);
        section(px, pw, roll ? "Drum" : "Arm", v, c.armK,
                {lv[0], 1.f, roll ? "Ready" : "Extend arm", ""},
                {lv[0], -1.f, roll ? "Stow" : "Retract arm", netOut ? "Reel the net in first (the arm holds it)." : ""}, A, !A);
        snprintf(v, sizeof v, "%.0f %%", c.lowK * 100);
        section(px, pw, "Net bundle", v, c.lowK,
                {lv[1], 1.f, "Lower", tooShallow && !netOut ? trouble : c.armK < 0.999 && !A && !D ? "Extend the arm first." : ""},
                {lv[1], -1.f, "Reel in", c.openK > 0.001 ? "Close the net first." : ""}, Lw, !Lw);
        snprintf(v, sizeof v, "%.0f %%", c.openK * 100);
        section(px, pw, "Net", v, c.openK,
                {lv[2], 1.f, netOut ? "Expand net" : "Release catch", netOut ? "" : fishing::releaseLock(c)},
                {lv[2], -1.f, "Close net", ""}, E, !E);
        section(px, pw, "All steps", "", -1, {lv[3], 1.f, "Deploy all", tooShallow && !netOut ? trouble : ""}, {lv[3], -1.f, "Recover all", "", {lv[0], lv[1], lv[2]}}, D, !D && !A && !Lw && !E);
    } else if (it.kind == ANCHOR) {
        const auto& a = anchor::as[it.bi];
        // 27 Dec (user: "the winch value keeps changing by itself"): it showed the chain running out and in, metre by metre, with
        // no word why. Now the chain it is set to (fixed once dropped); the bar shows how much of that is out.
        const bool up = a.ph == anchor::UP;
        if (up) snprintf(v, sizeof v, "home"); else snprintf(v, sizeof v, "%.0f m", a.want / 100);
        std::string st = std::string("Anchor  -  ") + (a.ph == anchor::HOLDING && a.rope < a.want - 1 ? "on the bottom, chain running out" : anchor::kPhase[a.ph])
                       + (a.ph == anchor::HOLDING && now_s - a.dragAt < 5 ? ", dragging" : "") + (a.firm || up ? "" : " - too small for this ship");
        section(px, pw, st.c_str(), v, up ? -1 : a.rope / (std::max)(1.0, a.want),
                {a.lever, 1.f, "Drop anchor", a.lever ? "" : "No lever yet (the host makes it)."}, {a.lever, -1.f, "Raise anchor", ""},
                fishing::leverOn(a.lever), !fishing::leverOn(a.lever));
        txt("Right: the chain set for this depth. The bar: how much of it is out.", px, secY + 4 * K, 0.6, C_FAINT, false, pw);
    } else if (it.kind == AIR) {
        const auto& a = airs[it.bi];
        const bool on = fishing::leverOn(a.lever);
        section(px, pw, on ? "Compressor  -  running" : "Compressor  -  stopped", "", -1,
                {a.lever, 1.f, "Start", a.lever ? "" : "No lever yet (the host makes it)."}, {a.lever, -1.f, "Stop", ""}, on, !on);
        if (airPct >= 0) { snprintf(v, sizeof v, "%.0f %%", airPct * 100); txt("Your tank suit (stored air)", px, secY + 12 * K, 0.95, C_DIM); txt(v, px + pw - 90 * K, secY + 12 * K, 0.95, C_TXT);
                           bar(px + 4 * K, secY + 36 * K, px + pw - 4 * K, airPct, airPct < 0.25 ? C_RED : C_ACC); secY += 56 * K; }
        else { txt("Wear a tank suit (Scuba, Tech Diver or Rebreather) to breathe from the hose.", px, secY + 12 * K, 0.65, C_NOTE, false, pw); secY += 30 * K; }
        char b[160]; snprintf(b, sizeof b, "%s", !airLine.empty() ? airLine.c_str() : on ? "Hose reach: stay within it while diving." : "Start it, then dive within the hose's reach.");
        txt(b, px, secY + 4 * K, 0.65, C_FAINT, false, pw);
        snprintf(b, sizeof b, "Hose %.0f m", kReach / 100);
        txt(b, px, secY + 26 * K, 0.6, C_FAINT);
        secY += 40 * K;
    }
    if (it.kind == ANCHOR) secY += 24 * K;
    pageNeed = (secY - y) / K + 4;
}


// ---- 24 Dec 2026 (user: "port the approved mockup ONE-TO-ONE"): the mockup's own pixels ----
// dc_work/deck_ui_design/sprites.py renders every piece of deck_ui.html with Chromium (panel bases per page, buttons in
// each state, rows, markers, notes, number glyphs) into plugins\deck_ui\*.png + layout.txt; they load at run time
// (KismetRenderingLibrary.ImportFileAsTexture2D, no cook) and are composited here at the mockup's 1080p coordinates x K.
// Only the moving parts are drawn per frame: bar fills, the crane's side view (arm, cable, cage, net), the reach circle.
// The overview and the net crane page are sprite pages; anchor and compressor pages still use the canvas drawing below.
// crane2 (user: the header said "Boat Trawler Kd1"): the vehicle row's display name (VehicleName, the row found by its
// VehicleClass in the Vehicles composite, as boats.cpp's rowBoatOf finds it), cached per class; the class name if no row.
// shortcut: a player's own garage name for the vehicle is not on the vehicle actor (it lives in the player data, no
// reflected path found), so it is not shown; add it here if a property for it turns up.
static std::string displayName(uintptr_t veh) {
    static std::map<uintptr_t, std::string> cache;
    const uintptr_t cls = classOf(veh);
    if (auto it = cache.find(cls); it != cache.end()) return it->second;
    std::string n = objName(cls); if (n.size() > 2 && n.compare(n.size() - 2, 2, "_C") == 0) n.resize(n.size() - 2);
    for (char& ch : n) if (ch == '_') ch = ' ';
    static uintptr_t sRow = api->find_object("ScriptStruct", "VehicleRow", "/Script/MotorTown"), fTS = findFn("Conv_TextToString", "KismetTextLibrary"),
                     txtCDO = api->find_object("KismetTextLibrary", "Default__KismetTextLibrary", "/Script/Engine");
    static const int oName = sRow ? off(sRow, "VehicleName") : -1;
    bool found = false;
    if (oName >= 0 && fTS && txtCDO && findVehicleTable() && oVClass >= 0) {
        const std::string want = objName(cls);
        const uintptr_t map = vehTable + oRowMap, data = get<uintptr_t>(map);
        for (int i = 0, num = get<int>(map + 8); data && i < num; i++) {
            if (!sparseUsed(map, i)) continue;
            const uintptr_t row = get<uintptr_t>(data + 24ull * i + 8);
            if (!row || name(get<uint32_t>(row + oVClass + 16)) != want) continue;
            alignas(16) unsigned char q[0x40] = {0};
            memcpy(q + off(fTS, "InText"), (const void*)(row + oName), 16);   // FText is 16 bytes here (fishing notice)
            api->process_event(txtCDO, fTS, q);
            const std::string t = wideAt((uintptr_t)q + off(fTS, "ReturnValue"));
            if (!t.empty()) { n = t; found = true; }
            break;
        }
    }
    MT_LOG("deck controls: %s shows as \"%s\"%s", objName(cls).c_str(), n.c_str(), found ? "" : " (no row name found yet)");
    if (found || vehTable) cache[cls] = n;
    return n;
}
static std::string boatLabel() { return displayName(boat.o); }
namespace spr {
static bool tried = false, ok = false;
static std::map<std::string, std::vector<double>> lay;
static std::map<std::string, uintptr_t> tex;
static uintptr_t fImport = 0, fDrawTex = 0, renderLib = 0;
static int pI_Ctx, pI_File, pI_Ret, pD_Tex, pD_Pos, pD_Size, pD_CPos, pD_CSize, pD_Col, pD_Blend, pD_Rot, pD_Piv;
static double PX = 0, PY = 0;   // the panel's top-left on the canvas
static std::wstring dir() { return gameDir() + L"plugins\\deck_ui\\"; }
static const std::vector<double>* L(const std::string& k) { auto it = lay.find(k); return it == lay.end() ? nullptr : &it->second; }
static bool init() {
    if (tried) return ok;
    tried = true;
    FILE* f = nullptr;
    if (_wfopen_s(&f, (dir() + L"layout.txt").c_str(), L"r") || !f) { MT_LOG("deck controls: no plugins\\deck_ui\\layout.txt -- the canvas drawing stays"); return false; }
    char b[512];
    while (fgets(b, sizeof b, f)) {
        char* sp = strchr(b, ' '); if (!sp) continue; *sp = 0;
        std::vector<double> v; char* q = sp + 1;
        while (*q) { char* e; const double d = strtod(q, &e); if (e == q) break; v.push_back(d); q = e; }
        lay[b] = v;
    }
    fclose(f);
    renderLib = api->find_object("KismetRenderingLibrary", "Default__KismetRenderingLibrary", "/Script/Engine");
    fImport = api->find_object("Function", "ImportFileAsTexture2D", "KismetRenderingLibrary");
    fDrawTex = api->find_object("Function", "K2_DrawTexture", "Canvas");
    if (!renderLib || !fImport || !fDrawTex) { MT_LOG("deck controls: texture functions not found -- the canvas drawing stays"); return false; }
    pI_Ctx = off(fImport, "WorldContextObject"); pI_File = off(fImport, "Filename"); pI_Ret = off(fImport, "ReturnValue");
    pD_Tex = off(fDrawTex, "RenderTexture"); pD_Pos = off(fDrawTex, "ScreenPosition"); pD_Size = off(fDrawTex, "ScreenSize");
    pD_CPos = off(fDrawTex, "CoordinatePosition"); pD_CSize = off(fDrawTex, "CoordinateSize"); pD_Col = off(fDrawTex, "RenderColor");
    pD_Blend = off(fDrawTex, "BlendMode"); pD_Rot = off(fDrawTex, "Rotation"); pD_Piv = off(fDrawTex, "PivotPoint");
    ok = pI_File >= 0 && pI_Ret >= 0 && pD_Tex >= 0 && pD_Pos >= 0 && pD_Size >= 0;
    MT_LOG("deck controls: mockup pieces %s (%d layout lines)", ok ? "ready" : "NOT usable (parameters)", (int)lay.size());
    return ok;
}
static uintptr_t T(const std::string& name, uintptr_t ctx) {
    auto it = tex.find(name);
    if (it != tex.end()) return it->second;
    const std::wstring w = dir() + std::wstring(name.begin(), name.end()) + L".png";
    subdash::Buf p; p.set(pI_Ctx, ctx); p.set(pI_File, subdash::FStr{w.c_str(), (int)w.size() + 1, (int)w.size() + 1});
    api->process_event(renderLib, fImport, p.b);
    const uintptr_t t = p.at<uintptr_t>(pI_Ret);
    if (t) api->keep(t); else MT_LOG("deck controls: could not load %ls", w.c_str());
    tex[name] = t;
    return t;
}
static uintptr_t ctxObj = 0;
// a piece at panel px (x, y), its own size
static void draw(const std::string& name, double x, double y, double alpha = 1, double sc = 1) {
    const auto* sz = L("png." + name);
    const uintptr_t t = sz ? T(name, ctxObj) : 0;
    if (!t) return;
    subdash::Buf p;
    p.set(pD_Tex, t); p.set(pD_Pos, subdash::V2{PX + x * K, PY + y * K}); p.set(pD_Size, subdash::V2{(*sz)[0] * K * sc, (*sz)[1] * K * sc});
    p.set(pD_CPos, subdash::V2{0, 0}); p.set(pD_CSize, subdash::V2{1, 1}); p.set(pD_Col, Col{1, 1, 1, (float)alpha});
    p.set(pD_Blend, (uint8_t)2); p.set(pD_Rot, 0.0f); p.set(pD_Piv, subdash::V2{0.5, 0.5});   // BLEND_Translucent
    api->process_event(subdash::canvas, fDrawTex, p.b);
}
static double width(const std::string& name) { const auto* sz = L("png." + name); return sz ? (*sz)[0] : 0; }
// a number in one of the mockup's glyph styles (val / stat / cage); align 0 left, 1 right edge at x
static double number(const char* style, const std::string& s, double x, double y, int align = 0) {
    double w = 0;
    for (char ch : s) if (const auto* g = L(std::string("glyph.") + style + "." + std::to_string((int)(unsigned char)ch))) w += (*g)[1];
    double cx = align ? x - w : x;
    for (char ch : s) {
        const auto* g = L(std::string("glyph.") + style + "." + std::to_string((int)(unsigned char)ch));
        if (!g) continue;
        draw(std::string("g_") + style + "_" + std::to_string((int)(*g)[0]), cx, y);
        cx += (*g)[1];
    }
    return w;
}
static std::string clean(const std::string& m) {
    std::string o; bool us = false;
    for (char c : m) { if (isalnum((unsigned char)c)) { o += (char)tolower((unsigned char)c); us = false; } else if (!o.empty() && !us) { o += '_'; us = true; } }
    while (!o.empty() && o.back() == '_') o.pop_back();
    return o;
}
}  // namespace spr

// 27 Dec (user: "water too shallow: nothing tells you"): the open net page's trouble, one red bar over the window
static void banner(double x, double y, double w) {
    if (trouble.empty()) return;
    const double h = 46 * K, y0 = y >= h + 8 * K ? y - h - 6 * K : y + winH + 6 * K;
    rrect(x, y0, x + w, y0 + h, 8 * K, C_RED);
    txt(trouble.c_str(), x + w / 2, y0 + h / 2, w > 800 * K ? 1.2 : 0.8, C_TXT, true);
}

// the mockup's crane model: arm %, cage depth 0..14 m, net %; locks as craneLocks() in deck_ui.html
// crane7: a button's slot = its widest state; the column's right edge = where the bar tracks end (the cards' inner edge)
static double btnSlot(const char* id) {
    double w = 0;
    for (const char* st : {"_n", "_h", "_on", "_lock", "_done"}) w = (std::max)(w, spr::width(std::string("btn_") + id + st));
    return w;
}
static double btnRight(const std::string& pg) {
    if (const auto* t = spr::L(pg + ".ctl.1.track")) return (*t)[0] + (*t)[2] + 4;   // 786 + 426 + 4 = 1216 (the card's padding)
    return 1216;
}
static void drawCraneSprites(const Item& it, double W, double H) {
    using namespace spr;
    const auto& B = fishing::boats[it.bi];
    const auto& c = B.cranes[it.ci];
    const uintptr_t* lv = c.slot >= 0 && c.slot < 16 ? B.lev[c.slot] : nullptr;
    const bool levers = lv && lv[0] && lv[1] && lv[2] && lv[3];
    const bool A = levers && fishing::leverOn(lv[0]), Lw = levers && fishing::leverOn(lv[1]), E = levers && fishing::leverOn(lv[2]), D = levers && fishing::leverOn(lv[3]);
    const double arm = c.armK * 100, depth = c.lowK * 14, net = c.openK * 100;
    const char* DONE = "done";
    // crane2 round 3 (user): the steps in the order they are used, one button each -- Extend arm, Lower cage, Expand / Close
    // net, Raise cage, Retract arm, Release catch -- under "Full deploy" / "Full retract", which throw every step's lever at
    // once: fishing.hpp's gates make the steps run one after another (lower waits for the arm, expand for the cage; on the way
    // back the net closes first, the cage comes up, then the arm folds). No "Reel in" any more.
    const char *Lext = arm >= 99.9 ? DONE : nullptr,
               *Llow = arm < 99.9 ? "Extend the arm first" : depth >= 13.99 ? DONE : nullptr,
               *Lexp = depth < 13.99 ? "Lower the cage first" : net >= 99.9 ? DONE : nullptr,
               *Lclo = net <= 0.1 ? DONE : nullptr,
               *Lrai = net > 0.1 ? "Close the net first" : depth <= 0.01 ? DONE : nullptr,
               *Lret = net > 0.1 ? "Close the net first" : depth > 0.01 ? "Raise the cage first" : arm <= 0.1 ? DONE : nullptr,
               *Lrel = depth > 0.01 || net > 0.1 ? "Raise the cage first" : nullptr,
               *Lfd = net >= 99.9 ? DONE : nullptr,
               *Lfr = arm <= 0.1 && depth <= 0.01 && net <= 0.1 ? DONE : nullptr;
    if (c.kind == 2 && net <= 0.1 && depth <= 0.01) Lret = Lfr = DONE;   // 27 Dec: no arm to fold -- "retracting" never ended
    if (!levers) Lext = Llow = Lexp = Lclo = Lrai = Lret = Lrel = Lfd = Lfr = "The host makes the levers";
    auto noteOf = [&](std::initializer_list<const char*> l) -> const char* { for (const char* x : l) if (x && x != DONE) return x; return nullptr; };
    // rows: 0 full deploy / retract, 1 arm, 2 cage, 3 net, 4 bring it in, 5 net depth; lock notes only under rows 2, 3, 4
    const char* notes[6] = {nullptr, nullptr, noteOf({Llow}), noteOf({Lexp}), noteOf({Lrai, Lret, Lrel}), nullptr};
    int combo = 0; for (int i = 0; i < 6; i++) if (notes[i]) combo |= 1 << i;
    // 27 Dec: no water or no catch locks its buttons; the reason is the red banner / the status line (no sprite note for them)
    const std::string relWhy = fishing::releaseLock(c);
    if (tooShallow && c.lowK <= 0.001 && levers) { Llow = trouble.c_str(); Lfd = trouble.c_str(); }
    if (!Lrel && !relWhy.empty()) Lrel = relWhy.c_str();
    const std::string pg = "pages.crane_" + std::to_string(combo);
    const double pad = L("pad") ? (*L("pad"))[0] : 40;
    draw("crane_" + std::to_string(combo), -pad, -pad);
    if (const auto* sz = L(pg + ".size")) winH = (*sz)[1] * K;   // the notes make the page taller: the window follows (drag clamp, probe crop)
    // the moving step (the mockup's "on" button)
    const bool netOut = c.lowK > 0.001 || c.openK > 0.001, armOut = c.armK >= 0.999 || netOut;
    std::string moving;
    if ((A || D) && c.armK < 0.999) moving = "extend";
    else if (!A && !D && c.armK > 0.001 && !netOut && c.kind != 2) moving = "retract";
    else if ((Lw || D) && c.armK >= 0.999 && c.lowK < 0.999 && c.openK <= 0.001) moving = "lower";
    else if (!(Lw || D) && c.lowK > 0.001 && c.openK <= 0.001) moving = "raise";
    else if ((E || D) && c.lowK >= 0.999 && c.openK < 0.999) moving = "expand";
    else if (!(E || D) && c.openK > 0.001) moving = "close";
    // the full buttons light while their sequence runs: all step levers on and the net not open yet / all off with the net out
    const bool fullIn = ((A && Lw && E) || D) && c.openK < 0.999, fullOut = !A && !Lw && !E && !D && netOut;
    // header: boat name in the sub line, Back and X
    if (const auto* sb = L(pg + ".sub")) txt(boatLabel().c_str(), PX + (*sb)[0] * K, PY + ((*sb)[1] + 1) * K, 19.0 / 20.8, C_DIM);
    auto hdrBtn = [&](const char* key, int what) {
        const auto* r = L(pg + "." + key); if (!r) return;
        const bool h = over(PX + (*r)[0] * K, PY + (*r)[1] * K, PX + ((*r)[0] + (*r)[2]) * K, PY + ((*r)[1] + (*r)[3]) * K);
        draw(std::string("btn_") + key + (h ? "_h" : "_n"), (*r)[0], (*r)[1]);
        hit(PX + (*r)[0] * K, PY + (*r)[1] * K, PX + ((*r)[0] + (*r)[2]) * K, PY + ((*r)[1] + (*r)[3]) * K, what);
    };
    if (hasUnit) hdrBtn("back", H_BACK);
    hdrBtn("x", H_CLOSE);
    // the controls: value, track, buttons, note
    struct Btn { const char* id; const char* lock; Ctl ctl; bool lit; };
    char v[48];
    const uintptr_t l0 = levers ? lv[0] : 0, l1 = levers ? lv[1] : 0, l2 = levers ? lv[2] : 0, l3 = levers ? lv[3] : 0,
                    l4 = levers ? lv[4] : 0, l5 = levers ? lv[5] : 0;
    const char* Ldep = !l4 || !l5 ? "The host makes the levers" : nullptr;
    // the net depth: each press FLIPS its lever (fishing.hpp counts presses: P deeper, Q shallower; 2 m a press, 5 m past 10 m)
    const float flipP = l4 && fishing::leverOn(l4) ? -1.f : 1.f, flipQ = l5 && fishing::leverOn(l5) ? -1.f : 1.f;
    std::vector<std::vector<Btn>> rows = {
        {{"fulldeploy", Lfd, {l0, 1.f, "Full deploy", "", {l1, l2}}, fullIn}, {"fullretract", Lfr, {l0, -1.f, "Full retract", "", {l1, l2, l3}}, fullOut}},
        {{"extend", Lext, {l0, 1.f, "Extend arm", ""}, moving == "extend"}},
        {{"lower", Llow, {l1, 1.f, "Lower cage", ""}, moving == "lower"}},
        {{"expand", Lexp, {l2, 1.f, "Expand net", ""}, moving == "expand"}, {"close", Lclo, {l2, -1.f, "Close net", "", {l3}}, moving == "close"}},
        {{"raise", Lrai, {l1, -1.f, "Raise cage", "", {l2, l3}}, moving == "raise"}, {"retract", Lret, {l0, -1.f, "Retract arm", "", {l3}}, moving == "retract"},
         {"release", Lrel, {l2, 1.f, "Release catch", ""}, false}},
        {{"dminus", Ldep, {l5, flipQ, "Net shallower", ""}, false}, {"dplus", Ldep, {l4, flipP, "Net deeper", ""}, false}}};
    for (int i = 0; i < 6; i++) {
        const std::string ck = pg + ".ctl." + std::to_string(i);
        // values and status bars (read-only): arm %, the cage's real height over the sea (hidden while the arm is in: it
        // read a constant 7.5 m), net %, the net depth asked for
        if (const auto* r = L(ck + ".val")) {
            v[0] = 0;
            if (i == 1) snprintf(v, sizeof v, "%.0f %%", arm);
            else if (i == 2 && armOut) snprintf(v, sizeof v, "%+.1f m", c.cageZ);
            else if (i == 3) snprintf(v, sizeof v, "%.0f %%", net);
            else if (i == 5) snprintf(v, sizeof v, "%.0f m", c.towWant);
            if (v[0]) number("val", v, (*r)[0] + (*r)[2], (*r)[1], 1);
        }
        if (const auto* r = L(ck + ".track")) {
            const double t = i == 1 ? arm / 100 : i == 2 ? depth / 14 : i == 3 ? net / 100 : i == 5 ? (c.towWant > 0.1 ? c.towNow / c.towWant : 0) : 0;
            const double tt = (std::max)(0.0, (std::min)(1.0, t)), x0 = PX + (*r)[0] * K, y0 = PY + (*r)[1] * K;
            if (tt > 0.002) rrect(x0, y0, x0 + (*r)[2] * K * tt, y0 + (*r)[3] * K, 3 * K, C_ACC);   // no knob: a status bar
        }
        if (i == 5) if (const auto* r = L(ck + ".dn")) { snprintf(v, sizeof v, "%.1f m", c.towNow); number("hint", v, (*r)[0], (*r)[1]); }
        const auto* r0 = L(ck + ".btns.0");
        if (!r0) continue;
        // crane7 (user: "Raising...", "Retract arm", "Release catch" ran past the panel's right edge): each button gets a
        // fixed slot as wide as its WIDEST state ("Raising..." vs "Raise cage"), and a row whose slots do not fit between
        // its first button and the column's right edge (the bar tracks' end) is shrunk as a whole -- the same scale in every
        // state, so nothing moves or jumps when a label changes. layout_check.py checks every row x state offline.
        const double x0 = (*r0)[0], y0 = (*r0)[1], right = btnRight(pg);
        double sumW = 0;
        for (const Btn& b : rows[i]) sumW += btnSlot(b.id);
        const double gaps = 8.0 * (rows[i].size() - 1), f = x0 + sumW + gaps > right ? (std::max)(0.5, (right - x0 - gaps) / sumW) : 1.0;
        const double by = y0 + 38 * (1 - f) / 2;
        double bx = x0;
        for (Btn& b : rows[i]) {
            const bool locked = b.lock && b.lock != DONE, done = b.lock == DONE, on = !locked && !done && b.lit;
            const std::string base = std::string("btn_") + b.id;
            const double bw = width(base + (locked ? "_lock" : done ? "_done" : on ? "_on" : "_n")) * f;
            const bool h = !locked && !done && !on && over(PX + bx * K, PY + by * K, PX + (bx + bw) * K, PY + (by + 38 * f) * K);
            draw(base + (locked ? "_lock" : done ? "_done" : on ? "_on" : h ? "_h" : "_n"), bx, by, 1, f);
            b.ctl.lock = locked ? b.lock : "";
            if (!done) { const int idx = (int)ctls.size(); ctls.push_back(b.ctl); hit(PX + bx * K, PY + by * K, PX + (bx + bw) * K, PY + (by + 38 * f) * K, H_CTL, idx); }
            bx += btnSlot(b.id) * f + 8;
        }
        if (notes[i]) if (const auto* nr = L(ck + ".note")) draw("note_" + clean(notes[i]), (*nr)[0], (*nr)[1]);
    }
    // the side view (craneSVG's dynamic half), in svg px from the svg's corner
    if (const auto* sv = L(pg + ".svg")) {
        const double ox = (*sv)[0], oy = (*sv)[1];
        auto X = [&](double x) { return PX + (ox + x) * K; }; auto Y = [&](double y) { return PY + (oy + y) * K; };
        // crane2: the cage drawn by its lever (the sketch's 4.6 .. -12.2 m scale), labelled with its real height (c.cageZ)
        const double tipX = 250 + 18 + arm / 100 * 230, tipY = 50, cageH = c.cageZ, cy = 128 - (4.6 - depth / 14 * 16.8) * 14, n = net / 100;
        const Col orange = hx(0xffa638), cable = hx(0xd9dce1), netc = hx(0x7fd0b0);
        subdash::line(X(250 + 4.5), Y(tipY), X((std::max)(tipX - 4.5, 254.6)), Y(tipY), 9 * K, orange);   // round caps: the line's square caps reach 4.5 past, discs round them
        subdash::disc(X(250), Y(tipY), 4.5 * K, orange, 12); subdash::disc(X(tipX), Y(tipY), 4.5 * K, orange, 12);
        subdash::line(X(tipX), Y(tipY), X(tipX), Y(cy - 10), 2 * K, cable);
        if (n > 0) {
            const double nw = 18 + n * 95, nl = 20 + n * 70;
            auto quad = [&](double ax, double ay, double qx, double qy, double bx2, double by) {
                double px0 = ax, py0 = ay;
                for (int k = 1; k <= 12; k++) { const double t = k / 12.0, u = 1 - t, xx = u * u * ax + 2 * u * t * qx + t * t * bx2, yy = u * u * ay + 2 * u * t * qy + t * t * by;
                                                 subdash::line(X(px0), Y(py0), X(xx), Y(yy), 2 * K, netc); px0 = xx; py0 = yy; }
            };
            quad(tipX - 12, cy + 10, tipX - nw, cy + nl * 0.45, tipX - nw * 0.55, cy + nl);
            quad(tipX - nw * 0.55, cy + nl, tipX, cy + nl * 1.12, tipX + nw * 0.55, cy + nl);
            quad(tipX + nw * 0.55, cy + nl, tipX + nw, cy + nl * 0.45, tipX + 12, cy + 10);
        }
        draw("cage_box", ox + tipX - 15, oy + cy - 12);
        for (double x = tipX + 16; x < 700 - 56; x += 9) subdash::line(X(x), Y(cy), X((std::min)(x + 4, 700.0 - 56)), Y(cy), 1 * K, Col{orange.r, orange.g, orange.b, 0.7f});
        if (armOut) {   // round 3: no cage height while the arm is in
            snprintf(v, sizeof v, "%s%.1f m", cageH >= 0 ? "+" : "", cageH);
            const double cw = width("cage_word");
            draw("cage_word", ox + tipX + 22, oy + cy - 6 - 14.75);
            number("cage", v, ox + tipX + 22 + cw, oy + cy - 6 - 14.75);
        }
    }
    // the stat boxes under the side view
    const double st[3] = {arm, c.cageZ, net};
    for (int i = 0; i < 3; i++) if (const auto* r = L(pg + ".stat." + std::to_string(i))) {
        if (i == 1 && !armOut) continue;
        if (i == 1) snprintf(v, sizeof v, "%s%.1f m", st[1] >= 0 ? "+" : "", st[1]); else snprintf(v, sizeof v, "%.0f %%", st[i]);
        number("stat", v, (*r)[0], (*r)[1]);
    }
    (void)W; (void)H;
}
static std::string rowName(const Item& it) { return spr::clean(itemName(it)); }
static void drawShipSprites(double W, double H) {
    using namespace spr;
    const std::string pg = "pages.ship";
    const double pad = L("pad") ? (*L("pad"))[0] : 40;
    draw("ship", -pad, -pad);
    if (const auto* sb = L(pg + ".sub")) txt(boatLabel().c_str(), PX + (*sb)[0] * K, PY + ((*sb)[1] + 1) * K, 19.0 / 20.8, C_DIM);
    if (const auto* r = L(pg + ".x")) {
        const bool h = over(PX + (*r)[0] * K, PY + (*r)[1] * K, PX + ((*r)[0] + (*r)[2]) * K, PY + ((*r)[1] + (*r)[3]) * K);
        draw(h ? "btn_x_h" : "btn_x_n", (*r)[0], (*r)[1]);
        hit(PX + (*r)[0] * K, PY + (*r)[1] * K, PX + ((*r)[0] + (*r)[2]) * K, PY + ((*r)[1] + (*r)[3]) * K, H_CLOSE);
    }
    const auto* sv = L(pg + ".svg");
    if (!sv) return;
    const double ox = (*sv)[0], oy = (*sv)[1], sw = (*sv)[2], sh = (*sv)[3];
    // crane2 round 4 (user: "the hull drawing should come from the ship's own stats"): the hull box of the boat's row (its
    // stern lo.x, bow hi.x, beam lo.y..hi.y; vehicle +X = the bow) at ONE scale, so the length / beam ratio is the ship's,
    // bow to the right (+Y, starboard, is screen-down seen from above). Without a row hull: the attachments' spread.
    const Tune T = tuneFor(classOf(boat.o));
    Vec lo = T.lo, hi = T.hi;
    if (!T.hull) { lo = {-800, -300, 0}; hi = {800, 300, 0}; for (const Item& it : items) { lo.x = (std::min)(lo.x, it.at.x - 200); hi.x = (std::max)(hi.x, it.at.x + 200); lo.y = (std::min)(lo.y, it.at.y - 150); hi.y = (std::max)(hi.y, it.at.y + 150); } }
    const double Lh = (std::max)(hi.x - lo.x, 100.0), Bh = (std::max)(hi.y - lo.y, 50.0);
    const double sx = (std::min)((sw - 150) / Lh, (sh - 150) / Bh), sy = sx;   // one scale: the ship's own proportions
    const double cxs = sw / 2, cys = sh / 2 - 10, mxl = (lo.x + hi.x) / 2, myl = (lo.y + hi.y) / 2;
    auto MX = [&](double lx) { return cxs + (lx - mxl) * sx; }; auto MY = [&](double ly) { return cys + (ly - myl) * sy; };
    {   // the silhouette: a rounded transom, straight sides, the bow drawn in to a point over the front 30 %
        const double bowAt = lo.x + 0.70 * Lh, half = Bh / 2;
        auto halfAt = [&](double lx) {
            if (lx >= bowAt) { const double u = (lx - bowAt) / (hi.x - bowAt); return half * (1 - u * u); }
            const double t = (lx - lo.x) / (0.06 * Lh); return t < 1 ? half * (0.86 + 0.14 * sin(t * 1.5708)) : half;
        };
        auto SX = [&](double lx) { return PX + (ox + MX(lx)) * K; }; auto SY = [&](double ly) { return PY + (oy + MY(ly)) * K; };
        const Col fill = hx(0x26292e), edge = hx(0x8a8f98);
        const int N = 80;
        for (int i = 0; i < N; i++) {                                    // filled as strips across the hull
            const double a0 = lo.x + Lh * i / N, a1 = lo.x + Lh * (i + 1) / N, hw = halfAt((a0 + a1) / 2);
            if (hw > 0.5) rect(SX(a0), SY(myl - hw), SX(a1) + 1, SY(myl + hw), fill);
        }
        double px = lo.x, pt = halfAt(lo.x);
        subdash::line(SX(lo.x), SY(myl - pt), SX(lo.x), SY(myl + pt), 3 * K, edge);   // the transom
        for (int i = 1; i <= N; i++) {
            const double lx = lo.x + Lh * i / N, hw = halfAt(lx);
            subdash::line(SX(px), SY(myl - pt), SX(lx), SY(myl - hw), 3 * K, edge); subdash::line(SX(px), SY(myl + pt), SX(lx), SY(myl + hw), 3 * K, edge);
            px = lx; pt = hw;
        }
        for (double lx = lo.x + Lh * 0.04; lx < hi.x - Lh * 0.06; lx += Lh * 0.04)   // the centreline, dashed
            subdash::line(SX(lx), SY(myl), SX((std::min)(lx + Lh * 0.02, hi.x)), SY(myl), 1 * K, hx(0x3a3d43));
        txt("BOW", SX(hi.x) + 8 * K, SY(myl), 0.55, C_FAINT, false);                 // just past the point
        char lenb[48]; snprintf(lenb, sizeof lenb, "%.0f m x %.1f m", Lh / 100, Bh / 100);
        txt(lenb, PX + (ox + 14) * K, PY + (oy + sh - 18) * K, 0.6, C_FAINT, false);
    }
    // the unit and its reach (dashed, clipped to the well)
    const Item* unit = nullptr; for (const Item& it : items) if (it.kind == UNIT) unit = &it;
    if (unit) {
        const double ux = MX(unit->at.x), uy = MY(unit->at.y), r = kUnitReach * sx;
        const Col bl = hx(0x5aa8ff);
        for (int i = 0; i < 160; i += 2) {
            const double a0 = 6.2832 * i / 160, a1 = 6.2832 * (i + 1) / 160;
            const double ax = ux + r * cos(a0), ay = uy + r * sin(a0), bx = ux + r * cos(a1), by = uy + r * sin(a1);
            if (ax > 0 && ax < sw && bx > 0 && bx < sw && ay > 0 && ay < sh && by > 0 && by < sh) subdash::line(PX + (ox + ax) * K, PY + (oy + ay) * K, PX + (ox + bx) * K, PY + (oy + by) * K, 1.5 * K, bl);
        }
        draw("mk_unit", ox + ux - 40, oy + uy - 40);
        draw("mklab_unit", ox + ux - width("mklab_unit") / 2, oy + uy + 44 - 15.5);
    }
    int row = 0;
    const auto* r0 = L(pg + ".row0"); const double step = L(pg + ".rowStep") ? (*L(pg + ".rowStep"))[0] : 67;
    const auto* rs = L(pg + ".rst");
    for (int i = 0; i < (int)items.size(); i++) {
        const Item& it = items[i];
        if (it.kind == UNIT || !okItem(it)) continue;
        const std::string kind = it.kind == CRANE ? "crane" : it.kind == ANCHOR ? "anchor" : "air", nm = rowName(it);
        const double mx0 = MX(it.at.x), my0 = MY(it.at.y);
        const double ax = PX + (ox + mx0 - 24) * K, ay = PY + (oy + my0 - 24) * K;
        const bool hm = it.reach && over(ax, ay, ax + 48 * K, ay + 48 * K);
        double ry = 0; bool hr = false;
        if (r0) { ry = (*r0)[1] + row * step; hr = it.reach && over(PX + (*r0)[0] * K, PY + ry * K, PX + ((*r0)[0] + (*r0)[2]) * K, PY + (ry + (*r0)[3]) * K); }
        const bool h = hm || hr;
        if (it.kind == RADAR) {   // no sprites of its own: the same marker and row, drawn (rows 332 x 61: icon at 27, text at 56, 18 and 14 px)
            badge(it, PX + (ox + mx0) * K, PY + (oy + my0) * K, 25.5 * K, h);
            txt(it.reach ? "Weather Radar" : "Weather Radar (out of reach)", PX + (ox + mx0) * K, PY + (oy + my0 + (it.at.y < myl - 60 ? -36 : 50) - 6) * K, 17 / 20.8, it.reach ? C_TXT : C_FAINT, true);
            if (it.reach) hit(ax, ay, ax + 48 * K, ay + 48 * K, H_ITEM, i);
            if (r0) {
                const double rx = PX + (*r0)[0] * K, y0 = PY + ry * K, rw = (*r0)[2] * K, rh = (*r0)[3] * K;
                rrect(rx, y0, rx + rw, y0 + rh, 8 * K, h ? C_ROWH : C_ROW);
                subdash::disc(rx + 27 * K, y0 + rh / 2, 17 * K, C_WELL, 28); icon(RADAR, rx + 27 * K, y0 + rh / 2, 10 * K, it.reach ? C_TXT : C_FAINT);
                txt("Weather Radar", rx + 56 * K, y0 + 22 * K, 18 / 20.8, it.reach ? C_TXT : C_FAINT);
                txt(it.reach ? "in reach" : "too far from the unit", rx + 56 * K, y0 + 41 * K, 14 / 20.8, it.reach ? C_DIM : C_FAINT);
                if (it.reach) hit(rx, y0, rx + rw, y0 + rh, H_ITEM, i);
                row++;
            }
            continue;
        }
        draw("mk_" + kind + (it.reach ? (h ? "_h" : "_n") : "_far"), ox + mx0 - 40, oy + my0 - 40);
        const std::string lab = "mklab_" + nm + (it.reach ? "_n" : "_far");
        draw(lab, it.reach ? ox + mx0 - width(lab) / 2 : ox + mx0 - 24, oy + my0 + (it.at.y < myl - 60 && it.reach ? -36 : 50) - 16.5);   // round 4: above only for a port-side attachment, decided on the boat's own axis (it flickered on the centreline)
        if (it.reach) hit(ax, ay, ax + 48 * K, ay + 48 * K, H_ITEM, i);
        if (r0) {
            draw("row_" + nm + (it.reach ? (h ? "_h" : "_n") : "_far"), (*r0)[0], ry);
            if (rs) {
                std::string sname = it.reach ? clean(itemState(it)) : "lock";
                if (!L("png.rst_" + sname)) sname = "stowed";
                draw("rst_" + sname, (*rs)[0] + (*rs)[2] - width("rst_" + sname), ry + ((*rs)[1] - (*r0)[1]));
            }
            if (it.reach) hit(PX + (*r0)[0] * K, PY + ry * K, PX + ((*r0)[0] + (*r0)[2]) * K, PY + (ry + (*r0)[3]) * K, H_ITEM, i);
            row++;
        }
    }
    if (r0) draw("hint_ship", (*r0)[0], (*r0)[1] + row * step);
    (void)W; (void)H;
}

// ---- the window, from the HUD's ReceiveDrawHUD ----
}
#include "deck_radar.hpp"
namespace deckui {
static int onDrawHUD(uintptr_t hud, uintptr_t func, void* parms, void*) {
    if (!kOpen) return 0;
    static int oCanvas = off(classOf(hud), "Canvas"), oW = off(func, "SizeX"), oH = off(func, "SizeY");
    static bool said = false;
    if (!subdash::inited) subdash::init();
    const uintptr_t cv = oCanvas >= 0 ? get<uintptr_t>(hud + oCanvas) : 0;
    if (!subdash::ok || !cv) { if (!said) { said = true; MT_LOG("deck controls: cannot draw (canvas %s, sub dash functions %s)", cv ? "yes" : "NO", subdash::ok ? "yes" : "NO -- [SubDash] Disabled?"); } return 0; }
    if (!said) { said = true; MT_LOG("deck controls: drawing on the HUD canvas"); }
    canvasW = oW >= 0 ? *(int*)((unsigned char*)parms + oW) : 1920; canvasH = oH >= 0 ? *(int*)((unsigned char*)parms + oH) : 1080;
    K = canvasH / 1080 * kScale;
    subdash::canvas = cv;
    hits.clear(); ctls.clear();
    if (radarDraw(cv, hud, canvasW, canvasH)) { subdash::canvas = 0; return 0; }
    const Item* pg = pageItem();
    if (spr::init() && (!pg || pg->kind == CRANE)) {   // the mockup's own pieces
        K = canvasH / 1080 * kScale;
        const auto* sz = spr::L(pg ? "pages.crane_0.size" : "pages.ship.size");
        const double W = (sz ? (*sz)[0] : 1240) * K, H = (sz ? (*sz)[1] : 640) * K;
        if (winX < 0 || winW != W) { winX = (canvasW - W) / 2; winY = (std::max)(0.0, (canvasH - H) / 2 - 40 * K); winW = W; winH = H; }
        winX = (std::max)(0.0, (std::min)(canvasW - W, winX)); winY = (std::max)(0.0, (std::min)(canvasH - H, winY));
        spr::PX = winX; spr::PY = winY; spr::ctxObj = hud;
        if (pg) { drawCraneSprites(*pg, W, H); banner(winX, winY, W); if (const auto* bb = spr::L("pages.crane_0.back"); bb && hasUnit) radarButton(winX + ((*bb)[0] - 10) * K, winY + (*bb)[1] * K, 18 / 20.8); } else { drawShipSprites(W, H); if (const auto* xb = spr::L("pages.ship.x")) radarButton(winX + ((*xb)[0] - 10) * K, winY + (*xb)[1] * K, 18 / 20.8); }
        if (now_s - statusAt < 8 && !status.empty()) txt(status.c_str(), winX + 440 * K, winY + winH - 31 * K, 15.0 / 20.8, C_NOTE, false, W - 470 * K);
        hit(winX, winY, winX + W, winY + 70 * K, H_TITLE);
        subdash::canvas = 0;
        return 0;
    }
    const double W = (pg ? 600 : 900) * K, bodyH = (pg ? pageHeight(*pg) : 370) * K, H = 80 * K + bodyH + 50 * K;
    if (winX < 0 || winW != W || winH != H) { if (winX < 0 || winW == 0) { winX = (canvasW - W) / 2; winY = canvasH * 0.09; } else { winX += (winW - W) / 2; } winW = W; winH = H; }
    winX = (std::max)(0.0, (std::min)(canvasW - W, winX)); winY = (std::max)(0.0, (std::min)(canvasH - H, winY));
    const double x0 = winX, y0 = winY, x1 = x0 + W, y1 = y0 + H;
    rrect(x0 - 2 * K, y0 - 2 * K, x1 + 2 * K, y1 + 2 * K, 15 * K, hx(0x3a3d43));   // a thin rim, no offset shadow (it read as a second box in game)
    rrect(x0, y0, x1, y1, 14 * K, C_PANEL);
    // title bar
    for (int r = 0; r < 3; r++) for (int c = 0; c < 2; c++) subdash::disc(x0 + 22 * K + c * 9 * K, y0 + 30 * K + r * 9 * K, 2.6 * K, C_FAINT, 8);
    char t[160];
    const std::string boatName = displayName(boat.o);
    txt(pg ? itemName(*pg).c_str() : "Deck Control", x0 + 46 * K, y0 + 30 * K, 1.3, C_TXT);
    snprintf(t, sizeof t, "%s%s", boatName.c_str(), pg ? (pg->reach ? "" : "  |  out of reach") : hasUnit ? "  |  top view" : "");
    txt(t, x0 + 46 * K, y0 + 58 * K, 0.7, C_DIM);
    const double bx1 = x1 - 18 * K, by0 = y0 + 22 * K, by1 = by0 + 38 * K;
    { const bool h = over(bx1 - 40 * K, by0, bx1, by1); rrect(bx1 - 40 * K, by0, bx1, by1, 7 * K, h ? C_RED : C_BTN);
      subdash::line(bx1 - 27 * K, by0 + 12 * K, bx1 - 13 * K, by1 - 12 * K, 2.5 * K, C_TXT); subdash::line(bx1 - 13 * K, by0 + 12 * K, bx1 - 27 * K, by1 - 12 * K, 2.5 * K, C_TXT);
      hit(bx1 - 40 * K, by0, bx1, by1, H_CLOSE); }
    if (pg && hasUnit) button(bx1 - 140 * K, by0, bx1 - 52 * K, by1, "Back", 0, H_BACK, 0);
    if (!pg || hasUnit) radarButton(bx1 - (pg ? 150 : 50) * K, by0);
    // body
    const double bx0 = x0 + 20 * K, bw = W - 40 * K, byB = y0 + 80 * K;
    if (pg) { drawPage(*pg, bx0, byB, bw, bodyH); if (pg->kind == CRANE) banner(x0, y0, W); } else { pageNeed = 0; drawOverview(bx0, byB, bw, bodyH); }
    // footer: keys, then the last message
    const double fy = y1 - 25 * K;
    double kx = bx0;
    auto key = [&](const char* k, double wk) { rrect(kx, fy - 12 * K, kx + wk, fy + 12 * K, 4 * K, C_TXT); txt(k, kx + wk / 2, fy, 0.62, C_PANEL, true); kx += wk + 6 * K; };
    key("Esc", 40 * K); key("X", 26 * K);   // no Esc hint: the game's own menu takes Esc too (24 Dec test), Esc still closes the panel
    if (now_s - statusAt < 8) txt(status.c_str(), kx + 4 * K, fy, 0.62, C_NOTE, false, x1 - kx - 24 * K);   // the last message replaces the hint
    else txt("close      drag the title bar to move", kx + 4 * K, fy, 0.62, C_FAINT);
    hit(x0, y0, x1, y0 + 72 * K, H_TITLE);   // last: the buttons above win (hits are searched front to back)
    CURSORINFO ci{sizeof ci};
    if (!(GetCursorInfo(&ci) && (ci.flags & CURSOR_SHOWING) && ci.hCursor) && mx >= 0) {   // the system cursor hidden: draw an arrow
        const double a = 22 * K;
        for (int i = 0; i <= 20; i++) { const double t = i / 20.0; subdash::line(mx, my + a * t, mx + a * 0.62 * t + 1, my + a * t, a / 20 + 1, C_TXT); }
        subdash::line(mx, my, mx, my + a, 2 * K, C_WELL); subdash::line(mx, my, mx + a * 0.62, my + a, 2 * K, C_WELL); subdash::line(mx, my + a, mx + a * 0.62, my + a, 2 * K, C_WELL);
    }
    subdash::canvas = 0;
    return 0;
}


#ifdef DECK_PROBE
// ---- 24 Dec 2026 test hook (build_decktest.bat only): plugins\deck_probe.cmd, read every 0.5 s and deleted; one command a
// line, every answer logged as "PROBE ...". dc_work/deck_ui_design/deck_probe.py writes the file, presses keys and clicks.
static void probeTick() {
    static double at = -1e9;
    if (now_s - at < 0.5 && now_s >= at) return;
    at = now_s;
    const std::wstring path = gameDir() + L"plugins\\deck_probe.cmd";
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"r") || !f) return;
    std::vector<std::string> lines; char b[256];
    while (fgets(b, sizeof b, f)) { std::string l(b); while (!l.empty() && (l.back() == '\n' || l.back() == '\r' || l.back() == ' ')) l.pop_back(); if (!l.empty()) lines.push_back(l); }
    fclose(f); _wremove(path.c_str());
    const uintptr_t p = gLocalPawn;
    for (const std::string& c : lines) {
        if (c == "WHERE") {
            const Vec me = p ? vec(p, fLoc) : Vec{};
            MT_LOG("PROBE WHERE pawn %s at %.0f %.0f %.0f; %d units, open %d", p ? objName(classOf(p)).c_str() : "none", me.x, me.y, me.z, (int)units.size(), (int)kOpen);
            for (auto& kv : units) if (alive(kv.second)) { const Vec u = vec(kv.second.o, fLoc); MT_LOG("PROBE UNIT %s at %.0f %.0f %.0f", objName(classOf(kv.first)).c_str(), u.x, u.y, u.z); }
        } else if (c == "GOUNIT" || c == "GOUNITFAR") {
            if (!p || api->is_a(classOf(p), cVeh)) { MT_LOG("PROBE GOUNIT: the pawn is %s -- exit the vehicle first", p ? "a vehicle" : "missing"); continue; }
            uintptr_t u = 0, v = 0; for (auto& kv : units) if (alive(kv.second)) { u = kv.second.o; v = kv.first; }
            if (!u) { MT_LOG("PROBE GOUNIT: no Deck Control Unit on any boat (yet)"); continue; }
            const Vec uw = vec(u, fLoc), bw = vec(v, fLoc);
            Vec d = bw + uw * -1; d.z = 0; const double n = sqrt(dot(d, d)); if (n > 1) d = d * (1 / n);
            const Vec to = uw + d * (c == "GOUNIT" ? 150.0 : 1000.0) + Vec{0, 0, 120};
            static uintptr_t fSet = findFn("K2_SetActorLocation", "Actor");
            alignas(16) unsigned char q[0x200] = {0};
            memcpy(q + off(fSet, "NewLocation"), &to, 24); q[off(fSet, "bTeleport")] = 1;
            api->process_event(p, fSet, q);
            MT_LOG("PROBE GOUNIT: moved to %.0f %.0f %.0f (unit %.0f %.0f %.0f on %s)", to.x, to.y, to.z, uw.x, uw.y, uw.z, objName(classOf(v)).c_str());
        } else if (c == "OPEN") {
            uintptr_t v = 0; for (auto& kv : units) if (alive(kv.second)) v = kv.first;
            if (v) openOn(v, 0);
            MT_LOG("PROBE OPEN %s", v ? "done" : "no unit");
        } else if (c == "DUMP") {
            MT_LOG("PROBE CANVAS %.0f %.0f open %d page %d win %.0f %.0f %.0f %.0f mouse %.0f %.0f", canvasW, canvasH, (int)kOpen, pageAct ? 1 : 0, winX, winY, winW, winH, mx, my);
            for (const Hit& h : hits) {
                std::string lab = h.what == H_TITLE ? "title" : h.what == H_CLOSE ? "close" : h.what == H_BACK ? "back"
                                : h.what == H_ITEM ? (h.arg < (int)items.size() ? itemName(items[h.arg]) : "?") : h.arg < (int)ctls.size() ? ctls[h.arg].label : "?";
                MT_LOG("PROBE HIT %d %d %.0f %.0f %.0f %.0f %s", h.what, h.arg, h.x0, h.y0, h.x1, h.y1, lab.c_str());
            }
        } else if (c == "STATE") {
            for (auto& B : fishing::boats) for (auto& cr : B.cranes) {
                const uintptr_t* lv = cr.slot >= 0 && cr.slot < 16 ? B.lev[cr.slot] : nullptr;
                MT_LOG("PROBE CRANE %s arm %.2f low %.2f open %.2f levers %d%d%d%d", objName(classOf(B.veh.o)).c_str(), cr.armK, cr.lowK, cr.openK,
                       lv && lv[0] ? (int)fishing::leverOn(lv[0]) : -1, lv && lv[1] ? (int)fishing::leverOn(lv[1]) : -1, lv && lv[2] ? (int)fishing::leverOn(lv[2]) : -1, lv && lv[3] ? (int)fishing::leverOn(lv[3]) : -1);
            }
            MT_LOG("PROBE STATE status '%s'", status.c_str());
        } else MT_LOG("PROBE unknown command %s", c.c_str());
    }
}
#endif

// ---- every frame (anchor::tick calls this) ----
static void tickInner() {
    readIni();
#ifdef DECK_PROBE
    probeTick();
#endif
    if (!alive(ctxVeh) || !fishing::engineOk() || !fishing::leversOk()) return;
    static double watchAt = -1e9; static bool wDraw = false;
    if (!wDraw && now_s - watchAt > 10) {   // walks every object once: not every frame
        watchAt = now_s;
        static const char* d[] = {"ReceiveDrawHUD"};
        if ((wDraw = api->watch_functions(d, 1, onDrawHUD, nullptr) != 0)) MT_LOG("deck controls: watching the HUD's draw");
    }
    const bool auth = fishing::authority();
    if (now_s - airScan > 2 || now_s < airScan) { airScan = now_s; airScanBoats(auth); }
    if (now_s - airAt > 0.25 || now_s < airAt) { airAt = now_s; airTick(); }
    checkPending();
    for (size_t i = 0; i < later.size();) { if (now_s >= later[i].at) { const Ctl c = later[i].c; later.erase(later.begin() + i); if (!fishing::leverOn(c.door)) act(c); } else i++; }
    // keys: edges only, and only with the game's window in front
    // crane2 round 4 (user): F is the only key that opens -- at a Deck Control Unit the whole panel, at one of our attachments
    // its page; no K. Esc and X close.
    static bool xWas = false, escWas = false, lWas = false, uWas = false;
    const bool f = gameFocused();
    const bool xNow = f && typing::down(kUseKey2), esc = f && typing::down(VK_ESCAPE),
               lb = f && (GetAsyncKeyState(VK_LBUTTON) & 0x8000), use = f && typing::down(kUseKey);
    if (use && !uWas && !kOpen && gLocalPawn && !api->is_a(classOf(gLocalPawn), cVeh)) {
        if (typing::cursorUp()) MT_LOG("deck controls: F left alone, another window is open");
        else if (const uintptr_t u = lookedAt(nullptr, 0)) {
            static const int oCross = off(api->find_object("Class", "MotorTownPlayerController", "/Script/MotorTown"), "LC_CrosshairTargetActor");
            const uintptr_t pc = fishing::localPC(), g = pc && oCross >= 0 ? get<uintptr_t>(pc + oCross) : 0;
            MT_LOG("deck controls: F at %s (the game's own crosshair: %s)", objName(classOf(u)).c_str(), g ? objName(classOf(g)).c_str() : "nothing");
            bool whole; if (const uintptr_t v = boatOf(u, whole)) if (alive({get<int>(v + L().obj_index), v})) openOn(v, whole ? 0 : u, whole ? u : 0);   // else a weather radar: its own plugin opens it
        }
    }
    if (kOpen && ((esc && !escWas) || (xNow && !xWas))) { eatEsc = true; eatAt = now_s; }
    if (kOpen && ((esc && !escWas) || (xNow && !xWas))) setOpen(false);
    if (!kOpen && escWnd && (!eatEsc || (now_s - eatAt > 1 && !((GetAsyncKeyState(VK_ESCAPE) | GetAsyncKeyState(kUseKey2)) & 0x8000)))) { eatEsc = false; escHook(false); }
    xWas = xNow; escWas = esc; uWas = use;
    if (kOpen && !stillAboard()) setOpen(false);   // left the boat (or drives another): closed
    if (!kOpen) { lWas = lb; return; }
    { static bool again = false; if (now_s - openAt < 0.1) again = false; else if (!again && now_s - openAt > 0.4) { again = true; inputMode(true); } }
    cursorBits(true);
    // the mouse, in canvas pixels (the client area maps onto the canvas)
    POINT pt; RECT cr; HWND h = GetForegroundWindow();
    if (h && GetCursorPos(&pt) && ScreenToClient(h, &pt) && GetClientRect(h, &cr) && cr.right > 0 && cr.bottom > 0) { mx = pt.x * canvasW / cr.right; my = pt.y * canvasH / cr.bottom; }
    {   // 3 s after opening, once a session: does the cursor move, is the system cursor showing
        static bool told = false; static double x0 = -1, y0 = -1, moved = 0;
        if (now_s - openAt < 0.1) { x0 = mx; y0 = my; moved = 0; }
        moved = (std::max)(moved, fabs(mx - x0) + fabs(my - y0));
        if (!told && now_s - openAt > 3) {
            told = true; CURSORINFO ci{sizeof ci};
            const bool shown = GetCursorInfo(&ci) && (ci.flags & CURSOR_SHOWING) && ci.hCursor;
            MT_LOG("deck controls: 3 s open: cursor moved %.0f px, system cursor %s, canvas %.0f x %.0f", moved, shown ? "showing" : "HIDDEN (the panel draws its own)", canvasW, canvasH);
        }
    }
    if (dragging) { if (lb) { winX = mx - dragDX; winY = my - dragDY; } else dragging = false; }
    if (lb && !lWas) {   // clicks use the hits of the last draw, before the items are rebuilt below
        for (const Hit& ht : hits) {
            if (mx < ht.x0 || mx > ht.x1 || my < ht.y0 || my > ht.y1) continue;
            if (ht.what == H_TITLE) { dragging = true; dragDX = mx - winX; dragDY = my - winY; }
            else if (ht.what == H_CLOSE) setOpen(false);
            else if (ht.what == H_BACK) pageAct = 0;
            else if (ht.what == H_RADAR || (ht.what == H_ITEM && ht.arg < (int)items.size() && items[ht.arg].kind == RADAR)) { radarOn = true; MT_LOG("deck controls: the weather page"); }
            else if (ht.what == H_ITEM && ht.arg < (int)items.size()) pageAct = items[ht.arg].act.o;
            else if (ht.what == H_CTL && ht.arg < (int)ctls.size()) { const Ctl& c = ctls[ht.arg]; if (!c.lock.empty()) say(c.lock); else act(c); }
            break;
        }
    }
    lWas = lb;
    if (!kOpen) return;
    buildItems();
    {   const Item* pi = pageItem();
        trouble = pi && pi->kind == CRANE ? fishing::netTrouble(fishing::boats[pi->bi], fishing::boats[pi->bi].cranes[pi->ci]) : "";
        tooShallow = trouble.rfind("WATER", 0) == 0; }
    if (pageAct && !pageItem()) { if (hasUnit) pageAct = 0; else setOpen(false); }   // the attachment went
    else if (!pageAct && !hasUnit) setOpen(false);                                     // the unit went
}
static void tick() {
    static bool off_ = false;
    if (off_) return;
    try { tickInner(); }
    catch (const std::exception& e) { off_ = true; setOpen(false); MT_LOG("deck controls: OFF for this session -- %s", e.what()); }
    catch (...) { off_ = true; setOpen(false); MT_LOG("deck controls: OFF for this session -- an unknown C++ exception"); }
}

}  // namespace deckui
// For mt_plugin_StormWeather (radar_host.hpp): the unit looked at, his radars counted too; one decision for every F unit. Game thread.
extern "C" __declspec(dllexport) uintptr_t BT_FPick(const uintptr_t* extra, int n) { return deckui::lookedAt(extra, n); }
