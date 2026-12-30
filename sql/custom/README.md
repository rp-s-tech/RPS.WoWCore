# SQL RPS и NobleNext

Автоматические изменения каждой базы находятся в `auth`, `characters`, `world` и `hotfixes`. Штатный апдейтер читает соответствующие `updates_include` и сортирует файлы по имени. Ручные операции находятся в [manual/rps_combat](manual/rps_combat/README.md). Этот каталог расположен вне четырёх автоматических путей. Добавлять весь `sql/custom` в `updates_include` нельзя, поскольку здесь также лежат межбазовые и ручные SQL.

## Недвижимость и декор

Для каждой базы предусмотрен один файл этого выпуска. Порядок в таблице учитывает зависимость шаблонов от базовых таблиц GobBlueprint.

| База | Файл | Содержимое |
|---|---|---|
| auth | [rps_housing](auth/2026_12_27_00_rps_housing.sql) | Права RBAC |
| characters | [rps_housing](characters/2026_12_27_00_rps_housing.sql) | Дома, аренда, возвраты, общий склад, окраска, торговля и привязки предметов |
| world | [rps_housing](world/2026_12_27_00_rps_housing.sql) | Записи операций с GO, справка команд и обновление кэша объектов |
| roleplay | [gobblueprint_hierarchy](roleplay/2026_12_26_20_gobblueprint_hierarchy.sql) | Структура и масштаб объектов в шаблоне. Требуется `2026_08_09_00_gameobject_blueprint.sql` |

Перед обновлением остановите запись и сохраните резервную копию баз и конфигурации. Проверьте выбранную схему через `SELECT @@hostname, @@port, DATABASE()`. Применяйте файлы в кодировке utf8mb4 с остановкой при первой ошибке. DDL фиксируется отдельно.

Если прежняя сборка уже зарегистрировала файл в `updates`, сравните фактические таблицы с итоговой схемой. При неполной установке примените итоговый файл нужной базы вручную. Проверьте определения через `SHOW CREATE TABLE`. Выражение `IF NOT EXISTS` пропускает существующую таблицу даже при расхождении полей. При поставке замените прежний набор SQL целиком. Файлы из `characters/optional` устанавливаются отдельно.

За деревья объектов в шаблонах отвечает `Roleplay.GobBlueprint.Hierarchy.Enable`. Для прежних конфигураций поддерживается ключ `Roleplay.GobBlueprint.V2.Enable`. При наличии обоих используется новый ключ.

### Проверка торговли

Таблицы `rps_collection_vendor` и `rps_collection_trade` используют InnoDB. Сервер сверяет комментарии таблиц `rps_collection_vendor/v1` и `rps_collection_trade/v1`. Начальные остатки и жетоны задаются отдельно. После обновления справки запрос для world должен вернуть три строки с `sameHelp = 1`.

```sql
-- WORLD до применения. Выгрузите результат вместе с резервной копией.
SELECT name, help FROM command
WHERE name IN ('gdecor trade','gdecor filter','gdecor pickgo','worlddecor trade','worlddecor filter','worlddecor pickgo');

-- WORLD после применения.
SELECT c.name, a.name AS aliasName, BINARY c.help = BINARY a.help AS sameHelp
FROM command c LEFT JOIN command a ON a.name = CONCAT('worlddecor', SUBSTRING(c.name, 7))
WHERE c.name IN ('gdecor trade','gdecor filter','gdecor pickgo');
```

### Витрина НИП

Используйте уже размещённого НИП. `vendorEntry` — номер шаблона существа, общий для всех его спавнов. `decorEntry` — ID доступной модели HouseDecor из серверного каталога. До включения проверьте оба ID. Цена покупки в жетонах персонажа от 1 до 10¹², выкуп от 0 до `price - 1`. Ноль отключает выкуп. Максимум 5 000 позиций на торговца. При превышении сервер закрывает витрину.

В CHARACTERS задайте в одной сессии проверенные целые значения вместо `NULL`. Проверьте остаток и выполните **один** вариант записи. Для пополнения подставьте в `@seen` версию из первого запроса. При нуле изменённых строк перечитайте остаток и версию перед повтором. Покупка, выкуп и ручное изменение цены или запаса должны увеличивать `version`.

