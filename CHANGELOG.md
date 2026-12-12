# Changelog

## v1.2.1

- Addon: Random Classic is now also in the Dungeon Finder's own Type menu from level 59. Choosing it joins the queue right away. The server module is unchanged.

## v1.2.0

- Added Random Classic after level 58, where the game stops offering it: a button in the addon and `.lfgfilter classic <tank|healer|dps>`.
- With mod-individual-progression installed, dungeons the character does not have the progression for are locked in the Dungeon Finder: Burning Crusade before 8, Wrath before 13, and Magisters' Terrace, Trial of the Champion and The Forge of Souls later. See the new `LfgFilter.Progression` options.

## v1.1.0

First public release.

- Added a filter shared by the whole account. Characters that already had their own filter keep it until you switch.
- Added an option to skip dungeons completed since the daily reset.
- Added a group view: see which dungeons your group members skip.
- Added a message when the filters leave nothing in a random queue.
- Added English to the addon and the server messages, next to Danish. English is the default.
- The Dungeon Finder's tooltip now says that a dungeon is excluded by your filter.
- Fixed long dungeon lists covering the buttons in the addon window.
- Removed `LfgFilter.LockStatus`, which is no longer needed.

## v1.0.0

- Exclude dungeons from the Dungeon Finder per character, also in Random Dungeon queues, with chat commands and an addon.
