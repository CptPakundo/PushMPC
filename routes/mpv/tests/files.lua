-- mpv CI helper for the player's file number (run-tests.sh and integrations.yml, the two-file checks): seeks once inside every playlist file,
-- right after it starts playing (mpv re-creates the filter on the seek: the engine opens again and must read the same
-- number), and prints when each file is loaded. The scripts write the number before a file's filters start
-- (routes/vapoursynth/src/player_file.h); the check reads the engine log's "player file N" lines and the scripts' filter adds.
local seeked = false
mp.register_event("file-loaded", function()
    seeked = false
    mp.msg.info("pushmpc-ci files: loaded " .. tostring(mp.get_property("playlist-pos", "?")))
end)
mp.register_event("playback-restart", function()
    if seeked then return end
    seeked = true
    mp.msg.info("pushmpc-ci files: seek in " .. tostring(mp.get_property("playlist-pos", "?")))
    mp.commandv("seek", "50", "absolute-percent")   -- the middle of the file, whatever its length
end)
