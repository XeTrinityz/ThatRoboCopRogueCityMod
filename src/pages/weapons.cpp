#include "pages/common.h"
#include "pages/pages.h"

#include <algorithm>
#include <cstring>
#include <map>

#include "xt/unreal/cvar.h"
#include "xt/core/log.h"

namespace trcm::pages
{
    namespace
    {
        // The game's own player-only switches. Nothing about them is saved.
        Toggle* Switch(const char* id, const char* label, const char* help, const wchar_t* name)
        {
            auto* row = catalog::Make<Toggle>(id, label, help);
            const auto missing = NewMissing();
            Lock(*row, missing);
            const auto set = [name, missing](int32_t value) {
                const auto at = cvar::Int(name);
                if (at)
                    at[0] = at[1] = value;
                else
                    *missing = true;
            };
            row->tick = [set] { set(1); };
            row->restore = [set] { set(0); };
            return row;
        }

        std::optional<int32_t> ConfigOffset(const char* field)
        {
            // Asked for every tick, and looking through the struct isn't cached.
            static std::map<std::string, int32_t> found;
            if (const auto it = found.find(field); it != found.end())
                return it->second;
            const auto offset = reflect::NestedOffset("FPPRifle", {"FPPWeaponConfig", field});
            if (offset)
                found[field] = *offset;
            return offset;
        }

        // The weapon in hand, when it's a gun.
        ue::UObject* Gun()
        {
            const auto weapon = game::Weapon();
            const auto type = weapon ? engine::FindClass("FPPRifle") : nullptr;
            return type && engine::IsA(weapon, type) ? weapon : nullptr;
        }

        // Holds fields of the weapon in hand. A weapon you put away gets its own numbers back when the row goes off.
        template <class T, class Row, class Change>
        void HoldConfig(Row* row, std::vector<const char*> fields, Change change)
        {
            const auto missing = NewMissing();
            Lock(*row, missing);
            const auto before = std::move(row->tick);
            row->tick = [=] {
                if (before)
                    before();
                const auto gun = Gun();
                if (!gun)
                    return;
                for (const auto field : fields)
                    if (const auto offset = ConfigOffset(field))
                        track::Write<T>(row, gun, *offset, static_cast<T>(change(row, track::Original<T>(row, gun, *offset))));
                    else
                        *missing = true;
            };
        }

        Toggle* Off(const char* id, const char* label, const char* help, const char* field)
        {
            auto* row = catalog::Make<Toggle>(id, label, help);
            HoldConfig<bool>(row, {field}, [](Toggle*, bool) { return false; });
            return row;
        }

        ue::UObject* AmmoOf(ue::UObject* gun)
        {
            return game::Read<ue::UObject*>(gun, "Rifle", "AmmoItem").value_or(nullptr);
        }

        // Counts the rounds in the gun too.
        int CarriedAmmo(ue::UObject* gun)
        {
            const auto type = gun ? AmmoOf(gun) : nullptr;
            return type ? game::Return<int32_t>(game::Manager("Backpack"), "GetItemsOfClassAmount",
                [type](game::Params& params) { return params.Set<ue::UObject*>("Class", type); }).value_or(0) : 0;
        }

        // The game's switch covers the ammo you carry, and shots still come out of the magazine.
        Toggle* InfiniteAmmo()
        {
            auto* row = Switch("weapons.ammo.infinite", "Infinite Ammo", "The ammo you carry never runs out", L"InfiniteAmmo");
            auto* full = catalog::Make<Toggle>("weapons.ammo.noreload", "No Reload", "The magazine stays full", true);
            row->options.push_back(full);
            row->tick = [full, before = std::move(row->tick)] {
                before();
                const auto gun = full->On() ? Gun() : nullptr;
                const auto now = reflect::Offset("Rifle", "CurrentAmmoInClip");
                const auto most = gun ? game::Return<int32_t>(gun, "GetAmmoPerClip") : std::nullopt;
                if (!now || !most || ue::Read<int32_t>(gun, static_cast<size_t>(*now)) >= *most)
                    return;
                // More in the gun than you carry shows as ammo below zero.
                const int32_t rounds = std::min(*most, CarriedAmmo(gun));
                if (ue::Read<int32_t>(gun, static_cast<size_t>(*now)) < rounds)
                    std::memcpy(reinterpret_cast<uint8_t*>(gun) + *now, &rounds, sizeof(rounds));
            };
            return row;
        }

