-- DD2 4.2.0.0 / Phase 1A. No method invocation, hooks, raw memory or field writes.
local report_file = "dd2_coop_tdb_evidence.json"
local expected = "60666c7fab078b3bb3f83c1d5784e599e0b2088a23d0199a7bb9a428c4bff84a"
local limits = { types = 96, matches = 512, members = 1600, methods = 192,
    fields = 128, params = 24, elements = 8, snapshots = 16, tdb = 500000 }

local spikes = {
    { id = "A", label = "Party, spawn and puppet capacity",
      roots = "PawnManager CharacterManager PlayerManager PartyManager CharacterFactory PawnFactory Character",
      words = "Player Pawn Character Party Spawn Factory Vocation" },
    { id = "B", label = "Main Pawn, AI, visibility and collision",
      roots = "PawnManager CharacterManager MainPawn Pawn Character BehaviorTree ActionController via.behaviortree.BehaviorTree",
      words = "Pawn BehaviorTree Motion ActionController Collision Visibility AIController" },
    { id = "C", label = "Pawn talk, voice and Wwise",
      roots = "PawnTalkManager TalkManager SoundManager VoiceManager WwiseManager via.wwise.WwiseManager",
      words = "Talk Voice Speech Sound Wwise Ak Speaker Pitch" },
    { id = "D", label = "Save, Rift uploads and Dragonsplague",
      roots = "SaveDataManager PawnUploadManager RiftManager NetworkManager DragonsplagueManager PawnManager StorageManager",
      words = "SaveData SaveManager Upload Rift Storage Plague Dragonsplague Infection" },
    { id = "E", label = "Steam and network status",
      roots = "NetworkManager SteamManager OnlineManager via.network.NetworkManager via.steam.SteamManager",
      words = "Network Steam Online" },
    { id = "F", label = "Active enemies, climbing and grabbing",
      roots = "EnemyManager CharacterManager Enemy Character ClimbController GrabController",
      words = "Enemy Climb Grab Motion ActionController" }
}
local extra = "ItemManager QuestManager RewardManager DropManager VocationManager"
local keywords = {}
local function matches(name, words)
    local list = keywords[words]
    if not list then
        list = {}
        for word in words:lower():gmatch("%S+") do list[#list + 1] = word end
        keywords[words] = list
    end
    local lower = name:lower()
    for _, word in ipairs(list) do
        if lower:find(word, 1, true) then return true end
    end
    return false
end

-- Protect both lookup and invocation, including userdata __index errors.
local function managed(name)
    local ok, obj = pcall(function() return sdk.get_managed_singleton(name) end)
    if ok then return obj, true end
    return nil, false
end

local function read(obj, key, ...)
    if obj == nil then return nil end
    local ok, value = pcall(function(...) return obj[key](obj, ...) end, ...)
    if ok then return value end
    return nil
end

local function full(def)
    local name = read(def, "get_full_name")
    if type(name) == "string" and #name > 0 then return name end
    return "?"
end

local function managed_presence(name)
    local value, ok = managed(name)
    if not ok then return "unavailable" end
    return value ~= nil
end

local function native_presence(name)
    local ok, value = pcall(function() return sdk.get_native_singleton(name) end)
    if not ok then return "unavailable" end
    return value ~= nil
end

local function field_value(obj, key)
    local def = read(obj, "get_type_definition")
    local field = read(def, "get_field", key)
    if read(field, "is_static") == false then return read(field, "get_data", obj) end
    return nil
end

-- Only inspect managed fields. Never execute property getters, even for lists.
-- Live references stay in this function's call tree for one UI frame at most.
local function actor(obj)
    local row = { runtime_type = full(read(obj, "get_type_definition")) }
    for _, key in ipairs({"_IsActive", "_IsMainPawn", "_IsVisible", "_IsCollisionEnabled",
                          "_IsAIEnabled", "_BehaviorTree", "_ClimbController"}) do
        local value = field_value(obj, key)
        if type(value) == "boolean" then
            row[key] = value
        elseif type(value) == "userdata" or type(value) == "table" then
            row[key] = full(read(value, "get_type_definition"))
        end
    end
    return row
end

local function snapshot(owner, field, typename)
    local obj = managed(owner)
    if not obj then return { status = "singleton unavailable" } end
    local value = read(field, "get_data", obj)
    if value == nil then return { status = "null or unreadable" } end
    if type(value) == "boolean" or type(value) == "number" then
        return { value = value }
    end
    local items, size
    if typename:sub(-2) == "[]" then
        items = value
        size = read(items, "get_size")
    elseif typename:find("System.Collections.Generic.List", 1, true) == 1 then
        items = field_value(value, "_items")
        size = field_value(value, "_size")
    else
        return actor(value)
    end
    local capacity = read(items, "get_size")
    if type(size) ~= "number" or type(capacity) ~= "number" or size < 0 or size > capacity then
        return { status = "unknown collection layout" }
    end
    local out = { size = size, capacity = capacity, elements = {}, truncated = size > limits.elements }
    for i = 0, math.min(size, limits.elements) - 1 do
        local item = read(items, "get_element", i)
        local row = { index = i, present = item ~= nil }
        if item then
            row.runtime_type = full(read(item, "get_type_definition"))
            local active = field_value(item, "_IsActive")
            if type(active) == "boolean" then row.active = active end
        end
        out.elements[#out.elements + 1] = row
    end
    return out
end

local live_keys = "player pawn party member character enemy active capacity slot maxcount behavior ai visibility visible collision voice pitch speaker upload plague online connected login networkstatus steamstatus climb grab"
local function can_sample(field)
    if field.static ~= false or not matches(field.name, live_keys) then return false end
    local t = field.type
    if t == "System.Boolean" then return true end
    if t:match("^System%.U?Int%d+$") or t == "System.Single" then
        return matches(field.name, "count capacity limit max slotnum pitch status")
    end
    return t:match("^app%.") or t:match("^via%.") or t:match("^System%.Collections%.Generic%.List.*app%.")
end

local function signature(method)
    local params = read(method, "get_param_types")
    local n = read(method, "get_num_params")
    local row = { name = read(method, "get_name") or "?", static = read(method, "is_static"),
        declaring_type = full(read(method, "get_declaring_type")),
        return_type = full(read(method, "get_return_type")), param_count = n, param_types = {} }
    if type(params) ~= "table" then
        row.params_unavailable = true
        return row
    end
    row.truncated = #params > limits.params or (n ~= nil and n ~= #params)
    for i = 1, math.min(#params, limits.params) do row.param_types[i] = full(params[i]) end
    return row
end

local function inspect(report, name, root)
    local ok, def = pcall(function() return sdk.find_type_definition(name) end)
    if not ok then def = nil end
    local row = { requested = name, full_name = full(def), found = def ~= nil, lookup_ok = ok,
        managed = managed_presence(name), native = native_presence(name),
        fields = {}, methods = {} }
    report.types[#report.types + 1] = row
    if not def then return end
    if report.members >= limits.members then
        row.partial = true
        return
    end

    local fields = read(def, "get_fields")
    local sampled = 0
    if type(fields) == "table" then
        row.field_count = #fields
        for i = report.start, math.min(#fields, report.start + limits.fields - 1) do
            if report.members >= limits.members then break end
            local field = fields[i]
            local f = { name = read(field, "get_name") or "?", type = full(read(field, "get_type")),
                declaring_type = full(read(field, "get_declaring_type")), static = read(field, "is_static"),
                offset_from_base = read(field, "get_offset_from_base"),
                offset_from_fieldptr = read(field, "get_offset_from_fieldptr") }
            row.fields[#row.fields + 1] = f
            report.members = report.members + 1
            if root and row.managed == true and sampled < limits.snapshots and can_sample(f) then
                coroutine.yield()
                f.snapshot = snapshot(name, field, f.type)
                sampled = sampled + 1
                coroutine.yield()
            elseif i % 8 == 0 then coroutine.yield() end
        end
    end
    if report.members >= limits.members then
        row.partial = true
        return
    end
    coroutine.yield()
    local methods = read(def, "get_methods")
    if type(methods) == "table" then
        row.method_count = #methods
        for i = report.start, math.min(#methods, report.start + limits.methods - 1) do
            if report.members >= limits.members then break end
            row.methods[#row.methods + 1] = signature(methods[i])
            report.members = report.members + 1
            if i % 4 == 0 then coroutine.yield() end
        end
    end
    row.partial = row.field_count ~= #row.fields or row.method_count ~= #row.methods
end

local function enumerate(report, words, visit)
    local function consider(name)
        report.scanned = report.scanned + 1
        if name:sub(1, 4) ~= "app." or not matches(name, words) then return end
        report.match_count = report.match_count + 1
        if #report.matches < limits.matches then report.matches[#report.matches + 1] = name end
        visit(name)
    end
    -- Direct indexed access is optional. Do not allocate System.Object's entire
    -- descendant list in one frame on builds that only expose name lookup.
    local has_tdb, tdb = pcall(function() return sdk.get_tdb() end)
    local count = has_tdb and read(tdb, "get_num_types")
    if type(count) == "number" and count > 0 then
        report.source = "sdk.get_tdb"
        report.index_capped = count > limits.tdb
        local resolved = 0
        for i = 0, math.min(count, limits.tdb) - 1 do
            local name = full(read(tdb, "get_type", i))
            if name ~= "?" then resolved = resolved + 1 end
            consider(name)
            if i % 64 == 63 then coroutine.yield() end
            if i == 127 and resolved == 0 then break end
        end
        if resolved > 0 then return end
    end
    local ok, data = pcall(function() return fs.read("dd2_coop_types.txt") end)
    if not ok or type(data) ~= "string" or data:sub(1, 65) ~= expected .. "\n"
        or not (data:match("#complete\n$") or data:match("#capped\n$")) then
        report.source = "known names only (native index missing or incomplete)"
        return
    end
    report.source = "native name index"
    report.index_capped = data:match("#capped\n$") ~= nil
    for name in data:gmatch("[^\n]+") do
        if name:sub(1, 4) == "app." then consider(name) end
        if report.scanned >= limits.tdb then report.index_capped = true break end
        if report.scanned % 128 == 0 then coroutine.yield() end
    end
end

local function scan(report, spike, exact)
    local queue, seen, words = {}, {}, ""
    local function add(name)
        if seen[name] then return end
        if #queue == limits.types then report.types_capped = true return end
        seen[name] = true
        queue[#queue + 1] = name
    end
    local function seed(names)
        for name in names:gmatch("%S+") do
            add(name:find(".", 1, true) and name or "app." .. name)
        end
    end
    if exact then
        add(exact)
        report.source = "exact name"
    else
        for _, group in ipairs(spikes) do
            if not spike or spike == group then
                seed(group.roots)
                words = words .. " " .. group.words
            end
        end
        if not spike then
            seed(extra)
            words = words .. " Item Drop Reward Quest"
        end
    end
    local roots = #queue
    for i = 1, roots do
        inspect(report, queue[i], true)
        coroutine.yield()
    end
    if not exact then
        enumerate(report, words, add)
        for i = roots + 1, #queue do
            inspect(report, queue[i], false)
            coroutine.yield()
        end
    end
    report.matches_capped = report.match_count > #report.matches
    report.members_capped = report.members >= limits.members
end

local job, current, complete
local status = "Select a spike or scan all groups."
local exact_name, start_at = "app.PawnManager", "1"
local auto_frames = 0
local batch_checked_frame = 0
local batch_done = false
local batch_waiting_world = false
local batch_wait_frames = 0
local batch_settle_frames = 0
local batch_queue = nil
local batch_index = 0
local batch_results = nil
local batch_in_world = false

local function report_filename(report)
    if report and report.spike and report.spike ~= "all" and report.spike ~= "exact" then
        return "dd2_coop_spike_" .. tostring(report.spike) .. ".json"
    end
    return report_file
end

local function dump(report)
    local fname = report_filename(report)
    local ok, written = pcall(function() return json.dump_file(fname, report, -1) end)
    if ok and written == true then
        status = "Saved " .. fname
        return true
    else
        status = "Write failed. Check reframework/data and retry."
        return false
    end
end

local function any_world_singleton_present()
    for _, name in ipairs({ "app.PlayerManager", "app.PawnManager", "app.CharacterManager" }) do
        local obj, ok = managed(name)
        if ok and obj ~= nil then
            -- Also check common live fields are readable (non-title screen heuristic).
            local def = read(obj, "get_type_definition")
            if def ~= nil then return true end
        end
    end
    return false
end

local function check_batch_trigger()
    if batch_done or batch_waiting_world or batch_queue ~= nil or job ~= nil then return end
    batch_checked_frame = batch_checked_frame + 1
    if batch_checked_frame % 30 ~= 1 then return end
    local ok, flag = pcall(function() return fs.read("dd2_coop_autorun_spikes.flag") end)
    if ok and type(flag) == "string" and #flag > 0 then
        batch_waiting_world = true
        batch_wait_frames = 0
        batch_settle_frames = 0
        status = "Batch trigger detected; waiting for gameplay singletons..."
    end
end

local function begin(spike, exact, save)
    if job then return end
    auto_frames = 0
    -- Reset per-spike member budget cleanly when running individual spikes.
    current = { schema = 1, target = "DD2 4.2.0.0", expected_sha256 = expected,
        spike = spike and spike.id or (exact and "exact" or "all"), limits = limits,
        start = exact and math.max(1, math.min(100000, math.floor(tonumber(start_at) or 1))) or 1,
        types = {}, matches = {}, scanned = 0, match_count = 0, members = 0 }
    status = "Scanning on UpdateBehavior game thread"
    job = coroutine.create(function()
        scan(current, spike, exact)
        coroutine.yield()
        complete = current
        status = "Inspection complete. Use Save snapshot to export."
        if save then dump(complete) end
    end)
end

local function step_batch()
    check_batch_trigger()
    if batch_waiting_world then
        batch_wait_frames = batch_wait_frames + 1
        if any_world_singleton_present() then
            batch_in_world = true
            batch_settle_frames = batch_settle_frames + 1
        end
        if batch_settle_frames >= 90 or batch_wait_frames >= 600 then
            batch_waiting_world = false
            batch_queue = spikes
            batch_index = 1
            batch_results = {}
            status = "Starting hands-free Spike A-F batch export..."
        else
            return
        end
    end
    if batch_queue ~= nil and job == nil then
        if batch_index <= #batch_queue then
            local g = batch_queue[batch_index]
            batch_index = batch_index + 1
            begin(g, nil, true)
        else
            local summary = {
                schema = 1,
                status = "complete",
                target = "DD2 4.2.0.0",
                expected_sha256 = expected,
                in_world = batch_in_world,
                waited_frames = batch_wait_frames,
                spikes = batch_results,
            }
            pcall(function() json.dump_file("dd2_coop_spikes_done.json", summary, -1) end)
            batch_queue = nil
            batch_results = nil
            batch_done = true
            status = "Batch Spike A-F export complete (dd2_coop_spikes_done.json)."
        end
    end
end

local function step()
    if auto_frames > 0 then
        auto_frames = auto_frames - 1
        if auto_frames == 0 then begin(nil, nil, true) end
    end
    if not job then
        step_batch()
        return
    end
    local ok, err = coroutine.resume(job)
    if not ok then status = "Stopped safely. " .. tostring(err):sub(1, 160) end
    if not ok or coroutine.status(job) == "dead" then
        if batch_results ~= nil and complete ~= nil then
            batch_results[#batch_results + 1] = {
                id = complete.spike,
                file = report_filename(complete),
                types = #complete.types,
                members = complete.members,
                matches = complete.match_count,
                source = complete.source or "unknown",
                ok = ok,
            }
        end
        job, current = nil, nil
    end
end

local function show_results(report)
    imgui.text(("Group %s  |  %d types  |  %d members  |  %d names checked"):format(
        report.spike, #report.types, report.members, report.scanned))
    if report.source then imgui.text(report.source) end
    if report.members_capped or report.types_capped or report.matches_capped or report.index_capped then
        imgui.text("Limit reached. Inspect an exact type for more detail.")
    end
    if job then return end
    for i, row in ipairs(report.types) do
        local title = ("%s  [managed %s, native %s]##%d"):format(
            row.requested, tostring(row.managed), tostring(row.native), i)
        if imgui.tree_node(title) then
            if not row.found then
                imgui.text("Type unavailable")
            else
                imgui.text(("%d fields, %d methods%s"):format(#row.fields, #row.methods,
                    row.partial and " (partial)" or ""))
                for _, f in ipairs(row.fields) do
                    local s = f.snapshot
                    if s then
                        local summary = s.status or s.runtime_type or tostring(s.value)
                        if s.elements then summary = ("%d entries / %d capacity"):format(s.size, s.capacity) end
                        imgui.text(f.name .. " = " .. summary)
                        for _, item in ipairs(s.elements or {}) do
                            imgui.text(("  [%d] %s"):format(item.index, item.runtime_type or "empty"))
                        end
                    end
                end
                if imgui.tree_node("Signatures") then
                    for _, m in ipairs(row.methods) do
                        imgui.text(m.return_type .. " " .. m.name .. "(" .. table.concat(m.param_types, ", ") .. ")")
                    end
                    for _, f in ipairs(row.fields) do
                        imgui.text(f.type .. " " .. f.name .. "  +" .. tostring(f.offset_from_base or "?"))
                    end
                    imgui.tree_pop()
                end
            end
            imgui.tree_pop()
        end
    end
end

-- H1: Run all live object/TDB reads on the UpdateBehavior game thread, never inside on_draw_ui.
if re.on_application_entry then
    re.on_application_entry("UpdateBehavior", function()
        step()
    end)
else
    re.on_frame(function()
        step()
    end)
end

re.on_draw_ui(function()
    if not imgui.tree_node("DD2 Co-op Phase 1A Discovery") then return end
    imgui.text("Read-only inspection on UpdateBehavior thread. Run spikes individually for full budgets.")
    imgui.text(status)
    if job then
        if imgui.button("Cancel scan") then
            job, current, status = nil, nil, "Cancelled. Previous snapshot retained."
        end
    else
        local changed, enabled = imgui.checkbox("Auto-run once after 60 UI frames", auto_frames > 0)
        if changed then auto_frames = enabled and 60 or 0 end
        if imgui.button("Scan all and export JSON") then begin(nil, nil, true) end
        if complete and imgui.button("Save snapshot") then dump(complete) end
        for _, group in ipairs(spikes) do
            if imgui.button("Spike " .. group.id .. " - " .. group.label) then begin(group) end
        end
        local edited, value = imgui.input_text("Exact type", exact_name)
        if edited then exact_name = value end
        edited, value = imgui.input_text("First member (1-based)", start_at)
        if edited then start_at = value end
        if imgui.button("Inspect exact type") then
            if #exact_name <= 512 and (exact_name:match("^app%.%S+$") or exact_name:match("^via%.%S+$")) then
                begin(nil, exact_name, false)
            else
                status = "Enter an app.* or via.* type name."
            end
        end
    end
    if current or complete then show_results(current or complete) end
    imgui.tree_pop()
end)
