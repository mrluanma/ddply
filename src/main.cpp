// 对对碰乐园 — main loop, input, and animation for the lianliankan-style
// pair-matching gameplay. SDL_callback structured (SDL_AppInit/Event/Iterate).
#define SDL_MAIN_USE_CALLBACKS 1
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "audio.hpp"
#include "game.hpp"
#include "icon_data.h"
#include "render.hpp"
#include "storage.hpp"

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

namespace {

// 屏幕上的动画状态
enum class Phase { Idle, Eliminating, Sliding, Shuffling, Over };
enum class Modal { None, Win, Lose, Tutorial };

struct SlidingPiece {
    int word;
    CellType type;
    float x0, y0, x1, y1;  // 像素坐标
};

struct FloatText {
    std::string str;
    float x, y, t = 0, dur = 1.2f;
    SDL_FColor color;
};

// 棋子点按弹跳/抖动动画（移植原版 scaleIcon/rotateAnim）
struct PieceAnim {
    Pos p;
    float t = 0;
};

// 消除星星粒子：从消除点飞向进度条（原版 starEffectPrefab + xingxing 音效）
struct StarP {
    float x0, y0;   // 出生点
    float tx, ty;   // 目标（进度条）
    float t = 0, dur = 0.65f;
    float cx, cy;   // 贝塞尔控制点（弧线）
    float size = 1.0f;
};

// 暴力搜索能促成消除的拖动（无滑动规则下"死局"的正确定义必须含拖动）。
// 自由函数：App::findProductiveDrag 与录制种子预选仿真共用同一实现，防逻辑分叉
static bool findProductiveDrag(Game& game, Pos& outPiece, int& outDr, int& outDc, int& outSteps) {
    static const int kDirs[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
    for (int r = 1; r <= kRows; ++r)
        for (int c = 1; c <= kCols; ++c) {
            if (!game.board[r][c].isPiece()) continue;
            for (auto& d : kDirs) {
                Game sim = game;
                DragInfo di = sim.computeDrag(r, c, d[0], d[1]);
                if (di.chain.empty()) continue;
                for (int st = -di.maxBwd; st <= di.maxFwd; ++st) {
                    if (st == 0) continue;
                    Game sim2 = sim;
                    DragInfo di2 = di;
                    Pos ea, eb;
                    if (sim2.applyDrag(di2, st, &ea, &eb)) {
                        outPiece = {r, c};
                        outDr = d[0];
                        outDc = d[1];
                        outSteps = st;
                        return true;
                    }
                }
            }
        }
    return false;
}

// autoplay 完整对局仿真（与 tick 里的 autoplay 逻辑严格同构）：
// 直连对贪心一步前瞻 → 无对时首个产出性拖动 → 死局 decay+shuffle，重排耗尽判负。
// 录制种子预选用——石墙布局胜率仅 ~50%（结构性，选着/拖动/重排质量实验均无法
// 提升），预选必胜种子让视频一镜到底自然获胜，不改任何游戏规则
static bool simulateAutoplayWin(int level, uint32_t seed) {
    Game g;
    g.startLevel(level, seed);
    for (int steps = 0; steps < 3000; ++steps) {
        if (g.piecesLeft == 0) return true;
        std::vector<std::pair<Pos, Pos>> pairs;
        g.findAllPairs(pairs);
        bool moved = false;
        if (!pairs.empty()) {
            Pos bestA{}, bestB{};
            int bestScore = -1;
            for (auto& pr : pairs) {
                Game sim = g;
                sim.eliminate(pr.first.r, pr.first.c, pr.second.r, pr.second.c, 0);
                int score = sim.countPairs(24);
                if (score > bestScore) {
                    bestScore = score;
                    bestA = pr.first;
                    bestB = pr.second;
                }
            }
            g.eliminate(bestA.r, bestA.c, bestB.r, bestB.c, 0);
            moved = true;
        } else {
            Pos dp;
            int dr = 0, dc = 0, st = 0;
            if (findProductiveDrag(g, dp, dr, dc, st)) {
                DragInfo di = g.computeDrag(dp.r, dp.c, dr, dc);
                Pos ea, eb;
                if (g.applyDrag(di, st, &ea, &eb)) {
                    g.eliminate(ea.r, ea.c, eb.r, eb.c, 0);
                    moved = true;
                }
            }
        }
        if (!moved) {
            if (g.shuffleCount < g.maxShuffles) {
                g.decayObstacles();
                g.shuffle();
            } else {
                return false;  // 判负——此种子不采用
            }
        }
    }
    return false;  // 超步数按负处理（保守）
}

// 录制种子预选：顺序尝试种子，返回第一个 autoplay 必胜的（上限 40 次——
// 胜率 30% 的关卡 40 次命中率 99.9999%）；极端情况返回 0=随机种子兜底
static uint32_t pickWinnableSeed(int level) {
    for (uint32_t seed = 1; seed <= 40; ++seed)
        if (simulateAutoplayWin(level, seed)) return seed;
    return 0;
}

struct App {
    SDL_Window* window = nullptr;
    SDL_Renderer* sdl = nullptr;
    Renderer rr;
    Audio audio;
    Game game;
    Stats stats;
    Layout layout{};
    SDL_Cursor* curArrow = nullptr;
    SDL_Cursor* curHand = nullptr;

    Phase phase = Phase::Idle;
    Modal modal = Modal::None;

    // 选中态
    Pos selected{-1, -1};
    bool hasSelection = false;

    // 消除动画
    float animT = 0;
    float animDur = 0.45f;
    EliminateResult lastElim{};
    bool hasElim = false;
    // 滑动动画
    std::vector<SlidingPiece> sliding;
    float slideT = 0, slideDur = 0.28f;
    // 洗牌动画
    float shuffleT = 0;
    bool shuffleFired = false;  // 重排在动画中点执行（先缩出后弹入）

    // 提示
    Pos hintA{-1, -1}, hintB{-1, -1};
    float hintTimer = 0;

    // 拖动多候选选择：被抓子可与多个方向的同词子配对时，等玩家点选消哪边
    bool choosing = false;
    Pos choiceA{-1, -1};              // 被拖的棋子（配对固定一端）
    std::vector<Pos> choiceCands;     // 各方向候选配对子

    // 拖动提示：无直接对子时提示一个能促成消除的拖动。
    // 视觉与直接配对一致——红角标高亮抓取子起始位置（用户确认不画箭头）
    Pos dragHintPiece{-1, -1};
    int dragHintDr = 0, dragHintDc = 0, dragHintSteps = 0;

    std::vector<FloatText> texts;

    uint64_t lastTick = 0;
    float pulse = 0;  // 自由运行秒表
    bool dirty = true;
    bool autoplay = false;
    bool noAdvance = false;
    float autoplayTimer = 0;

    // 录屏打板同步（DDPLY_SYNC=1）：t=3s 白闪 + 1kHz 纯音，用于后期对齐音视频
    bool syncMode = false;
    bool syncFired = false;
    float syncFlash = 0;

    // 引擎直出录制（DDPLY_VIDEO=out.mp4）：固定 dt=1/30 步进，每帧回读
    // 像素写入 ffmpeg 管道；音频离线混音（DDPLY_AUDIO_OFFLINE+DDPLY_AUDIO_WAV）
    // 与视频共用游戏时钟——天然逐帧对齐，不受机器负载影响。
    bool renderMode = false;
    std::string videoOut;
    FILE* videoPipe = nullptr;
    long frameCount = 0;
    long winFrame = -1;
    long endFrame = -1;
    int endLevel = 0;  // DDPLY_ENDLEVEL：录到这一关过关为止（0=单关模式）

    // 拖动状态：按压→超阈值锁轴→整块拖动→松手吸附
    bool pressOnPiece = false;
    Pos pressCell{};
    float pressX = 0, pressY = 0;
    bool dragging = false;
    DragInfo dragInfo;
    float dragDelta = 0;  // 沿轴像素位移（含方向，已钳制）

    // 星星/连击
    int bestCombo = 0;

    // 棋子动画与粒子
    std::vector<PieceAnim> pops;    // 点按弹跳（0.1s）
    std::vector<PieceAnim> shakes;  // 摇头（0.16s）
    std::vector<StarP> stars;
    float barPulse = 0;          // 进度条脉冲（星星到达）
    uint64_t levelStartMs = 0;   // 入场级联动画起点
    // 双击检测（原版：500ms 内双击同子 → 所有同词棋子抖动提示）
    Pos lastTapCell{-1, -1};
    uint64_t lastTapMs = 0;
    // 拖动回退动画
    bool reverting = false;
    float revertT = 0;
    float revertFrom = 0;
    float revertTo = 0;    // 回退目标偏移：失败=0（弹回原位），成功=steps*pitch（滑向吸附位）
    int settleSteps = 0;   // 成功吸附的整格步数（数据已在终点，视觉从 dragDelta 滑过去）

    bool inRect(float x, float y, SDL_FRect rc) const {
        return x >= rc.x && x < rc.x + rc.w && y >= rc.y && y < rc.y + rc.h;
    }

    // 屏幕坐标 → 棋盘格（含边框坐标系 1..kRows, 1..kCols）；不在棋盘返回 false
    bool cellAt(float x, float y, int& r, int& c) const {
        const Layout& L = layout;
        float relX = x - L.boardRect.x, relY = y - L.boardRect.y;
        float pitch = L.cellSize + L.cellGap;
        int cc = (int)(relX / pitch), rr2 = (int)(relY / pitch);
        // 校验落在格子内而不是缝隙
        float fx = relX - cc * pitch, fy = relY - rr2 * pitch;
        if (cc < 0 || cc >= kCols || rr2 < 0 || rr2 >= kRows) return false;
        if (fx > L.cellSize || fy > L.cellSize) return false;
        r = rr2 + 1;
        c = cc + 1;
        return true;
    }

    SDL_FRect cellRectScreen(int r, int c) const {
        // r,c 为含边框坐标（1..kRows, 1..kCols）
        const Layout& L = layout;
        return SDL_FRect{L.boardRect.x + (c - 1) * (L.cellSize + L.cellGap),
                         L.boardRect.y + (r - 1) * (L.cellSize + L.cellGap), L.cellSize,
                         L.cellSize};
    }
    SDL_FPoint cellCenter(int r, int c) const {
        SDL_FRect rc = cellRectScreen(r, c);
        return {rc.x + rc.w / 2, rc.y + rc.h / 2};
    }

    void addText(float x, float y, const char* str, SDL_FColor color, float dur = 1.2f) {
        texts.push_back({str, x, y, 0, dur, color});
    }

    void startLevel(int n) {
        game.startLevel(n);
        phase = Phase::Idle;
        modal = Modal::None;
        hasSelection = false;
        hintTimer = 0;
        sliding.clear();
        texts.clear();
        stars.clear();
        pops.clear();
        shakes.clear();
        reverting = false;
        choosing = false;
        choiceCands.clear();
        levelStartMs = SDL_GetTicks();
        dirty = true;
    }

    void syncWindow() {
        // 逻辑坐标 = 点数（像素/缩放比），STRETCH 让 SDL 统一放大到像素空间。
        // 之前用 DISABLED 导致 Retina 上内容只占左上角 1/4（点数布局画进像素空间）。
        int w = 0, h = 0;
        SDL_GetWindowSizeInPixels(window, &w, &h);
        float scale = SDL_GetWindowDisplayScale(window);
        if (scale < 1) scale = 1;
        SDL_SetRenderLogicalPresentation(sdl, (int)(w / scale), (int)(h / scale),
                                         SDL_LOGICAL_PRESENTATION_STRETCH);
        refreshLayout();
    }

    void refreshLayout() {
        int w = 0, h = 0;
        SDL_GetWindowSizeInPixels(window, &w, &h);
        float scale = SDL_GetWindowDisplayScale(window);
        if (scale < 1) scale = 1;
        layout = computeLayout((float)w / scale, (float)h / scale, 0);
    }

    void persistStats() {
        if (renderMode) return;  // 录制不入档
        saveStats(stats);
    }

    // ---------- 交互核心 ----------

    void shakePiece(int r, int c) { shakes.push_back({{r, c}, 0}); }

    void shakeSameWord(int word) {
        for (int r = 1; r <= kRows; ++r)
            for (int c = 1; c <= kCols; ++c)
                if (game.board[r][c].word == word) shakePiece(r, c);
    }

    void tapCell(int r, int c) {
        // 拖动多候选选择中：点候选子确认消除，点其它无效（模态微状态）
        if (choosing) {
            for (const Pos& cp : choiceCands) {
                if (cp.r == r && cp.c == c) {
                    choosing = false;
                    choiceCands.clear();
                    doEliminate(choiceA, cp);
                    return;
                }
            }
            audio.play(Sfx::Invalid);
            return;
        }
        Cell& cell = game.board[r][c];
        if (!cell.isPiece()) {
            hasSelection = false;
            return;
        }
        audio.play(Sfx::Select);
        pops.push_back({{r, c}, 0});  // 原版 scaleIcon：每次点按图标弹跳

        // 双击同一子（500ms 内）：所有同词棋子抖动提示（原版 showSameWordGrid）
        uint64_t now = SDL_GetTicks();
        bool doubleTap = (lastTapCell.r == r && lastTapCell.c == c && now - lastTapMs < 500);
        lastTapCell = {r, c};
        lastTapMs = now;
        if (doubleTap) shakeSameWord(cell.word);

        if (!hasSelection) {
            // 单击自动匹配：存在可连通的同词棋子则直接消除（取最近的），
            // 否则进入选中态
            Pos best = {-1, -1};
            float bestD = 1e9f;
            for (int r2 = 1; r2 <= kRows; ++r2)
                for (int c2 = 1; c2 <= kCols; ++c2) {
                    if (r2 == r && c2 == c) continue;
                    if (game.board[r2][c2].word != cell.word) continue;
                    if (!game.canEliminate(r, c, r2, c2)) continue;
                    float d = (float)((r2 - r) * (r2 - r) + (c2 - c) * (c2 - c));
                    if (d < bestD) { bestD = d; best = {r2, c2}; }
                }
            if (best.r >= 0) {
                doEliminate({r, c}, best);
                return;
            }
            selected = {r, c};
            hasSelection = true;
            hintTimer = 0;
            return;
        }
        if (selected.r == r && selected.c == c) {
            hasSelection = false;  // 再点自己取消
            return;
        }
        Pos first = selected;
        Cell& firstCell = game.board[first.r][first.c];
        if (firstCell.word != cell.word) {
            // 不同种：改选新棋子
            selected = {r, c};
            return;
        }
        // 同种：尝试消除
        if (game.canEliminate(first.r, first.c, r, c)) {
            doEliminate(first, {r, c});
        } else {
            // 不可连通：两子摇头 + 取消选中（原版 rotateAnim x2 + cancelTouch）
            audio.play(Sfx::Invalid);
            shakePiece(first.r, first.c);
            shakePiece(r, c);
            hasSelection = false;
        }
    }

    void doEliminate(Pos a, Pos b) {
        uint64_t now = SDL_GetTicks();
        lastElim = game.eliminate(a.r, a.c, b.r, b.c, now);
        hasElim = true;
        hasSelection = false;
        phase = Phase::Eliminating;
        animT = 0;
        animDur = 0.5f;
        audio.play(Sfx::Special);  // compose.mp3
        // 原版：5 秒内连续消除，第 3 次起出夸奖特效（eliminateCount-2>=0）
        if (game.comboCount >= 2) {
            static const char* kCombo[] = {"好！", "漂亮！", "酷！", "太棒了！", "不可思议！"};
            int idx = std::min((int)(sizeof(kCombo) / sizeof(kCombo[0])) - 1, game.comboCount - 2);
            SDL_FPoint p = cellCenter(b.r, b.c);
            addText(p.x, p.y - 30, kCombo[idx], rgba(255, 220, 100), 1.0f);
            bestCombo = std::max(bestCombo, game.comboCount + 1);
        }
        // 星星粒子：从两个消除点（及其中点）飞向进度条
        {
            SDL_FPoint pa = cellCenter(a.r, a.c);
            SDL_FPoint pb = cellCenter(b.r, b.c);
            SDL_FPoint mid{(pa.x + pb.x) / 2, (pa.y + pb.y) / 2};
            SDL_FRect barBg{layout.movesRect.x, layout.movesRect.y, layout.movesRect.w, layout.movesRect.h};
            float tx = barBg.x + barBg.w - 8, ty = barBg.y + barBg.h / 2;
            SDL_FPoint srcs[3] = {pa, mid, pb};
            for (int i = 0; i < 3; ++i) {
                StarP sp;
                sp.x0 = srcs[i].x;
                sp.y0 = srcs[i].y;
                sp.tx = tx;
                sp.ty = ty;
                // 弧线控制点：中点向垂直方向偏移
                float mx = (sp.x0 + tx) / 2, my = (sp.y0 + ty) / 2;
                sp.cx = mx + (i - 1) * 30.0f;
                sp.cy = my - 60.0f - i * 20.0f;
                sp.dur = 0.55f + i * 0.08f;
                sp.size = 0.8f + i * 0.25f;
                stars.push_back(sp);
            }
        }
        hintTimer = 0;
    }

    void onEliminateAnimDone() {
        // 触发滑动
        std::vector<SlideMove> moves = game.slideStep();
        if (!moves.empty()) {
            sliding.clear();
            for (const SlideMove& m : moves) {
                SDL_FPoint from = cellCenter(m.from.r, m.from.c);
                SDL_FPoint to = cellCenter(m.to.r, m.to.c);
                sliding.push_back({game.board[m.to.r][m.to.c].word, game.board[m.to.r][m.to.c].type,
                                   from.x, from.y, to.x, to.y});
            }
            phase = Phase::Sliding;
            slideT = 0;
            audio.play(Sfx::Drop);
        } else {
            finishSettle();
        }
    }

    void finishSettle() {
        phase = Phase::Idle;
        hasElim = false;
        sliding.clear();
        // 胜利判定
        if (game.cleared()) {
            winLevel();
            return;
        }
        // 死局判定：无可消对且无任何能促成消除的拖动才算死局
        // （拖动是原版核心机制，有点拖空间时不应触发重排）
        Pos dp;
        int ddr = 0, ddc = 0, dst = 0;
        if (!game.hasMoves() && !findProductiveDrag(dp, ddr, ddc, dst)) {
            if (game.shuffleCount < game.maxShuffles) {
                game.decayObstacles();  // 软锁保险：冰/藤衰减一级
                phase = Phase::Shuffling;
                shuffleT = 0;
                shuffleFired = false;
                audio.play(Sfx::Shuffle);
                addText(layout.boardRect.x + layout.boardRect.w / 2,
                        layout.boardRect.y + layout.boardRect.h / 2, "无可消组合，自动重排！",
                        rgba(255, 235, 160), 1.4f);
            } else {
                loseLevel();
            }
        }
    }

    bool findProductiveDrag(Pos& outPiece, int& outDr, int& outDc, int& outSteps) {
        return ::findProductiveDrag(game, outPiece, outDr, outDc, outSteps);
    }

    void winLevel() {
        phase = Phase::Over;
        modal = Modal::Win;
        audio.play(Sfx::Win);
        RumbleWinnerRewards();
    }

    void RumbleWinnerRewards() {
        int reward = 30 + game.maxShuffles - game.shuffleCount * 5 + (int)(game.progress() * 0);
        reward = std::max(20, reward);
        stats.totalFeed += reward;
        if (game.levelNum >= stats.highestLevel) {
            stats.highestLevel = game.levelNum + 1;
        }
        persistStats();
    }

    void loseLevel() {
        phase = Phase::Over;
        modal = Modal::Lose;
        audio.play(Sfx::Lose);
    }

    void showHint() {
        Pos a, b;
        dragHintPiece = {-1, -1};
        if (game.findPair(a, b)) {
            hintA = a;
            hintB = b;
            hintTimer = 1.0f;  // 标志语义：>0 即显示，不再倒计时
            audio.play(Sfx::Select);
            return;
        }
        // 无直接对子≠死局——找一个能促成消除的拖动来提示（用户要求）
        Pos dp;
        int ddr = 0, ddc = 0, dst = 0;
        if (findProductiveDrag(dp, ddr, ddc, dst)) {
            hintA = hintB = {-1, -1};
            dragHintPiece = dp;
            dragHintDr = ddr;
            dragHintDc = ddc;
            dragHintSteps = dst;
            hintTimer = 1.0f;  // 标志语义：>0 即显示，不再倒计时
            audio.play(Sfx::Select);
            SDL_Log("hint: drag (%d,%d) dir(%d,%d) x%d", dp.r, dp.c, ddr, ddc, dst);
            return;
        }
        // 真死局反馈——醒目提示（点提示却无一可消时必须有响应）
        audio.play(Sfx::Invalid);
        addText(layout.boardRect.x + layout.boardRect.w / 2,
                layout.boardRect.y + layout.boardRect.h / 2, "死局了，快打乱！",
                rgba(255, 235, 160), 1.6f);
        dirty = true;
    }

    void manualShuffle() {
        if (phase != Phase::Idle || choosing) return;
        if (game.shuffleCount < game.maxShuffles) {
            phase = Phase::Shuffling;
            shuffleT = 0;
            shuffleFired = false;
            hintTimer = 0;  // 洗牌后棋子移位，高亮位置失效
            audio.play(Sfx::Shuffle);
        }
    }

    // ---------- 绘制 ----------

    void draw() {
        rr.clear(rgba(74, 133, 62));  // 农场绿地背景（bgTex 覆盖）
        {
            int w = 0, h = 0;
            SDL_GetWindowSizeInPixels(window, &w, &h);
            float scale = SDL_GetWindowDisplayScale(window);
            rr.drawBackground(SDL_FRect{0, 0, w / scale, h / scale});
        }

        const Layout& L = layout;
        float cs = L.cellSize;

        // 棋盘区域衬底
        SDL_FRect back{L.boardRect.x - cs * 0.14f, L.boardRect.y - cs * 0.14f,
                       L.boardRect.w + cs * 0.28f, L.boardRect.h + cs * 0.28f};
        rr.fillRoundedRect(back, cs * 0.26f, rgba(96, 66, 40, 200));  // 棕土色

        // 格子
        for (int r = 1; r <= kRows; ++r) {
            for (int c = 1; c <= kCols; ++c) {
                const Cell& cell = game.board[r][c];
                bool isHole = !game.inBoard[r][c];
                // 孔洞仅在无子时透出土壤背景——棋子可被拖入孔洞（原版规则：
                // 矩形内空格皆可入），有子必须渲染，否则棋子"消失"直到下次拖动
                if (isHole && cell.word == 0) continue;
                SDL_FRect rc = cellRectScreen(r, c);
                if (cell.type == CellType::Empty && cell.word == 0) {
                    continue;  // 消除后的空格：无子无垫，透出背景（原版规则）
                }

                // 消除动画中：被消的两子渐隐
                float alpha = 1.0f;
                if (phase == Phase::Eliminating && hasElim) {
                    for (Pos p : {lastElim.a, lastElim.b}) {
                        if (p.r == r && p.c == c) alpha = 1.0f - animT / animDur;
                    }
                    for (auto& v : lastElim.rocketVictims) {
                        if ((v.first.r == r && v.first.c == c) || (v.second.r == r && v.second.c == c))
                            alpha = 1.0f - animT / animDur;
                    }
                }
                // 滑动动画中：滑动的棋子不画在原位（由滑动层绘制）
                if (phase == Phase::Sliding) {
                    bool skip = false;
                    for (auto& sp : sliding) {
                        SDL_FPoint center = {rc.x + rc.w / 2, rc.y + rc.h / 2};
                        if (std::fabs(sp.x1 - center.x) < 1 && std::fabs(sp.y1 - center.y) < 1) skip = true;
                    }
                    if (skip) continue;  // 已滑走：无子无垫
                }

                // 拖动/回退中的链格跳过静态绘制（在拖动层按偏移重画）。
                // 跳过的是数据实际位置：拖动中=原位，成功吸附=位移后
                if (dragging || reverting) {
                    bool inChain = false;
                    for (const Pos& p : dragInfo.chain) {
                        int pr = p.r + dragInfo.dr * settleSteps, pc = p.c + dragInfo.dc * settleSteps;
                        if (pr == r && pc == c) { inChain = true; break; }
                    }
                    if (inChain) continue;
                }

                // 入场级联：棋子按 (行+列) 对角线次序弹入（视频开局填充动画）
                float appearScale = 1.0f;
                if (levelStartMs) {
                    float el = (SDL_GetTicks() - levelStartMs) / 1000.0f;
                    float delay = ((r - 1) + (c - 1)) * 0.028f;
                    float k = (el - delay) / 0.16f;
                    if (k < 1.0f) {
                        if (k <= 0.0f) continue;  // 还没轮到：整格不画
                        // 过冲弹跳
                        float overshoot = 1.15f;
                        appearScale = k < 0.7f ? (k / 0.7f) * overshoot
                                               : overshoot - (k - 0.7f) / 0.3f * (overshoot - 1.0f);
                        dirty = true;
                    }
                }
                // 重排动画：前 0.25s 缩出，后 0.25s 弹入（带旋转）
                float shuffleScale = 1.0f;
                double shuffleAngle = 0.0;
                if (phase == Phase::Shuffling) {
                    if (shuffleT < 0.25f) {
                        float k = shuffleT / 0.25f;
                        shuffleScale = 1.0f - k;
                        shuffleAngle = k * 90.0;
                    } else {
                        float k = (shuffleT - 0.25f) / 0.25f;
                        shuffleScale = k;
                        shuffleAngle = (1.0 - k) * -90.0;
                    }
                }
                // 点按弹跳 + 摇头动画
                float pieceScale = appearScale * shuffleScale;
                double pieceAngle = shuffleAngle;
                for (auto& pa : pops) {
                    if (pa.p.r == r && pa.p.c == c) {
                        float k = pa.t / 0.1f;  // 原版 1→1.2→1 共 0.1s
                        pieceScale *= 1.0f + 0.2f * std::sin(std::min(k, 1.0f) * 3.14159f);
                    }
                }
                for (auto& sa : shakes) {
                    if (sa.p.r == r && sa.p.c == c) {
                        float k = sa.t / 0.16f;  // 原版 ±10° 摇摆
                        pieceAngle = 10.0 * std::sin(k * 3.14159f * 2.0) * (1.0 - k);
                    }
                }
                int sel = 0;
                if (hasSelection && selected.r == r && selected.c == c) sel = 1;
                else if (hintTimer > 0 && ((hintA.r == r && hintA.c == c) || (hintB.r == r && hintB.c == c)))
                    sel = 2;
                else if (hintTimer > 0 && dragHintPiece.r == r && dragHintPiece.c == c)
                    sel = 2;  // 拖动提示的抓取子
                if (choosing) {
                    if (choiceA.r == r && choiceA.c == c) sel = 1;  // 被拖子绿框
                    for (const Pos& cp : choiceCands)
                        if (cp.r == r && cp.c == c) sel = 2;      // 候选红框
                }
                rr.drawCell(rc, cell, sel, alpha, pulse, game.levelNum * 7, pieceScale, pieceAngle);
            }
        }

        // 拖动提示的目标位置（空格，棋盘循环画不到）——同款红角标+闪闪星
        if (hintTimer > 0 && dragHintPiece.r > 0) {
            int tr = dragHintPiece.r + dragHintDr * dragHintSteps;
            int tc = dragHintPiece.c + dragHintDc * dragHintSteps;
            if (tr >= 1 && tr <= kRows && tc >= 1 && tc <= kCols) {
                SDL_FPoint cc0 = cellCenter(tr, tc);
                rr.drawHintBrackets(SDL_FRect{cc0.x - cs / 2, cc0.y - cs / 2, cs, cs}, 1.0f, pulse);
                // 三颗四角金星错相闪烁（同消除粒子的星形）
                static const float kOff[3][2] = {{0, 0}, {-0.26f, -0.22f}, {0.24f, 0.26f}};
                static const float kSize[3] = {0.20f, 0.13f, 0.11f};
                for (int i = 0; i < 3; ++i) {
                    float tw = std::sin(pulse * 4.0f + i * 2.1f);  // 错相脉动
                    float sz = cs * kSize[i] * (0.75f + 0.45f * tw);
                    if (sz < 1.0f) continue;
                    float x = cc0.x + kOff[i][0] * cs, y = cc0.y + kOff[i][1] * cs;
                    int alpha = (int)(160 + 95 * tw);
                    SDL_FPoint star[8] = {
                        {x, y - sz}, {x + sz * 0.25f, y - sz * 0.25f}, {x + sz, y}, {x + sz * 0.25f, y + sz * 0.25f},
                        {x, y + sz}, {x - sz * 0.25f, y + sz * 0.25f}, {x - sz, y}, {x - sz * 0.25f, y - sz * 0.25f},
                    };
                    rr.fillConvex(star, 8, rgba(255, 225, 110, alpha));
                }
            }
        }

        // 滑动动画层
        if (phase == Phase::Sliding) {
            float k = std::min(1.0f, slideT / slideDur);
            k = 1 - (1 - k) * (1 - k);  // easeOut
            for (auto& sp : sliding) {
                float x = sp.x0 + (sp.x1 - sp.x0) * k;
                float y = sp.y0 + (sp.y1 - sp.y0) * k;
                SDL_FRect rc{x - cs / 2, y - cs / 2, cs, cs};
                Cell ghost{sp.word, sp.type};
                rr.drawCell(rc, ghost, 0, 1.0f, pulse, game.levelNum * 7);
            }
        }

        // 拖动层：链上棋子按轴向偏移绘制。视觉锚点是原位+dragDelta；
        // 数据位置=原位+settleSteps 位移（拖动中/失败回退 settleSteps=0 即原位）
        if (dragging || reverting) {
            float ox = dragInfo.dc * dragDelta, oy = dragInfo.dr * dragDelta;
            for (const Pos& p : dragInfo.chain) {
                int sr2 = p.r + dragInfo.dr * settleSteps, sc2 = p.c + dragInfo.dc * settleSteps;
                const Cell& cell = game.board[sr2][sc2];
                if (cell.word == 0) continue;  // 已消除（成功路径的被抓子）不画
                SDL_FPoint cc0 = cellCenter(p.r, p.c);
                SDL_FRect rc{cc0.x + ox - cs / 2, cc0.y + oy - cs / 2, cs, cs};
                rr.drawCell(rc, cell, 0, 1.0f, pulse, game.levelNum * 7);
            }
        }

        // 星星粒子层：沿贝塞尔弧线飞向进度条
        for (auto& sp : stars) {
            float k = std::min(1.0f, sp.t / sp.dur);
            float u = 1 - k;
            float x = u * u * sp.x0 + 2 * u * k * sp.cx + k * k * sp.tx;
            float y = u * u * sp.y0 + 2 * u * k * sp.cy + k * k * sp.ty;
            float sz = cs * 0.16f * sp.size * (1.0f - k * 0.4f);
            SDL_FColor gold = rgba(255, 225, 110, (int)(255 * (1.0f - k * k)));
            // 四角星形
            SDL_FPoint star[8] = {
                {x, y - sz}, {x + sz * 0.25f, y - sz * 0.25f}, {x + sz, y}, {x + sz * 0.25f, y + sz * 0.25f},
                {x, y + sz}, {x - sz * 0.25f, y + sz * 0.25f}, {x - sz, y}, {x - sz * 0.25f, y - sz * 0.25f},
            };
            rr.fillConvex(star, 8, gold);
        }

        drawHUD();

        // 浮动文字
        for (auto& t : texts) {
            float k = t.t / t.dur;
            float y = t.y - k * 40;
            SDL_FColor c = t.color;
            c.a *= (1 - k * k);
            rr.drawText(t.x - rr.textWidth(layout.uiTextPx * 1.1f, t.str.c_str()) / 2, y,
                        layout.uiTextPx * 1.1f, c, t.str.c_str());
        }

        if (modal != Modal::None) drawModal();
        if (syncFlash > 0) {
            SDL_SetRenderDrawBlendMode(sdl, SDL_BLENDMODE_NONE);
            SDL_SetRenderDrawColor(sdl, 255, 255, 255, 255);
            SDL_FRect full{0, 0, 4000, 4000};
            SDL_RenderFillRect(sdl, &full);
            SDL_SetRenderDrawBlendMode(sdl, SDL_BLENDMODE_BLEND);
        }
        // 不在这里 present——录制模式的像素回读必须在 present 之前执行
        //（Metal 后端 present 后回读头几帧拿不到内容，首帧黑屏的根因），
        // 统一由 tick 的调用点按 draw→capture→present 顺序执行
    }

    void present() { SDL_RenderPresent(sdl); }

    void drawHUD() {
        const Layout& L = layout;
        float px = L.uiTextPx;
        char buf[128];

        // 第一行：关卡（左）| 鱼食（中）| 重排（右）
        std::snprintf(buf, sizeof(buf), "第%d关", game.levelNum);
        rr.drawText(L.levelRect.x, L.levelRect.y, px * 1.0f, rgba(255, 240, 200), buf);
        std::snprintf(buf, sizeof(buf), "鱼食 %dg", stats.totalFeed);
        rr.drawText(L.feedRect.x + L.feedRect.w / 2 - rr.textWidth(px * 0.8f, buf) / 2,
                    L.feedRect.y, px * 0.8f, rgba(255, 214, 120), buf);
        std::snprintf(buf, sizeof(buf), "重排 %d/%d", game.maxShuffles - game.shuffleCount,
                      game.maxShuffles);
        rr.drawText(L.scoreRect.x + L.scoreRect.w - rr.textWidth(px * 0.85f, buf),
                    L.scoreRect.y, px * 0.85f, rgba(230, 240, 235), buf);

        // 第二行：进度条（% 叠加在条内）——视频版：蓝色条 + 终点白小鸡 + 星星到达脉冲
        float prog = game.progress();
        float chickR = L.movesRect.h * 0.9f;
        SDL_FRect barBg{L.movesRect.x, L.movesRect.y + L.movesRect.h * 0.2f,
                        L.movesRect.w - chickR * 0.8f, L.movesRect.h * 0.6f};
        rr.fillRoundedRect(barBg, barBg.h * 0.5f, rgba(0, 0, 0, 90));
        if (prog > 0) {
            float pulseScale = barPulse > 0 ? 1.0f + barPulse * 0.6f : 1.0f;
            SDL_FRect fill{barBg.x, barBg.y, barBg.w * prog, barBg.h * pulseScale};
            fill.y = barBg.y + barBg.h / 2 - fill.h / 2;
            rr.fillRoundedRect(fill, fill.h * 0.5f, rgba(90, 200, 255));
        }
        std::snprintf(buf, sizeof(buf), "%d%%", (int)(prog * 100));
        rr.drawText(barBg.x + barBg.w / 2 - rr.textWidth(px * 0.8f, buf) / 2,
                    barBg.y + barBg.h / 2 - px * 0.25f, px * 0.8f, rgba(255, 255, 255), buf);
        // 终点小鸡：原版为站立正面白团子——红冠顶头、小嘴居中、脚踩条下
        {
            float cx = barBg.x + barBg.w + chickR * 0.15f;
            float cy = barBg.y + barBg.h / 2 - chickR * 0.15f;
            float pulse2 = barPulse > 0 ? 1.0f + barPulse * 1.2f : 1.0f;
            float cr = chickR * 0.62f * pulse2;
            // 脚（小橙短棍，先画露在体外）
            rr.fillRect(SDL_FRect{cx - cr * 0.28f, cy + cr * 0.82f, cr * 0.10f, cr * 0.30f}, rgba(255, 160, 60));
            rr.fillRect(SDL_FRect{cx + cr * 0.18f, cy + cr * 0.82f, cr * 0.10f, cr * 0.30f}, rgba(255, 160, 60));
            // 身体：微蛋形白团（椭圆用两层圆近似：主体 + 下腹加宽）
            rr.drawCircle(cx, cy + cr * 0.08f, cr * 0.92f, rgba(255, 255, 255));
            rr.drawCircle(cx, cy - cr * 0.18f, cr * 0.78f, rgba(255, 255, 255));
            // 冠：头顶中央小红团（两瓣）
            rr.drawCircle(cx - cr * 0.10f, cy - cr * 0.88f, cr * 0.14f, rgba(240, 80, 70));
            rr.drawCircle(cx + cr * 0.08f, cy - cr * 0.92f, cr * 0.16f, rgba(240, 80, 70));
            // 眼：中部两小点
            rr.drawCircle(cx - cr * 0.30f, cy - cr * 0.18f, cr * 0.10f, rgba(60, 60, 60));
            rr.drawCircle(cx + cr * 0.30f, cy - cr * 0.18f, cr * 0.10f, rgba(60, 60, 60));
            // 嘴：两眼之间下方的小橙菱形（正面尖嘴）
            SDL_FPoint beak[4] = {{cx, cy - cr * 0.08f}, {cx + cr * 0.14f, cy + cr * 0.04f},
                                  {cx, cy + cr * 0.16f}, {cx - cr * 0.14f, cy + cr * 0.04f}};
            rr.fillConvex(beak, 4, rgba(255, 160, 60));
        }

        // 按钮：提示/打乱为大绿椭圆（视频风格），其余小圆钮
        drawButton(L.restartBtn, "重", true);
        drawButton(L.prevLvlBtn, "<", game.levelNum > 1);
        drawButton(L.nextLvlBtn, ">", game.levelNum < stats.highestLevel);
        drawBigButton(L.hintBtn, "提示", true);
        drawBigButton(L.shuffleBtn, "打乱", game.shuffleCount < game.maxShuffles);
        drawButton(L.muteBtn, stats.muted ? "静" : "音", true);
        drawButton(L.helpBtn, "?", true);
    }

    // 视频版大绿椭圆按钮（亮绿渐变感 + 白描边）
    void drawBigButton(SDL_FRect rc, const char* label, bool enabled) {
        SDL_FColor base = enabled ? rgba(104, 184, 66) : rgba(104, 184, 66, 110);
        rr.fillRoundedRect(rc, rc.h * 0.5f, base);
        SDL_FRect hi{rc.x + rc.w * 0.08f, rc.y + rc.h * 0.10f, rc.w * 0.84f, rc.h * 0.42f};
        rr.fillRoundedRect(hi, hi.h * 0.5f, rgba(150, 214, 96, enabled ? 200 : 100));
        float px = rc.h * 0.44f;
        rr.drawText(rc.x + rc.w / 2 - rr.textWidth(px, label) / 2, rc.y + rc.h / 2 - px * 0.38f, px,
                    enabled ? rgba(255, 255, 255) : rgba(255, 255, 255, 110), label);
    }

    void drawButton(SDL_FRect rc, const char* label, bool enabled) {
        rr.fillRoundedRect(rc, rc.h * 0.5f, enabled ? rgba(48, 116, 62) : rgba(48, 116, 62, 110));
        float px = rc.h * 0.42f;
        rr.drawText(rc.x + rc.w / 2 - rr.textWidth(px, label) / 2, rc.y + rc.h / 2 - px * 0.38f, px,
                    enabled ? rgba(245, 252, 246) : rgba(245, 252, 246, 110), label);
    }

    void drawModal() {
        const Layout& L = layout;
        // 遮罩
        int w = 0, h = 0;
        SDL_GetWindowSizeInPixels(window, &w, &h);
        float scale = SDL_GetWindowDisplayScale(window);
        rr.fillRect(SDL_FRect{0, 0, w / scale, h / scale}, rgba(0, 0, 0, 120));

        rr.fillRoundedRect(L.modalPanel, L.modalPanel.w * 0.06f, rgba(250, 246, 235, 245));
        float cx = L.modalPanel.x + L.modalPanel.w / 2;
        float px = L.modalTextPx;
        if (modal == Modal::Tutorial) {
            const char* title2 = "玩法说明";
            rr.drawText(cx - rr.textWidth(px * 1.5f, title2) / 2, L.modalPanel.y + px * 1.2f, px * 1.5f,
                        rgba(60, 90, 60), title2);
            // 分段排版：\n 换行，空行做段落间距
            const char* rules =
                "点击两个相同的图案，\n"
                "同行同列直线连通即可消除。\n"
                "\n"
                "按住图案整行整列拖动，\n"
                "只有前方的图案跟着动；\n"
                "松手能配对就直接消除，\n"
                "多方向可消时自己点选。\n"
                "\n"
                "每个图案最多出现四张，\n"
                "清空棋盘即可过关！";
            float ty = L.modalPanel.y + px * 3.2f;
            float lineH = px * 1.45f;
            float paraGap = px * 0.9f;
            char line[128];
            const char* p = rules;
            while (*p) {
                const char* nl = strchr(p, '\n');
                int len = nl ? (int)(nl - p) : (int)strlen(p);
                snprintf(line, sizeof line, "%.*s", len, p);
                if (len > 0) {
                    rr.drawText(cx - rr.textWidth(px * 0.88f, line) / 2, ty, px * 0.88f, rgba(80, 100, 80), line);
                    ty += lineH;
                } else {
                    ty += paraGap;
                }
                p = nl ? nl + 1 : p + strlen(p);
            }
            drawButton(L.modalBtnSingle, "知道了", true);
            return;
        }
        const char* title = modal == Modal::Win ? "过关啦！" : "死局了…";
        rr.drawText(cx - rr.textWidth(px * 1.6f, title) / 2, L.modalPanel.y + px * 1.2f, px * 1.6f,
                    rgba(60, 90, 60), title);

        if (modal == Modal::Win) {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "鱼食 +%dg", 30);
            rr.drawText(cx - rr.textWidth(px, buf) / 2, L.modalPanel.y + px * 3.4f, px, rgba(150, 110, 40),
                        buf);
        }

        drawButton(L.modalBtnA, modal == Modal::Win ? "下一关" : "重试", true);
        drawButton(L.modalBtnB, "重玩本关", true);
    }

    // ---------- 输入 ----------

    void click(float x, float y) {
        // 回退动画进行中又按下：立即收尾回退。否则新拖动会覆盖
        // dragInfo.chain，回退动画与新拖动共用同一结构体互相践踏
        if (reverting) {
            reverting = false;
            dragInfo.chain.clear();
            dragDelta = 0;
            settleSteps = 0;
        }
        if (modal != Modal::None) {
            if (modal == Modal::Tutorial && inRect(x, y, layout.modalBtnSingle)) {
                modal = Modal::None;
                return;
            }
            if (modal != Modal::Tutorial && inRect(x, y, layout.modalBtnA)) {
                if (modal == Modal::Win) startLevel(game.levelNum + 1);
                else startLevel(game.levelNum);
                return;
            }
            if (inRect(x, y, layout.modalBtnB)) {
                startLevel(game.levelNum);
                return;
            }
            return;
        }
        if (inRect(x, y, layout.restartBtn)) {
            startLevel(game.levelNum);
            return;
        }
        if (inRect(x, y, layout.prevLvlBtn) && game.levelNum > 1) {
            startLevel(game.levelNum - 1);
            return;
        }
        if (inRect(x, y, layout.nextLvlBtn) && game.levelNum < stats.highestLevel) {
            startLevel(game.levelNum + 1);
            return;
        }
        if (inRect(x, y, layout.hintBtn)) {
            showHint();
            return;
        }
        if (inRect(x, y, layout.shuffleBtn)) {
            manualShuffle();
            return;
        }
        if (inRect(x, y, layout.muteBtn)) {
            stats.muted = !stats.muted;
            audio.setMuted(stats.muted);
            persistStats();
            return;
        }
        if (inRect(x, y, layout.helpBtn)) {
            modal = Modal::Tutorial;
            return;
        }

        if (phase != Phase::Idle) return;
        int r = 0, c = 0;
        if (cellAt(x, y, r, c) && game.board[r][c].isPiece()) {
            // 棋子上按下：记录候选，可能是点选也可能是拖动起点
            pressOnPiece = true;
            pressCell = {r, c};
            pressX = x;
            pressY = y;
        }
    }

    // 拖动中：超阈值锁方向轴，整块跟随手指（像素级钳制在可移动范围内）
    void dragMove(float x, float y) {
        if (!pressOnPiece || phase != Phase::Idle || choosing) return;
        float dx = x - pressX, dy = y - pressY;
        if (!dragging) {
            if (dx * dx + dy * dy < 100.0f) return;  // 10px 阈值（同原版）
            int dr = 0, dc = 0;
            if (std::fabs(dx) > std::fabs(dy))
                dc = dx > 0 ? 1 : -1;
            else
                dr = dy > 0 ? 1 : -1;
            dragInfo = game.computeDrag(pressCell.r, pressCell.c, dr, dc);
            if (dragInfo.chain.empty() || (dragInfo.maxFwd == 0 && dragInfo.maxBwd == 0)) {
                dragInfo.chain.clear();
                return;  // 不可拖（藤蔓/被夹死），保持点选语义
            }
            dragging = true;
            hintTimer = 0;  // 拖动即用户操作，清除提示
            hasSelection = false;  // 拖动取消点选
        }
        // 沿轴投影位移（点积：正 = 沿轴正方向）并钳制在 [-maxBwd, maxFwd] * pitch
        float pitch = layout.cellSize + layout.cellGap;
        float raw = dx * dragInfo.dc + dy * dragInfo.dr;
        float lo = -(float)dragInfo.maxBwd * pitch, hi = (float)dragInfo.maxFwd * pitch;
        dragDelta = std::clamp(raw, lo, hi);
        dirty = true;
    }

    // 松手：拖动则按最近整格吸附；未拖动则按点选处理
    void release(float x, float y) {
        if (dragging) {
            float pitch = layout.cellSize + layout.cellGap;
            int steps = (int)std::lround(dragDelta / pitch);
            steps = std::clamp(steps, -dragInfo.maxBwd, dragInfo.maxFwd);
            if (steps != 0) {
                Pos ea, eb;
                std::vector<Pos> cands;
                if (game.applyDrag(dragInfo, steps, &ea, &eb, &cands)) {
                    // 拖动促成配对。多个方向都有候选时交给玩家选择消哪边；
                    // 唯一候选直接自动消除（连线动画走正常消除流程）。
                    // 链上其余棋子从手指偏移位置滑向吸附位（不瞬移——瞬移看起来
                    // 像"棋子随机出现在空格"）
                    if (cands.size() > 1) {
                        choosing = true;
                        choiceA = ea;
                        choiceCands = cands;
                        audio.play(Sfx::Select);
                        addText(cellCenter(ea.r, ea.c).x, cellCenter(ea.r, ea.c).y - layout.cellSize,
                                "点选要消的一方", {255, 220, 80, 255}, 1.6f);
                    } else {
                        doEliminate(ea, eb);
                    }
                    reverting = true;
                    revertT = 0;
                    revertFrom = dragDelta;
                    revertTo = (float)steps * pitch;
                    settleSteps = steps;
                    dragging = false;
                } else {
                    // 未能促成消除：链条弹回原位（动画衰减 dragDelta→0）
                    audio.play(Sfx::Invalid);
                    reverting = true;
                    revertT = 0;
                    revertFrom = dragDelta;
                    revertTo = 0;
                    settleSteps = 0;
                    dragging = false;
                }
            } else {
                dragging = false;
                dragInfo.chain.clear();
                dragDelta = 0;
            }
            if (!reverting) {
                dragInfo.chain.clear();
                dragDelta = 0;
            }
            pressOnPiece = false;
            dirty = true;
            return;
        }
        if (pressOnPiece) {
            pressOnPiece = false;
            // 点选：只有松开仍在本格才算（避免误触）
            int r = 0, c = 0;
            if (cellAt(x, y, r, c) && r == pressCell.r && c == pressCell.c) tapCell(r, c);
        }
    }

    void tick() {
        uint64_t now = SDL_GetTicks();
        float dt = (now - lastTick) / 1000.0f;
        lastTick = now;
        if (renderMode) dt = 1.0f / 30.0f;  // 离线渲染：固定步进
        pulse += dt;
        if (renderMode) dirty = true;  // 帧流必须连续

        if (hintTimer > 0) {
            dirty = true;  // 高亮无动画驱动，须持续重绘（否则被 dirty 门控跳过）。
                           // 不计时消退——保持脉动直到用户操作（点选/消除/拖动/重排时清除）
        }
        if (choosing) dirty = true;  // 候选高亮脉动

        if (syncMode && !syncFired && pulse >= 3.0f) {
            syncFired = true;
            syncFlash = 0.18f;
            audio.playTone(1000.0f, 0.35f);
        }
        if (syncFlash > 0) {
            syncFlash -= dt;
            dirty = true;
        }

        if (phase == Phase::Eliminating) {
            animT += dt;
            if (animT >= animDur) onEliminateAnimDone();
            dirty = true;
        } else if (phase == Phase::Sliding) {
            slideT += dt;
            if (slideT >= slideDur) finishSettle();
            dirty = true;
        } else if (phase == Phase::Shuffling) {
            shuffleT += dt;
            if (!shuffleFired && shuffleT >= 0.25f) {
                shuffleFired = true;
                game.shuffle();  // 棋子缩到最小的瞬间换阵，视觉无感切换
            }
            if (shuffleT >= 0.5f) {
                phase = Phase::Idle;
                if (!game.hasMoves()) {
                    // 重排后仍无解（极端）→ 再试或判负
                    finishSettle();
                }
            }
            dirty = true;
        }

        if (autoplay && phase == Phase::Idle && modal == Modal::None) {
            autoplayTimer += dt;
            if (autoplayTimer > 0.35f) {
                autoplayTimer = 0;
                // 一步前瞻：无滑动规则下连通性稀缺，贪心乱点极易死局。
                // 评估每个可消对消除后的剩余可选对数，选最多的（并列取先）。
                std::vector<std::pair<Pos, Pos>> pairs;
                game.findAllPairs(pairs);
                Pos bestA{}, bestB{};
                int bestScore = -1;
                for (auto& pr : pairs) {
                    Game sim = game;
                    sim.eliminate(pr.first.r, pr.first.c, pr.second.r, pr.second.c, 0);
                    int score = sim.countPairs(24);
                    if (score > bestScore) {
                        bestScore = score;
                        bestA = pr.first;
                        bestB = pr.second;
                    }
                }
                if (bestScore >= 0) {
                    doEliminate(bestA, bestB);
                    dirty = true;
                } else if (pairs.empty()) {
                    // 无可消对——拖动促成（原版核心机制）
                    Pos dp;
                    int ddr = 0, ddc = 0, dst = 0;
                    if (findProductiveDrag(dp, ddr, ddc, dst)) {
                        dragInfo = game.computeDrag(dp.r, dp.c, ddr, ddc);
                        Pos ra, rb;
                        if (game.applyDrag(dragInfo, dst, &ra, &rb)) {
                            doEliminate(ra, rb);
                            dirty = true;
                        }
                    }
                }
            }
        }
        // 胜利 modal 下自动点下一关
        if (autoplay && modal == Modal::Win && !noAdvance) {
            autoplayTimer += dt;
            if (autoplayTimer > 1.0f) {
                autoplayTimer = 0;
                startLevel(game.levelNum + 1);
            }
        }
        if (autoplay && modal == Modal::Lose) {
            autoplayTimer += dt;
            if (autoplayTimer > 1.5f) {
                autoplayTimer = 0;
                startLevel(game.levelNum);  // 死局自动重开本关
            }
        }

        // 拖动回退/吸附动画：从松手偏移插值到目标（失败=0 弹回，成功=吸附位）
        if (reverting) {
            revertT += dt;
            float k = std::min(1.0f, revertT / 0.15f);
            k = 1 - (1 - k) * (1 - k);  // easeOut
            dragDelta = revertFrom + (revertTo - revertFrom) * k;
            if (revertT >= 0.15f) {
                reverting = false;
                dragInfo.chain.clear();
                dragDelta = 0;
                settleSteps = 0;
            }
            dirty = true;
        }
        // 棋子弹跳/摇头
        for (auto& pa : pops) pa.t += dt;
        pops.erase(std::remove_if(pops.begin(), pops.end(), [](const PieceAnim& a) { return a.t >= 0.1f; }),
                   pops.end());
        for (auto& sa : shakes) sa.t += dt;
        shakes.erase(std::remove_if(shakes.begin(), shakes.end(), [](const PieceAnim& a) { return a.t >= 0.16f; }),
                     shakes.end());
        if (!pops.empty() || !shakes.empty()) dirty = true;
        // 星星粒子
        for (auto& sp : stars) sp.t += dt;
        bool arrived = false;
        for (auto& sp : stars)
            if (sp.t >= sp.dur) arrived = true;
        stars.erase(std::remove_if(stars.begin(), stars.end(), [](const StarP& sp) { return sp.t >= sp.dur; }),
                    stars.end());
        if (arrived) barPulse = 0.25f;
        if (!stars.empty()) dirty = true;
        if (barPulse > 0) {
            barPulse -= dt;
            dirty = true;
        }
        // 级联入场期间持续重绘
        if (levelStartMs && SDL_GetTicks() - levelStartMs < 1200) dirty = true;

        for (auto& t : texts) t.t += dt;
        texts.erase(std::remove_if(texts.begin(), texts.end(), [](const FloatText& t) { return t.t >= t.dur; }),
                    texts.end());

        if (dirty) {
            draw();
#ifndef __EMSCRIPTEN__
            if (renderMode) captureFrame();  // present 前回读，避免首帧黑屏
#endif
            present();
            dirty = false;
        }
#ifndef __EMSCRIPTEN__
        else if (renderMode)
            captureFrame();  // 防御：renderMode 强制 dirty 本不会走到这
#endif
    }

#ifndef __EMSCRIPTEN__
    // 引擎直出：回读帧写 ffmpeg 管道 + 离线混音 1/30s + 终止判定
    void captureFrame() {
        frameCount++;
        // 判负自动重开本关（连录鲁棒性）
        if (modal == Modal::Lose) {
            startLevel(game.levelNum);
        }
        // 终止：目标关卡过关弹窗定格 4.5s 后收尾；单关模式首胜即停；
        // 连录模式按规模放大兜底（每关 3 分钟）
        bool targetWin = (modal == Modal::Win) &&
                         (endLevel == 0 || game.levelNum >= endLevel);
        if (targetWin && winFrame < 0) winFrame = frameCount;
        if (winFrame > 0 && endFrame < 0) endFrame = winFrame + (long)(4.5 * 30);
        long cap = endLevel > 0 ? (long)endLevel * 180 * 30 : 300L * 30;
        if (frameCount > cap && endFrame < 0) endFrame = frameCount;

        if (!videoPipe) {
            int w = 0, h = 0;
            SDL_GetRenderOutputSize(sdl, &w, &h);
            char cmd[1024];
            std::snprintf(cmd, sizeof(cmd),
                          "ffmpeg -y -v error -f rawvideo -pix_fmt rgba -s %dx%d -r 30 -i pipe:0"
                          " -an -vf scale=640:-2 -c:v libx264 -preset veryfast -crf 20"
                          " -pix_fmt yuv420p '%s'",
                          w, h, videoOut.c_str());
            videoPipe = popen(cmd, "w");
            if (!videoPipe) SDL_Log("video: popen ffmpeg failed");
        }
        if (videoPipe) {
            if (SDL_Surface* surf = SDL_RenderReadPixels(sdl, nullptr)) {
                SDL_Surface* conv = surf;
                if (surf->format != SDL_PIXELFORMAT_RGBA32) {
                    conv = SDL_ConvertSurface(surf, SDL_PIXELFORMAT_RGBA32);
                    SDL_DestroySurface(surf);
                }
                if (conv) {
                    for (int y = 0; y < conv->h; ++y)
                        fwrite((char*)conv->pixels + y * conv->pitch, 1, conv->w * 4, videoPipe);
                    SDL_DestroySurface(conv);
                }
            }
        }
        audio.renderOffline(44100 / 30);

        if (endFrame > 0 && frameCount >= endFrame) {
            if (videoPipe) {
                pclose(videoPipe);
                videoPipe = nullptr;
            }
            SDL_Log("video: done, %ld frames", frameCount);
            SDL_Event quit{};
            quit.type = SDL_EVENT_QUIT;
            SDL_PushEvent(&quit);
        }
    }
#endif
};

}  // namespace

