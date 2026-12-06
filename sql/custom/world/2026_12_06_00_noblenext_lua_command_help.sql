SET NAMES utf8mb4;

INSERT INTO `command` (`name`, `help`) VALUES
('rps camera', 'Синтаксис: .rps camera [имя|off|status|help]\nПодключает личную камеру к выбранной цели или к игроку на той же карте. Без цели возвращает камеру персонажу.'),
('rps actioncam', 'Синтаксис: .rps actioncam [on|off|basic|full|reset|status|help|shoulder <число>]\nНастраивает режим ActionCam и смещение камеры за плечо. Без аргументов переключает режим.'),
('rps group targetcam', 'Синтаксис: .rps group targetcam [имя|off|status|help]\nПоказывает участникам с включённым ActionCam выбранную цель или указанного игрока.'),
('rps group selfcam', 'Синтаксис: .rps group selfcam [here|on|off|status|help]\nПодключает участников с включённым ActionCam к камере в текущей точке организатора.'),
('rps group streamcam', 'Синтаксис: .rps group streamcam [on|start|off|status|help]\nПоказывает участникам с включённым ActionCam активную личную камеру организатора.'),
('rps group stopcam', 'Синтаксис: .rps group stopcam\nОстанавливает групповой показ и возвращает участникам их камеры.'),
('rps paura', 'Синтаксис: .rps paura <ID> | off <ID> | remove <ID> | clear | help\nПрименяет или снимает разрешённую ауру на своём персонаже. clear снимает все ауры из списка.'),
('rps taura', 'Синтаксис: .rps taura <ID> | off <ID> | remove <ID> | clear | help\nПрименяет или снимает разрешённую ауру на выбранном игроке или НИП. clear снимает все ауры из списка.'),
('rps pemote', 'Синтаксис: .rps pemote <ID> | 0 | clear | help\nВключает разрешённую эмоцию своего персонажа. 0 и clear сбрасывают эмоцию.')
ON DUPLICATE KEY UPDATE `help` = VALUES(`help`);
