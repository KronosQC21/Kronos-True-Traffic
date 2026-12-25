#include "traffic.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>
#include <utility>
#include <vector>

#include "lanes.h"
#include "logic.h"
#include "natives.h"
#include "sound.h"

namespace traffic {
namespace {

using logic::Personality;

constexpr double kScanEvery = 0.25;
constexpr double kCheckDriverEvery = 5.0;
constexpr int kGameChecksPerScan = 6; // looking for the game's own lane changes reads a car's whole plan
constexpr double kCrashLasts = 30.0;
constexpr Hash kFullBeam = 0xE3A0BAC9, kLowBeam = 0xC6A2C4F2;
constexpr int kHazards = 2;
constexpr Hash kNormalDriving = 786603, kAvoidTraffic = 786468; // driving styles
constexpr double kTimeToStop = 10.0; // seconds of driving on before an officer calls it fleeing
constexpr float kEscaped = 120.0f;   // metres

enum class Phase { Idle, Waiting, Signalling, Changing, Holding };
enum class Reason { Flash, Crash, Siren };

// A vehicle as seen in the last scan.
struct Seen { Entity car; Vector3 position; logic::Vec2 forward; float speed; };

struct Driver {
    Seen at{};
    Entity ped;
    bool eligible = false, managed = false;
    float distance = 0; // from the player
    double checkedAt = -10, sampledAt = -10, gameCheckedAt = -10;
    float sampledSpeed = 0;
    Vector3 sampledPosition;
    Personality kind = Personality::Normal;
    int appliedKind = -1;

    Phase phase = Phase::Idle;
    Reason reason = Reason::Flash;
    int side = 0, gameSide = 0;
    bool triedOtherSide = false;
    double phaseAt = 0, giveUpAt = 0, cooldownUntil = 0, sirenRetryAt = 0;

