# 庄园消消乐 (Manor Match-3)

A manor-themed match-3 game in C++20 with SDL3. It runs natively on desktop
and on the web as an installable PWA. Rendering is procedural (no image assets)
and sound effects are synthesized at runtime, so SDL3 is the only third-party
library; text uses the bundled single-header
[`stb_truetype`](third_party/stb_truetype.h) with an embedded **STHeiti** subset
covering exactly the Chinese characters the game uses (see
[assets/README.md](assets/README.md)).

## 玩法 (How to play)

- **点击**两个相邻图标，或直接**拖拽**，交换位置；连成 3 个及以上相同图案即消除。
- **4 连消**生成直线特效（清整行/整列）；**L/T 形**生成炸弹（3×3）；
  **5 连消**生成彩虹饲料球（交换消除全屏同色）。两个特效相邻互换触发超级组合。
- 每关有**步数限制**与**收集目标**（收集图标 / 破冰 / 得分）。带冰霜的格子需在其上
  消除来破冰，厚冰需消除 2 次。无可消组合时自动洗牌。
- 过关获得 1–3 星与**庄园饲料**奖励，步数剩得越多奖励越多。
- 快捷键：`R` 重玩本关、`H` 提示、`M` 静音、`?` 教程、`[` / `]` 切换关卡、`Esc` 退出。

There are 10 handcrafted levels (清晨庄园 … 黄金大丰收); beyond level 10 the game
generates procedurally scaled levels endlessly. Progress, best score, total feed,
the mute preference, and the in-progress game all persist.

## Building

Native (macOS/Linux/Windows), SDL3 is fetched and linked statically:

```sh
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/manor_match3        # or the .app / .exe it produces
```

Web (Emscripten PWA):

```sh
emcmake cmake -B build-web -DCMAKE_BUILD_TYPE=MinSizeRel
cmake --build build-web
cmake --install build-web --prefix dist   # complete deployable site
```

## Tests

The rules engine (`src/game.cpp`) has no SDL dependency and is covered by a
standalone test suite:

```sh
c++ -std=c++20 tests/test_game.cpp src/game.cpp -I src -o /tmp/tgame && /tmp/tgame
```

## Regenerating the embedded font

`src/font_data.h` embeds a subset of STHeiti containing only the characters used
in the sources. After editing visible strings:

```sh
python3 -m venv /tmp/ftenv && /tmp/ftenv/bin/pip install fonttools
/tmp/ftenv/bin/python scripts/gen_font.py
```

## License

Public domain (CC0 / Unlicense) — see [UNLICENSE](UNLICENSE). The bundled font
bytes come from the system's STHeiti for local builds; swap in a freely licensed
CJK font (and update `scripts/gen_font.py`) for redistribution.
