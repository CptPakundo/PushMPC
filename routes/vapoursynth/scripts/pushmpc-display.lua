-- pushmpc-display.lua: tells PushMPC's filter (the vf labelled @pushmpc) what the display is. pushmpc.vpy hears of HDR or SDR, the peak
-- luminance, the size and the refresh rate; the native filter, whose own script (it loads this one) says the rest, of HDR and the peak: its
-- running engine takes them ("set") and keeps them for the next start. mpv knows; the filters do not. Goes into mpv's scripts folder
-- (~/.config/mpv/scripts on Linux, %APPDATA%\mpv\scripts on Windows; PushMPC's installer puts it there).
--
-- How: with --target-colorspace-hint-mode=target (mpv 0.41 has it, and it is its default),
-- mpv's video-target-params describe the display itself (Wayland's colour-management protocol, D3D11, winvk), not the
-- video: gamma pq/hlg = an HDR output, max-luma = its peak. display-width / display-height give the size. X11 has no
-- HDR output: target-params stay SDR there, which is right.
-- The values go into the filter's user-data (KEYS; mpv also passes display_res and display_fps itself, but only what it
-- knew when the filter was made) and the vf is re-applied only when they change (debounced; mpv reloads the script, the
-- plugin's engine stays warm). What the user put there is kept, a display value too: display_sent names the keys this
-- script wrote (also in an option list mpv restored), and only those it writes again. Script options (script-opts=pushmpc-display-...):
--   enable=yes        no: do nothing
--   label=pushmpc     the vf label to update
local mp = require "mp"
local opts = { enable = true, label = "pushmpc" }
require("mp.options").read_options(opts, "pushmpc-display")
if not opts.enable then return end

local msg = require "mp.msg"
-- display_fs: mpv's fullscreen property (Auto counts a window's composition per shown frame, and the even cadence of a
-- fixed refresh; a toggle re-applies the filter like a display change)
local KEYS = { "display_hdr", "display_peak", "display_w", "display_h", "display_fs", "display_fps" }

-- user-data "k=v,k=v" <-> table (order kept)
local function parse(ud)
    local t, order = {}, {}
    for kv in string.gmatch(ud or "", "[^,]+") do
        local k, v = string.match(kv, "^%s*([^=]-)%s*=%s*(.-)%s*$")
        if k and k ~= "" then
            if t[k] == nil then order[#order + 1] = k end
            t[k] = v
        end
    end
    return t, order
end
local function join(t, order)
    local out = {}
    for _, k in ipairs(order) do if t[k] ~= nil then out[#out + 1] = k .. "=" .. t[k] end end
    return table.concat(out, ",")
end
-- d's values into user-data `ud`, each where the user typed none
local function merge(ud, d)
    local t, order = parse(ud)
    local ours, sent = {}, {}
    for k in string.gmatch(t.display_sent or "", "[^+]+") do ours[k] = true end
    for _, k in ipairs(KEYS) do
        if t[k] == nil or ours[k] then
            if t[k] == nil then order[#order + 1] = k end
            t[k] = d[k]
            if d[k] then sent[#sent + 1] = k end
        end
    end
    if t.display_sent == nil then order[#order + 1] = "display_sent" end
    t.display_sent = sent[1] and table.concat(sent, "+")
    return join(t, order)
end

local win = package.config:sub(1, 1) == "\\"   -- Lua's folder separator. There the native engine asks for the screen itself
-- does mpv's target describe the screen? Only in the hint mode "target". In another one, which somebody chose, it follows the film, and in an older mpv it may, an HDR film's PQ too: it says
-- nothing then (-1: not known). On Windows, where the filter would then ask the display itself, an older mpv's word stands: it shows the film that way
local function tells()
    local mode = mp.get_property("options/target-colorspace-hint-mode")   -- nil: this mpv has none
    if mode == nil then return win end
    return mode == "target"
end

-- what the display is now (nil while mpv does not know yet)
local function display()
    local tp = mp.get_property_native("video-target-params")
    if type(tp) ~= "table" or not tp.gamma then return nil end
    local g = tostring(tp.gamma)
    local hdr = not tells() and -1 or (g == "pq" or g == "hlg") and 1 or 0
    local d = { display_hdr = tostring(hdr) }
    if hdr == 1 and tonumber(tp["max-luma"]) and tonumber(tp["max-luma"]) >= 100 then d.display_peak = string.format("%d", math.floor(tonumber(tp["max-luma"]) + 0.5)) end
    local w, h = mp.get_property_number("display-width"), mp.get_property_number("display-height")
    if w and h and w > 0 and h > 0 then d.display_w = string.format("%d", w); d.display_h = string.format("%d", h) end
    d.display_fs = mp.get_property_native("fullscreen") and "1" or "0"
    local hz = mp.get_property_number("display-fps")
    if hz and hz > 1 then d.display_fps = string.format("%.3f", hz) end
    return d
end

local last = nil
local function apply()
    local d = display()
    if not d then return end
    local key = merge("", d)
    if key == last then return end
    local vf = mp.get_property_native("vf")
    if type(vf) ~= "table" then return end
    local changed = false
    for _, f in ipairs(vf) do
        if f.label == opts.label and f.name == "pushmpc" and not win then
            if not mp.commandv("vf-command", opts.label, "set", "display_hdr=" .. d.display_hdr .. "|display_peak=" .. (d.display_peak or "0"), "pushmpc") then return end   -- no engine yet: said again
        end
        if f.label == opts.label and f.name == "vapoursynth" then
            f.params = f.params or {}
            local ud = merge(f.params["user-data"], d)
            if ud ~= (f.params["user-data"] or "") then f.params["user-data"] = ud; changed = true end
        end
    end
    last = key
    if changed then
        msg.info("display: HDR " .. (d.display_hdr == "-1" and "not known" or d.display_hdr) .. (d.display_peak and (", peak " .. d.display_peak .. " cd/m2") or "") ..
                 (d.display_w and (", " .. d.display_w .. "x" .. d.display_h) or "") ..
                 (d.display_fps and (", " .. d.display_fps .. " Hz") or "") .. ": PushMPC's filter updated")
        mp.set_property_native("vf", vf)
    end
end

local timer, target = nil, nil
local function later()   -- debounce: the target and the window settle together
    if timer then timer:kill() end
    timer = mp.add_timeout(0.5, apply)
end
mp.observe_property("video-target-params", "native", function(_, tp)   -- mpv 0.42 names it again with every picture: only another answer starts the wait over, and nothing is asked of mpv for the others
    local now = type(tp) == "table" and tostring(tp.gamma) .. " " .. tostring(tp["max-luma"]) or ""
    if now ~= target then target = now; later() end
end)
mp.observe_property("display-width", "number", later)
mp.observe_property("display-height", "number", later)
mp.observe_property("fullscreen", "bool", later)
mp.observe_property("display-fps", "number", later)
mp.register_event("file-loaded", function() last = nil; later() end)
mp.register_event("playback-restart", later)   -- what an engine could not hear yet