```sql
SET @vendor = NULL, @decor = NULL, @price = NULL, @buyback = NULL, @qty = NULL;
SELECT price, buyback, stock, version FROM rps_collection_vendor
WHERE vendorEntry = @vendor AND decorEntry = @decor;
```

Для новой позиции убедитесь, что пара ещё не занята и число позиций у НИП меньше 5 000.

```sql
INSERT INTO rps_collection_vendor (vendorEntry, decorEntry, price, buyback, stock, version)
VALUES (@vendor, @decor, @price, @buyback, @qty, 1);
```

Для пополнения существующей позиции укажите в `@qty` добавляемое количество.

```sql
SET @seen = NULL;
UPDATE rps_collection_vendor SET stock = stock + @qty, version = version + 1
WHERE vendorEntry = @vendor AND decorEntry = @decor AND version = @seen
  AND version < 4294967294 AND @qty BETWEEN 1 AND 4294967295 AND stock <= 4294967295 - @qty;
SELECT ROW_COUNT() AS changed;
```

При потере ответа на запись сначала сверьте строку с записанными ранее значениями. Выкуп доступен только для личного экземпляра с исходной квитанцией покупки у НИП, совпадающим `sourceKey` и ценой покупки строго выше выкупа. При продаже НИП прежний экземпляр переходит в `state = 3`. Не меняйте остатки через `npc_vendor` или ручную выдачу `rps_collection_item`.

### Включение, проверка и откат

После сверки склада установите в [конфигурации](../../src/server/worldserver/worldserver.conf.dist) `Roleplay.WorldDecor.Enable = 1`, `Roleplay.ServerCollection.Enable = 1` и `Roleplay.ServerCollection.Trade = 1`. Перезапустите worldserver. В журнале `housing` ожидается `RPS collection trade ready`. Временная ошибка чтения схемы приводит к повтору через 5 секунд. При несовместимой схеме исправьте миграцию и перезапустите сервер. Персонажем с RBAC 3067 вне боя и режима ГМ выберите живого доступного торговца и откройте `/nntrade shop`. После подтверждения сверяйте номер сделки с `rps_collection_trade.token`, остаток, экземпляр и `rps_property_trade_wallet` обоих участников.

Для [погашения долгов](../../src/server/game/RolePlay/RoleplayPropertyRecoveryRefund.cpp) нужны `Roleplay.Properties.Enable`, `Roleplay.Properties.Market.Enable` и `Roleplay.Properties.Trade.Enable`. Для автоматического освобождения адресов дополнительно нужны `Roleplay.Properties.Interiors.Enable` и `Roleplay.Properties.Expiry.Enable`. Проверьте договоры и маршруты до включения. При заполненном кошельке сервер сохраняет остаток долга и проверяет возможность выплаты каждые 10 секунд. Запрос в CHARACTERS должен вернуть пустой результат.

```sql
SELECT d.propertyId
FROM rps_property_refund d
JOIN rps_property_trade_receipt r ON r.quoteId = d.quoteId
WHERE r.operation <> 'expired' OR r.propertyId <> d.propertyId OR r.ownerGuid <> d.ownerGuid
   OR r.bnetAccountId <> d.bnetAccountId OR d.totalAmount <> r.amount + d.remaining
     + (SELECT COALESCE(SUM(p.amount), 0) FROM rps_property_refund_payment p WHERE p.propertyId = d.propertyId);
```

**Откат без потери данных.** Дождитесь сверки незавершённых оплат. Отключите только `Roleplay.ServerCollection.Trade` и перезапустите сервер, сохранив основной режим коллекции. Для остановки новых автоматических освобождений отключите `Roleplay.Properties.Expiry.Enable`. Оставьте расчёты недвижимости активными для ранее возникших долгов. Сохраните таблицы, версии, квитанции и историю выплат. Не возвращайте старые остатки поверх состоявшихся сделок. Для отката справки восстановите только изменённые строки `command` из копии после сверки, что их не правили позже. Если адрес или вещь уже перешли другому владельцу, восстановление всей базы из старой копии нарушит последующие сделки.

