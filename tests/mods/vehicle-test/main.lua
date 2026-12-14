-- Mirage Car: switching the module on drops a MirageCar (classes/MirageCar.uc) in front of the player. The drive action
-- gets in when the player is within reach of it and out again. Spawning, getting in and out run on the game thread (a
-- tick); the module's switch only asks for them.
local REACH = 750            -- How near the car's origin the player must be to get in (the car is 600 units long)
local AHEAD = 350            -- The car's origin (near its rear axle) this far from the player; its body runs from -127
                             -- to +479 along its nose, so its tail ends about 220 from the player

local car
local want_spawn, want_toggle, want_remove = false, false, false

local m = mirage.module {
    name = "Mirage Car", tab = "Mods",
    description = "Drops a drivable car in front of you (G gets in and out)",
    on_enable = function() want_spawn = true end,
    on_disable = function() want_remove = true end,
}

local function driving()
    return car and mirage.valid(car) and car.Driver ~= nil
end

local function leave()
    if driving() then mirage.call(car, "DriverLeave", { bForceLeave = true }) end
end

local function remove()
    leave()
    if car and mirage.valid(car) then mirage.call(car, "Destroy", {}) end
    car = nil
end

-- Floor under (x, y), searched from `z` down to 400 below: its height, or nil (a drop, or too steep to park on)
local function floor_at(x, y, z)
    local hit = mirage.trace({ x = x, y = y, z = z }, { x = x, y = y, z = z - 400 })
    if hit and hit.normal.z > 0.8 then return hit.location.z end
end

-- Where the car goes, facing away from the player: ahead if there is room, else to a side, else behind. Room means a
-- clear line from the player, floor under its tail, middle and nose, and floor further on to drive onto. The first
-- direction that has it wins; with none, ahead (on the player's height).
local function place(pawn)
    local at, yaw = pawn.Location, pawn.Rotation.Yaw
    for _, turn in ipairs({ 0, 16384, -16384, 32768 }) do
        local y = (yaw + turn) % 65536
        local a = y * math.pi / 32768
        local dx, dy = math.cos(a), math.sin(a)
        local ox, oy = at.X + dx * AHEAD, at.Y + dy * AHEAD
        local clear = not mirage.trace({ x = at.X, y = at.Y, z = at.Z }, { x = ox, y = oy, z = at.Z + 50 })
        local ground = floor_at(ox, oy, at.Z + 100)
        local ok = clear and ground
        for _, along in ipairs({ -100, 450, 900 }) do
            ok = ok and floor_at(ox + dx * along, oy + dy * along, at.Z + 100) ~= nil
        end
        if ok then return { x = ox, y = oy, z = ground + 60 }, y end
    end
    local a = yaw * math.pi / 32768
    return { x = at.X + math.cos(a) * AHEAD, y = at.Y + math.sin(a) * AHEAD, z = at.Z + 60 }, yaw
end

-- The engine loads the class without its SimObj default (the simulation object the defaults declare), and a car with no
-- simulation never drives. Give the class defaults their SimObj back before the first car exists: the wheel shapes take
-- their parameters from it as they are built.
-- shortcut: every car of the class shares this one simulation object, fine for one car, give each its own for more
local function restore_sim()
    local cls, why = mirage.load_class("classes/MirageCar.uc")
    if not cls then
        mirage.error("the car class didn't load: " .. tostring(why))
        return false
    end
    local base = mirage.path(cls):match("^(.*)%.[^.]+$") -- The class's package
    local defaults = mirage.find("MirageCar " .. base .. ".Default__MirageCar")
    local sim = mirage.find("TdVehicleSimCar " .. base .. ".Default__MirageCar.SimObject")
    if not (defaults and sim) then
        mirage.error("the car's class defaults or SimObject weren't found (" .. base .. ")")
        return false
    end
    if not defaults.SimObj then defaults.SimObj = sim end
    return true
end

-- The main menu has a pawn and a world too: not a place for a car (the world's path starts with the map's name)
local function in_main_menu()
    local world = mirage.world()
    return world ~= nil and string.find(string.lower(mirage.path(world)), "mainmenu", 1, true) ~= nil
end

local function spawn()
    remove()
    local pawn = mirage.pawn()
    if not pawn then return end
    if not restore_sim() then return end
    local where, yaw = place(pawn)
    car = mirage.spawn("classes/MirageCar.uc", where, { pitch = 0, yaw = yaw, roll = 0 })
    if not car then mirage.error("the car didn't spawn (see the log)") end
end

local function toggle()
    if driving() then
        leave()
        return
    end
    local pawn = mirage.pawn()
    if not (pawn and car and mirage.valid(car)) then return end
    local d = car.Location
    local dx, dy, dz = d.X - pawn.Location.X, d.Y - pawn.Location.Y, d.Z - pawn.Location.Z
    if dx * dx + dy * dy + dz * dz <= REACH * REACH then
        mirage.call(car, "TryToDrive", { P = pawn })
    end
end

mirage.on("action", function(name, pressed)
    if not (pressed and m:enabled()) then return end
    if name == "drive" then want_toggle = true end
    if name == "respawn" then want_spawn = true end
end)

mirage.on("tick", function()
    if want_remove then
        want_remove, want_spawn, want_toggle = false, false, false
        remove()
        return
    end
    if want_spawn and not in_main_menu() then   -- Asked in the menu: wait for a level
        want_spawn = false
        spawn()
    end
    if want_toggle then
        want_toggle = false
        toggle()
    end
end)
