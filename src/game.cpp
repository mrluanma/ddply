#include "game.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "levels_data.h"

// ---------------------------------------------------------------------------
// 关卡参数（原版在服务端，按关卡数生成近似值）
// ---------------------------------------------------------------------------

LevelSpec getLevelSpec(int level) {
    if (level < 1) level = 1;
    LevelSpec s{};
    s.layoutId = (level - 1) % 70;
    // 方向按关卡轮换，增加变化（原版 directionType 服务端下发，已不可考）。
    // 前几关用最直觉的向下/不动，后面逐渐加入花式方向。
    // 用户确认：不要滑动补位——棋子原地消除，空洞保持（经典连连看）。
    // 滑动机制代码保留，如需恢复按关卡编排 moveType 即可。
    s.moveType = MoveType::None;
    // 视频版第2关即有 30+ 种图标同盘。种类数随关卡 20→30 递增
    // 难度提升（用户确认）：每个图标最多出现 4 次（2 对）。满盘 140 格=70 对，
    // 需要至少 35 种图标才能摆下——种类数整体上移（上限 40=贴图总数）
    s.numKinds = level < 3 ? 35 : (level < 10 ? 38 : 40);
    // 布局自带火箭格或后期关卡给 1-2 对火箭
    int rocketCells = 0;
    for (int r = 0; r < kRows; ++r)
        for (int c = 0; c < kCols; ++c)
            if (kLevelGrid[s.layoutId][r][c] == 2) rocketCells++;
    // 布局自带火箭格时不再额外加；没有的关卡 8 起每 5 关 1 对
    s.rocketPairs = 0;
    if (rocketCells == 0 && level >= 8 && level % 5 == 0) s.rocketPairs = 1;
    s.maxShuffles = 3;
    return s;
}

// ---------------------------------------------------------------------------
// 连通判定（移植 LinkGenerate.canEliminate）
// ---------------------------------------------------------------------------

bool Game::straightClear(int r1, int c1, int r2, int c2) const {
    if (r1 == r2) {
        int lo = std::min(c1, c2), hi = std::max(c1, c2);
        for (int c = lo + 1; c < hi; ++c)
            if (board[r1][c].word != 0) return false;
        return true;
    }
    if (c1 == c2) {
        int lo = std::min(r1, r2), hi = std::max(r1, r2);
        for (int r = lo + 1; r < hi; ++r)
            if (board[r][c1].word != 0) return false;
        return true;
    }
    return false;
}

bool Game::oneCornerClear(int r1, int c1, int r2, int c2) const {
    // 拐角 (r1,c2) 或 (r2,c1)
    if (board[r1][c2].word == 0 && straightClear(r1, c1, r1, c2) && straightClear(r1, c2, r2, c2))
        return true;
    if (board[r2][c1].word == 0 && straightClear(r1, c1, r2, c1) && straightClear(r2, c1, r2, c2))
        return true;
    return false;
}

bool Game::twoCornerClear(int r1, int c1, int r2, int c2) const {
    // 水平扫描：中间行 r，路径 (r1,c1)->(r,c1)->(r,c2)->(r2,c2)。
    // 连线必须全程在棋盘内——原版不允许绕行外圈。
    for (int r = 1; r <= kRows; ++r) {
        if (r == r1 || r == r2) continue;
        if (board[r][c1].word == 0 && board[r][c2].word == 0 &&
            straightClear(r1, c1, r, c1) && straightClear(r, c1, r, c2) &&
            straightClear(r, c2, r2, c2))
            return true;
    }
    // 垂直扫描：中间列 c
    for (int c = 1; c <= kCols; ++c) {
        if (c == c1 || c == c2) continue;
        if (board[r1][c].word == 0 && board[r2][c].word == 0 &&
            straightClear(r1, c1, r1, c) && straightClear(r1, c, r2, c) &&
            straightClear(r2, c, r2, c2))
            return true;
    }
    return false;
}

bool Game::canEliminate(int r1, int c1, int r2, int c2) const {
    const Cell& a = board[r1][c1];
    const Cell& b = board[r2][c2];
    if (a.word != b.word || a.word <= 0 || b.word <= 0) return false;
    if (r1 == r2 && c1 == c2) return false;
    // 用户确认：只有直线方向（同行/同列无遮挡）可消，不允许折弯
    return straightClear(r1, c1, r2, c2);
}

