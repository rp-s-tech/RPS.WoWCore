/*
 * NobleNext — gobtele script name kept for old database rows.
 */

#include "ScriptMgr.h"

namespace RoleplayCore::NobleNext
{
    // Teleports used to be bound to template entries through this ScriptName. They run from
    // GameObject::Use now (GameObjectSettingsAdapter::HandleUse), on any gameobject. The name
    // stays registered because gameobject_template rows still carry it and the core reports
    // script names it does not know at startup. Such gameobjects get their default AI.
    class script_noble_next_gobtele : public GameObjectScript
    {
    public:
        script_noble_next_gobtele() : GameObjectScript("script_noble_next_gobtele") { }

        GameObjectAI* GetAI(GameObject* /*go*/) const override { return nullptr; }
    };
}

void AddSC_NobleNextGobTeleScripts()
{
    new RoleplayCore::NobleNext::script_noble_next_gobtele();
}
