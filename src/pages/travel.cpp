#include "pages/pages.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <optional>
#include <vector>

#include "xt/unreal/gamethread.h"
#include "game/markers.h"
#include "pages/common.h"
#include "xt/core/log.h"

namespace trcm::pages
{
    namespace
    {
        // The browser's categories. The kinds come first, in their own order.
        constexpr int SpotCategory = static_cast<int>(markers::Kinds);

        // Game thread. Only good in the world it was marked in, since each area is its own map.
        struct Spot
        {
            engine::Weak world;
            ue::FVector at;
            int number;
        };
        std::vector<Spot> spots;

        // The start of the engine's FHitResult.
        struct Hit
        {
            int32_t face;
            float time;
            float distance;
            int32_t pad;
            ue::FVector location;
            ue::FVector point;
            ue::FVector normal;
            ue::FVector surface;
        };
        static_assert(sizeof(Hit) == 0x70);

        std::optional<Hit> Trace(ue::UObject* pawn, const ue::FVector& from, const ue::FVector& to)
        {
            std::optional<Hit> hit;
            game::Call(
                game::Defaults("KismetSystemLibrary"), "LineTraceSingle",
                [&](game::Params& params) {
                    return params.Set("WorldContextObject", pawn) && params.Set("Start", from) &&
                           params.Set("End", to) && params.Set("bIgnoreSelf", true);
                },
                [&hit](game::Params& params) {
                    if (params.Get<bool>("ReturnValue").value_or(false))
                        hit = params.Get<Hit>("OutHit");
                });
            return hit;
        }

        // How far from a thing to land, in centimetres.
        double Room(markers::Kind kind)
        {
            switch (kind)
            {
            case markers::Kind::Enemy:
            case markers::Kind::Explosive:
                return 800;
            case markers::Kind::Loot:
            case markers::Kind::Evidence:
            case markers::Kind::Weapon:
                return 100;
            default:
                return 200;
            }
        }

        // Level ground around a thing, the side you come from first.
        std::vector<ue::FVector> Landings(ue::UObject* pawn, const markers::Place& place)
        {
            const auto me = game::Return<ue::FVector>(pawn, "K2_GetActorLocation");
            const auto capsule = game::Read<ue::UObject*>(pawn, "Character", "CapsuleComponent").value_or(nullptr);
            const auto half = capsule ? game::Read<float>(capsule, "CapsuleComponent", "CapsuleHalfHeight") : std::nullopt;
            std::vector<ue::FVector> found;
            if (!me || !half)
                return found;
            constexpr double Up = 60, Depth = 660, Level = 0.75;
            // The last stretch is left out, since the thing itself is there.
            constexpr double Near = 0.7;
            std::vector<ue::FVector> behind;
            const double toward = std::atan2(me->Y - place.at.Y, me->X - place.at.X);
            for (const double away : {1.0, 1.5, 2.5})
                for (const int step : {0, 1, -1, 2, -2, 3, -3, 4})
                {
                    const double angle = toward + step * std::numbers::pi / 4, reach = Room(place.kind) * away;
                    const ue::FVector over{place.at.X + std::cos(angle) * reach, place.at.Y + std::sin(angle) * reach, place.at.Z + Up};
                    // A hit right at the start means it began inside a wall or a roof.
                    const auto hit = Trace(pawn, over, {over.X, over.Y, over.Z - Depth});
                    if (!hit || hit->distance < 1 || hit->surface.Z < Level)
                        continue;
                    const ue::FVector stand{hit->point.X, hit->point.Y, hit->point.Z + *half + 5};
                    const ue::FVector close{stand.X + (place.at.X - stand.X) * Near, stand.Y + (place.at.Y - stand.Y) * Near,
                        stand.Z + (place.at.Z - stand.Z) * Near};
                    (Trace(pawn, stand, close) ? behind : found).push_back(stand);
                }
            found.insert(found.end(), behind.begin(), behind.end());
            return found;
        }

        // The mod can run in the middle of the controller's own update, which then writes the old view back. RoboCop's tick
        // comes after it.
        void Face(ue::UObject* pawn, const ue::FRotator& facing)
        {
            static ue::FRotator wanted;
            wanted = facing;
            gamethread::Watch(engine::FindFunction(pawn, "ReceiveTick"), [] {
                gamethread::Watch(nullptr, nullptr);
                game::Call(game::Controller(), "SetControlRotation", [](game::Params& params) { return params.Set("NewRotation", wanted); });
            });
        }

        bool Move(ue::UObject* pawn, const ue::FVector& to, const ue::FRotator& facing)
        {
            const bool moved = game::Return<bool>(pawn, "K2_TeleportTo", [&](game::Params& params) {
                return params.Set("DestLocation", to) && params.Set("DestRotation", facing);
            }).value_or(false);
            if (moved)
                Face(pawn, facing);
            return moved;
        }

