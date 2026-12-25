#include "game/game.h"

#include <algorithm>
#include <atomic>
#include <format>
#include <map>
#include <string>
#include <unordered_set>
#include <vector>
#include <windows.h>

#include "xt/unreal/engine.h"
#include "xt/unreal/gamethread.h"
#include "trcm.h"
#include "xt/core/log.h"

namespace trcm::game
{
    namespace
    {
        std::atomic<bool> inSave = false;

        // Game thread. A broken name would otherwise log on every tick that runs into it.
        void WarnOnce(std::string text)
        {
            static std::unordered_set<std::string> said;
            if (said.insert(text).second)
                log::Warn("{}", text);
        }

        void NoFunction(const ue::UObject* object, std::string_view function)
        {
            WarnOnce(std::format("{} has no function {}",
                object ? engine::Name(reinterpret_cast<const ue::UObject*>(ue::ClassOf(object))) : "null", function));
        }

        ue::UObject* Follow(ue::UObject* object, std::string_view className, std::string_view property)
        {
            return object ? Read<ue::UObject*>(object, className, property).value_or(nullptr) : nullptr;
        }
    }

    ue::UObject* GameMode()
    {
        return Follow(engine::World(), "World", "AuthorityGameMode");
    }

    ue::UObject* State()
    {
        const auto state = Follow(engine::World(), "World", "GameState");
        const auto type = state ? engine::FindClass("MyGameState") : nullptr;
        return type && engine::IsA(state, type) ? state : nullptr;
    }

    ue::UObject* Instance()
    {
        return Follow(engine::World(), "World", "OwningGameInstance");
    }

    ue::UObject* Controller()
    {
        const auto instance = Instance();
        const auto players = instance ? Read<ue::TArray<ue::UObject*>>(instance, "GameInstance", "LocalPlayers") : std::nullopt;
        if (!players || !players->Data || players->Num < 1)
            return nullptr;
        return Follow(players->Data[0], "LocalPlayer", "PlayerController");
    }

    ue::UObject* Pawn()
    {
        const auto pawn = Follow(Controller(), "Controller", "Pawn");
        const auto type = pawn ? engine::FindClass("FPPCharacter") : nullptr;
        return type && engine::IsA(pawn, type) ? pawn : nullptr;
    }

    ue::UObject* Manager(std::string_view field)
    {
        return Follow(State(), "MyGameState", field);
    }

    ue::UObject* Part(std::string_view field)
    {
        return Follow(Pawn(), "FPPCharacter", field);
    }

    ue::UObject* Movement()
    {
        return Follow(Pawn(), "Character", "CharacterMovement");
    }

    ue::UObject* Weapon()
    {
        const auto hands = Part("WeaponComponent");
        return hands ? Return<ue::UObject*>(hands, "GetCurrentWeapon", {}).value_or(nullptr) : nullptr;
    }

    ue::UObject* Saves()
    {
        const auto mode = GameMode();
        const auto type = mode ? engine::FindClass("MyGameMode") : nullptr;
        return type && engine::IsA(mode, type) ? Follow(mode, "MyGameMode", "SaveManager") : nullptr;
    }

    ue::UObject* Settings()
    {
        const auto type = engine::FindClass("GameUserSettings");
        const auto defaults = type ? Defaults("GameUserSettings") : nullptr;
        return defaults ? Return<ue::UObject*>(defaults, "GetGameUserSettings").value_or(nullptr) : nullptr;
    }

    bool InCutscene()
    {
        const auto pawn = Pawn();
        const auto seen = Return<ue::UObject*>(Controller(), "GetViewTarget").value_or(nullptr);
        return pawn && seen && seen != pawn;
    }

    ue::UObject* Cheats()
    {
        const auto controller = Controller();
        const auto at = reflect::Offset("PlayerController", "CheatManager");
        if (!controller || !at)
            return nullptr;
        if (const auto made = ue::Read<ue::UObject*>(controller, static_cast<size_t>(*at)))
            return made;
        const auto type = Follow(controller, "PlayerController", "CheatClass");
        const auto library = Defaults("GameplayStatics");
        if (!type || !library)
            return nullptr;
        const auto cheats = Return<ue::UObject*>(library, "SpawnObject", [&](Params& params) {
            return params.Set<ue::UObject*>("ObjectClass", type) && params.Set<ue::UObject*>("Outer", controller);
        }).value_or(nullptr);
        // The controller's own field keeps it alive.
        if (cheats)
            std::memcpy(reinterpret_cast<uint8_t*>(controller) + *at, &cheats, sizeof(cheats));
        return cheats;
    }

    ue::UObject* Abilities()
    {
        return Follow(Pawn(), "FPPCharacter", "AbilitySystemComponent");
    }

