// Behaviour tests with no game: this file stands in for ViceHook's natives, Kerosene's API and the lane module, and
// drives the addon through its real exports. Run with "build.bat test".

#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "kerosene_addon.h"
#include "lanes.h"
#include "logic.h"
#include "main.h"
#include "sound.h"
#include "traffic.h"

// ---- The fake world -------------------------------------------------------------------------------------------------

namespace world {

struct Car { float x = 0, y = 0, speed = 10; bool siren = false, mission = false, police = false; };

constexpr uint64_t kPlayerPed = 999, kPlayerCar = 100;
std::map<uint64_t, Car> cars; // a car is Entity{id, 1}, its driver Entity{id, 2}
std::vector<std::string> events;
std::map<uint64_t, int> lamps;       // bit 1: left, bit 2: right
std::map<uint64_t, float> factors;   // route speed factors asked of the lane module
lanes::Result answer[3];             // by side + 1
int released = 0;
int planReads = 0;
int hour = 12;
float rain = 0;
int wanted = 0;
bool siren = false; // the one the addon switches
int64_t wallet = 0;

Entity CarEntity(uint64_t id) { Entity e; e.a = id; e.b = 1; return e; }

void Reset()
{
    cars = {{kPlayerCar, Car{0, 0, 20}}};
    events.clear();
    lamps.clear();
    factors.clear();
    released = 0;
    planReads = 0;
    hour = 12;
    rain = 0;
    wanted = 0;
    siren = false;
    wallet = 1000;
    for (auto& a : answer)
        a = lanes::Result::Started;
}

int IndexOf(const std::string& event)
{
    for (size_t i = 0; i < events.size(); i++)
        if (events[i] == event)
            return static_cast<int>(i);
    return -1;
}

int Count(const std::string& prefix)
{
    int n = 0;
    for (const auto& e : events)
        n += e.compare(0, prefix.size(), prefix) == 0;
    return n;
}

} // namespace world

// ---- ViceHook -------------------------------------------------------------------------------------------------------

void logLine(const char*) {}
int64_t moneyGet(int) { return world::wallet; }
BOOL moneyAdd(int, int64_t amount) { world::wallet += amount; return TRUE; }

static uint64_t g_native, g_args[16], g_result[16];
static int g_argc;

void nativeInit(uint64_t id) { g_native = id; g_argc = 0; }
void nativePush64(uint64_t cell) { if (g_argc < 16) g_args[g_argc++] = cell; }

static void ReturnVector(float x, float y, float z)
{
    std::memcpy(&g_result[0], &x, 4);
    std::memcpy(reinterpret_cast<char*>(g_result) + 4, &y, 4);
    std::memcpy(&g_result[1], &z, 4);
}

