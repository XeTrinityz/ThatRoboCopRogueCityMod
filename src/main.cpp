#include <windows.h>

#include "pages/pages.h"
#include "start.h"
#include "xt/entry.h"

XT_MOD({
    .game = "RoboCop Rogue City",
    .version = MOD_VERSION,
    .download = "https://www.nexusmods.com/robocoproguecity/mods/107",
    .pages = &trcm::pages::Add,
    .loaded = &trcm::pages::Loaded,
    .start = &trcm::start::Start,
    .stop = &trcm::start::Stop,
    .ticks = {
        .refresh = &trcm::start::Refresh,
        .stopped = &trcm::start::Stopped,
        .second = &trcm::start::Second,
    },
});