        Toggle* NoRecoil()
        {
            auto* row = Off("weapons.handling.recoil", "No Recoil", "The gun stays on target", "bUseRecoil");
            HoldConfig<float>(row, {"ShootingCameraShakeScaleMultiplier", "AimingCameraShakeScaleMultiplier"},
                [](Toggle*, float) { return 0.0f; });
            return row;
        }

        Slider* Percent(const char* id, const char* label, const char* help, const char* field, float most, bool whole)
        {
            auto* row = catalog::Make<Slider>(id, label, help, 25.0f, most, 25.0f, 100.0f, "%");
            if (whole)
                HoldConfig<int32_t>(row, {field}, [](Slider* slider, int32_t original) { return original * slider->Value() / 100.0f; });
            else
                HoldConfig<float>(row, {field}, [](Slider* slider, float original) { return original * slider->Value() / 100.0f; });
            return row;
        }

        // An entry's key is its place here plus one. Game thread.
        struct Weapon
        {
            std::string className, label;
            float damage = 0, rate = 0, clip = 0;
            int kind = 0;
        };
        std::vector<Weapon> weapons;

        int KindOf(const std::string& name)
        {
            const auto is = [&name](std::initializer_list<const char*> parts) {
                return std::ranges::any_of(parts, [&name](const char* part) { return name.find(part) != std::string::npos; });
            };
            if (is({"Beretta", "Sig", "Eagle"}))
                return 0;
            if (is({"Smg", "IntraTec", "Sterling"}))
                return 1;
            if (is({"Mossberg", "Spas", "Shotgun"}))
                return 3;
            if (is({"Barrett", "Rocket", "Cobra", "MM1", "M60", "Launcher", "Mini", "Rail", "Plasma"}))
                return 4;
            return 2;
        }

        // Loading each weapon takes a moment, so one is read per call until they all are.
        void Learn()
        {
            static std::vector<std::string> waiting;
            static bool asked = false;
            if (!asked)
            {
                for (const auto& row : game::TableRows("FPPRifleSettings"))
                    waiting.push_back(row.name);
                asked = !waiting.empty();
                std::ranges::reverse(waiting);
            }
            if (waiting.empty())
                return;
            const auto name = waiting.back();
            waiting.pop_back();
            const auto type = game::ClassNamed(name);
            const auto defaults = type ? ue::Read<ue::UObject*>(type, xt::unreal::off::ClassDefaultObject) : nullptr;
            const auto rifle = engine::FindClass("FPPRifle");
            if (!defaults || !rifle || !engine::IsA(defaults, rifle))
            {
                log::Info("weapon {} isn't in the game", name);
                return;
            }
            // Only enemies fire these, and nothing the player can carry loads them.
            if (!AmmoOf(defaults))
            {
                log::Info("weapon {} takes no ammo", name);
                return;
            }
            weapons.push_back({name, name.substr(3), 0, 0, 0, KindOf(name)});
            auto& weapon = weapons.back();
            for (const auto& row : game::TableRows("FPPRifleSettings"))
            {
                if (row.name != name)
                    continue;
                const auto at = [](const char* field) { return game::Column("FPPRifleSettings", field); };
                if (const auto offset = at("DisplayName"))
                    if (auto text = game::TextString(ue::Read<ue::FText>(row.data, static_cast<size_t>(*offset))); !text.empty())
                        weapon.label = std::move(text);
                if (const auto offset = at("HitDamage"))
                    weapon.damage = static_cast<float>(ue::Read<int32_t>(row.data, static_cast<size_t>(*offset)));
                if (const auto offset = at("RateOfFire"))
                    weapon.rate = static_cast<float>(ue::Read<int32_t>(row.data, static_cast<size_t>(*offset)));
                if (const auto offset = at("AmmoPerClip"))
                    weapon.clip = static_cast<float>(ue::Read<int32_t>(row.data, static_cast<size_t>(*offset)));
            }
        }

