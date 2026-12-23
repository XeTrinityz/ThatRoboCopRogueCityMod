#include "game/markers.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <format>
#include <mutex>
#include <numbers>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
#include <windows.h>

#include <imgui.h>

#include "xt/unreal/engine.h"
#include "xt/unreal/reflect.h"
#include "game/game.h"
#include "xt/core/log.h"
#include "xt/features/feature.h"
#include "xt/ui/markers.h"

namespace trcm::markers
{
    namespace
    {
        constexpr const char* Name = "world";
        // The game has hundreds of thousands of objects, so each tick looks through this many.
        constexpr int32_t SearchStep = 4096;
        constexpr ULONGLONG SearchRest = 2000;
        constexpr ULONGLONG DrawStep = 30;
        // A list on screen is waiting for these, so they're looked for faster.
        constexpr int32_t AskedStep = 16384;
        constexpr ULONGLONG AskedFor = 3000;

        struct Type
        {
            const char* className;
            ImU32 colour;
            const char* glyph;
        };
        constexpr std::array<Type, Kinds> Types{{
            {"Pawn", IM_COL32(255, 92, 122, 255), "skull"},
            {"DialogueInteractiveComponent", IM_COL32(110, 231, 150, 255), "user"},
            {"ObjectiveTarget", IM_COL32(255, 255, 255, 255), "flag"},
            {"LootItemActor", IM_COL32(178, 140, 255, 255), "search"},
            {nullptr, IM_COL32(93, 217, 255, 255), "box"},
            {nullptr, IM_COL32(255, 196, 84, 255), "pistol"},
            {"LootInteractiveComponent", IM_COL32(255, 140, 220, 255), "crate"},
            {"BP_DataSpikeUseObject_Base_C", IM_COL32(84, 230, 210, 255), "battery"},
            // The game's explosives share no class of their own, so they go by name.
            {nullptr, IM_COL32(255, 128, 64, 255), "flame"},
            {"BP_FastTravel_Base_C", IM_COL32(120, 160, 255, 255), "log-out"},
        }};

        struct Point
        {
            engine::Weak actor;
            Kind kind;
            ue::FVector at;
            std::string label;
        };

        struct View
        {
            ue::FVector location;
            ue::FRotator rotation;
            float fov = 90;
        };

        std::array<Rows, Kinds> rows{};

        // Game thread. What the last whole search found, and what the one going on has so far.
        std::vector<Point> points;
        std::vector<Point> next;
        std::unordered_map<const void*, int> kindOf;
        int32_t searchAt = 0;
        ULONGLONG searchAgain = 0;
        engine::Weak searchedWorld;
        ULONGLONG drawnAt = 0;
        ULONGLONG askedUntil = 0;

        std::mutex lock;
        engine::Weak camera;
        int32_t povLocation = -1;
        int32_t povRotation = -1;
        int32_t povFov = -1;
        bool shown = false;

        bool Asked()
        {
            return GetTickCount64() < askedUntil;
        }

        float Metres(const ue::FVector& a, const ue::FVector& b)
        {
            const double x = a.X - b.X, y = a.Y - b.Y, z = a.Z - b.Z;
            return static_cast<float>(std::sqrt(x * x + y * y + z * z) / 100);
        }

        const Rows& RowsOf(Kind kind)
        {
            return rows[static_cast<size_t>(kind)];
        }

        ue::UObject* HealthOf(ue::UObject* pawn)
        {
            const auto parts = game::ComponentsOf(pawn, "HealthComponent");
            return parts.empty() ? nullptr : parts.front();
        }

        // The name the game's item table has for a class. Kept, since every read leaves a string behind.
        std::string ItemName(ue::UObject* type)
        {
            static std::unordered_map<std::string, std::string> names;
            if (names.empty())
                if (const auto column = game::Column("ItemsData", "DisplayedName"))
                    for (const auto& row : game::TableRows("ItemsData"))
                        names[row.name + "_C"] = game::TextString(ue::Read<ue::FText>(row.data, static_cast<size_t>(*column)));
            const auto it = names.find(engine::Name(type));
            return it == names.end() || it->second.empty() ? "Item" : it->second;
        }

