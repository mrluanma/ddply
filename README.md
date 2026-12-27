# 对对碰乐园 (ddply)

复刻支付宝小程序「对对碰乐园」的离线版连连看——无登录、无广告、可装到主屏幕。
C++20 + SDL3 + Emscripten，native 与 web/PWA 双端同码。

**在线试玩**：https://mrluanma.github.io/ddply/ （iPhone：Safari 打开 → 分享 →
添加到主屏幕，全屏独立运行）

## 玩法

- **点击**两个相同的图案，**同行/同列直线无遮挡**连通即可消除（不能折弯）。
  单击时若存在可消的对子会直接消除最近的一对。
- **按住拖动**：整行整列推动图案（只有前方的跟着动）。松手时被抓图案落点的
  直线视野内有同词图案即消除——多个方向都能消时自己点选消哪边，
  一个都配不上则全部归位。
- 「提示」高亮可消对子；没有对子时提示一个能促成消除的拖动。
- 清空棋盘过关；无对子也无拖动解时自动重排，重排次数耗尽判负。
- 每个图标最多出现 4 次，35-40 种图标同场——眼力挑战。
- 快捷键：`H` 提示、`S` 重排、`M` 静音、`R` 重玩、`A` 自动游玩、`[`/`]` 换关。

## 构建

```sh
# native (macOS bundle)，SDL3 静态链接
cmake -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j8

# web/PWA
emcmake cmake -B build-web -DCMAKE_BUILD_TYPE=MinSizeRel
cmake --build build-web -j8
cmake --install build-web --prefix dist   # dist/ 完整可部署站点
```

## 测试

规则引擎（`src/game.cpp`）无 SDL 依赖，可独立编译 fuzz/仿真：

```sh
clang++ -std=c++20 -O2 -Isrc tests/test_game.cpp src/game.cpp -o /tmp/t && /tmp/t
```

## 关卡视频录制

引擎离线直出（音视频同游戏时钟逐帧对齐）：

```sh
scripts/record_levels.sh 1 100   # 一关一个 mp4 到 recordings/levels/
```

## 字体

中文渲染用 STHeiti 子集（只收字符串字面量中的字符）。UI 文字改动后：

```sh
python3 -m venv /tmp/ftenv && /tmp/ftenv/bin/pip install fonttools brotli
/tmp/ftenv/bin/python scripts/gen_font.py
```

更多实现细节与坑见 [AGENTS.md](AGENTS.md)。
