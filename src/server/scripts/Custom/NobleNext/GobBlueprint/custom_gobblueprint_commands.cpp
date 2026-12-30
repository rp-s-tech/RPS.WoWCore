/*
 * NobleNext — .gobject blueprint * (AccountID keys, public/private, member edit).
 * ChatHandler::PSendSysMessage uses printf (%s/%u). Trailing `silent` skips chat dumps.
 */

#include "noble_next_gobblueprint_decor.h"
#include "noble_next_gobblueprint_mgr.h"
#include "../GobGroup/noble_next_gobgroup_protocol.h"

#include "Chat.h"
#include "ChatCommand.h"
#include "ChatCommandTags.h"
#include "Language.h"
#include "Player.h"
#include "RBAC.h"
#include "RoleplayCollectionSpawnRegistry.h"
#include "StringFormat.h"
#include "WorldSession.h"

#include <charconv>
#include <string>
#include <string_view>
#include <vector>

namespace RoleplayCore::NobleNext
{
    using namespace Trinity::ChatCommands;

    namespace
    {
        std::string TailToString(Tail const& value)
        {
            return std::string(value.data(), value.size());
        }

        bool ExtractSilent(std::string& text)
        {
            while (!text.empty() && (text.back() == ' ' || text.back() == '\t'))
                text.pop_back();

            constexpr char const* kSilent = "silent";
            size_t const n = std::char_traits<char>::length(kSilent);
            if (text.size() == n && text == kSilent)
            {
                text.clear();
                return true;
            }
            if (text.size() > n)
            {
                size_t const pos = text.size() - n;
                if (text.compare(pos, n, kSilent) == 0 && (pos == 0 || text[pos - 1] == ' ' || text[pos - 1] == '\t'))
                {
                    if (pos == 0)
                        text.clear();
                    else
                    {
                        text.resize(pos);
                        while (!text.empty() && (text.back() == ' ' || text.back() == '\t'))
                            text.pop_back();
                    }
                    return true;
                }
            }
            return false;
        }

        GobBlueprintListScope ParseListScope(std::string& text)
        {
            auto consume = [&](char const* token, GobBlueprintListScope scope) -> bool
            {
                size_t const n = std::char_traits<char>::length(token);
                if (text.size() >= n && text.compare(0, n, token) == 0
                    && (text.size() == n || text[n] == ' ' || text[n] == '\t'))
                {
                    text.erase(0, n);
                    while (!text.empty() && (text.front() == ' ' || text.front() == '\t'))
                        text.erase(text.begin());
                    return true;
                }
                return false;
            };

            if (consume("mine", GobBlueprintListScope::Mine))
                return GobBlueprintListScope::Mine;
            if (consume("public", GobBlueprintListScope::Public))
                return GobBlueprintListScope::Public;
            if (consume("all", GobBlueprintListScope::All))
                return GobBlueprintListScope::All;
            return GobBlueprintListScope::Mine;
        }

        std::vector<std::string> SplitArgs(std::string const& text)
        {
            std::vector<std::string> out;
            std::string cur;
            for (char ch : text)
            {
                if (ch == ' ' || ch == '\t')
                {
                    if (!cur.empty())
                    {
                        out.push_back(cur);
                        cur.clear();
                    }
                }
                else
                    cur.push_back(ch);
            }
            if (!cur.empty())
                out.push_back(cur);
            return out;
        }

        template<typename T>
        bool ReadId(std::string_view text, T& id)
        {
            auto const end = text.data() + text.size();
            auto const result = std::from_chars(text.data(), end, id);
            return result.ec == std::errc{} && result.ptr == end && id != 0;
        }

        bool InvalidArguments(ChatHandler* handler, Player* player, bool silent, std::string_view verb,
            std::string_view usage)
        {
            if (!silent)
                handler->SendSysMessage(usage);
            GobGroupProtocol::SendBlueprintResult(player, verb, "error", usage);
            handler->SetSentErrorMessage(true);
            return false;
        }

        // Never retry a private decor request as a GO name on missing stock,
        // bad ID or access denial. Legacy names like D123 still have a 1-42 key.
        bool IsDecorKey(std::string_view key)
        {
            return key.size() > 1 && (key.front() == 'D' || key.front() == 'd')
                && key.find_first_not_of("0123456789", 1) == std::string_view::npos && DecorBlueprint::Configured();
        }

        bool DispatchDecor(ChatHandler* handler, Player* player, bool silent, std::string_view verb, std::string const& args)
        {
            // End the old panel's pending operation without faking a GO key,
            // a spawn or a commit. Collection previews and receipts go to chat.
            if (silent)
                GobGroupProtocol::SendBlueprintResult(player, verb, "decor", "Запрос передан в коллекцию декора. Результат в чате.");
            return DecorBlueprint::Execute(handler, args);
        }