uint64_t* nativeCall()
{
    using namespace world;
    std::memset(g_result, 0, sizeof g_result);
    const uint64_t id = g_args[0];
    const Car car = cars.count(id) ? cars[id] : Car{};
    switch (g_native) {
    case 0x6471F11FF69D8A77ull: g_result[0] = kPlayerPed; g_result[1] = 2; break;                  // PLAYER_PED_ID
    case 0xD1F0E9882BD42914ull: g_result[0] = id == kPlayerPed || cars.count(id); break;          // DOES_ENTITY_EXIST
    case 0x6C660BB25792A0F9ull: id == kPlayerPed ? ReturnVector(0, 0, 0) : ReturnVector(car.x, car.y, 0); break;
    case 0xA44F6468DBED263Full: ReturnVector(0, 1, 0); break;                                      // forward: north
    case 0x5ACC207E04945AEFull: std::memcpy(g_result, &car.speed, 4); break;
    case 0xE5D157829F6B52FEull: g_result[0] = kPlayerCar; g_result[1] = 1; break;                  // the car the ped uses
    case 0x8F49AC9944BF22DDull: g_result[0] = id == kPlayerCar ? kPlayerPed : id; g_result[1] = 2; break;
    case 0x566D8862467FF9E2ull: g_result[0] = 1; break;                                            // IS_PED_HUMAN
    case 0x73934974EDACB3CBull: g_result[0] = id == kPlayerPed; break;                             // IS_PED_A_PLAYER
    case 0xB24B442EEC7E6F09ull: g_result[0] = car.mission; break;
    case 0x1A222320871FDED3ull:
    case 0xCC532654BF7AE433ull: g_result[0] = car.police; break;                                   // police car, officer
    case 0xF6740262543ACD06ull: g_result[0] = wanted; break;
    case 0x88C97E5E37D82C5Full: wanted = static_cast<int>(g_args[2]); break;                       // raise wanted level
    case 0x23E82748BCEE97B8ull: siren = g_args[2] != 0; break;
    case 0xF9D91C4903ABA560ull: events.push_back("follow " + std::to_string(g_args[2])); break;   // TASK_VEHICLE_FOLLOW
    case 0x62CC82FFB7FEBD6Aull: events.push_back("wander " + std::to_string(g_args[2])); break;   // TASK_VEHICLE_DRIVE_WANDER
    case 0x2BD8340A7E0612F6ull:
    case 0xC32047AEEAF9E21Bull: g_result[0] = car.siren; break;
    case 0x1561A233A564614Aull: {                                                                  // indicators
        const bool left = g_args[2] != 0, on = g_args[3] != 0;
        int& l = lamps[id];
        const int bit = left ? 1 : 2;
        if (((l & bit) != 0) != on)
            events.push_back("lamp " + std::to_string(id) + (left ? " left " : " right ") + (on ? "on" : "off"));
        l = on ? l | bit : l & ~bit;
        break;
    }
    case 0x3D4E6E6637D30DF7ull: g_result[0] = hour; break;                                         // GET_CLOCK_HOURS
    case 0x3ECFDDB46CE4A0B3ull: std::memcpy(g_result, &rain, 4); break;                            // GET_RAIN_LEVEL
    default: break;
    }
    return g_result;
}

int worldGetAll(int, Entity* out, int cap)
{
    int n = 0;
    for (const auto& c : world::cars)
        if (n < cap)
            out[n++] = world::CarEntity(c.first);
    return n;
}

// ---- The lane module ------------------------------------------------------------------------------------------------

namespace lanes {
bool Init(char*, size_t) { return true; }
bool Ready() { return true; }
bool HasLane(const Entity&, const Vector3&, int side, float) { return world::answer[side + 1] != Result::NoLane; }
Result ChangeLane(const Entity& car, const Vector3&, int side, float, float)
{
    world::events.push_back("change " + std::to_string(car.a) + " " + std::to_string(side));
    return world::answer[side + 1];
}
int GameChange(const Entity&, const Vector3&)
{
    world::planReads++;
    return 0;
}
void StayOut(const Entity&, const Vector3&, int) {}
bool PullOver(const Entity& car, const Vector3&, float, float)
{
    world::events.push_back("pullover " + std::to_string(car.a));
    return true;
}
void PullBack(const Entity& car, const Vector3&, float) { world::events.push_back("pullback " + std::to_string(car.a)); }
void SetSpeed(const Entity& car, float factor) { world::factors[car.a] = factor; }
void Tick() {}
void Release(const Entity& car) { world::factors.erase(car.a); }
void ReleaseAll() { world::factors.clear(); world::released++; }
} // namespace lanes

namespace sound {
void Flash() { world::events.push_back("sound"); }
void Stop() {}
} // namespace sound

// ---- Kerosene -------------------------------------------------------------------------------------------------------

