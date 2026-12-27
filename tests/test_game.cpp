// ddply 规则引擎冒烟测试——无 SDL 依赖：
//   clang++ -std=c++20 -O2 -Isrc tests/test_game.cpp src/game.cpp -o /tmp/t && /tmp/t
#include "game.hpp"

#include <cstdio>
#include <cstring>
#include <map>

static int failures = 0;
#define CHECK(cond, msg)                          \
    do {                                          \
        if (!(cond)) {                            \
            printf("FAIL: %s (line %d)\n", msg, __LINE__); \
            ++failures;                           \
        }                                         \
    } while (0)

// 每 word 计数恒为偶数（odd-pair 软锁不可能通关）
static void checkParity(Game& g, const char* ctx) {
    std::map<int, int> cnt;
    for (int r = 1; r <= kRows; ++r)
        for (int c = 1; c <= kCols; ++c)
            if (g.board[r][c].word > 0) cnt[g.board[r][c].word]++;
    for (auto& [w, n] : cnt)
        CHECK(n % 2 == 0, ctx);
}

int main() {
    // 1. 开局：5 个代表关卡的配对奇偶性 + 每个图标不超过 4 张
    for (int lv : {1, 2, 5, 30, 88}) {
        Game g;
        g.startLevel(lv);
        checkParity(g, "开局奇偶性");
        std::map<int, int> cnt;
        int total = 0;
        for (int r = 1; r <= kRows; ++r)
            for (int c = 1; c <= kCols; ++c)
                if (g.board[r][c].word > 0 && g.board[r][c].word != kWordRocket) {
                    cnt[g.board[r][c].word]++;
                    total++;
                }
        int mx = 0;
        for (auto& [w, n] : cnt) mx = std::max(mx, n);
        CHECK(mx <= 4, "每图标最多 4 张");
        CHECK(total > 100, "满盘棋子数");
    }

    // 2. 拖动回退不变量：applyDrag 返回 false 后棋盘逐字节还原
    {
        int reverts = 0, applied = 0;
        for (int trial = 0; trial < 20; ++trial) {
            Game g;
            g.startLevel(2 + trial % 5);
            // 满盘无空格不可拖——先消 8 对开空间
            for (int k = 0; k < 8; ++k) {
                Pos pa, pb;
                if (!g.findPair(pa, pb)) break;
                g.eliminate(pa.r, pa.c, pb.r, pb.c, 0);
            }
            Cell snapshot[kRows + 2][kCols + 2];
            for (int r = 1; r <= kRows; ++r)
                for (int c = 1; c <= kCols; ++c) {
                    if (!g.board[r][c].isPiece()) continue;
                    for (auto d : {std::pair{0, 1}, {0, -1}, {1, 0}, {-1, 0}}) {
                        DragInfo di = g.computeDrag(r, c, d.first, d.second);
                        if (di.chain.empty()) continue;
                        for (int st = -di.maxBwd; st <= di.maxFwd; ++st) {
                            if (st == 0) continue;
                            std::memcpy(snapshot, g.board, sizeof(snapshot));
                            Game copy = g;
                            DragInfo di2 = di;
                            bool ok = copy.applyDrag(di2, st, nullptr, nullptr);
                            if (!ok) {
                                // 失败须逐字节还原
                                CHECK(std::memcmp(snapshot, copy.board, sizeof(snapshot)) == 0,
                                      "回退字节还原");
                                ++reverts;
                            } else {
                                ++applied;
                                checkParity(copy, "拖动后奇偶性");
                            }
                        }
                    }
                }
        }
        printf("拖动: %d 成功 %d 回退（均零损坏）\n", applied, reverts);
        CHECK(applied > 0, "至少一次成功拖动");
    }

    // 3. 可解性：开局必存在直接对子或拖动解（500 次重排保证）
    for (int lv : {1, 10, 50}) {
        Game g;
        g.startLevel(lv);
        Pos a, b;
        bool direct = g.findPair(a, b);
        // 开局满盘通常有直接对子；至少其一必须在
        CHECK(direct, "开局存在直接对子");
    }

    // 4. 消除后棋子总数严格减 2
    {
        Game g;
        g.startLevel(1);
        Pos a, b;
        if (g.findPair(a, b)) {
            int before = 0;
            for (int r = 1; r <= kRows; ++r)
                for (int c = 1; c <= kCols; ++c)
                    if (g.board[r][c].word > 0) before++;
            g.eliminate(a.r, a.c, b.r, b.c, 0);
            int after = 0;
            for (int r = 1; r <= kRows; ++r)
                for (int c = 1; c <= kCols; ++c)
                    if (g.board[r][c].word > 0) after++;
            CHECK(after == before - 2, "消除减两张");
            checkParity(g, "消除后奇偶性");
        }
    }

    if (failures == 0)
        printf("ALL PASS\n");
    else
        printf("%d FAILURES\n", failures);
    return failures ? 1 : 0;
}