// --- SDL callbacks ---

SDL_AppResult SDL_AppInit(void** appstate, int, char**) {
#ifndef __EMSCRIPTEN__
    SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
#endif
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");  // 触摸只走 FINGER 事件，避免双事件流
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO)) {
        SDL_Log("SDL_Init: %s", SDL_GetError());
        return SDL_APP_FAILURE;
    }
    App* app = new App();
    *appstate = app;

    if (!SDL_CreateWindowAndRenderer("对对碰乐园", 480, 860,
                                     SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY,
                                     &app->window, &app->sdl)) {
        SDL_Log("CreateWindowAndRenderer: %s", SDL_GetError());
        return SDL_APP_FAILURE;
    }
#ifdef __EMSCRIPTEN__
    // canvas 填满浏览器窗口并随其 resize——否则固定 480x860，窄屏手机上溢出
    SDL_SetWindowFillDocument(app->window, true);
#else
    SDL_SetRenderVSync(app->sdl, getenv("DDPLY_VIDEO") ? 0 : 1);  // 录制模式解除帧率 cap
    if (SDL_Surface* ic = SDL_CreateSurfaceFrom(kIconW, kIconH, SDL_PIXELFORMAT_RGBA32,
                                                (void*)kIconRGBA, kIconW * 4)) {
        SDL_SetWindowIcon(app->window, ic);
        SDL_DestroySurface(ic);
    }
