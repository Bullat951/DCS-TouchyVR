-- GazeRadio CDU: feeds the A-10C II CDU text to the VR panel and presses its keys; works touched controls
-- in the A-10C II, F/A-18C, F-16C and JF-17.
-- Runs in the Export state (Saved Games\DCS\Scripts\Export.lua).
-- Out 127.0.0.1:47811  CD1 \t <1 A-10C II, 2 F/A-18C, 3 F-16C, 4 JF-17, else 0> [\n 10 screen rows]
-- In  127.0.0.1:47813  CV1 <1|0>                       panel open, sent 4 times a second
--                      TP1 <id> <control> <1 down|0 up>            touch: push a button
--                      TS1 <id> <control> <steps> <1 held|0 let go> touch: switch moved by steps from where it was
--                      TR1 <id> <control> <turn> <1|0> <1 pulled|0> touch: knob turned, tenths of a degree in all
--                      CT1 <1|0>                       touch alignment wanted: camera pose is sent back
--                      CP1 <id> <command> <value> <arg> <1 down|0 up>, down repeats while held
local lfs, io, os = lfs or require('lfs'), io, os
local C = {}
local DEVICE, INDICATOR = 9, 3
-- origin: CockpitLocalPoint in the aircraft's Views.lua, where its cockpit model sits
local AIRCRAFT = {
    ['A-10C_2'] = { id = 1, origin = { 4.3, 1.282, 0 }, map = 'touch_map.lua', cdu = true },
    ['FA-18C_hornet'] = { id = 2, origin = { 3.533, 1.156, 0 }, map = 'touch_map_f18.lua' },
    ['F-16C_50'] = { id = 3, origin = { 3.259, 0.796, 0 }, map = 'touch_map_f16.lua' },
    ['JF-17'] = { id = 4, origin = { 4.62, 0.670, 0 }, map = 'touch_map_jf17.lua' },
}
local HELD_TIMEOUT, MIN_HOLD = 0.5, 0.06

local logFile
local function L(fmt, ...)
    local msg = string.format(fmt, ...)
    pcall(function()
        logFile = logFile or io.open(lfs.writedir() .. 'Logs\\GazeRadio-cdu.log', 'w')
        logFile:write(os.date('%H:%M:%S '), msg, '\n'); logFile:flush()
    end)
end

local ok, socket = pcall(require, 'socket')
if not ok then
    package.path  = package.path  .. ';.\\LuaSocket\\?.lua'
    package.cpath = package.cpath .. ';.\\bin\\lua-?.dll;.\\bin-mt\\lua-?.dll'
    socket = require('socket')
end
local layout = dofile(lfs.writedir() .. 'Scripts\\GazeRadio\\cdu_layout.lua')

-- ---- screen text --------------------------------------------------------------
local GLYPH = { ['\26'] = '\226\134\146', ['\27'] = '\226\134\144', ['\18'] = '\207\134', ['\20'] = '\226\150\175',
    ['\209\142'] = '\226\150\160', ['\209\143'] = '\194\177', ['\194\169'] = '\226\151\137' }
