#include "pages/common.h"
#include "pages/pages.h"

#include "xt/core/log.h"

namespace trcm::pages
{
    namespace
    {
        enum Kind
        {
            Supplies,
            Ammo,
            Evidence,
            Other,
        };

        // An entry's key is its place here plus one. Game thread.
        std::vector<std::string> listed;

        std::string RowText(const uint8_t* row, const char* field)
        {
            const auto offset = game::Column("ItemsData", field);
            return offset ? game::TextString(ue::Read<ue::FText>(row, static_cast<size_t>(*offset))) : std::string{};
        }

        int32_t Held(ue::UObject* type)
        {
            return game::Return<int32_t>(game::Manager("Backpack"), "GetItemsOfClassAmount",
                [type](game::Params& params) { return params.Set<ue::UObject*>("Class", type); }).value_or(0);
        }

        void Refill(Browser* browser)
        {
            // Names and classes don't change while the game runs, and reading a text leaves a string behind.
            struct Known
            {
                std::string label, about, className;
                int kind;
            };
            static std::vector<Known> known;
            if (known.empty())
                for (const auto& row : game::TableRows("ItemsData"))
                {
                    if (row.name.starts_with("WP_") || row.name.starts_with("WPE_") || row.name.find("Chip") != std::string::npos)
                        continue;
                    const auto label = RowText(row.data, "DisplayedName");
                    if (label.empty())
                        continue;
                    const int kind = row.name.starts_with("B_Ammo") ? Ammo : row.name.starts_with("B_Crime") ? Evidence
                        : row.name.starts_with("B_OCP") || row.name.starts_with("B_Acc") ? Supplies : Other;
                    known.push_back({label, RowText(row.data, "Description"), row.name, kind});
                }
            std::vector<xt::browse::Entry> entries;
            listed.clear();
            for (const auto& item : known)
            {
                listed.push_back(item.className);
                xt::browse::Entry entry;
                entry.key = listed.size();
                entry.name = item.label;
                entry.about = item.about;
                entry.tags = item.className;
                entry.category = item.kind;
                const auto type = engine::FindClass(item.className + "_C");
                entry.values[0] = type ? static_cast<float>(Held(type)) : 0.0f;
                entries.push_back(std::move(entry));
            }
            browser->Set(std::move(entries));
        }

        xt::browse::Outcome Give(const xt::browse::Entry& entry, int count)
        {
            const auto type = entry.key && entry.key <= listed.size() ? game::ClassNamed(listed[entry.key - 1]) : nullptr;
            const auto backpack = game::Manager("Backpack");
            if (!type || !backpack)
                return {"The game can't load it here", true};
            const auto before = Held(type);
            game::Call(backpack, "AddItemsOfClassToBackpack", [&](game::Params& params) {
                return params.Set<ue::UObject*>("Class", type) && params.Set<int32_t>("Amount", count) && params.Set("bShowHUDInfo", true);
            });
            const auto added = Held(type) - before;
            log::Info("added {} of {} {}", added, count, listed[entry.key - 1]);
            if (added <= 0)
                return {"You can't carry more", true};
            return {std::format("Added {} {}", added, entry.name)};
        }
    }

    void AddItems()
    {
        auto& page = catalog::AddPage("Items", "package");
        auto* browser = catalog::Make<Browser>("items.list.all", "Items", "Everything you can carry");
        browser->categories = {{"Supplies", "package", "cyan"}, {"Ammo", "ammo", "amber"}, {"Evidence", "search", "purple"},
            {"Other", "box", "blue"}};
        browser->columns = {{"Carried", "", {}}};
        browser->primary.label = "Add";
        browser->primary.help = "Puts it in your inventory";
        browser->primary.most = 100;
        browser->primary.run = [browser](const xt::browse::Entry& entry, int count) {
            auto said = Give(entry, count);
            Refill(browser);
            return said;
        };
        browser->wait = NeedsGame();
        catalog::AddBrowser(page, "Inventory", browser);
        ticker::WhileMenuOpen([browser, pace = Pace(1000)]() mutable {
            if (browser->Listed() && game::HasSave() && pace.Due())
                Refill(browser);
        });
    }
}
