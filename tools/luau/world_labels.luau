-- world_labels.luau: a free-camera "world label" editor (GTA VI 1.0.2.1, VISE UI kit).
-- Fly a scripted camera, aim at the world, see what the aimed thing is (static map geometry or an
-- entity: ped / vehicle / object, its model key, the surface material, position), and keep a
-- research label on it: a TYPE and a free-text DESCRIPTOR. Labels are notes only: nothing here
-- changes collision, skating or the world. Stored with vise.storage in scripts\.data\world_labels.json.
-- "Park editor" (2026-12-11): an object label can name a park editor section (field `park`); vise-skate's
-- ramp-models generator (Setup step gen-ramps) adds those models to the park editor palette.
--
-- Open: F8 or RB + D-pad up (toggles the free camera); the kit's Mods page (F10 / LB + RB) >
-- "World Labels"; VISE Menu > Extensions & Custom Menus > World Labels.
-- Flight (pad, read raw through vise.input): left stick move (camera yaw frame), right stick look,
-- LT down / RT up, hold L3 fast. A: label / relabel the aimed thing. Hold B: leave the free camera.
-- Natives (hashes checked against profiles/natives.1.0.2.1.json and vise-skate forge.cpp / aim_mark.cpp):
--   camera: CREATE_CAMERA 0x15B993B9A8320786, SET_CAM_COORD, SET_CAM_ROT (radians, order 2), SET_CAM_FOV,
--   SET_CAM_ACTIVE, RENDER_SCRIPT_CAMS, DESTROY_CAM, DOES_CAM_EXIST, IS_CAM_RENDERING, SET_FOCUS_POS_AND_VEL,
--   CLEAR_FOCUS; player: FREEZE_ENTITY_POSITION / _IS_ENTITY_FROZEN (restored on exit);
--   aim: START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE + GET_SHAPE_TEST_RESULT_INCLUDING_MATERIAL
--   (fallback GET_SHAPE_TEST_RESULT), DOES_ENTITY_EXIST, GET_ENTITY_TYPE, GET_ENTITY_MODEL, GET_ENTITY_COORDS.

local UI = require("ui_kit")
local MenuBridge = require("menu_bridge")

local N = {
    CREATE_CAMERA = "0x15B993B9A8320786", -- u32, b -> i32
    SET_CAM_COORD = "0x611B6219061182BE", -- i32, v3, b
    SET_CAM_ROT = "0xF52878E69C20597E", -- i32, v3 radians, i32 order, b
    SET_CAM_FOV = "0x77262BD6D89991A6", -- i32, f32
    SET_CAM_ACTIVE = "0x9EC7FF3778D6A435", -- i32, b
    RENDER_SCRIPT_CAMS = "0x1B6BD1B0CCD7EE98", -- b, b, i32, b, b, i32
    DESTROY_CAM = "0x2802AEBAB1981F49", -- i32, b
    DOES_CAM_EXIST = "0x89B028FBEAC52BA8", -- i32 -> b
    IS_CAM_RENDERING = "0x3AC92C60BBEA0759", -- i32 -> b
    GAMEPLAY_CAM_COORD = "0xF467A691A6ACDFDF", -- -> v3
    GAMEPLAY_CAM_ROT = "0xA7D6A859FDAD2D4A", -- i32 -> v3 radians
    SET_FOCUS = "0x99BABF1DDA091077", -- v3, v3
    CLEAR_FOCUS = "0x1B6C104179335083",
    FREEZE = "0x294E68AB82610485", -- h, b
    IS_FROZEN = "0xA848BFF0F7C2B682", -- h -> b
    LOS_PROBE = "0x5CE1AA79C886F927", -- v3, v3, i32 flags, h ignore, i32 options -> i32
    RESULT_MAT = "0xCB8BC0376085ADD5", -- i32, hit*, v3*, v3*, material*, handle16* -> i32 (2 = ready)
    RESULT = "0xAEF704E212175383", -- i32, hit*, v3*, v3*, handle16*, b -> i32
    ENTITY_EXISTS = "0xD1F0E9882BD42914", -- h -> b
    ENTITY_TYPE = "0x5B994B1F68096953", -- h -> i32 (1 ped, 2 vehicle, 3 object)
    ENTITY_MODEL = "0x6DEF2C9A2589560C", -- h -> u64
    ENTITY_COORDS = "0x6C660BB25792A0F9", -- h, b -> v3
}