    ue::UObject* ClassNamed(const std::string& name)
    {
        // The game keeps reading the string while it runs, and no longer.
        const std::wstring wide(name.begin(), name.end());
        const auto size = static_cast<int32_t>(wide.size() + 1);
        const auto defaults = Return<ue::UObject*>(State(), "GetActorFormAlias", [&](Params& params) {
            return params.Set("Alias", ue::FString{wide.c_str(), size, size});
        }).value_or(nullptr);
        return defaults ? reinterpret_cast<ue::UObject*>(ue::ClassOf(defaults)) : nullptr;
    }

    ue::UObject* Table(std::string_view field)
    {
        const auto store = Follow(State(), "MyGameState", "DataTableStore");
        return store ? Follow(store, "B_DataTableStore_C", field) : nullptr;
    }

    std::vector<TableRow> TableRows(std::string_view field)
    {
        struct Element
        {
            ue::FName key;
            const uint8_t* data;
            int32_t hashNext;
            int32_t hashIndex;
        };
        static_assert(sizeof(Element) == 0x18);
        // UDataTable's rows aren't a property. They follow its RowStruct.
        const auto table = Table(field);
        const auto rowStruct = reflect::Offset("DataTable", "RowStruct");
        std::vector<TableRow> rows;
        if (table && rowStruct)
            for (const auto& element : ue::LiveElements<Element>(table, static_cast<size_t>(*rowStruct) + 8))
                rows.push_back({engine::Name(element.key), element.key, element.data});
        return rows;
    }

    std::optional<int32_t> Column(std::string_view table, std::string_view name)
    {
        const auto type = Read<ue::UObject*>(Table(table), "DataTable", "RowStruct").value_or(nullptr);
        return type ? reflect::FieldOffset(type, name) : std::nullopt;
    }

    std::optional<bool> Flag(const ue::UObject* object, std::string_view property)
    {
        for (auto type = object ? reinterpret_cast<const ue::UStruct*>(ue::ClassOf(object)) : nullptr; type; type = ue::SuperOf(type))
            for (auto field = ue::ChildPropertiesOf(type); field; field = ue::NextOf(field))
                if (engine::NameEquals(ue::NameOf(field), property))
                {
                    const auto byte = static_cast<size_t>(ue::OffsetOf(reinterpret_cast<const ue::FProperty*>(field))) +
                                      ue::Read<uint8_t>(field, xt::unreal::off::BoolPropertyByteOffset);
                    return (ue::Read<uint8_t>(object, byte) & ue::Read<uint8_t>(field, xt::unreal::off::BoolPropertyFieldMask)) != 0;
                }
        return std::nullopt;
    }

    std::optional<ue::FVector> Where(ue::UObject* actor)
    {
        return actor ? Return<ue::FVector>(actor, "K2_GetActorLocation") : std::nullopt;
    }

    bool Fighting(ue::UObject* pawn)
    {
        const auto me = Pawn();
        if (!pawn || !me || pawn == me || Flag(pawn, "bHidden").value_or(true))
            return false;
        constexpr uint8_t Hostile = 2;
        const auto attitude = Return<uint8_t>(Defaults("PawnFunctionLibrary"), "GetTeamAttitudeBetweenPawnAndTarget",
            [&](Params& params) { return params.Set<ue::UObject*>("Pawn", pawn) && params.Set<ue::UObject*>("Target", me); });
        if (attitude.value_or(0) != Hostile)
            return false;
        const auto health = ComponentsOf(pawn, "HealthComponent");
        return !health.empty() && Return<bool>(health.front(), "IsAlive").value_or(false);
    }

    void Refresh()
    {
        inSave = Pawn() != nullptr;
    }

    bool HasSave()
    {
        return inSave;
    }

    std::vector<ue::UObject*> Assets(std::string_view className)
    {
        struct Found
        {
            std::vector<engine::Weak> objects;
            ULONGLONG searched = 0;
        };
        static std::map<std::string, Found, std::less<>> known;
        auto it = known.find(className);
        if (it == known.end())
            it = known.emplace(std::string(className), Found{}).first;
        auto& found = it->second;

        std::vector<ue::UObject*> live;
        for (const auto& weak : found.objects)
            if (const auto object = weak.Get())
                live.push_back(object);
        const ULONGLONG now = GetTickCount64();
        if (now - found.searched < (live.empty() ? 1000u : 10000u))
            return live;
        found.searched = now;

        const auto type = engine::FindClass(className);
        live.clear();
        found.objects.clear();
        for (int32_t i = 0, count = engine::ObjectCount(); type && i < count; ++i)
        {
            const auto object = engine::ObjectAt(i);
            if (!object || engine::IsTemplate(object) || !engine::IsA(object, type))
                continue;
            live.push_back(object);
            found.objects.push_back(engine::MakeWeak(object));
        }
        return live;
    }

