# 对对碰乐园 (ddply) — 离线 PWA 连连看

以 `../manor_match3`（C++20 + SDL3 + Emscripten）为技术底座，复刻支付宝小程序
「对对碰乐园」(appId 2021004149679303) 真实玩法的离线版。无登录无广告。
部署：push 到 main → GitHub Actions → https://mrluanma.github.io/ddply/（约 1 分钟）。

**玩法（现行规则，多次用户确认迭代后）：连连看变体，不是三消！**
- 棋盘 **10 列 × 14 行**，**全部关卡满员矩形无空洞**（用户确认填满；
  inBoard 掩码仍存在但全置真）
- 点选两个相同棋子，**仅同行/同列直线无遮挡可消，不能折弯**（用户确认）
- **单击自动匹配**（用户确认）：点一个棋子若存在直线可连通的同词子，
  直接消除最近的一对；没有才进入选中态（绿角标）。500ms 双击同子 →
  所有同词棋子抖动
- **推式拖动**：按住拖过 10px 锁轴，**只有被拖子前方（拖动方向）的连续
  棋子链**跟随；后方棋子不动且成为后退阻挡。松手按整格吸附，链上棋子
  0.15s 滑到位（不瞬移——瞬移看起来像"棋子随机出现"）
- 拖动消除判定：只检测被抓住的棋子在落点四方向直线视野内最近的棋子，
  同词即配（空格可穿、障碍遮挡）。**多方向都有候选 → 进入选择模式**：
  候选红框脉动，玩家点选消哪边（模态微状态，期间锁定拖动/重排）；
  唯一候选自动消；无候选 → 整链弹回
- 提示三级逻辑：直接对子 → 红角标；无对子但有拖动解 → 高亮可拖子+
  红色方向箭头（滑行脉动）；真死局 →「死局了，快打乱！」文字
- 死局 = 无直接对子 **且** 无任何能促成消除的拖动（findProductiveDrag
  暴力枚举）→ 自动重排；重排次数耗尽判负。清空棋盘获胜
- **终局聚拢重排**（用户确认方案A）：≤40 可动子时 shuffle 把棋子聚拢撒到
  连续空格段（紧密排列天然多直线对），密集中盘仍用原位置换。背景：负局
  60-80% 死于残局——「配不上对的棋子事实钉死、被挡对子永封」的结构性
  死局，原位重排数学上无解。改进后石墙关 autoplay 胜率 63-83%（原 ~45%）
- **难度规则：每个图标最多出现 4 次（2 对）**；满盘 140 格=70 对 →
  种类数必须 ≥35：L1-2 35 种、L3-9 38 种、L10+ 40 种（上限=贴图总数）
- **石头布局已削减**（用户确认）：L50 起至多 1 个、L65 起 2 个，全部边缘
  偏好放置——中央石头把行列直线视野一刀两断是碎盘死局主因。注意石头只是
  难度一部分：冰/藤密度 + 每图4张上限与纯直线规则的交互才是大项，
  石墙关 autoplay 胜率 ~50-80% 是结构性的（实验证明选着/拖动/重排质量/
  无限重排均无法根治），录制靠种子预选兜底（见下）
- 重排动画：棋子旋转缩出(0.25s) → 中点换阵 → 旋转弹入(0.25s)
- 无自动滑动补位、无步数/时间限制。9 向滑动机制代码保留（moveType 全 None）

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

- `?level=N` — 直接跳到第 N 关；`?auto=1` — 自动游玩（端到端验证用）
- 按键：A 自动游玩，R 重玩，H 提示，S 重排，M 静音，[/] 换关

## 关键结构

- `src/game.cpp/.hpp` — SDL 无关规则引擎，棋盘 14 行 × **10** 列。
  核心：canEliminate（**纯直线**连通）、computeDrag/applyDrag（推式拖动+
  落点直线视野配对）、findPair、洗牌/死局、藤蔓/冰层/火箭
- `src/levels_data.h` — 关卡布局（自动生成，勿手改）。GridType：0 空 1 普通
  2 火箭 3 翻转 4 石头 5-7 冰1-3 8 木头 9 藤蔓 10 磁铁 11 配对
- `src/assets_embed.h` — 嵌入 PNG/mp3，**十进制**字节数组（自动生成，勿手改；
  手术更新用正则替换单个 kPieceN 数组体+len，模式见 git 历史）
- `assets/img/pieces_v2/` — 40 种棋子贴图 96×96 RGBA。**36 种抠自原版 295 关
  真机截图**（网格 x=27+116c y=481+117.5r，色差阈值+边缘连通域去瓷砖垫）+
  4 种保留（蘑菇/西兰花/南瓜/辣椒）。图标按关卡轮换 (word-1+offset)%40
- `web/sw.js` — Service Worker，**network-first**（cache-first 会把玩家钉死
  在首次下载的版本）

## UI 文字改动后必须重跑字体子集

```sh
python3 -m venv /tmp/ftenv && /tmp/ftenv/bin/pip install fonttools brotli
/tmp/ftenv/bin/python scripts/gen_font.py   # 自动扫描 src 字符串字面量
```

