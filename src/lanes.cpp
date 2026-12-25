// Worked by KronosQC

// Every entry of a car's node list (AI part +0x5D0: 8 bytes each, +0 road node, +4 link, +6 lane counted from the left)
// says which lane it drives in from there on. The game builds the route from that list, so a lane written there becomes
// the car's own plan: its line, bends, brakes and who it minds all follow. A route point's +0xA4 is a part of a lane on
// top of that; it turns the step into a curve. The route has its point count at +0x15F0 and 0xA0-byte points:
// +0x20 lane centre, +0x68 road node, +0x78 speed m/s, +0x8C lane width, +0xAD planned lane (high half).

#include "lanes.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <utility>

#include "logic.h"
#include "main.h"

namespace lanes {
namespace {

constexpr uint32_t kBuild = 1794606036u; // Xbox Series 1.0.2.1

struct Function { uintptr_t rva; uint8_t start[8]; };
constexpr Function kResolve{0x00D35050, {0x56, 0x48, 0x83, 0xEC, 0x20, 0xE8, 0x76, 0x22}};   // vehicle* (Entity*)
constexpr Function kComponent{0x04FE39F0, {0x89, 0xC8, 0x25, 0x00, 0x00, 0x3E, 0x00, 0x3D}}; // ai* (uint32 index)
constexpr Function kFindTask{0x04F3EA40, {0x44, 0x8B, 0x41, 0x10, 0x41, 0x83, 0xF8, 0xFF}};  // task* (manager*, uint32)
constexpr Function kMind{0x04E24670, {0x89, 0xC8, 0x25, 0x00, 0x00, 0x3E, 0x00, 0x3D}};      // AI part* (uint32 index)
constexpr Function kPickLanes{0x002F4CC0, {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x4C}}; // (list*, int from, vec*)
constexpr Function kFromList{0x002F4B70, {0x48, 0x83, 0xEC, 0x38, 0x44, 0x8A, 0x89, 0x14}};  // (route*, vehicle*, list*)
constexpr Function kRebuild{0x002F4B10, {0x45, 0x31, 0xC0, 0xE9, 0x08, 0x00, 0x00, 0x00}};   // (route*, vehicle*)
constexpr uintptr_t kRouteTable = 0x063CD510;
constexpr uintptr_t kRoads = 0x0A9E88C0;
constexpr uintptr_t kTrafficTaskTable = 0x066BE710;
constexpr uint32_t kTrafficTask = 0x204;
constexpr uint64_t kStride = 0xA0;
constexpr int kMax = logic::kMaxPoints;

uintptr_t g_base = 0;
bool g_ready = false;
int g_faults = 0;

// The game's memory is read and written directly: this runs thousands of times a second, and a guard costs nothing
// until something faults. Vodka logs a whole stack for every fault, so a few of them switch the module off.
bool Copy(void* to, const void* from, size_t size)
{
    __try {
        std::memcpy(to, from, size);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (++g_faults == 4) {
            g_ready = false;
            logLine("KronosTrueTraffic: reading the game faulted; lane changes and speed control are off until plugins reload");
        }
        return false;
    }
}

bool Usable(uintptr_t address) { return address >= 0x10000 && address <= 0x7FFFFFFFFFFFull; }
bool Read(uintptr_t address, void* out, size_t size) { return Usable(address) && Copy(out, reinterpret_cast<const void*>(address), size); }

template <class T> T Get(uintptr_t address)
{
    T value{};
    return Read(address, &value, sizeof value) ? value : T{};
}

template <class T> void Put(uintptr_t address, T value)
{
    if (Usable(address))
        Copy(reinterpret_cast<void*>(address), &value, sizeof value);
}

template <class F> F Game(const Function& f) { return reinterpret_cast<F>(g_base + f.rva); }

struct Point { float x, y; };

// A route's points, read in one go: this runs for every managed car in every frame.
struct Points {
    uint8_t bytes[0x20 + kMax * kStride];
    bool Load(uintptr_t route, int n) { return Read(route, bytes, 0x20 + n * kStride); }
    template <class T> T At(int i, size_t offset) const
    {
        T value;
        std::memcpy(&value, bytes + offset + i * kStride, sizeof value);
        return value;
    }
    Point Centre(int i) const { return At<Point>(i, 0x20); }
    uint32_t Node(int i) const { return At<uint32_t>(i, 0x68); }
};

struct Car { uintptr_t vehicle, route; int n; };

bool FindCar(const Entity& entity, Car& car)
{
    alignas(16) Entity handle = entity;
    car.vehicle = Game<uintptr_t (*)(Entity*)>(kResolve)(&handle);
    if (!car.vehicle)
        return false;
    const auto ai = Game<uintptr_t (*)(uint32_t)>(kComponent)(Get<uint32_t>(car.vehicle + 0x9C));
    const auto manager = ai ? Get<uintptr_t>(ai + 0x78) : 0;
    if (!manager)
        return false;
    const auto task = Game<uintptr_t (*)(uintptr_t, uint32_t)>(kFindTask)(manager, kTrafficTask);
    if (!task || Get<uintptr_t>(task) != g_base + kTrafficTaskTable)
        return false;
    car.route = Get<uintptr_t>(task + 0x268);
    car.n = car.route ? Get<int>(car.route + 0x15F0) : 0;
    return car.n >= 4 && car.n <= kMax;
}

// A car's node list and route, as far as they match.
struct Plan {
    Car car;
    uintptr_t mind, list;
    int count, at;    // list entries, the piece the car is on
    float s[kMax];    // metres along the lane's middle
    float here;       // where the car is
};

bool ReadPlan(const Entity& entity, const Vector3& position, Plan& p)
{
    if (!FindCar(entity, p.car) || Get<uintptr_t>(p.car.route) != g_base + kRouteTable)
        return false;
    p.mind = Game<uintptr_t (*)(uint32_t)>(kMind)(Get<uint32_t>(p.car.vehicle + 0x9C));
    if (!p.mind)
        return false;
    p.list = p.mind + 0x5D0;
    p.count = Get<int>(p.list + 0x12C);
    if (p.count < 4 || p.count > kMax || p.car.n > p.count)
        return false;
    Points points;
    uint8_t entries[kMax * 8];
    if (!points.Load(p.car.route, p.car.n) || !Read(p.list, entries, p.car.n * 8ull))
        return false;
    for (int i = 0; i < p.car.n; i++)
        if (std::memcmp(entries + i * 8, points.bytes + 0x68 + i * kStride, 4) != 0)
            return false;
    float best = 1e9f;
    p.at = 0;
    p.here = 0;
    p.s[0] = 0;
    for (int i = 0; i + 1 < p.car.n; i++) {
        const Point a = points.Centre(i), b = points.Centre(i + 1);
        const float dx = b.x - a.x, dy = b.y - a.y, len = std::sqrt(dx * dx + dy * dy);
        p.s[i + 1] = p.s[i] + len;
        if (len < 0.1f)
            continue;
        float t = ((position.x - a.x) * dx + (position.y - a.y) * dy) / len;
        t = t < 0 ? 0 : t > len ? len : t;
        const float ex = a.x + dx * t / len - position.x, ey = a.y + dy * t / len - position.y, d = ex * ex + ey * ey;
        if (d < best) {
            best = d;
            p.at = i;
            p.here = p.s[i] + t;
        }
    }
    return best < 15.0f * 15.0f;
}

// How many lanes go the car's way on the piece after list entry i. 0: not known.
int LaneCount(uintptr_t list, int i)
{
    const uint32_t region = Get<uint32_t>(list + i * 8ull) & 0xFFFF;
    const int link = Get<int16_t>(list + i * 8ull + 4);
    if (region > 0x12BF || link < 0)
        return 0;
    const auto roads = Get<uintptr_t>(g_base + kRoads);
    const auto part = roads ? Get<uintptr_t>(roads + region * 8ull + 0xC30) : 0;
    if (!part || link >= Get<uint16_t>(part + 0x18))
        return 0;
    const auto links = Get<uintptr_t>(part + 0x10);
    return links ? Get<uint8_t>(links + link * 0x20ull + 0x1B) : 0;
}

int LaneAt(uintptr_t list, int i) { return Get<int8_t>(list + i * 8ull + 6); }
void SetLane(uintptr_t list, int i, int lane) { Put(list + i * 8ull + 6, static_cast<int8_t>(lane)); }

// Is there a lane on that side of the car's own at list entry i?
bool NextTo(uintptr_t list, int i, int side)
{
    const int lane = LaneAt(list, i) + side;
    return lane >= 0 && lane < LaneCount(list, i);
}

// How far the lane on one side goes on beside the car's own, in metres from the car.
float Beside(const Plan& p, int side)
{
    int i = p.at;
    while (i + 1 < p.car.n && NextTo(p.list, i, side))
        i++;
    const float d = p.s[i] - p.here;
    return d > 0 ? d : 0;
}

// The game's own change of lanes under way: 0 none, else its side. A change toward `keep` becomes the car's plan
// instead of a visit; a change toward `drop` is turned back to the car's own lane.
int Passing(const Plan& p, int keep, int drop)
{
    const uintptr_t m = p.mind + 0x130;
    const int n = Get<int>(m + 0x47C);
    const auto all = Get<uintptr_t>(m + 0x110);
    int side = 0;
    for (int i = 0; all && i < n && i < 16; i++) {
        const uintptr_t e = all + Get<uint8_t>(m + 0x480 + i) * 0xD8ull;
        const int from = Get<int16_t>(e + 4), len = Get<int>(e + 0xC);
        const auto at = Get<uintptr_t>(e + 0x10);
        if (Get<uint8_t>(e + 0xD2) || !Get<uint8_t>(e + 0xD5) || !(Get<uint8_t>(e + 0xD3) & 1) || !at || len <= 0 || len > kMax)
            continue;
        for (int j = 0; j < len; j++) {
            const int k = from + j;
            const uintptr_t slot = at + j * 16ull;
            const int to = Get<uint8_t>(slot + 0xC) & 0xF;
            if (k < p.at || k >= p.car.n || to == 0xF)
                continue;
            const int own = Get<uint8_t>(p.car.route + k * kStride + 0xAD) >> 4;
            if (to == own || own == 0xF)
                continue;
            side = to > own ? 1 : -1;
            if (drop == side)
                Put(slot + 0xC, static_cast<uint8_t>((Get<uint8_t>(slot + 0xC) & 0xF0) | own));
            if (keep == side) // the lane it would go back to afterwards
                Put(slot + 0xD, static_cast<uint8_t>(to));
        }
    }
    return side;
}

// The curve of a lane change: how much of a lane is still missing at each road node.
struct Ramp { uint32_t node[kMax]; float part[kMax]; int n = 0; };

struct Tracked {
    Entity car;
    float factor = 1.0f;
    logic::SpeedMemory speeds;
    Ramp ramp;
    bool shoulder = false; // the ramp holds it off the road
};

std::map<std::pair<uint64_t, uint64_t>, Tracked> g_tracked;

Tracked& Track(const Entity& car)
{
    Tracked& t = g_tracked[{car.a, car.b}];
    t.car = car;
    return t;
}

// Writes the curve where the route lost it. True: something was written.
bool ApplyRamp(const Car& car, const Ramp& r)
{
    Points points;
    if (!points.Load(car.route, car.n))
        return false;
    bool wrote = false;
    for (int i = 0; i < car.n; i++) {
        const uint32_t node = points.Node(i);
        const float part = points.At<float>(i, 0xA4);
        for (int j = 0; j < r.n; j++)
            if (r.node[j] == node && std::fabs(part - r.part[j]) > 0.01f) {
                Put(car.route + 0xA4 + i * kStride, r.part[j]);
                wrote = true;
            }
    }
    return wrote;
}

void ApplySpeeds(const Car& car, Tracked& t)
{
    if (t.factor == 1.0f && t.speeds.count == 0)
        return;
    Points points;
    if (!points.Load(car.route, car.n))
        return;
    uint32_t node[kMax];
    float speed[kMax], before[kMax];
    for (int i = 0; i < car.n; i++) {
        node[i] = points.Node(i);
        before[i] = speed[i] = points.At<float>(i, 0x78);
    }
    logic::ScaleSpeeds(node, speed, car.n, t.factor, t.speeds);
    for (int i = 0; i < car.n; i++)
        if (speed[i] != before[i])
            Put(car.route + 0x78 + i * kStride, speed[i]);
}

void Reapply(Tracked& t)
{
    Car car{};
    if (!FindCar(t.car, car))
        return;
    ApplySpeeds(car, t);
    if (t.ramp.n && ApplyRamp(car, t.ramp))
        Game<void (*)(uintptr_t, uintptr_t)>(kRebuild)(car.route, car.vehicle);
}

float Ease(float t) { return t <= 0 ? 0.0f : t >= 1 ? 1.0f : 0.5f - 0.5f * std::cos(t * 3.14159265f); }

Result Change(const Entity& entity, const Vector3& position, int side, float lead, float length, Ramp& r)
{
    Plan p{};
    if (!ReadPlan(entity, position, p))
        return Result::NoRoute;
    const int own = Passing(p, side, 0);
    if (own)
        return own == side ? Result::Keeping : Result::Busy;

    const float start = p.here + lead;
    int k = p.at + 1;
    while (k < p.car.n && p.s[k] <= start)
        k++;
    if (Beside(p, side) < lead + length + 8.0f || k >= p.car.n - 1)
        return Result::NoLane;
    int b = k;
    while (b < p.count - 1 && NextTo(p.list, b, side))
        b++;
    for (int i = k; i < b; i++)
        SetLane(p.list, i, LaneAt(p.list, i) + side);
    if (b == p.count - 1) // the end of the list: no road after it yet
        SetLane(p.list, b, LaneAt(p.list, b - 1));
    else // another road: the game picks the lanes that follow from this one
        Game<void (*)(uintptr_t, int, void*)>(kPickLanes)(p.list, b, nullptr);
    Put<uint32_t>(p.list + 0x120, 0); // the lanes' checksum, to be made again

    for (int i = k; i < b && p.s[i] < start + length; i++) {
        float done = Ease((p.s[i] - start) / length);
        const float t = i == k ? (p.here - p.s[k - 1]) / (p.s[k] - p.s[k - 1] + 0.01f) : 0.0f;
        if (t > 0.05f && done * t > 0.12f) // the line is straight from the point behind the car to this one: no jolt
            done = 0.12f / t;
        r.node[r.n] = Get<uint32_t>(p.list + i * 8ull);
        r.part[r.n++] = -2.0f * static_cast<float>(side) * (1.0f - done);
    }
    Game<void (*)(uintptr_t, uintptr_t, uintptr_t)>(kFromList)(p.car.route, p.car.vehicle, p.list);
    p.car.n = Get<int>(p.car.route + 0x15F0);
    if (r.n && p.car.n > 0 && p.car.n <= kMax && ApplyRamp(p.car, r))
        Game<void (*)(uintptr_t, uintptr_t)>(kRebuild)(p.car.route, p.car.vehicle);
    return Result::Started;
}

// A part of 1 is half a lane to the right. Nodes already in the ramp keep theirs.
bool Shoulder(const Entity& entity, const Vector3& position, float lead, float length, Ramp& r)
{
    Plan p{};
    if (!ReadPlan(entity, position, p))
        return false;
    const bool starting = r.n == 0;
    Ramp next;
    bool out = false;
    for (int i = 0; i < p.car.n; i++) {
        const uint32_t node = Get<uint32_t>(p.list + i * 8ull);
        int j = 0;
        while (j < r.n && r.node[j] != node)
            j++;
        float part = 0;
        if (j < r.n)
            part = r.part[j];
        else if (LaneCount(p.list, i) > 0 && !NextTo(p.list, i, 1))
            part = starting ? Ease((p.s[i] - p.here - lead) / length) : 1.0f;
        next.node[next.n] = node;
        next.part[next.n++] = part;
        out = out || part > 0;
    }
    if (!out)
        return false;
    r = next;
    if (ApplyRamp(p.car, r))
        Game<void (*)(uintptr_t, uintptr_t)>(kRebuild)(p.car.route, p.car.vehicle);
    return true;
}

void Return(const Entity& entity, const Vector3& position, float length, Ramp& r)
{
    Plan p{};
    const bool read = ReadPlan(entity, position, p);
    for (int j = 0; j < r.n; j++) {
        float left = 0;
        for (int i = 0; read && i < p.car.n; i++)
            if (Get<uint32_t>(p.list + i * 8ull) == r.node[j])
                left = 1.0f - Ease((p.s[i] - p.here) / length);
        r.part[j] *= left;
    }
    if (read && ApplyRamp(p.car, r))
        Game<void (*)(uintptr_t, uintptr_t)>(kRebuild)(p.car.route, p.car.vehicle);
}

int Sidestep(const Entity& car, const Vector3& position, int drop)
{
    Plan p{};
    return ReadPlan(car, position, p) ? Passing(p, 0, drop) : 0;
}

void Fault()
{
    g_ready = false;
    logLine("KronosTrueTraffic: a game function faulted; lane changes and speed control are off until plugins reload");
}

} // namespace

bool Init(char* why, size_t capacity)
{
    g_ready = false;
    g_faults = 0;
    g_tracked.clear();
    if (getGameVersion() != kBuild) {
        std::snprintf(why, capacity, "game build %u is not 1.0.2.1", getGameVersion());
        return false;
    }
    g_base = reinterpret_cast<uintptr_t>(getGameBase());
    for (const auto& f : {kResolve, kComponent, kFindTask, kMind, kPickLanes, kFromList, kRebuild}) {
        uint8_t start[8]{};
        if (!g_base || !Read(g_base + f.rva, start, 8) || std::memcmp(start, f.start, 8) != 0) {
            std::snprintf(why, capacity, "the game's code at 0x%llX is not the known one", static_cast<unsigned long long>(f.rva));
            return false;
        }
    }
    g_ready = true;
    return true;
}

bool Ready() { return g_ready; }

bool HasLane(const Entity& car, const Vector3& position, int side, float metres)
{
    if (!g_ready)
        return false;
    __try {
        Plan p{};
        return ReadPlan(car, position, p) && Beside(p, side) >= metres;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Fault();
        return false;
    }
}

Result ChangeLane(const Entity& car, const Vector3& position, int side, float lead, float length)
{
    if (!g_ready)
        return Result::NoRoute;
    Ramp ramp;
    Result result;
    __try {
        result = Change(car, position, side, lead, length, ramp);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Fault();
        return Result::Failed;
    }
    if (result == Result::Started) {
        Tracked& t = Track(car);
        t.ramp = ramp;
        t.shoulder = false;
    }
    return result;
}

bool PullOver(const Entity& car, const Vector3& position, float lead, float length)
{
    if (!g_ready)
        return false;
    const auto found = g_tracked.find({car.a, car.b});
    Ramp ramp;
    if (found != g_tracked.end() && found->second.shoulder)
        ramp = found->second.ramp;
    bool out;
    __try {
        out = Shoulder(car, position, lead, length, ramp);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Fault();
        return false;
    }
    if (out) {
        Tracked& t = Track(car);
        t.ramp = ramp;
        t.shoulder = true;
    }
    return out;
}

void PullBack(const Entity& car, const Vector3& position, float length)
{
    const auto found = g_tracked.find({car.a, car.b});
    if (!g_ready || found == g_tracked.end() || !found->second.shoulder)
        return;
    found->second.shoulder = false;
    __try {
        Return(car, position, length, found->second.ramp);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Fault();
    }
}

int GameChange(const Entity& car, const Vector3& position)
{
    if (!g_ready)
        return 0;
    __try {
        return Sidestep(car, position, 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Fault();
        return 0;
    }
}

void StayOut(const Entity& car, const Vector3& position, int side)
{
    if (!g_ready)
        return;
    __try {
        Sidestep(car, position, side);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Fault();
    }
}

void SetSpeed(const Entity& car, float factor)
{
    if (!g_ready || (factor == 1.0f && !g_tracked.count({car.a, car.b})))
        return;
    Track(car).factor = factor;
}

static bool Guarded(Tracked& t)
{
    __try {
        Reapply(t);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Fault();
        return false;
    }
}

void Tick()
{
    for (auto& entry : g_tracked)
        if (!g_ready || !Guarded(entry.second))
            return;
}

void Release(const Entity& car)
{
    const auto found = g_tracked.find({car.a, car.b});
    if (found == g_tracked.end())
        return;
    found->second.factor = 1.0f;
    if (found->second.shoulder) // written back as zeros, or it would stay off the road
        for (float& part : found->second.ramp.part)
            part = 0;
    else
        found->second.ramp.n = 0;
    if (g_ready)
        Guarded(found->second);
    g_tracked.erase(found);
}

void ReleaseAll()
{
    while (!g_tracked.empty())
        Release(Entity(g_tracked.begin()->second.car));
}

} // namespace lanes
