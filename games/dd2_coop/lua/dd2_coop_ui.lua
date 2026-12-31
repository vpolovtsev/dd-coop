-- Native UpdateBehavior owns all writes. The HUD borrows live transforms for one frame only.
local status, sampledAt, nextRead = {}, 0, 0
local floating, f9Down = false, false
local lobbyInput, portInput, seat = "", "27030", 2
local feedback, feedbackUntil = "", 0
local nameplateLive, nameplateFallback = 0, 0
local nameplateErrorLogged, nameplateOffscreenLogged, nameplateLiveLogged = false, false, false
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
    if not status.isHost and status.state == "Active" then
        local t = status.hostWorldTime or {}
        imgui.text(string.format("Host   Day %d   %02d:%02d     Weather %d",
            t.day or 0, t.hour or 0, t.minute or 0, status.hostWeather or 0))
        if status.hasHostPose and status.inGame and not status.saveWriteInProgress and not status.saveManagerBusy then
            button("Teleport to Host", "warp_to_host")
        else
            imgui.text_colored("Teleport unavailable", gold)
        end
    end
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
    imgui.text(string.format("Nameplate samples   Live %d   Hidden %d", nameplateLive, nameplateFallback))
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

local function drawPanel()
    refresh()
    if imgui.tree_node("DD2 Co-op (Steam P2P)") then
        pcall(function()
            if imgui.button(floating and "Hide panel (F9)" or "Show panel (F9)") then floating = not floating end
            panel()
        end)
        imgui.tree_pop()
    end
end

pcall(function() re.on_draw_ui(function() pcall(drawPanel) end) end)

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

-- Equivalent to (cid & 0xFFFFFFFF) == (id & 0xFFFFFFFF), including on Lua 5.2
-- where the bitwise operator would keep the entire script from loading.
local function uint32(value)
    if type(value) ~= "number" or value % 1 ~= 0 then return nil end
    return value % 4294967296
end

local function validPosition(p)
    return p and math.abs(p.x) < math.huge and math.abs(p.y) < math.huge and math.abs(p.z) < math.huge
end

local function headPosition(transform)
    local head = transform:call("getJointByName(System.String)", "Head")
    if not head or head:call("get_Valid") == false then return end
    local p = head:call("get_Position")
    if validPosition(p) then return Vector3f.new(p.x, p.y + 0.32, p.z) end
end

local function livePosition(id)
    id = uint32(id)
    if not id or id == 0 then return nil, "invalid character ID" end
    local manager = sdk.get_managed_singleton("app.PawnManager")
    if not manager then return nil, "pawn manager unavailable" end
    local character = nil
    local list = manager:call("get_PawnCharacterList()")
    if list then
        local count = list:call("get_Count()") or 0
        for i = 0, count - 1 do
            local candidate = list:call("get_Item(System.Int32)", i)
            if candidate and uint32(candidate:call("get_CharaID")) == id then
                character = candidate
                break
            end
        end
    end
    if not character then
        local ok, pawn = pcall(function() return manager:call("getPartyPawn(app.CharacterID,System.Boolean)", id, false) end)
        if ok and pawn then
            character = pawn:call("get_CachedCharacter") or pawn:call("get_Owner")
        end
    end
    if not character then return nil, "party pawn missing" end
    local cid = character:call("get_CharaID")
    if uint32(cid) ~= id then return nil, "character ID mismatch" end
    local transform = character:call("get_Transform")
    if not transform then return nil, "transform unavailable" end
    local ok, head = pcall(headPosition, transform)
    if ok and head then return head, true end
    local p = transform:call("get_Position")
    if not validPosition(p) then return nil, "live position unavailable" end
    return Vector3f.new(p.x, p.y + 1.85, p.z), false
end

local function logDiag(msg)
    if log and log.info then log.info(msg) else print(msg) end
end