        bool DispatchDecorKey(ChatHandler* handler, Player* player, bool silent, std::string_view verb,
            std::string_view action, std::string_view key)
        {
            uint64 id;
            if (key[1] == '0' || !ReadId(key.substr(1), id))
                return InvalidArguments(handler, player, silent, verb, "Укажите ключ из .gdecor bp list, например D123.");
            return DispatchDecor(handler, player, silent, verb, Trinity::StringFormat("{} D{}", action, id));
        }

        bool RejectDecorEdit(ChatHandler* handler, Player* player, bool silent, std::string_view verb)
        {
            return InvalidArguments(handler, player, silent, verb,
                "Шаблон декора приватный. Сохраните изменения как новый шаблон. Для обычных GO введите числовой ключ из списка, например 1-42.");
        }

        void PrintBlueprintInfo(ChatHandler* handler, GobBlueprintRecord const& record)
        {
            uint32 const count = record.PhysicalMemberCount();
            handler->PSendSysMessage("Шаблон %s «%s» — %u GO, формат v%u, %s.",
                record.Key().c_str(), record.Name.c_str(), count, uint32(record.TransformVersion),
                record.IsPublic ? "публичный" : "личный");
            if (record.TransformVersion == GobGroupTransform::Version::Legacy)
                handler->SendSysMessage("Формат v1. Если масштаб исходного объекта не был сохранён, используется стандартный размер.");
            if (record.HasVirtualRoot())
                handler->SendSysMessage("Центр размещения — отдельная точка. Она не добавляет объект в мир.");
            if (!count || count > GOBGROUP_MAX_MEMBERS)
            {
                handler->PSendSysMessage("Для размещения требуется от 1 до %u объектов.", GOBGROUP_MAX_MEMBERS);
                return;
            }

            handler->SendSysMessage("Состав — #memberId / partId / entry × размер. * указывает центр, «стд» — стандартный размер.");
            std::string line;
            for (GobBlueprintMember const& member : record.Members)
            {
                if (!member.Entry)
                    continue;
                std::string const size = member.Size > 0.f ? Trinity::StringFormat("{}", member.Size) : "стд";
                std::string const item = Trinity::StringFormat("{}#{}/{}/{} × {}", member.IsRoot ? "*" : "",
                    member.Id, member.PartId, member.Entry, size);
                if (line.size() + item.size() + 2 > GobGroupProtocol::MAX_PAYLOAD)
                {
                    handler->SendSysMessage(line);
                    line.clear();
                }
                if (!line.empty())
                    line += ", ";
                line += item;
            }
            if (!line.empty())
                handler->SendSysMessage(line);
        }
    }

    class GobBlueprintCommands : public CommandScript
    {
    public:
        GobBlueprintCommands() : CommandScript("noble_next_gobblueprint_commands") { }

