-- off.lua: who switches @pushmpc off in mpv has it off until they switch it on, in every route (pushmpc.lua, pushmpc-native.lua, the hook): run-off.sh plays five short films with it.
-- Each step does what a user does and says where the filter stands in mpv's list a moment later: on, off (there, disabled) or gone. off-steps=start: a film that begins with
-- pushmpc-enable=no; =host: a player that writes the list itself (pushmpc-host-vf=yes); =anew: one that nobody told us of; =untouched: nobody touches it
local bad, rows, loaded = 0, 0, 0
local function stands()
    for _, f in ipairs(mp.get_property_native("vf") or {}) do if f.label == "pushmpc" then return f.enabled == false and "off" or "on" end end
    return "gone"
end
local hz = mp.get_property("options/display-fps-override") and "options/display-fps-override" or "options/override-display-fps"   -- its name before mpv 0.37
local run
local function wait(s) mp.add_timeout(s, function() coroutine.resume(run) end); coroutine.yield() end
local function is(what, want)
    wait(1); rows = rows + 1; local now = stands()
    if now ~= want then bad = bad + 1 end
    mp.msg.info("off-test: " .. (now == want and "ok" or "FAIL") .. ": " .. what .. ": " .. now .. (now == want and "" or ", not " .. want))
end
local function toggle() mp.command("vf toggle @pushmpc") end
local function another_film() local n = loaded; mp.command("playlist-next"); while loaded == n do wait(0.05) end end
local steps = {
    all = function()
        is("a film starts", "on")
        toggle(); is("vf toggle @pushmpc", "off")
        mp.set_property_native("fullscreen", true); is("full screen", "off")
        mp.set_property_native("fullscreen", false); is("and back", "off")
        mp.set_property(hz, "50"); is("a screen of 50 Hz", "off")
        mp.set_property("speed", "1.5"); is("another speed", "off"); mp.set_property("speed", "1")
        mp.command("seek 1 absolute"); is("a seek", "off")
        another_film(); is("the next film", "off")
        toggle(); is("vf toggle @pushmpc again", "on")
        mp.set_property(hz, "60"); is("a screen of 60 Hz", "on")
        another_film(); is("the next film", "on")
        mp.command("vf remove @pushmpc"); is("vf remove @pushmpc", "off")
        mp.set_property(hz, "50"); is("a screen of 50 Hz", "off")
        another_film(); is("the next film", "off")
        toggle(); is("the toggle finds it", "on")
        another_film(); is("the next film", "on")
    end,
    start = function() is("a film starts switched off", "off"); another_film(); is("the next film", "off"); toggle(); is("the toggle finds it", "on"); another_film(); is("the next film", "on") end,
    host = function()
        is("a film starts", "on"); mp.set_property("vf", ""); is("the player empties the list", "on")
        toggle(); is("vf toggle @pushmpc", "off"); mp.set_property("vf", ""); is("the player empties it again", "off")
    end,
    anew = function() is("a film starts", "on"); mp.set_property("vf", "format=fmt=yuv420p"); is("a list with something new in it: a player wrote it", "on") end,
    untouched = function() for _ = 1, 3 do is("a film nobody touches", "on"); another_film() end; is("the last one", "on") end,
}
mp.register_event("file-loaded", function()
    loaded = loaded + 1
    if run then return end
    run = coroutine.create(function()
        local ok, why = pcall(steps[mp.get_opt("off-steps") or "all"])
        if not ok then bad = bad + 1; mp.msg.info("off-test: FAIL: " .. tostring(why)) end
        mp.msg.info(("off-test: %d of %d rows pass"):format(rows - bad, rows))
        mp.command("quit " .. (bad == 0 and 0 or 1))
    end)
    coroutine.resume(run)
end)
