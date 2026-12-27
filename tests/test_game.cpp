// Standalone logic checks for the 庄园消消乐 rules engine (no SDL). Build:
//   c++ -std=c++20 tests/test_game.cpp src/game.cpp -I src -o /tmp/tgame && /tmp/tgame
#include <cassert>
#include <cstdio>
#include <cstring>
#include <set>

#include "../src/game.hpp"

static int checks = 0;
#define CHECK(cond)                                                      \
    do {                                                                 \
        ++checks;                                                        \
        if (!(cond)) {                                                   \
            std::printf("FAIL line %d: %s\n", __LINE__, #cond);          \
            return 1;                                                    \
        }                                                                \
    } while (0)

// Pattern board with no 3-in-a-row: rows step by 1, columns step by 2 (mod 6).
static Game patternGame(int numKinds = 6) {
    Game g;
    g.numKinds = numKinds;
    g.movesLeft = g.maxMoves = 30;
    g.rng.seed(0x5eedu);  // an unseeded xoshiro emits zeros forever
    for (int r = 0; r < kRows; ++r)
        for (int c = 0; c < kCols; ++c)
            g.board[r][c] = Tile{(int8_t)((r + 2 * c) % numKinds), Special::None, g.nextTileId++};
    g.goals.push_back({GoalType::Score, 0, 999999, 0});
    return g;
}

static bool boardHasRun(const Game& g) {
    for (int r = 0; r < kRows; ++r)
        for (int c = 0; c < kCols; ++c) {
            if (g.board[r][c].empty() || g.board[r][c].special == Special::Rainbow) continue;
            int8_t k = g.board[r][c].kind;
            if (c + 2 < kCols && g.board[r][c + 1].kind == k && g.board[r][c + 2].kind == k &&
                g.board[r][c + 1].special != Special::Rainbow &&
                g.board[r][c + 2].special != Special::Rainbow)
                return true;
            if (r + 2 < kRows && g.board[r + 1][c].kind == k && g.board[r + 2][c].kind == k &&
                g.board[r + 1][c].special != Special::Rainbow &&
                g.board[r + 2][c].special != Special::Rainbow)
                return true;
        }
    return false;
}

static bool boardsEqual(const Game& a, const Game& b) {
    for (int r = 0; r < kRows; ++r)
        for (int c = 0; c < kCols; ++c)
            if (a.board[r][c].kind != b.board[r][c].kind ||
                a.board[r][c].special != b.board[r][c].special)
                return false;
    return true;
}

static int countIce(const Game& g) {
    int n = 0;
    for (int r = 0; r < kRows; ++r)
        for (int c = 0; c < kCols; ++c) n += g.ice[r][c];
    return n;
}

int main() {
    // --- level startup integrity, all 10 handcrafted levels + endless mode ---
    for (int lv = 1; lv <= 14; ++lv) {
        Game g;
        g.startLevel(lv, 1000u + lv);
        CHECK(g.levelNum == lv);
        CHECK(!boardHasRun(g));
        CHECK(g.findHint().has_value());
        CHECK(!g.goals.empty());
        for (auto& goal : g.goals) CHECK(goal.target > 0 && goal.current == 0);
        // levels with ice patterns have a ClearIce goal matching the layers
        if (lv == 4 || lv == 7 || lv == 10) {
            int layers = countIce(g);
            int target = 0;
            for (auto& goal : g.goals)
                if (goal.type == GoalType::ClearIce) target += goal.target;
            CHECK(target == layers);
        }
        // determinism: same level + seed -> identical board
        Game g2;
        g2.startLevel(lv, 1000u + lv);
        CHECK(boardsEqual(g, g2));
    }

    // --- basic 3-match swap + movesLeft decrement ---
    {
        Game g = patternGame();
        int mv = g.movesLeft;
        // column 0: rows 3 & 5 are set to 3, and (4,1) holds the swap partner
        // 3, so swapping (4,1)<->(4,0) completes exactly a 3-run at (3..5, 0).
        g.board[3][0].kind = 3;
        g.board[5][0].kind = 3;
        g.board[4][1].kind = 3;
        CHECK(g.canSwap(4, 1, 4, 0));
        ClearEvent ev;
        CHECK(g.applySwap(4, 1, 4, 0, ev));
        CHECK(g.movesLeft == mv - 1);
        CHECK(g.combo == 1);
        CHECK(ev.cleared.size() >= 3);
        CHECK(ev.pointsGained > 0);
        CHECK(g.score == ev.pointsGained);
        CHECK(g.board[4][0].empty());  // match cells are emptied
    }

    // --- invalid swaps are rejected ---
    {
        Game g = patternGame();
        CHECK(!g.canSwap(0, 0, 0, 1));      // no match formed
        CHECK(!g.canSwap(0, 0, 1, 1));      // not adjacent
        CHECK(!g.canSwap(0, 0, -1, 0));     // out of bounds
        Game g2 = g;
        ClearEvent ev;
        CHECK(!g2.applySwap(0, 0, 0, 1, ev));
        CHECK(g2.movesLeft == g.movesLeft);  // no move spent
        CHECK(boardsEqual(g, g2));           // board unchanged
    }

    // --- special creation: horizontal 4 -> RowClear ---
    {
        Game g = patternGame();
        g.board[0][0].kind = 0;
        g.board[0][1].kind = 0;
        g.board[0][3].kind = 0;
        g.board[1][2].kind = 0;
        ClearEvent ev;
        CHECK(g.applySwap(1, 2, 0, 2, ev));  // K lands at (0,2) -> run of 4
        CHECK(ev.spawned.size() == 1);
        CHECK(ev.spawned[0].special == Special::RowClear);
        CHECK(g.board[ev.spawned[0].r][ev.spawned[0].c].special == Special::RowClear);
    }

    // --- special creation: vertical 4 -> ColClear ---
    {
        Game g = patternGame();
        // Build a vertical 4 in column 0 via resolveNextMatches.
        for (int r = 0; r < 4; ++r) g.board[r][0].kind = 3;
        g.board[1][1].kind = 0;  // break an accidental horizontal pair
        ClearEvent ev;
        CHECK(g.resolveNextMatches(ev));
        CHECK(ev.spawned.size() == 1);
        CHECK(ev.spawned[0].special == Special::ColClear);
    }

    // --- special creation: 5-in-a-row -> Rainbow ---
    {
        Game g = patternGame();
        for (int c = 0; c < 5; ++c) g.board[1][c].kind = 1;
        ClearEvent ev;
        CHECK(g.resolveNextMatches(ev));
        CHECK(ev.spawned.size() == 1);
        CHECK(ev.spawned[0].special == Special::Rainbow);
        CHECK(g.board[ev.spawned[0].r][ev.spawned[0].c].special == Special::Rainbow);
    }

    // --- special creation: L/T shape -> Bomb ---
    {
        Game g = patternGame();
        // Horizontal run at row 2 (c2..c4) + vertical run at col 3 (r0..r2),
        // sharing (2,3): an L/T group.
        g.board[2][2].kind = 4;
        g.board[2][3].kind = 4;
        g.board[2][4].kind = 4;
        g.board[0][3].kind = 4;
        g.board[1][3].kind = 4;
        ClearEvent ev;
        CHECK(g.resolveNextMatches(ev));
        bool bomb = false;
        for (auto& s : ev.spawned)
            if (s.special == Special::Bomb) bomb = true;
        CHECK(bomb);
    }

    // --- RowClear chain: a striped tile in a match clears the whole row ---
    {
        Game g = patternGame();
        // Vertical 3-run in column 0; the middle tile is a RowClear whose
        // detonation wipes the rest of row 4.
        g.board[3][0].kind = 3;
        g.board[4][0].kind = 3;
        g.board[5][0].kind = 3;
        g.board[4][0].special = Special::RowClear;
        ClearEvent ev;
        CHECK(g.resolveNextMatches(ev));
        bool rowBeam = false;
        for (auto& b : ev.beams)
            if (b.kind == BeamEffect::Kind::Row) rowBeam = true;
        CHECK(rowBeam);
        for (int c = 0; c < kCols; ++c) CHECK(g.board[4][c].empty());
    }

    // --- Bomb chain: 3x3 around the bomb ---
    {
        Game g = patternGame();
        g.board[3][3].kind = 5;
        g.board[3][4].kind = 5;
        g.board[3][5].kind = 5;
        g.board[3][4].special = Special::Bomb;
        ClearEvent ev;
        CHECK(g.resolveNextMatches(ev));
        for (int r = 2; r <= 4; ++r)
            for (int c = 3; c <= 5; ++c) CHECK(g.board[r][c].empty());
    }

    // --- Rainbow + regular tile wipes that color ---
    {
        Game g = patternGame();
        g.board[0][0].special = Special::Rainbow;
        g.board[0][0].kind = 4;  // the orb itself has a display kind
        int8_t target = g.board[0][1].kind;
        int expected = 1;  // the rainbow cell itself
        for (int r = 0; r < kRows; ++r)
            for (int c = 0; c < kCols; ++c)
                if (!(r == 0 && c == 0) && !g.board[r][c].empty() &&
                    g.board[r][c].kind == target)
                    ++expected;
        CHECK(g.canSwap(0, 0, 0, 1));
        ClearEvent ev;
        CHECK(g.applySwap(0, 0, 0, 1, ev));
        CHECK((int)ev.cleared.size() >= expected);  // >= : chains may clear more
        for (int r = 0; r < kRows; ++r)
            for (int c = 0; c < kCols; ++c)
                if (g.board[r][c].kind == target && g.board[r][c].special != Special::Rainbow)
                    CHECK(false);  // every non-rainbow tile of that kind is gone
    }

    // --- Rainbow + Rainbow clears the whole board ---
    {
        Game g = patternGame();
        g.board[0][0].special = Special::Rainbow;
        g.board[0][1].special = Special::Rainbow;
        CHECK(g.canSwap(0, 0, 0, 1));
        ClearEvent ev;
        CHECK(g.applySwap(0, 0, 0, 1, ev));
        CHECK(ev.cleared.size() == kRows * kCols);
        for (int r = 0; r < kRows; ++r)
            for (int c = 0; c < kCols; ++c) CHECK(g.board[r][c].empty());
    }

    // --- RowClear + Bomb clears 3 rows and 3 cols ---
    {
        Game g = patternGame();
        g.board[4][4].special = Special::Bomb;
        g.board[4][3].special = Special::RowClear;
        CHECK(g.canSwap(4, 3, 4, 4));
        ClearEvent ev;
        CHECK(g.applySwap(4, 3, 4, 4, ev));
        for (int r = 3; r <= 5; ++r)
            for (int c = 0; c < kCols; ++c) CHECK(g.board[r][c].empty());
        for (int r = 0; r < kRows; ++r)
            for (int c = 3; c <= 5; ++c) CHECK(g.board[r][c].empty());
        // untouched corner survives
        CHECK(!g.board[0][0].empty());
    }

    // --- ice layers decrement and ClearIce goal tracks each layer ---
    {
        Game g = patternGame();
        g.ice[0][0] = 2;
        g.ice[0][1] = 1;
        g.goals.clear();
        g.goals.push_back({GoalType::ClearIce, 0, 3, 0});
        g.board[0][0].kind = 0;
        g.board[0][1].kind = 0;
        g.board[0][2].kind = 0;
        ClearEvent ev;
        CHECK(g.resolveNextMatches(ev));
        CHECK(g.ice[0][0] == 1);   // thick -> thin
        CHECK(g.ice[0][1] == 0);   // thin -> gone
        int broken = 0;
        for (auto& ct : ev.cleared)
            if (ct.iceBroken) ++broken;
        CHECK(broken == 2);
        CHECK(g.goals[0].current == 2);
    }

    // --- gravity & refill: no empty cells remain, moves are sane ---
    {
        Game g = patternGame();
        g.board[0][0].kind = 0;
        g.board[0][1].kind = 0;
        g.board[0][2].kind = 0;
        ClearEvent ev;
        CHECK(g.resolveNextMatches(ev));
        auto moves = g.applyGravityAndRefill();
        CHECK(!moves.empty());
        for (int r = 0; r < kRows; ++r)
            for (int c = 0; c < kCols; ++c) CHECK(!g.board[r][c].empty());
        for (auto& m : moves) {
            CHECK(m.toR >= 0 && m.toR < kRows && m.col >= 0 && m.col < kCols);
            CHECK(m.toR >= m.fromR);  // tiles only fall downward
            CHECK(g.board[m.toR][m.col].id == m.tile.id);
        }
        int spawned = 0;
        for (auto& m : moves)
            if (m.fromR < 0) ++spawned;
        CHECK(spawned >= 3);  // the cleared 3 were refilled
    }

    // --- cascades increment the combo ---
    {
        Game g = patternGame();
        g.board[0][0].kind = 0;
        g.board[0][1].kind = 0;
        g.board[0][2].kind = 0;
        ClearEvent ev;
        CHECK(g.resolveNextMatches(ev));
        CHECK(ev.combo == 1 && g.combo == 1);
        g.applyGravityAndRefill();
        g.board[7][0].kind = 5;
        g.board[7][1].kind = 5;
        g.board[7][2].kind = 5;
        ClearEvent ev2;
        CHECK(g.resolveNextMatches(ev2));
        CHECK(ev2.combo == 2 && g.combo == 2);
        ClearEvent ev3;
        CHECK(!g.resolveNextMatches(ev3));  // settled -> false, combo resets
        CHECK(g.combo == 0);
    }

    // --- deadlock shuffle: 2x2 blocks of 4 kinds have no valid move ---
    {
        Game g;
        g.numKinds = 6;
        g.movesLeft = g.maxMoves = 10;
        g.rng.seed(0xdecafu);
        const int8_t block[2][2] = {{0, 1}, {2, 3}};
        for (int r = 0; r < kRows; ++r)
            for (int c = 0; c < kCols; ++c)
                g.board[r][c] = Tile{block[(r / 2) % 2][(c / 2) % 2], Special::None,
                                     g.nextTileId++};
        CHECK(!boardHasRun(g));
        CHECK(!g.findHint().has_value());   // verifies the crafted deadlock
        CHECK(g.shuffleIfNoMoves());
        CHECK(!boardHasRun(g));             // shuffled board has no instant match
        CHECK(g.findHint().has_value());    // and offers a move again
    }

    // --- serialization round-trips exactly; malformed input is rejected ---
    {
        Game g;
        g.startLevel(4, 424242);
        ClearEvent ev;
        // Spend a couple of moves so state is nontrivial.
        if (auto hint = g.findHint()) {
            g.applySwap(hint->first.r, hint->first.c, hint->second.r, hint->second.c, ev);
            g.applyGravityAndRefill();
            while (g.resolveNextMatches(ev)) g.applyGravityAndRefill();
        }
        std::string blob = g.serialize();
        Game h;
        CHECK(h.deserialize(blob));
        CHECK(h.levelNum == g.levelNum && h.seed == g.seed);
        CHECK(h.movesLeft == g.movesLeft && h.maxMoves == g.maxMoves);
        CHECK(h.score == g.score && h.combo == g.combo && h.numKinds == g.numKinds);
        CHECK(h.nextTileId == g.nextTileId);
        CHECK(h.goals.size() == g.goals.size());
        for (size_t i = 0; i < g.goals.size(); ++i)
            CHECK(h.goals[i].type == g.goals[i].type && h.goals[i].kind == g.goals[i].kind &&
                  h.goals[i].target == g.goals[i].target && h.goals[i].current == g.goals[i].current);
        CHECK(std::memcmp(h.starThresholds, g.starThresholds, sizeof(g.starThresholds)) == 0);
        for (int r = 0; r < kRows; ++r)
            for (int c = 0; c < kCols; ++c) {
                CHECK(h.board[r][c].kind == g.board[r][c].kind);
                CHECK(h.board[r][c].special == g.board[r][c].special);
                CHECK(h.board[r][c].id == g.board[r][c].id);
                CHECK(h.ice[r][c] == g.ice[r][c]);
            }
        CHECK(h.serialize() == blob);  // serializing the restored game is identical

        // malformed inputs are all rejected, leaving the game untouched
        CHECK(!h.deserialize(""));
        CHECK(!h.deserialize("MM3 2\n"));
        CHECK(!h.deserialize("garbage"));
        CHECK(!h.deserialize(blob + "extra"));
        CHECK(!h.deserialize(blob.substr(0, blob.size() - 20)));  // truncated
        std::string bad = blob;
        size_t pos = bad.find('B');
        bad[pos] = 'X';
        CHECK(!h.deserialize(bad));
    }

    // --- outcome helpers ---
    {
        Game g = patternGame();
        g.goals.clear();
        g.goals.push_back({GoalType::Score, 0, 100, 0});
        CHECK(!g.goalsMet());
        g.score = 250;
        g.goals[0].current = 250;
        CHECK(g.won());
        CHECK(g.starsEarned() >= 1);
        g.starThresholds[0] = 100;
        g.starThresholds[1] = 200;
        g.starThresholds[2] = 300;
        CHECK(g.starsEarned() == 2);
        CHECK(g.feedReward() == 100 + 2 * 40 + g.movesLeft * 10);
        Game g2 = patternGame();
        g2.goals.clear();
        g2.goals.push_back({GoalType::Score, 0, 999999, 0});
        g2.movesLeft = 0;
        CHECK(g2.lost());
    }

    std::printf("OK: %d checks passed\n", checks);
    return 0;
}
