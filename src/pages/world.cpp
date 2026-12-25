#include "pages/common.h"
#include "pages/pages.h"

#include "game/markers.h"
#include "xt/ui/markers.h"

namespace trcm::pages
{
    namespace
    {
        // The slot the game keeps for its lowest-ranked slowdowns, so slow motion and cutscenes still win.
        constexpr uint8_t CustomLow = 6;

        Slider* GameSpeed()
        {
            auto* row = catalog::Make<Slider>("world.time.speed", "Game Speed", "Slows down or speeds up everything", 10.0f, 300.0f, 5.0f,
                100.0f, "%");
            Lock(*row);
            struct Last
            {
                engine::Weak world;
                float speed = 0;
            };
            const auto last = std::make_shared<Last>();
            row->tick = [row, last] {
                const auto state = game::State();
                const float speed = row->Value() / 100.0f;
                if (!state || !game::HasSave() || (last->world.Get() == engine::World() && last->speed == speed))
                    return;
                game::Call(game::Defaults("GlobalFunctionLibrary"), "AddTimeDilation", [&](game::Params& params) {
                    return params.Set<ue::UObject*>("WorldContextObject", state) && params.Set("TimeDilationAction", CustomLow) &&
                           params.Set("NewTimeDilation", speed) && params.Set("bClearTimeDilationAfterDuration", false) &&
                           params.Set("Duration", 0.0f);
                });
                *last = {engine::MakeWeak(engine::World()), speed};
            };
            row->restore = [last] {
                *last = {};
                if (const auto state = game::State())
                    game::Call(game::Defaults("GlobalFunctionLibrary"), "ResetTimeDilation", [&](game::Params& params) {
                        return params.Set<ue::UObject*>("WorldContextObject", state) && params.Set("TimeDilationAction", CustomLow);
                    });
            };
            return row;
        }

        // Every enemy that's awake, looked for twice a second.
        std::vector<ue::UObject*> Enemies()
        {
            static std::vector<engine::Weak> found;
            static ULONGLONG searched = 0;
            if (const ULONGLONG now = GetTickCount64(); now - searched >= 500)
            {
                searched = now;
                found.clear();
                std::vector<ue::UObject*> pawns;
                game::Call(
                    game::Defaults("GameplayStatics"), "GetAllActorsOfClass",
                    [](game::Params& params) {
                        const auto type = engine::FindClass("Pawn");
                        return type && params.Set<ue::UObject*>("WorldContextObject", game::State()) && params.Set<ue::UObject*>("ActorClass", type);
                    },
                    [&pawns](game::Params& params) { pawns = params.Array<ue::UObject*>("OutActors"); });
                for (const auto pawn : pawns)
                    if (game::Fighting(pawn))
                        found.push_back(engine::MakeWeak(pawn));
            }
            std::vector<ue::UObject*> live;
            for (const auto& weak : found)
                if (const auto pawn = weak.Get())
                    live.push_back(pawn);
            return live;
        }

        Slider* EnemySpeed()
        {
            auto* row = catalog::Make<Slider>("world.enemies.speed", "Enemy Speed", "0 freezes them where they stand", 0.0f, 200.0f, 10.0f,
                100.0f, "%");
            Lock(*row);
            row->tick = [row] {
                const auto offset = reflect::Offset("Actor", "CustomTimeDilation");
                if (!offset || !game::HasSave())
                    return;
                // The engine divides by it, so it can't be 0.
                const float speed = std::max(row->Value() / 100.0f, 0.001f);
                for (const auto pawn : Enemies())
                    track::Write<float>(row, pawn, *offset, speed);
            };
            return row;
        }

        Button* KillNearby()
        {
            auto* range = catalog::Make<Slider>("world.enemies.killrange", "Range", "How far it reaches", 10.0f, 200.0f, 10.0f, 50.0f, " m");
            auto* row = JobButton("world.enemies.kill", "Kill Nearby Enemies", "Drops every enemy around you", [range] {
                PostJob([range] {
                    const auto me = game::Where(game::Pawn());
                    int killed = 0;
                    for (const auto pawn : Enemies())
                    {
                        const auto at = game::Where(pawn);
                        const auto health = game::ComponentsOf(pawn, "HealthComponent");
                        if (!me || !at || health.empty() ||
                            std::hypot(at->X - me->X, at->Y - me->Y, at->Z - me->Z) > static_cast<double>(range->Value()) * 100)
                            continue;
                        if (game::Call(health.front(), "ForceDeath"))
                            ++killed;
                    }
                    if (!killed)
                        return Alert(L"No enemies nearby");
                    Tell(std::format(L"{} down", killed));
                });
            });
            row->options.push_back(range);
            Lock(*row);
            return row;
        }

        void AddMarkers(catalog::Page& page)
        {
            auto& tab = catalog::AddTab(page, "Markers");
            const auto kind = [](const std::string& key, const char* label, const char* help, float range) {
                const std::string id = "world.markers." + key;
                markers::Rows rows;
                rows.shown = catalog::Make<Toggle>(id, label, help);
                Lock(*rows.shown);
                rows.range = catalog::Make<Slider>(id + "range", "Range", "How far away they show", 10.0f, 500.0f, 10.0f, range, " m");
                rows.style = xt::markers::ShowRow(id + "style");
                rows.shown->options.push_back(rows.range);
                rows.shown->options.push_back(rows.style);
                return rows;
            };
            auto enemies = kind("enemies", "Enemies", "Everyone who's after you, through walls", 100);
            enemies.health = catalog::Make<Toggle>("world.markers.enemieshealth", "Health", "What each one has left", true);
            enemies.shown->options.push_back(enemies.health);
            const auto people = kind("people", "People", "Anyone with something to say", 100);
            const auto objectives = kind("objectives", "Objectives", "Where your cases want you", 500);
            const auto evidence = kind("evidence", "Evidence", "Drugs, stolen goods and other finds", 100);
            const auto supplies = kind("supplies", "Supplies", "OCP Recovery Charges and ammo", 100);
            const auto weapons = kind("weapons", "Weapons", "Guns lying around", 50);
            const auto containers = kind("containers", "Containers", "Ones with something left inside", 100);
            const auto recharge = kind("recharge", "Recharge Stations", "Where RoboCop can refill health", 100);
            const auto explosives = kind("explosives", "Explosives", "Canisters, tanks and mines", 50);
            const auto exits = kind("exits", "Exits", "Doors to another area", 500);
            catalog::Add(tab, "People", {enemies.shown, people.shown}).Look("users", "rose");
            catalog::Add(tab, "Things to Find", {evidence.shown, supplies.shown, weapons.shown, containers.shown}).Look("search", "emerald");
            catalog::Add(tab, "Places", {objectives.shown, recharge.shown, explosives.shown, exits.shown}).Look("map-pin", "cyan");
            xt::markers::AddRows(tab, "world.look");
            markers::Use({enemies, people, objectives, evidence, supplies, weapons, containers, recharge, explosives, exits});
        }
    }

    void AddWorld()
    {
        auto& page = catalog::AddPage("World", "globe");
        auto& tab = catalog::AddTab(page, "General");
        catalog::Add(tab, "Time", {GameSpeed()}).Look("clock", "blue");
        catalog::Add(tab, "Enemies", {EnemySpeed(), KillNearby()}).Look("skull", "rose");
        AddMarkers(page);
    }
}