        std::string TargetName()
        {
            const auto objective = game::Return<ue::UObject*>(game::Manager("ObjectivesManager"), "GetTrackedObjective").value_or(nullptr);
            const auto at = objective ? reflect::NestedOffset("Objective", {"ObjectiveData", "ObjectiveName"}) : std::nullopt;
            if (!at)
                return "Objective";
            static engine::Weak named;
            static std::string name;
            if (named.Get() != objective)
            {
                named = engine::MakeWeak(objective);
                name = game::TextString(ue::Read<ue::FText>(objective, static_cast<size_t>(*at)));
            }
            return name.empty() ? "Objective" : name;
        }

        // The game switches the part on while they have something to say.
        bool Talks(ue::UObject* part)
        {
            return game::Return<bool>(part, "IsActive").value_or(false) && !game::Flag(ue::OuterOf(part), "bHidden").value_or(true);
        }

        // Which kind an object is and what to call it, or nothing when it isn't worth a marker now.
        std::optional<std::pair<Kind, std::string>> Judge(int type, ue::UObject* object)
        {
            switch (static_cast<Kind>(type))
            {
            case Kind::Enemy:
            {
                if (game::Fighting(object))
                {
                    const auto name = engine::Name(reinterpret_cast<const ue::UObject*>(ue::ClassOf(object)));
                    return std::pair{Kind::Enemy, name.find("ED_209") != std::string::npos ? std::string("ED-209") : std::string("Enemy")};
                }
                return std::nullopt;
            }
            case Kind::Person:
            {
                const auto owner = ue::OuterOf(object);
                if (!owner || owner == game::Pawn() || !Talks(object))
                    return std::nullopt;
                const auto friendly = engine::FindClass("FriendlyAICharacter");
                const auto name = friendly && engine::IsA(owner, friendly) ? game::Read<ue::FName>(owner, "FriendlyAICharacter", "NPCName")
                                                                         : std::nullopt;
                const auto text = name ? engine::Name(*name) : std::string{};
                // Most of them go by the class's own name, which says nothing.
                return std::pair{Kind::Person, text.empty() || text == "None" || text.starts_with("Civilian") ? std::string("Wants a Word") : text};
            }
            case Kind::Objective:
                if (!game::Read<bool>(object, "ObjectiveTarget", "bActive").value_or(false))
                    return std::nullopt;
                return std::pair{Kind::Objective, TargetName()};
            case Kind::Evidence:
            {
                const auto item = game::Read<ue::UObject*>(object, "LootItemActor", "ItemClass").value_or(nullptr);
                if (!item || game::Flag(object, "bHidden").value_or(false))
                    return std::nullopt;
                const auto name = engine::Name(item);
                const auto kind = name.starts_with("B_Crime") ? Kind::Evidence : name.starts_with("WP") ? Kind::Weapon : Kind::Loot;
                const auto amount = game::Read<int32_t>(object, "LootItemActor", "Amount").value_or(1);
                return std::pair{kind, amount > 1 ? std::format("{} {}", amount, ItemName(item)) : ItemName(item)};
            }
            case Kind::Container:
            {
                const auto owner = ue::OuterOf(object);
                const auto pawn = engine::FindClass("Pawn");
                if (!owner || !pawn || engine::IsA(owner, pawn) || !game::Return<bool>(object, "HasSomeItems").value_or(false))
                    return std::nullopt;
                return std::pair{Kind::Container, std::string("Container")};
            }
            case Kind::Recharge:
                return std::pair{Kind::Recharge, std::string("Recharge")};
            case Kind::Explosive:
                if (game::Flag(object, "bHidden").value_or(false))
                    return std::nullopt;
                return std::pair{Kind::Explosive, std::string("Explosive")};
            case Kind::Exit:
                return std::pair{Kind::Exit, std::string("Way Out")};
            default:
                return std::nullopt;
            }
        }

        // Containers and people are found by one of their parts, and their marker stands where the actor does.
        ue::UObject* ActorOf(const Point& point, ue::UObject* object)
        {
            return point.kind == Kind::Container || point.kind == Kind::Person ? ue::OuterOf(object) : object;
        }

        // Taken, dead or done since the last search.
        bool Gone(const Point& point, ue::UObject* object)
        {
            switch (point.kind)
            {
            case Kind::Enemy:
            {
                const auto health = HealthOf(object);
                return !health || !game::Return<bool>(health, "IsAlive").value_or(false);
            }
            case Kind::Person:
                return !Talks(object);
            case Kind::Objective:
                return !game::Read<bool>(object, "ObjectiveTarget", "bActive").value_or(false);
            case Kind::Container:
                return !game::Return<bool>(object, "HasSomeItems").value_or(false);
            case Kind::Loot:
            case Kind::Evidence:
            case Kind::Weapon:
                return game::Flag(object, "bHidden").value_or(false);
            default:
                return false;
            }
        }