namespace host {

struct Toggle { KeroToggleFn fn; void* user; };
std::map<std::string, Toggle> toggles;
std::map<std::string, std::pair<KeroIntFn, void*>> numbers;
KeroTickFn tick;
KeroHotkeyFn hotkey;
KeroEventFn effectsOff;
uint32_t padPressed; // buttons that went down on the next tick
uint32_t state;

KeroItem AddToggle(void*, KeroMenu, const char* label, const char*, int32_t, KeroToggleFn fn, void* user)
{
    toggles[label] = {fn, user};
    return 1;
}
KeroItem AddInt(void*, KeroMenu, const char* label, const char*, int32_t, int32_t, int32_t, int32_t, const char*, KeroIntFn fn, void* user)
{
    numbers[label] = {fn, user};
    return 1;
}

KeroseneApiV1 Api()
{
    KeroseneApiV1 a{};
    a.size = sizeof a;
    a.abi_major = KEROSENE_ADDON_ABI_MAJOR;
    a.abi_minor = KEROSENE_ADDON_ABI_MINOR;
    a.menu_create = [](void*, const char*) -> KeroMenu { return 1; };
    a.add_toggle = AddToggle;
    a.add_int = AddInt;
    a.add_header = [](void*, KeroMenu, const char*) -> KeroItem { return 1; };
    a.add_action = [](void*, KeroMenu, const char*, const char*, KeroActionFn, void*) -> KeroItem { return 1; };
    a.add_info = [](void*, KeroMenu, const char*, const char*, KeroTextFn, void*) -> KeroItem { return 1; };
    a.add_hotkey_row = [](void*, KeroMenu, KeroHotkey) -> KeroItem { return 1; };
    a.item_set_saved = [](void*, KeroItem, int32_t) -> int32_t { return 0; };
    a.item_set_toggle = [](void*, KeroItem, int32_t) -> int32_t { return 0; };
    a.register_tick = [](void*, KeroTickFn fn, void*) -> int32_t { tick = fn; return 0; };
    a.register_hotkey = [](void*, const KeroHotkeyDescV1* d) -> KeroHotkey { hotkey = d->callback; return 1; };
    a.subscribe = [](void*, uint32_t, KeroEventFn fn, void*) -> int32_t { effectsOff = fn; return 1; };
    a.notify = [](void*, const char* text) { world::events.push_back(std::string("notice ") + text); };
    a.log = [](void*, int32_t, const char*) {};
    a.pad_state = [](void*, KeroPadStateV1* out) -> int32_t {
        out->pressed = padPressed;
        padPressed = 0;
        return KEROSENE_OK;
    };
    a.get_state = [](void*) -> uint32_t { return state; };
    return a;
}

void Set(const char* label, bool value) { toggles.at(label).fn(toggles.at(label).user, value); }
void Set(const char* label, int value) { numbers.at(label).first(numbers.at(label).second, value); }
void Flash() { hotkey(nullptr, 1, KEROSENE_HOTKEY_DOWN); }
void Run(double seconds)
{
    for (double t = 0; t < seconds; t += 1.0 / 30)
        tick(nullptr, 1.0 / 30);
}

} // namespace host

extern "C" int32_t KEROSENE_CALL kerosene_addon_init(const KeroseneApiV1*);
extern "C" void KEROSENE_CALL kerosene_addon_shutdown(void);

// ---- Tests ----------------------------------------------------------------------------------------------------------

static int g_failed = 0;
#define CHECK(x) do { if (!(x)) { std::printf("  FAIL line %d: %s\n", __LINE__, #x); g_failed++; } } while (0)

static KeroseneApiV1 g_fake = host::Api();

// A fresh addon on an empty road, with the player's car only.
static void Start(const char* name)
{
    std::printf("%s\n", name);
    kerosene_addon_shutdown();
    world::Reset();
    kerosene_addon_init(&g_fake);
    host::Set("Enabled", true);
    host::Set("Personalities", false);
}

static void FlashSignalsThenMovesRight()
{
    Start("flash: the car ahead signals, moves right, and switches the indicator off");
    world::cars[1] = {0, 20};
    world::cars[2] = {-3.5f, 40}; // in the other lane: not asked
    host::Run(0.3);
    host::Flash();
    host::Run(1.5);
    CHECK(world::IndexOf("lamp 1 right on") >= 0);
    CHECK(world::Count("change") == 0); // still signalling
    host::Run(8.0);
    CHECK(world::Count("change 1 1") == 1);
    CHECK(world::IndexOf("lamp 1 right on") < world::IndexOf("change 1 1"));
    CHECK(world::Count("change 2") == 0);
    CHECK(world::lamps[1] == 0);
}