// 重建连通路径（含两端点）。与 canEliminate 同构但记录拐角。
std::vector<Pos> Game::eliminatePath(int r1, int c1, int r2, int c2, bool& ok) const {
    ok = false;
    if (!canEliminate(r1, c1, r2, c2)) return {};
    ok = true;
    Pos p1{r1, c1}, p2{r2, c2};
    if (straightClear(r1, c1, r2, c2)) return {p1, p2};
    if (board[r1][c2].word == 0 && straightClear(r1, c1, r1, c2) && straightClear(r1, c2, r2, c2))
        return {p1, {r1, c2}, p2};
    if (board[r2][c1].word == 0 && straightClear(r1, c1, r2, c1) && straightClear(r2, c1, r2, c2))
        return {p1, {r2, c1}, p2};
    // 两拐：找最短路径（遍历中间行/列，取总长度最小者）
    std::vector<Pos> best;
    int bestLen = 1 << 30;
    auto consider = [&](std::vector<Pos> path) {
        int len = 0;
        for (size_t i = 1; i < path.size(); ++i)
            len += std::abs(path[i].r - path[i - 1].r) + std::abs(path[i].c - path[i - 1].c);
        if (len < bestLen) {
            bestLen = len;
            best = std::move(path);
        }
    };
    for (int r = 1; r <= kRows; ++r) {
        if (r == r1 || r == r2) continue;
        if (board[r][c1].word == 0 && board[r][c2].word == 0 &&
            straightClear(r1, c1, r, c1) && straightClear(r, c1, r, c2) &&
            straightClear(r, c2, r2, c2))
            consider({p1, {r, c1}, {r, c2}, p2});
    }
    for (int c = 1; c <= kCols; ++c) {
        if (c == c1 || c == c2) continue;
        if (board[r1][c].word == 0 && board[r2][c].word == 0 &&
            straightClear(r1, c1, r1, c) && straightClear(r1, c, r2, c) &&
            straightClear(r2, c, r2, c2))
            consider({p1, {r1, c}, {r2, c}, p2});
    }
    return best;
}

// ---------------------------------------------------------------------------
// 障碍波及：消除点四邻的冰/藤蔓/翻转格受击
// ---------------------------------------------------------------------------

void Game::hitObstaclesAround(Pos p, EliminateResult& res) {
    static const int kDr[] = {-1, 1, 0, 0};
    static const int kDc[] = {0, 0, -1, 1};
    for (int d = 0; d < 4; ++d) {
        int r = p.r + kDr[d], c = p.c + kDc[d];
        if (r < 0 || r >= kBR || c < 0 || c >= kBC) continue;
        Cell& cell = board[r][c];
        CellType from = cell.type;
        CellType to = from;
        bool hit = false;
        switch (from) {
            case CellType::Ice1: to = CellType::Ice2; hit = true; break;
            case CellType::Ice2: to = CellType::Ice3; hit = true; break;
            case CellType::Ice3:
                to = CellType::Empty;  // 碎裂消失
                hit = true;
                break;
            case CellType::Vine:
            case CellType::Flip:
                to = CellType::Normal;
                hit = true;
                break;
            default:
                break;
        }
        if (hit) {
            // 去重：同一格一次消除只受击一次
            bool dup = false;
            for (auto& h : res.obstacleHits)
                if (h.pos.r == r && h.pos.c == c) dup = true;
            if (!dup) {
                res.obstacleHits.push_back({{r, c}, from, to});
                cell.type = to;
                if (to == CellType::Empty) cell.word = 0;  // 冰碎了 → 空洞
            }
        }
    }
}

// ---------------------------------------------------------------------------
// 消除
// ---------------------------------------------------------------------------

