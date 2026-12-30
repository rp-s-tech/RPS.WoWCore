-- World. RPS housing, permanent GO editing and decor groups.
-- Existing spawn receipts and locally customized .gobject help survive reapplication.
SET NAMES utf8mb4;

-- section: gobblueprint_spawn
-- Install before enabling Roleplay.GobBlueprint.Hierarchy.Enable. Do not truncate on restart.
CREATE TABLE IF NOT EXISTS `gameobject_blueprint_spawn` (
  `ticket` BIGINT UNSIGNED NOT NULL,
  `root_guid` BIGINT UNSIGNED NOT NULL,
  `account_id` INT UNSIGNED NOT NULL,
  `open_account` INT UNSIGNED NULL,
  `owner_guid` BIGINT UNSIGNED NOT NULL,
  `bnet_id` INT UNSIGNED NOT NULL,
  `map_id` INT UNSIGNED NOT NULL,
  `phase_id` BIGINT UNSIGNED NOT NULL,
  `layer_mask` INT UNSIGNED NOT NULL,
  `blueprint_key` VARCHAR(32) CHARACTER SET ascii NOT NULL,
  `blueprint_revision` BIGINT UNSIGNED NOT NULL,
  `spawn_ids` TEXT CHARACTER SET ascii NOT NULL COMMENT 'Comma-separated decimal spawn GUIDs, root first',
  `state` ENUM('pending','completed','compensated') NOT NULL,
  `created_at` TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP,
  `closed_at` TIMESTAMP NULL DEFAULT NULL,
  PRIMARY KEY (`ticket`),
  UNIQUE KEY `one_open_spawn` (`open_account`),
  KEY `spawn_state` (`state`,`account_id`),
  CONSTRAINT `chk_bp_open` CHECK (
    (`state`='pending' AND `open_account` IS NOT NULL AND `open_account`=`account_id` AND `closed_at` IS NULL)
    OR (`state`<>'pending' AND `open_account` IS NULL AND `closed_at` IS NOT NULL))
) ENGINE=InnoDB;

-- Manual recovery only. Keep the affected installation offline during review.
-- Match ticket, root, account and the exact list of spawn_ids against the log.
-- For a completed operation verify the world group, map, all spawns and sizes,
-- then roleplay authors, phases and layers. The startup check logs these sets.
-- For a compensation verify absence on both databases, including author rows.
-- Only after that review, set the verified state with a conditional UPDATE:
-- UPDATE gameobject_blueprint_spawn SET state='completed',open_account=NULL,closed_at=CURRENT_TIMESTAMP
-- WHERE ticket=<ticket> AND root_guid=<root> AND open_account=<account> AND state='pending';
-- For confirmed compensation use 'compensated'. Require ROW_COUNT()=1 and read back.
-- The next startup loads unresolved tickets again. Never replay a pending spawn.

-- section: collection_go_write
-- World. Keep the receipt with the permanent spawn update, including its
-- optional size override. Existing gameobject and visibility data stay intact.
CREATE TABLE IF NOT EXISTS `rps_collection_go_receipt` (
  `nonce` BIGINT UNSIGNED NOT NULL,
  `spawnId` BIGINT UNSIGNED NOT NULL,
  `goEntry` INT UNSIGNED NOT NULL,
  `mapId` INT UNSIGNED NOT NULL,
  `actorGuid` BIGINT UNSIGNED NOT NULL,
  `payload` VARBINARY(1024) NOT NULL,
  `createdAt` BIGINT UNSIGNED NOT NULL,
  PRIMARY KEY (`nonce`),
  KEY `idx_collection_go_history` (`spawnId`,`createdAt`),
  CONSTRAINT `chk_collection_go_receipt` CHECK (
    `nonce` > 0 AND `spawnId` > 0 AND `goEntry` > 0 AND `actorGuid` > 0 AND OCTET_LENGTH(`payload`) > 0)
) ENGINE=InnoDB;

-- A failed precondition inserts two identical keys and aborts the transaction.
CREATE TABLE IF NOT EXISTS `rps_collection_go_guard` (
  `id` TINYINT UNSIGNED NOT NULL,
  PRIMARY KEY (`id`)
) ENGINE=InnoDB;

-- section: commands_begin
-- All DDL stays above this transaction. Publish command help and aliases together.
START TRANSACTION;

