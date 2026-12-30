-- GazeRadio bridge: publishes the DCS radio menu to the VR radial and applies
-- the highlight it sends back. Works in whichever Lua state owns the panel.
-- Out (127.0.0.1:47811): GR1 \t seq \t rev \t open \t caption \n  idx \t rrggbb \t text \n ...
-- In  (127.0.0.1:47812): GH1 <rev> <idx>  highlight (0 = none), also the heartbeat
--                        GS1 <rev> <idx>  select (mouse click, optional)
local M = { VERSION = '0.1' }

local OUT_PORT, IN_PORT = 47811, 47812
local ALIVE_S, RESEND_S, PUMP_S = 0.5, 0.2, 0.03

local pcall, pairs, tostring, tonumber, type = pcall, pairs, tostring, tonumber, type
local string, table = string, table
local require, package, log, timer = require, package, log, timer
local io, os, lfs = io, os, lfs -- captured now: DCS may remove these globals later

local function L(msg)
    pcall(function() log.write('GazeRadio', log.INFO, msg) end)
    -- the panel's Lua state may have no log library, so keep our own file too
    pcall(function()
        local f = io.open(lfs.writedir() .. [[Logs\GazeRadio-bridge.log]], 'a')
        f:write(os.date('%Y-%m-%d %H:%M:%S '), msg, '\n')
        f:close()
    end)
end
M.log = L

local function loadSocket()
    local ok, s = pcall(require, 'socket')
    if ok and type(s) == 'table' then return s end
    package.path  = package.path  .. ';.\\LuaSocket\\?.lua'
    package.cpath = package.cpath .. ';.\\bin\\lua-?.dll;.\\bin-mt\\lua-?.dll'
    ok, s = pcall(require, 'socket')
    if ok and type(s) == 'table' then return s end
    return nil, tostring(s)
end

local function clean(s)
    return (tostring(s or ''):gsub('[%c]+', ' '))
end