EliminateResult Game::eliminate(int r1, int c1, int r2, int c2, uint64_t nowMs) {
    EliminateResult res;
    res.a = {r1, c1};
    res.b = {r2, c2};
    res.word = board[r1][c1].word;
    bool ok = false;
    res.path = eliminatePath(r1, c1, r2, c2, ok);

    // 连击统计
    if (nowMs - lastEliminateMs < 5000)
        comboCount++;
    else
        comboCount = 0;
    lastEliminateMs = nowMs;

    // 火箭身份单一权威=word（用户确认修 type 双重判定 bug）：洗牌只重洗 word，
    // 动物 word 流入火箭格后 type 残留 RocketCell——若按 type 判定会画出/轰出幻影火箭
    bool rocket = board[r1][c1].word == kWordRocket;
    res.isRocketPair = rocket;

    // 波及障碍（两个端点各自的四邻）
    hitObstaclesAround(res.a, res);
    hitObstaclesAround(res.b, res);

    // 移除两子
    board[r1][c1] = Cell{};
    board[r2][c2] = Cell{};
    piecesLeft -= 2;

    // 火箭配对：随机炸掉最多 4 对（含藤蔓/翻转格棋子）
    if (rocket) {
        for (int k = 0; k < 4; ++k) {
            // 收集剩余棋子的配对
            std::vector<Pos> pieces;
            for (int r = 1; r <= kRows; ++r)
                for (int c = 1; c <= kCols; ++c)
                    if (board[r][c].isPiece()) pieces.push_back({r, c});
            if (pieces.size() < 2) break;
            // 按 word 分组随机选一对
            for (int attempt = 0; attempt < 40; ++attempt) {
                Pos x = pieces[rng.bounded(pieces.size())];
                std::vector<Pos> mates;
                for (const Pos& p : pieces)
                    if (p != x && board[p.r][p.c].word == board[x.r][x.c].word) mates.push_back(p);
                if (mates.empty()) continue;
                Pos y = mates[rng.bounded(mates.size())];
                res.rocketVictims.push_back({x, y});
                hitObstaclesAround(x, res);
                hitObstaclesAround(y, res);
                board[x.r][x.c] = Cell{};
                board[y.r][y.c] = Cell{};
                piecesLeft -= 2;
                break;
            }
        }
    }
    return res;
}

// ---------------------------------------------------------------------------
// 滑动补位（9 种方向；棋子滑入 Empty 空洞，障碍/冰/磁铁锁定不动）
// ---------------------------------------------------------------------------

bool Game::cellCanMove(int r, int c) const {
    const Cell& cell = board[r][c];
    if (cell.word == 0) return false;
    switch (cell.type) {
        case CellType::Stone:
        case CellType::Magnet:
        case CellType::Ice1:
        case CellType::Ice2:
        case CellType::Ice3:
        case CellType::Vine:  // 藤蔓锁住棋子，解开前不可移动
            return false;
        default:
            break;
    }
    // 磁铁吸住四邻
    static const int kDr[] = {-1, 1, 0, 0};
    static const int kDc[] = {0, 0, -1, 1};
    for (int d = 0; d < 4; ++d) {
        int nr = r + kDr[d], nc = c + kDc[d];
        if (nr >= 0 && nr < kBR && nc >= 0 && nc < kBC && board[nr][nc].type == CellType::Magnet)
            return false;
    }
    return true;
}

std::vector<SlideMove> Game::slideStep() {
    // 记录移动前的位置快照，滑动后反推移动列表（表现层动画用）
    std::vector<SlideMove> moves;
    // 用 word+type 快照难以一一对应（同 word 有两张），逐格记录 moving 来源即可：
    // 简单起见按 slideDir 方向直接推导 —— 这里重做单趟并记录。
    auto record = [&](int dr, int dc, int rStart, int rEnd, int rStep, int cStart, int cEnd,
                      int cStep) {
        for (int r = rStart; r != rEnd; r += rStep) {
            for (int c = cStart; c != cEnd; c += cStep) {
                if (!cellCanMove(r, c)) continue;
                int tr = r, tc = c;
                for (;;) {
                    int nr = tr + dr, nc = tc + dc;
                    if (nr < 1 || nr > kRows || nc < 1 || nc > kCols) break;
                    if (board[nr][nc].type != CellType::Empty) break;
                    tr = nr;
                    tc = nc;
                }
                if (tr != r || tc != c) {
                    moves.push_back({{r, c}, {tr, tc}});
                    board[tr][tc] = board[r][c];
                    board[r][c] = Cell{};
                }
            }
        }
    };

    switch (moveType) {
        case MoveType::Left:
            record(0, -1, 1, kRows + 1, 1, 1, kCols + 1, 1);
            break;
        case MoveType::Right:
            record(0, 1, 1, kRows + 1, 1, kCols, 0, -1);
            break;
        case MoveType::Up:
            record(-1, 0, 1, kRows + 1, 1, 1, kCols + 1, 1);
            break;
        case MoveType::Down:
            record(1, 0, kRows, 0, -1, 1, kCols + 1, 1);
            break;
        case MoveType::MidToLeftRight: {
            // 左半向左滑，右半向右滑
            int mid = kCols / 2;
            for (int c = 1; c <= mid; ++c) record(0, -1, 1, kRows + 1, 1, c, c + 1, 1);
            for (int c = kCols; c > mid; --c) record(0, 1, 1, kRows + 1, 1, c, c + 1, 1);
            break;
        }
        case MoveType::MidToUpDown: {
            int mid = kRows / 2;
            for (int r = 1; r <= mid; ++r) record(-1, 0, r, r + 1, 1, 1, kCols + 1, 1);
            for (int r = kRows; r > mid; --r) record(1, 0, r, r + 1, 1, 1, kCols + 1, 1);
            break;
        }
        case MoveType::LeftRightToMid: {
            int mid = kCols / 2;
            // 左半向右（向中），右半向左（向中）
            for (int c = mid; c >= 1; --c) record(0, 1, 1, kRows + 1, 1, c, c + 1, 1);
            for (int c = mid + 1; c <= kCols; ++c) record(0, -1, 1, kRows + 1, 1, c, c + 1, 1);
            break;
        }
        case MoveType::UpDownToMid: {
            int mid = kRows / 2;
            for (int r = mid; r >= 1; --r) record(1, 0, r, r + 1, 1, 1, kCols + 1, 1);
            for (int r = mid + 1; r <= kRows; ++r) record(-1, 0, r, r + 1, 1, 1, kCols + 1, 1);
            break;
        }
        case MoveType::None:
        default:
            break;
    }
    return moves;
}

