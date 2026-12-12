/*
 * mod-lfg-filter
 *
 * Lets players exclude dungeons from the Dungeon Finder, also when queueing
 * for a Random Dungeon (the random reward is kept).
 *
 * How it works: AzerothCore asks scripts for every dungeon's lock status
 * (GlobalScript::OnInitializeLockedDungeons) whenever the LFG window is opened
 * and when a player joins the queue. Excluded dungeons are reported as locked,
 * so LFGMgr::GetCompatibleDungeons removes them from the random pool exactly
 * like a dungeon the player is too low level for. In a group, a dungeon
 * excluded by any member is skipped for the whole group.
 *
 * The filter is shared by the whole account, or belongs to one character.
 * Dungeons completed since the daily reset can be skipped as well.
 *
 * With mod-individual-progression installed, dungeons it refuses to teleport the
 * player into are locked too, until the character has the progression.
 *
 * Commands (all players):
 *   .lfgfilter                  show your excluded dungeons
 *   .lfgfilter list [text]      list dungeons (text: wotlk, tbc, classic or part of a name)
 *   .lfgfilter add <name|id>    exclude a dungeon (append "heroic" or "normal" for one difficulty)
 *   .lfgfilter remove <name|id> allow it again
 *   .lfgfilter clear            allow all dungeons again
 *   .lfgfilter scope <account|character>
 *   .lfgfilter skipdone <on|off>
 *   .lfgfilter group            show what your group members have excluded
 */

#include "AccountMgr.h"
#include "Chat.h"
#include "CommandScript.h"
#include "Config.h"
#include "DBCStores.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "Group.h"
#include "LFGMgr.h"
#include "Log.h"
#include "Map.h"
#include "ModuleMgr.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "StringConvert.h"
#include "StringFormat.h"
#include "Tokenize.h"
#include "World.h"
#include "WorldSession.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <map>
#include <mutex>
#include <regex>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

using namespace Acore::ChatCommands;

namespace
{
    // Lock reasons sent to the client. The stock client shows its generic "You do
    // not meet the requirements" for codes it does not know; the LfgFilter addon
    // gives these their own tooltip text.
    constexpr uint32 LOCK_EXCLUDED = 1100;
    constexpr uint32 LOCK_DONE_TODAY = 1101;
    constexpr uint32 LOCK_PROGRESSION = 1200; // + the progression the dungeon requires

    constexpr uint32 DUNGEON_ID_MASK = 0x00FFFFFF;

    // ------------------------------------------------------------------
    // Config
    // ------------------------------------------------------------------

    bool IsEnabled()
    {
        return sConfigMgr->GetOption<bool>("LfgFilter.Enable", true);
    }

    // Picks the message in the language set in the config.
    char const* Text(char const* english, char const* danish)
    {
        return sConfigMgr->GetOption<std::string>("LfgFilter.Language", "en") == "da" ? danish : english;
    }

    std::string Trim(std::string_view s)
    {
        size_t b = s.find_first_not_of(" \t");
        if (b == std::string_view::npos)
            return {};
        size_t e = s.find_last_not_of(" \t");
        return std::string(s.substr(b, e - b + 1));
    }

    // ------------------------------------------------------------------
    // Filters (loaded on login, written through to DB)
    // ------------------------------------------------------------------

    struct CharacterFilter
    {
        uint32 accountId = 0;
        bool accountWide = true;
        bool skipDone = false;
        std::set<uint32> own;
        std::map<uint32, uint64> done; // dungeon id -> unix time of the reset that clears it
    };

    // Guards both maps: completed dungeons are recorded from the map threads.
    std::mutex sFilterLock;
    std::unordered_map<ObjectGuid::LowType, CharacterFilter> sCharacters;
    // Kept until shutdown, so two characters of one account (alt bots) always share it.
    std::unordered_map<uint32, std::set<uint32>> sAccounts;

    uint64 Now()
    {
        return uint64(GameTime::GetGameTime().count());
    }

    ObjectGuid::LowType GuidOf(Player const* player)
    {
        return player->GetGUID().GetCounter();
    }

    // Caller holds sFilterLock.
    std::set<uint32>& ActiveSet(CharacterFilter& filter)
    {
        return filter.accountWide ? sAccounts[filter.accountId] : filter.own;
    }

    // 0 when the player's filter allows the dungeon.
    uint32 FilterLock(ObjectGuid::LowType guid, uint32 dungeonId)
    {
        std::lock_guard<std::mutex> guard(sFilterLock);
        auto itr = sCharacters.find(guid);
        if (itr == sCharacters.end())
            return 0;

        if (ActiveSet(itr->second).count(dungeonId))
            return LOCK_EXCLUDED;

        if (itr->second.skipDone)
        {
            auto done = itr->second.done.find(dungeonId);
            if (done != itr->second.done.end() && done->second > Now())
                return LOCK_DONE_TODAY;
        }
        return 0;
    }

    std::set<uint32> GetExcluded(ObjectGuid::LowType guid)
    {
        std::lock_guard<std::mutex> guard(sFilterLock);
        auto itr = sCharacters.find(guid);
        return itr != sCharacters.end() ? ActiveSet(itr->second) : std::set<uint32>();
    }

    std::set<uint32> GetDoneToday(ObjectGuid::LowType guid)
    {
        std::set<uint32> result;
        std::lock_guard<std::mutex> guard(sFilterLock);
        auto itr = sCharacters.find(guid);
        if (itr != sCharacters.end())
            for (auto const& [dungeonId, resetTime] : itr->second.done)
                if (resetTime > Now())
                    result.insert(dungeonId);
        return result;
    }

    bool IsAccountWide(ObjectGuid::LowType guid)
    {
        std::lock_guard<std::mutex> guard(sFilterLock);
        auto itr = sCharacters.find(guid);
        return itr != sCharacters.end() && itr->second.accountWide;
    }

    bool IsSkippingDone(ObjectGuid::LowType guid)
    {
        std::lock_guard<std::mutex> guard(sFilterLock);
        auto itr = sCharacters.find(guid);
        return itr != sCharacters.end() && itr->second.skipDone;
    }

    // Everything the player's filter skips right now.
    std::set<uint32> GetSkipped(ObjectGuid::LowType guid)
    {
        std::set<uint32> result = GetExcluded(guid);
        if (IsSkippingDone(guid))
            result.merge(GetDoneToday(guid));
        return result;
    }