        std::span<ChatCommandBuilder const> GetCommands() const override
        {
            static ChatCommandTable memberTable =
            {
                { "add",      HandleMemberAdd,      LANG_COMMAND_GOBBLUEPRINT_MEMBER_HELP, rbac::RBAC_PERM_COMMAND_GOBJECT_BLUEPRINT_MEMBER, Console::No },
                { "remove",   HandleMemberRemove,   LANG_COMMAND_GOBBLUEPRINT_MEMBER_HELP, rbac::RBAC_PERM_COMMAND_GOBJECT_BLUEPRINT_MEMBER, Console::No },
                { "replace",  HandleMemberReplace,  LANG_COMMAND_GOBBLUEPRINT_MEMBER_HELP, rbac::RBAC_PERM_COMMAND_GOBJECT_BLUEPRINT_MEMBER, Console::No },
                { "setroot",  HandleMemberSetRoot,  LANG_COMMAND_GOBBLUEPRINT_MEMBER_HELP, rbac::RBAC_PERM_COMMAND_GOBJECT_BLUEPRINT_MEMBER, Console::No },
                { "setcenter",HandleMemberSetCenter,LANG_COMMAND_GOBBLUEPRINT_MEMBER_HELP, rbac::RBAC_PERM_COMMAND_GOBJECT_BLUEPRINT_MEMBER, Console::No },
            };

            static ChatCommandTable blueprintTable =
            {
                { "help",       HandleHelp,      LANG_COMMAND_GOBBLUEPRINT_HELP,            rbac::RBAC_PERM_COMMAND_GOBJECT_BLUEPRINT_HELP,       Console::No },
                { "list",       HandleList,      LANG_COMMAND_GOBBLUEPRINT_LIST_HELP,       rbac::RBAC_PERM_COMMAND_GOBJECT_BLUEPRINT_LIST,       Console::No },
                { "info",       HandleInfo,      LANG_COMMAND_GOBBLUEPRINT_INFO_HELP,       rbac::RBAC_PERM_COMMAND_GOBJECT_BLUEPRINT_INFO,       Console::No },
                { "new",        HandleNew,       LANG_COMMAND_GOBBLUEPRINT_NEW_HELP,        rbac::RBAC_PERM_COMMAND_GOBJECT_BLUEPRINT_NEW,        Console::No },
                { "update",     HandleUpdate,    LANG_COMMAND_GOBBLUEPRINT_UPDATE_HELP,     rbac::RBAC_PERM_COMMAND_GOBJECT_BLUEPRINT_UPDATE,     Console::No },
                { "spawn",      HandleSpawn,     LANG_COMMAND_GOBBLUEPRINT_SPAWN_HELP,      rbac::RBAC_PERM_COMMAND_GOBJECT_BLUEPRINT_SPAWN,      Console::No },
                { "delete",     HandleDelete,    LANG_COMMAND_GOBBLUEPRINT_DELETE_HELP,     rbac::RBAC_PERM_COMMAND_GOBJECT_BLUEPRINT_DELETE,     Console::No },
                { "rename",     HandleRename,    LANG_COMMAND_GOBBLUEPRINT_RENAME_HELP,     rbac::RBAC_PERM_COMMAND_GOBJECT_BLUEPRINT_RENAME,     Console::No },
                { "set-public", HandleSetPublic, LANG_COMMAND_GOBBLUEPRINT_SET_PUBLIC_HELP, rbac::RBAC_PERM_COMMAND_GOBJECT_BLUEPRINT_SET_PUBLIC, Console::No },
                { "member",     memberTable },
                { "status",     HandleStatus,    LANG_COMMAND_GOBBLUEPRINT_HELP,            rbac::RBAC_PERM_COMMAND_GOBJECT_BLUEPRINT,            Console::No },
            };

            static ChatCommandTable gobjectTable =
            {
                { "blueprint", blueprintTable },
            };

            static ChatCommandTable commandTable =
            {
                { "gobject", gobjectTable },
            };
            return commandTable;
        }

    private:
        static bool RequirePlayer(ChatHandler* handler, Player*& player, std::string_view verb)
        {
            player = handler ? handler->GetPlayer() : nullptr;
            if (!player)
            {
                GobGroupProtocol::SendBlueprintResult(nullptr, verb, "error", "player required");
                handler->SendSysMessage("Команда доступна только в игре.");
                handler->SetSentErrorMessage(true);
                return false;
            }
            return true;
        }

        static bool HandleHelp(ChatHandler* handler)
        {
            handler->SendSysMessage("Шаблоны постоянных GO. Ключ — номер игрового аккаунта и номер шаблона, например 1-42.");
            handler->SendSysMessage("Выберите .gobject group use <guid>. Команда new создаёт шаблон, update заменяет его активной группой.");
            handler->SendSysMessage("Изменения шаблона не затрагивают уже поставленные группы.");
            handler->PSendSysMessage("Постановка — от 1 до %u GO вместе с корнем. Виртуальный центр места не занимает.", GOBGROUP_MAX_MEMBERS);
            handler->SendSysMessage(GobBlueprintMgr::HierarchyEnabled()
                ? "Шаблон сохраняет масштаб каждого объекта. В старых шаблонах исходный размер может отсутствовать."
                : "Включён старый формат. Масштаб из группы не сохраняется. Объекты получат стандартный размер.");
            handler->SendSysMessage("У обычного шаблона GO проверьте состав через info. Команда spawn сразу ставит копию у персонажа по направлению его взгляда.");
            handler->SendSysMessage("Дождитесь результата. Повторный spawn обычного шаблона GO после завершения добавит ещё одну копию.");
            handler->SendSysMessage("  .gobject blueprint list [mine|public|all] [$filter] [silent]");
            handler->SendSysMessage("  .gobject blueprint info|spawn|delete|update <$key|$name> [silent]");
            handler->SendSysMessage("  .gobject blueprint status — проверить ход постановки");
            handler->SendSysMessage("  .gobject blueprint new $name | rename <$key|$name> $new | set-public <$key|$name> <0|1>");
            handler->SendSysMessage("  .gobject blueprint member add object|group <key> <anchor> <guid>");
            handler->SendSysMessage("  .gobject blueprint member remove object <key> <memberId> или remove group <key> <partId>");
            handler->SendSysMessage("  .gobject blueprint member replace <key> <memberId> <entry>");
            handler->SendSysMessage("  .gobject blueprint member setroot <key> <memberId> — центр на выбранном объекте шаблона");
            handler->SendSysMessage("  .gobject blueprint member setcenter <key> player — центр здесь относительно активной группы");
            if (GobBlueprintMgr::HierarchyEnabled())
                handler->SendSysMessage("  .gobject blueprint member setcenter <key> root — отдельный центр на месте корня с сохранением GO");
            if (DecorBlueprint::Enabled())
            {
                handler->SendSysMessage("Для группы GO из декора команда new сохранит отдельный приватный шаблон с вложенными связями и цветами. Список — .gdecor bp list.");
                handler->SendSysMessage("Для ключа D123 команда info покажет дерево. Для spawn и delete нужно подтверждение через .gdecor bp confirm <код>.");
                handler->SendSysMessage("Для обычного шаблона GO с именем вида D123 используйте ключ из .gobject blueprint list, например 1-42.");
            }
            Trinity::ChatCommands::SendCommandHelpFor(*handler, "gobject blueprint");
            return true;
        }