-- section: property_command_help
INSERT INTO `command` (`name`, `help`) VALUES
('rps home', '.rps home\nКоманды домов. Начните с .rps home list. Номера адресов смотрите в .rps home routes. Подробная справка — .rps home help <команда>.'),
('rps home help', '.rps home help [команда]\nПоказать доступные команды для домов. Для справки по одной команде укажите её имя, например .rps home help routes.\nШтатная справка по той же команде — .help rps home routes.'),
('rps home create', '.rps home create <профиль района> [карта]\nСоздать тестовый дом в свободном профиле. Карта комнаты по умолчанию 2783, для оболочки WMO укажите 5001.\nВыйдите в открытый мир, покиньте транспорт и завершите бой. Для первого дома .rps home list подскажет свободный профиль.'),
('rps home list', '.rps home list\nПоказать ID ваших домов, их профили и карты. У текущего дома есть отметка. ID дома нужен для enter и draft.'),
('rps home enter', '.rps home enter <ID дома>\nВойти в свой тестовый дом из .rps home list. Если вы уже в доме, сначала выполните .rps home leave.\nПосле регистрации адреса используйте назначенный вход.'),
('rps home leave', '.rps home leave\nЗавершить визит и вернуться из дома. Перед переходом в другой дом дождитесь выхода.'),
('rps home info', '.rps home info\nПоказать ID текущего дома, профиль, карту, экземпляр, число комнат и предметов. На карте 5001 также виден статус оболочки WMO.'),
('rps home unwmo', '.rps home unwmo [ID дома]\nСнять оболочку WMO в своём доме на карте 5001. Внутри дома ID можно опустить. Снаружи укажите ID дома из .rps home list.'),
('rps home setentry', '.rps home setentry [reset]\nВ своём доме на карте 5001 встаньте в точке входа и повернитесь в нужную сторону. Команда сохранит позицию и направление для вас и гостей.\nАргумент reset возвращает исходный вход. При повторном входе в игру сохраняется последняя позиция.'),

('rps home routes', '.rps home routes [ID адреса] [страница]\nПоказать адреса, шаблоны, типы входов, GUID спавнов и действия. Без ID или с 0 выводятся все адреса. Страницы начинаются с 1.\nДля bind, open и продажи берите номер из поля «Адрес».'),
('rps home draft', '.rps home draft <ID дома> <название адреса>\nВыйдите из дома. Создайте закрытый адрес по своему шаблону из .rps home list. Название — до 64 символов и 128 байт.\nСохраните номер адреса из ответа или найдите его через .rps home routes. Назначьте вход через .rps home bind.'),
('rps home bind', '.rps home bind <ID адреса> <go или npc> <GUID спавна> <действия> [порядок]\nВозьмите ID адреса из .rps home routes или ответа draft. Подойдите к постоянному спавну на 20 м.\nДля go используйте GUID объекта из .gobject near, для npc — GUID спавна выбранного НИП из .npc info.\nСложите нужные действия. Вход 1, осмотр 2, покупка 4, продление 8, обратный выкуп 16. Все вместе 31. Порядок от 0 до 65535.'),
('rps home unbind', '.rps home unbind <ID адреса> <go или npc> <GUID спавна>\nСнять привязку входа к адресу. Номер адреса, тип и GUID спавна смотрите в .rps home routes. Сначала назначьте замену для обязательных действий.'),
('rps home open', '.rps home open <ID адреса>\nОткрыть помещение как общий зал. Выберите адрес в .rps home routes и заранее назначьте вход через .rps home bind.'),
('rps home close', '.rps home close <ID адреса> [confirm]\nСнять публикацию и отозвать ключи. Проверьте адрес через .rps home routes. Для подтверждения добавьте confirm.\nЗакрыть помещение с владельцем нельзя.'),
('rps home offer', '.rps home offer <ID адреса> <цена> <содержание> <выкуп> [период] [предел предоплаты] [льгота]\nОпубликовать продажу. ID адреса даёт draft или .rps home routes. Укажите цену и содержание в жетонах, оба больше нуля.\nЦена за вычетом выкупа должна покрывать период содержания.\nСроки в днях. Период от 1 до 365, предел больше периода и до 3650, льгота короче периода.'),
('rps home flat', '.rps home flat <ID адреса> <цена>\nВыставить бессрочную квартиру без платы за содержание. Выберите адрес в .rps home routes и укажите положительную цену в жетонах.'),
('rps home starter', '.rps home starter <ID адреса>\nОпубликовать бесплатную стартовую квартиру по адресу из .rps home routes. Получить стартовое жильё можно один раз на учётную запись Battle.net.'),
('rps home grant', '.rps home grant <GUID персонажа> <количество> <ID события>\nВыдать жетоны на жильё игроку в сети с другой учётной записи Battle.net. Нужен доступ 3108. Команда выполняется сразу.\nВыберите игрока и выполните .guid. Для числового GUID возьмите последний блок после дефиса и поставьте перед ним 0x.\nID события — 1–64 символа. Допустимы латинские буквы, цифры, дефис и подчёркивание. Регистр не учитывается.\nОдна выдача за событие на учётную запись Battle.net. Недельный лимит обновляется в понедельник в 00:00 UTC.'),