    void SaveSettings(ObjectGuid::LowType guid, bool accountWide, bool skipDone)
    {
        CharacterDatabase.Execute("REPLACE INTO `character_lfg_filter_settings` (`guid`, `account_wide`, `skip_done`) VALUES ({}, {}, {})",
            guid, accountWide ? 1 : 0, skipDone ? 1 : 0);
    }

    void SaveAccountDungeon(uint32 accountId, uint32 dungeonId)
    {
        CharacterDatabase.Execute("REPLACE INTO `account_lfg_filter` (`account_id`, `dungeon_id`) VALUES ({}, {})", accountId, dungeonId);
    }

    void LoadFilter(ObjectGuid::LowType guid, uint32 accountId)
    {
        CharacterFilter filter;
        filter.accountId = accountId;

        if (QueryResult result = CharacterDatabase.Query("SELECT `dungeon_id` FROM `character_lfg_filter` WHERE `guid` = {}", guid))
        {
            do
                filter.own.insert((*result)[0].Get<uint32>());
            while (result->NextRow());
        }

        if (QueryResult result = CharacterDatabase.Query("SELECT `account_wide`, `skip_done` FROM `character_lfg_filter_settings` WHERE `guid` = {}", guid))
        {
            filter.accountWide = (*result)[0].Get<uint8>() != 0;
            filter.skipDone = (*result)[1].Get<uint8>() != 0;
        }
        else if (!filter.own.empty())
        {
            // Filter made before the account-wide one existed: keep it, also after it is emptied.
            filter.accountWide = false;
            SaveSettings(guid, false, false);
        }
        else
            filter.accountWide = sConfigMgr->GetOption<bool>("LfgFilter.AccountWideDefault", true);

        if (QueryResult result = CharacterDatabase.Query("SELECT `dungeon_id`, `reset_time` FROM `character_lfg_filter_done` WHERE `guid` = {}", guid))
        {
            do
                filter.done[(*result)[0].Get<uint32>()] = (*result)[1].Get<uint64>();
            while (result->NextRow());
        }

        bool accountLoaded;
        {
            std::lock_guard<std::mutex> guard(sFilterLock);
            accountLoaded = sAccounts.count(accountId) != 0;
        }

        std::set<uint32> shared;
        if (!accountLoaded)
        {
            if (QueryResult result = CharacterDatabase.Query("SELECT `dungeon_id` FROM `account_lfg_filter` WHERE `account_id` = {}", accountId))
            {
                do
                    shared.insert((*result)[0].Get<uint32>());
                while (result->NextRow());
            }
        }

        std::lock_guard<std::mutex> guard(sFilterLock);
        sAccounts.emplace(accountId, std::move(shared)); // keeps the set already there
        sCharacters[guid] = std::move(filter);
    }

    void UnloadFilter(ObjectGuid::LowType guid)
    {
        std::lock_guard<std::mutex> guard(sFilterLock);
        sCharacters.erase(guid);
    }

    // Returns true if the dungeon was not excluded before.
    bool Exclude(ObjectGuid::LowType guid, uint32 dungeonId)
    {
        std::lock_guard<std::mutex> guard(sFilterLock);
        auto itr = sCharacters.find(guid);
        if (itr == sCharacters.end() || !ActiveSet(itr->second).insert(dungeonId).second)
            return false;

        if (itr->second.accountWide)
            SaveAccountDungeon(itr->second.accountId, dungeonId);
        else
            CharacterDatabase.Execute("REPLACE INTO `character_lfg_filter` (`guid`, `dungeon_id`) VALUES ({}, {})", guid, dungeonId);
        return true;
    }

    // Returns true if the dungeon was excluded before.
    bool Allow(ObjectGuid::LowType guid, uint32 dungeonId)
    {
        std::lock_guard<std::mutex> guard(sFilterLock);
        auto itr = sCharacters.find(guid);
        if (itr == sCharacters.end() || !ActiveSet(itr->second).erase(dungeonId))
            return false;

        if (itr->second.accountWide)
            CharacterDatabase.Execute("DELETE FROM `account_lfg_filter` WHERE `account_id` = {} AND `dungeon_id` = {}", itr->second.accountId, dungeonId);
        else
            CharacterDatabase.Execute("DELETE FROM `character_lfg_filter` WHERE `guid` = {} AND `dungeon_id` = {}", guid, dungeonId);
        return true;
    }

    void ClearFilter(ObjectGuid::LowType guid)
    {
        std::lock_guard<std::mutex> guard(sFilterLock);
        auto itr = sCharacters.find(guid);
        if (itr == sCharacters.end())
            return;

        ActiveSet(itr->second).clear();
        if (itr->second.accountWide)
            CharacterDatabase.Execute("DELETE FROM `account_lfg_filter` WHERE `account_id` = {}", itr->second.accountId);
        else
            CharacterDatabase.Execute("DELETE FROM `character_lfg_filter` WHERE `guid` = {}", guid);
    }

    // Both filters are kept when switching. An empty account filter starts as a
    // copy of the character's own, so the first switch does not lose the setup.
    void SetAccountWide(ObjectGuid::LowType guid, bool accountWide)
    {
        std::lock_guard<std::mutex> guard(sFilterLock);
        auto itr = sCharacters.find(guid);
        if (itr == sCharacters.end())
            return;

        CharacterFilter& filter = itr->second;
        if (accountWide && !filter.accountWide && sAccounts[filter.accountId].empty())
        {
            sAccounts[filter.accountId] = filter.own;
            for (uint32 dungeonId : filter.own)
                SaveAccountDungeon(filter.accountId, dungeonId);
        }
        filter.accountWide = accountWide;
        SaveSettings(guid, filter.accountWide, filter.skipDone);
    }

    void SetSkipDone(ObjectGuid::LowType guid, bool skipDone)
    {
        std::lock_guard<std::mutex> guard(sFilterLock);
        auto itr = sCharacters.find(guid);
        if (itr == sCharacters.end())
            return;

        itr->second.skipDone = skipDone;
        SaveSettings(guid, itr->second.accountWide, skipDone);
    }

    // Recorded whether or not the player skips completed dungeons, so turning the
    // option on later the same day works.
    void MarkDone(ObjectGuid::LowType guid, uint32 dungeonId)
    {
        uint64 resetTime = uint64(sWorld->GetNextDailyQuestsResetTime().count());
        std::lock_guard<std::mutex> guard(sFilterLock);
        auto itr = sCharacters.find(guid);
        if (itr == sCharacters.end())
            return;

        uint64& stored = itr->second.done[dungeonId];
        if (stored == resetTime)
            return;
        stored = resetTime;
        CharacterDatabase.Execute("REPLACE INTO `character_lfg_filter_done` (`guid`, `dungeon_id`, `reset_time`) VALUES ({}, {}, {})", guid, dungeonId, resetTime);
    }

