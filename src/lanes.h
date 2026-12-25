// Lane changes and route speeds, through the game's memory. GTA VI 1.0.2.1 (build 1794606036) only.
#pragma once

#include <cstddef>

#include "types.h"

namespace lanes {

enum class Result {
    Started,  // the new lane is in the car's plan
    Keeping,  // the game was changing to that side by itself: now it stays there
    Busy,     // the game is changing to the other side
    NoLane,   // no lane on that side that goes on long enough
    NoRoute,  // not an ambient traffic car, or its route can't be read
    Failed,   // a game function faulted: lanes are off until the plugins reload
};

// False on an unknown game build; `why` then says what did not match.
bool Init(char* why, size_t capacity);
bool Ready();

// True when the lane on that side (1 right, -1 left) goes on for at least `metres` beside the car.
bool HasLane(const Entity& car, const Vector3& position, int side, float metres);
// side: 1 right, -1 left. The change begins `lead` metres ahead and is done `length` metres after that.
Result ChangeLane(const Entity& car, const Vector3& position, int side, float lead, float length);
// The side the game is changing this car to by itself: 1, -1, or 0 for none.
int GameChange(const Entity& car, const Vector3& position);
// Cancels a change the game started toward `side`, so a car that made room does not come straight back.
void StayOut(const Entity& car, const Vector3& position, int side);
// Where the road has no lane to the right, takes the car half a lane that way, so half off the road, easing out from
// `lead` metres ahead over `length`. Call again while it stays out there: road it has reached since is added.
// False when there is no such road ahead or its route can't be read.
bool PullOver(const Entity& car, const Vector3& position, float lead, float length);
// Eases a car that pulled over back into its lane over `length` metres.
void PullBack(const Entity& car, const Vector3& position, float length);

// Scales the speeds of the car's route until it is set back to 1.
void SetSpeed(const Entity& car, float factor);
// Call every frame: the game rebuilds routes all the time, so speeds and lane curves have to be put back.
void Tick();
// Gives the car its own speeds back and forgets it.
void Release(const Entity& car);
void ReleaseAll();

} // namespace lanes