('rps home stock', '.rps home stock [страница]\nВ своём доме посмотреть свободные вещи со склада Battle.net. Нумерация страниц с 1. Для установки укажите itemId из списка в .rps home place.\nНужны личный режим и право 3067. Если включён режим ГМ, введите .gm off.'),
('rps home place', '.rps home place <itemId>\nПоставить вещь из личной коллекции у своих ног в собственном доме. Возьмите itemId из .rps home stock. После сохранения проверьте .rps home items.\nНужны личный режим и право 3067. Если включён режим ГМ, введите .gm off.'),
('rps home items', '.rps home items [страница]\nВ своём доме посмотреть установленные вещи личной коллекции. Нумерация страниц с 1. Для возврата укажите itemId из списка в .rps home return.\nНужны личный режим и право 3067. Если включён режим ГМ, введите .gm off.'),
('rps home return', '.rps home return <itemId>\nВернуть установленную в своём доме вещь на склад Battle.net. Возьмите itemId из .rps home items. После сохранения проверьте .rps home stock.\nНужны личный режим и право 3067. Если включён режим ГМ, введите .gm off.'),
('rps home allowmove', '.rps home allowmove <itemId> <GUID персонажа> [минуты]\nЧтобы разрешить гостю перемещать одну вещь, вместе войдите в ваш дом с адресом.\nВозьмите itemId из .rps home items. Гость узнает свой GUID через .rps home moves.\nСрок от 1 до 10080 минут, по умолчанию 60. Доступ в дом выдаётся отдельно. Гость не сможет забрать вещь на склад.\nНужны личный режим и право 3067. Отзыв разрешения - .rps home denymove.'),
('rps home denymove', '.rps home denymove <itemId> <GUID персонажа>\nВ своём доме отзовите разрешение гостя перемещать одну вещь. Укажите itemId из .rps home items и числовой GUID персонажа.\nДоступ гостя в дом сохраняется. Нужны личный режим и право 3067.'),
('rps home moves', '.rps home moves [страница]\nВладелец видит выданные в этом доме разрешения, гость - доступные ему вещи и свой GUID даже при пустом списке.\nНумерация страниц с 1. Для переноса гость указывает itemId из списка в .rps home move. Нужны личный режим и право 3067.'),
('rps home move', '.rps home move <itemId>\nВ гостях встаньте в нужную точку и укажите itemId из .rps home moves, чтобы переместить вещь к своим ногам.\nНужны действующее разрешение владельца на эту вещь, доступ в дом, личный режим и право 3067.'),
('rps home edit', '.rps home edit [requestId]\nВ гостях запросите доступ через .rps home edit без параметров. Номер запроса передаёт аддон.\nДля открытия редактора в аддоне введите /nnhome edit [basic|expert]. При просмотре дома редактор недоступен.\nПеремещать можно только вещи, разрешённые владельцем. Список доступных вещей - .rps home moves.\nНужны личный режим и право 3067.'),

('worldsettings', '.worldsettings\nВключить или выключить настройку мира. Для настройки своего объекта щёлкните по нему правой кнопкой.\nДля декора на поддерживаемой карте откройте /nnplot. Между переключениями режима подождите 2 секунды.')
ON DUPLICATE KEY UPDATE `help` = VALUES(`help`);

-- section: collection_command_help
INSERT INTO `command` (`name`, `help`) VALUES
('collection', '.collection\nОткрыть прежнюю коллекцию игровых объектов Battle.net. Право 3068.\nЕсли включена серверная коллекция, для установки декора используйте .worldsettings и /nnplot. Подробнее в .help worlddecor.'),
('collection add', '.collection add <entry> [количество] [имя персонажа]\nПри включённой серверной коллекции команда недоступна.\nДобавить в коллекцию объект по ID шаблона игрового объекта. Нужна модель и разрешённый тип. По умолчанию 1 шт., в запасе до 1000000 шт. одного вида.\nБез имени используется учётная запись выбранного игрока или ваша. Можно указать имя отсутствующего игрока. В консоли имя обязательно. Право 3069.'),
('collection remove', '.collection remove <entry> [количество] [имя персонажа]\nПри включённой серверной коллекции команда недоступна.\nСписать из запаса указанное количество, максимум весь остаток. По умолчанию 1 шт. Размещённые в мире объекты сохранятся. ID шаблона покажет .collection list.\nБез имени используется учётная запись выбранного игрока или ваша. В консоли укажите имя. Право 3069.'),
('collection list', '.collection list [имя персонажа]\nПри включённой серверной коллекции команда недоступна.\nПоказать ID шаблонов, названия, остатки в коллекции Battle.net и количество размещённых объектов с общим лимитом.\nБез имени используется учётная запись выбранного игрока или ваша. Можно указать имя отсутствующего игрока. В консоли имя обязательно. Право 3069.'),
('collection meshprobe', '.collection meshprobe [FileDataID]\nПроверить отображение модели по положительному FileDataID. Вне карт жилья на вашем месте появится пробный MeshObject на 5 минут. Новая проба заменит предыдущую.\nДля удаления пробы выполните команду без аргумента или укажите 0. Только в игре. Право 3069.')
ON DUPLICATE KEY UPDATE `help` = VALUES(`help`);

