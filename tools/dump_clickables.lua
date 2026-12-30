-- luae dump_clickables.lua <dcs root> <out.json> [aircraft folder]: evaluates a clickable table with stubs (default A-10C_2)
local root, out = arg[1], arg[2]
local S = root .. '/Mods/aircraft/' .. (arg[3] or 'A-10C_2') .. '/Cockpit/Scripts/'
package.preload['i_18n'] = function() return { translate = function(s) return s end } end
LockOn_Options = { script_path = S, common_script_path = root .. '/Scripts/Aircrafts/_Common/Cockpit/', cockpit = {}, flight = {}, screen = {} }
local real = dofile
function dofile(p) local ok, e = pcall(real, p); if not ok then print('partial ' .. p:match('[^/\\]+$') .. ': ' .. tostring(e):sub(1, 160)) end end
setmetatable(_G, { __index = function(_, k) if k:match('^SOUND') or k:match('^BOX_') then return 0 end end })
dofile(root .. '/Scripts/Aircrafts/_Common/Cockpit/clickable_common.lua')
dofile(S .. 'clickabledata.lua')
local function js(v)
    if type(v) == 'table' then
        local n, t = #v, {}
        if n > 0 then for i = 1, n do t[i] = js(v[i]) end return '[' .. table.concat(t, ',') .. ']' end
        for k, x in pairs(v) do t[#t + 1] = string.format('%q:%s', tostring(k), js(x)) end
        return '{' .. table.concat(t, ',') .. '}'
    end
    if type(v) == 'number' or type(v) == 'boolean' then return tostring(v) end
    return '"' .. tostring(v):gsub('[%c"\\]', ' ') .. '"'
end
print('classes', js(class_type))
local f = io.open(out, 'w'); f:write('{'); local first = true
for n, e in pairs(elements) do
    local r = {}
    for _, k in ipairs({ 'class', 'device', 'action', 'stop_action', 'arg', 'arg_value', 'arg_lim', 'updatable', 'cycle', 'hint', 'relative', 'use_release_message', 'gain', 'animated' }) do r[k] = e[k] end
    f:write(first and '' or ',\n', string.format('%q:', n), js(r)); first = false
end
f:write('}'); f:close()
