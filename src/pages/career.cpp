#include "pages/common.h"
#include "pages/pages.h"

#include <algorithm>
#include <atomic>

namespace trcm::pages
{
    namespace
    {
        ue::UObject* Progress()
        {
            return game::Manager("PlayerProgressionManager");
        }

        Readout* Number(const char* id, const char* label, const char* className, const char* field, Target target)
        {
            return catalog::Make<Readout>(id, label, "", [=]() -> std::string {
                const auto value = game::Read<int32_t>(target(), className, field);
                return value ? std::format("{} {}", *value, label) : std::string{};
            });
        }

        // A button and the amount it adds, which sits in the button's options.
        Button* Adder(const char* id, const char* label, const char* help, float most, float step, float amount,
            void (*add)(int32_t))
        {
            auto* count = catalog::Make<Slider>(std::string(id) + "amount", "Amount", "How much each press adds", step, most, step,
                amount, "");
            auto* row = JobButton(id, label, help, [count, add] {
                PostJob([count, add] { add(static_cast<int32_t>(count->Value())); });
            });
            row->options.push_back(count);
            row->confirm = "This goes into your save for good.";
            Lock(*row);
            return row;
        }

        void AddPoints(int32_t amount)
        {
            const auto progress = Progress();
            const auto now = game::Read<int32_t>(progress, "PlayerProgressionManager", "FreeSkillPoints");
            if (!now || !game::Call(progress, "SetSkillPoints", [&](game::Params& params) { return params.Set("SkillPoints", *now + amount); }))
                return Alert(L"Couldn't add skill points");
            Tell(std::format(L"{} skill points to spend", *now + amount));
        }

        void AddExperience(int32_t amount)
        {
            const auto progress = Progress();
            if (game::Return<bool>(progress, "IsAtMaxLevel").value_or(false))
                return Alert(L"You're at the highest level");
            if (!game::Call(progress, "AddExpPoints", [&](game::Params& params) {
                    return params.Set("Exp", amount) && params.Set<uint8_t>("ExpType", 0) && params.Set("bIsForced", true);
                }))
                Alert(L"Couldn't add experience");
        }

        void AddMoney(int32_t amount)
        {
            const auto state = game::State();
            if (!game::Call(state, "AddMoney", [&](game::Params& params) { return params.Set("Amount", amount); }))
                return Alert(L"Couldn't add money");
            Tell(std::format(L"You have ${}", game::Read<int32_t>(state, "MyGameState", "Money").value_or(0)));
        }

        // In the order of the skill screen. The game's names for them aren't the ones on screen.
        struct Skill
        {
            const char* label;
            const char* name;
        };
        constexpr Skill Skills[] = {{"Combat", "Weapons"}, {"Armor", "Armor"}, {"Vitality", "Healing"}, {"Engineering", "Technology"},
            {"Focus", "Focus"}, {"Scanning", "Vision"}, {"Deduction", "Deduction"}, {"Psychology", "Speech"}};

        std::optional<int> LevelOf(const Skill& skill)
        {
            const auto abilities = game::Abilities();
            const auto set = abilities ? game::Return<ue::UObject*>(abilities, "GetAttributeSetBase").value_or(nullptr) : nullptr;
            const auto offset = reflect::NestedOffset("AttributeSetBase", {std::string(skill.name) + "Level", "CurrentValue"});
            return set && offset ? std::optional(static_cast<int>(ue::Read<float>(set, static_cast<size_t>(*offset)))) : std::nullopt;
        }

        // A level costs one point, whichever it is.
        int Spent()
        {
            int spent = 0;
            for (const auto& skill : Skills)
                spent += LevelOf(skill).value_or(0);
            return spent;
        }

        bool GivePoints(int amount)
        {
            const auto progress = Progress();
            const auto now = game::Read<int32_t>(progress, "PlayerProgressionManager", "FreeSkillPoints");
            return now && game::Call(progress, "SetSkillPoints",
                [&](game::Params& params) { return params.Set("SkillPoints", std::max(*now + amount, 0)); });
        }

        Button* ResetSkills()
        {
            auto* row = PostButton("career.skills.reset", "Reset Skills", "Hands every spent point back", &game::HasSave,
                [](const Missing& missing) {
                    // The game's own reset keeps the points.
                    const int before = Spent();
                    Run(missing, &game::Cheats, "ResetSkills");
                    const int back = before - Spent();
                    if (back <= 0 || !GivePoints(back))
                        return Alert(L"No points to hand back");
                    Tell(std::format(L"{} points back to spend", back));
                });
            row->confirm = "Every skill goes back to the start and its points are yours to spend again.";
            return row;
        }

