// KronosTrueTraffic by KronosQC: a Kerosene addon (for ViceHook) that makes GTA VI's traffic behave.
// Build with build.bat, then copy build\KronosTrueTraffic.asi next to Kerosene.asi in the mods folder.

#include <cstdio>

#include "kerosene_addon.h"
#include "lanes.h"
#include "traffic.h"

namespace {

constexpr const char* kId = "io.github.kronosqc.kronostruetraffic";
constexpr const char* kName = "KronosTrueTraffic";
#define KRONOS_VERSION "1.0.0"

const KeroseneApiV1* g_api = nullptr;
traffic::Settings g_set;
double g_now = 0;
KeroItem g_enabledRow = 0;
KeroHotkey g_flashKey = 0;

// Each row writes one setting; the row's user pointer is that setting.
void OnSwitch(void* field, int32_t value) { *static_cast<bool*>(field) = value != 0; }
void OnNumber(void* field, int32_t value) { *static_cast<int*>(field) = value; }

void OnEnabled(void*, int32_t value)
{
    g_set.enabled = value != 0;
    if (!g_set.enabled)
        traffic::Stop();
}

void OnFlashAction(void*)
{
    if (!g_set.enabled)
        g_api->notify(g_api->context, "Turn KronosTrueTraffic on first");
    traffic::Flash(g_set, g_now);
}

void OnFlashKey(void*, KeroHotkey, uint32_t event)
{
    if (event == KEROSENE_HOTKEY_DOWN)
        traffic::Flash(g_set, g_now);
}

void OnTick(void*, double dt)
{
    g_now += dt;
    // D-pad down is read here: a Kerosene hotkey needs two pad buttons. With the menu open it moves through the list.
    KeroPadStateV1 pad = {sizeof pad};
    if (g_api->pad_state(g_api->context, &pad) == KEROSENE_OK && (pad.pressed & KEROSENE_PAD_DOWN) &&
        !(g_api->get_state(g_api->context) & KEROSENE_STATE_MENU_OPEN))
        traffic::Flash(g_set, g_now);
    traffic::Update(g_set, g_now);
    if (const char* notice = traffic::TakeNotice())
        g_api->notify(g_api->context, notice);
}

void OnEffectsOff(void*, const KeroEventV1*)
{
    g_set.enabled = false;
    g_api->item_set_toggle(g_api->context, g_enabledRow, 0);
    traffic::Stop();
}

void StatusText(void*, char* out, uint32_t capacity)
{
    if (!g_set.enabled) {
        std::snprintf(out, capacity, "off");
        return;
    }
    const traffic::Counts c = traffic::Status();
    std::snprintf(out, capacity, "%d drivers, %d changing, %d crashes", c.drivers, c.changing, c.crashes);
}

void CostText(void*, char* out, uint32_t capacity)
{
    const traffic::Cost c = traffic::Spent();
    std::snprintf(out, capacity, "%.2f ms a frame, worst %.1f", c.average, c.worst);
}

void LaneText(void*, char* out, uint32_t capacity) { std::snprintf(out, capacity, lanes::Ready() ? "on" : "off (see ViceHook.log)"); }

void Switch(KeroMenu page, const char* label, const char* description, bool& field)
{
    const KeroItem row = g_api->add_toggle(g_api->context, page, label, description, field, OnSwitch, &field);
    g_api->item_set_saved(g_api->context, row, 1);
}

void Number(KeroMenu page, const char* label, const char* description, int& field, int min, int max, int step, const char* format)
{
    const KeroItem row = g_api->add_int(g_api->context, page, label, description, field, min, max, step, format, OnNumber, &field);
    g_api->item_set_saved(g_api->context, row, 1);
}

void BuildMenu()
{
    void* c = g_api->context;
    const KeroMenu page = g_api->menu_create(c, kName);

    g_enabledRow = g_api->add_toggle(c, page, "Enabled", "Turns all of KronosTrueTraffic on or off.", g_set.enabled, OnEnabled, nullptr);
    g_api->item_set_saved(c, g_enabledRow, 1);

    g_api->add_header(c, page, "Flash to Pass");
    Switch(page, "Flash to Pass", "Flash your headlights (D-pad down or the hotkey): cars ahead in your lane move right.", g_set.flash);
    Switch(page, "Flash Sound", "A short chime tells you the headlights flashed.", g_set.flashSound);
    if (g_flashKey)
        g_api->add_hotkey_row(c, page, g_flashKey);
    g_api->add_action(c, page, "Flash Now", "Flashes your headlights, as the hotkey does.", OnFlashAction, nullptr);
    Number(page, "Cars per Flash", "How many cars ahead answer one flash.", g_set.flashCars, 1, 6, 1, "%d");
    Number(page, "Flash Reach", "The farthest car that notices you at high speed.", g_set.reach, 60, 260, 20, "%d m");
Switch(page, "Pull Onto the Shoulder", "With no lane to the right, cars pull half off the road and slow down.", g_set.shoulder);
Switch(page, "Cops Take Offence", "Flash at a police car too often and the officer comes to ticket you. Drive off and you are wanted.", g_set.cops);
Number(page, "Flashes Before a Ticket", "Flashes at the same officer, less than 15 s apart.", g_set.copFlashes, 1, 10, 1, "%d");
Number(page, "Ticket Fine", "Taken from your cash when you stop for the officer.", g_set.fine, 0, 5000, 50, "$%d");

    g_api->add_header(c, page, "Drivers");
    Switch(page, "Yield to Sirens", "Drivers clear the lane of police, ambulances and fire trucks with sirens on.", g_set.sirens);
    Switch(page, "Turn Signals", "Drivers signal before and during every lane change.", g_set.signals);
    Switch(page, "Personalities", "Calm, normal and aggressive drivers. Some aggressive ones ignore your flash.", g_set.personalities);
    Number(page, "Calm Drivers", "Share of drivers who are calm.", g_set.calm, 0, 100, 5, "%d%%");
    Number(page, "Aggressive Drivers", "Share of drivers who are aggressive. Counted before calm.", g_set.aggressive, 0, 100, 5, "%d%%");
    Switch(page, "Weather and Night Caution", "Slower driving in rain, snow, fog and at night.", g_set.caution);
    Switch(page, "Crash Reactions", "Hazard lights, slowing down and moving over near crashes.", g_set.crashes);

    g_api->add_header(c, page, "Traffic");
    Number(page, "Traffic Density", "Moving cars on the road. 100% leaves the game alone.", g_set.density, 0, 200, 10, "%d%%");
    Number(page, "Parked Cars", "Parked cars. 100% leaves the game alone.", g_set.parked, 0, 200, 10, "%d%%");
    Number(page, "Traffic Speed", "How fast ordinary traffic drives.", g_set.speed, 50, 150, 5, "%d%%");

    g_api->add_header(c, page, "Status");
    g_api->add_info(c, page, "Activity", "Drivers being managed, lane changes under way and crash sites.", StatusText, nullptr);
    g_api->add_info(c, page, "Cost", "Time this addon takes, updated every 5 seconds.", CostText, nullptr);
    g_api->add_info(c, page, "Lane and Speed Control", "Needs GTA VI 1.0.2.1.", LaneText, nullptr);
}

} // namespace