#endif
    app->rr.init(app->sdl);
    app->curArrow = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_DEFAULT);
    app->curHand = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_POINTER);
    app->audio.init();
    app->stats = loadStats();
    // renderMode 在下方环境变量解析后才确定，这里先标记，解析后归零
    app->audio.setMuted(app->stats.muted);
    app->lastTick = SDL_GetTicks();
    app->syncWindow();

    int startLv = app->stats.highestLevel;
#ifdef __EMSCRIPTEN__
    int urlLv = EM_ASM_INT({
        var v = new URLSearchParams(window.location.search).get('level');
        return v ? parseInt(v, 10) : 0;
    });
    if (urlLv > 0) startLv = urlLv;
    if (EM_ASM_INT({ return new URLSearchParams(window.location.search).get('auto') ? 1 : 0; })) {
        app->autoplay = true;
    }
#else
    // native 调试入口：DDPLY_LEVEL=N 跳关，DDPLY_AUTO=1 自动游玩
    if (const char* lv = getenv("DDPLY_LEVEL")) {
        int n = atoi(lv);
        if (n > 0) startLv = n;
    }
    if (const char* sy = getenv("DDPLY_SYNC"); sy && sy[0] == '1') {
        app->syncMode = true;
        app->autoplayTimer = -6.0f;  // 打板后再等 3 秒才开始，视频从整盘未动开场
    }
    if (const char* au = getenv("DDPLY_AUTO"); au && au[0] == '1') {
        app->autoplay = true;
    }
    if (const char* na = getenv("DDPLY_NOADVANCE"); na && na[0] == '1') {
        app->noAdvance = true;
    }
    if (const char* vo = getenv("DDPLY_VIDEO"); vo && vo[0]) {
        app->renderMode = true;
        app->videoOut = vo;
        app->stats = Stats{};  // 每关视频独立：鱼食 0 起，最高关不限制
        app->stats.highestLevel = 999;
        if (const char* el = getenv("DDPLY_ENDLEVEL"); el && el[0]) {
            app->endLevel = std::atoi(el);  // 连录多关：过关自动推进
        } else {
            app->noAdvance = true;  // 单关：过关定格，由 captureFrame 计时收尾
        }
    }
