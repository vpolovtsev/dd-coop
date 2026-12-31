-- REFramework autorun. The native UpdateBehavior callback owns all game and Steam access.
local status, sampledAt, nextRead = {}, 0, 0
local floating, f9Down = false, false
local lobbyInput, portInput, seat = "", "27030", 2
local feedback, feedbackUntil = "", 0
local green, red, gold = 0xFF96E399, 0xFF8585FF, 0xFF80D7FF

local function notice(message)
    feedback, feedbackUntil = message, os.clock() + 4
end

local function refresh()
    local now = os.clock()
    if now < nextRead then return end
    nextRead = now + 0.25
    local ok, data = pcall(function() return json.load_file("dd2_coop_status.json") end)
    if ok and type(data) == "table" and data.game == "dd2" then
        if data.updateTicks ~= status.updateTicks then sampledAt = now end
        status = data
    end
end

local function send(cmd)
    local ok, result = pcall(function() return fs.write("dd2_coop_ui_cmd.txt", cmd .. "\n") end)
    if not ok or result == false then
        notice("Could not write the co-op command file.")
    else
        feedbackUntil = 0
    end
end

local function button(label, cmd)
    if imgui.button(label) then send(cmd) end
end

local function badge(text, good)
    imgui.text_colored(text, good and green or red)
end

local function toggle(label, key, cmd)
    local changed, enabled = imgui.checkbox(label, status[key] == true)
    if changed then send(cmd .. (enabled and " 1" or " 0")) end
end

-- Keep Steam IDs as decimal strings throughout, including the clipboard round trip.
local function lobbyId(value)
    local id = tostring(value or ""):match("^%s*(%d+)%s*$")
    if id and #id <= 20 and id:find("[1-9]") then return id end
end

local function guards()
    badge(status.verified and "Build verified" or "Build unverified", status.verified)
    imgui.same_line()
    badge(status.gatesOk and "Save / Rift guard ready" or "Check save / Rift guard", status.gatesOk)
    imgui.text(string.format("Save guard   %s     Rift uploads   %s",
        status.saveSanitizerPhase or "-", status.riftUploadsBlocked and "blocked" or "vanilla"))
    if status.saveWriteInProgress or status.saveManagerBusy then
        imgui.text_colored("Save manager busy. Stop requests will wait.", gold)
    end
    button("Backup & Verify Saves", "verify_backup_default")
    imgui.same_line()
    badge(status.backupVerifiedReal and "Backup verified" or "Auto-backup on Host/Join", status.backupVerifiedReal)
    if not status.backupVerifiedReal then
        if status.backupError and status.backupError ~= "" then imgui.text(status.backupError) end
        if status.backupError and status.backupError:find("backupManifestPath") then
            imgui.text("Set backupManifestPath and liveSaveDir in dd2_coop_config.json.")
        end
    end
    if status.saveSanitizerPhase == "Faulted" then
        imgui.text_colored("Stop co-op and verify a current backup before recovery.", red)
        button("Recover Save Guard Fault", "recover_fault")
    end
end

local function lobby()
    imgui.separator()
    imgui.text(string.format("Steam   %s     Members   %d / 4",
        status.steamState or "idle", status.steamMembersCount or 0))
    local backend = status.steamBackend or "Unavailable"
    imgui.text(backend == "LegacyP2P" and "LegacyP2P fallback" or backend)
    if backend ~= "Unavailable" then
        imgui.same_line()
        badge(status.steamRelayDegraded and "Relay degraded" or "Relay healthy", not status.steamRelayDegraded)
    end
    button("Host Steam Co-op (2-4P)", "host_steam")
    imgui.same_line()
    button("Invite Steam Friends", "invite_steam")
    local current = lobbyId(status.steamLobbyId)
    if current then
        imgui.text("Lobby ID   " .. current)
        imgui.same_line()
        if imgui.button("Copy") then
            local ok = pcall(function() imgui.set_clipboard_text(current) end)
            if not ok then lobbyInput = current end
            notice(ok and "Lobby ID copied." or "Copy the ID from the Join Lobby ID field.")
        end
    end
    local edited, input = imgui.input_text("Join Lobby ID", lobbyInput)
    if edited then lobbyInput = input end
    if imgui.button("Join Lobby") then
        local id = lobbyId(lobbyInput)
        if id then send("join_steam " .. id) else notice("Enter a numeric Steam lobby ID.") end
    end
    local invited = lobbyId(status.pendingInviteLobbyId) or lobbyId(status.launchConnectLobbyId)
    if invited then
        imgui.same_line()
        button("Join Invited Lobby", "join_steam " .. invited)
        imgui.text("Invitation   " .. invited)
    end
end

