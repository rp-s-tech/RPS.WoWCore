#include "noble_next_gobblueprint_report.h"
#include "Chat.h"
#include "RoleplayCollectionBlueprintGeometry.h"
#include "RoleplayCollectionBlueprintModels.h"
#include "RoleplayCollectionBlueprintStock.h"
#include "StringFormat.h"
#include <string>

namespace RoleplayCore::NobleNext::DecorBlueprint
{
    namespace
    {
        std::string Colors(RpsWorldDecor::Dyes::Slots const& dyes)
        {
            if (dyes == RpsWorldDecor::Dyes::Slots{})
                return {};
            return Trinity::StringFormat(" [{}/{}/{}]", dyes[0], dyes[1], dyes[2]);
        }

        // These are system chat messages (12-bit text length), not the addon
        // protocol. Pack whole numeric records, up to 16 messages for 128 parts.
        template<class Format>
        void SendRows(ChatHandler* handler, std::size_t count, Format format)
        {
            std::size_t const perLine = (count + 15) / 16;
            std::string line;
            for (std::size_t i = 0; i < count; ++i)
            {
                if (!line.empty())
                    line += "  •  ";
                line += format(i);
                if ((i + 1) % perLine == 0 || i + 1 == count)
                {
                    handler->SendSysMessage(line);
                    line.clear();
                }
            }
        }
    }

    void ReportTree(ChatHandler* handler, std::vector<RpsCollection::Blueprint::Part> const& parts,
        std::vector<RpsWorldDecor::Store::Record> const& source)
    {
        if (parts.empty() || parts.size() > RpsCollection::Blueprint::MaxParts || (!source.empty() && source.size() != parts.size()))
        {
            handler->SendSysMessage("Не удалось сверить состав группы.");
            return;
        }

        handler->PSendSysMessage("Предметов в группе — %u. #1 — корень. #номер ← #опора, entry × масштаб, [цвета по каналам].", uint32(parts.size()));
        SendRows(handler, parts.size(), [&](std::size_t i)
        {
            auto const& part = parts[i];
            std::string row = Trinity::StringFormat("#{}", i + 1);
            if (part.Parent)
                row += Trinity::StringFormat("←#{}", part.Parent);
            row += Trinity::StringFormat(" {}×{}", part.Entry, part.Scale);
            row += Colors(part.Dyes);
            if (!source.empty())
            {
                auto const& member = source[i];
                if (!member.SpawnGuid || member.Revision)
                    row += Trinity::StringFormat(" ID {}", member.Id);
                if (member.SpawnGuid)
                    row += Trinity::StringFormat(" GO {}", member.SpawnGuid);
            }
            return row;
        });
    }

    void ReportCompatibility(ChatHandler* handler, std::size_t count, std::vector<RpsCollection::Blueprint::GoIssue> const& issues)
    {
        handler->PSendSysMessage("Модели декора доступны. Совместимость с GO — %u из %u.",
            uint32(count - issues.size()), uint32(count));
        SendRows(handler, issues.size(), [&](std::size_t i)
        {
            auto const& issue = issues[i];
            return Trinity::StringFormat("#{} (entry {}) — {}{}", issue.Number, issue.Entry,
                issue.MissingPair ? (issue.InvalidScale ? "нет пары GO, " : "нет пары GO") : "",
                issue.InvalidScale ? "масштаб вне 0.1–3" : "");
        });
    }

    void ReportStock(ChatHandler* handler, RpsCollection::BlueprintStock::Plan const& plan, bool service)
    {
        if (plan)
        {
            if (service)
                handler->SendSysMessage("Служебная постановка не расходует личные вещи.");
            else
                handler->PSendSysMessage("На личном складе хватает всех экземпляров с нужной покраской. Предметов — %u.", uint32(plan.Keys.size()));
            return;
        }
        if (plan.Missing.empty() || plan.Missing.size() > RpsCollection::Blueprint::MaxParts)
        {
            handler->SendSysMessage(service ? "Проверьте модели и цвета служебного шаблона."
                : "Не удалось сверить экземпляры на складе. Обновите участок и проверьте снова.");
            return;
        }

        handler->SendSysMessage("Для новой группы не хватает предметов на складе. Указаны entry, [цвета по каналам], в наличии / нужно.");
        SendRows(handler, plan.Missing.size(), [&](std::size_t i)
        {
            auto const& shortage = plan.Missing[i];
            return Trinity::StringFormat("{}{} {}/{}", shortage.Model.Entry, Colors(shortage.Model.Colors),
                shortage.Available, shortage.Required);
        });
    }
}