#endif
    SDL_Log("init: v%s startLv=%d highest=%d", APP_VERSION, startLv, app->stats.highestLevel);
#ifndef __EMSCRIPTEN__
    if (app->renderMode) {
        uint32_t seed = pickWinnableSeed(startLv);
        SDL_Log("record: level %d winnable seed=%u", startLv, seed);
        app->game.startLevel(startLv, seed);
    } else
#endif
    app->game.startLevel(startLv);
    app->refreshLayout();
    if (!app->stats.tutorialSeen && app->stats.highestLevel <= 1) {
        app->stats.tutorialSeen = true;
        saveStats(app->stats);
    }
    return SDL_APP_CONTINUE;
}

SDL_AppResult SDL_AppEvent(void* appstate, SDL_Event* event) {
    App* app = static_cast<App*>(appstate);
    switch (event->type) {
        case SDL_EVENT_QUIT:
            return SDL_APP_SUCCESS;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
            if (event->button.button == SDL_BUTTON_LEFT) {
                SDL_ConvertEventToRenderCoordinates(app->sdl, event);
                app->click(event->button.x, event->button.y);
                app->dirty = true;
            }
            break;
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (event->button.button == SDL_BUTTON_LEFT) {
                SDL_ConvertEventToRenderCoordinates(app->sdl, event);
                app->release(event->button.x, event->button.y);
                app->dirty = true;
            }
            break;
        case SDL_EVENT_MOUSE_MOTION:
            if (app->pressOnPiece) {
                SDL_ConvertEventToRenderCoordinates(app->sdl, event);
                app->dragMove(event->motion.x, event->motion.y);
            }
            break;
        // 触摸：tfinger 是归一化坐标——换算到渲染逻辑空间（backing/scale），
        // 否则 Retina 上坐标大 3 倍全部落空。浏览器兼容鼠标事件已被
        // preventDefault 抑制 + SDL 触摸鼠标模拟已关，不会双发。
        case SDL_EVENT_FINGER_DOWN: {
            int w = 0, h = 0;
            SDL_GetWindowSizeInPixels(app->window, &w, &h);
            float sc = SDL_GetWindowDisplayScale(app->window);
            if (sc < 1) sc = 1;
            app->click(event->tfinger.x * w / sc, event->tfinger.y * h / sc);
            app->dirty = true;
            break;
        }
        case SDL_EVENT_FINGER_UP: {
            int w = 0, h = 0;
            SDL_GetWindowSizeInPixels(app->window, &w, &h);
            float sc = SDL_GetWindowDisplayScale(app->window);
            if (sc < 1) sc = 1;
            app->release(event->tfinger.x * w / sc, event->tfinger.y * h / sc);
            app->dirty = true;
            break;
        }
        case SDL_EVENT_FINGER_MOTION: {
            if (app->pressOnPiece) {
                int w = 0, h = 0;
                SDL_GetWindowSizeInPixels(app->window, &w, &h);
                float sc = SDL_GetWindowDisplayScale(app->window);
                if (sc < 1) sc = 1;
                app->dragMove(event->tfinger.x * w / sc, event->tfinger.y * h / sc);
            }
            break;
        }
        case SDL_EVENT_WINDOW_RESIZED:
            app->syncWindow();
            break;
        case SDL_EVENT_KEY_DOWN: {
            SDL_Keycode k = event->key.key;
            if (k == SDLK_A) {
                app->autoplay = !app->autoplay;
                app->autoplayTimer = 0;
            }
            else if (k == SDLK_R) app->startLevel(app->game.levelNum);
            else if (k == SDLK_H) app->showHint();
            else if (k == SDLK_S) app->manualShuffle();
            else if (k == SDLK_M) {
                app->stats.muted = !app->stats.muted;
                app->audio.setMuted(app->stats.muted);
                app->persistStats();
            } else if (k == SDLK_RIGHTBRACKET && app->game.levelNum < app->stats.highestLevel)
                app->startLevel(app->game.levelNum + 1);
            else if (k == SDLK_LEFTBRACKET && app->game.levelNum > 1)
                app->startLevel(app->game.levelNum - 1);
            app->dirty = true;
            break;
        }
        default:
            break;
    }
    return SDL_APP_CONTINUE;
}

SDL_AppResult SDL_AppIterate(void* appstate) {
    App* app = static_cast<App*>(appstate);
    app->tick();
    return SDL_APP_CONTINUE;
}

void SDL_AppQuit(void* appstate, SDL_AppResult) {
    App* app = static_cast<App*>(appstate);
    saveStats(app->stats);
    app->audio.shutdown();
    app->rr.shutdown();
    SDL_DestroyCursor(app->curArrow);
    SDL_DestroyCursor(app->curHand);
    SDL_DestroyRenderer(app->sdl);
    SDL_DestroyWindow(app->window);
    delete app;
    SDL_Quit();
}
