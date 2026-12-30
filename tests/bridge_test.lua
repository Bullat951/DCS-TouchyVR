-- Runs bridge.lua against DCS's real CommandMenu / StaticMenu / StaticList / fsm code
-- with stub widgets. Usage: luae bridge_test.lua <dcs root> <project root>
local root, proj = arg[1], arg[2]
package.path = table.concat({ root..'/Scripts/UI/RadioCommandDialogPanel/?.lua', root..'/Scripts/Common/?.lua',
    root..'/Scripts/UI/?.lua', root..'/Scripts/?.lua', root..'/LuaSocket/?.lua', root..'/dxgui/bind/?.lua' }, ';')
package.cpath = root..'/bin/lua-?.dll;'..root..'/LuaSocket/?.dll;'..root..'/bin/?.dll'
local socket = require('socket')

local W = {}; W.__index = W
local function widget() return setmetatable({ kids = {}, text = '', vis = true, b = {0,0,300,400} }, W) end
function W:setText(t) self.text = t or '' end      function W:getText() return self.text end
function W:setVisible(v) self.vis = v end          function W:getVisible() return self.vis end
function W:isVisible() return self.vis end         function W:setBounds(...) self.b = {...} end
function W:getBounds() return unpack(self.b) end   function W:getSize() return self.b[3], self.b[4] end
function W:calcSize() return 100, 12 end           function W:destroy() end
function W:setSkin(s) self.skin = s end
function W:getSkin() return { skinData = { params = {}, states = { released = { [1] = { text = {} } } } } } end
function W:insertWidget(w, i) if i then table.insert(self.kids, i + 1, w) else table.insert(self.kids, w) end end
function W:getWidget(i) return self.kids[i + 1] end
function W:getWidgetCount() return #self.kids end
function W:removeWidget(w) for i, k in ipairs(self.kids) do if k == w then table.remove(self.kids, i) end end end
local mk = { new = function() return widget() end }
for _, n in ipairs({ 'Static', 'Panel', 'Button', 'Window' }) do package.loaded[n] = mk end
package.loaded.dxgui = {}
package.loaded.Skin = { staticSkin = function() return widget():getSkin() end }
package.loaded.Size = { new = function() return {} end }
package.loaded.i_18n = { translate = function(s) return s end }
package.loaded.DCS = { getUserOptions = function() return { graphics = {} } end, isTrackPlaying = function() return false end }
package.loaded.Factory = { create = function(c, ...) local o = setmetatable({}, c.mtab); o:construct(...); return o end }
package.loaded.utils = { COLOR = { WHITE = 0xffffff, YELLOW = 0xffff00 }, getTime = function() return 0,0,0 end }
HMD = { isActive = function() return true end }
local logs = {}
log = { INFO = 1, write = function(_, _, m) logs[#logs + 1] = m end }
local now, sched = 0, {}
timer = { getTime = function() return now end, removeFunction = function() end,
    scheduleFunction = function(f, a, t) sched[#sched + 1] = { f = f, a = a, t = t }; return #sched end }
local function run(s)
    local stop = now + s
    while now < stop do
        now = now + 0.01
        for i = #sched, 1, -1 do
            if sched[i].t <= now then
                local n = sched[i].f(sched[i].a, now)
                if n then sched[i].t = n else table.remove(sched, i) end
            end
        end
    end
end

local CommandMenu = require('CommandMenu')
local fired = {}
local function cmd(n) return { perform = function() fired[#fired + 1] = n end } end
local rootItem = { name = 'Main', submenu = { name = 'Main', items = {
    [1] = { name = 'Flight', submenu = { name = 'Flight', items = {
        [1] = { name = 'Engage', command = cmd('engage') }, [2] = { name = 'Rejoin', command = cmd('rejoin') } } } },
    [5] = { name = 'ATC\tBatumi', color = { get = function() return 0x00ff00 end }, command = cmd('atc') },
} } }
local parent = widget()
local menu = CommandMenu:new({}, rootItem, parent)
local panel = { curDialogIt = { element_ = menu } }
menu:setHandler({ onMenuShow = function() end, onMenuHide = function() end, banMouse = function() end,
    onDialogCommand = function(_, d, c, p) d:setMainMenu(); c:perform(p) end,
    onCommand = function(_, d, c, p) c:perform(p) end })
function panel.isVisible() return menu:isMenuVisible() end
function panel.setShowMenu(on) menu:toggle(true); if on then menu:setMainMenu() end; menu:toggleMenu(on) end
function panel.selectMenuItem(n) menu:selectMenuItem(n) end
function panel.selectCurrentMenuItem() menu:selectCurrentMenuItem() end
menu:toggle(true); menu:toggleMenu(false)

local rx = socket.udp(); rx:settimeout(0.3); assert(rx:setsockname('127.0.0.1', 47811))
local tx = socket.udp(); tx:setpeername('127.0.0.1', 47812)
local function last() local m, g = nil, rx:receive(); rx:settimeout(0.02)
    while g do m = g; g = rx:receive() end; rx:settimeout(0.3); return m end
local n = 0
local function check(name, c, extra) n = n + 1
    if not c then print('FAIL ' .. name, extra or ''); for _, l in ipairs(logs) do print('log', l) end; os.exit(1) end
    print('ok   ' .. name) end

local bridge = dofile(proj .. '/lua/bridge.lua')
local B = bridge.attach(panel, { clock = function() return now end })
check('attaches', B, logs[1]); check('attach is idempotent', bridge.attach(panel) == B)
panel.setShowMenu(true)
local m = last()
check('open menu published', m and m:match('^GR1\t%d+\t1\t1\t'), m)
check('items carry index, colour, clean text', m:find('\n1\tffffff\tFlight...', 1, true) and m:find('\n5\t00ff00\tATC Batumi', 1, true) and m:find('\n12\tffffff\tExit', 1, true), m)
tx:send('GH1 1 0'); run(0.1)
panel.selectCurrentMenuItem()
check('select with no gaze target does nothing', menu.level == 1 and #fired == 0)
tx:send('GH1 1 7'); run(0.1); check('gaze on an empty slot keeps the stock highlight', menu.current_item_key == 1)
panel.selectCurrentMenuItem()
check('selecting an empty slot does not fire another item', menu.level == 1 and #fired == 0)
tx:send('GH1 1 5'); run(0.1); check('gaze moves stock highlight', menu.current_item_key == 5)
tx:send('GH1 1 1'); panel.selectCurrentMenuItem()
m = last(); check('select enters submenu using newest gaze', m and m:find('\n2\tffffff\tRejoin', 1, true), m)
tx:send('GH1 1 2'); run(0.1); check('stale-revision gaze ignored', B.want == 0)
tx:send('GS1 ' .. B.rev .. ' 2'); run(0.1); check('click selects', fired[1] == 'rejoin', table.concat(logs, ';'))
panel.setShowMenu(false); m = last(); check('close published', m and m:match('^GR1\t%d+\t%d+\t0'), m)
run(1); check('pump stops when closed', #sched == 0)
panel.setShowMenu(true); run(1); panel.selectCurrentMenuItem()
check('without the layer, stock select still works', menu.level == 2)
check('no errors logged', #logs == 1, logs[2])
print(n .. ' checks passed'); os.exit(0)