        void Search()
        {
            const auto world = engine::World();
            if (searchedWorld.Get() != world)
            {
                searchedWorld = engine::MakeWeak(world);
                points.clear();
                next.clear();
                searchAt = 0;
                searchAgain = 0;
            }
            if (searchAt == 0)
            {
                if (GetTickCount64() < searchAgain)
                    return;
                // A class can be unloaded and its memory used by another, so this only lasts one search.
                kindOf.clear();
            }
            std::array<const ue::UObject*, Kinds> classes{};
            for (size_t i = 0; i < Kinds; ++i)
                classes[i] = Types[i].className ? engine::FindClass(Types[i].className) : nullptr;

            const int32_t count = engine::ObjectCount();
            const int32_t end = std::min(count, searchAt + (Asked() ? AskedStep : SearchStep));
            for (; searchAt < end; ++searchAt)
            {
                const auto object = engine::ObjectAt(searchAt);
                if (!object)
                    continue;
                const auto [it, added] = kindOf.try_emplace(ue::ClassOf(object), -1);
                if (added)
                    for (size_t i = 0; i < Kinds; ++i)
                        if (classes[i] && engine::IsA(object, classes[i]))
                            it->second = static_cast<int>(i);
                if (added && it->second < 0 &&
                    engine::Name(reinterpret_cast<const ue::UObject*>(ue::ClassOf(object))).starts_with("BP_Explosive"))
                    it->second = static_cast<int>(Kind::Explosive);
                if (it->second < 0 || engine::IsTemplate(object))
                    continue;
                auto found = Judge(it->second, object);
                if (!found || !(Asked() || RowsOf(found->first).shown->On()))
                    continue;
                Point point{engine::MakeWeak(object), found->first, {}, std::move(found->second)};
                const auto at = game::Where(ActorOf(point, object));
                if (!at)
                    continue;
                point.at = *at;
                next.push_back(std::move(point));
            }
            if (searchAt < count)
                return;

            static size_t logged = 0;
            if (next.size() != logged)
                log::Info("markers found {}", logged = next.size());
            points = std::exchange(next, {});
            searchAt = 0;
            searchAgain = GetTickCount64() + SearchRest;
        }

        void Hide()
        {
            if (!shown)
                return;
            xt::markers::Set(Name, {});
            std::scoped_lock guard(lock);
            shown = false;
            camera = {};
        }

        // Render thread. The camera is read as each frame is drawn, since one from the last tick makes the markers shake.
        bool OnScreen(const float* position, float& x, float& y)
        {
            static int readAt = -1;
            static std::optional<View> view;
            if (const int frame = ImGui::GetFrameCount(); frame != readAt)
            {
                readAt = frame;
                view.reset();
                std::scoped_lock guard(lock);
                if (const auto manager = shown ? camera.Get() : nullptr)
                    view = View{ue::Read<ue::FVector>(manager, static_cast<size_t>(povLocation)),
                        ue::Read<ue::FRotator>(manager, static_cast<size_t>(povRotation)),
                        ue::Read<float>(manager, static_cast<size_t>(povFov))};
            }
            const ImVec2 screen = ImGui::GetIO().DisplaySize;
            if (!view || screen.x < 1 || screen.y < 1)
                return false;

            constexpr double Radians = std::numbers::pi / 180.0;
            const double cp = std::cos(view->rotation.Pitch * Radians), sp = std::sin(view->rotation.Pitch * Radians);
            const double cy = std::cos(view->rotation.Yaw * Radians), sy = std::sin(view->rotation.Yaw * Radians);
            const double cr = std::cos(view->rotation.Roll * Radians), sr = std::sin(view->rotation.Roll * Radians);
            const double dx = position[0] - view->location.X, dy = position[1] - view->location.Y, dz = position[2] - view->location.Z;
            const double depth = dx * cp * cy + dy * cp * sy + dz * sp;
            if (depth < 1)
                return false;
            const double right = dx * (sr * sp * cy - cr * sy) + dy * (sr * sp * sy + cr * cy) - dz * sr * cp;
            const double up = -dx * (cr * sp * cy + sr * sy) + dy * (cy * sr - cr * sp * sy) + dz * cr * cp;
            const double wide = std::tan(view->fov * Radians / 2) * depth;
            x = static_cast<float>(0.5 + right / wide / 2);
            y = static_cast<float>(0.5 - up / wide / 2 * screen.x / screen.y);
            return x >= 0 && x <= 1 && y >= 0 && y <= 1;
        }