    // ------------------------------------------------------------------
    // mod-individual-progression: it refuses the teleport into some dungeons until
    // the character has the progression, but the Dungeon Finder does not know that
    // and sends players there anyway. Its data is read without its headers, so this
    // module builds with every version of it, and without it.
    // ------------------------------------------------------------------

    // Progression N is stored as the hidden quest 66000 + N being rewarded.
    constexpr uint32 PROGRESSION_QUEST_BASE = 66000;
    constexpr uint32 PROGRESSION_MAX = 18;

    bool IsProgressionInstalled()
    {
        static bool const installed = []
        {
            for (std::string_view name : Acore::Module::GetEnableModulesList())
                if (name.find("individual-progression") != std::string_view::npos)
                    return true;
            return false;
        }();
        return installed;
    }

    struct ProgressionRules
    {
        bool enabled = false;
        uint32 limit = 0;
        std::map<uint32, uint32> dungeons; // map id -> required progression
        std::map<uint32, uint32> expansions; // expansion -> required progression
        std::regex excludedAccounts;
        std::regex botAccounts;
    };

    std::mutex sProgressionLock;
    ProgressionRules sProgression;
    std::unordered_map<uint32, bool> sExemptAccounts;

    std::regex CompileRegex(std::string const& option, std::string const& def)
    {
        std::string pattern = sConfigMgr->GetOption<std::string>(option, def, false);
        try
        {
            return std::regex(pattern);
        }
        catch (std::regex_error const&)
        {
            LOG_ERROR("module", "mod-lfg-filter: {} is not a valid regular expression", option);
            return std::regex();
        }
    }

    // After every config load, so .reload config works.
    void LoadProgressionRules()
    {
        ProgressionRules rules;
        rules.enabled = IsProgressionInstalled()
            && sConfigMgr->GetOption<bool>("LfgFilter.Progression.Enable", true)
            && sConfigMgr->GetOption<bool>("IndividualProgression.Enable", true, false);

        if (rules.enabled)
        {
            rules.limit = sConfigMgr->GetOption<uint32>("IndividualProgression.ProgressionLimit", 0, false);
            rules.excludedAccounts = CompileRegex("IndividualProgression.ExcludedAccountsRegex", "");
            rules.botAccounts = CompileRegex("IndividualProgression.BotAccountsRegex", "^RNDBOT.*");

            rules.expansions[1] = sConfigMgr->GetOption<uint32>("LfgFilter.Progression.BurningCrusade", 8);
            rules.expansions[2] = sConfigMgr->GetOption<uint32>("LfgFilter.Progression.WrathOfTheLichKing", 13);

            std::string list = sConfigMgr->GetOption<std::string>("LfgFilter.Progression.Dungeons", "585:12, 650:15, 632:16");
            for (std::string_view token : Acore::Tokenize(list, ',', false))
            {
                size_t colon = token.find(':');
                Optional<uint32> map, required;
                if (colon != std::string_view::npos)
                {
                    map = Acore::StringTo<uint32>(Trim(token.substr(0, colon)));
                    required = Acore::StringTo<uint32>(Trim(token.substr(colon + 1)));
                }
                if (map && required && *required >= 1 && *required <= PROGRESSION_MAX)
                    rules.dungeons[*map] = *required;
                else
                    LOG_ERROR("module", "mod-lfg-filter: LfgFilter.Progression.Dungeons: \"{}\" is not <map id>:<progression 1-{}>", token, PROGRESSION_MAX);
            }
        }

        std::lock_guard<std::mutex> guard(sProgressionLock);
        sProgression = std::move(rules);
        sExemptAccounts.clear();
    }

    // Excluded accounts and random bots are not held back by progression.
    bool IsExemptAccount(uint32 accountId)
    {
        {
            std::lock_guard<std::mutex> guard(sProgressionLock);
            auto itr = sExemptAccounts.find(accountId);
            if (itr != sExemptAccounts.end())
                return itr->second;
        }

        // Blocking query, so without the lock
        std::string name;
        if (!AccountMgr::GetName(accountId, name))
            return false;

        std::lock_guard<std::mutex> guard(sProgressionLock);
        bool exempt = std::regex_match(name, sProgression.excludedAccounts) || std::regex_match(name, sProgression.botAccounts);
        sExemptAccounts[accountId] = exempt;
        return exempt;
    }

    // The progression the player still needs for a dungeon, or 0 if they may enter.
    uint32 MissingProgression(Player* player, uint32 mapId, uint32 expansion)
    {
        uint32 required = 0;
        uint32 limit = 0;
        {
            std::lock_guard<std::mutex> guard(sProgressionLock);
            if (!sProgression.enabled)
                return 0;
            if (auto itr = sProgression.dungeons.find(mapId); itr != sProgression.dungeons.end())
                required = itr->second;
            if (auto itr = sProgression.expansions.find(expansion); itr != sProgression.expansions.end())
                required = std::max(required, itr->second);
            limit = sProgression.limit;
        }

        if (!required || player->IsGameMaster())
            return 0;

        if (!limit || required <= limit)
            for (uint32 i = required; i <= PROGRESSION_MAX; ++i)
                if (player->GetQuestStatus(PROGRESSION_QUEST_BASE + i) == QUEST_STATUS_REWARDED)
                    return 0;

        return IsExemptAccount(player->GetSession()->GetAccountId()) ? 0 : required;
    }

    // ------------------------------------------------------------------
    // Dungeon catalogue (from LFGDungeons.dbc), grouped so that the normal and
    // heroic version of a dungeon share one row.
    // ------------------------------------------------------------------

    struct DungeonGroup
    {
        std::string name;
        uint32 map = 0;
        uint8 expansion = 0;
        uint8 minLevel = 0;
        uint8 maxLevel = 0;
        uint32 normalId = 0;
        uint32 heroicId = 0;
    };

    std::string ToLower(std::string s)
    {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        return s;
    }

    std::string EntryName(LFGDungeonEntry const* entry)
    {
        for (char const* name : entry->Name)
            if (name && *name)
                return name;
        return "Dungeon #" + std::to_string(entry->ID);
    }

