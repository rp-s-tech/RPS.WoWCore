#ifndef TRINITY_WHISPER_POLICY_H
#define TRINITY_WHISPER_POLICY_H

#include "Common.h"

enum class WhisperMode : uint8
{
    Open,
    Closed,
    GameMasters
};

namespace WhisperPolicy
{
constexpr bool CanReceive(WhisperMode mode, AccountTypes receiverSecurity, AccountTypes senderSecurity)
{
    if (mode == WhisperMode::Open)
        return true;

    return senderSecurity > SEC_PLAYER &&
        (mode == WhisperMode::GameMasters || senderSecurity >= receiverSecurity);
}

constexpr bool ShouldOpenAfterSending(WhisperMode mode, bool locked)
{
    return mode != WhisperMode::Open && !locked;
}
}

#endif