    double hazardUntil = 0, crashedUntil = 0, slowUntil = 0, boostUntil = 0;
    int flashSeen = 0;
    bool shoulder = false; // pulling half off the road, there being no lane to move to
    int lamps = 0; // the indicators we set: 0 none, -1 left, 1 right, 2 both
    float factor = 1.0f;
    uint32_t scan = 0;
};

struct Site { Entity car; logic::Vec2 position; double until; };
struct Blink { Entity car; double start; bool full, low; };
struct Annoyance { int flashes = 0; double last = 0; }; // one officer's patience
struct Chaser { Entity car; double since; };
// The officer pulling you over: how long you have driven on, and how long you have now been waiting.
struct Ticket { bool active = false; Entity car, officer; double checkedAt = 0, moved = 0, waited = 0; };

using Key = std::pair<uint64_t, uint64_t>;
Key KeyOf(const Entity& e) { return {e.a, e.b}; }

std::map<Key, Driver> g_drivers;
std::vector<Seen> g_seen;      // every vehicle in range, also those we leave alone
std::vector<Seen> g_emergency; // sirens going
std::vector<Site> g_sites;
std::vector<Blink> g_blinks;
std::map<Key, Annoyance> g_annoyed;
std::vector<Chaser> g_chasers; // officers whose siren we switched on
Ticket g_ticket;
char g_ticketText[96];
const char* g_notice = nullptr;
double g_flashedAt = -10;
Driver g_player;               // only the speed samples are used
Seen g_playerCar{};
bool g_driving = false;
double g_scannedAt = -10, g_weatherAt = -10;
float g_caution = 1.0f;
double g_flashUntil = 0;
int g_flash = 0, g_flashAnswered = 0;
uint32_t g_scan = 0;
int g_gameChecks = 0;

// Time spent, summed over a few seconds.
struct Meter { double list = 0, cars = 0, decide = 0, lane = 0, worst = 0, since = 0; int frames = 0; };
Meter g_meter;
Cost g_cost{0, 0};

using Clock = std::chrono::steady_clock;
double Since(Clock::time_point start) { return std::chrono::duration<double, std::milli>(Clock::now() - start).count(); }

// ---- Natives that natives.h only knows by hash ----------------------------------------------------------------------

bool IsCop(const Entity& ped) { return vh::invoke<BOOL>(0xCC532654BF7AE433ull, ped) != 0; }
bool IsPoliceCar(const Entity& car) { return vh::invoke<BOOL>(0x1A222320871FDED3ull, car) != 0; }
bool LightsOn(const Entity& car, Hash group) { return vh::invoke<BOOL>(0x67AB7A0838693A63ull, car, group) != 0; }
void SetLights(const Entity& car, Hash group, bool on) { vh::invoke<void>(0x322DBCF7D628E999ull, car, group, on, 0, 0); }
void ReleaseLights(const Entity& car, Hash group) { vh::invoke<void>(0xE4DD7ADCA161102Bull, car, group, false, 0, 0); }
void SetSiren(const Entity& car, bool on) { vh::invoke<void>(0x23E82748BCEE97B8ull, car, on ? 1 : 0, 0, 0); }

bool Exists(const Entity& e) { return e.valid() && ENTITY::DOES_ENTITY_EXIST(e); }

bool SirenGoing(const Entity& car) // lights alone are not a call
{
    return VEHICLE::IS_VEHICLE_SIREN_ON(car) && VEHICLE::IS_VEHICLE_SIREN_AUDIO_ON(car);
}

float Dot(logic::Vec2 a, logic::Vec2 b) { return a.x * b.x + a.y * b.y; }
logic::Vec2 Flat(const Vector3& v) { return {v.x, v.y}; }

float Distance(const Vector3& a, const Vector3& b)
{
    const float x = a.x - b.x, y = a.y - b.y, z = a.z - b.z;
    return std::sqrt(x * x + y * y + z * z);
}

Seen Look(const Entity& car, const Vector3& position)
{
    const Vector3 f = ENTITY::GET_ENTITY_FORWARD_VECTOR(car);
    const float len = std::sqrt(f.x * f.x + f.y * f.y);
    const logic::Vec2 forward = len > 0.01f ? logic::Vec2{f.x / len, f.y / len} : logic::Vec2{0, 1};
    return {car, position, forward, ENTITY::GET_ENTITY_SPEED(car)};
}

// An ordinary driver on an ordinary drive: nobody from a mission, no police, not the player.
bool Ordinary(const Entity& car, Entity& ped)
{
    ped = VEHICLE::GET_PED_IN_VEHICLE_SEAT(car, -1);
    return Exists(ped) && PED::IS_PED_HUMAN(ped) && !PED::IS_PED_A_PLAYER(ped) && !PED::IS_PED_DEAD_OR_DYING(ped, TRUE) &&
           !ENTITY::IS_ENTITY_A_MISSION_ENTITY(ped) && !ENTITY::IS_ENTITY_A_MISSION_ENTITY(car) && !IsCop(ped) && !IsPoliceCar(car);
}

// ---- Indicators and headlights --------------------------------------------------------------------------------------

void Indicate(Driver& d, int lamps)
{
    if (lamps == d.lamps)
        return;
    VEHICLE::SET_VEHICLE_INDICATOR_LIGHTS(d.at.car, TRUE, lamps == -1 || lamps == kHazards); // left
    VEHICLE::SET_VEHICLE_INDICATOR_LIGHTS(d.at.car, FALSE, lamps == 1 || lamps == kHazards); // right
    d.lamps = lamps;
}

void StartBlink(const Entity& car, double now)
{
    for (const Blink& b : g_blinks)
        if (b.car == car)
            return;
    g_blinks.push_back({car, now, LightsOn(car, kFullBeam), LightsOn(car, kLowBeam)});
}

void EndBlink(const Blink& b)
{
    if (!Exists(b.car))
        return;
    SetLights(b.car, kFullBeam, b.full);
    SetLights(b.car, kLowBeam, b.low);
    ReleaseLights(b.car, kFullBeam);
    ReleaseLights(b.car, kLowBeam);
}

// Two short flashes. By day the low beam blinks too, or nothing would show.
void Blinks(double now)
{
    for (size_t i = 0; i < g_blinks.size();) {
        const Blink& b = g_blinks[i];
        const double t = now - b.start;
        if (t >= 0.54 || !Exists(b.car)) {
            EndBlink(b);
            g_blinks.erase(g_blinks.begin() + i);
            continue;
        }
        const bool on = t < 0.12 || (t >= 0.22 && t < 0.34);
        SetLights(b.car, kLowBeam, on || b.low); // set every frame: the game may set it back
        SetLights(b.car, kFullBeam, on);
        i++;
    }
}

// ---- Police ----------------------------------------------------------------------------------------------------------

bool Officer(const Entity& car, const Entity& ped)
{
    return Exists(ped) && !PED::IS_PED_A_PLAYER(ped) && !PED::IS_PED_DEAD_OR_DYING(ped, TRUE) && IsCop(ped) &&
           !ENTITY::IS_ENTITY_A_MISSION_ENTITY(ped) && !ENTITY::IS_ENTITY_A_MISSION_ENTITY(car);
}

// The officer keeps to this task instead of going back to his patrol.
void Hold(const Entity& officer, bool hold)
{
    PED::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS(officer, hold);
    PED::SET_PED_KEEP_TASK(officer, hold);
}

// Siren on, and he comes to you. Stop for him and it is a ticket; drive on and it is a wanted level.
void PullPlayerOver(const Entity& car, const Entity& officer, const Entity& mine, double now)
{
    g_ticket = {true, car, officer, now, 0.0, 0.0};
    SetSiren(car, true);
    Hold(officer, true);
    TASK::TASK_VEHICLE_FOLLOW(officer, car, mine, 30.0f, kAvoidTraffic, 8, FALSE);
    g_notice = "Police: stop and wait for your ticket, or be wanted";
}

// The officer goes back to driving around.
void EndTicket()
{
    if (!g_ticket.active)
        return;
    g_ticket.active = false;
    g_annoyed.clear();
    if (!Exists(g_ticket.car))
        return;
    SetSiren(g_ticket.car, false);
    if (!Officer(g_ticket.car, g_ticket.officer))
        return;
    Hold(g_ticket.officer, false);
    TASK::CLEAR_PED_TASKS(g_ticket.officer, TRUE, FALSE);
    TASK::TASK_VEHICLE_DRIVE_WANDER(g_ticket.officer, g_ticket.car, 15.0f, kNormalDriving, FALSE);
}

void Fine(int amount)
{
    const int64_t pay = (std::min)(static_cast<int64_t>(amount), moneyGet(VH_MONEY_WALLET));
    if (pay > 0 && moneyAdd(VH_MONEY_WALLET, -pay))
        std::snprintf(g_ticketText, sizeof g_ticketText, "Ticket for annoying an officer: $%d paid", static_cast<int>(pay));
    else
        std::snprintf(g_ticketText, sizeof g_ticketText, "Ticket for annoying an officer: let off with a warning");
    g_notice = g_ticketText;
}

void Pursue(const Settings& set, double now)
{
    Ticket& t = g_ticket;
    if (!t.active)
        return;
    const double passed = now - t.checkedAt;
    t.checkedAt = now;
    const Entity me = PLAYER::PLAYER_PED_ID();
    if (!Exists(me) || !Exists(t.car) || !Officer(t.car, t.officer)) {
        EndTicket();
        return;
    }
    if (PLAYER::GET_PLAYER_WANTED_LEVEL(me) > 0) { // the game's police have it from here
        t.active = false;
        g_chasers.push_back({t.car, now});
        return;
    }
    const Entity mine = PED::GET_VEHICLE_PED_IS_USING(me, FALSE);
    const Entity body = Exists(mine) ? mine : me;
    const float away = Distance(ENTITY::GET_ENTITY_COORDS(body, TRUE), ENTITY::GET_ENTITY_COORDS(t.car, TRUE));
    const bool stopped = ENTITY::GET_ENTITY_SPEED(body) < 1.0f;
    if (stopped) {
        t.waited += passed;
    } else {
        t.moved += passed;
        t.waited = 0;
    }

    if (t.moved > kTimeToStop || away > kEscaped) {
        t.active = false;
        Hold(t.officer, false);
        PLAYER::VI_RAISE_PLAYER_WANTED_LEVEL(me, 1);
        g_chasers.push_back({t.car, now});
        g_notice = "You did not stop: the police are after you";
    } else if (stopped && t.waited >= 2.0 && away < 15.0f) {
        Fine(set.fine);
        EndTicket();
    } else if (t.waited > 30.0) { // he can't get to you
        EndTicket();
    }
}

// Flash at the same officer often enough and he pulls you over.
void Provoke(const Settings& set, const Entity& me, const Entity& mine, double now)
{
    if (PLAYER::GET_PLAYER_WANTED_LEVEL(me) > 0 || g_ticket.active)
        return;
    const auto own = std::find_if(g_seen.begin(), g_seen.end(), [&](const Seen& s) { return s.car == mine; });
    if (own == g_seen.end())
        return;
    std::vector<std::pair<float, Entity>> ahead;
    for (const Seen& s : g_seen) {
        float metres, right;
        logic::Relative(Flat(own->position), own->forward, Flat(s.position), metres, right);
        if (s.car != mine && metres > 0 && metres < 60.0f && std::fabs(right) < 8.0f &&
            std::fabs(s.position.z - own->position.z) < 6.0f)
            ahead.push_back({metres, s.car});
    }
    std::sort(ahead.begin(), ahead.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    for (const auto& entry : ahead) {
        const Entity car = entry.second;
        const Entity driver = VEHICLE::GET_PED_IN_VEHICLE_SEAT(car, -1);
        if (!Officer(car, driver))
            continue;
        Annoyance& a = g_annoyed[KeyOf(car)];
        if (now - a.last > 15.0)
            a.flashes = 0; // he has forgotten
        a.last = now;
        if (++a.flashes >= set.copFlashes) {
            a.flashes = 0;
            PullPlayerOver(car, driver, mine, now);
        }
        return; // only the nearest officer takes it personally
    }
}

void CallOff()
{
    for (const Chaser& c : g_chasers)
        if (Exists(c.car))
            SetSiren(c.car, false);
    g_chasers.clear();
}

// Once you have shaken them off, the siren we switched on goes off.
void EndChases(double now)
{
    if (!g_chasers.empty() && now - g_chasers.back().since > 3.0 && PLAYER::GET_PLAYER_WANTED_LEVEL(PLAYER::PLAYER_PED_ID()) == 0)
        CallOff();
}

// ---- Scanning -------------------------------------------------------------------------------------------------------

// Samples the speed and notes a crash site when it drops like only a hit drops it.
void Watch(Driver& d, const Seen& s, double now)
{
    const float seconds = static_cast<float>(now - d.sampledAt);
    const bool jumped = Distance(s.position, d.sampledPosition) > 15.0f; // teleported or spawned, not driven
    if (!jumped && logic::IsCrash(d.sampledSpeed, s.speed, seconds) && d.crashedUntil <= now) {
        d.crashedUntil = now + kCrashLasts;
        bool known = false;
        for (Site& site : g_sites) {
            const float x = site.position.x - s.position.x, y = site.position.y - s.position.y;
            known = known || x * x + y * y < 100.0f;
        }
        if (!known)
            g_sites.push_back({s.car, Flat(s.position), now + kCrashLasts});
    }
    d.sampledAt = now;
    d.sampledSpeed = s.speed;
    d.sampledPosition = s.position;
}

void Forget(Driver& d)
{
    if (d.lamps && Exists(d.at.car))
        Indicate(d, 0);
    lanes::Release(d.at.car);
}

// Stops managing a driver who stays in view.
void LetGo(Driver& d)
{
    Forget(d);
    d.managed = false;
    d.shoulder = false;
    d.phase = Phase::Idle;
    d.factor = 1.0f;
    d.gameSide = 0;
}

void Scan(const Settings& set, double now)
{
    static Entity all[1024];
    g_scan++;
    g_seen.clear();
    g_emergency.clear();
    g_driving = false;

    const Entity me = PLAYER::PLAYER_PED_ID();
    if (!Exists(me))
        return;
    const Vector3 origin = ENTITY::GET_ENTITY_COORDS(me, TRUE);
    const Entity mine = PED::GET_VEHICLE_PED_IS_USING(me, FALSE);
    const bool inCar = Exists(mine) && VEHICLE::GET_PED_IN_VEHICLE_SEAT(mine, -1) == me;
    const float radius = static_cast<float>((std::max)(set.reach, 160));

    const Clock::time_point listing = Clock::now();
    int n = worldGetAll(VH_WORLD_VEHICLES, all, 1024);
    g_meter.list += Since(listing);
    n = n > 1024 ? 1024 : n;
    for (int i = 0; i < n; i++) {
        const Entity car = all[i];
        const Vector3 position = ENTITY::GET_ENTITY_COORDS(car, TRUE);
        const float distance = Distance(position, origin);
        if (distance > radius)
            continue;
        const Seen s = Look(car, position);
        g_seen.push_back(s);
        const bool siren = SirenGoing(car);
        if (siren)
            g_emergency.push_back(s);
        if (inCar && car == mine) {
            g_playerCar = s;
            g_driving = true;
            if (set.crashes)
                Watch(g_player, s, now);
            continue;
        }

        Driver& d = g_drivers[KeyOf(car)];
        d.at = s;
        d.distance = distance;
        d.scan = g_scan;
        if (now - d.checkedAt >= kCheckDriverEvery || siren) {
            d.checkedAt = now;
            const bool eligible = !siren && Ordinary(car, d.ped);
            if (d.eligible && !eligible) {
                LetGo(d);
                d.appliedKind = -1;
            }
            d.eligible = eligible;
        }
        d.kind = logic::PersonalityOf(car.a, car.b, set.calm, set.aggressive);
        if (set.crashes)
            Watch(d, s, now);
    }

    for (auto it = g_drivers.begin(); it != g_drivers.end();) {
        if (it->second.scan == g_scan) {
            ++it;
            continue;
        }
        Forget(it->second);
        it = g_drivers.erase(it);
    }
    g_sites.erase(std::remove_if(g_sites.begin(), g_sites.end(), [now](const Site& s) { return s.until <= now; }), g_sites.end());
}

// The game's hash of a name (joaat of the lower-case name).
constexpr Hash Joaat(const char* name)
{
    uint32_t h = 0;
    for (; *name; name++) {
        h += static_cast<uint8_t>(*name);
        h += h << 10;
        h ^= h >> 6;
    }
    h += h << 3;
    h ^= h >> 11;
    return h + (h << 15);
}

float Caution()
{
    static constexpr Hash kFog[] = {
        Joaat("am_fog"), Joaat("am_veryfoggy"), Joaat("am_seafog"), Joaat("am_misty"), Joaat("am_patchymist"),
        Joaat("am_fog_w"), Joaat("am_veryfoggy_w"), Joaat("am_seafog_w"), Joaat("am_misty_w"), Joaat("am_patchymist_w"),
        Joaat("am_fog_sp"), Joaat("am_veryfoggy_sp"), Joaat("am_seafog_sp"), Joaat("am_misty_sp"), Joaat("am_patchymist_sp"),
        Joaat("am_fog_au"), Joaat("am_veryfoggy_au"), Joaat("am_seafog_au"), Joaat("am_misty_au"), Joaat("am_patchymist_au"),
        Joaat("fog"), Joaat("misty")};
    const Hash now[] = {MISC::GET_PREV_WEATHER_TYPE_HASH_NAME(), MISC::GET_NEXT_WEATHER_TYPE_HASH_NAME()};
    float fog = 0;
    for (Hash h : now)
        if (std::find(std::begin(kFog), std::end(kFog), h) != std::end(kFog))
            fog += 0.5f; // halfway while the weather turns
    return logic::CautionFactor(MISC::GET_RAIN_LEVEL(), MISC::GET_SNOW_LEVEL(), fog, CLOCK::GET_CLOCK_HOURS());
}

// ---- Lane changes ---------------------------------------------------------------------------------------------------

void GiveUp(Driver& d, double now)
{
    if (d.reason == Reason::Siren) {
        d.slowUntil = now + 3.0; // no lane to go to: let the emergency by
        d.sirenRetryAt = now + 5.0;
    }
    d.shoulder = false;
    d.phase = Phase::Idle;
    d.cooldownUntil = now + 5.0;
}

// No lane on the side tried. Flash to pass only ever goes right (the left lane is the fast one), off the road if it has
// to; others try left too.
void NoLane(const Settings& set, Driver& d, double now)
{
    if (d.reason == Reason::Flash && set.shoulder && !d.shoulder) {
        d.shoulder = true;
        d.phase = Phase::Waiting;
        d.phaseAt = now;
        return;
    }
    if (d.reason == Reason::Flash || d.triedOtherSide) {
        GiveUp(d, now);
        return;
    }
    d.side = -d.side;
    d.triedOtherSide = true;
    d.phase = Phase::Waiting;
    d.phaseAt = now;
}

// False when the driver cannot take it on now.
bool Ask(Driver& d, Reason reason, double now)
{
    const bool free = d.phase == Phase::Idle || (d.phase == Phase::Holding && reason == Reason::Siren && !d.shoulder);
    // A siren does not wait out the pause after another change, only after finding no lane for a siren.
    const double pausedUntil = reason == Reason::Siren ? d.sirenRetryAt : d.cooldownUntil;
    if (!free || !lanes::Ready() || d.crashedUntil > now || d.at.speed < 2.0f || now < pausedUntil)
        return false;
    const float reaction = reason == Reason::Siren ? 0.3f : logic::StyleOf(d.kind).reaction;
    d.phase = Phase::Waiting;
    d.reason = reason;
    d.side = 1;
    d.triedOtherSide = false;
    d.phaseAt = now + reaction;
    d.giveUpAt = now + reaction + 6.0;
    return true;
}

bool GapClear(const Driver& d)
{
    for (const Seen& o : g_seen) {
        if (o.car == d.at.car || Dot(o.forward, d.at.forward) < 0)
            continue;
        float ahead, right;
        logic::Relative(Flat(d.at.position), d.at.forward, Flat(o.position), ahead, right);
        const float beside = right * static_cast<float>(d.side);
        const float behindBy = 8.0f + (std::max)(0.0f, o.speed - d.at.speed) * 2.0f;
        const float aheadBy = 10.0f + (std::max)(0.0f, d.at.speed - o.speed) * 2.0f;
        if (beside > 1.5f && beside < 5.5f && ahead > -behindBy && ahead < aheadBy)
            return false;
    }
    return true;
}

// Nothing parked or driving where a car pulling off the road would go.
bool ShoulderClear(const Driver& d, float length)
{
    for (const Seen& o : g_seen) {
        if (o.car == d.at.car)
            continue;
        float ahead, right;
        logic::Relative(Flat(d.at.position), d.at.forward, Flat(o.position), ahead, right);
        if (right > 1.5f && right < 5.5f && ahead > -8.0f && ahead < length)
            return false;
    }
    return true;
}

void Step(const Settings& set, Driver& d, double now)
{
    const float v = d.at.speed;
    const float lead = (std::min)(2.0f + v * 0.2f, 59.0f);
    const float length = (std::min)((std::max)(v * 2.4f, 22.0f), 240.0f);
    const auto clear = [&] { return d.shoulder ? ShoulderClear(d, lead + length) : GapClear(d); };
    switch (d.phase) {
    case Phase::Idle:
        break;
    case Phase::Waiting:
        if (now < d.phaseAt)
            break;
        if (now > d.giveUpAt) {
            GiveUp(d, now);
        } else if (!d.shoulder && !lanes::HasLane(d.at.car, d.at.position, d.side, lead + length + 8.0f)) {
            NoLane(set, d, now); // before the indicator: nobody signals toward a lane that is not there
        } else if (clear()) {
            d.phase = Phase::Signalling;
            d.phaseAt = now + (set.signals ? logic::StyleOf(d.kind).signalTime : 0.0f);
        } else if (d.reason == Reason::Flash && !d.shoulder) {
            d.boostUntil = now + 0.5; // speed up to get in ahead of the car there
        }
        break;
    case Phase::Signalling: {
        if (!clear()) {
            d.phase = Phase::Waiting;
            d.phaseAt = now;
            break;
        }
        if (now < d.phaseAt)
            break;
        if (d.shoulder) {
            if (!lanes::PullOver(d.at.car, d.at.position, lead, length)) {
                GiveUp(d, now);
                break;
            }
            d.phase = Phase::Holding;
            d.phaseAt = now + 10.0;
            d.boostUntil = 0;
            break;
        }
        const lanes::Result result = lanes::ChangeLane(d.at.car, d.at.position, d.side, lead, length);
        if (result == lanes::Result::Started || result == lanes::Result::Keeping) {
            d.phase = Phase::Changing;
            d.phaseAt = now + (lead + length) / (std::max)(v, 5.0f) + 0.5;
        } else if (result == lanes::Result::Busy && now <= d.giveUpAt) {
            d.phaseAt = now + 0.3;
        } else if (result == lanes::Result::NoLane) {
            NoLane(set, d, now);
        } else {
            GiveUp(d, now);
        }
        break;
    }
    case Phase::Changing:
        if (now >= d.phaseAt) {
            d.phase = Phase::Holding;
            d.phaseAt = now + (d.reason == Reason::Siren ? 6.0 : 20.0);
        }
        break;
    case Phase::Holding:
        if (d.shoulder) { // until you are past, or it has waited long enough
            float ahead = 0, right;
            if (g_driving)
                logic::Relative(Flat(d.at.position), d.at.forward, Flat(g_playerCar.position), ahead, right);
            if (ahead > 8.0f || now >= d.phaseAt) {
                lanes::PullBack(d.at.car, d.at.position, length);
                d.shoulder = false;
                d.phase = Phase::Idle;
                d.cooldownUntil = now + 5.0;
            } else {
                lanes::PullOver(d.at.car, d.at.position, lead, length);
            }
            break;
        }
        lanes::StayOut(d.at.car, d.at.position, -d.side);
        if (now >= d.phaseAt) {
            d.phase = Phase::Idle;
            d.cooldownUntil = now + 5.0;
        }
        break;
    }
}

// ---- Decisions ------------------------------------------------------------------------------------------------------

// Is `d` in the lane of the vehicle `behind`, going the same way, within `reach` metres ahead of it?
bool InTheWay(const Driver& d, const Seen& behind, float reach, float& ahead)
{
    float right;
    logic::Relative(Flat(behind.position), behind.forward, Flat(d.at.position), ahead, right);
    return Dot(behind.forward, d.at.forward) > 0.7f && ahead > 3.0f && ahead < reach && std::fabs(right) < 2.2f &&
           std::fabs(behind.position.z - d.at.position.z) < 6.0f;
}

void AnswerFlash(const Settings& set, double now)
{
    if (now >= g_flashUntil || !g_driving)
        return;
    const float reach = (std::min)(static_cast<float>(set.reach), 60.0f + g_playerCar.speed * 5.0f);
    std::vector<std::pair<float, Driver*>> ahead;
    for (auto& entry : g_drivers) {
        Driver& d = entry.second;
        float metres;
        if (d.eligible && d.managed && d.flashSeen != g_flash && InTheWay(d, g_playerCar, reach, metres))
            ahead.push_back({metres, &d});
    }
    std::sort(ahead.begin(), ahead.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    for (const auto& entry : ahead) {
        if (g_flashAnswered >= set.flashCars)
            break;
        Driver& d = *entry.second;
        const bool stubborn = set.personalities && d.kind == Personality::Aggressive && logic::Roll(d.at.car.a, d.at.car.b, 2) < 40;
        if (stubborn) { // flashes back and floors it
            StartBlink(d.at.car, now);
            d.boostUntil = now + 6.0;
        } else {
            const bool moving = d.phase == Phase::Waiting || d.phase == Phase::Signalling || d.phase == Phase::Changing;
            if (!moving && !Ask(d, Reason::Flash, now))
                continue; // cannot answer yet: the slot goes to the next car, and this one is tried again
        }
        d.flashSeen = g_flash;
        g_flashAnswered++;
    }
}

// The nearest drivers are managed, plus anyone in the middle of something or in the way of a flash.
void Choose(const Settings& set, double now)
{
    std::vector<std::pair<float, Driver*>> order;
    for (auto& entry : g_drivers) {
        Driver& d = entry.second;
        if (!d.eligible)
            continue;
        float metres;
        const bool first = d.phase != Phase::Idle ||
                           (set.flash && g_driving && now < g_flashUntil && InTheWay(d, g_playerCar, static_cast<float>(set.reach), metres));
        order.push_back({first ? -1.0f : d.distance, &d});
    }
    std::sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    for (size_t i = 0; i < order.size(); i++) {
        Driver& d = *order[i].second;
        if (i < static_cast<size_t>(kMaxManaged))
            d.managed = true;
        else if (d.managed)
            LetGo(d);
    }
}

void Decide(const Settings& set, double now)
{
    Choose(set, now);
    if (set.flash)
        AnswerFlash(set, now);
    g_gameChecks = 0;
    for (auto& entry : g_drivers) {
        Driver& d = entry.second;
        if (!d.eligible || !d.managed)
            continue;

        if (set.sirens) {
            float metres;
            for (const Seen& e : g_emergency)
                if (e.car != d.at.car && InTheWay(d, e, 90.0f, metres))
                    Ask(d, Reason::Siren, now);
        }

        if (set.crashes) {
            if (d.crashedUntil > now)
                d.hazardUntil = d.crashedUntil;
            for (const Site& site : g_sites) {
                float ahead, right;
                logic::Relative(Flat(d.at.position), d.at.forward, site.position, ahead, right);
                if (site.car == d.at.car || ahead <= 0 || ahead > 80.0f || std::fabs(right) > 6.0f)
                    continue;
                d.slowUntil = (std::max)(d.slowUntil, now + 1.5);
                if (ahead < 35.0f)
                    d.hazardUntil = (std::max)(d.hazardUntil, now + 1.5);
                if (std::fabs(right) < 2.5f && ahead > 20.0f)
                    Ask(d, Reason::Crash, now);
            }
        }

        Step(set, d, now);

        if (!set.signals || (d.phase != Phase::Idle && d.phase != Phase::Holding)) {
            d.gameSide = 0;
        } else if (now - d.gameCheckedAt >= 1.0 && g_gameChecks < kGameChecksPerScan) {
            g_gameChecks++;
            d.gameCheckedAt = now;
            d.gameSide = lanes::GameChange(d.at.car, d.at.position);
        }
        int lamps = d.gameSide;
        if (set.signals && (d.phase == Phase::Signalling || d.phase == Phase::Changing || d.shoulder))
            lamps = d.side;
        if (d.hazardUntil > now)
            lamps = kHazards;
        Indicate(d, lamps);

        const logic::Style style = logic::StyleOf(set.personalities ? d.kind : Personality::Normal);
        float factor = static_cast<float>(set.speed) / 100.0f * style.speed * (set.caution ? g_caution : 1.0f);
        if (d.slowUntil > now || (d.shoulder && d.phase == Phase::Holding))
            factor *= 0.5f;
        if (d.boostUntil > now)
            factor *= 1.2f;
        factor = std::round((std::min)((std::max)(factor, 0.3f), 1.6f) * 100.0f) / 100.0f;
        if (factor != d.factor) {
            lanes::SetSpeed(d.at.car, factor);
            d.factor = factor;
        }

        const int kind = set.personalities ? static_cast<int>(d.kind) : -1;
        if (kind >= 0 && kind != d.appliedKind) {
            PED::SET_DRIVER_AGGRESSIVENESS(d.ped, style.nerve);
            PED::SET_DRIVER_ABILITY(d.ped, style.ability);
            d.appliedKind = kind;
        }
    }
}

void Density(const Settings& set)
{
    if (set.density != 100) {
        const float m = static_cast<float>(set.density) / 100.0f;
        VEHICLE::SET_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME(m);
        VEHICLE::SET_RANDOM_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME(m);
    }
    if (set.parked != 100)
        VEHICLE::SET_PARKED_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME(static_cast<float>(set.parked) / 100.0f);
}

// Sums up what the frames cost, and writes it to ViceHook.log when it is enough to be felt.
void Measure(double frame, double now)
{
    Meter& m = g_meter;
    if (!m.frames)
        m.since = now;
    m.frames++;
    m.worst = (std::max)(m.worst, frame);
    if (now - m.since < 5.0)
        return;
    const double total = m.list + m.cars + m.decide + m.lane;
    g_cost = {static_cast<float>(total / m.frames), static_cast<float>(m.worst)};
    if (g_cost.average > 1.0f || g_cost.worst > 15.0f) {
        char line[240];
        std::snprintf(line, sizeof line,
                      "KronosTrueTraffic: %.2f ms a frame, worst %.1f ms (car list %.2f, cars %.2f, decisions %.2f, lanes %.2f; "
                      "%d vehicles near)",
                      g_cost.average, g_cost.worst, m.list / m.frames, m.cars / m.frames, m.decide / m.frames, m.lane / m.frames,
                      static_cast<int>(g_seen.size()));
        logLine(line);
    }
    m = Meter{};
}

} // namespace

void Update(const Settings& set, double now)
{
    if (!set.enabled)
        return;
    Density(set);
    Blinks(now);
    if (now - g_weatherAt >= 1.0) {
        g_weatherAt = now;
        g_caution = Caution();
        EndChases(now);
    }
    const Clock::time_point frame = Clock::now();
    if (now - g_scannedAt >= kScanEvery) {
        g_scannedAt = now;
        const double listed = g_meter.list;
        Scan(set, now);
        g_meter.cars += Since(frame) - (g_meter.list - listed);
        Pursue(set, now);
        const Clock::time_point deciding = Clock::now();
        Decide(set, now);
        g_meter.decide += Since(deciding);
    }
    const Clock::time_point lane = Clock::now();
    lanes::Tick();
    g_meter.lane += Since(lane);
    Measure(Since(frame), now);
}

void Flash(const Settings& set, double now)
{
    if (!set.enabled || !set.flash || now - g_flashedAt < 0.3) // one press can arrive as both a key and a button
        return;
    const Entity me = PLAYER::PLAYER_PED_ID();
    const Entity car = PED::GET_VEHICLE_PED_IS_USING(me, FALSE);
    if (!Exists(car) || VEHICLE::GET_PED_IN_VEHICLE_SEAT(car, -1) != me)
        return;
    g_flashedAt = now;
    StartBlink(car, now);
    if (set.flashSound)
        sound::Flash();
    if (set.cops)
        Provoke(set, me, car, now);
    g_flash++;
    g_flashAnswered = 0;
    g_flashUntil = now + 4.0;
}

void Stop()
{
    for (auto& entry : g_drivers)
        if (entry.second.lamps && Exists(entry.second.at.car))
            Indicate(entry.second, 0);
    lanes::ReleaseAll();
    sound::Stop();
    for (const Blink& b : g_blinks)
        EndBlink(b);
    g_blinks.clear();
    EndTicket();
    CallOff();
    g_annoyed.clear();
    g_notice = nullptr;
    g_flashedAt = -10;
    g_drivers.clear();
    g_seen.clear();
    g_emergency.clear();
    g_sites.clear();
    g_player = Driver{};
    g_driving = false;
    g_scannedAt = g_weatherAt = -10;
    g_flashUntil = 0;
    g_meter = Meter{};
    g_cost = {0, 0};
}

const char* TakeNotice()
{
    const char* notice = g_notice;
    g_notice = nullptr;
    return notice;
}

Cost Spent() { return g_cost; }

Counts Status()
{
    Counts c{0, 0, static_cast<int>(g_sites.size())};
    for (const auto& entry : g_drivers) {
        const Driver& d = entry.second;
        c.drivers += d.eligible && d.managed;
        c.changing += d.phase == Phase::Waiting || d.phase == Phase::Signalling || d.phase == Phase::Changing;
    }
    return c;
}

} // namespace traffic