    std::vector<DungeonGroup> BuildCatalogue()
    {
        std::map<std::pair<uint32, std::string>, DungeonGroup> groups;

        for (uint32 i = 0; i < sLFGDungeonStore.GetNumRows(); ++i)
        {
            LFGDungeonEntry const* entry = sLFGDungeonStore.LookupEntry(i);
            if (!entry)
                continue;
            if (entry->TypeID != lfg::LFG_TYPE_DUNGEON && entry->TypeID != lfg::LFG_TYPE_HEROIC)
                continue;
            if (!sLFGMgr->GetLFGDungeon(entry->ID))
                continue;

            std::string name = EntryName(entry);
            DungeonGroup& group = groups[{ entry->MapID, ToLower(name) }];
            bool heroic = entry->Difficulty > 0 || entry->TypeID == lfg::LFG_TYPE_HEROIC;

            if (group.name.empty())
            {
                group.name = name;
                group.map = entry->MapID;
                group.expansion = uint8(entry->ExpansionLevel);
                group.minLevel = uint8(entry->MinLevel);
                group.maxLevel = uint8(entry->MaxLevel);
            }
            else if (!heroic)
            {
                // prefer the normal-mode level range for display
                group.minLevel = uint8(entry->MinLevel);
                group.maxLevel = uint8(entry->MaxLevel);
            }

            (heroic ? group.heroicId : group.normalId) = entry->ID;
        }

        std::vector<DungeonGroup> result;
        result.reserve(groups.size());
        for (auto& [key, group] : groups)
            result.push_back(std::move(group));

        std::sort(result.begin(), result.end(), [](DungeonGroup const& a, DungeonGroup const& b)
        {
            if (a.expansion != b.expansion)
                return a.expansion < b.expansion;
            if (a.minLevel != b.minLevel)
                return a.minLevel < b.minLevel;
            return a.name < b.name;
        });
        return result;
    }

    std::vector<DungeonGroup> const& Catalogue()
    {
        static std::vector<DungeonGroup> const catalogue = BuildCatalogue();
        return catalogue;
    }

    DungeonGroup const* FindGroupById(uint32 id)
    {
        for (DungeonGroup const& group : Catalogue())
            if (group.normalId == id || group.heroicId == id)
                return &group;
        return nullptr;
    }

    char const* ExpansionName(uint8 expansion)
    {
        switch (expansion)
        {
            case 0:  return "Classic";
            case 1:  return "TBC";
            case 2:  return "WotLK";
            default: return "?";
        }
    }

    std::string DifficultyTag(char const* label, uint32 id, std::set<uint32> const& excluded)
    {
        if (!id)
            return "";
        bool off = excluded.count(id);
        return Acore::StringFormat(" {}{}:{} {}|r", off ? "|cffff4040" : "|cff40ff40", label, id, off ? Text("off", "fra") : Text("on", "til"));
    }

    // With a viewer, the line also says which progression that player still needs.
    void PrintGroup(ChatHandler* handler, DungeonGroup const& group, std::set<uint32> const& excluded, Player* viewer = nullptr)
    {
        std::string progression;
        if (uint32 required = viewer ? MissingProgression(viewer, group.map, group.expansion) : 0)
            progression = Acore::StringFormat(Text(" |cffff8040requires progression {}|r", " |cffff8040kræver progression {}|r"), required);

        handler->PSendSysMessage("{} |cffffd000{}|r (lvl {}-{}){}{}{}",
            ExpansionName(group.expansion), group.name, group.minLevel, group.maxLevel,
            DifficultyTag("N", group.normalId, excluded),
            DifficultyTag("H", group.heroicId, excluded), progression);
    }

    // ------------------------------------------------------------------
    // Argument parsing: "<id>" or "<name> [heroic|normal]"
    // ------------------------------------------------------------------

    enum class DifficultyFilter { Both, Normal, Heroic };

    struct Selection
    {
        std::vector<uint32> ids;
        std::vector<DungeonGroup const*> groups;
        bool ambiguous = false;
    };

    bool EndsWithWord(std::string& text, std::initializer_list<char const*> words)
    {
        for (char const* word : words)
        {
            std::string suffix = std::string(" ") + word;
            if (text.size() > suffix.size() && text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0)
            {
                text = Trim(text.substr(0, text.size() - suffix.size()));
                return true;
            }
        }
        return false;
    }

    Selection Resolve(std::string_view rawArg)
    {
        Selection sel;
        std::string arg = ToLower(Trim(rawArg));
        if (arg.empty())
            return sel;

        // Plain number = exact LFG dungeon id
        if (std::all_of(arg.begin(), arg.end(), [](unsigned char c) { return std::isdigit(c); }))
        {
            uint32 id = uint32(std::strtoul(arg.c_str(), nullptr, 10));
            if (DungeonGroup const* group = FindGroupById(id))
            {
                sel.ids.push_back(id);
                sel.groups.push_back(group);
            }
            return sel;
        }

        DifficultyFilter difficulty = DifficultyFilter::Both;
        if (EndsWithWord(arg, { "heroic", "hc", "h" }))
            difficulty = DifficultyFilter::Heroic;
        else if (EndsWithWord(arg, { "normal", "nm", "n" }))
            difficulty = DifficultyFilter::Normal;

        std::vector<DungeonGroup const*> matches;
        for (DungeonGroup const& group : Catalogue())
        {
            std::string name = ToLower(group.name);
            if (name == arg)
            {
                matches.assign(1, &group);
                break;
            }
            if (name.find(arg) != std::string::npos)
                matches.push_back(&group);
        }

        sel.groups = matches;
        if (matches.size() > 1)
        {
            sel.ambiguous = true;
            return sel;
        }

        for (DungeonGroup const* group : matches)
        {
            if (group->normalId && difficulty != DifficultyFilter::Heroic)
                sel.ids.push_back(group->normalId);
            if (group->heroicId && difficulty != DifficultyFilter::Normal)
                sel.ids.push_back(group->heroicId);
        }
        return sel;
    }

    bool ReportResolveProblem(ChatHandler* handler, Selection const& sel, std::string_view arg)
    {
        if (sel.ambiguous)
        {
            handler->PSendSysMessage(Text("\"{}\" matches several dungeons - be more specific or use the ID:", "\"{}\" passer på flere dungeons - vær mere præcis eller brug ID:"), Trim(arg));
            size_t shown = 0;
            for (DungeonGroup const* group : sel.groups)
            {
                if (++shown > 10)
                {
                    handler->PSendSysMessage(Text("... and {} more.", "... og {} flere."), sel.groups.size() - 10);
                    break;
                }
                PrintGroup(handler, *group, {});
            }
            return true;
        }

        if (sel.ids.empty())
        {
            handler->PSendSysMessage(Text("No dungeon matches \"{}\". Use .lfgfilter list", "Fandt ingen dungeon der passer på \"{}\". Brug .lfgfilter list"), Trim(arg));
            return true;
        }
        return false;
    }

