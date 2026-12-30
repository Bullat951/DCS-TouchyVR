-- luae cdu_test.lua <saved games with Scripts/GazeRadio and Scripts/Export.lua> <probe export log> <dcs root>
local sg, probe = arg[1], arg[2]
local dcs = arg[3]; package.path = dcs .. '/LuaSocket/?.lua'; package.cpath = dcs .. '/bin/lua-?.dll'
lfs = { writedir = function() return sg .. '\\' end }; package.loaded.lfs = lfs
local n = 0
local function check(name, c, extra) n = n + 1; if not c then print('FAIL ' .. name, extra or ''); os.exit(1) end; print('ok   ' .. name) end
local C = dofile(sg .. '/Scripts/GazeRadio/cdu.lua')
-- every page recorded in the real flight must resolve
local f = io.open(probe, 'rb'); local all = f:read('*a'):gsub('\r\n', '\n'); f:close() -- binary: char 26 ends a text file
local pages, seen, bad = 0, {}, 0
for body in all:gmatch('CDU page changed\n(.-)\n\n==') do
    body = body:match('^(.-)\nt=%d') or body -- the probe's one-off dump of other displays
    pages = pages + 1
    for _, g in ipairs(C.parse(body)) do if #g > 0 and not C.pageFor(g) then bad = bad + 1 end end
    local title = body:match('PageName%w+\n([^\n]+)')
    if title and not seen[title] then seen[title] = true; print('---- ' .. title); print((C.screen(body):gsub('([^\n]+)', '|%1|'))) end