bool Game::slideNeeded() const {
    // 有空洞且存在可滑入它的棋子时即为需要（粗略：有 Empty 内格且有可动棋子）
    return moveType != MoveType::None;
}

// ---------------------------------------------------------------------------
// 提示与重排
// ---------------------------------------------------------------------------

bool Game::findPair(Pos& a, Pos& b) const {
    for (int r1 = 1; r1 <= kRows; ++r1)
        for (int c1 = 1; c1 <= kCols; ++c1) {
            if (!board[r1][c1].isPiece()) continue;
            for (int r2 = r1; r2 <= kRows; ++r2)
                for (int c2 = 1; c2 <= kCols; ++c2) {
                    if (r2 == r1 && c2 <= c1) continue;
                    if (canEliminate(r1, c1, r2, c2)) {
                        a = {r1, c1};
                        b = {r2, c2};
                        return true;
                    }
                }
        }
    return false;
}

int Game::countPairs(int limit) const {
    int n = 0;
    for (int r1 = 1; r1 <= kRows; ++r1)
        for (int c1 = 1; c1 <= kCols; ++c1) {
            if (!board[r1][c1].isPiece()) continue;
            for (int r2 = r1; r2 <= kRows; ++r2)
                for (int c2 = 1; c2 <= kCols; ++c2) {
                    if (r2 == r1 && c2 <= c1) continue;
                    if (canEliminate(r1, c1, r2, c2) && ++n >= limit) return n;
                }
        }
    return n;
}

void Game::findAllPairs(std::vector<std::pair<Pos, Pos>>& out, int limit) const {
    for (int r1 = 1; r1 <= kRows && (int)out.size() < limit; ++r1)
        for (int c1 = 1; c1 <= kCols; ++c1) {
            if (!board[r1][c1].isPiece()) continue;
            for (int r2 = r1; r2 <= kRows; ++r2)
                for (int c2 = 1; c2 <= kCols; ++c2) {
                    if (r2 == r1 && c2 <= c1) continue;
                    if (canEliminate(r1, c1, r2, c2)) {
                        out.push_back({{r1, c1}, {r2, c2}});
                        if ((int)out.size() >= limit) return;
                    }
                }
        }
}

// 洗牌/摆子的质量门槛：当前局面至少应有这么多可选对子。
// 无滑动补位规则下连通性稀缺，只保证"存在一对"会频繁死局——
// 用户实测每把都死局。门槛按剩余对数缩放，残局放宽。
static int pairQualityThreshold(int pieces) {
    int pairs = pieces / 2;
    if (pairs >= 12) return 4;
    if (pairs >= 6) return 3;
    return 1;
}

void Game::decayObstacles() {
    // 死局重排时的松动效果（软锁保险）：冰层受击降级、藤蔓解锁。
    // 无滑动规则下冰层/藤蔓可能因邻子消完而永远无法解除，衰减保证局面必有进展。
    for (int r = 1; r <= kRows; ++r)
        for (int c = 1; c <= kCols; ++c) {
            Cell& cell = board[r][c];
            switch (cell.type) {
                // 与受击递进一致：Ice1→Ice2→Ice3→碎裂
                case CellType::Ice1: cell.type = CellType::Ice2; break;
                case CellType::Ice2: cell.type = CellType::Ice3; break;
                case CellType::Ice3:
                    cell.type = CellType::Empty;
                    cell.word = 0;
                    break;
                case CellType::Vine:
                    cell.type = CellType::Normal;  // 藤蔓解除，棋子恢复可动
                    break;
                default: break;
            }
        }
}

