#ifndef RPS_WORLD_DECOR_COMMAND_LINKS_H
#define RPS_WORLD_DECOR_COMMAND_LINKS_H

#include "Define.h"
#include "StringFormat.h"
#include <string>
#include <string_view>

namespace RoleplayCore::NobleNext
{
    // The addon handles numeric payloads only. Keep uint64 IDs as decimal text end to end.
    inline std::string DecorActionLink(std::string_view action, std::string_view label, uint64 id, uint64 extra = 0)
    {
        return Trinity::StringFormat("|Haddon:NobleNext:gdecor:{}:{}{}|h[{}]|h", action, id,
            extra ? ":" + std::to_string(extra) : "", label);
    }
}

#endif
