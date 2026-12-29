#!/usr/bin/env python3
"""生成视频版 10x14 关卡掩码 — levels_data.h
风格依据：BV1wAYrefEpu 视频第2关（精确提取）+ 同风格程序化孔洞簇。
"""
import random

ROWS, COLS = 14, 10

# 视频第2关精确掩码（0=孔洞 1=棋盘格）——逐帧提取
VIDEO_L2 = [
    "1111000111",
    "1111110111",
    "1111111111",
    "1111111111",
    "1100111111",
    "1111111111",
    "1111111111",
    "1111111111",
    "1111111111",
    "1111111001",
    "1111111111",
    "1111111111",
    "1111111111",
    "1111111111",
]

def full():
    return [[1]*COLS for _ in range(ROWS)]

def blob_shapes():
    # 小孔洞簇形状（相对坐标）
    return [
        [(0,0)],
        [(0,0),(0,1)],
        [(0,0),(1,0)],
        [(0,0),(0,1),(1,0)],
        [(0,0),(0,1),(1,0),(1,1)],
        [(0,0),(0,1),(0,2)],
        [(0,0),(1,0),(2,0)],
        [(0,0),(0,1),(1,1)],
        [(0,0),(1,0),(1,1)],
        [(0,0),(0,1),(0,2),(1,1)],
    ]

def gen_mask(seed, nholes_target):
    """程序化孔洞图案：少量小簇，偶数孔，不全封死。"""
    rng = random.Random(seed)
    shapes = blob_shapes()
    best = None
    for _attempt in range(200):
        grid = full()
        holes = set()
        nclust = rng.randint(2, 4)
        for _ in range(nclust):
            shape = rng.choice(shapes)
            maxr = max(s[0] for s in shape)
            maxc = max(s[1] for s in shape)
            r0 = rng.randint(0, ROWS-1-maxr)
            c0 = rng.randint(0, COLS-1-maxc)
            for dr, dc in shape:
                holes.add((r0+dr, c0+dc))
        # 保证偶数
        if len(holes) % 2 == 1:
            # 随机补/删一个相邻格
            hs = sorted(holes)
            r, c = hs[rng.randint(0, len(hs)-1)]
            for dr, dc in [(0,1),(1,0),(0,-1),(-1,0)]:
                nr, nc = r+dr, c+dc
                if 0 <= nr < ROWS and 0 <= nc < COLS and (nr,nc) not in holes:
                    holes.add((nr,nc))
                    break
            else:
                holes.discard((r,c))
        if len(holes) % 2 == 1 or not holes:
            continue
        if abs(len(holes) - nholes_target) > 6:
            continue
        # 不许整行/整列断开太多：每行每列至少 6 格保留
        for r, c in holes:
            grid[r][c] = 0
        rowmin = min(sum(grid[r]) for r in range(ROWS))
        colmin = min(sum(grid[r][c] for r in range(ROWS)) for c in range(COLS))
        if rowmin < 7 or colmin < 10:
            continue
        cells = sum(sum(row) for row in grid)
        if cells % 2 == 1:
            continue
        best = grid
        break
    return best or full()

