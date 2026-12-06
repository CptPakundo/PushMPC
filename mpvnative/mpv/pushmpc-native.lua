-- pushmpc-native.lua: drives the native (libavfilter) route in mpv. The filter cannot see mpv's display, so this
-- script tells it: on file load and whenever display-fps changes, it (re)sets the @pushmpc filter with the display rate.
--   script-opts:
--     pushmpc-engine=pushmpc   vf_pushmpc (our FFmpeg / the runtime hook): pushcore on D3D11, portable engines
--     pushmpc-engine=fruc      FFmpeg's fruc_vulkan (NVIDIA optical flow, RTX 30+; needs hwdec=vulkan, gpu-api=vulkan):
--                              target = the largest whole multiple of the source rate that fits the display
--     pushmpc-opts=...         extra vf_pushmpc options, e.g. smoother=4:sharper=off
--     pushmpc-owner=hook       Linux, the distribution's mpv: pushmpc_hook.so adds and rebuilds @pushmpc itself; this
--                              script only puts the fix for interlaced / telecined input in front (below) and asks the
--                              hook to add its filter again
-- Setup writes the matching mpv.conf block (hwdec, video-sync=display-resample, interpolation=no) and picks the
-- engine: fruc only when `mpv --vf=help` lists fruc_vulkan and the GPU is RTX 30 or newer, and only where it beats the
-- VapourSynth / pushcore route (Auto's benchmark). A pushmpc filter the user set (--vf=pushmpc=..., a lavfi graph
-- naming it) is left alone and none is added.
-- (vf, append, display, depth: the hook's own script-opts; listed so that mp.options does not warn about them)
local opts = { engine = "pushmpc", opts = "", deinterlace = "yes", owner = "", vf = "", append = "", display = "", depth = "" }
require("mp.options").read_options(opts, "pushmpc")
local hook = opts.owner == "hook"

-- the player's file number for the engine (vsplugin/src/player_file.h): mpv re-creates the filter on every seek and the
-- engine's warm core goes on to the next playlist file, so the engine cannot tell the two apart. The files are counted in
-- mpv's on_preloaded hook (mpv waits for it: the file is open, its decoder and filters have not started) and the count
-- is written to <temp>/pushmpc-file-<pid>.txt, which the engine reads at every open: a new number starts the held-frame
-- route's gate from zero (every decision from this video), a seek keeps it. The filter's options never carry it, so a
-- playlist never adds the filter again (a re-add after playback started drops mpv's read-ahead). Written in every
-- mode (the hook's filter and a user's own pushmpc filter get it too); 0 when the script loads (a file left by an
-- earlier process with this pid must not decide the first file); removed when mpv quits.
do
    local win = package.config:sub(1, 1) == "\\"
    local function env(k) local v = os.getenv(k); if v ~= nil and v ~= "" then return v end end
    local dir = win and (env("TMP") or env("TEMP")) or (not win and (env("TMPDIR") or "/tmp")) or nil
    local pid = mp.get_property_number("pid", 0) or 0
    if dir and pid > 0 then
        local path = dir .. ((dir:sub(-1) == "/" or dir:sub(-1) == "\\") and "" or (win and "\\" or "/")) .. "pushmpc-file-" .. string.format("%d", pid) .. ".txt"
        local n = 0
        local function write()
            local f = io.open(path, "w")
            if f then f:write(tostring(n), "\n"); f:close() end
        end
        write()
        if mp.add_hook then mp.add_hook("on_preloaded", 50, function() n = n + 1; write() end) end
        mp.register_event("shutdown", function() os.remove(path) end)
    end
end

local last = nil
local deint = { set = false, saved = nil, ivtc = false }   -- the fix in front of the filter (interlaced / telecine, below)

local function multiple(src, disp)
    if not src or src <= 0 or not disp or disp <= 0 then return 2 end
    local k = math.floor(disp / src + 0.02)
    if k < 1 then k = 1 end
    if k > 16 then k = 16 end   -- PushMPC's ceiling (PUSHCORE_MAX_MULTIPLIER)
    return k
end

local function user_filter()
    for _, f in ipairs(mp.get_property_native("vf") or {}) do
        if f.label ~= "pushmpc" and f.label ~= "pushmpc-ivtc" then
            if f.name == "pushmpc" or f.name == "fruc_vulkan" then return true end
            if f.name == "lavfi" and type(f.params) == "table" and tostring(f.params.graph or ""):find("pushmpc", 1, true) then return true end
        end
    end
    return false
end

local last_src = nil
local function apply()
    if hook then return end   -- the hook owns @pushmpc
    if last == nil and user_filter() then return end
    local disp = mp.get_property_number("display-fps", 0)
    -- the source rate from the frames' timestamps (estimated-vf-fps); the container's tag only until mpv has measured it
    -- (a "29.97" tag on a 24p body would give the wrong multiple)
    local src = mp.get_property_number("estimated-vf-fps", 0)
    if not src or src <= 1 then src = mp.get_property_number("container-fps", 0) end
    -- whole numbers of frames only change k on a real rate change (+-5 %), not on the estimate's jitter
    if last_src and src > 0 and math.abs(src - last_src) / src < 0.05 then src = last_src end
    last_src = src
    local spec
    if opts.engine == "fruc" then
        local k = multiple(src, disp)
        if k <= 1 then spec = nil else spec = string.format("@pushmpc:fruc_vulkan=fps=source_fps*%d", k) end
    else
        spec = "@pushmpc:pushmpc"
        local o = {}
        if disp > 0 then o[#o + 1] = string.format("display_fps=%.3f", disp) end
        -- full screen (Auto: no window composition per shown frame); through "extra", which every vf_pushmpc knows
        if not string.find(opts.opts, "extra=", 1, true) then
            -- deinterlaced in front: a fixed Smoother keeps the output rate it asks for (the engine halves it on the fields)
            o[#o + 1] = "extra=[display_fs=" .. (mp.get_property_native("fullscreen") and "1" or "0") .. (deint.set and "|deinterlaced=1" or "") .. "]"
        end
        if opts.opts ~= "" then o[#o + 1] = opts.opts end
        if #o > 0 then spec = spec .. "=" .. table.concat(o, ":") end
    end
    if spec == last then return end
    if last then mp.commandv("vf", "remove", "@pushmpc") end
    if spec then
        local ok = mp.commandv("vf", "append", spec)
        mp.msg.info((ok and "set " or "could not set ") .. spec)
    end
    last = spec
end

-- in mpv's on_preloaded hook too (mpv waits for it; the file's filters have not started): the filter is in the chain
-- before the first frame, also when another script seeks at once on the first playback-restart (a "file-loaded"
-- handler of this script can run after that, so the seek's re-open came before the filter existed: CI saw "1 2 2").
-- Not for fruc_vulkan: its multiple needs the measured source rate, which file-loaded and the observers give.
if mp.add_hook then mp.add_hook("on_preloaded", 50, function() if opts.engine ~= "fruc" then last_src = nil; apply() end end) end
mp.register_event("file-loaded", function() last_src = nil; apply() end)
mp.observe_property("estimated-vf-fps", "number", function() if last ~= nil then apply() end end)
mp.observe_property("display-fps", "number", function() if last ~= nil or mp.get_property("path") then apply() end end)
mp.observe_property("fullscreen", "bool", function() if last ~= nil then apply() end end)

-- interlaced input and telecine, measured by vf_pushmpc in the picture (its log lines: field combing, the 2:3 pulldown
-- cadence; never names or flags): the stream is fixed in front of the filter, which is then set again and generates
-- from whole frames. Interlaced: mpv's own double-rate deinterlacer (deinterlace=yes; it runs before the user filters,
-- on hwdec its zero-copy one; = yadif, the best of the deinterlacers the deinterlace probe scored against 60p masters on
-- average). Telecine: field matching and decimation (the probe: the 24p master back bit-exactly), yadif on the frames
-- fieldmatch leaves combed. The user's deinterlace setting comes back at the end of the file. pushmpc-deinterlace=no:
-- the filter steps aside as before.
if opts.engine ~= "fruc" and opts.deinterlace ~= "no" then
    mp.enable_messages("info")
    mp.register_event("log-message", function(e)
        local text = e.text or ""
        if (mp.get_property("o", "") or "") ~= "" then return end
        local changed = false
        if e.level == "error" and text:find("Disabling filter pushmpc-ivtc", 1, true) then
            -- mpv disabled the IVTC in front (it failed at its first frame): the filter goes on, no retry on this file
            deint.ivtc = false; deint.ivtc_failed = mp.get_property("path")
            mp.msg.warn("the IVTC filters failed in mpv (" .. text:gsub("%s+$", "") .. "): the filter goes on without them for this file")
            return
        end
        if text:find("telecine: 2:3 pulldown measured", 1, true) and not deint.ivtc and deint.ivtc_failed ~= mp.get_property("path") then
            local order = text:find("bottom field first", 1, true) and "bff" or "tff"   -- the field order the filter measured
            -- zero-copy hardware decoding (d3d11va, vaapi, ...; not the -copy modes) keeps the frames on the GPU, and
            -- fieldmatch / decimate take only CPU frames: without a download first mpv disables the IVTC at its first
            -- frame (the v1 GPU window, 2026-11-29). The download keeps the decoder's format (8 or 10 bit).
            local hw = mp.get_property("hwdec-current", "no") or "no"
            local pre = ""
            if hw ~= "no" and hw ~= "" and not hw:find("%-copy$") then
                local vp = mp.get_property_native("video-dec-params") or mp.get_property_native("video-params") or {}
                local sw = tostring(vp["hw-pixelformat"] or "")
                if sw == "" then sw = tostring(vp.pixelformat or ""):match("10") and "p010" or "nv12" end
                pre = "hwdownload,format=" .. sw .. ","
            end
            deint.ivtc = mp.commandv("vf", "pre", "@pushmpc-ivtc:lavfi=[" .. pre .. "fieldmatch=order=" .. order .. ",yadif=deint=interlaced,decimate]") and true or false
            mp.msg.info("telecine (2:3 pulldown measured): " .. (deint.ivtc and "field matching and decimation in front of the filter" or "the IVTC filters could not start"))
            changed = deint.ivtc
        elseif text:find("interlaced: interlaced input", 1, true) and not deint.set and not deint.ivtc then
            deint.saved = mp.get_property("deinterlace")
            deint.set = mp.set_property("deinterlace", "yes") and true or false
            mp.msg.info("interlaced input (field combing measured): " .. (deint.set and "mpv's double-rate deinterlacer on for this file" or "mpv's deinterlacer could not be turned on"))
            changed = deint.set
        end
        if changed and hook then
            -- the hook adds its filter again behind the fix (deinterlaced: with deinterlaced=1, on its later rebuilds too)
            mp.commandv("script-message", "pushmpc-fixed", deint.set and "deinterlaced" or "ivtc")
        elseif changed and last then mp.commandv("vf", "remove", "@pushmpc"); last = nil; apply() end
    end)
    mp.register_event("end-file", function()
        if deint.set and deint.saved ~= nil then mp.set_property("deinterlace", deint.saved) end
        if deint.ivtc then mp.commandv("vf", "remove", "@pushmpc-ivtc") end
        deint = { set = false, saved = nil, ivtc = false }
    end)
end
