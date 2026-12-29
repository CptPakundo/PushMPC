-- given.lua: what mpv's video output was given, once for each change: format, matrix, primaries, transfer and light (test-hook-engines.sh)
-- given-say=<words>: said to the running filter in every film, as pushmpc-display.lua says what mpv knows of the screen
local say = mp.get_opt("given-say")
if say then mp.register_event("playback-restart", function() print("said: " .. tostring(mp.commandv("vf-command", "pushmpc", "set", say, "pushmpc"))) end) end
local function word(p, k) return tostring(p[k] or "-") end
local last   -- the property changes with every picture's own light too
mp.observe_property("video-out-params", "native", function(_, p)
    if type(p) ~= "table" then last = nil; return end
    local format = p["hw-pixelformat"] or p.pixelformat
    local now = ("given: %s %s %s %s %s peak %s"):format(tostring(format), word(p, "colormatrix"), word(p, "colorlevels"), word(p, "primaries"), word(p, "gamma"), p["max-luma"] and ("%.0f"):format(p["max-luma"]) or word(p, "sig-peak"))
    if now ~= last then print(now) end
    last = now
end)