**Локальные тесты из корня RPS.WoWCore.** В Windows используйте x64 Developer PowerShell и установленный каталог MySQL 8.0. Тесты InnoDB создают собственный временный экземпляр без сети. При отсутствии `RPS_TEST_MYSQL_BIN` они пропускаются. Для проверок команд и возвратов с GCC запустите две последние команды в WSL.

```powershell
python -B tests/test_property_sql.py PropertyCommandHelp -v
$env:RPS_TEST_MYSQL_BIN = 'C:\Program Files\MySQL\MySQL Server 8.0\bin'
$env:RPS_TEST_RECOVERY_WSL = 'Ubuntu-24.04'
python -B tests/test_collection_trade_store.py -v
python -B tests/test_property_recovery_mysql.py -v
wsl.exe -d Ubuntu-24.04 -- python3 -B tests/test_collection_trade_runtime.py -v
wsl.exe -d Ubuntu-24.04 -- python3 -B tests/test_property_recovery.py -v
```

## Установка RPS Combat

Начните со схем и обязательных SQL RoleplayCore той версии, из которой собрано ядро. Нужны таблицы HOTFIXES `spell` и `spell_locale`, а также столбец WORLD `npc_vendor.OverrideGoldCost`. Перед применением выберите нужную базу, сделайте резервную копию и остановите процессы записи. SQL-клиент должен останавливаться при первой ошибке.

На чистой схеме порядок RPS-файлов следующий.

| База | Порядок |
|---|---|
| HOTFIXES | `2026_10_26_00_rps_dice_spells.sql` → `2026_10_27_00_rps_action_spells.sql` → `2026_10_27_01_rps_spells_skill_line.sql` → `2026_10_27_03_rps_spells_skill_line_classmask.sql` → `2026_10_30_00_rps_combat_hotfixes.sql` |
| WORLD | `2026_10_30_00_rps_combat_world.sql` → `2026_10_30_01_rps_enable_dice_spells.sql` |
| CHARACTERS | `2026_10_27_01_rps_character_creation.sql` → `2026_10_27_02_rps_race_preset.sql` → `2026_10_30_00_rps_combat_characters.sql` |

Этот порядок совпадает с сортировкой штатного апдейтера внутри каждой базы. Связанные предметные пакеты для ручного развёртывания выполняйте в порядке HOTFIXES, WORLD, CHARACTERS. Для замены стартовой экипировки новым персонажам отдельно выберите ручной пакет WORLD и согласуйте настройку `RPS.StarterOutfit.ReplaceLoadout`. Рассылки экипировки существующим персонажам выбираются отдельно.

## Обновление существующей базы

Проверьте как `updates`, так и данные. При ручном импорте запись файла в `updates` могла отсутствовать. HOTFIXES распознаёт установленные записи кубов, действий и SkillLine, включая дополнительные уведомления актуальных иконок. Маска `16383` сохраняется, известная прежняя маска `0` исправляется с новыми уведомлениями. Неполные и конфликтующие наборы требуют сверки и сохраняются при отказе.

WORLD сохраняет уже созданного собственного торговца и его положение. Определения характеристик, экипировки и RP-чар дополняются без замены действующих значений. CHARACTERS сохраняет существующие профили и состояния создания. Отдельные секции пакетов используют собственные транзакции. Полный файл содержит DDL и несколько транзакций, поэтому после ошибки проверьте завершённые секции перед повтором.

В локальном окружении `make db-update` сначала выполняет `make db-check`. Проверка показывает точные пути, выявляет повторяющиеся имена и проверяет опасные условия для штатных Housing SQL. Перед запуском сверяются подключения с рабочим конфигом, дополнительными `.conf` и переменными `TC_*`. Ручные SQL в автоматической очереди останавливают обновление. Этот запуск сохраняет журнал вынесенных файлов и пропускает зарегистрированные имена. Новые исправления ранее выполненных SQL оформляйте отдельными миграциями.

При поставке переносите удаления вместе с добавлениями. Старые автоматические файлы повышения уровня и кривой опыта, прежнее имя WORLD-включения кубов и две копии Housing из `sql/custom/world/Housing` должны исчезнуть из развёрнутого дерева. Содержимое `sql/updates` поставляется из принятой версии upstream.
