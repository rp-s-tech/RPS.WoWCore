# RPS.WoWCore

Game server for the NobleNext WoW RP project: TrinityCore master + RoleplayCore + Eluna (C++23, CMake). Branch: `develop`. Retail client (not 3.3.5).
This file is self-contained: do not go above this repository folder unless the user asks.

## Build / run
- Needs CMake >= 3.24, VS 2022, MySQL/MariaDB client lib, Boost. Build path must have **no spaces**.
- Defaults match docs: `SCRIPTS=static`, `ELUNA=ON`, `TOOLS=ON`. Use `static` (docs example with `dynamic` is wrong).
- Typical: `cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DELUNA=ON -DTOOLS=ON`, then `cmake --build build --config RelWithDebInfo -- /m`.
- Config: copy `worldserver.conf.dist` -> `worldserver.conf` (`src/server/worldserver/`). Keys: `Eluna.*`, `Roleplay.*`, `RoleplayDatabaseInfo`.
- **Local build/run: `dev/README.md`** (Makefile + `dev/scripts`). Start with `make doctor` (or `dev\doctor.cmd`); first setup `make setup`; run `make run`, stop `make stop`. Runtime dir (exe, .conf, lua_scripts): `build/dev/bin/RelWithDebInfo`. Machine paths: `dev/local.mk` (has DB password, never print). Agent runbook for first setup: `dev/AGENT-SETUP.md`.
- Allen's `sync-and-build.ps1`, `build.sh`, `RuntimeData/` do not exist here.

## Structure
- `src/server/game/RolePlay/` - RP subsystem: custom NPC, phases, visibility, terrain presets.
- `src/server/game/RolePlay/GameObjectSettings*`, `GameObjectNoteText.*` - world settings (`.worldsettings`): author of every placed gameobject, one behaviour per spawn (teleport or note), per-viewer click state of decor. `Policy` and `NoteText` are pure rules, `Mgr` is the cache behind `IGameObjectSettingsStorage`, only `Adapter` touches `Player` / `GameObject`. Unit tests: `tests/game/GameObjectSettings*.cpp`, `GameObjectNoteText.cpp`. Scripts and command: `src/server/scripts/Custom/NobleNext/WorldSettings/`; Lua windows: `NobleNextLua/Modules/WorldSettings/`.
- `src/server/game/RolePlay/GameObjectCollection*` - gameobject collection (`.collection`, prototype): stock of gameobjects per Battle.net account (entry -> quantity), placing them in the world at the ground point of spell 1500021, editing and picking up the selected own spawn. Same layering as world settings: `Policy` pure rules, `Mgr` cache behind `IGameObjectCollectionStorage`, only `Adapter` touches `Player` / `GameObject`. Unit tests: `tests/game/GameObjectCollection*.cpp`. Scripts and commands: `src/server/scripts/Custom/NobleNext/Collection/`; Lua windows: `NobleNextLua/Modules/Collection/`.
- `src/server/game/LuaEngine/` - Eluna engine.
- `src/server/scripts/Custom/` - **our C++ scripts**: `NobleNext/` (GM commands: Army, Battle, Gob*, Master, Pet, Phase, Time, Waypoints, Weather), `Poi/`, `RolePlayFunction/`; loader is `custom_script_loader.cpp`.
- `src/server/scripts/CoreExtended/`, `DarkmoonIsland/` - custom zones and mini-games.
- `sql/custom/<db>/` - incremental SQL (`auth, characters, hotfixes, roleplay, world`), including RoleplayCore files under each database's `Roleplay/` directory. Manual RoleplayCore SQL is in `sql/(MANUAL) RoleplayCore/`.
- `dep/`, `cmake/`, `contrib/` - upstream. Avoid edits unless required.

## Databases
- 5 DBs: auth, characters, world, hotfixes, **roleplay** (custom, `DATABASE_Roleplay = 16`). Local names are `wow_*` (MariaDB 11.8); conf.dist defaults have no prefix - set `wow_*` in your own conf.
- Custom NPC: `entry >= 400000`, outfits `>= 200001` (`Roleplay.CustomNpc.*`). Site-published NPCs need manual `.cnpc reload` in game.

## Gotchas
- GM chat commands (`.weather`, `.poi*`, `.wp*`, `.pet*`, `.gob tele`...) are C++ here; Lua only provides AIO UI/bootstrap.
- A click on any gameobject goes through `GameObjectSettingsAdapter::HandleUse` first (`GameObject::Use`, before Eluna and the AI): a teleport or a note set on the spawn replaces the default action, a script included.
- "Empty" templates (a Generic with all data 0; a Goober without lock, quest, spell and other action fields; no ScriptName / AIName) have their click decided per viewer in `ViewerDependentValues.h`: inert decor, usable when the spawn has a behaviour, highlighted for its author in the mode. Clients are told an empty Generic is a Goober (type 10 in the query packet and in `TypeID`), the server keeps type 5. After changing which templates are empty, bump `world.version.cache_id` once: clients cache templates.
- An Eluna hook bound to the entry of an empty Goober does not make it clickable: a player-placed spawn stays inert until it gets a behaviour. Give such a template a data field (e.g. `gossipID`) or a ScriptName.
- World settings state changes (author, teleport, note) and their Lua methods `Player:WorldSettings*` are for the world thread only: they update the live gameobject on its map.
- Gameobject collection: the script of spell 1500021 runs on a map thread and only queues a request, the world thread places or moves the object; `Player:Collection*` Lua methods are for the world thread only. Spell 1500021 summons the proxy gameobject 1500021 only so that the client draws a model at the cursor: before each aim the server sends the player the proxy template with the model being placed, and the spell script prevents the summon at launch. A spawn listed in `roleplay.gameobject_collection_spawn` returns one unit to its owner whenever it is deleted (`GameObject::DeleteFromDB`), a GM delete included.
- Don't touch Housing (native core Housing, `Housing`-named files) - someone else's work.
- Docs came from another developer's environment: stale file names possible. Code is the source of truth; verify before relying.
- Never import `system_databases` from dumps; never read `bkp-now/`.
- Style: match the surrounding file. Commit here only, don't mix with other repos; no push without confirmation.
