-- Runs the LfgFilter addon against a small mock of the WoW 3.3.5a API.
-- Usage, from the repository root: lua tests/addon_test.lua

local sent, filters, widgets = {}, {}, {}

local methods = {}
function methods:Show()
    local was = self.shown
    self.shown = true
    if not was and self.scripts.OnShow then self.scripts.OnShow(self) end
end
function methods:Hide() self.shown = false end
function methods:IsShown() return self.shown end
function methods:SetScript(name, fn) self.scripts[name] = fn end
function methods:HookScript(name, fn) self.scripts[name] = fn end
function methods:SetText(text) self.text = text end
function methods:SetChecked(value) self.checked = value and 1 or nil end
function methods:GetChecked() return self.checked end
function methods:SetHeight(value) self.height = value end
function methods:SetTexture(path) self.texture = path end
function methods:SetTexCoord() end
function methods:SetWidth(value) self.width = value end
function methods:SetPoint(...) tinsert(self.points, { ... }) end
function methods:CreateFontString() return NewWidget("FontString") end
function methods:CreateTexture() return NewWidget("Texture") end
for _, name in ipairs({ "SetFrameStrata", "SetClampedToScreen", "SetMovable", "EnableMouse", "RegisterForDrag",
    "SetBackdrop", "SetJustifyH", "ClearAllPoints", "RegisterEvent", "StartMoving", "StopMovingOrSizing" }) do
    methods[name] = function() end
end

function NewWidget(kind, name)
    local w = setmetatable({ kind = kind, name = name, scripts = {}, points = {}, shown = true }, { __index = methods })
    tinsert(widgets, w)
    if name then _G[name] = w end
    return w
end

tinsert, format = table.insert, string.format
wipe = function(t) for k in pairs(t) do t[k] = nil end return t end
UISpecialFrames, SlashCmdList = {}, {}
CreateFrame = function(kind, name, _, template)
    local w = NewWidget(kind, name)
    if name and template == "UICheckButtonTemplate" then _G[name .. "Text"] = NewWidget("FontString") end
    return w
end
ChatFrame_AddMessageEventFilter = function(_, fn) tinsert(filters, fn) end
SendChatMessage = function(msg) tinsert(sent, msg) end
local level, scrollOffset, lockRefreshes = 80, 0, 0
UnitLevel = function() return level end
local tank, dps = nil, 1
GetLFGRoles = function() return nil, tank, nil, dps end
GetNumPartyMembers = function() return 0 end
RequestLFDPlayerLockInfo = function() lockRefreshes = lockRefreshes + 1 end
RequestLFDPartyLockInfo = function() end
local listed
FauxScrollFrame_Update = function(_, count) listed = count end
FauxScrollFrame_GetOffset = function() return scrollOffset end
FauxScrollFrame_OnVerticalScroll = function() end
DEFAULT_CHAT_FRAME = { AddMessage = function() end }
LFG_INSTANCE_INVALID_CODES = { "EXPANSION_TOO_LOW" }
LFDParentFrame = NewWidget("Frame", "LFDParentFrame")
local menu
LFDQueueFrameTypeDropDown_Initialize = function() menu = {} end
hooksecurefunc = function(name, hook)
    local original = _G[name]
    _G[name] = function(...) original(...) hook(...) end
end
UIDropDownMenu_CreateInfo = function() return {} end
UIDropDownMenu_AddButton = function(info) tinsert(menu, info) end
GameTooltip = { lines = {}, SetOwner = function(self) self.lines = {} end, Show = function() end, Hide = function() end,
    AddLine = function(self, text) tinsert(self.lines, text) end }

dofile("addon/LfgFilter/Locale.lua")
dofile("addon/LfgFilter/LfgFilter.lua")

local onEvent
for _, w in ipairs(widgets) do onEvent = w.scripts.OnEvent or onEvent end

local function Receive(...)
    for _, line in ipairs({ ... }) do
        assert(filters[1](nil, "CHAT_MSG_SYSTEM", line) == true, "not hidden: " .. line)
        onEvent(nil, "CHAT_MSG_SYSTEM", line)
    end
end

local function HasText(text)
    for _, w in ipairs(widgets) do
        if w.text and w.text:find(text, 1, true) and w.shown then return true end
    end
    return false
end

local function Row(name)
    for _, w in ipairs(widgets) do
        local label = rawget(w, "name")
        if type(label) == "table" and w.shown and label.text and label.text:find(name, 1, true) then return w end
    end
end

local function Equal(actual, expected, what)
    if actual ~= expected then
        error(("%s: expected %s, got %s"):format(what, tostring(expected), tostring(actual)), 2)
    end
end

local DUNGEONS = {
    "LFGF:D:0:15:21:8:0:0:0:Shadowfang Keep",
    "LFGF:D:2:69:72:202:0:242:1:Utgarde Keep",
    "LFGF:D:2:79:80:206:0:211:0:The Oculus",
}

local tests = {}

function tests.every_text_exists_in_both_languages()
    for key in pairs(LfgFilterTexts.en) do assert(LfgFilterTexts.da[key], "missing in da: " .. key) end
    for key in pairs(LfgFilterTexts.da) do assert(LfgFilterTexts.en[key], "missing in en: " .. key) end