    // ------------------------------------------------------------------
    // Random queues: is there anything left after the filters?
    // ------------------------------------------------------------------

    struct QueueStatus
    {
        uint32 open = 0;     // dungeons the player or group can get
        uint32 filtered = 0; // dungeons only our filters close
        std::set<std::string> blockers;
    };

    // The player, or everyone in the group who is online.
    std::vector<Player*> QueueMembers(Player* player)
    {
        std::vector<Player*> members;
        if (Group* group = player->GetGroup())
            for (GroupReference* itr = group->GetFirstMember(); itr != nullptr; itr = itr->next())
                if (Player* member = itr->GetSource())
                    members.push_back(member);
        if (members.empty())
            members.push_back(player);
        return members;
    }

    void RefreshLocks(std::vector<Player*> const& members)
    {
        for (Player* member : members)
            sLFGMgr->InitializeLockedDungeons(member, member->GetGroup());
    }

    // Uses the lock lists of the LFG manager: call RefreshLocks first.
    QueueStatus GetQueueStatus(uint32 randomDungeonId, std::vector<Player*> const& members)
    {
        QueueStatus status;
        lfg::LFGDungeonData const* random = sLFGMgr->GetLFGDungeon(randomDungeonId);
        if (!random)
            return status;

        std::vector<std::map<uint32, uint32>> locks;
        for (Player* member : members)
        {
            std::map<uint32, uint32>& memberLocks = locks.emplace_back();
            for (auto const& [entry, reason] : sLFGMgr->GetLockedDungeons(member->GetGUID()))
                memberLocks[entry & DUNGEON_ID_MASK] = reason;
        }

        for (uint32 i = 0; i < sLFGDungeonStore.GetNumRows(); ++i)
        {
            LFGDungeonEntry const* entry = sLFGDungeonStore.LookupEntry(i);
            lfg::LFGDungeonData const* dungeon = entry ? sLFGMgr->GetLFGDungeon(entry->ID) : nullptr;
            if (!dungeon || dungeon->type == lfg::LFG_TYPE_RANDOM || dungeon->group != random->group)
                continue;

            bool closed = false;
            bool closedByServer = false;
            std::set<std::string> blockers;
            for (size_t m = 0; m < members.size(); ++m)
            {
                auto lock = locks[m].find(dungeon->id);
                if (lock == locks[m].end())
                    continue;

                // The random queue ignores the instance lock with this option on
                if (lock->second == lfg::LFG_LOCKSTATUS_RAID_LOCKED && sWorld->getBoolConfig(CONFIG_LFG_ALLOW_COMPLETED)
                    && !sLFGMgr->IsDungeonDisabled(dungeon->map, dungeon->difficulty))
                    continue;

                closed = true;
                if (lock->second == LOCK_EXCLUDED || lock->second == LOCK_DONE_TODAY)
                    blockers.insert(members[m]->GetName());
                else
                    closedByServer = true;
            }

            if (!closed)
                ++status.open;
            else if (!closedByServer)
            {
                ++status.filtered;
                status.blockers.merge(blockers);
            }
        }
        return status;
    }

    constexpr uint32 RANDOM_CLASSIC = 258; // not named in the core's LFG.h

    // The client and the core's random list drop Random Classic after level 58, but
    // the classic dungeons stay open to level 65 and the queue still accepts it.
    bool IsClassicPastItsLevel(Player* player)
    {
        uint32 level = player->GetLevel();
        lfg::LFGDungeonData const* random = sLFGMgr->GetLFGDungeon(RANDOM_CLASSIC);
        if (!random || level <= random->maxlevel)
            return false;

        for (DungeonGroup const& group : Catalogue())
            if (group.expansion == 0 && group.minLevel <= level && level <= group.maxLevel)
                return true;
        return false;
    }

    // The random dungeons the player can queue for.
    std::vector<lfg::LFGDungeonData const*> RandomDungeonsFor(Player* player)
    {
        std::vector<lfg::LFGDungeonData const*> result;
        for (uint32 entry : sLFGMgr->GetRandomAndSeasonalDungeons(player->GetLevel(), player->GetSession()->Expansion()))
            if (lfg::LFGDungeonData const* dungeon = sLFGMgr->GetLFGDungeon(entry & DUNGEON_ID_MASK))
                if (dungeon->type == lfg::LFG_TYPE_RANDOM)
                    result.push_back(dungeon);
        if (IsClassicPastItsLevel(player))
            result.push_back(sLFGMgr->GetLFGDungeon(RANDOM_CLASSIC));
        return result;
    }

    std::string Join(std::set<std::string> const& names)
    {
        std::string result;
        for (std::string const& name : names)
            result += (result.empty() ? "" : ", ") + name;
        return result;
    }

    // Says so when the filters leave nothing in a random queue.
    void WarnIfEmpty(Player* player, uint32 randomDungeonId, std::vector<Player*> const& members)
    {
        QueueStatus status = GetQueueStatus(randomDungeonId, members);
        if (status.open || !status.filtered)
            return;

        ChatHandler handler(player->GetSession());
        std::string name = sLFGMgr->GetLFGDungeon(randomDungeonId)->name;
        if (members.size() > 1)
            handler.PSendSysMessage(Text("|cffff4040No dungeons left in \"{}\"|r: the filters of {} exclude them all. See .lfgfilter group",
                "|cffff4040Ingen dungeons tilbage i \"{}\"|r: filtrene hos {} fravælger dem alle. Se .lfgfilter group"), name, Join(status.blockers));
        else
            handler.PSendSysMessage(Text("|cffff4040No dungeons left in \"{}\"|r: your filter excludes them all. Use .lfgfilter remove or .lfgfilter clear",
                "|cffff4040Ingen dungeons tilbage i \"{}\"|r: dit filter fravælger dem alle. Brug .lfgfilter remove eller .lfgfilter clear"), name);
    }

    bool IsQueued(Player* player)
    {
        return sLFGMgr->GetState(player->GetGUID()) == lfg::LFG_STATE_QUEUED;
    }

    // After a change made with a chat command.
    void AfterChange(Player* player)
    {
        std::vector<Player*> members = QueueMembers(player);
        RefreshLocks(members);
        for (lfg::LFGDungeonData const* random : RandomDungeonsFor(player))
            WarnIfEmpty(player, random->id, members);
        if (IsQueued(player))
            ChatHandler(player->GetSession()).SendSysMessage(Text("You are already in the queue - leave it and join again to use the new filter.",
                "Du står allerede i kø - forlad køen og tilmeld igen for at bruge det nye filter."));
    }