void Game::shuffle() {
    // 收集可动棋子（Normal/Flip/Rocket 棋子）的 word
    std::vector<Pos> slots;
    std::vector<int> words;
    for (int r = 1; r <= kRows; ++r)
        for (int c = 1; c <= kCols; ++c) {
            const Cell& cell = board[r][c];
            if (!cell.isPiece()) continue;
            if (!cellCanMove(r, c)) continue;
            slots.push_back({r, c});
            words.push_back(cell.word);
        }
    if (slots.empty()) return;

    // 终局聚拢撒放（用户确认方案A）：稀疏残局（≤40 子）时原位洗牌救不了死局——
    // 残子困在固定位置、任何排列都可能无对（结构性死局的微观机制：
    // 配不上对的棋子事实钉死，被挡对子永封）。改为把棋子聚拢撒到棋盘上
    // 连续的空格段——紧密排列天然大量直线对。密集中盘仍用原位置换（扰动小）
    if ((int)slots.size() <= 40) {
        // 可入格：棋盘内、非障碍、无藤蔓锁定子的格子（空格+可动子现位）
        std::vector<Pos> cells;
        for (int r = 1; r <= kRows; ++r)
            for (int c = 1; c <= kCols; ++c) {
                const Cell& cell = board[r][c];
                if (!inBoard[r][c]) continue;
                if (cell.word < 0) continue;                          // 障碍（含冰）
                if (cell.word > 0 && !cellCanMove(r, c)) continue;    // 藤蔓锁定子原地不动
                cells.push_back({r, c});
            }
        if ((int)cells.size() >= (int)words.size()) {
            // 先把可动子从原位取出
            for (const Pos& p : slots) board[p.r][p.c].word = 0;
            // best-of-60：随机连续段（reading order 序列里取连续 N 格，环绕）
            // + 随机词序，取可消对最多的撒法
            int n = (int)cells.size(), need = (int)words.size();
            std::vector<Pos> bestPos;
            std::vector<int> bestWords;
            int bestScore = -1;
            for (int attempt = 0; attempt < 60; ++attempt) {
                int start = (int)rng.bounded((uint64_t)n);
                std::vector<int> w = words;
                for (int i = (int)w.size() - 1; i > 0; --i) {
                    int j = (int)rng.bounded((uint64_t)(i + 1));
                    std::swap(w[i], w[j]);
                }
                std::vector<Pos> pos;
                for (int i = 0; i < need; ++i) pos.push_back(cells[(start + i) % n]);
                for (int i = 0; i < need; ++i) board[pos[i].r][pos[i].c].word = w[i];
                int sc = countPairs(999);
                for (int i = 0; i < need; ++i) board[pos[i].r][pos[i].c].word = 0;  // 复原试错
                if (sc > bestScore) {
                    bestScore = sc;
                    bestPos = pos;
                    bestWords = w;
                }
            }
            // 最优撒法落定；空壳格（type 被消除抹成 Empty）补回 Normal
            for (int i = 0; i < need; ++i) {
                Cell& tc = board[bestPos[i].r][bestPos[i].c];
                tc.word = bestWords[i];
                if (tc.type == CellType::Empty) tc.type = CellType::Normal;
            }
            shuffleCount++;
            return;
        }
        // 可入格不足（理论不发生：可动子现位即可入）——落到原位置换兜底
    }

    // 密集局面：原位置换，直到有解
    for (int attempt = 0; attempt < 500; ++attempt) {
        for (int i = (int)words.size() - 1; i > 0; --i) {
            int j = (int)rng.bounded((uint64_t)(i + 1));
            std::swap(words[i], words[j]);
        }
        for (size_t i = 0; i < slots.size(); ++i)
            board[slots[i].r][slots[i].c].word = words[i];
        // 质量门槛：前 350 次要求足够多可选对子，之后放宽到"有解即可"
        int need = attempt < 350 ? pairQualityThreshold((int)slots.size()) : 1;
        if (countPairs(need) >= need) {
            shuffleCount++;
            return;
        }
    }
    shuffleCount++;
}