static void DpadDownFlashes()
{
    Start("controller: D-pad down flashes, but not while Kerosene's menu is open");
    world::cars[1] = {0, 20};
    host::Run(0.3);
    host::state = KEROSENE_STATE_MENU_OPEN;
    host::padPressed = KEROSENE_PAD_DOWN;
    host::Run(4.0);
    CHECK(world::Count("change") == 0);
    CHECK(world::Count("sound") == 0);
    host::state = 0;
    host::padPressed = KEROSENE_PAD_DOWN;
    host::Run(4.0);
    CHECK(world::Count("change 1 1") == 1);
    CHECK(world::Count("sound") == 1);
}

static void FlashSoundOncePerFlash()
{
    Start("flash sound: once for a press seen as key and button, none when switched off");
    host::Run(0.3);
    host::padPressed = KEROSENE_PAD_DOWN;
    host::Flash();
    host::Run(1.0);
    CHECK(world::Count("sound") == 1);
    host::Set("Flash Sound", false);
    host::Flash();
    host::Run(1.0);
    CHECK(world::Count("sound") == 1);
}

static void FlashWaitsForAGap()
{
    Start("flash: no change while the right lane is taken");
    world::cars[1] = {0, 20};
    world::cars[2] = {3.5f, 22};
    host::Run(0.3);
    host::Flash();
    host::Run(3.0);
    CHECK(world::Count("change") == 0);
    CHECK(world::factors[1] > 1.1f); // speeds up to get in ahead
    world::cars.erase(2);
    host::Run(3.0);
    CHECK(world::Count("change 1 1") == 1);
}

static void StoppedCarsDoNotUseUpAFlash()
{
    Start("flash: cars that cannot answer leave the flash to the ones ahead of them");
    world::cars[1] = {0, 20, 0};
    world::cars[2] = {0, 35, 0};
    world::cars[3] = {0, 50};
    host::Run(0.3);
    host::Flash();
    host::Run(6.0);
    CHECK(world::Count("change 3 1") == 1);
    CHECK(world::Count("change") == 1);
}

static void FlashDuringCooldownIsAnsweredAfterIt()
{
    Start("flash: a driver still pausing after giving up answers when the pause ends");
    world::cars[1] = {0, 20};
    world::cars[2] = {3.5f, 22};
    host::Run(0.3);
    host::Flash();
    host::Run(10.0); // no gap: gave up, and pauses for a while
    CHECK(world::Count("change") == 0);
    world::cars.erase(2);
    host::Flash();
    host::Run(8.0);
    CHECK(world::Count("change 1 1") == 1);
}

static void SirenTriesBothSides()
{
    Start("siren: with no lane on the right, the car ahead moves left");
    world::cars[1] = {0, 20};
    world::cars[2] = {0, -20, 25, true};
    world::answer[2] = lanes::Result::NoLane; // nothing on the right
    host::Run(6.0);
    CHECK(world::Count("change 1 -1") == 1);
    CHECK(world::Count("lamp 1 right") == 0);
    CHECK(world::Count("change 2") == 0); // the emergency vehicle is left alone
}

static void NoLaneNoSignal()
{
    Start("no lane either side: no indicator, the car just slows for the siren");
    world::cars[1] = {0, 20};
    world::cars[2] = {0, -20, 25, true};
    world::answer[0] = world::answer[2] = lanes::Result::NoLane;
    host::Run(8.0);
    CHECK(world::Count("lamp") == 0);
    CHECK(world::Count("change") == 0);
    CHECK(world::factors[1] <= 0.5f);
}

static void CrashIsNoticed()
{
    Start("crash: hazards on the wreck; traffic behind slows and moves over");
    world::cars[1] = {0, 100, 20};
    world::cars[3] = {0, 55, 15};
    host::Run(0.5);
    CHECK(world::lamps[1] == 0);
    world::cars[1].speed = 0; // 20 m/s to nothing at once: a hit, not braking
    host::Run(4.0);
    CHECK(world::lamps[1] == 3);
    CHECK(world::factors[3] <= 0.5f);
    CHECK(world::Count("change 3 1") == 1);
    CHECK(world::Count("change 1") == 0);
}

static void MissionAndPoliceAreLeftAlone()
{
    Start("mission cars and police are never ordered around");
    world::cars[1] = {0, 20, 10, false, true};
    world::cars[2] = {0, 35, 10, false, false, true};
    host::Run(0.3);
    host::Flash();
    host::Run(5.0);
    CHECK(world::Count("change") == 0);
    CHECK(world::Count("lamp") == 0);
    CHECK(world::factors.empty());
}

