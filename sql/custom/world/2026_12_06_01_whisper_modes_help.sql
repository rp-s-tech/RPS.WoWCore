SET NAMES utf8mb4;

INSERT INTO `command` (`name`, `help`) VALUES
('whispers', 'Синтаксис: .whisper [on|off|gm|lock [on|off]|remove <имя>]\nБез аргументов показывает текущий режим. on открывает личные сообщения. off закрывает их для игроков и ГМ ниже вашего уровня.'),
('whispers gm', 'Синтаксис: .whisper gm\nЛичные сообщения доступны ГМ любого уровня. Игроки писать не могут.'),
('whispers lock', 'Синтаксис: .whisper lock [on|off]\nФиксирует режим личных сообщений при отправке. Без аргументов переключает фиксацию.')
ON DUPLICATE KEY UPDATE `help` = VALUES(`help`);
