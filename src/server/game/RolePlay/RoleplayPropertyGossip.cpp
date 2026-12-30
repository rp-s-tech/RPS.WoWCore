#include "RoleplayPropertyGossip.h"
#include "RoleplayPropertyMarket.h"
#include "Creature.h"
#include "CreatureData.h"
#include "GossipDef.h"
#include "Map.h"
#include "MapManager.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "StringConvert.h"
#include "Util.h"
#include "WorldSession.h"
#include <algorithm>
#include <atomic>
#include <ctime>
#include <memory>

namespace RpsProperty::Market
{
    struct GossipPage
    {
        ObjectGuid Source;
        uint64 Session = 0;
        std::vector<std::pair<std::string, std::string>> Options;
        std::size_t Offset = 0;
    };

    namespace
    {
        constexpr uint32 Sender = 0x52505347; // RPSG
        enum Action : uint32 { ShowProperties, ShowVendor, PreviousPage, NextPage, ClosePage, FirstRow };
        constexpr std::size_t PageSize = 20;
        static_assert(PageSize + 3 <= GOSSIP_MAX_MENU_ITEMS);

        void Add(GossipMenu& menu, uint32 action, std::string const& text, bool confirm = false)
        {
            // A delayed double click must never choose the same row of a newer quote.
            static std::atomic<uint32> sequence = 0;
            int32 id;
            do
                id = -int32(0x40000000u | (sequence.fetch_add(1, std::memory_order_relaxed) & 0x3FFFFFFFu));
            while (menu.GetItem(id));

            // Keep the clickable row short. The confirmation contains the full
            // server estimate, including the selected archived interior.
            menu.AddMenuItem(id, -1, GossipOptionNpc::None, confirm ? text.substr(0, text.find('\n')) : text,
                0, GossipOptionFlags::None, {}, 0, 0,
                false, 0, confirm ? text : std::string(), {}, {}, Sender, action);
        }

        void Display(Player& player, std::shared_ptr<GossipPage> const& page)
        {
            PlayerMenu* talk = player.PlayerTalkClass.get();
            talk->ClearMenus();
            GossipMenu& menu = talk->GetGossipMenu();
            menu.SetMenuId(0);
            menu.PropertyPage = page;
            std::size_t end = std::min(page->Options.size(), page->Offset + PageSize);
            for (std::size_t i = page->Offset; i < end; ++i)
            {
                auto const& [text, action] = page->Options[i];
                // Both label and confirmation use a 12-bit byte length on the wire.
                if (!text.empty() && text.size() < 4096)
                    Add(menu, FirstRow + uint32(i - page->Offset), text, action.starts_with("confirm:"));
            }
            if (page->Offset)
                Add(menu, PreviousPage, "Предыдущая страница");
            if (end < page->Options.size())
                Add(menu, NextPage, "Следующая страница");

            // Prevent the client from automatically selecting a sole payment option.
            Add(menu, ClosePage, "Закрыть");
            talk->SendGossipMenu(DEFAULT_GOSSIP_MESSAGE, page->Source);
        }
    }

    std::string GossipDate(uint64 timestamp)
    {
        std::time_t seconds = std::time_t(timestamp);
        std::tm local{};
        char formatted[32];
        if (!timestamp || !localtime_r(&seconds, &local) || !std::strftime(formatted, sizeof(formatted), "%d.%m.%Y %H:%M:%S", &local))
            return "—";
        return formatted;
    }

    std::string GossipOffer(Unit const& unit)
    {
        if (unit.Contract == 2)
            return "Бесплатно и бессрочно, один раз на Battle.net";
        if (unit.Contract == 1)
            return std::to_string(unit.Price) + " жет. единовременно, бессрочно";
        return std::to_string(unit.Price) + " жет., включено " + std::to_string(unit.Days) + " дн.";
    }