// ---------------------------------------------------------------------------
// 关卡生成（移植 generateMap：严格配对 + 有解保证）
// ---------------------------------------------------------------------------

void Game::startLevel(int level, uint32_t customSeed) {
    if (level < 1) level = 1;
    LevelSpec spec = getLevelSpec(level);
    levelNum = level;
    moveType = spec.moveType;
    numKinds = spec.numKinds;
    maxShuffles = spec.maxShuffles;
    shuffleCount = 0;
    comboCount = 0;
    piecesLeft = 0;

    seed = customSeed ? customSeed : (uint32_t)(rng.next() >> 32) ^ (uint32_t)rng.next();
    rng.seed((uint64_t)seed * 2654435761u + (uint64_t)level * 97u);

    // 清空棋盘（含边框）
    for (int r = 0; r < kBR; ++r)
        for (int c = 0; c < kBC; ++c) board[r][c] = Cell{};

    const uint8_t(*grid)[kCols] = kLevelGrid[spec.layoutId];

    // 统计棋子槽位数（Normal/Flip/Vine/Pair——火箭格预填不占槽，冰/石等障碍不占槽）。
    // 槽位必须为偶数才能严格配对；奇数时在填充阶段随机留空一格（防御异常掩码）。
    int fillable = 0;
    for (int r = 0; r < kRows; ++r)
        for (int c = 0; c < kCols; ++c) {
            uint8_t v = grid[r][c];
            if (v == 1 || v == 3 || v == 9 || v == 11) fillable++;
        }
    int slotsEven = fillable & ~1;  // 偶数化

    // 构建配对牌堆：每种动物 groups 对，总量严格匹配槽位偶数
    int pairs = slotsEven / 2;
    std::vector<int> deck;  // 每个元素是一张牌（word），每种两两相邻后再洗牌位置
    // 火箭先行（word 9002 的对子）
    for (int i = 0; i < spec.rocketPairs; ++i) {
        deck.push_back(kWordRocket);
        deck.push_back(kWordRocket);
    }
    int animalPairs = pairs - spec.rocketPairs;
    // 对子随机分配到各 word——每个图标最多 2 对（4 张，用户确认的难度规则）。
    // 保证每种至少一对；超出部分只从未达上限的种类里选
    std::vector<int> kinds;
    for (int k = 0; k < spec.numKinds; ++k) kinds.push_back(k + 1);  // word 1..numKinds
    std::vector<int> pairCount(spec.numKinds + 1, 0);
    for (int i = 0; i < animalPairs; ++i) {
        int w = -1;
        if (i < spec.numKinds) {
            w = kinds[i];
        } else {
            std::vector<int> avail;
            for (int k2 = 0; k2 < spec.numKinds; ++k2)
                if (pairCount[kinds[k2]] < 2) avail.push_back(kinds[k2]);
            if (avail.empty()) break;  // 种类容量用尽（numKinds 设计已保证不发生）
            w = avail[rng.bounded((uint64_t)avail.size())];
        }
        pairCount[w]++;
        deck.push_back(w);
        deck.push_back(w);
    }

    // 500 次尝试摆出可解地图
    for (int attempt = 0; attempt < 500; ++attempt) {
        // 重置
        for (int r = 0; r < kBR; ++r)
            for (int c = 0; c < kBC; ++c) board[r][c] = Cell{};

        // 障碍/火箭格落位，收集待填普通格
        std::vector<Pos> slots;
        for (int r = 0; r < kBR; ++r)
            for (int c = 0; c < kBC; ++c) inBoard[r][c] = false;
        for (int r = 0; r < kRows; ++r) {
            for (int c = 0; c < kCols; ++c) {
                int br = r + 1, bc = c + 1;
                uint8_t v = grid[r][c];
                // 用户确认：关卡不要空洞——空位全部按普通格填满
                if (v == 0) v = 1;
                if (v != 0) inBoard[br][bc] = true;
                switch ((CellType)v) {
                    case CellType::Normal:
                    case CellType::Flip:
                    case CellType::Vine:
                        slots.push_back({br, bc});
                        break;
                    case CellType::RocketCell:
                        board[br][bc] = {kWordRocket, CellType::RocketCell};
                        break;
                    case CellType::Stone:
                    case CellType::Ice1:
                    case CellType::Ice2:
                    case CellType::Ice3:
                    case CellType::Wood:
                    case CellType::Magnet:
                        board[br][bc] = {-(int)v, (CellType)v};
                        break;
                    case CellType::Pair:
                        slots.push_back({br, bc});  // 原版：直接预填最后一张牌，type 变 Normal
                        break;
                    default:
                        break;  // Empty 留空
                }
            }
        }

        // 洗牌牌堆并填入 slots（注意 slots 数可能与 deck 数不一致：火箭格已占位）
        std::vector<int> pile = deck;
        // 如果牌堆超出 slot 数，裁掉多余的尾巴（保持成对）；不足则补普通对子
        while ((int)pile.size() > (int)slots.size()) {
            pile.pop_back();
            pile.pop_back();
        }
        while ((int)pile.size() < (int)slots.size()) {
            // 补牌同样遵守每图标最多 2 对的上限
            std::vector<int> avail;
            for (int k2 = 0; k2 < spec.numKinds; ++k2)
                if (pairCount[kinds[k2]] < 2) avail.push_back(kinds[k2]);
            if (avail.empty()) break;
            int w = avail[rng.bounded((uint64_t)avail.size())];
            pairCount[w]++;
            pile.push_back(w);
            pile.push_back(w);
        }
        // 洗牌（Fisher-Yates）后顺序填充 —— 两张相同牌随机分布
        for (int i = (int)pile.size() - 1; i > 0; --i) {
            int j = (int)rng.bounded((uint64_t)(i + 1));
            std::swap(pile[i], pile[j]);
        }
        // slots 也洗牌后填充
        for (int i = (int)slots.size() - 1; i > 0; --i) {
            int j = (int)rng.bounded((uint64_t)(i + 1));
            std::swap(slots[i], slots[j]);
        }
        // 槽位比牌多时（掩码奇数槽）跳过最后一个槽留空；绝不越界读 pile
        size_t fillN = std::min(slots.size(), pile.size());
        for (size_t i = 0; i < fillN; ++i) {
            Pos p = slots[i];
            int w = pile[i];
            CellType t = (CellType)grid[p.r - 1][p.c - 1];
            if (t == CellType::Pair) t = CellType::Normal;
            if (w == kWordRocket) t = CellType::RocketCell;
            board[p.r][p.c] = {w, t};
        }
        // 多余槽位留空（type 置 Empty 避免渲染垫子/参与逻辑）
        for (size_t i = fillN; i < slots.size(); ++i)
            board[slots[i].r][slots[i].c] = Cell{};

        // 质量门槛与洗牌一致：前 350 次尝试要求多对可选，之后放宽
        int need = attempt < 350 ? pairQualityThreshold((int)slots.size()) : 1;
        if (countPairs(need) >= need) break;
    }

    // 统计棋子数
    totalPieces = 0;
    for (int r = 1; r <= kRows; ++r)
        for (int c = 1; c <= kCols; ++c)
            if (board[r][c].word > 0) totalPieces++;
    piecesLeft = totalPieces;
}

