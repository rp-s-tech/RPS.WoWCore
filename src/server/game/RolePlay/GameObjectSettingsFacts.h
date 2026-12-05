/*
 * Plain facts the gameobject settings logic decides on. GameObjectSettingsAdapter fills
 * them from Player and GameObject, so the policy and the manager never see core objects.
 */

#pragma once

#include "Define.h"
#include "ObjectGuid.h"

namespace GameObjectSettings
{
    // The player who clicked or acts from the settings menu.
    struct ActorFacts
    {
        ObjectGuid::LowType PlayerGuid = 0;
        uint32 BnetAccountId = 0;
        // Game account: stored next to a teleport the actor sets.
        uint32 AccountId = 0;
        // The world settings mode (.worldsettings) is on.
        bool ModeActive = false;
    };

    // The clicked gameobject, or the one picked earlier and now configured from the menu.
    struct SpawnFacts
    {
        // 0 for a temporary gameobject: it has no row in the database.
        ObjectGuid::LowType SpawnId = 0;
        // False when the spawn was deleted after the player picked it.
        bool Exists = true;
        uint32 Entry = 0;
        // GameobjectTypes value.
        uint32 Type = 0;
    };

    // What a click on a spawn does instead of the default action of the gameobject.
    enum class Behavior : uint8
    {
        None,
        Teleport,
        Note
    };

    // What the click rule knows about a spawn. The live gameobject keeps it packed into one
    // word, because the rule runs for every viewer on map threads and must not look anything up.
    struct SpawnClickFacts
    {
        // 0 when the author is unknown.
        uint32 AuthorBnetAccountId = 0;
        bool HasBehavior = false;
        // The gameobject type is in the list the settings mode works on.
        bool Configurable = false;

        constexpr uint64 Pack() const
        {
            return uint64(AuthorBnetAccountId) | (uint64(HasBehavior) << 32) | (uint64(Configurable) << 33);
        }

        static constexpr SpawnClickFacts Unpack(uint64 packed)
        {
            return { uint32(packed), (packed & (uint64(1) << 32)) != 0, (packed & (uint64(1) << 33)) != 0 };
        }

        friend constexpr bool operator==(SpawnClickFacts const&, SpawnClickFacts const&) = default;
    };

    // Where the actor stands: the place a teleport destination is taken from.
    struct PlaceFacts
    {
        uint32 MapId = 0;
        // A dungeon, a raid or any other instanced copy of a map.
        bool Instanced = false;
        // RP phase of the actor on that map, 0 in the common world.
        uint64 RpPhaseId = 0;
        float X = 0.0f;
        float Y = 0.0f;
        float Z = 0.0f;
        float Orientation = 0.0f;
    };
}