-- section: gdecor_command_help
-- Only registered .gdecor paths have .worlddecor aliases. The bp verbs share one handler.
INSERT INTO `command` (`name`, `help`) VALUES
('gdecor', '.gdecor\nМировой декор. Право 3067. Прежнее имя .worlddecor тоже работает.\nВключите .worldsettings в открытом мире вне боя и транспорта. Редактор открывается через /nnplot.\nДля личного склада используйте .gm off. Служебный каталог требует .gm on и прав 371 и 3114.\nID размещения и ревизию покажет .gdecor target. GUID спавна игрового объекта (GO) покажет .gobject target.\nИз декора в GO — .gdecor help convert. Из GO в декор — .gdecor help fromgo. Только правка GO — .gdecor help editgo.\nДля обмена всей группы добавьте group в конце команды convert или fromgo. Проверить связи — .gdecor help group.\nШаблоны, копирование и возврат группы на склад — .gdecor help bp. Окно групп — /nngroup.\nСписок команд — .gdecor help. В примерах замените числа своими.'),
('gdecor help', '.gdecor help [подкоманда]\nПоказать доступные команды или справку по одной из них. Право 3067.\nВведите .gdecor help convert, .gdecor help fromgo или .help gdecor editgo. Допустимы сокращения, например .gdecor help tar.\nКоманда convert принимает ID размещения и ревизию. Для fromgo и editgo нужен числовой GUID спавна из .gobject target.\nДля всей группы добавьте group в конце convert или fromgo. Справка по связям декора — .gdecor help group.\nСохранить группу как шаблон, проверить запасы или поставить копию — .gdecor help bp.'),
('gdecor near', '.gdecor near [радиус]\nПоказать до 20 ближайших размещений в вашей фазе и слоях. Радиус от 1 до 100 м, по умолчанию 15 м. Право 3067.\nПример — .gdecor near 30. Для подробностей укажите ID из списка в .gdecor info.'),
('gdecor target', '.gdecor target\nНайти ближайшее видимое размещение в пределах 100 м. Право 3067.\nДля команд с ревизией возьмите ID и ревизию из ответа. Сокращённая команда — .gdec tar.\nСведения об участнике — .gdecor info <ID>. Как перевести всю группу в GO — .gdecor help convert.'),
('gdecor info', '.gdecor info <ID>\nПроверить видимый декор в пределах 100 м. Право 3067. Пример — .gdecor info 42.\nСверьте владельца, форму, ревизию, положение и цвета. У своего декора в форме постоянного GO проверьте GUID спавна.\nЕсли вещь изменилась, запросите ревизию заново. Для поиска GO на месте введите .gobject target.\nСостав группы декора — .gdecor group <ID> в редакторе. Состав группы GO — .gobject group info <GUID спавна>.\nДля обмена целиком добавьте group в конце команды. Примеры — .gdecor help convert и .gdecor help fromgo.'),
('gdecor match', '.gdecor match <entry GO>\nНайти подходящие модели декора для игрового объекта (GO). Возьмите номер шаблона entry из .gobject target. Право 3067.\nПример — .gdecor match 536082. Поиск не меняет объект. Совпадения модели недостаточно для смены формы.'),
('gdecor stock', '.gdecor stock [entry] [страница]\nПосмотреть свободные вещи Battle.net при .gm off. В прежнем режиме видны окрашенные копии персонажа. Право 3067.\nУкажите номер модели или 0 для всех. Страницы с 1, по 20 вещей. Для второй страницы введите .gdecor stock 0 2.\nВ служебном режиме укажите entry, чтобы проверить доступность модели. Личные вещи не расходуются.'),

