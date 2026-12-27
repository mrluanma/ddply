// 对对碰乐园 rules engine — 连连看变体（配对消除 + 滑动补位）。
// SDL-independent, testable in plain C++.
//
// 核心规则（逆向自原版 Level02Ctl/LinkGenerate）：
// - 点选两个相同动物（word 相同），之间能用不超过 2 次拐弯的折线连通即消除；
//   连线可穿过空格，棋盘外有一圈空边可绕行
// - 每种动物严格两张（配对）；清空全部棋子获胜
// - 消除后棋子按关卡方向滑动填洞（9 种方向），不生成新棋子
// - 无可消对子 → 重排；重排次数耗尽 → 判负
// - 障碍：冰(3层,旁消受击) / 藤蔓+翻转(旁消解锁) / 石头木头磁铁(永久墙,
//   磁铁吸住邻格不可滑动) / 火箭棋子(配对后随机炸4对)
#pragma once

#include <cstdint>
#include <utility>
#include <vector>

#include "rng.hpp"

constexpr int kRows = 14;  // 原版布局尺寸（不含边框）
constexpr int kCols = 10;
constexpr int kBR = kRows + 2;  // 含一圈空边
constexpr int kBC = kCols + 2;
constexpr int kMaxKinds = 32;  // 棋子种类上限

constexpr int kWordRocket = 9002;  // 火箭棋子的 word（9000+GridType.Rocket）

// 与原版 GridType 一致
enum class CellType : int8_t {
    Empty = 0,
    Normal = 1,
    RocketCell = 2,  // 布局里的火箭格
    Flip = 3,
    Stone = 4,
    Ice1 = 5,
    Ice2 = 6,
    Ice3 = 7,
    Wood = 8,
    Vine = 9,
    Magnet = 10,
    Pair = 11,
};

enum class MoveType : int8_t {
    None = 0,
    Left,
    Right,
    Down,
    Up,
    MidToLeftRight,
    MidToUpDown,
    LeftRightToMid,
    UpDownToMid,
};

struct Cell {
    int word = 0;  // >0 动物配对id；<0 永久障碍(-type)；0 空
    CellType type = CellType::Empty;
    bool empty() const { return word == 0; }
    bool isObstacle() const { return word < 0; }      // 石头/木头/冰/磁铁（不可消）
    bool isPiece() const { return word > 0; }          // 可选中配对的棋子
};

struct Pos {
    int r = 0, c = 0;
    bool operator==(const Pos& o) const { return r == o.r && c == o.c; }
    bool operator!=(const Pos& o) const { return !(*this == o); }
};

// 一次消除的完整结果，供表现层播放动画
struct EliminateResult {
    Pos a, b;
    int word = 0;
    std::vector<Pos> path;          // 折线路径（含两端点）
    bool isRocketPair = false;      // 火箭配对 → 额外轰炸
    std::vector<std::pair<Pos, Pos>> rocketVictims;  // 火箭随机炸掉的对子
    struct ObstacleHit {
        Pos pos;
        CellType from, to;  // Ice1->Ice2->Ice3->Empty; Vine/Flip->Normal
    };
    std::vector<ObstacleHit> obstacleHits;
};

// 滑动补位的一步
struct SlideMove {
    Pos from, to;
};

// 拖动块：一条连续棋子链及其可移动范围（手动 reposition 机制，移植自原版）
struct DragInfo {
    std::vector<Pos> chain;  // 链上棋子（沿拖动轴有序）
    int grabbedIdx = 0;      // 被抓住的棋子在 chain 中的下标（原版只检测它）
    int dr = 0, dc = 0;      // 拖动轴方向（单位向量）
    int maxFwd = 0;          // 沿 (dr,dc) 最多可移动格数
    int maxBwd = 0;          // 逆方向最多可移动格数
};

class Game {
public:
    // 内部坐标均指含边框的 board（1..kRows, 1..kCols 为可视区）
    Cell board[kBR][kBC]{};
    // 棋盘格掩码：true=属于棋盘的格（消除后仍画瓷砖垫）；false=孔洞（透土壤）
    bool inBoard[kBR][kBC]{};