        void Refill(Browser* browser)
        {
            std::vector<xt::browse::Entry> entries;
            for (size_t i = 0; i < weapons.size(); ++i)
            {
                const auto& weapon = weapons[i];
                xt::browse::Entry entry;
                entry.key = i + 1;
                entry.name = weapon.label;
                entry.tags = weapon.className;
                entry.category = weapon.kind;
                entry.values = {weapon.damage, weapon.rate, weapon.clip, 0};
                const auto type = engine::FindClass(weapon.className + "_C");
                const auto held = type ? game::Return<int32_t>(game::Manager("Backpack"), "GetItemsOfClassAmount",
                    [type](game::Params& params) { return params.Set<ue::UObject*>("Class", type); }) : std::nullopt;
                entry.state = held.value_or(0) > 0 ? 0 : 1;
                entries.push_back(std::move(entry));
            }
            browser->Set(std::move(entries));
        }

        xt::browse::Outcome Give(const xt::browse::Entry& entry)
        {
            const auto type = entry.key && entry.key <= weapons.size() ? game::ClassNamed(weapons[entry.key - 1].className) : nullptr;
            const auto given = type ? game::Return<ue::UObject*>(game::Defaults("GameplayScriptingFunctionLibrary"),
                "SpawnWeaponAndAddToBackpack", [type](game::Params& params) {
                    return params.Set<ue::UObject*>("WorldContextObject", game::State()) && params.Set<ue::UObject*>("WeaponClass", type) &&
                           params.Set("bAddDefaultAmmo", true);
                }).value_or(nullptr) : nullptr;
            if (!given)
                return {"The game can't load it here", true};
            // Some weapons have no default ammo and would come empty.
            const int magazine = game::Return<int32_t>(given, "GetAmmoPerClip").value_or(0);
            if (const int missing = magazine - CarriedAmmo(given); missing > 0)
                game::Call(game::Manager("Backpack"), "AddItemsOfClassToBackpack", [&](game::Params& params) {
                    return params.Set<ue::UObject*>("Class", AmmoOf(given)) && params.Set<int32_t>("Amount", missing) &&
                           params.Set("bShowHUDInfo", false);
                });
            log::Info("gave {} with {} rounds", engine::Name(type), CarriedAmmo(given));
            return {std::format("{} is yours", entry.name)};
        }

        void AddArmory(catalog::Page& page)
        {
            auto* browser = catalog::Make<Browser>("weapons.list.all", "Armory", "Every weapon in the game");
            browser->categories = {{"Pistols", "pistol", "cyan"}, {"SMGs", "magazine", "blue"}, {"Rifles", "rifle", "amber"},
                {"Shotguns", "ammo", "rose"}, {"Heavy", "flame", "purple"}};
            browser->columns = {{"Damage", "", {}}, {"Fire Rate", " rpm", {}}, {"Magazine", "", {}}};
            browser->states = {"Carried", "Not Carried"};
            browser->primary.label = "Give";
            browser->primary.help = "Takes your second weapon's place";
            browser->primary.run = [browser](const xt::browse::Entry& entry, int) {
                auto said = Give(entry);
                Refill(browser);
                return said;
            };
            browser->lock = [](const xt::browse::Entry& entry) -> std::string { return entry.state == 0 ? "You're carrying it" : ""; };
            browser->wait = NeedsGame();
            catalog::AddBrowser(page, "Armory", browser);
            ticker::WhileMenuOpen([browser, pace = Pace(1000)]() mutable {
                if (!browser->Listed() || !game::HasSave())
                    return;
                const auto known = weapons.size();
                Learn();
                if (pace.Due() || weapons.size() != known)
                    Refill(browser);
            });
        }