        void Show()
        {
            const ULONGLONG now = GetTickCount64();
            if (now - drawnAt < DrawStep)
                return;
            drawnAt = now;
            const auto manager = game::Read<ue::UObject*>(game::Controller(), "PlayerController", "PlayerCameraManager").value_or(nullptr);
            const auto me = manager ? game::Where(game::Pawn()) : std::nullopt;
            const bool paused = game::Return<bool>(game::Defaults("GameplayStatics"), "IsGamePaused", [](game::Params& params) {
                return params.Set<ue::UObject*>("WorldContextObject", game::State());
            }).value_or(false);
            if (!me || paused || game::InCutscene())
                return Hide();
            if (povLocation < 0)
            {
                const auto at = [](std::string_view field) {
                    return reflect::NestedOffset("PlayerCameraManager", {"CameraCachePrivate", "POV", field}).value_or(-1);
                };
                const auto rotation = at("Rotation"), fov = at("FOV"), location = at("Location");
                if (location < 0 || rotation < 0 || fov < 0)
                    return;
                std::scoped_lock guard(lock);
                povRotation = rotation;
                povFov = fov;
                povLocation = location;
            }

            std::vector<xt::markers::Marker> list;
            for (auto& point : points)
            {
                const auto actor = point.actor.Get();
                const auto& row = RowsOf(point.kind);
                if (!actor || !row.shown->On())
                    continue;
                if (Gone(point, actor))
                    continue;
                const bool person = point.kind == Kind::Enemy || point.kind == Kind::Person;
                if (person)
                    point.at = game::Where(ActorOf(point, actor)).value_or(point.at);
                const float metres = Metres(point.at, *me);
                if (row.range && metres > row.range->Value())
                    continue;
                xt::markers::Marker marker;
                marker.position[0] = static_cast<float>(point.at.X);
                marker.position[1] = static_cast<float>(point.at.Y);
                // A person is found by their middle, and a marker there covers them.
                constexpr double OverHead = 110;
                marker.position[2] = static_cast<float>(point.at.Z + (person ? OverHead : 0));
                const auto& type = Types[static_cast<size_t>(point.kind)];
                marker.colour = type.colour;
                marker.glyph = type.glyph;
                if (row.style)
                    marker.show = xt::markers::Picked(*row.style);
                if (point.kind == Kind::Enemy && row.health && row.health->On())
                    marker.bar = game::Return<float>(HealthOf(actor), "GetHealthPercentage").value_or(-1);
                marker.label = point.label;
                marker.distance = metres;
                list.push_back(std::move(marker));
            }
            {
                std::scoped_lock guard(lock);
                camera = engine::MakeWeak(manager);
                shown = true;
            }
            xt::markers::Set(Name, std::move(list));
        }
    }

    void Use(const std::array<Rows, Kinds>& each)
    {
        rows = each;
        xt::markers::SetProjector(&OnScreen);
    }

    void Update()
    {
        bool any = false;
        for (const auto& row : rows)
            any |= row.shown && row.shown->On();
        if ((!any && !Asked()) || !game::HasSave())
            return Hide();
        Search();
        if (any)
            Show();
        else
            Hide();
    }

    std::vector<Place> Places()
    {
        const auto me = game::HasSave() ? game::Where(game::Pawn()) : std::nullopt;
        if (!me)
            return {};
        if (!Asked())
        {
            // The search going on may have left kinds out.
            next.clear();
            searchAt = 0;
            searchAgain = 0;
        }
        askedUntil = GetTickCount64() + AskedFor;
        std::vector<Place> places;
        for (const auto& point : points)
        {
            const auto actor = point.actor.Get();
            if (!actor || Gone(point, actor))
                continue;
            const auto at = point.kind == Kind::Enemy || point.kind == Kind::Person ? game::Where(ActorOf(point, actor)).value_or(point.at) : point.at;
            places.push_back({reinterpret_cast<uint64_t>(actor), point.kind, point.label, at, Metres(at, *me)});
        }
        return places;
    }
}