('gdecor edit', '.gdecor edit\nОбновить данные участка. В открытом мире вне боя и транспорта включите .worldsettings. Право 3067.\nВведите .gdecor edit, затем откройте /nnplot. Проверить состояние можно через /nnplot status.'),
('gdecor group', '.gdecor group <ID>\nВключите .worldsettings и откройте /nnplot. Проверьте связи своего декора на участке. Право 3067.\nПример — .gdecor group 42. В ответе указаны опора, корень группы и прикреплённые предметы.\nДля обмена всей группы оставьте связи на месте. Закройте редактор через /nnplot off и уточните ревизию через .gdecor info 42.\nЕсли ревизия равна 3, введите .gdecor convert 42 go 3 group. Каждый предмет получит свой GUID спавна.\nСостав группы GO — .gobject group info <GUID спавна>. Обратно — .gdecor fromgo <GUID спавна> group.\nПрава и ограничения обмена — .gdecor help convert и .gdecor help fromgo.'),
('gdecor attach', '.gdecor attach <ID предмета> <ID опоры>\nВключите .worldsettings и откройте /nnplot. Выберите два своих видимых предмета. Право 3067.\nПример — .gdecor attach 42 17. Предмет 42 будет двигаться вместе с опорой 17. Проверка — .gdecor group 42.'),
('gdecor detach', '.gdecor detach <ID>\nВключите .worldsettings и откройте /nnplot. Отделите свой предмет от его опоры. Право 3067.\nПример — .gdecor detach 42. Чтобы освободить опору, повторите команду для каждого прикреплённого к ней предмета.'),
('gdecor bp', '.gdecor bp <действие> [параметры]\nЛичные и служебные шаблоны Battle.net хранятся отдельно. Группы от 2 до 128 предметов. Право 3067. Окно — /nngroup.\nВключите .worldsettings. Перед изменениями закройте редактор через /nnplot off. Для list, tree и check можно оставить его открытым.\n.gdecor bp save decor 42 Лагерь — сохранить свою группу с вложенными связями, поворотами, размерами и цветами. ID даст .gdecor target.\n.gdecor bp save go 184 Привал — сохранить группу GO по GUID спавна из .gobject target. Для GO нужен ГМ уровня 2 или выше с правом 3115.\n.gdecor bp list [страница] — получить ключи своих шаблонов в текущем режиме. Для примера возьмём D123.\n.gdecor bp tree plan D123 — посмотреть дерево. Для группы в мире замените plan D123 на decor 42 или go 184.\n.gdecor bp check plan D123 — проверить запасы. Для группы в мире подойдут check decor 42 и check go 184.\n.gdecor bp spawn D123 — поставить декор по шаблону. Сам шаблон предметов не выдаёт.\n.gdecor bp copy decor 42 или .gdecor bp copy go 184 — поставить копию в виде декора. Исходная группа останется на месте.\nПри .gm off для каждого предмета нужна отдельная свободная копия на складе с совпадением всех трёх цветов.\nПри .gm on служебный декор без окраски не расходует личные вещи. Нужны права 371 и 3114, для GO также 3116.\n.gdecor bp store 42 — снять всю группу декора. Личные вещи вернутся на склад, служебные будут списаны.\n.gdecor bp erase D123 — удалить шаблон. Размещённые группы останутся на месте.\nДля spawn, copy, store и erase проверьте ответ сервера и в течение 60 секунд введите .gdecor bp confirm <одноразовый код>.'),

('gdecor add', '.gdecor add <entry> [ID со склада]\nПоставить декор у ног. Для ГМ с правами 3067 и 3112. Включите .worldsettings и закройте редактор через /nnplot off.\nДля точного выбора возьмите оба числа из одной строки .gdecor stock. Пример — .gdecor add 120 718.\nБез ID личный склад расходует свободную копию без окраски. В прежнем режиме ID нужен для окрашенной копии.\nВ служебном режиме укажите только entry декора, в том числе для модели из .gdecor match.\nЕсли поиск моделей закрыт, служебный декор можно поставить по известному entry.'),
('gdecor duplicate', '.gdecor duplicate <ID> <revision>\nПоставить у ног копию своего видимого декора с тем же поворотом и масштабом. Для ГМ с правами 3067 и 3112.\nВключите .worldsettings и закройте редактор через /nnplot off. ID размещения и ревизию покажет .gdecor target.\nПример — .gdecor duplicate 42 3. Даже в группе копируется только выбранный предмет, без связей и окраски. GO не копируется.\nВ личном режиме нужен свободный неокрашенный экземпляр этой модели. Он будет списан со склада.\nВ служебном и прежнем режимах личные запасы не расходуются.'),
('gdecor move', '.gdecor move <ID> [X Y Z]\nПереместить свой декор. Для ГМ с правами 3067 и 3112. Включите .worldsettings и закройте редактор через /nnplot off.\nКоманда .gdecor move 42 перенесёт предмет к вам. Для другой точки укажите сразу три абсолютные координаты на участке.'),
('gdecor turn', '.gdecor turn <ID> <градусы>\nПовернуть свой декор вокруг вертикальной оси, сохранив наклон. Для ГМ с правами 3067 и 3112.\nВключите .worldsettings и закройте редактор через /nnplot off. Пример — .gdecor turn 42 90 прибавит 90 градусов к повороту.'),
('gdecor scale', '.gdecor scale <ID> <масштаб>\nЗадать размер своего декора. Для ГМ с правами 3067 и 3112. Включите .worldsettings и закройте редактор через /nnplot off.\nДопустим масштаб от 0.01 до 5. Дробную часть отделите точкой. Пример — .gdecor scale 42 1.5.'),
('gdecor store', '.gdecor store <ID>\nСнять свой декор. Для ГМ с правами 3067 и 3112. Личная вещь вернётся на склад Battle.net. Служебная спишется.\nВключите .worldsettings. В серверной коллекции сначала снимите связи через .gdecor detach. Закройте редактор через /nnplot off.\nПример — .gdecor store 42. Если вещь стала постоянным GO, сначала верните её в декор через .gdecor fromgo <GUID спавна>.\nВ прежнем режиме сохраняются окрашенные копии персонажа.'),

