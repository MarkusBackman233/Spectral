#pragma once

// Lua helpers every script gets: Mathf (game math, easing, random, vectors) and Util (tables, timers, formatting).
// Written in Lua and run after the engine's bindings, so it can use Vector3 and MakeTransform.
// Documented in Docs/LuaScripting.md ("Mathf and Util"), types in Docs/LuaDefinitions/Spectral.lua.
// MSVC limits one string literal to 16 KB, the source is split into several.
namespace LuaUtilLibrary
{
	inline const char* const Sources[] =
	{
R"LUA(
local abs, floor, sqrt, sin, cos, atan2, min, max = math.abs, math.floor, math.sqrt, math.sin, math.cos, math.atan2, math.min, math.max
local pi = math.pi

local function isNumber(v) return type(v) == "number" end

Mathf = {}
Mathf.PI = pi
Mathf.TAU = pi * 2
Mathf.Deg2Rad = pi / 180
Mathf.Rad2Deg = 180 / pi
Mathf.Epsilon = 1e-6
Mathf.Infinity = math.huge

-- ---- Numbers

function Mathf.Clamp(v, lo, hi)
    if v < lo then return lo end
    if v > hi then return hi end
    return v
end

function Mathf.Clamp01(v)
    if v < 0 then return 0 end
    if v > 1 then return 1 end
    return v
end

function Mathf.Sign(v)
    if v > 0 then return 1 elseif v < 0 then return -1 end
    return 0
end

function Mathf.Round(v, decimals)
    local m = 10 ^ (decimals or 0)
    return floor(v * m + 0.5) / m
end

function Mathf.Snap(v, step)
    if step == 0 then return v end
    return floor(v / step + 0.5) * step
end

function Mathf.Approximately(a, b, epsilon)
    return abs(a - b) <= (epsilon or 1e-5)
end

-- Works with numbers and Vector3
function Mathf.Lerp(a, b, t)
    return a + (b - a) * Mathf.Clamp01(t)
end

function Mathf.LerpUnclamped(a, b, t)
    return a + (b - a) * t
end

function Mathf.InverseLerp(a, b, v)
    if a == b then return 0 end
    return Mathf.Clamp01((v - a) / (b - a))
end

function Mathf.Remap(v, inMin, inMax, outMin, outMax)
    if inMin == inMax then return outMin end
    return outMin + (v - inMin) / (inMax - inMin) * (outMax - outMin)
end

function Mathf.RemapClamped(v, inMin, inMax, outMin, outMax)
    if inMin == inMax then return outMin end
    return outMin + Mathf.Clamp01((v - inMin) / (inMax - inMin)) * (outMax - outMin)
end

function Mathf.Repeat(t, length)
    return t - floor(t / length) * length
end

function Mathf.PingPong(t, length)
    t = Mathf.Repeat(t, length * 2)
    return length - abs(t - length)
end

function Mathf.SmoothStep(a, b, t)
    t = Mathf.Clamp01(t)
    t = t * t * (3 - 2 * t)
    return a + (b - a) * t
end

function Mathf.SmootherStep(a, b, t)
    t = Mathf.Clamp01(t)
    t = t * t * t * (t * (t * 6 - 15) + 10)
    return a + (b - a) * t
end

-- ---- Moving toward a target, numbers and Vector3

-- Moves at most maxDelta, never overshoots
function Mathf.MoveTowards(current, target, maxDelta)
    if isNumber(current) then
        if abs(target - current) <= maxDelta then return target end
        return current + Mathf.Sign(target - current) * maxDelta
    end
    local delta = target - current
    local distance = delta:Length()
    if distance <= maxDelta or distance == 0 then return target:Copy() end
    return current + delta * (maxDelta / distance)
end

-- Frame rate independent smoothing: higher sharpness reaches the target faster (about 1/sharpness seconds)
function Mathf.Damp(current, target, sharpness, dt)
    return Mathf.LerpUnclamped(current, target, 1 - math.exp(-sharpness * dt))
end

-- Spring-like smoothing that keeps a velocity, returns value, velocity. Store the velocity between frames:
-- x, xVelocity = Mathf.SmoothDamp(x, target, xVelocity, 0.3, dt)
function Mathf.SmoothDamp(current, target, velocity, smoothTime, dt, maxSpeed)
    smoothTime = max(0.0001, smoothTime)
    maxSpeed = maxSpeed or math.huge
    local omega = 2 / smoothTime
    local x = omega * dt
    local exp = 1 / (1 + x + 0.48 * x * x + 0.235 * x * x * x)
    local maxChange = maxSpeed * smoothTime
    if isNumber(current) then
        local change = Mathf.Clamp(current - target, -maxChange, maxChange)
        local clampedTarget = current - change
        local temp = ((velocity or 0) + omega * change) * dt
        local newVelocity = ((velocity or 0) - omega * temp) * exp
        local result = clampedTarget + (change + temp) * exp
        -- don't overshoot
        if (target - current > 0) == (result > target) then
            result = target
            newVelocity = (result - target) / dt
        end
        return result, newVelocity
    end
    velocity = velocity or Vector3()
    local change = Mathf.ClampMagnitude(current - target, maxChange)
    local clampedTarget = current - change
    local temp = (velocity + change * omega) * dt
    local newVelocity = (velocity - temp * omega) * exp
    local result = clampedTarget + (change + temp) * exp
    if (target - current):Dot(result - target) > 0 then
        result = target:Copy()
        newVelocity = Vector3()
    end
    return result, newVelocity
end

-- ---- Angles (radians, like the rest of the engine)

-- -pi .. pi
function Mathf.WrapAngle(a)
    return Mathf.Repeat(a + pi, 2 * pi) - pi
end

-- Shortest signed difference from a to b
function Mathf.DeltaAngle(a, b)
    return Mathf.WrapAngle(b - a)
end

function Mathf.LerpAngle(a, b, t)
    return a + Mathf.DeltaAngle(a, b) * Mathf.Clamp01(t)
end

function Mathf.MoveTowardsAngle(current, target, maxDelta)
    local delta = Mathf.DeltaAngle(current, target)
    if abs(delta) <= maxDelta then return current + delta end
    return current + Mathf.Sign(delta) * maxDelta
end

function Mathf.DampAngle(current, target, sharpness, dt)
    return current + Mathf.DeltaAngle(current, target) * (1 - math.exp(-sharpness * dt))
end
)LUA",
R"LUA(
local abs, floor, sqrt, sin, cos, atan2, min, max = math.abs, math.floor, math.sqrt, math.sin, math.cos, math.atan2, math.min, math.max
local pi = math.pi

-- ---- Vectors

function Mathf.ClampMagnitude(v, maxLength)
    local length = v:Length()
    if length > maxLength and length > 0 then return v * (maxLength / length) end
    return v:Copy()
end

-- Unit vector from one point to another, (0, 0, 0) when they are the same
function Mathf.Direction(from, to)
    local d = to - from
    if d:LengthSquared() < 1e-12 then return Vector3() end
    return d:Normalize()
end

-- Copy with y = 0, for movement on the ground
function Mathf.Flatten(v)
    return Vector3(v.x, 0, v.z)
end

function Mathf.DistanceXZ(a, b)
    local dx, dz = a.x - b.x, a.z - b.z
    return sqrt(dx * dx + dz * dz)
end

-- Angle between two directions in radians, 0 .. pi
function Mathf.Angle(a, b)
    local d = sqrt(a:LengthSquared() * b:LengthSquared())
    if d < 1e-12 then return 0 end
    return math.acos(Mathf.Clamp(a:Dot(b) / d, -1, 1))
end

function Mathf.Reflect(v, normal)
    return v - normal * (2 * v:Dot(normal))
end

function Mathf.Project(v, onNormal)
    local lengthSquared = onNormal:LengthSquared()
    if lengthSquared < 1e-12 then return Vector3() end
    return onNormal * (v:Dot(onNormal) / lengthSquared)
end

function Mathf.ProjectOnPlane(v, planeNormal)
    return v - Mathf.Project(v, planeNormal)
end

-- Yaw (rotation around y) the engine uses for objects: MakeTransform(position, Vector3(0, yaw, 0)) faces this direction
local yawFront = MakeTransform(Vector3(), Vector3(0, 0, 0)):GetFront()
local yawSide = MakeTransform(Vector3(), Vector3(0, pi / 2, 0)):GetFront()

function Mathf.YawToDirection(yaw)
    return yawFront * cos(yaw) + yawSide * sin(yaw)
end

function Mathf.DirectionToYaw(direction)
    return atan2(direction:Dot(yawSide), direction:Dot(yawFront))
end

-- Turns v around the y axis by angle radians, in the same direction as increasing yaw
function Mathf.RotateY(v, angle)
    local flat = yawFront * v:Dot(yawFront) + yawSide * v:Dot(yawSide)
    local rotated = Mathf.YawToDirection(Mathf.DirectionToYaw(flat) + angle) * flat:Length()
    return Vector3(rotated.x, v.y, rotated.z)
end

-- ---- Random (every script is seeded differently when it starts)

function Mathf.RandomRange(lo, hi)
    return lo + math.random() * (hi - lo)
end

-- Whole number from lo to hi, both included
function Mathf.RandomInt(lo, hi)
    return math.random(lo, hi)
end

function Mathf.RandomChance(probability)
    return math.random() < probability
end

function Mathf.RandomSign()
    return math.random() < 0.5 and -1 or 1
end

function Mathf.RandomElement(list)
    if #list == 0 then return nil end
    return list[math.random(#list)]
end

-- Index picked with the given weights, e.g. { 70, 25, 5 }
function Mathf.RandomWeighted(weights)
    local total = 0
    for i = 1, #weights do total = total + weights[i] end
    local pick = math.random() * total
    for i = 1, #weights do
        pick = pick - weights[i]
        if pick < 0 then return i end
    end
    return #weights
end

function Mathf.RandomOnUnitSphere()
    local z = Mathf.RandomRange(-1, 1)
    local a = Mathf.RandomRange(0, 2 * pi)
    local r = sqrt(1 - z * z)
    return Vector3(r * cos(a), r * sin(a), z)
end

function Mathf.RandomInsideUnitSphere()
    return Mathf.RandomOnUnitSphere() * (math.random() ^ (1 / 3))
end

-- Random point in a circle of the given radius (default 1) on the ground plane (y = 0)
function Mathf.RandomInsideCircle(radius)
    local a = Mathf.RandomRange(0, 2 * pi)
    local r = sqrt(math.random()) * (radius or 1)
    return Vector3(r * cos(a), 0, r * sin(a))
end

-- Shuffles the list in place and returns it
function Mathf.Shuffle(list)
    for i = #list, 2, -1 do
        local j = math.random(i)
        list[i], list[j] = list[j], list[i]
    end
    return list
end

-- ---- Easing, t from 0 to 1. Mathf.Lerp(a, b, Mathf.Ease.OutCubic(t))

local Ease = {}
Mathf.Ease = Ease
function Ease.Linear(t) return t end
function Ease.InQuad(t) return t * t end
function Ease.OutQuad(t) return 1 - (1 - t) * (1 - t) end
function Ease.InOutQuad(t) if t < 0.5 then return 2 * t * t end return 1 - (-2 * t + 2) ^ 2 / 2 end
function Ease.InCubic(t) return t * t * t end
function Ease.OutCubic(t) return 1 - (1 - t) ^ 3 end
function Ease.InOutCubic(t) if t < 0.5 then return 4 * t * t * t end return 1 - (-2 * t + 2) ^ 3 / 2 end
function Ease.InSine(t) return 1 - cos(t * pi / 2) end
function Ease.OutSine(t) return sin(t * pi / 2) end
function Ease.InOutSine(t) return -(cos(pi * t) - 1) / 2 end
function Ease.InExpo(t) if t <= 0 then return 0 end return 2 ^ (10 * t - 10) end
function Ease.OutExpo(t) if t >= 1 then return 1 end return 1 - 2 ^ (-10 * t) end
function Ease.InBack(t) local c = 1.70158 return (c + 1) * t * t * t - c * t * t end
function Ease.OutBack(t) local c = 1.70158 return 1 + (c + 1) * (t - 1) ^ 3 + c * (t - 1) ^ 2 end
function Ease.OutElastic(t)
    if t <= 0 then return 0 elseif t >= 1 then return 1 end
    return 2 ^ (-10 * t) * sin((t * 10 - 0.75) * (2 * pi / 3)) + 1
end
function Ease.OutBounce(t)
    local n, d = 7.5625, 2.75
    if t < 1 / d then return n * t * t
    elseif t < 2 / d then t = t - 1.5 / d return n * t * t + 0.75
    elseif t < 2.5 / d then t = t - 2.25 / d return n * t * t + 0.9375
    end
    t = t - 2.625 / d
    return n * t * t + 0.984375
end
function Ease.InBounce(t) return 1 - Ease.OutBounce(1 - t) end
)LUA",
R"LUA(
local floor = math.floor

Util = {}

-- ---- Tables

function Util.Contains(list, value)
    for i = 1, #list do if list[i] == value then return true end end
    return false
end

function Util.IndexOf(list, value)
    for i = 1, #list do if list[i] == value then return i end end
    return nil
end

-- Removes the first element equal to value, true if one was removed
function Util.RemoveValue(list, value)
    for i = 1, #list do
        if list[i] == value then
            table.remove(list, i)
            return true
        end
    end
    return false
end

-- Number of entries, also for tables with keys (# only counts the array part)
function Util.Count(t)
    local n = 0
    for _ in pairs(t) do n = n + 1 end
    return n
end

function Util.Keys(t)
    local keys = {}
    for k in pairs(t) do keys[#keys + 1] = k end
    return keys
end

function Util.Copy(t)
    local copy = {}
    for k, v in pairs(t) do copy[k] = v end
    return copy
end

-- Copies nested tables and Vector3 values too
function Util.DeepCopy(value, seen)
    if type(value) == "userdata" then
        -- Vector3 and other values with Copy are copied, engine objects are shared
        local ok, copy = pcall(function() return value:Copy() end)
        if ok then return copy end
        return value
    end
    if type(value) ~= "table" then return value end
    seen = seen or {}
    if seen[value] then return seen[value] end
    local copy = {}
    seen[value] = copy
    for k, v in pairs(value) do copy[Util.DeepCopy(k, seen)] = Util.DeepCopy(v, seen) end
    return copy
end

function Util.Map(list, fn)
    local result = {}
    for i = 1, #list do result[i] = fn(list[i], i) end
    return result
end

function Util.Filter(list, fn)
    local result = {}
    for i = 1, #list do
        if fn(list[i], i) then result[#result + 1] = list[i] end
    end
    return result
end

-- Element with the lowest score(element), e.g. the closest enemy. Returns element, score
function Util.MinBy(list, score)
    local best, bestScore = nil, math.huge
    for i = 1, #list do
        local s = score(list[i])
        if s < bestScore then best, bestScore = list[i], s end
    end
    return best, bestScore
end

-- ---- Text

-- 75 -> "1:15", 3725 -> "1:02:05"
function Util.FormatTime(seconds)
    seconds = math.max(0, floor(seconds))
    local h, m, s = floor(seconds / 3600), floor(seconds / 60) % 60, seconds % 60
    if h > 0 then return string.format("%d:%02d:%02d", h, m, s) end
    return string.format("%d:%02d", m, s)
end

-- Readable text for any value, tables included, for Log
function Util.Dump(value, indent, seen)
    indent = indent or ""
    if type(value) == "string" then return string.format("%q", value) end
    if type(value) ~= "table" then return tostring(value) end
    seen = seen or {}
    if seen[value] then return "<cycle>" end
    seen[value] = true
    local keys = Util.Keys(value)
    if #keys == 0 then return "{}" end
    table.sort(keys, function(a, b) return tostring(a) < tostring(b) end)
    local lines = { "{" }
    for _, k in ipairs(keys) do
        lines[#lines + 1] = indent .. "  " .. tostring(k) .. " = " .. Util.Dump(value[k], indent .. "  ", seen) .. ","
    end
    lines[#lines + 1] = indent .. "}"
    return table.concat(lines, "\n")
end

-- ---- Timers, driven by dt so they follow SetTimeScale

local Timer = {}
Timer.__index = Timer

-- Fires every duration seconds when looping, once otherwise
function Util.Timer(duration, loop)
    return setmetatable({ Duration = duration, Loop = loop or false, Time = 0, Done = false }, Timer)
end

-- True on the update the timer fires
function Timer:Update(dt)
    if self.Done then return false end
    self.Time = self.Time + dt
    if self.Time < self.Duration then return false end
    if self.Loop and self.Duration > 0 then
        self.Time = self.Time % self.Duration
    else
        self.Time = self.Duration
        self.Done = true
    end
    return true
end

function Timer:Reset(duration)
    self.Duration = duration or self.Duration
    self.Time = 0
    self.Done = false
end

-- 0 .. 1
function Timer:Progress()
    if self.Duration <= 0 then return 1 end
    return math.min(self.Time / self.Duration, 1)
end

function Timer:Remaining()
    return math.max(self.Duration - self.Time, 0)
end

local Cooldown = {}
Cooldown.__index = Cooldown

-- if cooldown:Ready() and fire then cooldown:Trigger() end, call cooldown:Update(dt) every frame
function Util.Cooldown(duration)
    return setmetatable({ Duration = duration, Remaining = 0 }, Cooldown)
end

function Cooldown:Update(dt)
    self.Remaining = math.max(self.Remaining - dt, 0)
end

function Cooldown:Ready()
    return self.Remaining <= 0
end

-- Starts the cooldown, returns false (and does nothing) if it wasn't ready
function Cooldown:Trigger()
    if self.Remaining > 0 then return false end
    self.Remaining = self.Duration
    return true
end

function Cooldown:Reset()
    self.Remaining = 0
end
)LUA",
	};
}
