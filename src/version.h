#pragma once
// 3.0: the last version with the text window (commit b71f294, 2026-11-11). 4.0: the weather window (Dear ImGui).
// 5.1: live g meter and EDR bar, windshear odds, °T/°M everywhere, strongest cells and pilot reports on the Map tab, SkunkCrafts Updater, natural storm edges (2026-11-12).
// 5.0: map winds/clouds/time zones and the altitude slider, per-section units, turbulence-conflict lock, OPERA backup (2026-11-12).
#define WX_VERSION "5.1.15"
// The commit this was built from, set by CMake: several test builds of one version can be told apart in the log (2027-01-01).
#ifndef WX_BUILD
#define WX_BUILD "local"
#endif