('gdecor convert', '.gdecor convert <ID> <форма> <revision> [group]\nСоздать постоянный игровой объект (GO) из своего декора или вернуть его в декор. Для ГМ уровня 2 и выше с правами 3067 и 3115.\nВключите .worldsettings и закройте редактор через /nnplot off. ID размещения и текущую ревизию покажет .gdecor target.\nОдин предмет — .gdecor convert 42 go 3. Вся группа — .gdecor convert 42 go 3 group. Нужно право .gobject add (389).\nДля группы из 2–129 предметов добавьте group. Укажите ID и ревизию любого участника. Без group нужен отдельный предмет.\nДля создания группы GO нужны также права 3010 и 3012. Для возврата всей группы в декор — 3017.\nВсе предметы должны быть вашими, на одной карте, в одной фазе и слоях, в пределах 100 м. Масштаб каждого от 0.1 до 3.\nПри .gm off нужна проверенная пара моделей. Для служебного декора включите .gm on. Дополнительно нужны права 3114 и 3116.\nКаждый GO получит свой GUID спавна. Для одного GO доступны .gobject move <GUID>, .gobject turn <GUID> и .gobject set scale <GUID> <размер>.\nДля всей группы — .gobject group move <GUID>, .gobject group rotate <GUID> 45 и .gobject group scale <GUID> 1.1.\nОбратно — .gdecor convert 42 decor 4 или .gdecor convert 42 decor 4 group со свежей ревизией. Нужно право .gobject delete (391).\nПо GUID — .gdecor help fromgo. При возврате восстанавливаются связи декора и сохраняются текущие позиции, повороты и масштабы GO.\nЕсли хотя бы один предмет не подходит, вся группа останется без изменений.'),
('gdecor fromgo', '.gdecor fromgo <GUID спавна> [group]\nЗаменить свой постоянный GO декором на месте. Для ГМ уровня 2 и выше с правами 3067, 3115 и .gobject delete (391).\nВключите .worldsettings рядом с объектом. Закройте редактор через /nnplot off. Возьмите GUID спавна из .gobject target.\nОдин GO — .gdecor fromgo 184. Вся группа — .gdecor fromgo 184 group. Укажите GUID спавна любого участника.\nДля группы из 2–129 GO дополнительно нужно право 3017. Без group нужен отдельный GO. Состав — .gobject group info 184.\nУкажите GUID спавна. Entry обозначает шаблон, ID декора — размещение.\nПри .gm off можно вернуть только свой GO из личного декора. Сохраняются исходные экземпляры и их цвета.\nПри .gm on нужны права 3114 и 3116. Свои обычные GO станут служебным декором. На личный склад они не попадут.\nНужны модели M2 без действий и сценариев с однозначным соответствием. Масштаб каждого GO от 0.1 до 3.\nУ всех GO в пределах 100 м должны совпадать владелец, карта, фаза и слои. Если один GO не подходит, вся группа останется без изменений.\nУ группы из декора восстановятся исходные связи. У обычной группы GO все участники прикрепятся к её корню.\nПри успехе спавны удаляются. Декор сохраняет текущие позиции, повороты и масштабы GO. Связи проверьте в /nnplot через .gdecor group <ID>.\nДля одной правки отдельного GO с сохранением GUID — .gdecor editgo <GUID спавна>.'),
('gdecor return', '.gdecor return <ID> <revision>\nВернуть свой декор на личный склад Battle.net. Право 3067. Для постоянного GO сначала введите .gdecor fromgo <GUID>.\nВключите .worldsettings при .gm off. Выберите вещь без связей в пределах 100 м. Закройте редактор через /nnplot off.\nПроверьте ревизию через .gdecor info 42. Пример возврата — .gdecor return 42 3.\nПрежний коллекционный GO без GUID спавна при наличии совместимой пары можно вернуть сразу. На склад поступает декор.'),
('gdecor bring', '.gdecor bring <ID> <revision>\nПереместить к ногам свой прежний коллекционный GO без GUID спавна. Право 3067. Нужна вещь без связей в пределах 100 м.\nВключите .worldsettings при .gm off и закройте редактор через /nnplot off. Ревизию покажет .gdecor info 42.\nПример — .gdecor bring 42 3. Для постоянного GO используйте .gobject move <GUID спавна>. Декор перемещайте через /nnplot.'),
('gdecor editgo', '.gdecor editgo <GUID спавна>\nОдин раз изменить положение, поворот или размер своего постоянного GO через редактор. Права 3067, 3114 и 3116.\nВключите .gm on и .worldsettings рядом с объектом. Закройте редактор через /nnplot off. GUID покажет .gobject target.\nПример — .gdecor editgo 184. Дождитесь ответа и откройте /nnplot. Масштаб от 0.1 до 3. До сохранения можно ввести .gdecor endgo.\nGO сохраняет свой GUID спавна. Чтобы заменить объект декором, используйте .gdecor fromgo <GUID>.'),
('gdecor endgo', '.gdecor endgo\nОтменить выбор постоянного GO до отправки изменения на сохранение. Нужны .gm on и служебная библиотека ГМ.\nПрава 3067, 3114 и 3116. Введите .gdecor endgo до перемещения. Сохранённое изменение останется в силе.'),
('gdecor transfer', '.gdecor transfer <ID> <GUID персонажа> [confirm]\nПередать одно размещение в пределах 100 м другому персонажу. Только в прежнем режиме для ГМ с правом 3111.\nСначала введите .gdecor transfer 42 97 и проверьте получателя. Связи с опорой и прикреплёнными вещами будут сняты.\nДля подтверждения в течение 60 секунд введите .gdecor transfer 42 97 confirm. Положение вещей сохранится.'),
('gdecor trade', '.gdecor trade list [страница]\nПосмотреть свободные вещи на личном складе. Для обмена нужны личный режим, право 3067 и отсутствие боя.\nОткройте /nntrade <ID> или используйте .gdecor trade item <ID>, чтобы выбрать экземпляр.\n.gdecor trade give <ID> <ревизия> <GUID получателя> <цена> — предложить вещь игроку с другого аккаунта Battle.net в пределах 15 м.\nЦена в жетонах персонажа. Укажите 0 для подарка. Комиссия с продажи 5% с округлением вверх. Подтверждает получатель.\nВыберите торговца и откройте /nntrade shop или .gdecor trade shop [страница]. В поле <НИП> укажите номер шаблона торговца.\n.gdecor trade buy <модель> <версия> <НИП> — запросить покупку.\n.gdecor trade sell <ID> <ревизия> <НИП> — запросить выкуп. НИП выкупает только экземпляры, купленные у НИП дороже цены выкупа.\n.gdecor trade accept <номер> — принять. .gdecor trade cancel <номер> — отменить. Предложение действует 60 секунд.'),
('gdecor filter', '.gdecor filter [0–3]\nВключите .worldsettings. Без параметра команда покажет текущий фильтр выбора моделей в мире и редакторе.\n0 выключает выбор, 1 разрешает M2, 2 — WMO, 3 — оба типа. Требуется право 3067.'),
('gdecor pickgo', '.gdecor pickgo <GUID спавна>\nВыбрать видимую стену WMO в режиме .worldsettings. Включите выбор WMO через .gdecor filter 2 или .gdecor filter 3.\nНужен числовой GUID спавна. Объекты со скриптами и входы в дома недоступны для такого выбора. Требуется право 3067.')
ON DUPLICATE KEY UPDATE `help` = VALUES(`help`);