    // Short lines: the client cuts off very long system messages.
    void SendIdLines(ChatHandler* handler, std::string const& prefix, std::set<uint32> const& ids)
    {
        std::string line;
        uint32 count = 0;
        for (uint32 id : ids)
        {
            line += (line.empty() ? "" : ",") + std::to_string(id);
            if (++count % 30 == 0)
            {
                handler->SendSysMessage(prefix + line);
                line.clear();
            }
        }
        if (!line.empty())
            handler->SendSysMessage(prefix + line);
    }
}

// ----------------------------------------------------------------------
// Hooks
// ----------------------------------------------------------------------

class LfgFilterGlobalScript : public GlobalScript
{
public:
    LfgFilterGlobalScript() : GlobalScript("LfgFilterGlobalScript", {
        GLOBALHOOK_ON_INITIALIZE_LOCKED_DUNGEONS,
        GLOBALHOOK_ON_AFTER_UPDATE_ENCOUNTER_STATE }) { }

    void OnInitializeLockedDungeons(Player* player, uint8& /*level*/, uint32& lockData, lfg::LFGDungeonData const* dungeon) override
    {
        if (lockData || !player || !dungeon || !IsEnabled())
            return;

        if (dungeon->type != lfg::LFG_TYPE_DUNGEON && dungeon->type != lfg::LFG_TYPE_HEROIC)
            return;

        if (uint32 required = MissingProgression(player, dungeon->map, dungeon->expansion))
            lockData = LOCK_PROGRESSION + required;
        else
            lockData = FilterLock(GuidOf(player), dungeon->id);
    }

    void OnAfterUpdateEncounterState(Map* map, EncounterCreditType /*type*/, uint32 /*creditEntry*/, Unit* /*source*/, Difficulty /*difficulty*/,
        std::list<DungeonEncounter const*> const* /*encounters*/, uint32 dungeonCompleted, bool /*updated*/) override
    {
        if (!dungeonCompleted || !map || map->IsRaid() || !IsEnabled())
            return;

        for (auto const& itr : map->GetPlayers())
            if (Player* player = itr.GetSource())
                MarkDone(GuidOf(player), dungeonCompleted);
    }
};

class LfgFilterPlayerScript : public PlayerScript
{
public:
    LfgFilterPlayerScript() : PlayerScript("LfgFilterPlayerScript", {
        PLAYERHOOK_ON_LOGIN,
        PLAYERHOOK_ON_LOGOUT,
        PLAYERHOOK_ON_DELETE,
        PLAYERHOOK_CAN_JOIN_LFG }) { }

    void OnPlayerLogin(Player* player) override
    {
        LoadFilter(GuidOf(player), player->GetSession()->GetAccountId());
    }

    void OnPlayerLogout(Player* player) override
    {
        UnloadFilter(GuidOf(player));
    }

    void OnPlayerDelete(ObjectGuid guid, uint32 /*accountId*/) override
    {
        UnloadFilter(guid.GetCounter());
        for (char const* table : { "character_lfg_filter", "character_lfg_filter_settings", "character_lfg_filter_done" })
            CharacterDatabase.Execute("DELETE FROM `{}` WHERE `guid` = {}", table, guid.GetCounter());
    }

    // Never stops the player. The core's own answer to an empty queue is "You do
    // not meet the requirements", so this tells them why.
    bool OnPlayerCanJoinLfg(Player* player, uint8 /*roles*/, std::set<uint32>& dungeons, std::string const& /*comment*/) override
    {
        if (!IsEnabled() || dungeons.size() != 1)
            return true;

        uint32 dungeonId = *dungeons.begin() & DUNGEON_ID_MASK;
        lfg::LFGDungeonData const* dungeon = sLFGMgr->GetLFGDungeon(dungeonId);
        if (!dungeon || dungeon->type != lfg::LFG_TYPE_RANDOM)
            return true;

        // Cheap way out for everyone without a filter, such as queueing bots
        std::vector<Player*> members = QueueMembers(player);
        if (std::all_of(members.begin(), members.end(), [](Player* member) { return GetSkipped(GuidOf(member)).empty(); }))
            return true;

        RefreshLocks(members);
        WarnIfEmpty(player, dungeonId, members);
        return true;
    }
};

class LfgFilterWorldScript : public WorldScript
{
public:
    LfgFilterWorldScript() : WorldScript("LfgFilterWorldScript", {
        WORLDHOOK_ON_AFTER_CONFIG_LOAD,
        WORLDHOOK_ON_STARTUP }) { }

    void OnAfterConfigLoad(bool /*reload*/) override
    {
        LoadProgressionRules();
    }

    void OnStartup() override
    {
        CharacterDatabase.Execute("DELETE FROM `character_lfg_filter_done` WHERE `reset_time` <= {}", Now());
    }
};

// ----------------------------------------------------------------------
// Commands
// ----------------------------------------------------------------------

class LfgFilterCommandScript : public CommandScript
{
public:
    LfgFilterCommandScript() : CommandScript("LfgFilterCommandScript") { }

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable lfgFilterTable =
        {
            { "list",     HandleList,     SEC_PLAYER, Console::No },
            { "add",      HandleAdd,      SEC_PLAYER, Console::No },
            { "remove",   HandleRemove,   SEC_PLAYER, Console::No },
            { "clear",    HandleClear,    SEC_PLAYER, Console::No },
            { "scope",    HandleScope,    SEC_PLAYER, Console::No },
            { "skipdone", HandleSkipDone, SEC_PLAYER, Console::No },
            { "group",    HandleGroup,    SEC_PLAYER, Console::No },
            { "classic",  HandleClassic,  SEC_PLAYER, Console::No },
            // Machine-readable variants used by the LfgFilter client addon
            { "data",     HandleData,     SEC_PLAYER, Console::No },
            { "set",      HandleSet,      SEC_PLAYER, Console::No },
            { "",         HandleShow,     SEC_PLAYER, Console::No }
        };

        static ChatCommandTable commandTable =
        {
            { "lfgfilter", lfgFilterTable }
        };