        // The engine's shared handle to an effect about to be applied.
        struct Spec
        {
            void* object = nullptr;
            void* count = nullptr;
        };

        // These effects take their level from whoever applies them, under a tag each one names.
        bool ApplyLevel(ue::UObject* effect, float level)
        {
            constexpr size_t Magnitude = 0x40, SetByCallerTag = 0x1D8;
            const auto defaults = effect ? ue::Read<ue::UObject*>(effect, xt::unreal::off::ClassDefaultObject) : nullptr;
            const auto modifiers = game::Read<ue::TArray<uint8_t>>(defaults, "GameplayEffect", "Modifiers");
            const auto abilities = game::Abilities();
            if (!modifiers || !modifiers->Data || modifiers->Num < 1 || !abilities)
                return false;
            const auto tag = ue::Read<ue::FName>(modifiers->Data, Magnitude + SetByCallerTag);
            const auto made = game::Return<Spec>(abilities, "MakeOutgoingSpec",
                [&](game::Params& params) { return params.Set<ue::UObject*>("GameplayEffectClass", effect) && params.Set("Level", 1.0f); });
            if (!made || !made->object)
                return false;
            const auto filled = game::Return<Spec>(game::Defaults("AbilitySystemBlueprintLibrary"), "AssignTagSetByCallerMagnitude",
                [&](game::Params& params) {
                    return params.Set("SpecHandle", *made) && params.Set("DataTag", tag) && params.Set("Magnitude", level);
                });
            return filled && filled->object && game::Call(abilities, "BP_ApplyGameplayEffectSpecToSelf",
                [&](game::Params& params) { return params.Set("SpecHandle", *filled); });
        }

        void SetSkill(const Skill& skill, int level)
        {
            if (!ApplyLevel(engine::FindClass(std::string("GE_Set") + skill.name + "SkillLevel_C"), static_cast<float>(level)))
                return Alert(L"Couldn't set the skill");
            if (LevelOf(skill) != level)
                return Alert(L"The game didn't take it");
            const std::string label = skill.label;
            Tell(std::format(L"{} is level {}", std::wstring(label.begin(), label.end()), level));
        }

        void AddSkillLevels(catalog::Tab& tab)
        {
            std::vector<std::string> labels;
            for (const auto& skill : Skills)
                labels.push_back(skill.label);
            auto* which = catalog::Make<Choice>("career.levels.skill", "Skill", "The one to change", std::move(labels));
            auto* level = catalog::Make<Slider>("career.levels.level", "Level", "Costs no points", 0.0f, 10.0f, 1.0f, 10.0f, "");
            auto* set = JobButton("career.levels.set", "Set Level", "Changes the skill picked above", [which, level] {
                PostJob([at = which->Index(), to = static_cast<int>(level->Value())] { SetSkill(Skills[at], to); });
            });
            set->confirm = "This goes into your save for good.";
            Lock(*set);
            catalog::Add(tab, "Skill Levels", {which, level, set}).Look("skill-tree", "purple");
        }
    }

    void AddCareer()
    {
        auto& page = catalog::AddPage("Career", "star");
        auto& tab = catalog::AddTab(page, "General");
        auto* experience = Adder("career.skills.xp", "Add Experience", "Levels up for skill points", 20000, 500, 1000, &AddExperience);
        // Locks are read while the menu draws, off the game thread.
        static std::atomic<bool> atMost = false;
        ticker::WhileMenuOpen([pace = Pace(500)]() mutable {
            if (pace.Due())
                atMost = Progress() && game::Return<bool>(Progress(), "IsAtMaxLevel").value_or(false);
        });
        experience->block = Also(experience->block, []() -> std::string { return atMost ? "You're at the highest level" : ""; });
        catalog::Add(tab, "Skills",
            {Adder("career.skills.points", "Add Skill Points", "Points to spend in the skill tree", 80, 1, 5, &AddPoints), experience,
                ResetSkills()})
            .Show(Number("career.skills.free", "free", "PlayerProgressionManager", "FreeSkillPoints", &Progress), "star")
            .Look("star", "amber");
        catalog::Add(tab, "Money", {Adder("career.money.add", "Add Money", "For the arms dealer", 10000, 100, 1000, &AddMoney)})
            .Show(Number("career.money.now", "dollars", "MyGameState", "Money", &game::State), "coin")
            .Look("coin", "emerald");
        AddSkillLevels(tab);
    }
}
