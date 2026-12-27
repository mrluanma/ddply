# 对对碰乐园 (ddply) — 离线 PWA 连连看

以 `../manor_match3`（C++20 + SDL3 + Emscripten）为技术底座，复刻支付宝小程序
「对对碰乐园」(appId 2021004149679303) 真实玩法的离线版。无登录无广告。

**玩法（逆向自原版 game.js + BV1wAYrefEpu 视频逐帧核对）：连连看变体，不是三消！**
- 棋盘 **10 列 × 14 行**（视频版；CDN 老版是 8 列——两个版本关卡设计不同）。
  L1 满盘，L2 为视频逐帧提取的精确掩码（132 格），L3+ 同风格程序化孔洞簇
  （tools/gen_levels.py 生成 levels_data.h）
- 点选两个相同棋子，折线 ≤2 拐连通即消除。**连线禁止绕行棋盘外圈**（用户确认）
- 点选反馈（原版）：每次点按图标 1.2 倍弹跳(0.1s)；同词不可连 → 两子 ±10° 摇头
  +取消选中；不同词 → 直接改选；**500ms 内双击同子 → 所有同词棋子抖动提示**
- **整块拖动**：按住拖过 10px 锁轴，连续棋子链整体跟随，松手吸附。
  **拖动消除判定是直线视野**（原版 testCanEliminate）：只检测被抓住的棋子
  （chain[grabbedIdx]）在新位置四方向直线上最近的棋子，同词即消——
  **不是折线连通判定**；障碍墙遮挡视线，空格/孔洞可穿越。
  无一匹配 → 整链动画弹回原位
- 消除表现（原版）：8px 连线段+拐角沿路径；白金星爆；金色星星粒子沿贝塞尔
  弧线飞向进度条，到达后进度条脉冲（xingxing 音效）；5 秒内连续消除第 3 次
  起出夸奖文字；入场为对角线级联弹入动画
- 消除后的空格**保留瓷砖垫**（inBoard 掩码区分棋盘格/孔洞），孔洞透棕色土壤
- 无自动滑动补位（用户确认不要）；空洞保持原位
- 无步数/时间限制；清空棋盘获胜；死局自动重排，重排次数耗尽判负
- 严格配对：每种棋子恰好两张，500 次重排保证开局有解
- 9 向滑动机制代码保留在引擎中（moveType），当前全部设为 None

## 构建

```sh
# native (macOS bundle)
cmake -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j8

# web/PWA
emcmake cmake -B build-web -DCMAKE_BUILD_TYPE=MinSizeRel
cmake --build build-web -j8
cmake --install build-web --prefix dist   # dist/ 即可静态部署
```

本地试玩：`cd dist && python3 -m http.server 8462`

## 调试参数（web）

- `?level=N` — 直接跳到第 N 关（不依赖存档）
- `?auto=1` — 自动游玩（自动配对+自动进下一关），端到端验证用
- 按键：A 自动游玩开关，R 重玩，H 提示，S 重排，M 静音，[/] 换关

## 关键结构

- `src/game.cpp/.hpp` — SDL 无关规则引擎。棋盘 14 行 × 8 列。
  核心：canLink（≤2 拐连通判定）、滑动补位、洗牌/死局、藤蔓/冰层/翻转受击、火箭炸 4 对
- `src/levels_data.h` — 原版 70 关棋盘布局（自动生成，勿手改）。
  GridType：0 空 1 普通 2 火箭 3 翻转 4 石头 5-7 冰1-3 8 木头 9 藤蔓 10 磁铁 11 配对
- `src/assets_embed.h` — 嵌入的棋子/障碍 PNG + 音效 mp3（自动生成，勿手改）
- `assets/img/pieces_v2/` — 40 种原版图标（小鸡/蔬果/农具/生活用品）+ 7 种障碍贴图。
  提取自原版 level01/texture/ui/icon 图集（spriteFrame 矩形切割），按关卡轮换图标集
- `assets/audio/` — 原版音效 mp3
- `web/sw.js` — Service Worker。**network-first 策略**（cache-first 会把玩家钉死在首次
  下载的版本，迭代灾难——改了半天的 bug 全是它造成的）

## UI 改动后必须重跑字体子集

```sh
uv run --with fonttools,brotli fonttools subset ...  # 见 tools/ 或 git 历史
```

否则中文字符缺失不显示。

## CDP 端到端验证

无头 Chrome + CDP 驱动（`/tmp/cdp-*.mjs` 模式）：`--remote-debugging-port=9223`，
Page.navigate + Input.dispatchMouseEvent + Page.captureScreenshot。
注意：service worker 缓存会导致反复加载旧版本——测试前 unregister + caches.delete，
或换新 chrome profile。console 日志用 Runtime.consoleAPICalled 监听。

## 关键不变量：配对奇偶性

棋盘上每个 word 的数量必须始终为偶数，否则关卡数学上不可能通关（odd-pair 软锁）。
冰/石头等占位障碍会把格子移出配对池——**障碍转换总数必须为偶数**（gen_levels.py 已保证）。
修改关卡生成/障碍逻辑后必须跑仿真验证（无头引擎仿真，参考 /tmp/simmulti.cpp 模式：
g++ -std=c++20 -O2 -Isrc sim.cpp src/game.cpp，lookahead+drag autoplay 应当 5/5 通关）。

## native 录屏

`screencapture -V <秒> -l<windowid> out.mov` 可录单窗口视频（60fps）。
**必须让 -V 自然到期**——pkill/SIGTERM 会丢失未收尾的文件。
窗口 id 用 pyobjc CGWindowListCopyWindowInfo 查（owner 名 = 对对碰乐园）。

### 带音频录制（打板同步法）

screencapture 拿不到系统音频（-G 只有麦克风），改用混音器分流：

1. 启动：`DDPLY_LEVEL=88 DDPLY_AUTO=1 DDPLY_SYNC=1 DDPLY_NOADVANCE=1 \
   DDPLY_AUDIO_WAV=/tmp/audio.raw build/ddply.app/Contents/MacOS/ddply`
   - `DDPLY_AUDIO_WAV`：feed() 混音输出实时写原始 f32le stereo 44.1kHz
   - `DDPLY_SYNC`：t=3s 全屏白闪 3 帧 + 1kHz 纯音 0.35s（打板），
     且 autoplay 延迟到 t=6s 开始（视频可从整盘未动干净开场）
   - `DDPLY_NOADVANCE`：过关后定格在弹窗，不自动进下一关
2. 游戏启动 ~1s 后开始 `screencapture -V`（白闪必须落在录制窗口内）
3. 后期对齐：视频中找白闪帧时刻、音频中用 1kHz 外差（乘 e^-i2π1000t 后
   滑动平均）找 beep onset，偏移 = 视频闪帧时刻 − 音频 beep 时刻；
   按偏移对齐后裁剪混流。参考脚本在 git 历史 /tmp/postproc.py 模式。
