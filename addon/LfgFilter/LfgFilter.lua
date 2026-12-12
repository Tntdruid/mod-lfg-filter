-- LfgFilter: client UI for the AzerothCore module mod-lfg-filter (WoW 3.3.5a)
--
-- Talks to the server through chat commands (.lfgfilter data, set, scope,
-- skipdone, clear). The answers are system messages starting with "LFGF:",
-- described in mod_lfg_filter.cpp, and are hidden from the chat window.

local ADDON = "LfgFilter"
local FRAME_WIDTH = 420
local ROW_HEIGHT = 20
local NUM_ROWS = 15
local LIST_TOP = 146
local LIST_BOTTOM = 80
local ANSWER_TIMEOUT = 5

-- Lock reasons the module sends, see LOCK_EXCLUDED in mod_lfg_filter.cpp
local LOCK_EXCLUDED = 1100
local LOCK_DONE_TODAY = 1101
local LOCK_PROGRESSION = 1200 -- + the progression, for mod-individual-progression
local MAX_PROGRESSION = 18

local EXPANSIONS = {
    [0] = { name = "Classic", color = "ffd000" },
    [1] = { name = "The Burning Crusade", color = "40ff40" },
    [2] = { name = "Wrath of the Lich King", color = "40c0ff" },
}

local dungeons = {}      -- list of { exp, min, max, nId, nOff, hId, hOff, name }
local byId = {}          -- dungeon id -> entry (both normal and heroic ids)
local doneToday = {}     -- dungeon id -> true
local progression = {}   -- dungeon id -> progression the character still needs
local party = {}         -- list of { name, ids = { [dungeon id] = true } }
local pools = {}         -- list of random queues { id, open, filtered, name }
local options            -- { accountWide, skipDone }; nil on servers before 1.1.0
local queued = false
local incoming           -- the same data while it is being received
local rows = {}          -- flattened rows shown in the list
local loaded = false
local disabled = false
local waiting            -- seconds since the last request, nil once answered
local refreshIn          -- seconds until a delayed request

LfgFilterDB = LfgFilterDB or {}
LfgFilterGlobalDB = LfgFilterGlobalDB or {}

local function L(key)
    return (LfgFilterTexts[LfgFilterGlobalDB.language] or LfgFilterTexts.en)[key]
end

-- ---------------------------------------------------------------------------
-- Server communication
-- ---------------------------------------------------------------------------

local function SendCommand(cmd)
    SendChatMessage(".lfgfilter " .. cmd, "SAY")
end

local function RequestData()
    refreshIn = nil
    waiting = 0
    SendCommand("data")
end

local function RefreshClientLocks()
    if RequestLFDPlayerLockInfo then RequestLFDPlayerLockInfo() end
    if RequestLFDPartyLockInfo and GetNumPartyMembers() > 0 then RequestLFDPartyLockInfo() end
end

local UpdateList -- forward

local function ReadIds(text, into)
    for id in text:gmatch("%d+") do into[tonumber(id)] = true end
end

local function SetPool(list, id, open, filtered, name)
    local pool
    for _, p in ipairs(list) do
        if p.id == id then pool = p end
    end
    if not pool then
        pool = { id = id }
        tinsert(list, pool)
    end
    pool.open, pool.filtered, pool.name = open, filtered, name
end

local function ReadDungeon(rest)
    local exp, min, max, nId, nOff, hId, hOff, name =
        rest:match("^(%d+):(%d+):(%d+):(%d+):(%d):(%d+):(%d):(.*)$")
    if not (exp and incoming) then return end
    tinsert(incoming.dungeons, {
        exp = tonumber(exp), min = tonumber(min), max = tonumber(max),
        nId = tonumber(nId), nOff = nOff == "1",
        hId = tonumber(hId), hOff = hOff == "1",
        name = name,
    })
end