    std::string GossipEstimate(Response const& response)
    {
        // All monetary values come from the same authoritative quote. Never
        // recompute them from a listing that might since have changed.
        Fields const& data = response.Data;
        auto value = [&](char const* key)
        {
            auto it = data.find(key);
            return it == data.end() ? std::string() : it->second;
        };
        auto number = [&](char const* key) { return Trinity::StringTo<uint64>(value(key)).value_or(0); };
        auto date = [&](char const* key) { return GossipDate(number(key)); };
        for (char const* key : { "action", "name", "contract", "amount", "balance", "after", "expires", "now", "interiorId" })
            if (value(key).empty())
                return {};

        std::string const action = value("action");
        std::string const contract = value("contract");
        bool const buy = action == "buy";
        bool const sale = action == "sell";
        bool const renew = action == "renew";
        bool const park = action == "park";
        bool const resume = action == "resume";
        bool const furnished = value("furnished") == "1";
        bool const give = value("give") == "1";
        bool const accept = value("accept") == "1";
        // A missing flag means the original, unfurnished path. Never silently
        // turn an inconsistent offer into an ordinary purchase or release.
        for (char const* key : { "furnished", "give", "accept" })
            if (!value(key).empty() && value(key) != "0" && value(key) != "1")
                return {};
        // A relisted furnished home may have a new contract. Only a direct
        // handover still requires both parties to use a periodic contract.
        if ((give && !sale) || (accept && !buy) || ((give || accept) && (contract != "0" || value("peer").empty())) ||
            (furnished && ((!sale && !buy) || value("placed").empty())) ||
            ((give || accept || furnished) && value("interiorId") != "0"))
            return {};
        if (contract != "0" && contract != "1" && contract != "2")
            return {};
        if (park || resume)
        {
            if (contract == "0" || value("amount") != "0" || value("balance") != value("after") ||
                value("interiorId") != "0" || (park && value("archive") != "1"))
                return {};
        }
        else if ((!sale && !renew && !buy) || (contract != "0" && (sale || renew))
            || (contract == "2" && value("amount") != "0"))
            return {};

        std::string title = value("name") + " — ";
        if (park)
            title += "перенести дом в архив бесплатно";
        else if (resume)
            title += "восстановить дом без повторной оплаты";
        else if (give)
            title += "предложить дом игроку " + value("peer");
        else if (accept)
            title += "купить у " + value("peer") + " за " + value("amount") + " жет.";
        else if (sale)
            title += number("amount") ? "вернуть за " + value("amount") + " жет." : "отказаться без возмещения";
        else if (contract == "2")
            title += "получить бесплатно";
        else
            title += std::string(renew ? "продлить за " : "купить за ") + value("amount") + " жет.";

        if (give || accept || furnished)
            title += furnished ? " (с мебелью)" : " (без мебели)";
        if (give)
        {
            if (value("price").empty())
                return {};
            title += "\nУ игрока будет до 2 минут на подтверждение покупки за " + value("price") + " жет. Оставайтесь у этого входа.";
            title += "\nДо покупки дом останется у вас. При покупке вам вернут " + value("amount") + " жет.";
        }
        title += std::string(give ? "\nБаланс после покупки " : "\nБаланс ") + value("balance") + " → " + value("after") + " жет.";
        if (!accept && number("currentPaidUntil"))
        {
            bool expired = number("currentPaidUntil") <= number("now");
            title += std::string(expired ? "\nСрок истёк " : "\nСейчас оплачено до ") + date("currentPaidUntil") + ".";
            if (expired)
                title += number("priorGraceUntil") > number("now") ? " Льгота до " + date("priorGraceUntil") + "." : " Льгота истекла.";
        }
        if (sale || park)
        {
            for (char const* key : { "keys", "placed", "stored", "archive" })
                if (value(key).empty())
                    return {};
            if (park)
                title += "\nОсвободится профиль дома. Адрес и бессрочный договор останутся за вами.";
            else
                title += give ? "\nПосле покупки владение прекратится." : "\nВладение прекратится.";
            title += "\nГости выйдут. Доступ будет сброшен. Ключей к отзыву — " + value("keys") + ".";
            title += "\nУстановлено " + value("placed") + ", на складе " + value("stored") + ".";
            if (furnished)
            {
                if (value("archive") != "1")
                    return {};
                title += "\nРасстановка и установленные предметы перейдут покупателю, если он примет мебель. "
                    "При отказе они вернутся в ваш архив. Содержимое склада останется у вас.";
                if (!give)
                    title += "\nДо покупки обстановка и склад зарезервированы. Отозвать предложение можно в архиве /nnhouses.";
            }
            else
                title += value("archive") == "1" ? " Обстановка сохранится в вашем архиве." : " Перенос обстановки отключён.";
            if (value("archive") == "1")
                title += "\nПитомцы останутся у вас. После восстановления привяжите их заново.";
        }
        else if (resume)
        {
            title += "\nОтведём один свободный профиль. Восстановится только обстановка этого адреса.";
            title += "\nЗаново выдайте ключи и привяжите питомцев. Бессрочный договор сохранится.";
            if (contract == "2")
                title += " Повторной выдачи стартового дома не будет.";
        }
        else if (contract != "0")
        {
            title += contract == "2" ? "\nОдин раз на учётную запись Battle.net." : "\nРазовая покупка.";
            title += " Бессрочно, без продления и выкупа.";
        }
        else
        {
            if (!number("paidUntil") || !number("days") || !number("maxDays"))
                return {};
            title += "\nСрок " + value("days") + " дн. После оплаты дом ваш до " + date("paidUntil") + ".";
            if (renew && value("aligned") == "1" && number("currentPaidUntil") <= number("now"))
                title += " Продление отсчитывается от предыдущей даты окончания.";
            title += "\nПродление " + value("rent") + " жет. за " + value("days") + " дн. Предел " + value("maxDays") + " дн.";
            title += number("graceDays") ? "\nЛьгота " + value("graceDays") + " дн. до " + date("graceUntil") + "." : "\nБез льготного срока.";
            title += number("refund") ? " Выкуп " + value("refund") + " жет." : " Возврат без возмещения.";
        }
        if (buy && furnished)
            title += "\nВы получите обстановку дома. Установлено предметов — " + value("placed") +
                ". Склад и питомцы останутся у прежнего владельца. Дополнительного стартового комплекта не будет.";
        if (buy && number("interiorId"))
            title += "\nБудет восстановлено содержимое архива № " + value("interiorId") + ". Питомцев нужно привязать заново.";
        return title + "\nПодтвердите до " + date("expires") + " по времени сервера.";
    }

