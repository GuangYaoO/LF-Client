# LF( ͡ᵔ ͜ʖ ͡ᵔ)✧-Client（基于 DDNet 20.2 源码，版本 20.6.2）

LF( ͡ᵔ ͜ʖ ͡ᵔ)✧-Client —— 基于官方 DDNet 20.2 源码自行编译、自行加功能的 Windows 客户端。
和官方版协议完全一致（`GAME_NETVERSION` 未改），可以直接进官方服务器，存档、皮肤、demo 与官方版通用。

## 下载

- [下载最新版本（Windows 64 位）](https://github.com/GuangYaoO/LF-Client/releases/latest) —— 解压即用，不需要额外安装任何运行库
- [全部发行版（GitHub）](https://github.com/GuangYaoO/LF-Client/releases)
- 国内镜像（Gitee）：[最新版](https://gitee.com/yangwxk/LF-Client/releases/latest) / [全部发行版](https://gitee.com/yangwxk/LF-Client/releases)
- 想自己编译：见文末「从源码构建」（克隆后先拉第三方依赖，再照官方方式构建）

代码仓库：GitHub [GuangYaoO/LF-Client](https://github.com/GuangYaoO/LF-Client) · Gitee [yangwxk/LF-Client](https://gitee.com/yangwxk/LF-Client)（两侧内容一致）

> 首次运行：解压后双击 `DDNet.exe` 即可；`启动网易云(精确同步).bat` 只有用网易云歌词/进度时才需要。

## 特色功能

### 顶部灵动岛
- 常驻胶囊，合并显示现实时间、游戏计时、延迟、FPS，取代官方散落在屏幕各处的 HUD
- 可自定义开关键（默认 `H`，在「设置 → 其他 → 灵动岛」里改；只收键盘键）
- 展开后是迷你音乐播放器：封面、歌名、歌手、进度条、上一首 / 播放暂停 / 下一首
- 播放器来源同时支持 **QQ 音乐** 与 **网易云音乐**（系统媒体会话 SMTC + 页面读取双路取进度）

### 歌词
- QQ 音乐 QRC 逐字歌词，支持按字淡入的柔和高亮（不是整段硬跳）
- 取不到逐字数据时退化为整句均分，仍然连续推进
- 网易云 LRC 兜底 + 页面当前句锚点对齐，避免慢一句
- 歌词整体偏移可在设置里微调（`cl_island_lyric_offset_ms`）

### 呼吸灯
- 岛外一圈缓慢明暗的光晕，开关与配色都在设置里（`cl_island_glow` / `cl_island_glow_color`）
- 强度和扩散可调（`cl_island_glow_strength`，0–100%）：滑条只改亮度与宽度，层数固定，拉满也不掉帧
- 没有歌曲播放时不绘制光晕，只在有歌时呼吸

### 按键页
- 屏幕键盘改成标准 **104 键**布局（含功能键、导航簇、方向键、小键盘），点任意键帽即可直接建绑定，编辑器里没有的键也能用右上「＋ 添加按键」找到
- 鼠标示意图除了左键 / 右键 / 滚轮，新增 **两个侧键 X1 / X2**（对应引擎的 `mouse4` / `mouse5`，也就是鼠标侧面的后退 / 前进键），同样可以点一下绑键

### 自动化快捷键
「设置 → 其他 → 按键」可给下面 8 项各绑一个键，游戏内按下即切换开 / 关，屏幕左侧会弹一条提示胶囊显示当前状态：
1. 锤击复制皮肤
2. 被勾住发表情
3. 被锤击发表情
4. 掉水里（被冻住）发表情
5. 长按 Shift 连发（按住左键 Shift 连续发送轮盘悬停的表情）
6. 聊天关键词自动回复
7. 好友进服问好
8. 自动切锤开关

### 观感与效率
- 菜单 LOGO 重绘（DDNet 配色 + Tee 插画）
- 自由视角「搜索玩家」小窗：右键唤出鼠标，输入即筛选，点名字直接跟随，可拖动、可收成长条
- 服务器列表地图大图预览：拖动平移、滚轮缩放，右键 / Esc 关闭（Esc 只关大图，不会顺带退出菜单）
- 身后拖尾（长度 / 宽度 / 颜色 / 彩虹 / 消失速度可调）
- 顶部玩家行、网络诊断等 HUD 开关集中到设置页

### 更新页
- 「设置 → 其他 → 更新」顶部两个按钮直达 Gitee / GitHub 仓库
- 下面按版本列出更新要点，不用翻 Release 页

## 客户端使用

1. 解压 `LF-Client_20.6.2.zip`
2. 双击文件夹里的 `DDNet.exe` 即可，无需启动脚本
3. 首次运行生成配置目录 `%APPDATA%\DDNet`（settings、截图、下载的地图、皮肤、demo 都在这）
4. 删掉该目录 = 恢复默认设置

`data\` 是游戏资源（贴图 / 音效 / 字体 / 语言），不要单独移动；`*.dll` 是同目录运行库。

## 源码构建

```
源码\ddnet\    官方 DDNet 20.2 仓库结构 + 本客户端的全部改动
```

和上游一个样：没有额外的脚本、没有构建产物、没有编辑器工程文件，克隆下来按官方方式构建。

环境：Windows 10/11 x64、Visual Studio 2022（MSVC v143）、CMake ≥ 3.25、Ninja、Rust 工具链（构建 `ddnet-libs` 里的库需要）。

```
cmake -S src\ddnet -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --target DDNet.exe
```

产物 `build\DDNet.exe`，连 `src\ddnet\data` 和同目录 DLL 一起拷进成品文件夹即可运行。
第三方依赖 `ddnet-libs` 走官方 submodule：克隆后先执行 `git submodule update --init --recursive`，再 `cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release` 构建。

## 红线

- 不改网络协议、不改版本号：一改就连不上官方服
- 不做自动操作（自动跳 / 开枪 / 钩 / 躲），会被服务器反作弊判定
- allow 的边界：只做「展示已有信息 + 本地记录 + 界面体验」

## 版本

- 内核：DDNet 20.2
- 客户端构建：2026-12-03，Windows x64，MSVC 2022 Release