    ue::UObject* Defaults(std::string_view className)
    {
        const auto type = engine::FindClass(className);
        return type ? ue::Read<ue::UObject*>(type, xt::unreal::off::ClassDefaultObject) : nullptr;
    }

    ue::UObject* Spawn(ue::UObject* context, std::string_view className, const ue::FTransform& transform)
    {
        const auto defaults = Defaults("GameplayStatics");
        const auto type = engine::FindClass(className);
        if (!defaults || !type)
            return nullptr;
        constexpr uint8_t AlwaysSpawn = 1;
        const auto actor = Return<ue::UObject*>(defaults, "BeginDeferredActorSpawnFromClass", [&](Params& params) {
            return params.Set<ue::UObject*>("WorldContextObject", context) && params.Set<ue::UObject*>("ActorClass", type) &&
                   params.Set("SpawnTransform", transform) && params.Set("CollisionHandlingOverride", AlwaysSpawn);
        }).value_or(nullptr);
        if (!actor)
            return nullptr;
        Call(defaults, "FinishSpawningActor", [&](Params& params) {
            return params.Set<ue::UObject*>("Actor", actor) && params.Set("SpawnTransform", transform);
        });
        return actor;
    }

    std::optional<ue::FName> MakeName(std::wstring_view text)
    {
        const auto library = Defaults("KismetStringLibrary");
        if (!library)
            return std::nullopt;
        const std::wstring terminated(text);
        const auto size = static_cast<int32_t>(terminated.size() + 1);
        const ue::FString string{terminated.c_str(), size, size};
        return Return<ue::FName>(library, "Conv_StringToName", [&string](Params& params) { return params.Set("inString", string); });
    }

    std::optional<ue::FText> MakeText(std::wstring_view text)
    {
        const auto library = Defaults("KismetTextLibrary");
        if (!library)
            return std::nullopt;
        const std::wstring terminated(text);
        const auto size = static_cast<int32_t>(terminated.size() + 1);
        const ue::FString string{terminated.c_str(), size, size};
        return Return<ue::FText>(library, "Conv_StringToText", [&string](Params& params) { return params.Set("inString", string); });
    }

    std::string TextString(const ue::FText& text)
    {
        const auto library = Defaults("KismetTextLibrary");
        const auto string = library ? Return<ue::FString>(library, "Conv_TextToString",
                                          [&text](Params& params) { return params.Set("InText", text); })
                                    : std::nullopt;
        if (!string || !string->Data)
            return {};
        int length = 0;
        while (length < string->Num && string->Data[length])
            ++length;
        const int size = WideCharToMultiByte(CP_UTF8, 0, string->Data, length, nullptr, 0, nullptr, nullptr);
        std::string out(static_cast<size_t>(std::max(size, 0)), '\0');
        if (size > 0)
            WideCharToMultiByte(CP_UTF8, 0, string->Data, length, out.data(), size, nullptr, nullptr);
        return out;
    }

    std::vector<ue::UObject*> ComponentsOf(ue::UObject* actor, std::string_view className)
    {
        const auto type = engine::FindClass(className);
        std::vector<ue::UObject*> components;
        Call(
            actor, "K2_GetComponentsByClass", [type](Params& params) { return type && params.Set<ue::UObject*>("ComponentClass", type); },
            [&components](Params& params) { components = params.Array<ue::UObject*>("ReturnValue"); });
        return components;
    }

    Params::Params(ue::UFunction* target)
        // The game reads the parameters buffer even for functions that take none.
        : function(target), buffer(static_cast<size_t>(std::max(ue::Read<int32_t>(target, xt::unreal::off::StructSize), 1)))
    {
    }

    void* Params::Data()
    {
        return buffer.data();
    }

    bool Params::Missing(std::string_view name) const
    {
        WarnOnce(std::format("{} has no parameter {}", engine::Name(reinterpret_cast<const ue::UObject*>(function)), name));
        return false;
    }

    bool Call(ue::UObject* object, std::string_view function, const std::function<bool(Params&)>& fill,
        const std::function<void(Params&)>& after)
    {
        const auto target = engine::FindFunction(object, function);
        if (!target)
        {
            NoFunction(object, function);
            return false;
        }
        Params params(target);
        if (fill && !fill(params))
            return false;
        gamethread::ProcessEvent(object, target, params.Data());
        if (after)
            after(params);
        return true;
    }

    bool Call(ue::UObject* object, std::string_view function)
    {
        return Call(object, function, {}, {});
    }
}