KEROSENE_ADDON_MANIFEST("io.github.kronosqc.kronostruetraffic", "KronosTrueTraffic", KRONOS_VERSION, 3);

extern "C" {

KEROSENE_EXPORT int32_t KEROSENE_CALL kerosene_addon_info(KeroseneAddonInfoV1* out)
{
    out->abi_major = KEROSENE_ADDON_ABI_MAJOR;
    out->abi_minor = 3; // hotkeys
    std::snprintf(out->id, sizeof out->id, "%s", kId);
    std::snprintf(out->name, sizeof out->name, "%s", kName);
    std::snprintf(out->version, sizeof out->version, KRONOS_VERSION);
    return KEROSENE_OK;
}

KEROSENE_EXPORT int32_t KEROSENE_CALL kerosene_addon_init(const KeroseneApiV1* api)
{
    if (api->abi_major != KEROSENE_ADDON_ABI_MAJOR || !KEROSENE_API_HAS(api, pad_state))
        return KEROSENE_UNSUPPORTED_ABI;
    g_api = api;
    g_set = traffic::Settings{};
    void* c = api->context;

    char why[160] = "";
    if (!lanes::Init(why, sizeof why)) {
        char line[220];
        std::snprintf(line, sizeof line, "Lane changes and speed control are off: %s", why);
        api->log(c, KEROSENE_LOG_WARNING, line);
        api->notify(c, "KronosTrueTraffic: lane changes are off on this game version");
    }

    KeroHotkeyDescV1 key = {sizeof key};
    key.id = "flash";
    key.name = "Flash to Pass";
    key.description = "Flashes your headlights: cars ahead make way.";
    key.key = 'B';
    key.flags = KEROSENE_HOTKEY_IN_VEHICLE;
    key.callback = OnFlashKey;
    g_flashKey = api->register_hotkey(c, &key);

    BuildMenu();
    api->register_tick(c, OnTick, nullptr);
    api->subscribe(c, KEROSENE_EVENT_EFFECTS_OFF, OnEffectsOff, nullptr);
    return KEROSENE_OK;
}

KEROSENE_EXPORT void KEROSENE_CALL kerosene_addon_shutdown(void)
{
    traffic::Stop();
    g_api = nullptr;
    g_flashKey = 0;
}

} // extern "C"