end
check('recorded CDU pages all resolve (' .. pages .. ')', pages > 50 and bad == 0, bad)
-- each page's always-visible fields must resolve to the same positions
local L, wrong = dofile(sg .. '/Scripts/GazeRadio/cdu_layout.lua'), {}
local count = 0
for page, fields in pairs(L) do
    local g, first = {}, {}
    for _, x in ipairs(fields) do if x[5] then g[#g + 1] = { x[1], 'X' } end; first[x[1]] = first[x[1]] or x end
    if #g > 0 then
        count = count + 1
        local p = C.pageFor(g)
        for _, e in ipairs(g) do
            local a, b = p and p.pos[e[1]], first[e[1]]
            if not a or a[1] ~= b[2] or a[2] ~= b[3] then wrong[page] = p and p.name or 'none' end
        end
    end
end
for k, v in pairs(wrong) do print('  ambiguous: ' .. k .. ' -> ' .. v) end
check('page layouts are unambiguous (' .. count .. ')', next(wrong) == nil)

-- camera pose in the cockpit frame, for any aircraft attitude
do
    local d = { Heading = 1.2, Pitch = 0.1, Bank = -0.2, Position = { x = -250000, y = 40, z = 610000 } }
    local f, u, r = C.bodyAxes(1.25, 0.1, -0.2)
    local function at(a, b, c) return { x = d.Position.x + f.x*a + u.x*b + r.x*c, y = d.Position.y + f.y*a + u.y*b + r.y*c, z = d.Position.z + f.z*a + u.z*b + r.z*c } end
    local s = C.camera({ p = at(4.35, 1.382, 0.02), x = f, y = u, z = r }, d, 0.05)
    local want, i, good = { 0.02, 0.1, -0.05, 0, 0, -1, 0, 1, 0 }, 0, true
    for v in s:gmatch('%S+') do i = i + 1; good = good and math.abs(tonumber(v) - want[i]) < 1e-4 end
    check('camera pose in the cockpit frame', good and i == 9, s)
end

local socket = require('socket')
local rx = socket.udp(); rx:setsockname('127.0.0.1', 47811); rx:settimeout(0.05)
local tx = socket.udp(); tx:setpeername('127.0.0.1', 47813)
local t, unit, calls, argv, before = 100, 'A-10C_2', {}, 0, 0
socket.gettime = function() return t end
LoGetSelfData = function() return { Name = unit } end
list_indication = function(i) assert(i == 3); return all:match('CDU page changed\n(.-)\n\n==') end
GetDevice = function(d) return { performClickableAction = function(_, c, v) calls[#calls + 1] = d .. ':' .. c .. '=' .. v; argv = v end, get_argument_value = function() return argv end } end
LuaExportAfterNextFrame = function() before = before + 1 end
for line in io.lines(sg .. '/Scripts/Export.lua') do if line:find('GazeRadioCDU', 1, true) then assert(loadstring(line))() end end
local function run(s) for _ = 1, math.floor(s / 0.02 + 0.5) do t = t + 0.02; LuaExportAfterNextFrame() end end
local function got() local l, m = nil, rx:receive(); while m do l = m; m = rx:receive() end; return l end
LuaExportStart(); run(0.1)
check('announces the A-10C II, no text while closed', got() == 'CD1\t1')
tx:send('CV1 1'); run(0.2); local m = got()
check('sends 10 rows when open', m and select(2, m:gsub('\n', '')) == 10 and m:find('N41', 1, true), m)
tx:send('CP1 1 3009 1 418 1'); tx:send('CP1 1 3009 1 418 0'); run(0.02)
check('press reaches the CDU', calls[1] == '9:3009=1' and #calls == 1, table.concat(calls, ' '))
run(0.1); check('quick tap is held briefly, then released', calls[2] == '9:3009=0' and #calls == 2)
tx:send('CP1 1 3009 1 418 1'); run(0.1); check('repeated old press ignored', #calls == 2)
tx:send('CP1 2 3067 -1 472 1'); run(0.3); check('held key stays down', calls[3] == '9:3067=-1' and #calls == 3)
run(0.4); check('released by itself if the panel goes silent', calls[4] == '9:3067=0' and #calls == 4)
tx:send('CP1 3 9999 1 1 1'); run(0.1); check('commands outside the CDU refused', #calls == 4)
do
    local cams = 0
    LoGetCameraPosition = function() return { p = { x = 4.3, y = 1.382, z = 0 }, x = { x = 1, y = 0, z = 0 }, y = { x = 0, y = 1, z = 0 }, z = { x = 0, y = 0, z = 1 } } end
    LoGetSelfData = function() return { Name = unit, Heading = 0, Pitch = 0, Bank = 0, Position = { x = 0, y = 0, z = 0 } } end
    LoLoCoordinatesToGeoCoordinates = function() return { latitude = 41, longitude = 41 } end
    LoGeoCoordinatesToLoCoordinates = function(_, lat) return { x = lat * 1e5, y = 0, z = 0 } end
    got(); run(0.5); local m = rx:receive(); check('no camera data unless asked', not (m and m:find('^CM1')))
    tx:send('CT1 1'); run(0.5); m = rx:receive()
    while m do if m:find('^CM1\t') then cams = cams + 1; local k = select(2, m:gsub('[%d%.]+', '')); assert(k == 23, m) end m = rx:receive() end
    check('camera data 20 times a second', cams >= 8 and cams <= 11, cams)
    run(1); got()
end
do -- touch
    local map = dofile(sg .. '/Scripts/GazeRadio/touch_map.lua')
    local keepCalls, keepDevice, args, argOf = calls, GetDevice, {}, {}
    for _, c in pairs(map) do
        if c.cmd then argOf[c.dev .. ':' .. c.cmd] = c.arg; argOf[c.dev .. ':' .. (c.stop or c.cmd)] = c.arg end
        for _, p in ipairs(c.pos or {}) do argOf[c.dev .. ':' .. p[2]] = c.arg end
    end
    calls = {}
    GetDevice = function(d) return { performClickableAction = function(_, c, v) calls[#calls + 1] = d .. ':' .. c .. '=' .. v; args[argOf[d .. ':' .. c] or -1] = v end,
        get_argument_value = function(_, a) return args[a] or 0 end } end
    local function made(want) local s = table.concat(calls, ' '); calls = {}; return s == want, s end
    local locked = true
    for _, k in ipairs({ 'PTR-FIRE-LENG-PULL', 'PTR-FIRE-APU-PULL', 'PTR-FIRE-RENG-PULL', 'PTR-FIRE-EXTING-DISCH', 'PTR-EXT-STORES-JETT', 'PNT-TMB-CMSP-JTSN', 'PTR-CNP-JETTARM', 'PTR-CNP-JETT-BTN',
        'PTR-CANOPY-OPEN', 'PTR-ARM-DWNC-L', 'PTR-BTN-ARM-DWNC-L', 'PTR-DOWNLOCK-OVERRIDE', 'NO-SUCH-THING' }) do
        locked = locked and not map[k]; tx:send('TP1 9' .. #k .. ' ' .. k .. ' 1'); tx:send('TS1 8' .. #k .. ' ' .. k .. ' 1 1')
    end
    run(0.7); check('locked and unknown controls refused', locked and made(''))
    tx:send('TP1 1 PNT-BTN-UFC-5 1'); run(0.1); tx:send('TP1 1 PNT-BTN-UFC-5 1'); run(0.1); tx:send('TP1 1 PNT-BTN-UFC-5 0'); run(0.1)
    local u = map['PNT-BTN-UFC-5']; check('touch push and release', made(('%d:%d=1 %d:%d=0'):format(u.dev, u.cmd, u.dev, u.stop)))
    tx:send('TP1 1 PNT-BTN-UFC-5 1'); run(0.1); check('old push ignored', made(''))
    tx:send('TP1 2 PNT-MFD-L-BRT-DN 1'); run(0.1); tx:send('TP1 2 PNT-MFD-L-BRT-DN 0'); run(0.1); check('rocker uses its own stop command', made('2:3028=-1 2:3029=0'))
    tx:send('TP1 3 PNT-BTN-UFC-5 1'); run(1); check('push lets go when the layer goes silent', made(('%d:%d=1 %d:%d=0'):format(u.dev, u.cmd, u.dev, u.stop)))
    tx:send('TS1 4 PNT-TMB-AHCP-MARM 0 1'); run(0.1); check('taking a switch moves nothing', made(''))
    tx:send('TS1 4 PNT-TMB-AHCP-MARM 1 1'); run(0.1); check('one step up', made('7:3001=0.1'))
    tx:send('TS1 4 PNT-TMB-AHCP-MARM 4 1'); run(0.1); check('stops at the end', made('7:3001=0.2'))
    tx:send('TS1 4 PNT-TMB-AHCP-MARM 4 0'); run(0.1); check('stays where it was put', made(''))
    tx:send('TS1 5 PNT-TMB-AHCP-MARM -1 1'); tx:send('TS1 5 PNT-TMB-AHCP-MARM -1 0'); run(0.1); check('starts from where the cockpit has it', made('7:3001=0.1'))
    args[360] = -1
    tx:send('TS1 6 PNT-TMB-CMSP-MWS 1 1'); run(0.1); check('MWS off to on', made('4:3010=0'))
    tx:send('TS1 6 PNT-TMB-CMSP-MWS 2 1'); run(0.1); check('then to the sprung test position', made('4:3011=1'))
    tx:send('TS1 6 PNT-TMB-CMSP-MWS 2 0'); run(0.1); check('springs back when let go', made('4:3011=0'))
    tx:send('TS1 7 PTR-EPP-INVERTER -1 1'); run(1); check('inverter test springs back if the link dies', made('1:3055=-1 1:3055=0'))
    tx:send('TS1 8 PTR-ANTI-SKID 1 1'); tx:send('TS1 8 PTR-ANTI-SKID 1 0'); run(0.1); tx:send('TS1 9 PTR-ANTI-SKID -1 1'); tx:send('TS1 9 PTR-ANTI-SKID -1 0'); run(0.1)
    check('anti skid on and off', made('38:3028=1 38:3029=0'))
    tx:send('TS1 10 PNT-BTN-UFC-5 1 1'); tx:send('TP1 11 PNT-TMB-AHCP-MARM 1'); run(0.1); check('push and flip are not mixed up', made(''))
    args[367] = 0.5 -- knobs: brightness 0.15..0.85, 360 degrees = 1
    tx:send('TR1 20 PNT-LEV-RWR-BRT 0 1 0'); run(0.1); check('taking a knob turns nothing', made(''))
    tx:send('TR1 20 PNT-LEV-RWR-BRT 360 1 0'); run(0.1); check('36 degrees is a tenth of a turn', made('5:3006=0.6'))
    tx:send('TR1 20 PNT-LEV-RWR-BRT 1800 1 0'); run(0.1); check('stops at the end', made('5:3006=0.85'))
    tx:send('TR1 20 PNT-LEV-RWR-BRT 2160 1 0'); run(0.1); check('no more past it', made(''))
    tx:send('TR1 20 PNT-LEV-RWR-BRT 1800 1 0'); tx:send('TR1 20 PNT-LEV-RWR-BRT 1800 0 0'); run(0.1); check('turning back works at once', made('5:3006=0.75'))
    tx:send('TR1 20 PNT-LEV-RWR-BRT 0 1 0'); run(0.1); check('old turn ignored', made(''))
    tx:send('TR1 21 PNT-LVR-HSI-HDG 360 1 0'); run(0.05); tx:send('TR1 21 PNT-LVR-HSI-HDG 540 1 0'); run(0.05); tx:send('TR1 21 PNT-LVR-HSI-HDG 180 0 0'); run(0.1)
    check('heading knob gets the change each time', made('45:3001=0.1 45:3001=0.05 45:3001=-0.1'))
    args[22] = 0; tx:send('TR1 22 PNT-LVR-ADI-KNOB -180 1 0'); run(1); check('ADI trim has its own scale', made('47:3001=-0.1'))
    args[66] = 0; tx:send('TR1 23 PNT-LVR-SAI-CAGE 0 1 1'); run(0.1); tx:send('TR1 23 PNT-LVR-SAI-CAGE 360 1 1'); run(0.1); check('standby attitude: pull and turn', made('48:3002=1 48:3003=0.2'))
    run(1); check('knob goes back in if the link dies', made('48:3002=0'))
    args[364] = 0.1; tx:send('TS1 24 PNT-LEV-CMSP-MODE 2 1'); run(0.1); check('selector moves two positions', made('4:3018=0.3'))
    tx:send('TS1 24 PNT-LEV-CMSP-MODE 6 1'); run(0.1); tx:send('TS1 24 PNT-LEV-CMSP-MODE 5 0'); run(0.1); check('and comes straight back from the end', made('4:3018=0.4 4:3018=0.3'))
    args[60] = 0; tx:send('TS1 25 PNT-ALT-LEVR-R 1 1'); run(0.1); tx:send('TS1 25 PNT-ALT-LEVR-R 1 0'); run(0.1); check('ELECT/PNEU springs back', made('62:3001=1 62:3001=0'))
    tx:send('TP1 26 PNT-LVR-HSI-HDG 1'); tx:send('TS1 27 PNT-LVR-HSI-HDG 1 1'); tx:send('TR1 28 PNT-BTN-UFC-5 90 1 0'); tx:send('TR1 29 PNT-TMB-AHCP-MARM 90 1 0'); run(0.1); check('knobs only turn, others never do', made(''))
    unit = 'Su-27'; run(1.1); tx:send('TP1 12 PNT-BTN-UFC-5 1'); tx:send('TS1 13 PNT-TMB-AHCP-MARM 1 1'); run(0.1); check('no touch in another aircraft', made(''))
    unit = 'A-10C_2'; run(1.1); calls, GetDevice = keepCalls, keepDevice; got()
end
do -- the Hornet: its own map and cockpit origin, no CDU
    local map, a10 = dofile(sg .. '/Scripts/GazeRadio/touch_map_f18.lua'), dofile(sg .. '/Scripts/GazeRadio/touch_map.lua')
    local keepCalls, keepDevice, args, argOf = calls, GetDevice, {}, {}
    for _, c in pairs(map) do
        if c.cmd then argOf[c.dev .. ':' .. c.cmd] = c.arg end
        for _, p in ipairs(c.pos or {}) do argOf[c.dev .. ':' .. p[2]] = c.arg end
    end
    calls = {}
    GetDevice = function(d) return { performClickableAction = function(_, c, v) calls[#calls + 1] = d .. ':' .. c .. '=' .. v; args[argOf[d .. ':' .. c] or -1] = v end,
        get_argument_value = function(_, a) return args[a] or 0 end } end
    local function made(want) local s = table.concat(calls, ' '); calls = {}; return s == want, s end
    unit = 'FA-18C_hornet'; tx:send('CV1 1'); run(1.1); check('announces the Hornet, sends no CDU text', got() == 'CD1\t2')
    tx:send('CP1 40 3009 1 418 1'); run(0.1); tx:send('CP1 40 3009 1 418 0'); run(0.1); check('no CDU presses in the Hornet', made(''))
    LoGetCameraPosition = function() return { p = { x = 3.583, y = 1.256, z = 0.02 }, x = { x = 1, y = 0, z = 0 }, y = { x = 0, y = 1, z = 0 }, z = { x = 0, y = 0, z = 1 } } end
    tx:send('CT1 1'); run(0.2); local m, cam = rx:receive(), nil; while m do cam = m:match('^CM1\t(%S+ %S+ %S+)') or cam; m = rx:receive() end
    local x, y, z = (cam or '9 9 9'):match('(%S+) (%S+) (%S+)')
    check('camera is measured from the Hornet cockpit', math.abs(x - 0.02) < 1e-4 and math.abs(y - 0.1) < 1e-4 and math.abs(z + 0.05) < 1e-4, cam)
    local shared = 0; for k in pairs(map) do if a10[k] then shared = shared + 1 end end; check('the two maps share no names', shared == 0)
    for i, k in ipairs({ 'pnt_11', 'pnt_27', 'pnt_30', 'pnt_46', 'pnt_50', 'pnt_153', 'pnt_155', 'pnt_157', 'pnt_159', 'pnt_161', 'pnt_235', 'pnt_236', 'pnt_258', 'pnt_515', 'pnt_42', 'pnt_43', 'pnt_229',
        'pnt_138', 'pnt_139', 'pnt_240', 'pnt_295', 'pnt_510', 'pnt_453', 'PNT-BTN-UFC-5' }) do
        if map[k] then check(k .. ' is locked', false) end
        tx:send('TP1 5' .. i .. ' ' .. k .. ' 1'); tx:send('TS1 6' .. i .. ' ' .. k .. ' 1 1'); tx:send('TR1 7' .. i .. ' ' .. k .. ' 900 1 1')
    end
    run(0.7); check('fire, jettison, ejection, canopy and A-10 controls refused', made(''))
    tx:send('TP1 100 pnt_115 1'); run(0.1); tx:send('TP1 100 pnt_115 0'); run(0.1); check('UFC 5', made('25:3023=1 25:3023=0'))
    tx:send('TS1 101 pnt_49 1 1'); tx:send('TS1 101 pnt_49 1 0'); run(0.1); check('master arm', made('23:3003=1'))
    args[226] = 1; tx:send('TS1 102 pnt_226 -1 1'); tx:send('TS1 102 pnt_226 -3 0'); run(0.1); check('gear down, never the emergency pull', made('5:3001=0'))
    tx:send('TS1 103 pnt_234 1 1'); run(0.05); tx:send('TS1 103 pnt_234 -1 0'); run(0.1); check('flaps', made('2:3007=1 2:3007=-1'))
    tx:send('TS1 104 pnt_312 1 1'); run(0.1); tx:send('TS1 104 pnt_312 1 0'); run(0.1); check('heading set springs back', made('35:3004=1 35:3004=0'))
    tx:send('TP1 105 pnt_277 1'); run(0.1); tx:send('TP1 105 pnt_277 0'); run(0.1); check('RWR power goes in and stays', made('53:3001=1'))
    tx:send('TP1 106 pnt_277 1'); run(0.1); tx:send('TP1 106 pnt_277 0'); run(0.1); check('and comes out again', made('53:3001=0'))
    tx:send('TR1 107 pnt_124 100 1 0'); run(0.1); check('channel knob: half a click does nothing', made(''))
    tx:send('TR1 107 pnt_124 200 1 0'); run(0.05); tx:send('TR1 107 pnt_124 200 1 0'); run(0.05); check('one click, once', made('25:3033=1'))
    for _ = 1, 4 do tx:send('TR1 107 pnt_124 600 1 0'); run(0.05) end; check('a quick turn catches up click by click', made('25:3033=1 25:3033=1'))
    for _ = 1, 2 do tx:send('TR1 107 pnt_124 420 1 0'); run(0.05) end; check('and back', made('25:3033=-1'))
    tx:send('TR1 107 pnt_124 420 1 1'); run(0.05); tx:send('TR1 107 pnt_124 420 0 0'); run(0.1); check('pulling it', made('25:3008=1 25:3008=0'))
    tx:send('TR1 108 pnt_136 3600 1 0'); run(0.05); tx:send('TR1 108 pnt_136 3600 1 0'); tx:send('TR1 108 pnt_136 3600 0 0'); run(0.1); check('HMD brightness', made('58:3001=0.5'))
    tx:send('TP1 109 pnt_115 1'); run(0.1); unit = 'A-10C_2'; run(1.1); calls = {}
    tx:send('TP1 110 pnt_115 1'); run(0.1); check('Hornet controls refused in the A-10C II', made(''))
    calls, GetDevice = keepCalls, keepDevice; got()
end
local id = 1000
for _, j in ipairs({ -- the F-16C and the JF-17: own map and origin; every control in the map works, nothing dangerous is in it
    { 'F-16C_50', 3, 'touch_map_f16.lua', { 3.259, 0.796 }, { 'PTR-LGCP-BTN-ESJETT-353', 'PTR-LGCP-TMB-GNDJETT-355', 'PTR-LPAN-CMDS-TMB-JTSN-371', 'PTR-CLCP-TMB-ALT-104', 'PTR-LGCP-BTN-DNLOCK-361',
        'PTR-LGCP-ALTGEAR-380', 'PTR-LGCP-BTN-RESET-381', 'PTR-SEAT-ARM-LOCK-785', 'PTR-LARMS-CNPOPN-600', 'PTR-LARMS-TMB-OPN-606', 'PTR-EPU-TMB-EPUTMB-528', 'pnt_115' } },
    { 'JF-17', 4, 'touch_map_jf17.lua', { 4.62, 0.670 }, { 'PNT_502', 'PNT_503', 'PNT_506', 'PNT_507', 'PNT_508', 'PNT_733', 'PNT_841', 'PNT_843', 'PNT_972', 'PNT_514', 'PNT_515', 'PNT_516', 'PNT_517', 'pnt_115' } } }) do
    local map, keepCalls, keepDevice, n = dofile(sg .. '/Scripts/GazeRadio/' .. j[3]), calls, GetDevice, 0
    calls = {}
    GetDevice = function(d) return { performClickableAction = function(_, c, v) calls[#calls + 1] = { d, c, v } end, get_argument_value = function() return 0 end } end
    LoGetCameraPosition = function() return { p = { x = j[4][1] + 0.05, y = j[4][2] + 0.1, z = 0.02 }, x = { x = 1, y = 0, z = 0 }, y = { x = 0, y = 1, z = 0 }, z = { x = 0, y = 0, z = 1 } } end
    unit = j[1]; got(); tx:send('CV1 1'); run(1.1); check('announces the ' .. j[1], got() == 'CD1\t' .. j[2])
    tx:send('CT1 1'); run(0.2); local m, cam = rx:receive(), nil; while m do cam = m:match('^CM1\t(%S+ %S+ %S+)') or cam; m = rx:receive() end
    local x, y, z = (cam or '9 9 9'):match('(%S+) (%S+) (%S+)')
    check('camera is measured from its cockpit', math.abs(x - 0.02) < 1e-4 and math.abs(y - 0.1) < 1e-4 and math.abs(z + 0.05) < 1e-4, cam)
    for _, k in ipairs(j[5]) do
        if map[k] then check(k .. ' is locked', false) end
        id = id + 3; tx:send('TP1 ' .. id .. ' ' .. k .. ' 1'); tx:send('TS1 ' .. id + 1 .. ' ' .. k .. ' 1 1'); tx:send('TR1 ' .. id + 2 .. ' ' .. k .. ' 900 1 1')
    end
    run(0.7); check('jettison, ejection, canopy and emergency controls refused', #calls == 0)
    for k, c in pairs(map) do
        local cmds = { [c.cmd or 0] = true, [c.pull or 0] = true }; for _, p in ipairs(c.pos or {}) do cmds[p[2]] = true end
        id = id + 1; calls = {}
        if c.knob then tx:send('TR1 ' .. id .. ' ' .. k .. ' 300 1 0'); run(0.05); tx:send('TR1 ' .. id .. ' ' .. k .. ' 600 1 0'); run(0.05); tx:send('TR1 ' .. id .. ' ' .. k .. ' 600 0 0')
        elseif c.pos then tx:send('TS1 ' .. id .. ' ' .. k .. ' 1 1'); run(0.05); tx:send('TS1 ' .. id .. ' ' .. k .. ' 1 0')
        else tx:send('TP1 ' .. id .. ' ' .. k .. ' 1'); run(0.1); tx:send('TP1 ' .. id .. ' ' .. k .. ' 0') end
        run(0.1); n = n + 1; if #calls == 0 then check(k .. ' does something', false) end
        for _, a in ipairs(calls) do if a[1] ~= c.dev or not cmds[a[2]] then check(k .. ' sends only its own command', false, a[1] .. ':' .. a[2]) end end
    end
    check(n .. ' controls each send their own command', n > 130)
    calls, GetDevice = keepCalls, keepDevice; got()
end
unit = 'Su-27'; run(1.1); got(); tx:send('CP1 4 3009 1 418 1'); run(0.1)
check('no presses in another aircraft', #calls == 4)
check('earlier export callback still runs', before > 50)
LuaExportStop(); check('says goodbye', got() == 'CD1\t0')
print(n .. ' checks passed')
