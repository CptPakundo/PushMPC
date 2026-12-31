-- pushmpc-display.lua with a stand-in for mpv: lua mpv_display_test.lua <path of pushmpc-display.lua> (mpv runs it too: --script)
local path = arg and arg[1] or os.getenv("PM_DISPLAY_LUA")
local hint = "options/target-colorspace-hint-mode"
local prop, seen, timer, vf = { [hint] = "target" }, {}, nil, nil   -- an mpv that can tell (0.41)
local fake = { msg = { info = function() end, verbose = function() end } }
fake.get_property = function(n) return prop[n] end
fake.get_property_native = function(n) if n == "vf" then return vf end return prop[n] end
fake.get_property_number = fake.get_property
fake.set_property = function(n, v) prop[n] = v; return true end
fake.set_property_native = function() end   -- the script changed vf in place
local waits = 0
fake.add_timeout = function(_, f) timer, waits = f, waits + 1; return { kill = function() timer = nil end } end
fake.observe_property = function(n, _, f) seen[n] = f end
fake.register_event = function(n, f) local first = seen[n]; seen[n] = first and function(e) first(e); f(e) end or f end   -- each of them hears it, as in mpv
package.loaded["mp"], package.loaded["mp.msg"] = fake, fake.msg
package.loaded["mp.options"] = { read_options = function() end }
assert(loadfile(path))()
local bad = 0
local function row(name, typed, changed, now, want)   -- typed nil: what the last row left
    for k, v in pairs(now) do prop[k] = v end
    vf = { { label = "pushmpc", name = "vapoursynth", params = { ["user-data"] = typed or vf[1].params["user-data"] } } }
    if seen[changed] then seen[changed](changed, prop[changed]) end   -- as mpv calls it: the property's name and value
    if timer then timer() end
    local got = vf[1].params["user-data"]
    if got ~= want then bad = bad + 1; print("FAIL " .. name .. "\n  got  " .. got .. "\n  want " .. want) end
end
local screen = { ["video-target-params"] = { gamma = "pq", ["max-luma"] = 1000 }, ["display-width"] = 3840, ["display-height"] = 2160, ["display-fps"] = 119.88, fullscreen = true }
local all = "display_hdr=1,display_peak=1000,display_w=3840,display_h=2160,display_fs=1,display_fps=119.880,display_sent=display_hdr+display_peak+display_w+display_h+display_fs+display_fps"
local at60 = all:gsub("119.880", "60.000")
row("all mpv knows goes in, beside the user's own", "smoother=3", "file-loaded", screen, "smoother=3," .. all)
row("another refresh rate alone is sent", nil, "display-fps", { ["display-fps"] = 60 }, "smoother=3," .. at60)
row("what an earlier run sent is brought up to date", all, "file-loaded", {}, at60)
row("a display value the user typed stays", "display_hdr=0,display_fps=48", "file-loaded", {},
    "display_hdr=0,display_fps=48,display_peak=1000,display_w=3840,display_h=2160,display_fs=1,display_sent=display_peak+display_w+display_h+display_fs")
