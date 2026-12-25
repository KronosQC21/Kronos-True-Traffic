// What the traffic does: sirens, flash to pass, personalities, weather, crashes, indicators and density.
#pragma once

namespace traffic {

struct Settings {
    bool enabled = false;
    bool flash = true, sirens = true, signals = true, personalities = true, caution = true, crashes = true;
    int flashCars = 2, reach = 200;    // flash to pass: cars per flash, metres
    bool flashSound = true;
    bool shoulder = true;              // with no lane to move to, pull half off the road
    int fine = 250;                    // the ticket an officer writes, dollars
    bool cops = true;                  // an officer flashed at too often comes to ticket you
    int copFlashes = 3;
    int calm = 30, aggressive = 20;    // percent of drivers
    int density = 100, parked = 100;   // percent
    int speed = 100;                   // percent of the speed the road allows
};

struct Counts { int drivers, changing, crashes; };
// What the addon costs: milliseconds per frame on average, and the longest frame, over the last few seconds.
struct Cost { float average, worst; };
Cost Spent();

// Only the nearest drivers are managed: each one costs time in every frame.
constexpr int kMaxManaged = 24;

// Call every frame; `now` is in seconds and only needs to grow.
void Update(const Settings& settings, double now);
// The player flashes the headlights.
void Flash(const Settings& settings, double now);
// Something to tell the player, once, or nullptr.
const char* TakeNotice();
// Undoes what was done to the game and forgets everything.
void Stop();
Counts Status();

} // namespace traffic