    Creature* GossipNpc(Player& player, ObjectGuid source)
    {
        if (Creature* npc = player.GetNPCIfCanInteractWith(source, UNIT_NPC_FLAG_GOSSIP, UNIT_NPC_FLAG_2_NONE))
            return npc;

        if (!Enabled() || !source.IsCreatureOrVehicle())
            return nullptr;

        Creature* npc = player.GetNPCIfCanInteractWith(source, UNIT_NPC_FLAG_NONE, UNIT_NPC_FLAG_2_NONE);
        if (!npc || !IsEntrance(2, npc->GetSpawnId()) || !player.HaveAtClient(npc) || !player.CanSeeInPhaseContexts(npc))
            return nullptr;

        return npc;
    }

    bool ShowVirtualGreeting(Player& player, Creature& npc)
    {
        if (npc.IsGossip() || !Enabled())
            return false;

        // This spawn had no native gossip. Expose only its own services. Do not
        // start an unrelated AI or Eluna dialogue by granting a template flag.
        player.PlayerTalkClass->GetGossipMenu().SetMenuId(0);
        if (npc.IsQuestGiver())
            player.PrepareQuestMenu(npc.GetGUID());
        AppendEntrance(player, npc);
        player.SendPreparedGossip(&npc);
        return true;
    }

    void AppendEntrance(Player& player, Creature const& npc)
    {
        GossipMenu& menu = player.PlayerTalkClass->GetGossipMenu();
        if (menu.PropertyPage || !npc.GetSpawnId() || !IsEntrance(2, npc.GetSpawnId())
            || menu.GetMenuItemCount() >= GOSSIP_MAX_MENU_ITEMS)
            return;

        auto page = std::make_shared<GossipPage>();
        page->Source = npc.GetGUID();
        menu.PropertyPage = std::move(page);
        if (menu.Empty() && npc.IsVendor() && (!npc.IsGossip() || !player.GetGossipMenuForSource(&npc)))
            Add(menu, ShowVendor, "Покажите ваши товары.");
        Add(menu, ShowProperties, "Помещения");
    }

