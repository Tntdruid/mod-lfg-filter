-- mod-lfg-filter: dungeons each character has excluded from the Dungeon Finder
CREATE TABLE IF NOT EXISTS `character_lfg_filter` (
  `guid` INT UNSIGNED NOT NULL COMMENT 'characters.guid',
  `dungeon_id` INT UNSIGNED NOT NULL COMMENT 'LFGDungeons.dbc ID',
  PRIMARY KEY (`guid`, `dungeon_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COMMENT='mod-lfg-filter';
