#include "pages/common.h"
#include "pages/pages.h"

namespace trcm::pages
{
    namespace
    {
        void SaveNow(const Missing&)
        {
            const auto saves = game::Saves();
            if (!saves || !game::Return<bool>(saves, "CanSave").value_or(false))
                return Alert(L"The game won't save right now");
            if (!game::Call(saves, "MakeQuickSave"))
                return Alert(L"Not in this game version. Check for an update");
            Tell(L"Saved as Quicksave");
        }

        // What the load screen itself calls. Loading through the save manager alone only reads the file.
        void Load(const std::wstring& name)
        {
            const auto mode = game::GameMode();
            const auto size = static_cast<int32_t>(name.size() + 1);
            const ue::FString file{name.c_str(), size, size};
            const auto exists = game::Return<bool>(game::Saves(), "DoesSaveExist", [&](game::Params& params) { return params.Set("Name", file); });
            if (!exists.value_or(false))
                return Alert(L"There's no quicksave yet");
            if (!game::Call(game::Defaults("B_GlobalFunctions_C"), "TryToLoadGame", [&](game::Params& params) {
                    return params.Set("Filename", file) && params.Set<ue::UObject*>("__WorldContext", mode);
                }))
                Alert(L"Not in this game version. Check for an update");
        }

        Slider* FieldOfView()
        {
            auto* row = catalog::Make<Slider>("tools.camera.fov", "Field of View", "Goes past the game's limit of 100", 60.0f, 140.0f, 1.0f,
                80.0f, "\xC2\xB0");
            row->read = []() -> std::optional<float> { return game::Return<float>(game::Settings(), "GetFOV"); };
            row->write = [](float value) {
                game::Call(game::Settings(), "SetFOV", [value](game::Params& params) { return params.Set("Value", value); });
            };
            Lock(*row);
            return row;
        }

        Toggle* HideHud()
        {
            auto* row = catalog::Make<Toggle>("tools.screen.hud", "Hide HUD", "Nothing on screen but the game");
            Lock(*row);
            const auto hidden = std::make_shared<engine::Weak>();
            const auto set = [](ue::UObject* hud, bool on) {
                game::Call(hud, "SetHudPernamentlyHidden", [on](game::Params& params) { return params.Set("bNewHidden", on); });
            };
            const auto find = [] {
                return game::Return<ue::UObject*>(game::Defaults("GlobalFunctionLibrary"), "GetHUD", [](game::Params& params) {
                    return params.Set<ue::UObject*>("WorldContextObject", game::State());
                }).value_or(nullptr);
            };
            row->tick = [hidden, set, find, pace = Pace(500)]() mutable {
                if (!game::HasSave() || !pace.Due())
                    return;
                const auto hud = find();
                if (!hud || hidden->Get() == hud)
                    return;
                set(hud, true);
                *hidden = engine::MakeWeak(hud);
            };
            row->restore = [hidden, set] {
                if (const auto hud = hidden->Get())
                    set(hud, false);
                *hidden = {};
            };
            return row;
        }
    }

    void AddTools()
    {
        auto& page = catalog::AddPage("Tools", "wrench");
        auto& tab = catalog::AddTab(page, "General");
        auto* load = PostButton("tools.save.load", "Load Quicksave", "Back to your last Save Now", &game::HasSave,
            [](const Missing&) { Load(L"Quicksave"); });
        load->confirm = "Anything since that save is lost.";
        catalog::Add(tab, "Saves", {PostButton("tools.save.now", "Save Now", "Saves where you are, any time", &game::HasSave, &SaveNow), load})
            .Look("save", "emerald");
        catalog::Add(tab, "Screen", {FieldOfView(), HideHud()}).Look("monitor", "cyan");
    }
}
