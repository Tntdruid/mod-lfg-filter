-- mod-lfg-filter 1.1.0: account-wide filter, per-character settings and today's completed dungeons
CREATE TABLE IF NOT EXISTS `account_lfg_filter` (
  `account_id` INT UNSIGNED NOT NULL COMMENT 'account.id',
  `dungeon_id` INT UNSIGNED NOT NULL COMMENT 'LFGDungeons.dbc ID',
  PRIMARY KEY (`account_id`, `dungeon_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COMMENT='mod-lfg-filter';

CREATE TABLE IF NOT EXISTS `character_lfg_filter_settings` (
  `guid` INT UNSIGNED NOT NULL COMMENT 'characters.guid',
  `account_wide` TINYINT UNSIGNED NOT NULL DEFAULT 1 COMMENT '1 = use account_lfg_filter, 0 = use character_lfg_filter',
  `skip_done` TINYINT UNSIGNED NOT NULL DEFAULT 0 COMMENT '1 = skip dungeons completed since the daily reset',
  PRIMARY KEY (`guid`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COMMENT='mod-lfg-filter';

CREATE TABLE IF NOT EXISTS `character_lfg_filter_done` (
  `guid` INT UNSIGNED NOT NULL COMMENT 'characters.guid',
  `dungeon_id` INT UNSIGNED NOT NULL COMMENT 'LFGDungeons.dbc ID',
  `reset_time` BIGINT UNSIGNED NOT NULL COMMENT 'Unix time of the daily reset that clears the row',
  PRIMARY KEY (`guid`, `dungeon_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COMMENT='mod-lfg-filter';