        static bool HandleList(ChatHandler* handler, Optional<Tail> args)
        {
            Player* player = nullptr;
            if (!RequirePlayer(handler, player, "list"))
                return false;

            std::string text = args ? TailToString(*args) : std::string();
            bool const silent = ExtractSilent(text);
            GobBlueprintListScope const scope = ParseListScope(text);
            std::string filter = text;

            std::vector<GobBlueprintListItem> items;
            std::string error;
            if (!sGobBlueprintMgr.List(player, scope, filter, items, error))
            {
                if (!silent)
                    handler->SendSysMessage(error.c_str());
                GobGroupProtocol::SendBlueprintResult(player, "list", "error", error);
                handler->SetSentErrorMessage(true);
                return false;
            }

            GobGroupProtocol::SendBlueprintList(player, items, filter);
            if (!silent)
            {
                handler->PSendSysMessage("Шаблоны: %u", uint32(items.size()));
                for (GobBlueprintListItem const& item : items)
                {
                    handler->PSendSysMessage("  [%s] «%s» — %u GO%s%s",
                        item.Key().c_str(), item.Name.c_str(), item.MemberCount,
                        item.IsPublic ? " [public]" : " [private]",
                        item.CanMutate ? "" : " (ro)");
                }
                if (DecorBlueprint::Enabled())
                    handler->SendSysMessage("Шаблоны декора — .gdecor bp list. Для обычного GO с именем вида D123 используйте ключ из квадратных скобок.");
            }
            GobGroupProtocol::SendBlueprintResult(player, "list", "ok",
                Trinity::StringFormat("count={}", items.size()));
            return true;
        }

        static bool HandleInfo(ChatHandler* handler, Tail name)
        {
            Player* player = nullptr;
            if (!RequirePlayer(handler, player, "info"))
                return false;

            std::string key = TailToString(name);
            bool const silent = ExtractSilent(key);
            if (key.empty())
            {
                handler->SendSysMessage("Использование: .gobject blueprint info <$key|$name>");
                handler->SetSentErrorMessage(true);
                return false;
            }

            if (IsDecorKey(key))
                return DispatchDecorKey(handler, player, silent, "info", "tree plan", key);

            GobBlueprintRecord record;
            std::string error;
            if (!sGobBlueprintMgr.Info(player, key, record, error))
            {
                if (!silent)
                    handler->SendSysMessage(error.c_str());
                GobGroupProtocol::SendBlueprintResult(player, "info", "error", error);
                handler->SetSentErrorMessage(true);
                return false;
            }

            GobGroupProtocol::SendBlueprintInfo(player, record);
            if (!silent)
                PrintBlueprintInfo(handler, record);
            GobGroupProtocol::SendBlueprintResult(player, "info", "ok", record.Key());
            return true;
        }