def obstacles_for(level, rng):
    """高关卡障碍点缀（延续老版本 tier 递进风格，但低关干净）。"""
    # (level_threshold, type, count_per_level_scaling)
    # 冰层 L15+, 藤蔓 L25+, 翻转 L35+, 石头 L45+
    spec = []
    if level >= 15: spec.append((5, min(4 + level//10, 10)))   # 冰1
    if level >= 25: spec.append((9, min(2 + level//15, 6)))    # 藤蔓
    if level >= 35: spec.append((3, min(2 + level//20, 5)))    # 翻转
    # 石头（用户确认减少：原为 L45 起 2-4 个随机撒，碎盘过猛、直线规则下
    # 结构性死局频发）——推迟到 L50 且至多 2 个，配合边缘偏好放置
    if level >= 65: spec.append((4, 2))   # 石头
    elif level >= 50: spec.append((4, 1))  # 石头
    if level >= 30 and level % 10 == 0: spec.append((6, 2))    # 少量双层冰
    return spec

def main():
    levels = []
    # L1 满盘，L2 视频精确掩码
    levels.append((1, full()))
    l2 = [[int(x) for x in row] for row in VIDEO_L2]
    levels.append((2, l2))
    # L3+ 程序化（孔洞数随关卡缓增）
    for lv in range(3, 71):
        nholes = min(4 + lv // 3, 24)
        nholes += nholes % 2  # 偶数化（向上）
        g = gen_mask(lv * 7919, nholes)
        levels.append((lv, g))

    # 输出 C++ 头文件
    out = []
    out.append("// Auto-generated: 视频版 10x14 关卡掩码（BV1wAYrefEpu 风格）。勿手改。")
    out.append("// L1 满盘；L2 为视频精确提取；L3+ 同风格程序化孔洞簇 + 渐进障碍。")
    out.append("#pragma once")
    out.append("#include <cstdint>")
    out.append("")
    out.append("constexpr int kLevelDataCount = 70;")
    out.append("")
    out.append("// GridType 与原版一致：0 空(孔洞) 1 普通 2 火箭 3 翻转 4 石头 5-7 冰1-3 8 木头 9 藤蔓 10 磁铁 11 配对")
    out.append("static const uint8_t kLevelGrid[kLevelDataCount][14][10] = {")
    for lv, grid in levels:
        rng = random.Random(lv * 31337)
        # 在普通格上撒障碍
        g = [row[:] for row in grid]
        # 关键：冰/石头等占位障碍会从可配对池移除格子——转换总数必须为偶数，
        # 否则 slots 变奇数，关卡数学上不可能通关（odd-pair 软锁，L88 实测死局根源）
        total_obstacles = sum(cnt for _, cnt in obstacles_for(lv, rng))
        parity_correction = 0
        for typ, cnt in obstacles_for(lv, rng):
            cells = [(r, c) for r in range(ROWS) for c in range(COLS) if g[r][c] == 1]
            rng.shuffle(cells)
            if typ == 4:
                # 石头边缘偏好：距边≤1 的格子靠前排（中央石头会把行列直线
                # 视野一刀两断，是石墙碎盘死局的主因；边缘石头几乎不伤连通）
                edge = [p for p in cells if p[0] <= 1 or p[0] >= ROWS - 2 or p[1] <= 1 or p[1] >= COLS - 2]
                inner = [p for p in cells if p not in edge]
                cells = edge + inner
            # 藤蔓/翻转格仍是棋子位（含在 slots 中）不影响奇偶；
            # 冰/石头占位障碍计数需保偶——最后一个类型调整凑偶
            for r, c in cells[:cnt]:
                g[r][c] = typ
        # 校验：普通+翻转+藤蔓+配对格（棋子位）必须为偶，否则撤掉一个冰/石头回普通
        def piece_slots(grid):
            return sum(1 for r in range(ROWS) for c in range(COLS) if grid[r][c] in (1, 3, 9, 11))
        if piece_slots(g) % 2 == 1:
            # 把一个占位障碍（冰/石头）退回普通格，恢复偶数
            for r in range(ROWS):
                done = False
                for c in range(COLS):
                    if g[r][c] in (4, 5, 6, 7, 8, 10):
                        g[r][c] = 1
                        done = True
                        break
                if done:
                    break
        # 火箭格：L8 起每5关一对
        if lv >= 8 and lv % 5 == 0:
            cells = [(r, c) for r in range(ROWS) for c in range(COLS) if g[r][c] == 1]
            rng.shuffle(cells)
            for r, c in cells[:2]:
                g[r][c] = 2
        out.append(f"    {{ // level {lv}")
        for row in g:
            out.append("        {" + ",".join(str(x) for x in row) + "},")
        out.append("    },")
    out.append("};")
    out.append("")
    import os
    path = os.path.join(os.path.dirname(__file__), "..", "src", "levels_data.h")
    with open(path, "w") as f:
        f.write("\n".join(out) + "\n")
    print(f"wrote {path}: {len(levels)} levels")

if __name__ == "__main__":
    main()
