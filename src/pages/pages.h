#pragma once

namespace xt::catalog
{
    struct Page;
}

namespace trcm::pages
{
    // Every page, in the order the menu shows them. The kit adds Settings after them.
    void Add();

    // Once the settings are read, long before the game has a window.
    void Loaded();

    void AddPlayer();
    void AddWeapons();
    void AddCareer();
    void AddItems();
    void AddWorld();
    void AddTravel();
    void AddTools();
}