        static bool HandleNew(ChatHandler* handler, Tail name)
        {
            Player* player = nullptr;
            if (!RequirePlayer(handler, player, "new"))
                return false;

            std::string nameStr = TailToString(name);
            bool const silent = ExtractSilent(nameStr);
            if (nameStr.empty())
            {
                handler->SendSysMessage("Использование: .gobject blueprint new $name");
                handler->SetSentErrorMessage(true);
                return false;
            }

            if (DecorBlueprint::Configured())
            {
                auto const root = sGobGroupMgr.GetActiveRoot(player->GetSession()->GetAccountId());
                if (root && RpsCollection::Spawn::Bound(root))
                    return DispatchDecor(handler, player, silent, "new", Trinity::StringFormat("save go {} {}", root, nameStr));
                if (IsDecorKey(nameStr))
                    return InvalidArguments(handler, player, silent, "new", "Имена вида D123 заняты шаблонами декора. Выберите другое имя.");
            }

            std::string error;
            if (!sGobBlueprintMgr.NewFromActiveGroup(player, nameStr, error, silent))
            {
                if (!silent)
                    handler->SendSysMessage(error.c_str());
                GobGroupProtocol::SendBlueprintResult(player, "new", "error", error);
                handler->SetSentErrorMessage(true);
                return false;
            }
            // Template changes send an acknowledgment and the final reply after commit.
            if (GobBlueprintMgr::HierarchyEnabled())
                return true;

            GobBlueprintRecord record;
            std::string infoError;
            uint32 count = 0;
            if (sGobBlueprintMgr.Info(player, nameStr, record, infoError))
                count = record.PhysicalMemberCount();

            if (!silent)
                handler->PSendSysMessage("Шаблон «%s» сохранён как %s (%u GO)",
                    nameStr.c_str(), record.Key().c_str(), count);
            GobGroupProtocol::SendBlueprintResult(player, "new", "ok",
                Trinity::StringFormat("{}:{}", record.Key(), count));
            if (count > 0 || record.HasVirtualRoot())
                GobGroupProtocol::SendBlueprintInfo(player, record);
            return true;
        }

        static bool HandleUpdate(ChatHandler* handler, Tail name)
        {
            Player* player = nullptr;
            if (!RequirePlayer(handler, player, "update"))
                return false;

            std::string key = TailToString(name);
            bool const silent = ExtractSilent(key);
            if (key.empty())
            {
                handler->SendSysMessage("Использование: .gobject blueprint update <$key|$name>");
                handler->SetSentErrorMessage(true);
                return false;
            }

            if (IsDecorKey(key))
                return RejectDecorEdit(handler, player, silent, "update");

            std::string error;
            if (!sGobBlueprintMgr.UpdateFromActiveGroup(player, key, error, silent))
            {
                if (!silent)
                    handler->SendSysMessage(error.c_str());
                GobGroupProtocol::SendBlueprintResult(player, "update", "error", error);
                handler->SetSentErrorMessage(true);
                return false;
            }
            if (GobBlueprintMgr::HierarchyEnabled())
                return true;

            GobBlueprintRecord record;
            std::string infoError;
            uint32 count = 0;
            if (sGobBlueprintMgr.Info(player, key, record, infoError))
                count = record.PhysicalMemberCount();

            if (!silent)
                handler->PSendSysMessage("Шаблон %s перезаписан (%u GO). Мир не изменён.",
                    record.Key().c_str(), count);
            GobGroupProtocol::SendBlueprintResult(player, "update", "ok",
                Trinity::StringFormat("{}:{}", record.Key(), count));
            GobGroupProtocol::SendBlueprintInfo(player, record);
            return true;
        }

        static bool HandleSpawn(ChatHandler* handler, Tail name)
        {
            Player* player = nullptr;
            if (!RequirePlayer(handler, player, "spawn"))
                return false;

            std::string key = TailToString(name);
            bool const silent = ExtractSilent(key);
            if (key.empty())
            {
                handler->SendSysMessage("Использование: .gobject blueprint spawn <$key|$name>");
                handler->SetSentErrorMessage(true);
                return false;
            }

            if (IsDecorKey(key))
                return DispatchDecorKey(handler, player, silent, "spawn", "spawn", key);

            std::string error;
            if (!sGobBlueprintMgr.Spawn(player, key, error))
            {
                if (!silent)
                    handler->SendSysMessage(error.c_str());
                GobGroupProtocol::SendBlueprintResult(player, "spawn", "error", error);
                handler->SetSentErrorMessage(true);
                return false;
            }

            if (!silent)
                handler->PSendSysMessage("Ставим шаблон «%s» у ваших ног…", key.c_str());
            GobGroupProtocol::SendBlueprintResult(player, "spawn", "queued", key);
            GobGroupProtocol::SendBlueprintStatus(player, sGobBlueprintMgr.BuildStatus(player));
            return true;
        }