// ---------------------------------------------------------------------------
// 整块拖动（移植原版：按住棋子拖行/列，连续棋块整体移动，松手吸附空格）
// ---------------------------------------------------------------------------

DragInfo Game::computeDrag(int r, int c, int dr, int dc) const {
    DragInfo info;
    info.dr = dr;
    info.dc = dc;
    if (!board[r][c].isPiece() || !cellCanMove(r, c)) return info;

    // 推箱规则（用户确认）：只有被拖棋子前方（拖动正方向）的连续棋子
    // 跟随移动，后方的棋子不加入链——它们原地不动并成为后退的阻挡
    info.grabbedIdx = 0;
    info.chain.push_back({r, c});
    for (int k = 1;; ++k) {
        int nr = r + dr * k, nc = c + dc * k;
        if (nr < 1 || nr > kRows || nc < 1 || nc > kCols) break;
        if (!board[nr][nc].isPiece() || !cellCanMove(nr, nc)) break;
        info.chain.push_back({nr, nc});
    }

    // 可移动范围：从链两端向外数连续空格（原版 isValidPosition 只查矩形
    // 边界——空格不论成因皆可入，否则满盘开局时拖动机制完全锁死）
    auto countEmpty = [&](int sr, int sc, int er, int ec) {
        int n = 0;
        int cr = sr + er, cc = sc + ec;
        while (cr >= 1 && cr <= kRows && cc >= 1 && cc <= kCols && board[cr][cc].word == 0) {
            ++n;
            cr += er;
            cc += ec;
        }
        return n;
    };
    const Pos& tail = info.chain.back();
    info.maxFwd = countEmpty(tail.r, tail.c, dr, dc);
    info.maxBwd = countEmpty(r, c, -dr, -dc);  // 从被拖子向后数（链外空格）
    return info;
}

