#include "WhisperPolicy.h"

#include "catch2/catch_test_macros.hpp"

TEST_CASE("Closed staff whispers accept peers and senior staff only", "[whisper]")
{
    for (AccountTypes recipient : { SEC_MODERATOR, SEC_GAMEMASTER, SEC_ADMINISTRATOR })
    {
        CHECK_FALSE(WhisperPolicy::CanReceive(WhisperMode::Closed, recipient, SEC_PLAYER));
        for (AccountTypes sender : { SEC_MODERATOR, SEC_GAMEMASTER, SEC_ADMINISTRATOR })
            CHECK(WhisperPolicy::CanReceive(WhisperMode::Closed, recipient, sender) == (sender >= recipient));
    }
}

TEST_CASE("GM-only whispers allow a lower staff rank but reject players", "[whisper]")
{
    CHECK_FALSE(WhisperPolicy::CanReceive(WhisperMode::GameMasters, SEC_ADMINISTRATOR, SEC_PLAYER));
    CHECK(WhisperPolicy::CanReceive(WhisperMode::GameMasters, SEC_ADMINISTRATOR, SEC_MODERATOR));
    CHECK(WhisperPolicy::CanReceive(WhisperMode::Open, SEC_ADMINISTRATOR, SEC_PLAYER));
}

TEST_CASE("Sending opens restricted whispers only when unlocked", "[whisper]")
{
    for (WhisperMode mode : { WhisperMode::Closed, WhisperMode::GameMasters })
    {
        CHECK(WhisperPolicy::ShouldOpenAfterSending(mode, false));
        CHECK_FALSE(WhisperPolicy::ShouldOpenAfterSending(mode, true));
    }
    CHECK_FALSE(WhisperPolicy::ShouldOpenAfterSending(WhisperMode::Open, false));
}