local function chars(s)
    local t = {}
    for ch in s:gmatch('[%z\1-\127\194-\244][\128-\191]*') do t[#t + 1] = GLYPH[ch] or ch end
    return t
end

-- Groups of { name, value } in the order the indicator lists them.
function C.parse(s)
    local groups, group, name, value = {}, nil, nil, nil
    local function flush()
        if name and group and value then group[#group + 1] = { name, table.concat(value, '\n') } end
        name, value = nil, nil
    end
    local expectName = false
    for line in (s .. '\n'):gmatch('(.-)\r?\n') do
        if line:match('^%-%-%-%-%-%-%-%-%-%-%-%-%-%-%-%-%-%-%-%-+$') then flush(); expectName = true
        elseif expectName then name, value, expectName = line, {}, false
        elseif line == 'children are {' then name, value, group = nil, nil, {}; groups[#groups + 1] = group
        elseif line == '}' then flush()
        elseif value then value[#value + 1] = line end
    end
    flush()
    return groups
end

local pageInfo = {}
for page, fields in pairs(layout) do
    local p = { pos = {}, static = {}, n = #fields, name = page }
    for _, f in ipairs(fields) do
        p.pos[f[1]] = p.pos[f[1]] or { f[2], f[3], f[4] }
        if f[5] then p.static[f[1]] = true end
    end
    pageInfo[#pageInfo + 1] = p
end
table.sort(pageInfo, function(a, b) if a.n == b.n then return a.name < b.name end return a.n < b.n end)

-- A page fits if it knows every field shown and all its always-visible fields are there.
local cache, warned = {}, {}
function C.pageFor(group)
    local key = {}
    for i, e in ipairs(group) do key[i] = e[1] end
    key = table.concat(key, '|')
    if cache[key] ~= nil then return cache[key] or nil end
    local has = {}
    for _, e in ipairs(group) do has[e[1]] = true end
    for _, p in ipairs(pageInfo) do
        local fits = true
        for n in pairs(has) do if not p.pos[n] then fits = false; break end end
        if fits then for n in pairs(p.static) do if not has[n] then fits = false; break end end end
        if fits then cache[key] = p; return p end
    end
    cache[key] = false
    if not warned[key] then warned[key] = true; L('no page layout for fields: %s', key) end
end

function C.screen(s)
    local grid = {}
    for r = 1, 10 do grid[r] = {}; for c = 1, 24 do grid[r][c] = ' ' end end
    for _, g in ipairs(C.parse(s)) do
        local p = #g > 0 and C.pageFor(g)
        if p then
            local scratch = 0
            for _, e in ipairs(g) do if e[1] == 'ScratchString' then scratch = #chars(e[2]) end end
            for _, e in ipairs(g) do
                local pos, t = p.pos[e[1]], chars(e[2])
                local col = pos[3] and pos[1] - #t + 1 or pos[1]
                if e[1] == 'Cursor' then col = 2 + scratch end
                for i, ch in ipairs(t) do
                    local c = col + i - 1
                    if ch ~= ' ' and ch ~= '\n' and grid[pos[2]] and c >= 1 and c <= 24 then grid[pos[2]][c] = ch end
                end
            end
        end
    end
    for r = 1, 10 do grid[r] = table.concat(grid[r]) end
    return table.concat(grid, '\n')
end

-- ---- camera for touch alignment -------------------------------------------------
-- Pose of the VR camera in the cockpit model's own axes (x right, y up, z back). Sent twice:
-- once taking Heading as grid heading, once as true heading, since DCS does not document which.
local ORIGIN = AIRCRAFT['A-10C_2'].origin -- of the aircraft flown
local ipd, lastPos, lastAt, camLogged
local function customIpd()
    local env = {}
    local f = loadfile(lfs.writedir() .. 'Config\\options.lua')
    if f then setfenv(f, env); pcall(f) end
    local vr = env.options and env.options.VR or {}
    return vr.custom_IPD_enable and tonumber(vr.custom_IPD) or 0
end
local function dot(a, b) return a.x * b.x + a.y * b.y + a.z * b.z end
local function cross(a, b) return { x = a.y * b.z - a.z * b.y, y = a.z * b.x - a.x * b.z, z = a.x * b.y - a.y * b.x } end
local function mix(a, s, b, t) return { x = a.x * s + b.x * t, y = a.y * s + b.y * t, z = a.z * s + b.z * t } end
function C.bodyAxes(h, p, b)
    local f = { x = math.cos(p) * math.cos(h), y = math.sin(p), z = math.cos(p) * math.sin(h) }
    local r0 = { x = -math.sin(h), y = 0, z = math.cos(h) }
    local u0 = cross(r0, f)
    return f, mix(u0, math.cos(b), r0, math.sin(b)), mix(r0, math.cos(b), u0, -math.sin(b))
end
function C.camera(cam, d, turn)
    local f, u, r = C.bodyAxes(d.Heading + turn, d.Pitch, d.Bank)
    local o = mix(cam.p, 1, d.Position, -1)
    return string.format('%.5f %.5f %.5f %.6f %.6f %.6f %.6f %.6f %.6f',
        dot(o, r) - ORIGIN[3], dot(o, u) - ORIGIN[2], -(dot(o, f) - ORIGIN[1]),
        dot(cam.x, r), dot(cam.x, u), -dot(cam.x, f), dot(cam.y, r), dot(cam.y, u), -dot(cam.y, f))
end
function C.cameraPacket(t)
    local cam, d = LoGetCameraPosition(), LoGetSelfData()
    if not cam or not d or not d.Position then return end
    local turn = 0
    pcall(function()
        local g = LoLoCoordinatesToGeoCoordinates(d.Position.x, d.Position.z)
        local a = LoGeoCoordinatesToLoCoordinates(g.longitude, g.latitude)
        local b = LoGeoCoordinatesToLoCoordinates(g.longitude, g.latitude + 0.01)
        turn = math.atan2(b.z - a.z, b.x - a.x)
    end)
    local speed = lastPos and t > lastAt and math.sqrt(dot(mix(d.Position, 1, lastPos, -1), mix(d.Position, 1, lastPos, -1))) / (t - lastAt) or 0
    lastPos, lastAt = { x = d.Position.x, y = d.Position.y, z = d.Position.z }, t
    ipd = ipd or customIpd()
    if not camLogged then
        camLogged = true
        L('camera: heading %.5f pitch %.5f bank %.5f, grid convergence %.5f, custom IPD %s', d.Heading, d.Pitch, d.Bank, turn, tostring(ipd))
        L('camera as grid heading: %s', C.camera(cam, d, 0)); L('camera as true heading: %s', C.camera(cam, d, turn))
    end
    local okAgl, agl = pcall(function() return LoGetAltitudeAboveGroundLevel() end) -- only for the performance probe
    return string.format('CM1\t%s %s %.2f %.1f %.0f %.2f', C.camera(cam, d, 0), C.camera(cam, d, turn), speed, ipd,
        okAgl and tonumber(agl) or -1, cam.x.y or 0)
end

-- ---- link ---------------------------------------------------------------------
local out, inp, now = nil, nil, 0
local touchUntil, nextCam = -1, 0
local viewUntil, nextTick, nextSend, last, plane = -1, 0, 0, nil, nil
local held, lastId, checked = nil, nil, {}

function C.start()
    if out then return end
    out = socket.udp(); out:settimeout(0); out:setpeername('127.0.0.1', 47811)
    inp = socket.udp(); inp:settimeout(0)
    local bound, err = inp:setsockname('127.0.0.1', 47813)
    if not bound then L('cannot bind port 47813: %s', tostring(err)) end
    L('CDU link started')
end

local function set(cmd, v)
    local good, err = pcall(function() GetDevice(DEVICE):performClickableAction(cmd, v) end)
    if not good then L('key command %d failed: %s', cmd, tostring(err)) end
end
local function release()
    if not held then return end
    if not checked[held.cmd] then -- log once per key whether the cockpit key really moved
        checked[held.cmd] = true
        local good, v = pcall(function() return GetDevice(0):get_argument_value(held.arg) end)
        L('key command %d: cockpit key %s', held.cmd, good and (math.abs(v) > 0.05 and 'moved' or 'did NOT move') or 'state unknown')
    end
    set(held.cmd, 0)
    held = nil
end

-- ---- touch: buttons and switches from the aircraft's touch map, nothing else ----
for name, p in pairs(AIRCRAFT) do
    local f, err = loadfile(lfs.writedir() .. 'Scripts\\GazeRadio\\' .. p.map)
    if not f then L('no touch map for %s: %s', name, tostring(err)) end
    p.controls = f and f() or {}
end
local map = {}
local active, done, checks = {}, {}, {}
local function argOf(c)
    local good, v = pcall(function() return GetDevice(0):get_argument_value(c.arg) end)
    return good and v or nil
end
local function act(c, cmd, v)
    local good, err = pcall(function() GetDevice(c.dev):performClickableAction(cmd, v) end)
    if not good then L('touch command %d on device %d failed: %s', cmd, c.dev, tostring(err)) end
end
local function goTo(t, i)
    local c = t.c
    i = math.max(1, math.min(#c.pos, i))
    if i == t.i then return end
    local from, to = c.pos[t.i], c.pos[i]
    if from[3] then act(c, from[3], 0) end            -- let the spring go first
    if to[1] ~= 0 or not from[3] then act(c, to[2], to[1]) end
    t.i = i
    checks[#checks + 1] = { at = now + 0.4, name = t.name, arg = c, want = to[1] }
end
local function finish(id)
    local t = active[id]
    if not t then return end
    active[id], done[id] = nil, true
    if t.c.knob then
        if t.pulled then act(t.c, t.c.pull, 0) end
        checks[#checks + 1] = { at = now + 0.4, name = t.name, arg = t.c, want = not t.c.rel and t.v or nil, was = t.was, turn = t.turn }
    elseif t.c.toggle then
        checks[#checks + 1] = { at = now + 0.4, name = t.name, arg = t.c, want = t.want }
    elseif not t.c.pos then
        act(t.c, t.c.stop, 0)
        L('touch push %s: cockpit button %s', t.name, t.moved and 'moved' or 'did NOT move')
    elseif t.c.pos[t.i][3] then
        for i, p in ipairs(t.c.pos) do if p[1] == 0 then goTo(t, i) break end end
    end
end
local function finishAll() for _, id in ipairs((function() local k = {} for id in pairs(active) do k[#k + 1] = id end return k end)()) do finish(id) end end
local function touchPush(id, name, down)
    local t = active[id]
    if t then
        t.seen = now
        if not down then t.up = true end
    elseif down and not done[id] and map[name] and map[name].cmd and not map[name].knob then
        local c = map[name]
        local want = c.value
        if c.toggle then                              -- stays in or comes out: the opposite of where it is
            local v = argOf(c)
            if not v then return end
            if math.abs(v) > math.abs(want) / 2 then want = 0 end
        end
        active[id] = { c = c, name = name, at = now, seen = now, want = want }
        act(c, c.cmd, want)
    end
end
local function touchSwitch(id, name, steps, held)
    local t = active[id]
    if not t and held and not done[id] and map[name] and map[name].pos then
        local c, v = map[name], argOf(map[name])
        if not v then return end
        t = { c = c, name = name, at = now, i = 1 }
        for i, p in ipairs(c.pos) do if math.abs(p[1] - v) < math.abs(c.pos[t.i][1] - v) then t.i = i end end
        t.steps = 0
        active[id] = t
    end
    if not t then return end
    t.seen = now
    local by = steps - t.steps                        -- counted from the last one, so turning back past an end works at once
    t.steps = steps
    if by ~= 0 then goTo(t, t.i + by) end
    if not held then finish(id) end
end
local function touchTurn(id, name, turn, held, pulled)
    local t = active[id]
    if not t and held and not done[id] and map[name] and map[name].knob then
        local c, v = map[name], argOf(map[name])
        if not v then return end
        t = { c = c, name = name, at = now, turn = 0, v = v, was = v }
        active[id] = t
    end
    if not t then return end
    t.seen = now
    local c = t.c
    if c.pull and pulled ~= (t.pulled or false) then t.pulled = pulled; act(c, c.pull, pulled and 1 or 0) end
    local by = math.max(-1800, math.min(1800, turn - t.turn)) / 10 * c.per
    t.turn = turn
    if c.click then                                   -- one command per click, one at a time; the rest follows with the next messages
        t.clicks = t.clicks or 0
        local step = turn / 10 > (t.clicks + 0.7) * c.click and 1 or turn / 10 < (t.clicks - 0.7) * c.click and -1 or 0
        if step ~= 0 then t.clicks = t.clicks + step; act(c, c.cmd, step) end
    elseif by ~= 0 then
        local v = c.rel and by or math.max(c.lo, math.min(c.hi, t.v + by))
        v = math.floor(v * 1e5 + 0.5) / 1e5
        if c.rel or v ~= t.v then act(c, c.cmd, v) end
        t.v = v
    end
    if not held then finish(id) end
end
local function touchTick()
    for _, id in ipairs((function() local k = {} for id in pairs(active) do k[#k + 1] = id end return k end)()) do
        local t = active[id]
        if t.c.cmd and not t.c.knob and not t.moved then local v = argOf(t.c); t.moved = v and math.abs(v) > 0.05 end
        if (t.up and now - t.at >= MIN_HOLD) or now - t.seen > HELD_TIMEOUT then finish(id) end
    end
    for i = #checks, 1, -1 do
        local k = checks[i]
        if now >= k.at then
            table.remove(checks, i)
            local v = argOf(k.arg)
            local shows = v and string.format('%.2f', v) or 'unknown'
            if k.turn then L('touch knob %s: turned %.0f deg, was %.2f, wanted %s, cockpit shows %s', k.name, k.turn / 10, k.was, k.want and string.format('%.2f', k.want) or 'a relative turn', shows)
            else L('touch switch %s: wanted %.2f, cockpit shows %s', k.name, k.want, shows) end
        end
    end
end

local function receive(inCockpit, hasCdu)
    for _ = 1, 64 do
        local m = inp:receive()
        if not m then break end
        local view = m:match('^CV1 (%d)')
        if view then viewUntil = view == '1' and now + 1 or -1 end
        local touch = m:match('^CT1 (%d)')
        if touch then touchUntil = touch == '1' and now + 1 or -1 end
        if inCockpit then
            local tid, name, d = m:match('^TP1 (%d+) (%S+) ([01])$')
            if tid then touchPush(tid, name, d == '1') end
            local sid, sname, n, h = m:match('^TS1 (%d+) (%S+) (%-?%d+) ([01])$')
            if sid then touchSwitch(sid, sname, tonumber(n), h == '1') end
            local rid, rname, turn, rh, p = m:match('^TR1 (%d+) (%S+) (%-?%d+) ([01]) ([01])$')
            if rid then touchTurn(rid, rname, tonumber(turn), rh == '1', p == '1') end
        end
        local id, cmd, v, arg, down = m:match('^CP1 (%d+) (%d+) (%-?%d+) (%d+) (%d)')
        cmd = tonumber(cmd)
        if cmd and hasCdu and cmd >= 3001 and cmd <= 3067 then
            if down == '1' and held and held.id == id then held.seen = now
            elseif down == '1' and id ~= lastId then
                release()
                lastId = id
                held = { id = id, cmd = cmd, arg = tonumber(arg), at = now, seen = now }
                set(cmd, tonumber(v))
            elseif down == '0' and held and held.id == id then held.up = true end
        end
    end
    if inCockpit then touchTick() end
    -- a very quick tap still has to last long enough for the CDU to notice it
    if held and ((held.up and now - held.at >= MIN_HOLD) or now - held.seen > HELD_TIMEOUT) then release() end
end

function C.frame()
    if not out then return end
    now = socket.gettime()
    if now >= nextTick then
        nextTick = now + 1
        local d = LoGetSelfData()
        local p = d and AIRCRAFT[d.Name] or nil
        if p ~= plane then                            -- another cockpit: nothing carries over
            held = nil; active, checks = {}, {}
            plane, map, lastPos, camLogged = p, p and p.controls or {}, nil, nil
            if p then ORIGIN = p.origin; L('in the %s', d.Name) end
        end
        if not (p and p.cdu) or viewUntil < now then out:send('CD1\t' .. (p and p.id or 0)) end
    end
    receive(plane ~= nil, plane ~= nil and plane.cdu)
    if plane and touchUntil >= now and now >= nextCam then
        nextCam = now + 0.05
        local p = C.cameraPacket(now)
        if p then out:send(p) end
    end
    if plane and plane.cdu and viewUntil >= now and now >= nextSend then
        nextSend = now + 0.1
        local s = C.screen(list_indication(INDICATOR) or '')
        if s ~= last or now - (C.sent or 0) > 0.5 then
            last, C.sent = s, now
            out:send('CD1\t1\n' .. s)
        end
    end
end

function C.stop()
    if not out then return end
    pcall(release); pcall(finishAll)
    active, done, checks = {}, {}, {}
    out:send('CD1\t0'); out:close(); inp:close()
    out, inp, viewUntil, plane, last = nil, nil, -1, nil, nil
    touchUntil, camLogged, ipd, lastPos = -1, nil, nil, nil
end

-- Chain onto whatever export callbacks are already there.
function C.install()
    local start, frame, stop = LuaExportStart, LuaExportAfterNextFrame, LuaExportStop
    local dead = false
    local function guard(f)
        if dead then return end
        local good, err = pcall(f)
        if not good then dead = true; L('stopped after an error: %s', tostring(err)); pcall(C.stop) end
    end
    LuaExportStart = function() if start then start() end; dead = false; guard(C.start) end
    LuaExportAfterNextFrame = function() if frame then frame() end; guard(function() C.start(); C.frame() end) end
    LuaExportStop = function() guard(C.stop); if stop then stop() end end
end
return C
