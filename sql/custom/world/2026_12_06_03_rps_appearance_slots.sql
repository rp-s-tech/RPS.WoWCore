SET NAMES utf8mb4;

CREATE TABLE IF NOT EXISTS `rps_appearance_effect` (
  `id` INT UNSIGNED NOT NULL,
  `name` VARCHAR(80) NOT NULL,
  `visual_kit` INT UNSIGNED NOT NULL,
  PRIMARY KEY (`id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

START TRANSACTION;

-- Source visuals: Vanish (11327) and Rejuvenation (774). Only their visual kits are played.
INSERT INTO `rps_appearance_effect` (`id`, `name`, `visual_kit`) VALUES
(1, 'Дым исчезновения', 43917),
(2, 'Природная вспышка', 276838)
ON DUPLICATE KEY UPDATE `id` = `rps_appearance_effect`.`id`;

INSERT IGNORE INTO `spell_script_names` (`spell_id`, `ScriptName`) VALUES
(1500030, 'spell_noble_next_appearance_slot'),
(1500031, 'spell_noble_next_appearance_slot'),
(1500032, 'spell_noble_next_appearance_slot');

INSERT INTO `command` (`name`, `help`) VALUES
('rps pperm slot', '.rps pperm slot <1–3> morph|size|effect <значение>\nНастраивает один из своих обликов. Размер от 0.5 до 1.3. Значение 0 очищает выбранное поле.'),
('rps pperm slots', '.rps pperm slots\nПоказывает настройки трёх обликов и отмечает активный.'),
('rps pperm effects', '.rps pperm effects\nПоказывает номера и названия эффектов превращения.'),
('rps sslot', '.rps sslot <1–3> morph|size|effect <значение> [имя]\nНастраивает облик выбранного персонажа или персонажа по имени, даже вне игры. Размер от 0.1 до 10. Значение 0 очищает выбранное поле.')
ON DUPLICATE KEY UPDATE `help` = VALUES(`help`);

COMMIT;