local function ReadPartyMember(rest)
    local name, ids = rest:match("^([^:]+):(.*)$")
    if not (name and incoming) then return end
    local list = incoming.party
    -- long lists arrive as several lines for the same player
    if not (list[#list] and list[#list].name == name) then
        tinsert(list, { name = name, ids = {} })
    end
    ReadIds(ids, list[#list].ids)
end

local function FinishData()
    if not incoming then return end
    dungeons, doneToday, party = incoming.dungeons, incoming.done, incoming.party
    progression = incoming.progression
    pools, options, queued = incoming.pools, incoming.options, incoming.queued
    incoming = nil
    wipe(byId)
    for _, d in ipairs(dungeons) do
        if d.nId > 0 then byId[d.nId] = d end
        if d.hId > 0 then byId[d.hId] = d end
    end
    loaded, disabled, waiting = true, false, nil
    UpdateList()
end

local function ReadSet(rest)
    local id, off = rest:match("^(%d+):(%d)$")
    id = tonumber(id)
    local d = id and byId[id]
    if d then
        if d.nId == id then d.nOff = off == "1" end
        if d.hId == id then d.hOff = off == "1" end
    end
    UpdateList()
    RefreshClientLocks()
end

local handlers = {
    BEGIN = function()
        incoming = { dungeons = {}, done = {}, progression = {}, party = {}, pools = {}, queued = false }
    end,
    END = FinishData,
    D = ReadDungeon,
    P = ReadPartyMember,
    SET = ReadSet,
    O = function(rest)
        local account, skip = rest:match("^(%d):(%d)$")
        if account and incoming then
            incoming.options = { accountWide = account == "1", skipDone = skip == "1" }
        end
    end,
    T = function(rest)
        if incoming then ReadIds(rest, incoming.done) end
    end,
    L = function(rest)
        local required, ids = rest:match("^(%d+):(.*)$")
        if not (required and incoming) then return end
        for id in ids:gmatch("%d+") do incoming.progression[tonumber(id)] = tonumber(required) end
    end,
    -- R and Q also come after SET, outside BEGIN/END
    R = function(rest)
        local id, open, filtered, name = rest:match("^(%d+):(%d+):(%d+):(.*)$")
        if not id then return end
        SetPool(incoming and incoming.pools or pools, tonumber(id), tonumber(open), tonumber(filtered), name)
        if not incoming then UpdateList() end
    end,
    Q = function(rest)
        if incoming then
            incoming.queued = rest == "1"
        else
            queued = rest == "1"
            UpdateList()
        end
    end,
    ERR = function(rest)
        waiting = nil
        if rest == "disabled" then
            disabled = true
            UpdateList()
        else
            DEFAULT_CHAT_FRAME:AddMessage("|cffff4040LfgFilter:|r " .. rest)
        end
    end,
}

local function HandleLine(msg)
    local kind, rest = msg:match("^LFGF:(%u+):?(.*)$")
    if kind and handlers[kind] then handlers[kind](rest) end
end

-- Hide protocol lines in every chat frame
ChatFrame_AddMessageEventFilter("CHAT_MSG_SYSTEM", function(_, _, msg)
    if msg and msg:sub(1, 5) == "LFGF:" then
        return true
    end
end)

-- ---------------------------------------------------------------------------
-- Main frame
-- ---------------------------------------------------------------------------

local frame = CreateFrame("Frame", "LfgFilterFrame", UIParent)
frame:SetWidth(FRAME_WIDTH)
frame:SetHeight(LIST_TOP + NUM_ROWS * ROW_HEIGHT + LIST_BOTTOM)
frame:SetPoint("CENTER")
frame:SetFrameStrata("DIALOG")
frame:SetClampedToScreen(true)
frame:SetMovable(true)
frame:EnableMouse(true)
frame:RegisterForDrag("LeftButton")
frame:SetScript("OnDragStart", frame.StartMoving)
frame:SetScript("OnDragStop", frame.StopMovingOrSizing)
frame:SetBackdrop({
    bgFile = "Interface\\DialogFrame\\UI-DialogBox-Background",
    edgeFile = "Interface\\DialogFrame\\UI-DialogBox-Border",
    tile = true, tileSize = 32, edgeSize = 32,
    insets = { left = 11, right = 12, top = 12, bottom = 11 },
})
frame:Hide()
tinsert(UISpecialFrames, "LfgFilterFrame") -- close with Escape

local localized = {} -- { widget, text key }

local function Localize(widget, key)
    tinsert(localized, { widget, key })
    return widget
end

local title = Localize(frame:CreateFontString(nil, "OVERLAY", "GameFontNormalLarge"), "title")
title:SetPoint("TOP", 0, -18)

local closeX = CreateFrame("Button", nil, frame, "UIPanelCloseButton")
closeX:SetPoint("TOPRIGHT", -6, -6)

local help = Localize(frame:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall"), "help")
help:SetPoint("TOPLEFT", 20, -44)
help:SetPoint("TOPRIGHT", -20, -44)
help:SetJustifyH("LEFT")

local function Option(name, key, y, onClick)
    local cb = CreateFrame("CheckButton", name, frame, "UICheckButtonTemplate")
    cb:SetWidth(24)
    cb:SetHeight(24)
    cb:SetPoint("TOPLEFT", 16, y)
    cb:SetScript("OnClick", function(self) onClick(self:GetChecked() and true or false) end)
    Localize(_G[name .. "Text"], key)
    return cb
end

local onlyMine = Option("LfgFilterOnlyMine", "onlyMine", -58, function(checked)
    LfgFilterDB.onlyMyLevel = checked
    UpdateList()
end)

local accountWide = Option("LfgFilterAccountWide", "accountWide", -80, function(checked)
    SendCommand("scope " .. (checked and "account" or "character"))
    RequestData()
    RefreshClientLocks()
end)

local skipDone = Option("LfgFilterSkipDone", "skipDone", -102, function(checked)
    SendCommand("skipdone " .. (checked and "on" or "off"))
    RequestData()
    RefreshClientLocks()
end)

local colN = Localize(frame:CreateFontString(nil, "OVERLAY", "GameFontNormalSmall"), "normal")
colN:SetPoint("TOPRIGHT", -76, -130)
local colH = Localize(frame:CreateFontString(nil, "OVERLAY", "GameFontNormalSmall"), "heroic")
colH:SetPoint("TOPRIGHT", -36, -130)

local notice = frame:CreateFontString(nil, "OVERLAY", "GameFontRedSmall")
notice:SetPoint("BOTTOMLEFT", 20, 60)
notice:SetPoint("BOTTOMRIGHT", -20, 60)
notice:SetJustifyH("LEFT")

local status = frame:CreateFontString(nil, "OVERLAY", "GameFontDisableSmall")
status:SetPoint("BOTTOMLEFT", 20, 45)

local scroll = CreateFrame("ScrollFrame", "LfgFilterScroll", frame, "FauxScrollFrameTemplate")
scroll:SetPoint("TOPLEFT", 16, -LIST_TOP)
scroll:SetPoint("BOTTOMRIGHT", -36, LIST_BOTTOM)
scroll:SetScript("OnVerticalScroll", function(self, offset)
    FauxScrollFrame_OnVerticalScroll(self, offset, ROW_HEIGHT, UpdateList)
end)

local function OnToggle(self)
    local id = self.dungeonId
    if not id then return end
    SendCommand("set " .. id .. " " .. (self:GetChecked() and 0 or 1))
end

local function MakeCheck(parent)
    local cb = CreateFrame("CheckButton", nil, parent, "UICheckButtonTemplate")
    cb:SetWidth(22)
    cb:SetHeight(22)
    cb:SetScript("OnClick", OnToggle)
    return cb
end

-- Names of the group members who skip this dungeon, with the difficulty when
-- they only skip one of the two.
local function SkippedBy(d)
    local names = {}
    for _, member in ipairs(party) do
        local n = d.nId > 0 and member.ids[d.nId]
        local h = d.hId > 0 and member.ids[d.hId]
        if n or h then
            local suffix = ""
            if d.nId > 0 and d.hId > 0 and not (n and h) then
                suffix = " (" .. L(n and "normal" or "heroic") .. ")"
            end
            tinsert(names, member.name .. suffix)
        end
    end
    return names
end

local function IsDone(d)
    return doneToday[d.nId] or doneToday[d.hId] or false
end

local function NeedsProgression(d)
    return progression[d.nId] or progression[d.hId]
end

local function ShowRowTooltip(row)
    local d = row.dungeon
    if not d then return end
    local names = SkippedBy(d)
    local required = NeedsProgression(d)
    if #names == 0 and not IsDone(d) and not required then return end

    GameTooltip:SetOwner(row, "ANCHOR_RIGHT")
    GameTooltip:AddLine(d.name)
    if required then
        GameTooltip:AddLine(format(L("needsProgression"), required), 1, 0.25, 0.25)
    end
    if IsDone(d) then
        GameTooltip:AddLine(L(options and options.skipDone and "doneSkipped" or "doneToday"), 0.25, 1, 0.25)
    end
    if #names > 0 then
        GameTooltip:AddLine(L("skippedBy"), 1, 0.5, 0.25)
        for _, name in ipairs(names) do
            GameTooltip:AddLine("  " .. name, 1, 1, 1)
        end
    end
    GameTooltip:Show()
end

local rowFrames = {}
for i = 1, NUM_ROWS do
    local row = CreateFrame("Frame", nil, frame)
    row:SetHeight(ROW_HEIGHT)
    row:SetPoint("TOPLEFT", scroll, "TOPLEFT", 4, -(i - 1) * ROW_HEIGHT)
    row:SetPoint("RIGHT", frame, "RIGHT", -20, 0)
    row:EnableMouse(true)
    row:SetScript("OnEnter", ShowRowTooltip)
    row:SetScript("OnLeave", function() GameTooltip:Hide() end)

    row.name = row:CreateFontString(nil, "OVERLAY", "GameFontHighlight")
    row.name:SetPoint("LEFT", 0, 0)
    row.name:SetWidth(210)
    row.name:SetHeight(ROW_HEIGHT)
    row.name:SetJustifyH("LEFT")

    row.level = row:CreateFontString(nil, "OVERLAY", "GameFontDisableSmall")
    row.level:SetPoint("LEFT", row.name, "RIGHT", 2, 0)

    -- Padlock when the progression is missing, else a check mark when done today
    row.done = row:CreateTexture(nil, "OVERLAY")
    row.done:SetWidth(14)
    row.done:SetHeight(14)
    row.done:SetPoint("LEFT", row.name, "RIGHT", 36, 0)

    row.party = row:CreateFontString(nil, "OVERLAY", "GameFontNormalSmall")
    row.party:SetPoint("LEFT", row.name, "RIGHT", 52, 0)

    row.n = MakeCheck(row)
    row.n:SetPoint("RIGHT", row, "RIGHT", -62, 0)
    row.h = MakeCheck(row)
    row.h:SetPoint("RIGHT", row, "RIGHT", -22, 0)

    rowFrames[i] = row
end

local function SetupCheck(cb, id, off)
    if id and id > 0 then
        cb.dungeonId = id
        cb:SetChecked(not off)
        cb:Show()
    else
        cb.dungeonId = nil
        cb:Hide()
    end
end

local function BuildRows()
    wipe(rows)
    local level = UnitLevel("player")
    local lastExp
    for _, d in ipairs(dungeons) do
        -- heroics open at 70 (TBC) / 80 (WotLK), beyond the normal-mode range
        local heroicMin = (d.exp == 1 and 70) or (d.exp == 2 and 80) or nil
        local show = not LfgFilterDB.onlyMyLevel
            or (level >= d.min and level <= d.max)
            or (d.hId > 0 and heroicMin and level >= heroicMin and level <= heroicMin + 5)
        if show then
            if d.exp ~= lastExp then
                tinsert(rows, { header = d.exp })
                lastExp = d.exp
            end
            tinsert(rows, d)
        end
    end
end

local function ShowRow(row, data)
    if not data then
        row.dungeon = nil
        row:Hide()
        return
    end

    if data.header then
        local e = EXPANSIONS[data.header] or { name = "?", color = "ffffff" }
        row.dungeon = nil
        row.name:SetText("|cff" .. e.color .. e.name .. "|r")
        row.level:SetText("")
        row.party:SetText("")
        row.done:Hide()
        SetupCheck(row.n, nil)
        SetupCheck(row.h, nil)
    else
        local off = NeedsProgression(data) or (data.nId > 0 and data.nOff) or (data.hId > 0 and data.hOff)
        local skippedBy = #SkippedBy(data)
        row.dungeon = data
        row.name:SetText((off and "|cff999999" or "") .. "  " .. data.name .. (off and "|r" or ""))
        row.level:SetText(data.min .. "-" .. data.max)
        row.party:SetText(skippedBy > 0 and ("|cffff8040(" .. skippedBy .. ")|r") or "")
        if NeedsProgression(data) then
            row.done:SetTexture("Interface\\LFGFrame\\UI-LFG-ICON-LOCK")
            row.done:SetTexCoord(0, 0.71875, 0, 0.875)
            row.done:Show()
        elseif IsDone(data) then
            row.done:SetTexture("Interface\\RaidFrame\\ReadyCheck-Ready")
            row.done:SetTexCoord(0, 1, 0, 1)
            row.done:Show()
        else
            row.done:Hide()
        end
        SetupCheck(row.n, data.nId, data.nOff)
        SetupCheck(row.h, data.hId, data.hOff)
    end
    row:Show()
end

-- The most important thing to tell the player, or ""
local function NoticeText()
    local empty = {}
    for _, p in ipairs(pools) do
        if p.open == 0 and p.filtered > 0 then tinsert(empty, p.name) end
    end
    if #empty > 0 then return format(L("emptyPool"), table.concat(empty, ", ")) end
    if queued then return L("queued") end
    return ""
end

local function StatusText()
    if disabled then return L("disabled") end
    if not loaded then
        return L(waiting and waiting < ANSWER_TIMEOUT and "loading" or "noAnswer")
    end
    local count = 0
    for _, d in ipairs(dungeons) do
        if d.nId > 0 and d.nOff then count = count + 1 end
        if d.hId > 0 and d.hOff then count = count + 1 end
    end
    return count == 0 and L("noneExcluded") or format(L("excluded"), count)
end

local UpdateClassicButton

UpdateList = function()
    if not frame:IsShown() then return end

    BuildRows()
    FauxScrollFrame_Update(scroll, #rows, NUM_ROWS, ROW_HEIGHT)
    local offset = FauxScrollFrame_GetOffset(scroll)
    for i = 1, NUM_ROWS do
        ShowRow(rowFrames[i], rows[i + offset])
    end

    onlyMine:SetChecked(LfgFilterDB.onlyMyLevel)
    if options then
        accountWide:SetChecked(options.accountWide)
        skipDone:SetChecked(options.skipDone)
        accountWide:Show()
        skipDone:Show()
    else
        accountWide:Hide()
        skipDone:Hide()
    end
    UpdateClassicButton()
    notice:SetText(NoticeText())
    status:SetText(StatusText())
end

local function Button(key, width, onClick)
    local b = CreateFrame("Button", nil, frame, "UIPanelButtonTemplate")
    b:SetWidth(width)
    b:SetHeight(22)
    b:SetScript("OnClick", onClick)
    return key and Localize(b, key) or b
end

local reload = Button("refresh", 90, RequestData)
reload:SetPoint("BOTTOMLEFT", 18, 18)

local allowAll = Button("allowAll", 100, function()
    SendCommand("clear")
    RequestData()
    RefreshClientLocks()
end)
allowAll:SetPoint("LEFT", reload, "RIGHT", 6, 0)

local done = Button("close", 80, function() frame:Hide() end)
done:SetPoint("BOTTOMRIGHT", -18, 18)

local language = Button(nil, 80)
language:SetPoint("RIGHT", done, "LEFT", -6, 0)

-- The client hides Random Classic after level 58. From then on the module lists
-- it among the queues for as long as classic dungeons are open to the player.
local RANDOM_CLASSIC = 258
local RANDOM_CLASSIC_MAX_LEVEL = 58

local function JoinRandomClassic()
    local _, tank, healer, dps = GetLFGRoles()
    local roles = (tank and " tank" or "") .. (healer and " healer" or "") .. (dps and " dps" or "")
    if roles == "" then
        DEFAULT_CHAT_FRAME:AddMessage("|cffffd000LfgFilter:|r " .. L("classicNoRole"))
        return
    end
    SendCommand("classic" .. roles)
end

local classic = Button("classic", 120, JoinRandomClassic)
classic:SetPoint("TOPLEFT", 18, -123)
classic:SetScript("OnEnter", function(self)
    GameTooltip:SetOwner(self, "ANCHOR_RIGHT")
    GameTooltip:AddLine(L("classic"))
    GameTooltip:AddLine(L("classicHelp"), 1, 1, 1, 1)
    GameTooltip:Show()
end)
classic:SetScript("OnLeave", function() GameTooltip:Hide() end)
classic:Hide()

local function IsClassicHidden()
    return UnitLevel("player") > RANDOM_CLASSIC_MAX_LEVEL
end

local function CanJoinClassic()
    if not IsClassicHidden() then return false end
    for _, p in ipairs(pools) do
        if p.id == RANDOM_CLASSIC then return true end
    end
    return false
end

UpdateClassicButton = function()
    if CanJoinClassic() then classic:Show() else classic:Hide() end
end

local function ApplyLanguage()
    for _, entry in ipairs(localized) do
        entry[1]:SetText(L(entry[2]))
    end
    language:SetText(L("languageName"))

    -- The Dungeon Finder builds its tooltip from these tables; unknown codes
    -- become the misleading "You do not meet the requirements".
    if LFG_INSTANCE_INVALID_CODES then
        LFG_INSTANCE_INVALID_CODES[LOCK_EXCLUDED] = "LFGFILTER_EXCLUDED"
        LFG_INSTANCE_INVALID_CODES[LOCK_DONE_TODAY] = "LFGFILTER_DONE"
    end
    for required = 1, MAX_PROGRESSION do
        local name = "LFGFILTER_PROGRESSION" .. required
        if LFG_INSTANCE_INVALID_CODES then
            LFG_INSTANCE_INVALID_CODES[LOCK_PROGRESSION + required] = name
        end
        -- The client formats these with the player's name
        _G["INSTANCE_UNAVAILABLE_SELF_" .. name] = format(L("selfProgression"), required)
        _G["INSTANCE_UNAVAILABLE_OTHER_" .. name] = format(L("otherProgression"), "%s", required)
    end
    INSTANCE_UNAVAILABLE_SELF_LFGFILTER_EXCLUDED = L("selfExcluded")
    INSTANCE_UNAVAILABLE_OTHER_LFGFILTER_EXCLUDED = L("otherExcluded")
    INSTANCE_UNAVAILABLE_SELF_LFGFILTER_DONE = L("selfDone")
    INSTANCE_UNAVAILABLE_OTHER_LFGFILTER_DONE = L("otherDone")
    UpdateList()
end

language:SetScript("OnClick", function()
    LfgFilterGlobalDB.language = LfgFilterGlobalDB.language == "da" and "en" or "da"
    ApplyLanguage()
end)

frame:SetScript("OnShow", function()
    RequestData()
    UpdateList()
end)

frame:SetScript("OnUpdate", function(_, elapsed)
    if waiting and waiting < ANSWER_TIMEOUT then
        waiting = waiting + elapsed
        if waiting >= ANSWER_TIMEOUT then UpdateList() end
    end
    if refreshIn then
        refreshIn = refreshIn - elapsed
        if refreshIn <= 0 then RequestData() end
    end
end)

local function Toggle()
    if frame:IsShown() then frame:Hide() else frame:Show() end
end

-- ---------------------------------------------------------------------------
-- Entry points: /lfgf and a button on the Dungeon Finder window
-- ---------------------------------------------------------------------------

SLASH_LFGFILTER1 = "/lfgf"
SLASH_LFGFILTER2 = "/lfgfilter"
SlashCmdList["LFGFILTER"] = Toggle

if LFDParentFrame then
    local b = Localize(CreateFrame("Button", "LfgFilterLFDButton", LFDParentFrame, "UIPanelButtonTemplate"), "filter")
    b:SetWidth(70)
    b:SetHeight(20)
    b:SetPoint("TOPRIGHT", LFDParentFrame, "TOPRIGHT", -40, -46)
    b:SetScript("OnClick", function()
        frame:ClearAllPoints()
        frame:SetPoint("TOPLEFT", LFDParentFrame, "TOPRIGHT", -30, -12)
        Toggle()
    end)
    LFDParentFrame:HookScript("OnHide", function() frame:Hide() end)

    -- The Type menu below needs to know whether the server offers Random Classic
    local askedAtLevel
    LFDParentFrame:HookScript("OnShow", function()
        if IsClassicHidden() and askedAtLevel ~= UnitLevel("player") then
            askedAtLevel = UnitLevel("player")
            RequestData()
        end
    end)
end

-- Joins right away instead of being selected: the client's own Find Group button
-- is not made for a random dungeon outside its level range.
if LFDQueueFrameTypeDropDown_Initialize then
    hooksecurefunc("LFDQueueFrameTypeDropDown_Initialize", function()
        if not CanJoinClassic() then return end
        local info = UIDropDownMenu_CreateInfo()
        info.text = L("classicMenu")
        info.value = "LfgFilterClassic"
        info.func = JoinRandomClassic
        info.tooltipOnButton = 1
        info.tooltipTitle = L("classic")
        info.tooltipText = L("classicHelp")
        UIDropDownMenu_AddButton(info)
    end)
end

local events = CreateFrame("Frame")
events:RegisterEvent("CHAT_MSG_SYSTEM")
events:RegisterEvent("ADDON_LOADED")
events:RegisterEvent("PARTY_MEMBERS_CHANGED")
events:SetScript("OnEvent", function(_, event, arg1)
    if event == "CHAT_MSG_SYSTEM" then
        -- Parsed here and not in the chat filter, which runs once per chat frame
        if arg1 and arg1:sub(1, 5) == "LFGF:" then
            HandleLine(arg1)
        end
    elseif event == "PARTY_MEMBERS_CHANGED" then
        -- fires several times in a row, so wait for the last one
        if frame:IsShown() then refreshIn = 1 end
    elseif event == "ADDON_LOADED" and arg1 == ADDON then
        LfgFilterDB = LfgFilterDB or {}
        LfgFilterGlobalDB = LfgFilterGlobalDB or {}
        if LfgFilterDB.onlyMyLevel == nil then LfgFilterDB.onlyMyLevel = true end
        ApplyLanguage()
    end
end)