local function nameplate(actor)
    if actor.offLeash or actor.boundCharaId == 0 then return end
    local live, pos, extra = pcall(livePosition, actor.boundCharaId)
    if not live or not pos then
        -- Count suppressed JSON fallbacks. Never project a stale network position.
        nameplateFallback = nameplateFallback + 1
        if nameplateFallback == 1 then
            logDiag("[DD2 Co-op] Nameplate hidden: " .. tostring(live and extra or pos))
        end
        return
    end
    local usedHead = extra == true
    nameplateLive = nameplateLive + 1
    local screen = draw.world_to_screen(pos)
    if not screen then
        if not nameplateOffscreenLogged then
            nameplateOffscreenLogged = true
            logDiag(string.format("[DD2 Co-op] Nameplate offscreen: %s pos=(%.2f,%.2f,%.2f) head=%s",
                tostring(actor.displayName or actor.playerId), pos.x, pos.y, pos.z, tostring(usedHead)))
        end
        return
    end
    local name = actor.displayName
    if not name or name == "" then name = "P" .. tostring(actor.playerId) end
    local label = string.format("%s (Lv.%d)", name, actor.level or 1)
    local downed = actor.downed == true
    if downed then label = label .. "  [DOWN]" end
    if not nameplateLiveLogged then
        nameplateLiveLogged = true
        logDiag(string.format("[DD2 Co-op] Nameplate live: %s at (%.1f, %.1f) head=%s",
            label, screen.x, screen.y, tostring(usedHead)))
    end
    local ok, size = pcall(imgui.calc_text_size, label)
    local width = ok and size and size.x or #label * 7
    local cx, top = math.floor(screen.x + 0.5), math.floor(screen.y + 0.5)
    local left = cx - math.floor(width * 0.5)
    draw.text(label, left + 1, top + 1, 0xFF08080B)
    draw.text(label, left, top, downed and red or 0xFFFFFFFF)
    if (actor.maxHp or 0) <= 0 then return end
    local hp = downed and 0 or math.max(0, math.min(1, (actor.hp or 0) / actor.maxHp))
    local barY = top + math.ceil(ok and size and size.y or 16) + 3
    draw.filled_rect(cx - 49, barY, 98, 6, downed and red or 0xF008080B)
    draw.filled_rect(cx - 48, barY + 1, 96, 4, 0xF02A2828)
    if hp > 0 then
        draw.filled_rect(cx - 48, barY + 1, math.max(1, math.floor(96 * hp + 0.5)), 4, hp < 0.25 and red or green)
    end
end

local function dialogue()
    local lines = status.dialogueLines or {}
    local elapsed = (os.clock() - sampledAt) * 1000
    local active = {}
    for _, line in ipairs(lines) do
        if (line.remainingMs or 0) > elapsed then active[#active + 1] = line end
    end
    if #active == 0 then return end
    local size = imgui.get_display_size()
    imgui.set_next_window_pos({size.x * 0.5, size.y * 0.79}, 1, {0.5, 1})
    imgui.set_next_window_size({math.min(680, size.x * 0.65), 0}, 1)
    window("##dd2_coop_dialogue", nil, hudFlags, function()
        imgui.text_colored("NPC Dialogue Listen-In", gold)
        imgui.separator()
        for i = math.max(1, #active - 2), #active do
            local line = active[i]
            imgui.text_colored(line.speakerName or "NPC", green)
            if not pcall(imgui.text_wrapped, line.text or "") then imgui.text(line.text or "") end
        end
    end)
end

local function frame()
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
    if status.state == "Active" and os.clock() - sampledAt < 4 then
        if status.inGame then
            for _, actor in ipairs(status.remoteActors or {}) do
                local ok, err = pcall(nameplate, actor)
                if not ok and not nameplateErrorLogged then
                    nameplateErrorLogged = true
                    logDiag("[DD2 Co-op] Nameplate error: " .. tostring(err))
                end
            end
        end
        pcall(dialogue)
    end
    pcall(subtitles)
end

pcall(function() re.on_frame(function() pcall(frame) end) end)