    void AppendScriptedEntrance(Player& player, ObjectGuid source)
    {
        if (!Enabled() || !player.IsInWorld())
            return;

        if (Creature* npc = ObjectAccessor::GetCreatureOrPetOrVehicle(player, source))
        {
            uint32 menu = player.PlayerTalkClass->GetGossipMenu().GetMenuId();
            if (IsEntrance(2, npc->GetSpawnId()) && (!menu || menu == player.GetGossipMenuForSource(npc)))
                AppendEntrance(player, *npc);
        }
    }

    void Gossip(Player& player, ObjectGuid source, uint64 session, std::vector<std::pair<std::string, std::string>> const& options)
    {
        Endpoint ep;
        if (!Enabled() || !session || !Resolve(player, source, ep) || !IsEntrance(ep.Kind, ep.Spawn))
            return;

        auto page = std::make_shared<GossipPage>();
        page->Source = source;
        page->Session = session;
        page->Options = options;
        Display(player, page);
    }

    bool SelectGossip(Player& player, ObjectGuid source, uint32 menuId, GossipMenuItem const& item, bool hasCode)
    {
        GossipMenu& menu = player.PlayerTalkClass->GetGossipMenu();
        if (item.Sender != Sender || !menu.PropertyPage)
            return false;

        // The native handler already checked the live menu choice and interaction GUID.
        // Consume it before dispatch. The service revalidates the session and quote.
        std::shared_ptr<GossipPage> page = std::move(menu.PropertyPage);
        uint32 action = item.Action;
        bool valid = !hasCode && menuId == menu.GetMenuId() && source == page->Source;
        player.PlayerTalkClass->ClearMenus();
        if (valid && !page->Session && action == ShowVendor && source.IsCreatureOrVehicle())
        {
            // A vendor can still trade if the housing service is unavailable.
            player.PlayerTalkClass->SendCloseGossip();
            player.GetSession()->SendListInventory(source);
            return true;
        }

        Endpoint ep;
        if (!valid || action == ClosePage || !Enabled() || !Resolve(player, source, ep) || !IsEntrance(ep.Kind, ep.Spawn))
        {
            player.PlayerTalkClass->SendCloseGossip();
            return true;
        }

        if (!page->Session)
        {
            player.PlayerTalkClass->SendCloseGossip();
            if (action == ShowProperties && ep.Kind == 2)
                QueueOpen(player.GetGUID(), source);
            return true;
        }

        if (action == PreviousPage && page->Offset >= PageSize)
            page->Offset -= PageSize;
        else if (action == NextPage && page->Offset + PageSize < page->Options.size())
            page->Offset += PageSize;
        else
        {
            player.PlayerTalkClass->SendCloseGossip();
            if (action >= FirstRow && action - FirstRow < PageSize)
            {
                std::size_t row = page->Offset + action - FirstRow;
                if (row < page->Options.size() && !page->Options[row].second.empty())
                    Select(player, page->Session, page->Options[row].second);
            }
            return true;
        }
        Display(player, page);
        return true;
    }

    void RefreshNpc(uint64 spawnId)
    {
        CreatureData const* data = sObjectMgr->GetCreatureData(spawnId);
        if (!data)
            return;

        // WORLD publishes the changed binding. This also covers a custom NPC
        // whose original npcFlags field is zero, including after unbinding.
        sMapMgr->DoForAllMapsWithMapId(data->mapId, [spawnId](Map* map)
        {
            auto spawns = map->GetCreatureBySpawnIdStore().equal_range(spawnId);
            for (auto it = spawns.first; it != spawns.second; ++it)
            {
                Creature* npc = it->second;
                Creature::ValuesUpdateForPlayerWithMaskSender send(npc);
                send.UnitMask.MarkChanged(&UF::UnitData::NpcFlags);
                for (MapReference const& ref : map->GetPlayers())
                    if (Player* viewer = ref.GetSource(); viewer && viewer->HaveAtClient(npc))
                        send(viewer);
            }
        });
    }
}
