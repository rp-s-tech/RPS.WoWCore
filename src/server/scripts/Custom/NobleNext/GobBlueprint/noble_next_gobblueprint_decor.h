#pragma once

#include <string_view>

class ChatHandler;

namespace RoleplayCore::NobleNext::DecorBlueprint
{
    bool Configured();
    bool Enabled();
    bool Execute(ChatHandler* handler, std::string_view args);
    void Update();
}