        return commandTable;
    }

    static bool CheckEnabled(ChatHandler* handler)
    {
        if (IsEnabled())
            return true;
        handler->SendSysMessage(Text("The Dungeon Finder filter is disabled on this server.", "Dungeon Finder-filteret er slået fra på denne server."));
        return false;
    }

    // Addon protocol. Every line starts with "LFGF:" so the addon can hide it.
    //   LFGF:BEGIN
    //   LFGF:D:<expansion>:<minLevel>:<maxLevel>:<normalId>:<normalOff>:<heroicId>:<heroicOff>:<name>
    //   LFGF:O:<accountWide>:<skipDone>
    //   LFGF:T:<id,id,...>                        completed since the daily reset
    //   LFGF:L:<progression>:<id,id,...>          locked until the character has this progression
    //   LFGF:P:<player>:<id,id,...>               skipped by this group member
    //   LFGF:R:<id>:<open>:<filtered>:<name>      dungeons left in a random queue
    //   LFGF:Q:<queued>                           1 = rejoin to use the new filter
    //   LFGF:END
    //   LFGF:SET:<id>:<off>                       answer to "set", followed by R and Q lines
    //   LFGF:ERR:<text>
    static bool HandleData(ChatHandler* handler)
    {
        if (!IsEnabled())
        {
            handler->SendSysMessage("LFGF:ERR:disabled");
            return true;
        }

        Player* player = handler->GetPlayer();
        ObjectGuid::LowType guid = GuidOf(player);
        std::set<uint32> excluded = GetExcluded(guid);

        handler->SendSysMessage("LFGF:BEGIN");
        for (DungeonGroup const& group : Catalogue())
        {
            handler->PSendSysMessage("LFGF:D:{}:{}:{}:{}:{}:{}:{}:{}",
                group.expansion, group.minLevel, group.maxLevel,
                group.normalId, excluded.count(group.normalId) ? 1 : 0,
                group.heroicId, excluded.count(group.heroicId) ? 1 : 0,
                group.name);
        }

        handler->PSendSysMessage("LFGF:O:{}:{}", IsAccountWide(guid) ? 1 : 0, IsSkippingDone(guid) ? 1 : 0);
        SendIdLines(handler, "LFGF:T:", GetDoneToday(guid));

        std::map<uint32, std::set<uint32>> progression;
        for (DungeonGroup const& group : Catalogue())
            if (uint32 required = MissingProgression(player, group.map, group.expansion))
                for (uint32 id : { group.normalId, group.heroicId })
                    if (id)
                        progression[required].insert(id);
        for (auto const& [required, ids] : progression)
            SendIdLines(handler, "LFGF:L:" + std::to_string(required) + ":", ids);

        for (Player* member : QueueMembers(player))
            if (member != player)
                SendIdLines(handler, "LFGF:P:" + member->GetName() + ":", GetSkipped(GuidOf(member)));
        SendQueueLines(handler, player);
        handler->SendSysMessage("LFGF:END");
        return true;
    }

    static void SendQueueLines(ChatHandler* handler, Player* player)
    {
        std::vector<Player*> members = QueueMembers(player);
        RefreshLocks(members);
        for (lfg::LFGDungeonData const* random : RandomDungeonsFor(player))
        {
            QueueStatus status = GetQueueStatus(random->id, members);
            handler->PSendSysMessage("LFGF:R:{}:{}:{}:{}", random->id, status.open, status.filtered, random->name);
        }
        handler->PSendSysMessage("LFGF:Q:{}", IsQueued(player) ? 1 : 0);
    }

    static bool HandleSet(ChatHandler* handler, uint32 dungeonId, uint32 off)
    {
        if (!IsEnabled())
        {
            handler->SendSysMessage("LFGF:ERR:disabled");
            return true;
        }

        if (!dungeonId || !FindGroupById(dungeonId))
        {
            handler->PSendSysMessage("LFGF:ERR:unknown dungeon {}", dungeonId);
            return true;
        }

        Player* player = handler->GetPlayer();
        ObjectGuid::LowType guid = GuidOf(player);
        if (off)
            Exclude(guid, dungeonId);
        else
            Allow(guid, dungeonId);

        handler->PSendSysMessage("LFGF:SET:{}:{}", dungeonId, GetExcluded(guid).count(dungeonId) ? 1 : 0);
        SendQueueLines(handler, player);
        return true;
    }

    static void PrintDungeons(ChatHandler* handler, std::set<uint32> const& ids)
    {
        std::set<DungeonGroup const*> printed;
        for (uint32 id : ids)
            if (DungeonGroup const* group = FindGroupById(id))
                if (printed.insert(group).second)
                    PrintGroup(handler, *group, ids);
    }

    static bool HandleShow(ChatHandler* handler)
    {
        if (!CheckEnabled(handler))
            return true;

        ObjectGuid::LowType guid = GuidOf(handler->GetPlayer());
        std::set<uint32> excluded = GetExcluded(guid);

        if (excluded.empty())
            handler->SendSysMessage(Text("You have not excluded any dungeons.", "Du har ikke fravalgt nogen dungeons."));
        else
        {
            handler->PSendSysMessage(Text("Excluded dungeons ({}):", "Fravalgte dungeons ({}):"), excluded.size());
            PrintDungeons(handler, excluded);
        }

        handler->SendSysMessage(IsAccountWide(guid)
            ? Text("This filter is shared by your whole account.", "Filteret er fælles for hele din konto.")
            : Text("This filter belongs to this character only.", "Filteret gælder kun for denne karakter."));
        handler->PSendSysMessage(IsSkippingDone(guid)
            ? Text("Dungeons completed today are skipped ({}).", "Dungeons klaret i dag springes over ({}).")
            : Text("Dungeons completed today are not skipped ({}).", "Dungeons klaret i dag springes ikke over ({})."), GetDoneToday(guid).size());
        handler->SendSysMessage(Text(
            "Commands: .lfgfilter list [wotlk|tbc|classic|name], add <name|id> [heroic|normal], remove <name|id>, clear, scope <account|character>, skipdone <on|off>, group",
            "Kommandoer: .lfgfilter list [wotlk|tbc|classic|navn], add <navn|id> [heroic|normal], remove <navn|id>, clear, scope <account|character>, skipdone <on|off>, group"));
        return true;
    }

    static bool HandleList(ChatHandler* handler, Optional<Tail> search)
    {
        if (!CheckEnabled(handler))
            return true;

        std::set<uint32> excluded = GetExcluded(GuidOf(handler->GetPlayer()));

        std::string needle = search ? ToLower(Trim(*search)) : "";
        int expansion = -1;
        if (needle == "classic" || needle == "vanilla")
            expansion = 0;
        else if (needle == "tbc" || needle == "bc")
            expansion = 1;
        else if (needle == "wotlk" || needle == "wrath")
            expansion = 2;

        uint32 count = 0;
        for (DungeonGroup const& group : Catalogue())
        {
            if (expansion >= 0)
            {
                if (group.expansion != expansion)
                    continue;
            }
            else if (!needle.empty() && ToLower(group.name).find(needle) == std::string::npos)
                continue;

            PrintGroup(handler, group, excluded, handler->GetPlayer());
            ++count;
        }

        if (!count)
            handler->SendSysMessage(Text("No dungeons found.", "Ingen dungeons fundet."));
        else
            handler->SendSysMessage(Text("|cff40ff40on|r = in the queue, |cffff4040off|r = excluded. N = normal, H = heroic.",
                "|cff40ff40til|r = med i køen, |cffff4040fra|r = fravalgt. N = normal, H = heroic."));
        return true;
    }

    static bool HandleAdd(ChatHandler* handler, Tail arg)
    {
        return ChangeDungeons(handler, arg, true);
    }

    static bool HandleRemove(ChatHandler* handler, Tail arg)
    {
        return ChangeDungeons(handler, arg, false);
    }

    static bool ChangeDungeons(ChatHandler* handler, std::string_view arg, bool exclude)
    {
        if (!CheckEnabled(handler))
            return true;

        Selection sel = Resolve(arg);
        if (ReportResolveProblem(handler, sel, arg))
            return true;

        Player* player = handler->GetPlayer();
        ObjectGuid::LowType guid = GuidOf(player);
        bool changed = false;
        for (uint32 id : sel.ids)
            changed |= exclude ? Exclude(guid, id) : Allow(guid, id);

        if (exclude)
            handler->SendSysMessage(changed ? Text("Excluded:", "Fravalgt:") : Text("Already excluded:", "Allerede fravalgt:"));
        else
            handler->SendSysMessage(changed ? Text("Allowed again:", "Tilladt igen:") : Text("Was not excluded:", "Var ikke fravalgt:"));
        PrintGroup(handler, *sel.groups.front(), GetExcluded(guid), player);
        AfterChange(player);
        return true;
    }

    static bool HandleClear(ChatHandler* handler)
    {
        if (!CheckEnabled(handler))
            return true;

        Player* player = handler->GetPlayer();
        ClearFilter(GuidOf(player));
        handler->SendSysMessage(Text("All dungeons are allowed again.", "Alle dungeons er tilladt igen."));
        AfterChange(player);
        return true;
    }

    static bool HandleScope(ChatHandler* handler, Tail arg)
    {
        if (!CheckEnabled(handler))
            return true;

        std::string scope = ToLower(Trim(arg));
        if (scope != "account" && scope != "character")
        {
            handler->SendSysMessage(Text("Use .lfgfilter scope account or .lfgfilter scope character", "Brug .lfgfilter scope account eller .lfgfilter scope character"));
            return true;
        }

        Player* player = handler->GetPlayer();
        SetAccountWide(GuidOf(player), scope == "account");
        handler->SendSysMessage(scope == "account"
            ? Text("This character now uses the filter shared by your account.", "Denne karakter bruger nu filteret, der er fælles for din konto.")
            : Text("This character now uses its own filter.", "Denne karakter bruger nu sit eget filter."));
        AfterChange(player);
        return true;
    }

    static bool HandleSkipDone(ChatHandler* handler, bool enable)
    {
        if (!CheckEnabled(handler))
            return true;

        Player* player = handler->GetPlayer();
        SetSkipDone(GuidOf(player), enable);
        handler->SendSysMessage(enable
            ? Text("Dungeons you complete are now skipped until the daily reset.", "Dungeons, du klarer, springes nu over indtil daglig reset.")
            : Text("Completed dungeons are no longer skipped.", "Klarede dungeons springes ikke længere over."));
        AfterChange(player);
        return true;
    }

    // Queues for Random Classic, also after level 58 where the client hides it.
    static bool HandleClassic(ChatHandler* handler, Optional<Tail> roleNames)
    {
        if (!CheckEnabled(handler))
            return true;

        Player* player = handler->GetPlayer();
        Group* group = player->GetGroup();

        // The same conditions as when the client asks to join
        if (!sLFGMgr->isOptionEnabled(lfg::LFG_OPTION_ENABLE_DUNGEON_FINDER))
        {
            handler->SendSysMessage(Text("The Dungeon Finder is disabled on this server.", "Dungeon Finder er slået fra på denne server."));
            return true;
        }
        if (group && group->GetLeaderGUID() != player->GetGUID())
        {
            handler->SendSysMessage(Text("Only the group leader can join the queue.", "Kun gruppens leder kan melde jer i køen."));
            return true;
        }

        uint8 roles = 0;
        std::string names = roleNames ? ToLower(std::string(*roleNames)) : "";
        for (std::string_view name : Acore::Tokenize(names, ' ', false))
        {
            if (name == "tank")
                roles |= lfg::PLAYER_ROLE_TANK;
            else if (name == "healer" || name == "heal")
                roles |= lfg::PLAYER_ROLE_HEALER;
            else if (name == "dps" || name == "damage")
                roles |= lfg::PLAYER_ROLE_DAMAGE;
        }
        if (!roles)
        {
            handler->SendSysMessage(Text("Choose your role: .lfgfilter classic <tank|healer|dps>", "Vælg din rolle: .lfgfilter classic <tank|healer|dps>"));
            return true;
        }
        if (group)
            roles |= lfg::PLAYER_ROLE_LEADER;

        RefreshLocks(QueueMembers(player));
        lfg::LfgDungeonSet dungeons = { RANDOM_CLASSIC };
        sLFGMgr->JoinLfg(player, roles, dungeons, "");
        player->UpdateLFGChannel();
        return true;
    }

    static bool HandleGroup(ChatHandler* handler)
    {
        if (!CheckEnabled(handler))
            return true;

        Player* player = handler->GetPlayer();
        if (!player->GetGroup())
        {
            handler->SendSysMessage(Text("You are not in a group.", "Du er ikke i en gruppe."));
            return true;
        }

        bool any = false;
        for (Player* member : QueueMembers(player))
        {
            std::set<uint32> skipped = GetSkipped(GuidOf(member));
            if (skipped.empty())
                continue;
            any = true;
            handler->PSendSysMessage(Text("{} skips ({}):", "{} springer over ({}):"), member->GetName(), skipped.size());
            PrintDungeons(handler, skipped);
        }

        if (!any)
            handler->SendSysMessage(Text("Nobody in the group has excluded any dungeons.", "Ingen i gruppen har fravalgt nogen dungeons."));
        return true;
    }
};

void AddLfgFilterScripts()
{
    new LfgFilterGlobalScript();
    new LfgFilterPlayerScript();
    new LfgFilterWorldScript();
    new LfgFilterCommandScript();
}