static void EffectsOffUndoes()
{
    Start("Turn Everything Off: indicators off, speeds given back");
    world::cars[1] = {0, 20};
    host::Run(0.3);
    host::Flash();
    host::Run(1.5);
    CHECK(world::lamps[1] == 2);
    const int before = world::released;
    host::effectsOff(nullptr, nullptr);
    CHECK(world::lamps[1] == 0);
    CHECK(world::released > before);
    host::Run(5.0);
    CHECK(world::Count("change") == 0);
}

static void StubbornAggressiveDriver()
{
    Start("personalities: a stubborn aggressive driver does not give way");
    uint64_t id = 1;
    while (logic::Roll(id, 1, 2) >= 40)
        id++;
    host::Set("Personalities", true);
    host::Set("Aggressive Drivers", 100);
    world::cars[id] = {0, 20};
    host::Run(0.3);
    host::Flash();
    host::Run(4.0);
    CHECK(world::Count("change") == 0);
    CHECK(world::factors[id] > 1.3f); // aggressive, and flooring it
}

static void RainAndNightSlowTraffic()
{
    Start("weather: traffic drives slower in rain at night");
    world::cars[1] = {0, 20};
    host::Run(1.5);
    CHECK(world::factors.count(1) == 0); // a dry noon: the game's own speed
    world::rain = 1.0f;
    world::hour = 23;
    host::Run(1.5);
    CHECK(std::fabs(world::factors[1] - 0.72f) < 0.001f);
}

static void BusyRoadStaysCheap()
{
    Start("busy road: only the nearest drivers are managed, and a far one still answers a flash");
    for (uint64_t id = 1; id <= 80; id++)
        world::cars[id] = {-20.0f, static_cast<float>(id), 10}; // near, in another lane
    world::cars[200] = {0, 120};                                // farther, in the player's lane
    world::rain = 1.0f;                                         // every managed driver gets a speed
    host::Run(2.0);
    CHECK(world::factors.size() == traffic::kMaxManaged);
    CHECK(world::factors.count(200) == 0);
    CHECK(world::planReads <= 2 * 4 * 6); // a few per scan, not every car
    host::Flash();
    host::Run(6.0);
    CHECK(world::Count("change 200 1") == 1);
    CHECK(world::factors.size() <= static_cast<size_t>(traffic::kMaxManaged));
}

static void NoRightLanePullsOntoTheShoulder()
{
    Start("flash: with no lane to the right, the car pulls half off the road, slows, and returns once passed");
    world::cars[1] = {0, 20};
    world::answer[2] = lanes::Result::NoLane;
    host::Run(0.3);
    host::Flash();
    host::Run(4.0);
    CHECK(world::Count("pullover 1") >= 1);
    CHECK(world::Count("change") == 0);
    CHECK(world::lamps[1] == 2);
    CHECK(world::factors[1] <= 0.5f);
    world::cars[1].y = -20; // the player has gone by
    host::Run(1.0);
    CHECK(world::Count("pullback 1") == 1);
    CHECK(world::lamps[1] == 0);
    CHECK(world::factors[1] == 1.0f);
}

static void ShoulderNeedsRoomAndTheSwitch()
{
    Start("flash: no pulling over into a parked car, or with the switch off");
    world::cars[1] = {0, 20};
    world::cars[2] = {3.5f, 40, 0};
    world::answer[2] = lanes::Result::NoLane;
    host::Run(0.3);
    host::Flash();
    host::Run(9.0);
    CHECK(world::Count("pullover") == 0);
    world::cars.erase(2);
    host::Set("Pull Onto the Shoulder", false);
    host::Run(6.0);
    host::Flash();
    host::Run(5.0);
    CHECK(world::Count("pullover") == 0);
}

// Flashes at the officer ahead until he has had enough.
static void Annoy()
{
    world::cars[1] = {0, 20, 10, false, false, true};
    host::Run(0.5);
    for (int i = 0; i < 3; i++) {
        host::Flash();
        host::Run(0.5);
    }
}