function M.attach(panel, opts)
    opts = opts or {}
    local prev = rawget(panel, '__gazeRadio')
    if prev then return prev end

    local socket, err = loadSocket()
    if not socket then L('no socket library: ' .. tostring(err)); return nil end
    local clock = opts.clock or socket.gettime

    -- the engine can reload the panel module; free the port held by the old copy
    local old = rawget(_G, '__gazeRadioCurrent')
    if old then pcall(old.close) end

    local B = { rev = 0, seq = 0, key = nil, want = 0, lastRx = -1e9, lastTx = -1e9,
                open = false, gen = 0, lastErr = nil }
    local out = socket.udp()
    out:settimeout(0)
    out:setpeername('127.0.0.1', OUT_PORT)
    local inp = socket.udp()
    inp:settimeout(0)
    local bound, berr = inp:setsockname('127.0.0.1', IN_PORT)
    if not bound then
        L('cannot bind port ' .. IN_PORT .. ': ' .. tostring(berr)); out:close(); inp:close()
        return nil
    end

    local function current()
        local it = panel.curDialogIt
        return it and it.element_
    end

    local function snapshot()
        if not panel.isVisible() then return nil end
        local cur = current()
        if not cur or not cur.commandMenu then return nil end
        local caption = clean(cur.menuCaption:getText())
        local rows, key = {}, { caption }
        for k = 1, 12 do
            local w = cur.commandMenu:getItem(k)
            local text = w and clean(w:getText()) or ''
            if text ~= '' then
                text = text:gsub('^F%d+%.%s*', '')
                local color = 0xffffff
                local item = cur.menu and cur.menu.items and cur.menu.items[k]
                if item and k <= 10 then
                    local ok, c = pcall(cur.getItemColor, cur, item)
                    if ok and type(c) == 'number' then color = c end
                end
                rows[#rows + 1] = string.format('%d\t%06x\t%s', k, color, text)
                key[#key + 1] = k .. text
            end
        end
        return caption, table.concat(rows, '\n'), table.concat(key, '\n')
    end

    local function send(open, caption, rows)
        B.seq = B.seq + 1
        out:send(string.format('GR1\t%d\t%d\t%d\t%s\n%s', B.seq, B.rev, open and 1 or 0,
            caption or '', rows or ''))
        B.lastTx = clock()
    end

    local function publish(force)
        local caption, rows, key = snapshot()
        if not caption then
            if B.open or force then
                B.open, B.key, B.want = false, nil, 0
                send(false)
            end
            return
        end
        if key ~= B.key or not B.open then
            B.key, B.open, B.want = key, true, 0
            B.rev = B.rev + 1
            send(true, caption, rows)
        elseif force or clock() - B.lastTx > RESEND_S then
            send(true, caption, rows)
        end
    end

    local function select(idx)
        -- selectMouseMenuItem is the engine's own click path; fall back to the F-key path
        local f = panel.selectMouseMenuItem or panel.selectMenuItem
        f(idx)
    end

    local function drain()
        local clicked
        for _ = 1, 64 do
            local msg = inp:receive()
            if not msg then break end
            local kind, rev, idx = msg:match('^(G[HS]1) (%d+) (%d+)')
            rev, idx = tonumber(rev), tonumber(idx)
            if kind then
                B.lastRx = clock()
                if rev == B.rev and B.open and idx <= 12 then
                    -- an empty slot counts as "nothing looked at"
                    local cur = current()
                    if not (cur and cur.menuItemCommands and cur.menuItemCommands[idx]) then idx = 0 end
                    if kind == 'GH1' then B.want = idx else clicked = idx end
                end
            end
        end
        return clicked
    end

    local function applyHighlight()
        local cur = current()
        if B.want > 0 and cur and cur.menuItemCommands and cur.menuItemCommands[B.want]
            and cur.current_item_key ~= B.want then
            cur:setCurrentItemKey(B.want)
        end
    end

    local function guarded(f, ...)
        local ok, e = pcall(f, ...)
        if not ok and tostring(e) ~= B.lastErr then
            B.lastErr = tostring(e)
            L('error: ' .. B.lastErr)
        end
        return ok
    end

    function B.alive() return clock() - B.lastRx < ALIVE_S end

    function B.tick()
        guarded(function()
            publish(false)
            local clicked = drain()
            if not B.open then return end
            applyHighlight()
            if clicked and clicked > 0 then select(clicked); publish(false) end
        end)
        return B.open
    end

    -- In the state that owns the panel there is no frame callback, so run off its
    -- timer while the menu is open. Older pumps stop when a newer one starts.
    local function startPump()
        if opts.external or not (timer and timer.scheduleFunction) then return end
        B.gen = B.gen + 1
        local gen = B.gen
        timer.scheduleFunction(function()
            if gen ~= B.gen or not B.tick() then return nil end
            return timer.getTime() + PUMP_S
        end, nil, timer.getTime() + PUMP_S)
    end

    -- Entry points the engine calls by name: publish right away after each.
    for _, name in pairs({ 'setShowMenu', 'selectMenuItem', 'toPrevMenu', 'toNextMenuItem',
        'toPrevMenuItem', 'switchToMainMenu', 'switchToNextDialog', 'updateSelfMenu' }) do
        local orig = panel[name]
        if type(orig) == 'function' then
            panel[name] = function(...)
                local was = B.open
                local r = orig(...)
                guarded(publish, false)
                if B.open and not was then guarded(startPump) end
                return r
            end
        end
    end

    -- Select must follow the gaze. With the radial live and nothing looked at, do
    -- nothing: the stock highlight would otherwise send item F1.
    local origSelect = panel.selectCurrentMenuItem
    panel.selectCurrentMenuItem = function(...)
        guarded(publish, false)
        guarded(drain)
        if B.open and B.alive() then
            if B.want == 0 then return end
            guarded(applyHighlight)
        end
        local r = origSelect(...)
        guarded(publish, false)
        return r
    end

    function B.close() out:close(); inp:close() end

    rawset(panel, '__gazeRadio', B)
    rawset(_G, '__gazeRadioCurrent', B)
    L('attached, version ' .. M.VERSION)
    return B
end

return M