bool Game::applyDrag(DragInfo& info, int steps, Pos* elimA, Pos* elimB, std::vector<Pos>* allCands) {
    if (info.chain.empty() || steps == 0) return false;
    if (steps > info.maxFwd || -steps > info.maxBwd) return false;
    return applyDragInternal(info, steps, true, elimA, elimB, allCands);
}

// 移动链并验证：移动后链上至少一个棋子能与同 word 棋子连通消除，否则回退。
// requireMatch=false 时无条件移动（内部/测试用）。
bool Game::applyDragInternal(DragInfo& info, int steps, bool requireMatch, Pos* elimA, Pos* elimB, std::vector<Pos>* allCands) {
    // 目标格必须都在棋盘内且为空或属于链本身
    auto inChain = [&](int r, int c) {
        for (const Pos& p : info.chain)
            if (p.r == r && p.c == c) return true;
        return false;
    };
    for (const Pos& p : info.chain) {
        int tr = p.r + info.dr * steps, tc = p.c + info.dc * steps;
        if (tr < 1 || tr > kRows || tc < 1 || tc > kCols) return false;
        if (board[tr][tc].word != 0 && !inChain(tr, tc)) return false;
    }
    // 先取出链上棋子，再放回偏移位置（藤蔓/翻转等格子类型留在原地，只移动棋子 word 与格类型绑定关系）
    struct Moved {
        int word;
        CellType type;
    };
    std::vector<Moved> pieces;
    pieces.reserve(info.chain.size());
    for (const Pos& p : info.chain) {
        pieces.push_back({board[p.r][p.c].word, board[p.r][p.c].type});
        board[p.r][p.c] = Cell{};
    }
    for (size_t i = 0; i < info.chain.size(); ++i) {
        int tr = info.chain[i].r + info.dr * steps;
        int tc = info.chain[i].c + info.dc * steps;
        board[tr][tc].word = pieces[i].word;
        board[tr][tc].type = pieces[i].type;
    }

    if (requireMatch) {
        // 原版规则（Level02Ctl.testCanEliminate）：只检测被抓住的棋子——
        // 它在新位置沿四个方向的直线上，最近的棋子（视线无遮挡，可跨空洞/空格）
        // 若有同词者即配对成功。注意不是折线连通判定：拖动奖励的是直线对齐。
        // 收集全部 4 方向的候选配对（每方向至多一个：视线内最近棋子）。
        // 多于一个候选时由上层让玩家选择消哪边（用户确认）
        std::vector<Pos> cands;
        const Pos& gp = info.chain[info.grabbedIdx];
        int gr = gp.r + info.dr * steps, gc = gp.c + info.dc * steps;
        int w = board[gr][gc].word;
        if (w > 0) {
            static const int kDr4[] = {-1, 1, 0, 0};
            static const int kDc4[] = {0, 0, -1, 1};
            for (int d = 0; d < 4; ++d) {
                for (int k = 1;; ++k) {
                    int nr = gr + kDr4[d] * k, nc = gc + kDc4[d] * k;
                    if (nr < 1 || nr > kRows || nc < 1 || nc > kCols) break;
                    const Cell& cell = board[nr][nc];
                    if (cell.word == 0 && !cell.isObstacle()) continue;  // 空格/孔洞穿过
                    if (cell.isObstacle()) break;                        // 障碍墙遮挡
                    if (nr == gr && nc == gc) continue;
                    if (cell.word == w) cands.push_back({nr, nc});
                    break;  // 遇到任意棋子即停（视线被挡）
                }
            }
        }
        bool anyMatch = !cands.empty();
        if (anyMatch) {
            if (elimA) *elimA = {gr, gc};
            if (elimB) *elimB = cands[0];
            if (allCands) *allCands = cands;
        }
        if (!anyMatch) {
            // 回退原位（反向移动不验证）
            DragInfo rev;
            rev.dr = info.dr;
            rev.dc = info.dc;
            for (const Pos& p : info.chain)
                rev.chain.push_back({p.r + info.dr * steps, p.c + info.dc * steps});
            rev.maxFwd = info.maxBwd;
            rev.maxBwd = info.maxFwd;
            applyDragInternal(rev, -steps, false, nullptr, nullptr);
            return false;
        }
    }
    return true;
}