    MoveType moveType = MoveType::Down;
    int levelNum = 1;
    int totalPieces = 0;    // 开局可消棋子总数（allNum）
    int piecesLeft = 0;     // 剩余棋子数
    int shuffleCount = 0;   // 已用重排次数
    int maxShuffles = 3;    // 重排上限（原版 autoShuffle，离线版固定 3）
    int comboCount = 0;     // 连击（5秒内连续消除）
    uint64_t lastEliminateMs = 0;
    int numKinds = 6;
    uint32_t seed = 0;

    void startLevel(int level, uint32_t customSeed = 0);

    // 连通判定：两格是否可配对（同 word、非空、<=2 拐折线）
    bool canEliminate(int r1, int c1, int r2, int c2) const;
    // 返回拐点路径（不含端点的中间拐角）；不可连通时返回空且 ok=false
    std::vector<Pos> eliminatePath(int r1, int c1, int r2, int c2, bool& ok) const;

    // 执行消除（调用前需自行 canEliminate 验证）。返回完整事件。
    EliminateResult eliminate(int r1, int c1, int r2, int c2, uint64_t nowMs);

    // 滑动补位一轮。返回发生的移动（可能为空）。
    std::vector<SlideMove> slideStep();
    bool slideNeeded() const;

    // 拖动块：(r,c) 处的棋子沿 (dr,dc) 轴向的连续链与可移动范围。
    // 链只含可动棋子（普通/火箭/翻转；藤蔓锁定、障碍、空格均断开）。
    DragInfo computeDrag(int r, int c, int dr, int dc) const;
    // 执行拖动：链整体沿轴向移动 steps 格（正=dr,dc 方向）。
    // 移动后链上棋子无一能配对消除则自动回退，返回 false；成功保留返回 true。
    bool applyDrag(DragInfo& info, int steps, Pos* elimA = nullptr, Pos* elimB = nullptr,
                   std::vector<Pos>* allCands = nullptr);
    bool applyDragInternal(DragInfo& info, int steps, bool requireMatch, Pos* elimA = nullptr,
                           Pos* elimB = nullptr, std::vector<Pos>* allCands = nullptr);

    // 找一对可消棋子（提示用）；无解返回 false
    bool findPair(Pos& a, Pos& b) const;
    int countPairs(int limit = 999) const;  // 当前可消对数（提前到 limit 退出）
    void findAllPairs(std::vector<std::pair<Pos, Pos>>& out, int limit = 64) const;
    bool hasMoves() const { Pos a, b; return findPair(a, b); }
    // 重排可动棋子直到有解（最多 500 次尝试）
    void shuffle();
    void decayObstacles();  // 死局重排时冰/藤衰减一级

    bool cleared() const { return piecesLeft == 0; }
    float progress() const { return totalPieces ? 1.0f - (float)piecesLeft / totalPieces : 0.0f; }

    int remainingPairs() const { return piecesLeft / 2; }

private:
    mutable Xoshiro256ss rng{0x9E3779B97F4A7C15ull};

    bool straightClear(int r1, int c1, int r2, int c2) const;
    bool oneCornerClear(int r1, int c1, int r2, int c2) const;
    bool twoCornerClear(int r1, int c1, int r2, int c2) const;
    bool cellCanMove(int r, int c) const;  // 滑动时：非障碍、非冰、未被磁铁吸住
    void hitObstaclesAround(Pos p, EliminateResult& res);
    bool solvableNow() const { return hasMoves(); }
};

// 关卡参数（原版在服务端，按布局+关卡数本地生成近似值）
struct LevelSpec {
    int layoutId;        // levels_data.h 里的布局索引 0..69
    MoveType moveType;
    int numKinds;        // 动物种类数
    int rocketPairs;     // 火箭棋子对数
    int maxShuffles;
};
LevelSpec getLevelSpec(int level);