        // The perks a board can switch on, in the order of the game's EWeaponUpgrade.
        struct Perk
        {
            uint8_t value;
            const char* key;
            const char* label;
            const char* help;
        };

        Toggle* PerkRow(const Perk& perk)
        {
            auto* row = catalog::Make<Toggle>(std::string("weapons.auto9.") + perk.key, perk.label, perk.help);
            Lock(*row);
            // A perk the player's own board gives is left alone, or switching the row off would take it away.
            struct Fitted
            {
                engine::Weak part;
                bool ours = false;
            };
            const auto fitted = std::make_shared<Fitted>();
            const auto active = [value = perk.value] {
                return game::Return<bool>(game::Defaults("GameplayScriptingFunctionLibrary"), "IsPerkActiveOnEquippedWeapon",
                    [&](game::Params& params) {
                        return params.Set<ue::UObject*>("WeaponOwner", game::Pawn()) && params.Set("Perk", value);
                    }).value_or(false);
            };
            const auto set = [value = perk.value](ue::UObject* part, bool on) {
                game::Call(part, "WeaponUpgrade", [&](game::Params& params) {
                    return params.Set("WeaponUpgrade", value) && params.Set("bPerkActivated", on);
                });
            };
            row->tick = [fitted, set, active] {
                const auto gun = Gun();
                if (!gun || !engine::ClassIs(gun, "WP_BerettaAuto9_C"))
                    return;
                const auto part = game::Read<ue::UObject*>(gun, "Rifle", "WeaponUpgradeComponent").value_or(nullptr);
                if (!part || fitted->part.Get() == part)
                    return;
                fitted->ours = !active();
                if (fitted->ours)
                    set(part, true);
                fitted->part = engine::MakeWeak(part);
            };
            row->restore = [fitted, set] {
                if (const auto part = fitted->ours ? fitted->part.Get() : nullptr)
                    set(part, false);
                *fitted = {};
            };
            return row;
        }

        void AddChip(int type, int boost, int count)
        {
            const auto backpack = game::Manager("Backpack");
            for (int i = 0; i < count; ++i)
                if (!backpack || !game::Call(backpack, "AddPredefinedChip", [&](game::Params& params) {
                        return params.Set("NewConnectionType", static_cast<uint8_t>(type)) && params.Set<int32_t>("BoostValue", boost) &&
                               params.Set<int32_t>("NewRotationOffset", 0) && params.Set<int32_t>("NewChipTier", 0);
                    }))
                    return Alert(L"Couldn't add the chip");
            Tell(std::format(L"{} chip{} in your inventory", count, count == 1 ? L"" : L"s"));
        }

        void AddBoard(const std::string& wanted)
        {
            struct Handle
            {
                ue::UObject* table;
                ue::FName row;
            };
            const auto table = game::Table("WeaponUpgradeBoards");
            const auto fallback = table ? table : [] {
                for (const auto candidate : game::Assets("DataTable"))
                    if (engine::Name(candidate) == "DT_WeaponUpgradeBoards")
                        return candidate;
                return static_cast<ue::UObject*>(nullptr);
            }();
            const auto name = game::MakeName(std::wstring(wanted.begin(), wanted.end()));
            if (!fallback || !name || !game::Call(game::Defaults("GlobalFunctionLibrary"), "AddWeaponUpgradeBoardToPlayer",
                    [&](game::Params& params) {
                        return params.Set<ue::UObject*>("WorldContextObject", game::State()) && params.Set("BoardHandle", Handle{fallback, *name});
                    }))
                return Alert(L"Couldn't add the board");
            Tell(L"The board is in your inventory");
        }