        static bool HandleDelete(ChatHandler* handler, Tail name)
        {
            Player* player = nullptr;
            if (!RequirePlayer(handler, player, "delete"))
                return false;

            std::string key = TailToString(name);
            bool const silent = ExtractSilent(key);
            if (key.empty())
            {
                handler->SendSysMessage("Использование: .gobject blueprint delete <$key|$name>");
                handler->SetSentErrorMessage(true);
                return false;
            }

            if (IsDecorKey(key))
                return DispatchDecorKey(handler, player, silent, "delete", "erase", key);

            std::string error;
            if (!sGobBlueprintMgr.Delete(player, key, error, silent))
            {
                if (!silent)
                    handler->SendSysMessage(error.c_str());
                GobGroupProtocol::SendBlueprintResult(player, "delete", "error", error);
                handler->SetSentErrorMessage(true);
                return false;
            }
            if (GobBlueprintMgr::HierarchyEnabled())
                return true;

            if (!silent)
                handler->PSendSysMessage("Шаблон «%s» удалён.", key.c_str());
            GobGroupProtocol::SendBlueprintResult(player, "delete", "ok", key);
            return true;
        }

        static bool HandleRename(ChatHandler* handler, std::string_view oldName, Tail newName)
        {
            Player* player = nullptr;
            if (!RequirePlayer(handler, player, "rename"))
                return false;
            if (oldName.empty() || newName.empty())
            {
                handler->SendSysMessage("Использование: .gobject blueprint rename <$key|$name> $new");
                handler->SetSentErrorMessage(true);
                return false;
            }

            std::string const oldStr(oldName);
            std::string newStr = TailToString(newName);
            bool const silent = ExtractSilent(newStr);
            if (newStr.empty())
            {
                handler->SendSysMessage("Использование: .gobject blueprint rename <$key|$name> $new");
                handler->SetSentErrorMessage(true);
                return false;
            }

            if (IsDecorKey(oldStr))
                return RejectDecorEdit(handler, player, silent, "rename");
            if (IsDecorKey(newStr))
                return InvalidArguments(handler, player, silent, "rename", "Имена вида D123 заняты шаблонами декора. Выберите другое имя.");

            std::string error;
            if (!sGobBlueprintMgr.Rename(player, oldStr, newStr, error, silent))
            {
                if (!silent)
                    handler->SendSysMessage(error.c_str());
                GobGroupProtocol::SendBlueprintResult(player, "rename", "error", error);
                handler->SetSentErrorMessage(true);
                return false;
            }
            if (GobBlueprintMgr::HierarchyEnabled())
                return true;

            if (!silent)
                handler->PSendSysMessage("Шаблон «%s» переименован в «%s».", oldStr.c_str(), newStr.c_str());
            GobGroupProtocol::SendBlueprintResult(player, "rename", "ok",
                Trinity::StringFormat("{}->{}", oldStr, newStr));
            return true;
        }

        static bool HandleSetPublic(ChatHandler* handler, Tail args)
        {
            Player* player = nullptr;
            if (!RequirePlayer(handler, player, "set-public"))
                return false;

            std::string text = TailToString(args);
            bool const silent = ExtractSilent(text);
            auto parts = SplitArgs(text);
            bool const isPublic = !parts.empty() && (parts.back() == "1" || parts.back() == "public" || parts.back() == "on");
            if (parts.size() < 2 || (!isPublic && parts.back() != "0" && parts.back() != "private" && parts.back() != "off"))
                return InvalidArguments(handler, player, silent, "set-public", ".gobject blueprint set-public <ключ или имя> <0|1>");
            std::string key = parts[0];
            for (size_t i = 1; i + 1 < parts.size(); ++i)
                key += " " + parts[i];

            if (IsDecorKey(key))
                return RejectDecorEdit(handler, player, silent, "set-public");

            std::string error;
            if (!sGobBlueprintMgr.SetPublic(player, key, isPublic, error, silent))
            {
                if (!silent)
                    handler->SendSysMessage(error.c_str());
                GobGroupProtocol::SendBlueprintResult(player, "set-public", "error", error);
                handler->SetSentErrorMessage(true);
                return false;
            }
            if (GobBlueprintMgr::HierarchyEnabled())
                return true;

            if (!silent)
                handler->PSendSysMessage("Шаблон «%s» теперь %s.", key.c_str(), isPublic ? "публичный" : "приватный");
            GobGroupProtocol::SendBlueprintResult(player, "set-public", "ok",
                Trinity::StringFormat("{}:{}", key, isPublic ? 1 : 0));
            return true;
        }

