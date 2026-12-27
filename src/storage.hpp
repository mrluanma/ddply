// Tiny persistence for progress, the mute preference, and the in-progress
// game. Native uses SDL_GetPrefPath (AppData / ~/Library / XDG); web uses
// localStorage.
#pragma once

#include <string>

struct Stats {
    int highestLevel = 1;   // furthest unlocked level (1-based)
    int totalFeed = 0;      // lifetime 庄园饲料 grams collected
    int bestScore = 0;
    bool muted = false;
    bool tutorialSeen = false;
};

Stats loadStats();
void saveStats(const Stats& s);

// Serialized in-progress game (opaque blob). loadGame returns "" if none saved.
std::string loadGame();
void saveGame(const std::string& blob);
void clearGame();