        void AddAuto9(catalog::Page& page)
        {
            auto& tab = catalog::AddTab(page, "Auto-9");
            static constexpr Perk Perks[] = {{4, "feeder", "Auto Feeder", "Never stops to reload"},
                {8, "piercer", "Piercer", "Shots go through cover"},
                {11, "split", "Split Shots", "Bullets split off walls"},
                {3, "pellets", "Pellet Rounds", "Some shots fire like a shotgun"},
                {5, "explosive", "Explosive Rounds", "Some shots blow up"},
                {10, "massive", "Massive Damage", "Every hit does over twice the damage"},
                {9, "gore", "More Gore", "Messier hits"}};
            auto& perks = catalog::Add(tab, "Perks", {});
            for (const auto& perk : Perks)
                perks.rows.push_back(PerkRow(perk));
            perks.Look("zap", "rose");

            auto* shape = catalog::Make<Choice>("weapons.chips.shape", "Shape", "Which sides it connects",
                std::vector<std::string>{"Cross", "T", "Corner", "Straight"});
            auto* boost = catalog::Make<Slider>("weapons.chips.boost", "Boost", "What it adds to each stat", 1.0f, 100.0f, 1.0f, 25.0f, "%");
            auto* count = catalog::Make<Slider>("weapons.chips.count", "How Many", "Made with each press", 1.0f, 20.0f, 1.0f, 1.0f, "");
            auto* chip = JobButton("weapons.chips.add", "Make Chip", "Goes in your inventory", [=] {
                PostJob([=] { AddChip(shape->Index(), static_cast<int>(boost->Value()), static_cast<int>(count->Value())); });
            });
            chip->confirm = "The chips stay in your save.";
            Lock(*chip);
            catalog::Add(tab, "Chips", {shape, boost, count, chip}).Look("skill-tree", "emerald");

            static const std::vector<std::string> Boards = {"Tier2_Tutorial", "Tier3_1", "Tier3_2", "Tier3_3", "Tier4_1", "Tier4_2",
                "Tier4_3", "Tier5_1", "Tier5_2", "Tier5_3", "Tier6", "Tier6_1", "Tier6_2", "Tier6_3"};
            std::vector<std::string> labels;
            for (const auto& board : Boards)
                labels.push_back(board == "Tier2_Tutorial" ? "Tier 2" : board.size() == 5 ? "Tier 6" : board.starts_with("Tier6")
                    ? std::format("New Game Plus {}", board.back()) : std::format("Tier {} No. {}", board[4], board.back()));
            auto* which = catalog::Make<Choice>("weapons.boards.which", "Board", "The later tiers have more slots", labels);
            auto* add = JobButton("weapons.boards.add", "Add Board", "Goes in your inventory", [which] {
                PostJob([at = static_cast<size_t>(which->Index())] { AddBoard(Boards[at]); });
            });
            add->confirm = "The board stays in your save.";
            Lock(*add);
            catalog::Add(tab, "Boards", {which, add}).Look("chart", "blue");
        }
    }

    void AddWeapons()
    {
        auto& page = catalog::AddPage("Weapons", "crosshair");
        auto& tab = catalog::AddTab(page, "General");
        catalog::Add(tab, "Ammo",
            {InfiniteAmmo()})
            .Look("infinity", "amber");
        catalog::Add(tab, "Damage",
            {Switch("weapons.damage.onehit", "One-Hit Kill", "Every hit you land kills", L"OneHitKill"),
                Percent("weapons.damage.scale", "Damage", "How hard your weapon hits", "HitDamage", 1000, true),
                Percent("weapons.damage.rate", "Fire Rate", "How fast your weapon fires", "RateOfFire", 400, true)})
            .Look("flame", "rose");
        catalog::Add(tab, "Handling",
            {NoRecoil(), Off("weapons.handling.spread", "No Spread", "Shots go where you aim", "bUseSpread")})
            .Look("crosshair", "cyan");
        AddAuto9(page);
        AddArmory(page);
    }
}
