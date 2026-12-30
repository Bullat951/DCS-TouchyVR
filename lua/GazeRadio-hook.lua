-- GazeRadio hook: attaches the bridge if the radio panel is reachable from the
-- hook state, and logs which case applies. Harmless if it is not.
local bridge, state, frame, reported = nil, nil, 0, false
local cb = {}

local function find()
    local p = package.loaded['RadioCommandDialogsPanel'] or rawget(_G, 'RadioCommandDialogsPanel')
    if type(p) == 'table' and type(p.setShowMenu) == 'function' then return p end
end

function cb.onSimulationStart() reported = false end

function cb.onSimulationFrame()
    frame = frame + 1
    if state and find() == state.panel then
        if frame % 2 == 0 then state.b.tick() end
        return
    end
    if frame % 300 ~= 0 then return end
    pcall(function()
        bridge = bridge or dofile(lfs.writedir() .. [[Scripts\GazeRadio\bridge.lua]])
        local p = find()
        if p then
            local b = bridge.attach(p, { external = true })
            state = b and { panel = p, b = b } or nil
        elseif not reported then
            reported = true
            bridge.log('PROBE: radio panel is NOT reachable from hooks; the panel patch is needed')
        end
    end)
end

DCS.setUserCallbacks(cb)