        xt::browse::Outcome Go(const xt::browse::Entry& entry)
        {
            const auto pawn = game::Pawn();
            const auto facing = game::Return<ue::FRotator>(pawn, "K2_GetActorRotation");
            if (!facing)
                return {"RoboCop isn't here right now", true};
            if (game::InCutscene())
                return {"Wait until the scene is over", true};
            if (entry.category == SpotCategory)
            {
                const auto spot = std::ranges::find(spots, static_cast<int>(entry.key), &Spot::number);
                if (spot == spots.end() || spot->world.Get() != engine::World())
                    return {"That spot is gone", true};
                return Move(pawn, spot->at, *facing) ? xt::browse::Outcome{} : xt::browse::Outcome{"Something's in the way", true};
            }
            const auto places = markers::Places();
            const auto place = std::ranges::find(places, entry.key, &markers::Place::key);
            if (place == places.end())
                return {"It's gone", true};
            const auto landings = Landings(pawn, *place);
            for (const auto& at : landings)
            {
                auto look = *facing;
                look.Yaw = std::atan2(place->at.Y - at.Y, place->at.X - at.X) * 180 / std::numbers::pi;
                if (!Move(pawn, at, look))
                    continue;
                log::Info("teleported to {}", place->label);
                return {};
            }
            log::Info("couldn't land at {}, {:.0f} m away, {} spots tried", place->label, place->metres, landings.size());
            return {"No safe ground there", true};
        }

        void Refill(Browser* browser)
        {
            std::vector<xt::browse::Entry> entries;
            const auto me = game::Where(game::Pawn());
            for (const auto& place : markers::Places())
            {
                xt::browse::Entry entry;
                entry.key = place.key;
                entry.name = place.label;
                entry.category = static_cast<int>(place.kind);
                entry.values[0] = place.metres;
                entries.push_back(std::move(entry));
            }
            for (const auto& spot : spots)
                if (me && spot.world.Get() == engine::World())
                {
                    xt::browse::Entry entry;
                    entry.key = static_cast<uint64_t>(spot.number);
                    entry.name = std::format("Spot {}", spot.number);
                    entry.category = SpotCategory;
                    entry.values[0] = static_cast<float>(std::hypot(spot.at.X - me->X, spot.at.Y - me->Y, spot.at.Z - me->Z) / 100);
                    entries.push_back(std::move(entry));
                }
            browser->Set(std::move(entries));
        }
    }

    void AddTravel()
    {
        auto& page = catalog::AddPage("Travel", "map-pin");
        auto* browser = catalog::Make<Browser>("travel.places.list", "Teleport", "Everything worth going to");
        browser->categories = {{"Enemies", "skull", "rose"}, {"People", "user", "emerald"}, {"Objectives", "flag", "blue"},
            {"Evidence", "search", "purple"}, {"Supplies", "box", "cyan"}, {"Weapons", "pistol", "amber"},
            {"Containers", "crate", "rose"}, {"Recharge", "battery", "teal"}, {"Explosives", "flame", "amber"},
            {"Ways Out", "log-out", "blue"}, {"My Spots", "map-pin", "teal"}};
        browser->columns = {{"Distance", "", [](float metres) { return Distance(metres); }}};
        browser->primary.label = "Teleport";
        browser->primary.help = "Lands on the ground beside it";
        browser->primary.run = [browser](const xt::browse::Entry& entry, int) {
            const auto said = Go(entry);
            Refill(browser);
            return said;
        };
        browser->secondary.label = "Forget Spot";
        browser->secondary.help = "Takes it off the list";
        browser->secondary.run = [browser](const xt::browse::Entry& entry, int) -> xt::browse::Outcome {
            std::erase_if(spots, [&entry](const Spot& spot) { return static_cast<uint64_t>(spot.number) == entry.key; });
            Refill(browser);
            return {"Forgotten"};
        };
        auto* mark = JobButton("travel.places.mark", "Mark Spot", "Adds where you stand to the list", [browser] {
            PostJob([browser] {
                const auto at = game::Where(game::Pawn());
                if (!at)
                    return Alert(L"RoboCop isn't here right now");
                static int number = 0;
                spots.push_back({engine::MakeWeak(engine::World()), *at, ++number});
                Refill(browser);
                Tell(std::format(L"Marked spot {}", number));
            });
        });
        Lock(*mark);
        browser->extras = {mark};
        browser->wait = NeedsGame();
        catalog::AddBrowser(page, "Teleport", browser);
        browser->runSecond->block = Also(browser->runSecond->block, [browser]() -> std::string {
            const auto entry = browser->SelectedEntry();
            return entry && entry->category != SpotCategory ? "Not one of your spots" : "";
        });
        // Nearest first, until the player picks another order.
        browser->sort->Pick(2);
        ticker::WhileMenuOpen([browser, pace = Pace(500)]() mutable {
            if (browser->Listed() && pace.Due())
                Refill(browser);
        });
    }
}
