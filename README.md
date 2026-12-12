<p align="center"><img src="icon.png" width="160" alt="mod-lfg-filter logo"></p>

# Dungeon Finder Filter (mod-lfg-filter)

An [AzerothCore](https://www.azerothcore.org) module that lets players choose which dungeons the Dungeon Finder may send them to. It also works for **Random Dungeon**, and the random reward is kept. A small addon for the 3.3.5a client gives every dungeon a checkbox.

By [Tntdruid](https://github.com/Tntdruid). Works with AzerothCore and the mod-playerbots branch. No core changes.

## What it does

- **Filters the random queue:** untick a dungeon, and Random Dungeon never sends you there. Normal and heroic are separate.
- **One filter for the whole account:** set it up once for all your characters, or give a character its own.
- **Skips dungeons you have completed today** (optional): they come back at the daily reset.
- **Shows who blocks what:** in a group, everyone's filters count. The addon shows which members skip a dungeon.
- **Tells you why a queue is empty:** if the filters leave nothing in a random queue, you are told so and whose filter it is.
- **Random Classic after level 58:** the game stops offering it there, although the dungeons are open to level 65. A button in the addon, or a command, still puts you in that queue.
- **Works with mod-individual-progression:** see [below](#mod-individual-progression).
- **English and Danish.**

## The LfgFilter addon

The addon is in `addon/LfgFilter`. Copy that folder to `World of Warcraft/Interface/AddOns/`. The module also works without it, through the chat commands below.

- Open it with the **Filter** button on the Dungeon Finder window, or with `/lfgf`.
- Untick **Normal** or **Heroic** to exclude a dungeon. It is saved on the server right away.
- A green check mark means you have completed the dungeon today. An orange number is how many group members skip it; hover the row to see who.
- A padlock means you need more progression (mod-individual-progression).
- From level 59, **Random Classic** in the Dungeon Finder's Type menu, or in the filter window, joins that queue right away with the roles you have chosen.
- The Dungeon Finder's own tooltip says "You have excluded this dungeon in your filter" instead of "You do not meet the requirements for this dungeon".
- The button next to **Close** switches between English and Danish.

## Player commands

| Command | Effect |
|---|---|
| `.lfgfilter` | Show your excluded dungeons and settings |
| `.lfgfilter list [wotlk\|tbc\|classic\|name]` | List dungeons with their ID and status |
| `.lfgfilter add <name\|id> [heroic\|normal]` | Exclude a dungeon, both difficulties unless you name one |
| `.lfgfilter remove <name\|id> [heroic\|normal]` | Allow it again |
| `.lfgfilter clear` | Allow all dungeons again |
| `.lfgfilter scope <account\|character>` | Use the account's filter or the character's own |
| `.lfgfilter skipdone <on\|off>` | Skip dungeons completed since the daily reset |
| `.lfgfilter classic <tank\|healer\|dps>` | Queue for Random Classic, also after level 58. Several roles are fine |
| `.lfgfilter group` | Show what your group members skip |

Part of a name is enough, for example `.lfgfilter add oculus` or `.lfgfilter add culling heroic`.

## Good to know

- An excluded dungeon is locked for you, so you cannot pick it under Specific Dungeons either.
- If you change the filter while you are in the queue, leave the queue and join again.
- Both filters are kept when you switch between account and character. If the account filter is empty, it starts as a copy of the character's.
- Group members can see each other's filters.

## Installation

1. Clone the module into your server's `modules` folder, then re-run CMake and rebuild:

   ```bash
   cd azerothcore-wotlk/modules
   git clone https://github.com/Tntdruid/mod-lfg-filter.git
   ```

   To update later, run `git pull` in `modules/mod-lfg-filter` and rebuild.
2. The tables in the characters database are created automatically at startup from `data/sql/db-characters`. If you have turned automatic updates off, run those files by hand.
3. Copy `conf/mod_lfg_filter.conf.dist` to `mod_lfg_filter.conf` in your config's `modules` folder.
4. Give your players the addon from `addon/LfgFilter`, or the zip file from the [latest release](https://github.com/Tntdruid/mod-lfg-filter/releases/latest).

## Configuration

| Option | Default | Description |
|---|---|---|
| `LfgFilter.Enable` | `1` | Enable the module |
| `LfgFilter.AccountWideDefault` | `1` | Characters use the account's filter until the player chooses. `0` = the character's own |
| `LfgFilter.Language` | `"en"` | Language of the server's messages: `"en"` or `"da"` |

| `LfgFilter.Progression.Enable` | `1` | Lock dungeons by progression when mod-individual-progression is installed |
| `LfgFilter.Progression.BurningCrusade` | `8` | Progression needed for the Burning Crusade dungeons. `0` = no limit |
| `LfgFilter.Progression.WrathOfTheLichKing` | `13` | The same for the Wrath dungeons |
| `LfgFilter.Progression.Dungeons` | `"585:12, 650:15, 632:16"` | Dungeons that need more than that, as `<map id>:<progression>` |

## mod-individual-progression

[mod-individual-progression](https://github.com/Grimfeather/mod-individual-progression) keeps players out of Outland and Northrend until they have the progression, but the Dungeon Finder does not know that: it sends a level 58 player into Hellfire Ramparts, or picks a dungeon whose teleport is then refused. When that module is installed, this one locks those dungeons in the Dungeon Finder until the character is ready. Game masters, excluded accounts and random bots are not affected. Nothing changes on servers without it.

Keep `IndividualProgression.DisableRDF = 0`, or there is no random queue to filter.

## How it works

The module uses the core's `OnInitializeLockedDungeons` hook to report an excluded dungeon as locked for that player. The Dungeon Finder then leaves it out of the random pool, just like a dungeon the player is too low level for.

## More from Tntdruid

AzerothCore modules:

- [mod-dungeon-quest-npc](https://github.com/Tntdruid/mod-dungeon-quest-npc): a quest giver at every dungeon entrance, and a turn-in NPC at the last boss that teleports you back out
- [mod-pocket-storage](https://github.com/Tntdruid/mod-pocket-storage): auto-deposit to a limitless, account-wide vault, with auto-withdrawal for crafting
- [mod-pocket-vendor](https://github.com/Tntdruid/mod-pocket-vendor): sells junk on loot, with an addon for personal sell and keep lists
- [mod-questparty](https://github.com/Tntdruid/mod-questparty): party members can loot their own quest items from the same game object
- [mod_smartmobspawning](https://github.com/Tntdruid/mod_smartmobspawning): faster respawns for quest mobs while nearby players still need their loot
- [mod_zone_scaling_playerbots](https://github.com/Tntdruid/mod_zone_scaling_playerbots): mobs scale to the player they fight, within the level range of the zone (beta)
- [mod-arac-playerbots](https://github.com/Tntdruid/mod-arac-playerbots): all races, all classes, with mod-playerbots support
- [mod-azerothquest-pack](https://github.com/Tntdruid/mod-azerothquest-pack): 100 scaling quests where the levelling route runs thin
- [mod-coordinates](https://github.com/Tntdruid/mod-coordinates): player and boss coordinates inside dungeons and raids, for addons
- [mod-drawestuff](https://github.com/Tntdruid/mod-drawestuff): shows AzerothQuest's guide target as a beam of light

Addons and tools:

- [AzerothQuest](https://github.com/Tntdruid/AzerothQuest): quest guide addon for 3.3.5a and AzerothCore
- [AddOn Update Tool](https://github.com/Tntdruid/AddOn-Update-Tool-335a): keeps your 3.3.5a addons up to date, including this one

## Changelog

See [CHANGELOG.md](CHANGELOG.md).

## License

GNU AGPL v3, see [LICENSE](LICENSE).