local TYPES = { "Static map", "Entity (object)", "Mover", "Fixed prop", "Rail / grind edge", "Floor / deck", "Wall", "Ignore", "Other" }
local PRESETS = { "deck", "rail", "ledge", "fence", "barrier", "bridge", "ramp", "stairs", "curb", "bench", "pole", "sign" }
local ETYPE = { [1] = "ped", [2] = "vehicle", [3] = "object" }
-- Park editor picks (label field `park` = category id): keep in step with CATEGORIES in vise-skate
-- tools/gen/gen_skate_ramp_models.py (and tools/vise-skate-gen/src/ramps.rs), which add the picked models
-- to the park editor palette (ramp_models.bin) on the next ramp-models run.
local PARK_IDS = { "", "ramps", "rails", "ledges", "bowls", "park", "misc" }
local PARK_NAMES = { "No", "Ramps", "Rails", "Ledges & blocks", "Bowls / pipes", "Park pieces", "Misc" }

local AIM_RANGE = 120.0
local AIM_EVERY = 0.1 -- s between shape tests (synchronous probes: keep them rare)
local MATCH_ENTITY_M, MATCH_STATIC_M = 3.0, 1.5
local LABEL_RANGE_M, LABEL_SHOWN = 40.0, 5
local EXIT_HOLD_S = 0.6

local function nc(...): ...any
    return pcall(vise.native.call, ...)
end

-- Saved labels ---------------------------------------------------------------------------------

local labels: { any } = {}
local next_id = 1
do
    local saved = vise.storage.get("labels")
    if type(saved) == "table" then
        labels = saved
    end
    local n = vise.storage.get("next_id")
    next_id = if type(n) == "number" then n else #labels + 1
end