INSERT INTO `command` (`name`, `help`)
SELECT CONCAT('worlddecor', SUBSTRING(c.`name`, 7)), c.`help`
FROM `command` AS c
WHERE c.`name` IN (
    'gdecor', 'gdecor help', 'gdecor near', 'gdecor target', 'gdecor info',
    'gdecor match', 'gdecor stock', 'gdecor edit', 'gdecor group', 'gdecor attach',
    'gdecor detach', 'gdecor bp', 'gdecor add', 'gdecor duplicate', 'gdecor move',
    'gdecor turn', 'gdecor scale', 'gdecor store', 'gdecor convert', 'gdecor fromgo',
    'gdecor return', 'gdecor bring', 'gdecor editgo', 'gdecor endgo', 'gdecor transfer',
    'gdecor trade', 'gdecor filter', 'gdecor pickgo'
)
ON DUPLICATE KEY UPDATE `help` = VALUES(`help`);

-- section: gobject_command_help
-- В разных поставках world часть справки .gobject уже заполнена.
-- Заменяем только пустые и точно известные штатные тексты (без CR).
-- Сохраняем локальные правки. Команды с LANG_* в ChatCommandBuilder получают
-- справку из trinity_string, строки command для них ядро отвергает.
INSERT INTO `command` (`name`, `help`) VALUES
('gobject activate', '.gobject activate <GUID спавна> [--all-phases]\nАктивировать дверь или кнопку на текущей карте. GUID спавна покажет .gobject near.'),
('gobject add', '.gobject add <entry> [время возрождения в секундах]\nСоздать постоянный игровой объект у своих ног по ID шаблона. В общем мире нужен доступ GM1+, в RP-фазе - право редактирования.\nВ помещении укажите entry объекта WMO без времени возрождения.'),
('gobject add temp', '.gobject add temp <entry> [секунды]\nСоздать временный игровой объект у своих ног по ID шаблона. По умолчанию объект исчезнет через 300 секунд.'),
('gobject delete', '.gobject delete <GUID спавна> [--all-phases]\nУдалить постоянный спавн из мира и базы данных. Перед удалением проверьте его через .gobject info guid <GUID спавна>.'),
('gobject info', '.gobject info <entry>\n.gobject info guid <GUID спавна>\nПо entry показать шаблон игрового объекта. Для конкретного спавна укажите слово guid и номер из .gobject near.'),
('gobject move', '.gobject move <GUID спавна> [X Y Z] [--all-phases]\nПереместить игровой объект к себе или в точку с тремя абсолютными координатами текущей карты. Поворот сохранится. GUID спавна покажет .gobject near.'),
('gobject near', '.gobject near [радиус]\nПоказать ближайшие спавны игровых объектов с учётом вашей фазы и слоёв. По умолчанию радиус 10 м. Для изменения конкретного объекта используйте GUID спавна.'),
('gobject target', '.gobject target [entry или часть названия]\nНайти ближайший подходящий спавн игрового объекта на текущей карте и показать его данные. Без параметров поиск идёт среди всех доступных типов.'),
('gobject turn', '.gobject turn <GUID спавна> [Z [Y [X]]] [--all-phases]\nЗадать абсолютные углы поворота в радианах в порядке Z, Y, X. Без углов объект повернётся по направлению взгляда персонажа. Пропущенные углы Y и X равны нулю.'),
('gobject set phase', '.gobject set phase <GUID спавна> <ID фазы> [--all-phases]\nДобавить игровому объекту обычную фазу по ненулевому ID. Для настройки RP-фазы используйте .help gobject set rps phase.'),
('gobject set scale', '.gobject set scale <GUID спавна> <масштаб> [--all-phases]\nУстановить положительный масштаб игрового объекта. При значении 0 или меньше восстановится размер из шаблона.'),
('gobject set state', '.gobject set state <GUID спавна> <поле> [значение] [--all-phases]\nДля поля 0 задайте состояние с сохранением в базе. 1 меняет тип, 2 - оформление ArtKit, 3 - ход анимации, 4 запускает анимацию, 5 задаёт состояние разрушения, 6 - состояние добычи от 0 до 3.\nПоле -1 без значения отправляет клиенту сообщение об исчезновении объекта.'),
('gobject visibility', '.gobject visibility <GUID спавна> <расстояние>\nСохранить дистанцию видимости игрового объекта в метрах. Допустимы значения строго больше 0 и меньше 5000.'),
('gobject spawngroup', '.gobject spawngroup <ID группы спавнов> [force] [ignorerespawn]\nРазместить на текущей карте объекты группы спавнов. force принудительно создаёт спавны, ignorerespawn позволяет не ждать возрождения. Для групп редактора используйте .gobject group help.'),
('gobject despawngroup', '.gobject despawngroup <ID группы спавнов> [removerespawntime]\nУбрать с текущей карты объекты группы спавнов. Параметр removerespawntime также очищает сроки возрождения.'),
('gobject tele', '.gobject tele <GUID спавна>\nНазначить вашу текущую позицию точкой назначения телепорта при использовании двери, кнопки, активируемого объекта или источника заданий. Объект с запиской или входом в дом для этого недоступен.'),
('gobject teleport', '.gobject teleport <GUID спавна>\nНазначить вашу текущую позицию точкой назначения телепорта при использовании объекта. Полное имя команды .gobject tele. GUID спавна покажет .gobject near.')
ON DUPLICATE KEY UPDATE `help` = IF(TRIM(`help`) = '' OR SHA2(REPLACE(`help`, CHAR(13), ''), 256) = CASE `name`
    WHEN 'gobject activate' THEN '201074ae3046fcbc5306efd2e6783aaaf16f17532b93a4ff9e80771710dce5f8'
    WHEN 'gobject add' THEN '06d29d6278f769f0d26b34d68ad3d1bf922cf7fee11436ce3d7d21019bf5eb41'
    WHEN 'gobject add temp' THEN '9c6467e588c32b597137bb2aa72dcb1c011c6fbc2c0b1ee555591ae9edefa96f'
    WHEN 'gobject delete' THEN '17a9c7de729a2bab45c73cee587e3d54afc0883f45f35761d8cec3913ab6199d'
    WHEN 'gobject despawngroup' THEN '5608e7c12f670b4e912d239baa60de6e1628f23f8f2cc0edbc0c26cee57395d8'
    WHEN 'gobject info' THEN '40c7a2581d6630b2867ddbc073c7e391ecb71d802d323d4226777dd3697dcb7c'
    WHEN 'gobject move' THEN '0d42788db1c0cecba22630b8c76fb668113a793d9ed0d3906d473616bcaa93dc'
    WHEN 'gobject near' THEN 'e265d46b6653c17603a81929909c54de7031e31c83721792c09af3eebfa79d28'
    WHEN 'gobject set phase' THEN 'cc67a475fdc64c5228701d915f6a23386681bae761a3c7273c47880c1cb18dfc'
    WHEN 'gobject set state' THEN 'b914824eaaaea7a22b7afc35b72ece1e9375f927d4587d70d1ae8d57cd1c1858'
    WHEN 'gobject spawngroup' THEN '7009677e22f5fea050c324b713fda40d8857f781f1b77f8be516e6e4ede8b1c7'
    WHEN 'gobject target' THEN '7aacb5fce5384c19dff5d28c3c8217342eaa68e76971bf4c315cee27cdd4139d'
    WHEN 'gobject turn' THEN 'ed628414ce2e1b43b1d227ceb913d2e6398ad53bddc59cabc8bb6384227c0285'
    ELSE '' END, VALUES(`help`), `help`);

-- section: gameobject_cache
-- Refresh cached Generic-as-Goober responses to advertise the settings menu radius.
UPDATE `version` SET `cache_id` = GREATEST(`cache_id`, 26094);

-- section: commands_commit
COMMIT;