        static bool HandleMemberAdd(ChatHandler* handler, Tail args)
        {
            Player* player = nullptr;
            if (!RequirePlayer(handler, player, "member-add"))
                return false;

            std::string text = TailToString(args);
            bool const silent = ExtractSilent(text);
            auto parts = SplitArgs(text);
            // add object|group <key> <anchor> <guid>
            uint64 anchor, guid;
            if (parts.size() != 4 || !ReadId(parts[2], anchor) || !ReadId(parts[3], guid))
                return InvalidArguments(handler, player, silent, "member-add", ".gobject blueprint member add object|group <key> <anchorGroup> <guid>");
            if (IsDecorKey(parts[1]))
                return RejectDecorEdit(handler, player, silent, "member-add");

            std::string const kind = parts[0];
            std::string const key = parts[1];
            std::string error;
            bool ok = false;
            if (kind == "object" || kind == "go")
                ok = sGobBlueprintMgr.MemberAddObject(player, key, anchor, guid, error, silent);
            else if (kind == "group")
                ok = sGobBlueprintMgr.MemberAddGroup(player, key, anchor, guid, error, silent);
            else
                error = "Ожидается object|group";

            if (!ok)
            {
                if (!silent)
                    handler->SendSysMessage(error.c_str());
                GobGroupProtocol::SendBlueprintResult(player, "member-add", "error", error);
                handler->SetSentErrorMessage(true);
                return false;
            }
            if (GobBlueprintMgr::HierarchyEnabled())
                return true;

            GobBlueprintRecord record;
            std::string infoError;
            if (sGobBlueprintMgr.Info(player, key, record, infoError))
                GobGroupProtocol::SendBlueprintInfo(player, record);
            if (!silent)
                handler->PSendSysMessage("В шаблон «%s» добавлен %s.", key.c_str(), kind.c_str());
            GobGroupProtocol::SendBlueprintResult(player, "member-add", "ok", key);
            return true;
        }

        static bool HandleMemberRemove(ChatHandler* handler, Tail args)
        {
            Player* player = nullptr;
            if (!RequirePlayer(handler, player, "member-remove"))
                return false;

            std::string text = TailToString(args);
            bool const silent = ExtractSilent(text);
            auto parts = SplitArgs(text);
            // remove object|group <key> <id>
            uint32 id;
            if (parts.size() != 3 || !ReadId(parts[2], id))
                return InvalidArguments(handler, player, silent, "member-remove", ".gobject blueprint member remove object|group <key> <id>");
            if (IsDecorKey(parts[1]))
                return RejectDecorEdit(handler, player, silent, "member-remove");

            std::string const kind = parts[0];
            std::string const key = parts[1];
            std::string error;
            bool ok = false;
            if (kind == "object" || kind == "go")
                ok = sGobBlueprintMgr.MemberRemoveObject(player, key, id, error, silent);
            else if (kind == "group")
                ok = sGobBlueprintMgr.MemberRemoveGroup(player, key, id, error, silent);
            else
                error = "Ожидается object|group";

            if (!ok)
            {
                if (!silent)
                    handler->SendSysMessage(error.c_str());
                GobGroupProtocol::SendBlueprintResult(player, "member-remove", "error", error);
                handler->SetSentErrorMessage(true);
                return false;
            }
            if (GobBlueprintMgr::HierarchyEnabled())
                return true;

            GobBlueprintRecord record;
            std::string infoError;
            if (sGobBlueprintMgr.Info(player, key, record, infoError))
                GobGroupProtocol::SendBlueprintInfo(player, record);
            if (!silent)
                handler->PSendSysMessage("Из шаблона «%s» удалён %s #%u.", key.c_str(), kind.c_str(), id);
            GobGroupProtocol::SendBlueprintResult(player, "member-remove", "ok", key);
            return true;
        }

        static bool HandleMemberReplace(ChatHandler* handler, Tail args)
        {
            Player* player = nullptr;
            if (!RequirePlayer(handler, player, "member-replace"))
                return false;

            std::string text = TailToString(args);
            bool const silent = ExtractSilent(text);
            auto parts = SplitArgs(text);
            // replace <key> <memberId> <entry>
            uint32 memberId, entry;
            if (parts.size() != 3 || !ReadId(parts[1], memberId) || !ReadId(parts[2], entry))
                return InvalidArguments(handler, player, silent, "member-replace", ".gobject blueprint member replace <key> <memberId> <entry>");
            if (IsDecorKey(parts[0]))
                return RejectDecorEdit(handler, player, silent, "member-replace");

            std::string const key = parts[0];
            std::string error;
            if (!sGobBlueprintMgr.MemberReplace(player, key, memberId, entry, error, silent))
            {
                if (!silent)
                    handler->SendSysMessage(error.c_str());
                GobGroupProtocol::SendBlueprintResult(player, "member-replace", "error", error);
                handler->SetSentErrorMessage(true);
                return false;
            }
            if (GobBlueprintMgr::HierarchyEnabled())
                return true;

            GobBlueprintRecord record;
            std::string infoError;
            if (sGobBlueprintMgr.Info(player, key, record, infoError))
                GobGroupProtocol::SendBlueprintInfo(player, record);
            if (!silent)
                handler->PSendSysMessage("В шаблоне «%s» member #%u заменён на entry %u.",
                    key.c_str(), memberId, entry);
            GobGroupProtocol::SendBlueprintResult(player, "member-replace", "ok", key);
            return true;
        }