end

function tests.opening_asks_the_server()
    SlashCmdList.LFGFILTER()
    Equal(sent[#sent], ".lfgfilter data", "command")
    assert(HasText("Loading"), "no loading text")
    LfgFilterFrame.scripts.OnUpdate(LfgFilterFrame, 6)
    assert(HasText("mod-lfg-filter installed"), "no hint when the server does not answer")
end

function tests.server_before_1_1_0()
    Receive("LFGF:BEGIN", DUNGEONS[1], DUNGEONS[2], DUNGEONS[3], "LFGF:END")
    Equal(LfgFilterAccountWide.shown, false, "account option")
    Equal(LfgFilterSkipDone.shown, false, "skip option")
    assert(HasText("1 excluded."), "count")
end

function tests.full_data()
    Receive("LFGF:BEGIN", DUNGEONS[1], DUNGEONS[2], DUNGEONS[3], "LFGF:O:1:1", "LFGF:T:206",
        "LFGF:P:Arthas:8,211", "LFGF:P:Arthas:242", "LFGF:P:Jaina:211",
        "LFGF:R:262:9:0:Random Lich King Heroic", "LFGF:Q:0", "LFGF:END")
    Equal(LfgFilterAccountWide.checked, 1, "account option")
    Equal(LfgFilterSkipDone.checked, 1, "skip option")

    local oculus = Row("The Oculus")
    Equal(oculus.done.shown, true, "done mark")
    assert(oculus.party.text:find("(2)", 1, true), "group count")
    oculus.scripts.OnEnter(oculus)
    local tip = table.concat(GameTooltip.lines, "|")
    assert(tip:find("Arthas (Heroic)", 1, true) and tip:find("Jaina (Heroic)", 1, true), tip)
    assert(tip:find("until the daily reset", 1, true), tip)

    local keep = Row("Utgarde Keep")
    Equal(keep.done.shown, false, "done mark")
    Equal(keep.n.checked, 1, "normal")
    Equal(keep.h.checked, nil, "heroic")
    assert(keep.party.text:find("(1)", 1, true), "ids split over two lines")
end

function tests.level_filter()
    Equal(Row("Shadowfang"), nil, "level 15 dungeon at level 80")
    LfgFilterOnlyMine:SetChecked(false)
    LfgFilterOnlyMine.scripts.OnClick(LfgFilterOnlyMine)
    assert(Row("Shadowfang"), "all dungeons are shown")
    Equal(listed, 5, "three dungeons and two headers")
end

function tests.unticking_updates_list_locks_and_warning()
    local keep, before = Row("Utgarde Keep"), lockRefreshes
    keep.n:SetChecked(false)
    keep.n.scripts.OnClick(keep.n)
    Equal(sent[#sent], ".lfgfilter set 202 1", "command")
    Receive("LFGF:SET:202:1", "LFGF:R:262:0:9:Random Lich King Heroic", "LFGF:Q:1")
    Equal(Row("Utgarde Keep").n.checked, nil, "normal")
    Equal(lockRefreshes, before + 1, "lock refresh")
    assert(HasText("Nothing left in: Random Lich King Heroic"), "empty warning")
    Receive("LFGF:R:262:3:6:Random Lich King Heroic")
    assert(not HasText("Nothing left"), "warning goes away")
    assert(HasText("rejoin to use"), "queue note")
end

function tests.options_send_commands()
    LfgFilterAccountWide:SetChecked(false)
    LfgFilterAccountWide.scripts.OnClick(LfgFilterAccountWide)
    Equal(sent[#sent - 1], ".lfgfilter scope character", "scope")
    LfgFilterSkipDone:SetChecked(true)
    LfgFilterSkipDone.scripts.OnClick(LfgFilterSkipDone)
    Equal(sent[#sent - 1], ".lfgfilter skipdone on", "skipdone")
    Equal(sent[#sent], ".lfgfilter data", "reload")
end

function tests.dungeon_finder_tooltip()
    local who = "INSTANCE_UNAVAILABLE_SELF_" .. LFG_INSTANCE_INVALID_CODES[1100]
    Equal(_G[who], LfgFilterTexts.en.selfExcluded, "own")
    Equal(format(_G["INSTANCE_UNAVAILABLE_OTHER_" .. LFG_INSTANCE_INVALID_CODES[1101]], "Jaina"),
        "Jaina has completed this dungeon today.", "other")
end

function tests.progression_lock()
    Receive("LFGF:BEGIN", DUNGEONS[2], "LFGF:D:2:75:80:249:0:250:0:Trial of the Champion", "LFGF:O:1:0",
        "LFGF:T:249", "LFGF:L:15:249,250", "LFGF:Q:0", "LFGF:END")
    local trial = Row("Trial of the Champion")
    assert(trial.done.shown and trial.done.texture:find("LOCK", 1, true), "padlock before check mark")
    trial.scripts.OnEnter(trial)
    Equal(GameTooltip.lines[2], "Requires progression 15", "row tooltip")
    Equal(Row("Utgarde Keep").done.shown, false, "other dungeons")

    local name = LFG_INSTANCE_INVALID_CODES[1215]
    Equal(format(_G["INSTANCE_UNAVAILABLE_SELF_" .. name], "Arthas"), "You need progression 15 to enter this dungeon.", "own")
    Equal(format(_G["INSTANCE_UNAVAILABLE_OTHER_" .. name], "Jaina"), "Jaina needs progression 15 to enter this dungeon.", "other")

    Receive("LFGF:BEGIN", "LFGF:D:2:75:80:249:0:250:0:Trial of the Champion", "LFGF:END")
    Equal(Row("Trial of the Champion").done.shown, false, "gone once the progression is reached")
end

local function Classic()
    for _, w in ipairs(widgets) do
        if w.kind == "Button" and w.text == "Random Classic" then return w end
    end
end

-- The client hides Random Classic after level 58
function tests.random_classic_after_58()
    local CLASSIC = "LFGF:R:258:9:0:Random Classic Dungeon"
    level = 58
    Receive("LFGF:BEGIN", DUNGEONS[1], CLASSIC, "LFGF:END")
    Equal(Classic().shown, false, "the client's own menu has it at 58")
    level = 59
    Receive("LFGF:BEGIN", DUNGEONS[1], CLASSIC, "LFGF:END")
    Equal(Classic().shown, true, "at 59")
    tank = 1
    Classic().scripts.OnClick(Classic())
    Equal(sent[#sent], ".lfgfilter classic tank dps", "command")

    local before = #sent
    tank, dps = nil, nil
    Classic().scripts.OnClick(Classic())
    Equal(#sent, before, "nothing sent without a role")

    level = 80
    Receive("LFGF:BEGIN", DUNGEONS[1], "LFGF:R:262:9:0:Heroic", "LFGF:END")
    Equal(Classic().shown, false, "not offered by the server")
end

function tests.random_classic_in_the_type_menu()
    LFDQueueFrameTypeDropDown_Initialize()
    Equal(#menu, 0, "entries when the server does not offer it")

    -- Opening the Dungeon Finder asks the server, once per level and only after 58
    local before = #sent
    level = 58
    LFDParentFrame.scripts.OnShow()
    Equal(#sent, before, "requests at 58")
    level = 60
    LFDParentFrame.scripts.OnShow()
    LFDParentFrame.scripts.OnShow()
    Equal(#sent, before + 1, "requests at 60")

    Receive("LFGF:BEGIN", DUNGEONS[1], "LFGF:R:258:9:0:Random Classic Dungeon", "LFGF:END")
    LFDQueueFrameTypeDropDown_Initialize()
    Equal(#menu, 1, "entries at 60")
    dps = 1
    menu[1].func()
    Equal(sent[#sent], ".lfgfilter classic dps", "command")

    level = 58
    LFDQueueFrameTypeDropDown_Initialize()
    Equal(#menu, 0, "entries at 58, where the client has its own")
    level = 80
end

function tests.language_button()
    for _, w in ipairs(widgets) do
        if w.text == "English" then w.scripts.OnClick(w) break end
    end
    Equal(LfgFilterGlobalDB.language, "da", "saved language")
    assert(HasText("Tillad alle") and HasText("Dansk"), "Danish texts")
    Equal(INSTANCE_UNAVAILABLE_SELF_LFGFILTER_EXCLUDED, LfgFilterTexts.da.selfExcluded, "tooltip")
end

-- 1.0.0 drew 18 rows where only 15 fit, so long lists covered the buttons
function tests.rows_stay_inside_the_list()
    local top, bottom
    for _, p in ipairs(LfgFilterScroll.points) do
        if p[1] == "TOPLEFT" then top = -p[3] else bottom = p[3] end
    end
    local room = LfgFilterFrame.height - top - bottom
    for _, w in ipairs(widgets) do
        if rawget(w, "party") then
            assert(-w.points[1][5] + w.height <= room, "row outside the list")
        end
    end
end

function tests.group_change_reloads_once()
    local before = #sent
    onEvent(nil, "PARTY_MEMBERS_CHANGED")
    onEvent(nil, "PARTY_MEMBERS_CHANGED")
    LfgFilterFrame.scripts.OnUpdate(LfgFilterFrame, 1.1)
    LfgFilterFrame.scripts.OnUpdate(LfgFilterFrame, 1.1)
    Equal(#sent, before + 1, "requests")
end

onEvent(nil, "ADDON_LOADED", "LfgFilter")
assert(filters[1](nil, "CHAT_MSG_SYSTEM", "hello") == nil, "other messages stay visible")

-- They build on each other, so the order matters
local order = { "every_text_exists_in_both_languages", "opening_asks_the_server", "server_before_1_1_0", "full_data",
    "level_filter", "unticking_updates_list_locks_and_warning", "options_send_commands", "dungeon_finder_tooltip", "progression_lock",
    "random_classic_after_58", "random_classic_in_the_type_menu",
    "language_button", "rows_stay_inside_the_list", "group_change_reloads_once" }
for _, name in ipairs(order) do
    tests[name]()
    print("ok  " .. name)
end