**只扫字符串字面量**——扫全文件会把中文注释收进来（853 码点撑爆 2048²
atlas，`font init failed` 全游戏文字丢失的教训）。

## 字体排版的坑（都踩过）

- CJK 参考字形用于标点/数字对齐——**必须取子集中墨迹最满的表意字**。
  「国」不一定在子集里（只收字面量）；取码点表第一个 CJK 会拿到「一」
  （一根横线，修正方向算反）
- 全角低标点（，。、）在 STHeiti 里墨迹悬在行间中部——运行时按参考字
  墨迹底缘做 drop 修正（render.cpp GlyphFont::init）
- 数字/%/+/- 按 CJK 视觉中心对齐，标点保持基线系

## iOS/PWA 的坑（真机验证过）

- **iOS standalone 模式的 viewport 真相只有 visualViewport 知道**：
  innerHeight/screen.height 都报物理高度，但底部有系统死区（刘海高度）。
  shell.html 在 emscripten 加载前打补丁——standalone 时用 visualViewport
- safe-area-insets 读取**不要再乘 devicePixelRatio**——env() 返回已是
  CSS 像素（乘了 pitch 38→30 的教训）
- canvas 尺寸用 `SDL_SetWindowFillDocument`（SDL 3.4+）跟随视口
- 触摸：tfinger 归一化坐标要除 displayScale；`SDL_HINT_TOUCH_MOUSE_EVENTS=0`
  防双事件流
- PWA 更新后用户必须**杀掉重开**才拿新版本（必要时删图标重装）

## 渲染/交互的坑

- dirty 渲染门控：**纯状态视觉（无动画驱动）必须在 tick 里持续置 dirty**
  ——提示高亮曾因此被永久跳过（输入/查找全正常就是画不出来）
- 拖动链与回退动画共用结构体——新按下须先收尾旧回退，否则互相践踏
- **像素回读必须在 SDL_RenderPresent 之前**——Metal 后端 present 后回读
  头几帧拿不到内容（录屏首帧黑屏根因）。draw() 不含 present，
  tick 按 draw→capture→present 顺序执行
- 关卡空洞格有棋子时**必须渲染**（原版 isValidPosition 只查矩形边界，
  棋子合法入洞）——整格跳过会让棋子"消失"直到下次拖动
- **火箭身份单一权威=word==9002，绝不要看 type==RocketCell**——shuffle 只
  重洗 word 不动 type，动物流入火箭格后 type 残留；若渲染/消除按 type 判定
  会造出"幻影火箭"（显示是火箭、word 是动物、永远配不上对）。type 与棋子
  在洗牌后脱钩，凡是棋子身份判定都只用 word

## 测试

引擎无 SDL 依赖， fuzz/仿真直接编译：`clang++ -std=c++20 -O2 -Isrc x.cpp src/game.cpp`。
有效模式：applyDrag false 后棋盘逐字节还原（回退不变量）、inBoard 不变量、
每 word 计数只减不增。**配对奇偶性**：每 word 数量必须恒为偶数（odd-pair 软锁）。

## CDP 端到端验证的教训

- **一个浏览器实例只跑一个脚本**——复用连接会黑截图/崩溃。每次 pkill 重开
  + 新 profile 目录
- `Input.dispatchKeyEvent` 对 SDL 不可靠——点按钮别按键盘
- 按钮坐标**从截图实测**，别算别猜（布局随视口变，猜错全打在棋盘上）
- headless chrome 每次新 user-data-dir 避开 SW 缓存

## native 录屏（引擎直出）

`DDPLY_VIDEO=out.mp4` 离线渲染：固定 dt=1/30，每帧回读像素写 ffmpeg 管道；
`DDPLY_AUDIO_OFFLINE=1 DDPLY_AUDIO_WAV=out.raw` 混音器同时钟产音频——
**音视频共用游戏时钟逐帧对齐**。过关定格 4.5s 自动退出。

```sh
DDPLY_LEVEL=88 DDPLY_AUTO=1 DDPLY_VIDEO=/tmp/v.mp4 \
  DDPLY_AUDIO_OFFLINE=1 DDPLY_AUDIO_WAV=/tmp/a.raw \
  build/ddply.app/Contents/MacOS/ddply &
ffmpeg -i /tmp/v.mp4 -f f32le -ar 44100 -ac 2 -i /tmp/a.raw \
  -c:v copy -c:a aac -shortest out.mp4
```

批量：`scripts/record_levels.sh START END`，一关一文件，
临时文件按关卡号隔离可并行。**离线渲染远超实时**——4 路并行 100 关约 12 分钟。
产物不入库（.gitignore: recordings/、*.mp4）。

**录制种子预选**（renderMode 自动执行）：石墙关 autoplay 胜率仅 ~50-80%，
录制前以毫秒级仿真检验种子的 autoplay 必胜性，选一镜到底能赢的种子开局——
不改游戏规则，视频自然胜利收尾（~60s）。注意批录脚本重复启动会竞态
损坏临时文件（/tmp/ddply-lvN-* 按关卡隔离但跨批次同名），启动前确认无残留批。