        static bool HandleMemberSetRoot(ChatHandler* handler, Tail args)
        {
            Player* player = nullptr;
            if (!RequirePlayer(handler, player, "member-setroot"))
                return false;

            std::string text = TailToString(args);
            bool const silent = ExtractSilent(text);
            auto parts = SplitArgs(text);
            uint32 memberId;
            if (parts.size() != 2 || !ReadId(parts[1], memberId))
                return InvalidArguments(handler, player, silent, "member-setroot", ".gobject blueprint member setroot <key> <memberId>");
            if (IsDecorKey(parts[0]))
                return RejectDecorEdit(handler, player, silent, "member-setroot");

            std::string const key = parts[0];
            std::string error;
            if (!sGobBlueprintMgr.MemberSetRoot(player, key, memberId, error, silent))
            {
                if (!silent)
                    handler->SendSysMessage(error.c_str());
                GobGroupProtocol::SendBlueprintResult(player, "member-setroot", "error", error);
                handler->SetSentErrorMessage(true);
                return false;
            }
            if (GobBlueprintMgr::HierarchyEnabled())
                return true;

            GobBlueprintRecord record;
            std::string infoError;
            if (sGobBlueprintMgr.Info(player, key, record, infoError))
                GobGroupProtocol::SendBlueprintInfo(player, record);
            if (!silent)
                handler->PSendSysMessage("Центр шаблона «%s» перенесён на объект #%u.", key.c_str(), memberId);
            GobGroupProtocol::SendBlueprintResult(player, "member-setroot", "ok", key);
            return true;
        }

        static bool HandleMemberSetCenter(ChatHandler* handler, Tail args)
        {
            Player* player = nullptr;
            if (!RequirePlayer(handler, player, "member-setcenter"))
                return false;

            std::string text = TailToString(args);
            bool const silent = ExtractSilent(text);
            auto parts = SplitArgs(text);
            bool const fromPlayer = parts.size() == 1 || (parts.size() == 2 && (parts[1] == "player" || parts[1] == "here"));
            // Legacy setcenter(false) removes the original physical root.
            if (!fromPlayer && (parts.size() != 2 || parts[1] != "root" || !GobBlueprintMgr::HierarchyEnabled()))
                return InvalidArguments(handler, player, silent, "member-setcenter", GobBlueprintMgr::HierarchyEnabled()
                    ? ".gobject blueprint member setcenter <key> [player|root]"
                    : ".gobject blueprint member setcenter <key> [player]");
            if (IsDecorKey(parts[0]))
                return RejectDecorEdit(handler, player, silent, "member-setcenter");

            std::string const key = parts[0];
            std::string error;
            if (!sGobBlueprintMgr.MemberSetCenter(player, key, fromPlayer, error, silent))
            {
                if (!silent)
                    handler->SendSysMessage(error.c_str());
                GobGroupProtocol::SendBlueprintResult(player, "member-setcenter", "error", error);
                handler->SetSentErrorMessage(true);
                return false;
            }
            if (GobBlueprintMgr::HierarchyEnabled())
                return true;

            GobBlueprintRecord record;
            std::string infoError;
            if (sGobBlueprintMgr.Info(player, key, record, infoError))
                GobGroupProtocol::SendBlueprintInfo(player, record);
            if (!silent)
                handler->PSendSysMessage("Центр шаблона «%s» перенесён в позицию персонажа.", key.c_str());
            GobGroupProtocol::SendBlueprintResult(player, "member-setcenter", "ok", key);
            return true;
        }

        static bool HandleStatus(ChatHandler* handler, Optional<EXACT_SEQUENCE("silent")> silentFlag)
        {
            Player* player = nullptr;
            if (!RequirePlayer(handler, player, "status"))
                return false;

            bool const silent = !!silentFlag;
            std::string const status = sGobBlueprintMgr.BuildStatus(player);
            if (!silent)
                handler->SendSysMessage(status.c_str());
            GobGroupProtocol::SendBlueprintStatus(player, status);
            GobGroupProtocol::SendBlueprintResult(player, "status", "ok", status);
            return true;
        }
    };
}

void AddSC_NobleNextGobBlueprintCommands()
{
    new RoleplayCore::NobleNext::GobBlueprintCommands();
}