local function party()
    imgui.separator()
    imgui.text_colored("Party Roster & Slot Layout", gold)
    local count = status.activeHumanCount or 0
    local size = count > 0 and (count .. "P") or "Waiting for party"
    imgui.text(string.format("%s     %s     %s     Local P%d", size, status.transportMode or "none",
        status.state or "Solo", status.localPlayerId or 0))
    local slots = status.slotRoles or {}
    for i = 1, 4 do
        if i % 2 == 0 then imgui.same_line() end
        imgui.text(string.format("S%d   %-17s", i - 1, slots[i] or "Empty"))
    end
    imgui.text("Main Pawn   " .. (status.localMainPawnMode or "LiveAI"))
    local ok, line = pcall(string.format, "Sync  Motions %d  Hits %d  Climbs %d  Loot %d  Quests %d",
        status.liveMotionWrites or 0, status.hitsApplied or 0, status.climbStatesApplied or 0,
        status.lootDropsApplied or 0, status.questsSynced or 0)
    imgui.text(ok and line or "Sync  unavailable")
    if status.extraPuppetActive then
        local p = status.extraPuppetPos or {}
        imgui.text(string.format("Extra Puppet X   %s   (%.1f, %.1f, %.1f)",
            status.extraPuppetName or "", p[1] or 0, p[2] or 0, p[3] or 0))
    else
        imgui.text("Extra Puppet X   inactive")
    end
end

local function voice()
    imgui.separator()
    imgui.text_colored("Pawn Voice Preservation", gold)
    toggle("Host speaks with own pawn voice in 3P", "hostSpeaksIn3P", "set_host_speaks_3p")
    toggle("3D Audible Pawn Voice", "audioVoiceEnabled", "set_audio_voice")
    imgui.text(string.format("%s     Lines played   %d", status.audioBackend or "subtitle_only",
        status.audibleVoiceCount or 0))
    if status.testHarnessMode then imgui.text_colored("Audio muted in test harness mode.", gold) end
    button("Combat", "voice_emote 6")
    imgui.same_line()
    button("Warning", "voice_emote 8")
    imgui.same_line()
    button("Loot", "voice_emote 5")
    imgui.same_line()
    button("Help", "voice_emote 2")
end

local function loopback()
    if not imgui.tree_node("Local Loopback UDP (Advanced)") then return end
    local edited, input = imgui.input_text("UDP port", portInput)
    if edited then portInput = input end
    local changed, value = imgui.slider_int("Guest player", seat, 2, 4)
    if changed then seat = value end
    local port = portInput:match("^%d+$") and tonumber(portInput)
    if port and port >= 1 and port <= 65535 then
        button("Host UDP", "host_udp " .. port)
        imgui.same_line()
        button("Join UDP", string.format("join_udp %d %d", port, seat))
    else
        imgui.text_colored("Use a port from 1 to 65535.", red)
    end
    imgui.tree_pop()
end

local function panel()
    if not status.updateTicks or os.clock() - sampledAt > 4 then
        imgui.text_colored("Waiting for DD2 co-op status...", gold)
        imgui.separator()
        button("Stop Co-op", "stop_coop")
        return
    end
    guards()
    lobby()
    party()
    voice()
    imgui.separator()
    button("Stop Co-op", "stop_coop")
    loopback()
    local errors = status.errors or {}
    if #errors > 0 then imgui.text_colored("Last error   " .. errors[#errors], red) end
    if os.clock() < feedbackUntil then imgui.text_colored(feedback, gold) end
end

re.on_draw_ui(function()
    refresh()
    if imgui.tree_node("DD2 Co-op (Steam P2P)") then
        if imgui.button(floating and "Hide panel (F9)" or "Show panel (F9)") then floating = not floating end
        panel()
        imgui.tree_pop()
    end
end)

-- Always pair a successful Begin call with End, including collapsed and closed windows.
local function window(name, open, flags, drawBody)
    local ok, visible = pcall(imgui.begin_window, name, open, flags)
    if not ok then return end
    if visible ~= false then pcall(drawBody) end
    pcall(imgui.end_window)
    return visible
end

-- No title, resize, move, scroll, collapse, saved position, focus, mouse or navigation.
local hudFlags = 1 + 2 + 4 + 8 + 16 + 32 + 64 + 256 + 512 + 4096 + 8192 + 65536 + 131072
local function subtitles()
    local lines = status.subtitles
    if type(lines) ~= "table" or #lines == 0 then return end
    local elapsed = (os.clock() - sampledAt) * 1000
    if elapsed >= (lines[#lines].remainingMs or 0) then return end
    local size = imgui.get_display_size()
    imgui.set_next_window_pos({size.x * 0.5, size.y * 0.90}, 1, {0.5, 1})
    window("##dd2_coop_subtitles", nil, hudFlags, function()
        for _, line in ipairs(lines) do
            if elapsed < (line.remainingMs or 0) then
                imgui.text(string.format('%s: "%s" %s', line.speakerLabel, line.lineText, line.directionCue))
            end
        end
    end)
end

re.on_frame(function()
    refresh()
    local ok, down = pcall(function() return reframework:is_key_down(0x78) end)
    if ok then
        if down and not f9Down then floating = not floating end
        f9Down = down
    end
    if floating then
        pcall(imgui.set_next_window_size, {480, 620}, 4)
        if window("DD2 Co-op (Steam P2P)", true, 0, panel) == false then floating = false end
    end
    pcall(subtitles)
end)