-- the native filter: its running engine is told, once for each answer of the screen; one that cannot hear yet at the next start. On Windows it asks for the screen itself
local heard, hears, natives = {}, true, 0
fake.commandv = function(...) heard[#heard + 1] = table.concat({ ... }, " "); return hears or nil end
local function native(name, event, now, want)
    natives, heard, vf = natives + 1, {}, { { label = "pushmpc", name = "pushmpc", params = {} } }
    for k, v in pairs(now) do prop[k] = v end
    seen[event](event, prop[event]); if timer then timer() end
    local got = table.concat(heard, "; "); if package.config:sub(1, 1) == "\\" then want = "" end
    if got ~= want then bad = bad + 1; print("FAIL native, " .. name .. "\n  got  " .. got .. "\n  want " .. want) end
end
native("an HDR screen", "file-loaded", screen, "vf-command pushmpc set display_hdr=1|display_peak=1000 pushmpc")
native("the same again: nothing", "playback-restart", {}, "")
hears = false
native("HDR is switched off, and nobody hears it", "video-target-params", { ["video-target-params"] = { gamma = "bt.1886" } }, "vf-command pushmpc set display_hdr=0|display_peak=0 pushmpc")
hears = true
native("said again at the next start", "playback-restart", {}, "vf-command pushmpc set display_hdr=0|display_peak=0 pushmpc")
local asked, get, named = 0, fake.get_property_native, function() seen["video-target-params"]("video-target-params", prop["video-target-params"]) end
fake.get_property_native = function(n) asked = asked + 1; return get(n) end
waits = 0
for _ = 1, 3 do named() end
if waits + asked ~= 0 then bad = bad + 1; print("FAIL the target named again with every picture, nothing new: " .. waits .. " waits, mpv asked " .. asked .. " times") end
prop["video-target-params"] = { gamma = "pq", ["max-luma"] = 800 }
for _ = 1, 3 do named() end
fake.get_property_native = get
if waits ~= 1 then bad = bad + 1; print("FAIL another answer, named again with every picture: " .. waits .. " waits, not one") end
native("... and it goes out", "video-target-params", {}, "vf-command pushmpc set display_hdr=1|display_peak=800 pushmpc")
prop[hint] = "source"
native("the user chose a hint mode that follows the film", "file-loaded", screen, "vf-command pushmpc set display_hdr=-1|display_peak=0 pushmpc")
if prop[hint] ~= "source" then bad = bad + 1; print("FAIL the user's hint mode stays: " .. tostring(prop[hint])) end
prop[hint] = nil
native("an mpv without the hint mode, behind an HDR film", "file-loaded", screen, "vf-command pushmpc set display_hdr=-1|display_peak=0 pushmpc")
native("... and behind an ordinary one", "file-loaded", { ["video-target-params"] = { gamma = "bt.1886" } }, "vf-command pushmpc set display_hdr=-1|display_peak=0 pushmpc")
-- pushmpc-native.lua beside it: mpv's command words, and the answer a filter gives to "set"
local calls, takes = {}, true
fake.commandv = function(...)
    local c = table.concat({ ... }, " ")
    if c ~= "vf remove @pushmpc" then calls[#calls + 1] = c end
    local on, off = c:match("^vf append @pushmpc:(!?)"), c == "vf remove @pushmpc"   -- mpv's list, as it keeps it
    if on or off then vf = on and { { label = "pushmpc", name = "pushmpc", enabled = on == "" } } or {} end
    if select(1, ...) == "vf-command" then return takes or nil end
    return true
end
prop = { ["display-fps"] = 59.94, fullscreen = false, path = "x" }
seen, vf = {}, {}
fake.get_property_native = function(n) if n == "vf" then return vf end return prop[n] end
fake.enable_messages, fake.add_hook = function() end, function() end
fake.msg.warn = function() end
fake.log = mp and mp.log   -- print in mpv
mp = fake   -- this script takes mpv's global
assert(loadfile((path:gsub("vapoursynth/scripts/pushmpc%-display", "mpv/mpv/pushmpc-native"))))()
local rows = 5 + natives
if not (calls[1] or ""):find("^load%-script .*mpv[/\\]mpv[/\\]pushmpc%-status%.lua$") then bad = bad + 1; print("FAIL the status text's script is loaded from beside this one\n  got  " .. tostring(calls[1])) end
local function said(name, event, now, want, e)
    for k, v in pairs(now) do prop[k] = v end
    calls, rows = {}, rows + 1
    local ok, why = pcall(seen[event], e)   -- a script that fails ends the row, not the run: mpv would wait on
    local got = ok and table.concat(calls, "; ") or tostring(why)
    if got ~= want then bad = bad + 1; print("FAIL " .. name .. "\n  got  " .. got .. "\n  want " .. want) end
end
said("a file adds the filter", "file-loaded", {}, "vf append @pushmpc:pushmpc=display_fps=59.940:extra=[display_fs=0|speed=1]")
said("another refresh rate is told to the running filter", "display-fps", { ["display-fps"] = 120 }, "vf-command pushmpc set display_fps=120.000|display_fs=0|speed=1|say=1 pushmpc")
said("so is full screen", "fullscreen", { fullscreen = true }, "vf-command pushmpc set display_fps=120.000|display_fs=1|speed=1|say=2 pushmpc")
said("nothing new: nothing said", "fullscreen", {}, "")
said("so is the playing speed", "speed", { speed = 1.5 }, "vf-command pushmpc set display_fps=120.000|display_fs=1|speed=1.5|say=3 pushmpc")
takes = false
said("a filter that cannot hear another speed is not added again for it", "speed", { speed = 2 }, "vf-command pushmpc set display_fps=120.000|display_fs=1|speed=2|say=4 pushmpc")
said("nor asked again at every look", "estimated-vf-fps", {}, "")
takes = true
said("it is told at the next start", "playback-restart", {}, "vf-command pushmpc set display_fps=120.000|display_fs=1|speed=2|say=4 pushmpc")
said("back at normal speed", "speed", { speed = 1 }, "vf-command pushmpc set display_fps=120.000|display_fs=1|speed=1|say=5 pushmpc")
said("the next file keeps the filter", "file-loaded", {}, "")
said("interlaced: another filter goes in front, this one behind it", "log-message", {}, "vf append @pushmpc:pushmpc=display_fps=120.000:extra=[say=5|display_fs=1|speed=1|deinterlaced=1]",
    { level = "info", text = "interlaced: interlaced input" })
takes = false
said("a filter that cannot take it is added again", "display-fps", { ["display-fps"] = 60 },
    "vf-command pushmpc set display_fps=60.000|display_fs=1|speed=1|say=6 pushmpc; vf append @pushmpc:pushmpc=display_fps=60.000:extra=[say=5|display_fs=1|speed=1|deinterlaced=1]")
takes = true
said("a setting the running filter cannot take: added again at once", "log-message", {}, "vf append @pushmpc:pushmpc=display_fps=60.000:extra=[say=5|display_fs=1|speed=1|deinterlaced=1]",
    { level = "info", text = "a setting changed that needs a new start: add the filter again" })
-- off stays off until it is switched on: another screen, a setting's log line, the next file; one that was taken out lies there switched off
vf[1].enabled = false; said("vf toggle @pushmpc: nothing to do", "vf", {}, "")
said("switched off, another refresh rate: it stays off", "display-fps", { ["display-fps"] = 50 }, "vf append @pushmpc:!pushmpc=display_fps=50.000:extra=[say=5|display_fs=1|speed=1|deinterlaced=1]")
said("... full screen ends", "fullscreen", { fullscreen = false }, "vf append @pushmpc:!pushmpc=display_fps=50.000:extra=[say=5|display_fs=0|speed=1|deinterlaced=1]")
said("... a line of its last run", "log-message", {}, "", { level = "info", text = "a setting changed that needs a new start: add the filter again" })
calls = {}; seen["end-file"](); said("... the next file", "file-loaded", {}, "vf append @pushmpc:!pushmpc=display_fps=50.000:extra=[say=5|display_fs=0|speed=1]")
vf[1].enabled = true; said("vf toggle @pushmpc again: mpv has started it, nothing to do", "vf", {}, "")
said("... and it hears again", "display-fps", { ["display-fps"] = 60 }, "vf-command pushmpc set display_fps=60.000|display_fs=0|speed=1|say=6 pushmpc")
vf = {}; said("vf remove @pushmpc: it lies there switched off, for the toggle to find", "vf", {}, "vf append @pushmpc:!pushmpc=display_fps=60.000:extra=[say=6|display_fs=0|speed=1]")
vf[1].enabled = true; seen["vf"](); seen["end-file"](); vf = {}; said("mpv put its list back between two films (reset-on-next-file): it comes back on", "file-loaded", {}, "vf append @pushmpc:pushmpc=display_fps=60.000:extra=[say=6|display_fs=0|speed=1]")
-- pushmpc-status.lua: the question the engine reads, and the pictures it lays (platform/os/status_file.h), in a folder of this run's own
do
    local sep = package.config:sub(1, 1)
    local base = assert(os.getenv("PM_STATUS_TEMP") or (sep == "/" and "/tmp"), "PM_STATUS_TEMP: a folder for the side files"):gsub("[/\\]$", "") .. sep .. "pushmpc-status-7"
    local getenv, clock = os.getenv, 0
    os.getenv = function(n) if n == "TMP" or n == "TMPDIR" then return (base:gsub("[^/\\]+$", "")) end return getenv(n) end
    local function put(name, text) local f = assert(io.open(base .. name, "w")); f:write(text); f:close() end
    local function read(name) local f = io.open(base .. name); if not f then return "none" end local t = f:read("*a"); f:close(); return (t:gsub("\n", "")) end
    local wait
    fake.get_time = function() return clock end
    fake.add_timeout = function(s, f) wait = s; timer = f; return { kill = function() timer, wait = nil, nil end } end
    fake.commandv = function(...) calls[#calls + 1] = table.concat({ ... }, " "):gsub(base:gsub("%p", "%%%0"), "S"); return true end
    local function open(version, vo, gamma)
        prop = { pid = 7, ["mpv-version"] = version, ["current-vo"] = vo, ["video-out-params"] = { gamma = gamma }, ["osd-dimensions"] = { w = 1920, h = 1080 } }
        seen, calls, timer, clock = {}, {}, nil, clock + 100
        assert(loadfile((path:gsub("vapoursynth/scripts/pushmpc%-display", "mpv/mpv/pushmpc-status"))))()
        seen["file-loaded"]()
    end
    local function is(name, got, want) rows = rows + 1; if got ~= want then bad = bad + 1; print("FAIL " .. name .. "\n  got  " .. got .. "\n  want " .. want) end end
    local function tick(s) clock = clock + s; calls = {}; local f = timer; f(); return table.concat(calls, "; ") end
    for _, c in ipairs({ { "mpv 0.36.0", "gpu-next", "pq", "srgb" }, { "mpv 0.37.0", "gpu-next", "pq", "pq" }, { "mpv v0.41.0", "gpu-next", "pq", "pq" }, { "mpv v0.41.0", "gpu-next", "hlg", nil },
                         { "mpv v0.41.0", "gpu-next", "bt.1886", "srgb" }, { "mpv v0.41.0", "gpu", "pq", "srgb" }, { "mpv v0.42.0-dev-gb0841e8c4", "gpu-next", "pq", "srgb" }, { "libmpv 1.0.0", "gpu-next", "hlg", "srgb" } }) do
        open(c[1], c[2], c[3]); is("the ink in " .. c[1] .. ", " .. c[2] .. ", " .. c[3], read(".ask"), c[4] and "1920 1080 " .. c[4] .. " bgra 1 end" or "none"); seen["end-file"]()
    end
    put(".txt", "5 20 16 600 90 pushmpc-status-7-5.bgra\nend\n")
    open("mpv v0.41.0", "gpu-next", "bt.1886"); is("a list from before the first film is an earlier process's: away", read(".txt"), "none")
    is("no list: nothing laid, soon looked again", tick(0.2) .. "|" .. tostring(wait), "|0.2")
    clock = clock + 5; is("later it looks every two seconds", tick(0) .. "|" .. tostring(wait), "|2")
    local two = "end\n"; two = "5 20 16 600 90 pushmpc-status-7-5.bgra\n6 20 106 600 200 pushmpc-status-7-6.bgra\n" .. two
    put(".txt", two:sub(1, -5)); is("a list without its end is none", tick(2), "")
    put(".txt", two); is("both parts, where the list says", tick(0.2) .. "|" .. tostring(wait), "overlay-add 62 20 16 S-5.bgra 0 bgra 600 90 2400; overlay-add 63 20 106 S-6.bgra 0 bgra 600 200 2400|0.2")
    is("the same again: nothing", tick(0.2), "")
    put(".txt", (two:gsub("6 20 106 600 200 pushmpc%-status%-7%-6", "8 20 106 600 200 pushmpc-status-7-8"))); is("one new part: that one", tick(0.2), "overlay-add 63 20 106 S-8.bgra 0 bgra 600 200 2400")
    os.remove(base .. ".txt"); is("a seek: the list is away, the box stays", tick(0.2) .. tick(1.5), "")
    is("Off: two seconds on it goes", tick(0.5), "overlay-remove 62; overlay-remove 63")
    put(".txt", two); tick(2); put(".txt", "end\n"); is("Brief is over: the list is empty", tick(0.2), "overlay-remove 62; overlay-remove 63")
    prop["osd-dimensions"] = { w = 3840, h = 2160 }; seen["osd-dimensions"](); is("another window size is asked for", read(".ask"), "3840 2160 srgb bgra 1 end")
    put(".txt", two); tick(0.2); calls = {}; seen["end-file"](); is("the end: no box, no question, no look", table.concat(calls, "; ") .. read(".ask") .. tostring(timer), "overlay-remove 62; overlay-remove 63nonenil")
    os.remove(base .. ".txt")
end
print("mpv_display_test: " .. rows .. " rows, " .. bad .. " failed")
os.exit(bad == 0 and 0 or 1)