static void FlashingAnOfficerTooOften()
{
    Start("police: the third flash in a row brings the officer to you, with no star yet");
    world::cars[1] = {0, 20, 10, false, false, true};
    host::Run(0.5);
    host::Flash();
    host::Run(16.0); // long enough to be forgotten
    host::Flash();
    host::Run(1.0);
    host::Flash();
    host::Run(1.0);
    CHECK(world::Count("follow") == 0);
    host::Flash();
    host::Run(1.0);
    CHECK(world::Count("follow 1") == 1);
    CHECK(world::siren);
    CHECK(world::wanted == 0);
    CHECK(world::Count("notice Police") == 1);
}

static void StoppingForTheOfficerCostsAFine()
{
    Start("police: stop for the officer and pay the ticket, then he drives off");
    Annoy();
    world::cars[world::kPlayerCar].speed = 0;
    host::Run(4.0);
    CHECK(world::wallet == 1000); // he is not there yet
    world::cars[1].y = 10;
    host::Run(1.0);
    CHECK(world::wallet == 750);
    CHECK(world::Count("wander 1") == 1);
    CHECK(!world::siren);
    CHECK(world::wanted == 0);
}

static void DrivingOnMakesYouWanted()
{
    Start("police: drive on and you are wanted, until you shake them off");
    Annoy();
    host::Run(6.0);
    CHECK(world::wanted == 0); // still time to stop
    host::Run(6.0);
    CHECK(world::wanted == 1);
    CHECK(world::siren);
    CHECK(world::wallet == 1000);
    world::wanted = 0; // shaken off
    host::Run(5.0);
    CHECK(!world::siren);
}

static void SpeedsNeverCompound()
{
    std::printf("route speeds: scaled from the game's own value, also after the points move, and restored\n");
    logic::SpeedMemory memory;
    uint32_t node[3] = {10, 11, 12};
    float speed[3] = {20, 20, 1e9f};
    logic::ScaleSpeeds(node, speed, 3, 0.5f, memory);
    logic::ScaleSpeeds(node, speed, 3, 0.5f, memory);
    CHECK(speed[0] == 10 && speed[1] == 10 && speed[2] == 1e9f);
    uint32_t moved[3] = {11, 12, 13}; // the car drove on: points shift, the game adds a new one
    float shifted[3] = {10, 1e9f, 30};
    logic::ScaleSpeeds(moved, shifted, 3, 0.5f, memory);
    CHECK(shifted[0] == 10 && shifted[2] == 15);
    logic::ScaleSpeeds(moved, shifted, 3, 1.0f, memory);
    CHECK(shifted[0] == 20 && shifted[2] == 30 && memory.count == 0);
}

static void BendsGetNoExtraSpeed()
{
    std::printf("route speeds: a boost leaves bends alone\n");
    logic::SpeedMemory memory;
    uint32_t node[2] = {1, 2};
    float speed[2] = {30, 15}; // a straight, then a bend
    logic::ScaleSpeeds(node, speed, 2, 1.2f, memory);
    CHECK(std::fabs(speed[0] - 36) < 0.01f && speed[1] == 15);
}

int main()
{
    FlashSignalsThenMovesRight();
    DpadDownFlashes();
    FlashSoundOncePerFlash();
    FlashWaitsForAGap();
    StoppedCarsDoNotUseUpAFlash();
    FlashDuringCooldownIsAnsweredAfterIt();
    SirenTriesBothSides();
    NoLaneNoSignal();
    CrashIsNoticed();
    MissionAndPoliceAreLeftAlone();
    EffectsOffUndoes();
    StubbornAggressiveDriver();
    RainAndNightSlowTraffic();
    BusyRoadStaysCheap();
    FlashingAnOfficerTooOften();
    StoppingForTheOfficerCostsAFine();
    DrivingOnMakesYouWanted();
    NoRightLanePullsOntoTheShoulder();
    ShoulderNeedsRoomAndTheSwitch();
    SpeedsNeverCompound();
    BendsGetNoExtraSpeed();
    kerosene_addon_shutdown();
    std::printf(g_failed ? "%d check(s) failed\n" : "All tests passed\n", g_failed);
    return g_failed ? 1 : 0;
}
