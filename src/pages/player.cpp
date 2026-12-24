#include "pages/common.h"
#include "pages/pages.h"

namespace trcm::pages
{
    namespace
    {
        ue::UObject* Health()
        {
            return game::Part("HealthComponent");
        }

        ue::UObject* Slomo()
        {
            const auto pawn = game::Pawn();
            return pawn ? game::Return<ue::UObject*>(pawn, "GetSlomoModeComponent").value_or(nullptr) : nullptr;
        }

        // Holds one number of a part of RoboCop at what `change` makes of the game's own.
        template <class Row, class Change>
        void HoldFloats(Row* row, Target target, const char* className, std::vector<const char*> fields, Change change)
        {
            const auto missing = NewMissing();
            Lock(*row, missing);
            row->tick = [=] {
                const auto object = target();
                if (!object)
                    return;
                for (const auto field : fields)
                    if (const auto offset = reflect::Offset(className, field))
                        track::Write<float>(row, object, *offset, change(row, track::Original<float>(row, object, *offset)));
                    else
                        *missing = true;
            };
        }

        Slider* Percent(const char* id, const char* label, const char* help, float least, float most, Target target,
            const char* className, std::vector<const char*> fields)
        {
            auto* row = catalog::Make<Slider>(id, label, help, least, most, 5.0f, 100.0f, "%");
            HoldFloats(row, target, className, std::move(fields),
                [](Slider* slider, float original) { return original * slider->Value() / 100.0f; });
            return row;
        }

        Button* Heal()
        {
            auto* row = PostButton("player.health.heal", "Heal", "Back to full health", &game::HasSave, [](const Missing&) {
                const auto health = Health();
                const auto most = game::Read<float>(health, "HealthComponent", "MaxHealth");
                if (!most || !game::Call(health, "HealActor", [&](game::Params& params) { return params.Set("Value", *most); }))
                    Alert(L"RoboCop isn't here right now");
            });
            row->read = []() -> std::string {
                const auto now = game::Return<float>(Health(), "GetHealthPercentage");
                return now ? std::format("{:.0f}%", *now <= 1.0f ? *now * 100 : *now) : std::string{};
            };
            return row;
        }

        Toggle* NoCooldowns()
        {
            auto* row = catalog::Make<Toggle>("player.abilities.cooldowns", "No Cooldowns", "Use abilities again right away");
            Lock(*row);
            row->tick = [pace = Pace(100)]() mutable {
                const auto abilities = pace.Due() ? game::Abilities() : nullptr;
                if (!abilities)
                    return;
                for (const char* effect : {"GE_DashCooldown_C", "GE_ShockWaveCooldown_C", "GE_ShieldCooldown_C", "GE_SlomoCooldown_C"})
                    if (const auto type = engine::FindClass(effect))
                        game::Call(abilities, "RemoveActiveGameplayEffectBySourceEffect", [&](game::Params& params) {
                            return params.Set<ue::UObject*>("GameplayEffect", type) && params.Set<int32_t>("StacksToRemove", -1);
                        });
            };
            return row;
        }

        Toggle* EndlessSlomo()
        {
            auto* row = catalog::Make<Toggle>("player.abilities.slomo", "Infinite Slow Motion", "The bar never runs down");
            HoldFloats(row, &Slomo, "SlomoModeComponent", {"ConsumedPercentagePerSecond", "AmountValueToConsumeWhenActivated"},
                [](Toggle*, float) { return 0.0f; });
            return row;
        }

        // The pawn's part that enemies look for.
        ue::UObject* Seen()
        {
            static engine::Weak part, owner;
            const auto pawn = game::Pawn();
            if (!pawn)
                return nullptr;
            if (owner.Get() != pawn || !part.Get())
            {
                const auto parts = game::ComponentsOf(pawn, "GameplayComponent");
                owner = engine::MakeWeak(pawn);
                part = engine::MakeWeak(parts.empty() ? nullptr : parts.front());
            }
            return part.Get();
        }
    }

    void AddPlayer()
    {
        auto& page = catalog::AddPage("Player", "user");
        auto& tab = catalog::AddTab(page, "General");
        catalog::Add(tab, "Survival",
            {FlagToggle("player.health.god", "Invincibility", "Nothing hurts you", &Health, &game::HasSave, "HealthComponent",
                 {"bCanHealthBeDecreased"}, false),
                Percent("player.health.damage", "Damage Taken", "How hard hits land on you", 0, 400, &Health, "FPPHealthComponent",
                    {"DamageMultiplier"}),
                Heal()})
            .Look("shield", "rose");
        catalog::Add(tab, "Abilities", {NoCooldowns(), EndlessSlomo()}).Look("zap", "amber");
        catalog::Add(tab, "Movement",
            {Percent("player.move.walk", "Walk Speed", "How fast RoboCop walks", 50, 400, &game::Movement, "BaseMovementComponent",
                 {"MaxWalkSpeed", "MaxSpeedRunning"}),
                Percent("player.move.sprint", "Sprint Speed", "How fast RoboCop sprints", 50, 400, &game::Movement,
                    "BaseMovementComponent", {"MaxSpeedSprinting"})})
            .Look("footsteps", "cyan");
        catalog::Add(tab, "Stealth",
            {FlagToggle("player.stealth.unseen", "Ignored by Enemies", "Enemies don't notice you", &Seen, &game::HasSave, "GameplayComponent",
                {"bVisibleForAI", "bCanBeTargetForEnemy"}, false)})
            .Look("eye-off", "purple");
    }
}