local function persist()
    local ok1 = vise.storage.set("labels", labels)
    local ok2 = vise.storage.set("next_id", next_id)
    if not ok1 or not ok2 then
        vise.log("world_labels: storage write FAILED (64 KiB cap reached?): " .. #labels .. " labels kept in memory only")
    end
end

local function dist3(ax: number, ay: number, az: number, bx: number, by: number, bz: number): number
    return math.sqrt((ax - bx) ^ 2 + (ay - by) ^ 2 + (az - bz) ^ 2)
end

-- The saved label for an aimed thing: same model within 3 m of the saved spot (entity), or a static
-- label within 1.5 m of the hit (map geometry). Nearest wins.
local function find_label(a: any): any
    local best, best_d = nil, math.huge
    for _, l in ipairs(labels) do
        local d = math.huge
        if a.kind == "entity" and l.kind == "entity" and l.model == a.model then
            d = dist3(l.x, l.y, l.z, a.ex, a.ey, a.ez)
            if d > MATCH_ENTITY_M then
                d = math.huge
            end
        elseif a.kind == "static" and l.kind == "static" then
            d = dist3(l.x, l.y, l.z, a.x, a.y, a.z)
            if d > MATCH_STATIC_M then
                d = math.huge
            end
        end
        if d < best_d then
            best, best_d = l, d
        end
    end
    return best
end

local function now_s(): number
    return if os ~= nil and os.time ~= nil then os.time() else 0
end

local function park_name(id: string?): string
    return PARK_NAMES[table.find(PARK_IDS, id or "") or 1]
end

local function describe(l: any): string
    return l.type .. (if l.desc ~= "" then ": " .. l.desc else "") .. (if l.park then " [park: " .. park_name(l.park) .. "]" else "")
end

-- Free camera ------------------------------------------------------------------------------------

local flying = false
local cam = -1
local cx, cy, cz, pitch, yaw = 0.0, 0.0, 0.0, 0.0, 0.0
local ped: any = nil
local was_frozen = false
local recheck = 0.0
local b_held, b_armed = 0.0, false
local release_block = false
local pending_toggle, pending_exit, pending_restore = false, false, false

local function render(on: boolean)
    nc(N.RENDER_SCRIPT_CAMS, "b,b,i32,b,b,i32->", on, false, 0, true, false, 0)
end

local function cam_exists(): boolean
    if cam < 0 then
        return false
    end
    local ok, e = nc(N.DOES_CAM_EXIST, "i32->b", cam)
    return ok and e == true
end

local function cam_apply()
    nc(N.SET_CAM_COORD, "i32,v3,b->", cam, cx, cy, cz, false)
    nc(N.SET_CAM_ROT, "i32,v3,i32,b->", cam, pitch, 0.0, yaw, 2, false)
    nc(N.SET_FOCUS, "v3,v3->", cx, cy, cz, 0.0, 0.0, 0.0)
end

local function cam_create(): boolean
    local ok, c = nc(N.CREATE_CAMERA, "u32,b->i32", vise.joaat("DEFAULT_SCRIPTED_CAMERA"), true)
    cam = if ok and type(c) == "number" then c else -1
    if not cam_exists() then
        vise.log("world_labels: CREATE_CAMERA(DEFAULT_SCRIPTED_CAMERA) -> " .. tostring(c) .. ": no camera")
        cam = -1
        return false
    end
    nc(N.SET_CAM_FOV, "i32,f32->", cam, 50.0)
    cam_apply()
    nc(N.SET_CAM_ACTIVE, "i32,b->", cam, true)
    render(true)
    return true
end

local function get_ped(): any
    local ok, p = nc("PLAYER::PLAYER_PED_ID", "->h")
    return if ok and vise.native.handle_valid(p) then p else nil
end

local function exit_flight(why: string)
    if not flying then
        return
    end
    flying = false
    render(false)
    if cam_exists() then
        nc(N.SET_CAM_ACTIVE, "i32,b->", cam, false)
        nc(N.DESTROY_CAM, "i32,b->", cam, false)
    end
    cam = -1
    nc(N.CLEAR_FOCUS, "->")
    local p = get_ped() or ped
    if p ~= nil and not was_frozen then
        nc(N.FREEZE, "h,b->", p, false)
    end
    release_block = true
    vise.log("world_labels: free camera off (" .. why .. "); gameplay camera back, focus cleared, player "
        .. (if was_frozen then "left frozen (was frozen before)" else "unfrozen"))
end

local function enter_flight()
    if flying then
        return
    end
    ped = get_ped()
    if ped == nil then
        vise.log("world_labels: no player ped: free camera not started")
        return
    end
    local ok_c, gx, gy, gz = nc(N.GAMEPLAY_CAM_COORD, "->v3")
    if not ok_c or type(gx) ~= "number" then
        vise.log("world_labels: GET_GAMEPLAY_CAM_COORD failed: free camera not started")
        return
    end
    cx, cy, cz = gx, gy, gz
    local ok_r, rx, _, rz = nc(N.GAMEPLAY_CAM_ROT, "i32->v3", 2)
    pitch = if ok_r and type(rx) == "number" then math.clamp(rx, -1.5, 1.5) else 0.0
    yaw = if ok_r and type(rz) == "number" then rz else 0.0
    local ok_f, fr = nc(N.IS_FROZEN, "h->b", ped)
    was_frozen = ok_f and fr == true
    if not cam_create() then
        return
    end
    nc(N.FREEZE, "h,b->", ped, true)
    flying, recheck, b_held, b_armed = true, 0.5, 0.0, false
    vise.log(string.format("world_labels: free camera on at (%.1f, %.1f, %.1f) pitch %.2f yaw %.2f rad; player frozen (was %s); %d labels",
        cx, cy, cz, pitch, yaw, tostring(was_frozen), #labels))
end

-- Aim -------------------------------------------------------------------------------------------

local aim: any = nil -- { kind, x,y,z (hit), nz, mat, dist, [ent, etype, model, ex,ey,ez], label }
local aim_wait = 0.0

local function cast()
    local cp = math.cos(pitch)
    local fx, fy, fz = -math.sin(yaw) * cp, math.cos(yaw) * cp, math.sin(pitch)
    local ok_p, probe = nc(N.LOS_PROBE, "v3,v3,i32,h,i32->i32", cx + fx * 0.3, cy + fy * 0.3, cz + fz * 0.3,
        cx + fx * AIM_RANGE, cy + fy * AIM_RANGE, cz + fz * AIM_RANGE, 511, ped, 4)
    if not ok_p or probe == 0 then
        aim = nil
        return
    end
    local hit, co, no, mat, eh = buffer.create(16), buffer.create(16), buffer.create(16), buffer.create(16), buffer.create(16)
    local ok_r, st = nc(N.RESULT_MAT, "i32,buf,buf,buf,buf,buf->i32", probe, hit, co, no, mat, eh)
    if not ok_r or st ~= 2 then
        -- fallback: a fresh probe read without the material
        buffer.fill(hit, 0, 0)
        buffer.fill(eh, 0, 0)
        buffer.fill(mat, 0, 0)
        ok_p, probe = nc(N.LOS_PROBE, "v3,v3,i32,h,i32->i32", cx + fx * 0.3, cy + fy * 0.3, cz + fz * 0.3,
            cx + fx * AIM_RANGE, cy + fy * AIM_RANGE, cz + fz * AIM_RANGE, 511, ped, 4)
        if not ok_p or probe == 0 then
            aim = nil
            return
        end
        ok_r, st = nc(N.RESULT, "i32,buf,buf,buf,buf,b->i32", probe, hit, co, no, eh, false)
        if not ok_r or st ~= 2 then
            aim = nil
            return
        end
    end
    if buffer.readi32(hit, 0) == 0 then
        aim = nil
        return
    end
    local a: any = {
        kind = "static",
        x = buffer.readf32(co, 0), y = buffer.readf32(co, 4), z = buffer.readf32(co, 8),
        nz = buffer.readf32(no, 8),
        mat = buffer.readu32(mat, 0),
    }
    if a.x ~= a.x or a.y ~= a.y or a.z ~= a.z then
        aim = nil
        return
    end
    a.dist = dist3(a.x, a.y, a.z, cx, cy, cz)
    local h = buffer.readstring(eh, 0, 16)
    if vise.native.handle_valid(h) then
        local ok_e, ex = nc(N.ENTITY_EXISTS, "h->b", h)
        if ok_e and ex == true then
            local _, t = nc(N.ENTITY_TYPE, "h->i32", h)
            local _, m = nc(N.ENTITY_MODEL, "h->u64", h)
            local ok_c, px, py, pz = nc(N.ENTITY_COORDS, "h,b->v3", h, true)
            a.kind, a.ent, a.etype, a.model = "entity", h, if type(t) == "number" then t else -1, tostring(m)
            if ok_c and type(px) == "number" then
                a.ex, a.ey, a.ez = px, py, pz
            else
                a.ex, a.ey, a.ez = a.x, a.y, a.z
            end
        end
    end
    a.label = find_label(a)
    aim = a
end

local function aim_kind(a: any): string
    if a.kind == "static" then
        return "Static map geometry"
    end
    return "Entity: " .. (ETYPE[a.etype] or ("type " .. tostring(a.etype)))
end

local function aim_detail(a: any): string
    if a.kind == "static" then
        return string.format("Material %08X", a.mat)
    end
    return "Model " .. a.model .. string.format("  mat %08X", a.mat)
end

-- Saving, relabelling, deleting -------------------------------------------------------------------

local function log_park(l: any)
    if l.park then
        vise.log(string.format("world_labels: park pick #%d model %s -> %s (%s); the next ramp-models run adds it to the park editor",
            l.id, tostring(l.model), l.park, park_name(l.park)))
    end
end

local function save(a: any, lab: any, ty: string, desc: string, park: string)
    local pk = if park ~= "" then park else nil
    if lab ~= nil then
        local old = describe(lab)
        lab.type, lab.desc, lab.park, lab.time = ty, desc, pk, now_s()
        persist()
        vise.log(string.format("world_labels: relabel #%d %s -> %s", lab.id, old, describe(lab)))
        log_park(lab)
        return
    end
    local l: any = { id = next_id, kind = a.kind, type = ty, desc = desc, park = pk, mat = a.mat, hx = a.x, hy = a.y, hz = a.z, time = now_s() }
    if a.kind == "entity" then
        l.model, l.etype, l.x, l.y, l.z = a.model, a.etype, a.ex, a.ey, a.ez
    else
        l.x, l.y, l.z = a.x, a.y, a.z
    end
    next_id += 1
    table.insert(labels, l)
    persist()
    vise.log(string.format("world_labels: saved #%d %s [%s] %s%s at (%.2f, %.2f, %.2f) hit (%.2f, %.2f, %.2f) material %08X normal z %.2f",
        l.id, describe(l), a.kind, if a.kind == "entity" then (ETYPE[a.etype] or tostring(a.etype)) .. " model " else "",
        if a.kind == "entity" then a.model else "", l.x, l.y, l.z, a.x, a.y, a.z, a.mat, a.nz))
    log_park(l)
end

local function delete(lab: any)
    local i = table.find(labels, lab)
    if i ~= nil then
        table.remove(labels, i)
        persist()
        vise.log(string.format("world_labels: deleted #%d %s (%s) at (%.2f, %.2f, %.2f)", lab.id, describe(lab), lab.kind, lab.x, lab.y, lab.z))
    end
end

local function index_of(list: { string }, v: string): number?
    return table.find(list, v)
end

local function open_editor(a: any)
    local lab = a.label
    local draft = {
        type = if lab ~= nil then lab.type elseif a.kind == "static" then "Static map" else "Entity (object)",
        desc = if lab ~= nil then lab.desc else "",
        park = if lab ~= nil and lab.park then lab.park else "",
    }
    -- only a script object with a model key can become a palette piece (the generator requests it by model)
    local no_park = if a.kind ~= "entity" then "Static map geometry has no model to place."
        elseif a.etype ~= 3 then "Only objects: " .. (ETYPE[a.etype] or "this entity") .. "s can't be park pieces."
        elseif type(a.model) ~= "string" or string.sub(a.model, 1, 2) ~= "0x" or tonumber(string.sub(a.model, 3), 16) == 0 then "No model key read."
        else nil
    local menu: any
    local function rows(): { any }
        local r = {
            UI.info("Aimed", aim_kind(a)),
            UI.info(if a.kind == "entity" then "Model" else "Material", if a.kind == "entity" then a.model else string.format("%08X", a.mat)),
            UI.info("Distance", string.format("%.1f m", a.dist)),
            UI.choice("Type", TYPES, index_of(TYPES, draft.type) or 1, function(t: string)
                draft.type = t
            end),
        }
        local opts = { "(none)" }
        if draft.desc ~= "" and index_of(PRESETS, draft.desc) == nil then
            table.insert(opts, draft.desc)
        end
        for _, p in ipairs(PRESETS) do
            table.insert(opts, p)
        end
        table.insert(r, UI.choice("Descriptor", opts, if draft.desc == "" then 1 else (index_of(opts, draft.desc) or 1), function(t: string)
            draft.desc = if t == "(none)" then "" else t
        end))
        table.insert(r, UI.action("Type Descriptor...", function()
            UI.keyboard({ title = "Descriptor", value = draft.desc, max = 40, on_done = function(text: string)
                draft.desc = text
                menu:set_rows(rows())
            end }):open()
        end))
        if no_park ~= nil then
            draft.park = ""
            table.insert(r, UI.choice("Park editor", { "No" }, 1, nil, { disabled = true, desc = no_park }))
        else
            table.insert(r, UI.choice("Park editor", PARK_NAMES, table.find(PARK_IDS, draft.park) or 1, function(_t: string, i: number)
                draft.park = PARK_IDS[i]
            end, { desc = "Add this model to the park editor palette in this section (on the next ramp-models run)." }))
        end
        table.insert(r, UI.action(if lab ~= nil then "Save Changes" else "Save Label", function()
            save(a, lab, draft.type, draft.desc, draft.park)
            aim_wait = 0
            UI.close_all()
        end))
        if lab ~= nil then
            table.insert(r, UI.action("Delete Label", function()
                UI.confirm("Delete Label?", "Label #" .. lab.id .. " (" .. describe(lab) .. ") goes for good.", function(yes: boolean)
                    if yes then
                        delete(lab)
                        aim_wait = 0
                        UI.close_all()
                    end
                end)
            end))
        end
        table.insert(r, UI.action("Cancel", function()
            UI.close_all()
        end))
        table.insert(r, UI.action("Exit Free Camera", function()
            pending_exit = true
            UI.close_all()
        end))
        return r
    end
    menu = UI.menu(if lab ~= nil then "Relabel #" .. lab.id else "New Label", rows())
    menu:open()
end

-- HUD: info panel, crosshair, nearby labels -------------------------------------------------------

local panel = UI.panel({ title = "World Labels", value = "", lines = {} })
panel:hide()

local pool: { any } = {}
for i = 1, LABEL_SHOWN do
    pool[i] = UI.label({ 0, 0, 0 }, "", { height = 0.3 })
    pool[i]:hide()
end

UI.hud(function()
    if not flying or UI.busy() then
        return
    end
    local x, y = UI.width() / 2, UI.height() / 2
    local c = if aim ~= nil and aim.label ~= nil then UI.look.colors.pink else UI.look.colors.text
    UI.draw.rect(x - 14, y - 1.5, 28, 3, c)
    UI.draw.rect(x - 1.5, y - 14, 3, 28, c)
end)

local function update_hud()
    local lines: { any } = {}
    if aim == nil then
        table.insert(lines, "Nothing within " .. AIM_RANGE .. " m")
    else
        table.insert(lines, aim_kind(aim))
        table.insert(lines, aim_detail(aim))
        local px, py, pz = if aim.kind == "entity" then aim.ex else aim.x, if aim.kind == "entity" then aim.ey else aim.y, if aim.kind == "entity" then aim.ez else aim.z
        table.insert(lines, string.format("%.1f m  at %.1f, %.1f, %.1f", aim.dist, px, py, pz))
        if aim.label ~= nil then
            table.insert(lines, { "#" .. aim.label.id .. " " .. describe(aim.label), UI.look.colors.pink })
        else
            table.insert(lines, "Not labeled")
        end
        if aim.label ~= nil and aim.label.park then
            table.insert(lines, { "Park editor: " .. park_name(aim.label.park), UI.look.colors.pink })
        end
    end
    table.insert(lines, "A label   Hold B exit   L3 fast")
    panel:set({ value = tostring(#labels), lines = lines })
end

local function update_labels()
    local near = {}
    for _, l in ipairs(labels) do
        local d = dist3(l.x, l.y, l.z, cx, cy, cz)
        if d <= LABEL_RANGE_M then
            table.insert(near, { d = d, l = l })
        end
    end
    table.sort(near, function(p, q)
        return p.d < q.d
    end)
    for i, lb in ipairs(pool) do
        local n = near[i]
        if n == nil then
            lb:hide()
        else
            local text = describe(n.l)
            lb:set({ target = { n.l.x, n.l.y, n.l.z }, text = if #text > 22 then string.sub(text, 1, 21) .. "." else text })
            lb:show()
        end
    end
end

local function hide_hud()
    panel:hide()
    for _, lb in ipairs(pool) do
        lb:hide()
    end
end

-- The flight tick -----------------------------------------------------------------------------------

local label_wait = 0.0

local function fly(dt: number)
    local inp = vise.input
    -- re-assert what binds to the calling script (the elected program can change): camera, freeze
    recheck -= dt
    if recheck <= 0 then
        recheck = 0.5
        if not cam_exists() then
            vise.log("world_labels: camera gone: re-creating")
            if not cam_create() then
                exit_flight("camera lost")
                return
            end
        else
            local ok, r = nc(N.IS_CAM_RENDERING, "i32->b", cam)
            if ok and r ~= true then
                nc(N.SET_CAM_ACTIVE, "i32,b->", cam, true)
                render(true)
            end
        end
        local p = get_ped()
        if p ~= nil then
            ped = p
            local ok, fr = nc(N.IS_FROZEN, "h->b", p)
            if ok and fr ~= true then
                nc(N.FREEZE, "h,b->", p, true)
            end
        end
    end

    local busy = UI.busy()
    if not busy then
        UI.input.block_game() -- the game's actions off while we fly (the kit does it while a screen is open)
        local speed = if inp.pad_is_down("LS") then 32.0 else 8.0
        local lx, ly = inp.pad_axis("LX"), inp.pad_axis("LY")
        local up = inp.pad_axis("RT") - inp.pad_axis("LT")
        local s, c = math.sin(yaw), math.cos(yaw)
        cx += (-s * ly + c * lx) * speed * dt
        cy += (c * ly + s * lx) * speed * dt
        cz += up * speed * dt
        yaw -= inp.pad_axis("RX") * 2.0 * dt
        pitch = math.clamp(pitch + inp.pad_axis("RY") * 1.5 * dt, -1.5, 1.5)

        -- hold B leaves; a B still held from closing a menu must be let go first
        if inp.pad_is_down("B") then
            if b_armed then
                b_held += dt
                if b_held >= EXIT_HOLD_S then
                    exit_flight("hold B")
                    return
                end
            end
        else
            b_armed, b_held = true, 0.0
        end
    else
        b_armed, b_held = false, 0.0
    end
    cam_apply()

    aim_wait -= dt
    if aim_wait <= 0 and not busy then
        aim_wait = AIM_EVERY
        cast()
        update_hud()
    end
    label_wait -= dt
    if label_wait <= 0 then
        label_wait = 0.25
        update_labels()
    end
    panel:show()

    if not busy and inp.pad_just_pressed("A") and aim ~= nil then
        open_editor(aim)
    end
end

-- Entry points ------------------------------------------------------------------------------------

local function toggle()
    pending_toggle = true
end

local home = UI.menu("World Labels", {
    UI.action("Start / Stop Free Camera", function()
        pending_toggle = true
        UI.close_all()
    end, { desc = "Fly, aim, A to label. Hold B leaves." }),
})

UI.register("World Labels", home, { desc = "Free camera: aim at the world and keep research labels (type + descriptor)." })
UI.open_with(toggle, { key = "F8", pad = { "RB", "DPAD_UP" } })

local bridge = MenuBridge.new()
local vm = bridge:add_menu("world_labels", "World Labels", "Free-camera world label editor (research notes only).")
vm:add_action("toggle", "Start / Stop Free Camera", "Same as F8 / RB + D-pad up.", toggle)
bridge:sync(true)

vise.events.on("vise.mods.restore_all", function()
    pending_restore = true
end)

vise.on_unload(function(reason: string)
    if reason ~= "shutdown" then -- natives are there on reload / removed
        exit_flight("script " .. reason)
    end
end)

vise.on_tick(function(dt: number)
    local d = math.clamp(if dt > 0 then dt else 1 / 60, 0.001, 0.1)
    bridge:poll()
    if vise.native.available() then
        if pending_restore then
            pending_restore, pending_toggle, pending_exit = false, false, false
            exit_flight("restore_all")
        end
        if pending_toggle then
            pending_toggle = false
            if flying then
                UI.close_all()
                exit_flight("toggled off")
            else
                enter_flight()
            end
        end
        if pending_exit then
            pending_exit = false
            exit_flight("menu")
        end
        if flying then
            local ok, err = pcall(fly, d)
            if not ok then
                vise.log("world_labels: flight error, leaving free camera: " .. tostring(err))
                exit_flight("error")
            end
        else
            hide_hud()
            -- keep the exit press (B, or A / the key combo) away from the game until it is let go
            if release_block then
                if vise.input.pad_is_down("B") or vise.input.pad_is_down("A") then
                    UI.input.block_game()
                else
                    release_block = false
                end
            end
        end
    end
    UI.tick(dt)
end)

vise.log("world_labels: loaded, " .. #labels .. " labels; F8 / RB + D-pad up toggles the free camera")
