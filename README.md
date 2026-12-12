# HacBrewPackLZ 汉化版

> 简体中文界面 · 功能增强 · 免安装 .NET 10 的 Windows 单文件版 · Switch NRO 全量汉化
>
> 上游项目：[hacBrewPackLZ 1.5.7](https://gitlab.com/ismaellozanoperezserrano/hacbrewpacklz)（GNU GPL-2.0）
> 汉化与增强：[illyasever](https://space.bilibili.com/36010)
> 当前版本：**v45**（2026-12-12）

把 Nintendo Switch 游戏**变小**的工具：把 NSP / NSZ / XCI / XCZ 重建为数据经过 LZ4 压缩的 NSP。
LZ4 是主机固件原生支持的 NCA 压缩层，压缩后照常运行、无需解包，也绝不改动原始文件。

本仓库是上游 1.5.7 的**简体中文汉化与功能增强版**，包含完整可编译的修改后源码、
原始上游源码快照（ZIP）、界面截图与逐版更新日志。上游仓库保持零改动，
所有修改均以精确字节补丁方式应用在本仓库源码上，编译产物与密钥一律不入库。

---

## 下载（Releases）

编译好的二进制在仓库 **Releases** 页发布，不放在 git 仓库里：

| 文件 | 说明 |
| --- | --- |
| `hacBrewPackLZ_zh.nro` | Switch 端程序（放到 SD 卡 `/switch/` 下用 Homebrew Menu 启动） |
| `hacbrewpacklz-gui_zh.exe` | Windows 图形界面，免安装 .NET 10 |
| `SHA256SUMS.txt` | 上述文件的校验和 |

图形界面版双击即用；`prod.keys` 请自行准备，放在 exe 同目录或用 `-k` 指定。
**本仓库与 Release 均不包含任何 Nintendo 密钥或游戏文件。**

---

## 界面截图

### 主界面

![主界面](screenshots/main-window.png)

拖入文件即可开始；支持 NSP、NSZ、XCI、XCZ，以及含 `exefs` / `romfs` / `control` 的游戏文件夹。

### 设置 · 输出

![输出设置](screenshots/settings-output.png)

「是否整合 UPD+DLC+本体 为单一文件」是本汉化版新增的合并开关。

### 设置 · 版本

![版本设置](screenshots/settings-version.png)

游戏版本（SDK / 密钥世代）与所需系统版本支持下拉选择，也可自定义填入可读版本号或十六进制值。

### 设置 · 压缩

![压缩设置](screenshots/settings-window.png)

压缩级别、块大小、线程数等原有选项也已完整汉化。

> 以上为 Windows 图形界面截图。Switch 端 NRO 的界面同样已全量汉化，实机画面请用 Release 中的
> `hacBrewPackLZ_zh.nro` 在主机上查看。

---

## 软件功能

| 功能 | 说明 |
| --- | --- |
| LZ4 重打包 | 把 NSP / NSZ / XCI / XCZ 重建为 LZ4 压缩的 NSP，主机原生读取，无需解包 |
| 体积预估 | 「分析」逐个列出压缩前 / 后体积与节省百分比，只勾选值得处理的游戏 |
| 合并本体与更新 | 同一 Title ID 的本体 + 更新包（+ DLC）合成同一个文件 |
| 解包 | 把游戏导出为文件夹（`exefs` / `romfs` / `logo` / `control` / `htmldoc` / `legalinfo`） |
| 回读校验 | 生成后回读 NSP 并校验哈希、块表，可用 `--verify` 复核 |
| 发送到 Switch | 通过局域网或 USB 把文件共享给 Switch 端（需配合本仓库 NRO） |
| 原文件安全 | 原始文件永不修改，结果另存为 `[LZ4].nsp` |
| 多端可用 | Windows 图形界面 / 命令行 / TUI，以及 Switch 本体运行的 NRO |

命令行示例：

```bat
hacbrewpacklz_zh.exe analyze -k prod.keys "D:\My Games"
hacbrewpacklz_zh.exe convert -k prod.keys "D:\My Games" --nspdir "D:\Compressed"
hacbrewpacklz_zh.exe extract -k prod.keys "Game.nsp" --outdir "D:\Extracted"
hacbrewpacklz_zh.exe --help
```

---

## 本汉化版新增功能

汉化覆盖 GUI、CLI、TUI、运行时提示与 Switch NRO（约 1200 条词条）。在完整汉化之外，
还做了以下功能增强与缺陷修复：

### 功能增强

1. **本体 + 更新包 + DLC 合并为单一 NSP**
   参照 NSC_BUILDER，放开 `NspWriter` 只预留一个 meta NCA 的限制，按 Application ID 把 DLC
   折叠进本体任务，一个 NSP 内写入多份 CNMT。开关位于「设置 → 输出」。
2. **DLC 信息进入文件名与列表摘要**
   输出名标注 DLC 数量与版本，例如
   `Pokémon Sword [0100ABF008968000][v458752][v1.3.2][2DLC][LZ4].nsp`；
   列表行显示「本体 vX + 更新包 vY + N 个 DLC，重新打包为一个文件」。
3. **SDK / 密钥世代与所需系统版本可选**
   下拉可选「沿用源文件」或 `0x3` ~ `0x11` 各代，并同步写入相符的密钥世代；
   系统版本支持 `12.0.0` / `20.0.0` 等可读版本号或 `000C1100` 十六进制值，也可自定义填入。
4. **X 按钮清除整个项目**
   按 Title ID 从 `TitleSet` 取全部输入一次清理（本体、UPD、DLC、游戏文件夹行），
   不再留下孤立输入导致重读后「复活」。
5. **NRO 端全量汉化与中文换行**
   Switch 端欢迎页、设置说明、弹窗、按钮、菜单、关于框全部汉化；
   `wrapText()` 改为按 UTF-8 码点逐字符断行，中文长文本不再横向溢出屏幕。
6. **USB 发送服务检测（v11 新增）**
   NRO 每 3 秒探测一次 PC 发送服务，PC 点「停止发送」后约 3～5 秒自动刷新列表、
   文件图标消失；重新发送约 3～10 秒刷新出新内容，**无需拔插 USB 数据线**。
   心跳仅在 USB 通道空闲 2 秒后发出，避免干扰正在进行的 NSP 安装。

### 缺陷修复

- **SDK 世代 off-by-one**：下拉选 `0xD` 却生成 `0xC`（加密密钥错代）。NCA 头部是 1 起值，
  读取方一律减 1 再查密钥，现已正确写入 `revision + 1`，并用 A/B 探针验证。
- **WinUSB 导出名误伤**：导出名 `Free` 曾被误译导致「Entry point was not found.」、
  USB 完全无法连接；已复原并加入 6 个驱动导出的预检与中文诊断。
- **解包目录名**：`control` / `data` 改回英文以与生态工具一致，并兼容识别旧版中文「控制」目录。
- **解包输出路径 ASCII 化**：默认目录 `extracted`，中文 / 日文游戏标题折叠为 `_`，
  旧设置文件里残留的中文目录自动回退 —— 避免 Switch 读不了中文路径。
- **进度显示双端同步**：进度文字的产出源与中文前缀查找表保持一致，
  阶段统计、耗时估算与步骤高亮不再停滞。

### 交付形态

- **免安装 .NET 10 的自包含单文件 EXE**（Windows x64，每个约 35 MB），无需安装任何运行时；
- **完整中文的 Switch NRO**，与 PC 端同一版本迭代；
- 每版附 ZIP、SHA256 校验和、逐项对照表与验证报告。

---

## 相对原始版本的优化

上游基线为 GitLab 1.5.7。下表列出本汉化版相对原版的实际改动与验证依据：

| 维度 | 上游 1.5.7 原版 | 本汉化版 v45 | 依据 |
| --- | --- | --- | --- |
| 界面语言 | 全英文（GUI / CLI / TUI / NRO） | 简体中文全端覆盖，约 1200 条词条 | v1、v2、v8、v11 |
| 运行依赖 | 需自行安装 .NET 10 运行时 | 自包含单文件 exe，免安装运行时（win-x64，约 38 MB/个） | v6 |
| Switch NRO | 英文界面，中文长文本会横向溢出 | 全量汉化 + 按 UTF-8 码点断行（697px 单行 → 595px 两行） | v8 |
| SDK / 密钥世代 | 下拉选 `0xD` 实际写入 `0xC`，密钥错代 | 写入 `revision + 1`，A/B 探针验证头部与外部显示一致 | v6 |
| 合并本体 / 更新 / DLC | 分别处理 | 可合并为单一 NSP，内含多份 CNMT | v3 |
| X 按钮删除 | 游戏文件夹行删不掉、孤立输入会「复活」 | 按 Title ID 一次清理全部输入与缓存 | v5、v7 |
| 解包目录名 | `control` / `data` 英文 | 保持英文，另兼容旧中文「控制」目录 | v7 |
| 解包输出路径 | 英文默认目录 | 强制全 ASCII；中文标题折叠为 `_`，旧设置自动回退 | v10 |
| USB 驱动连接 | 依赖 WinUSB / libusbK | 6 个驱动导出预检 + 中文错误诊断 | v9 |
| PC 停止发送后的列表 | 上游原版同样不刷新，必须拔插 USB 线 | 3 秒服务心跳 + 服务变化即自动刷新（3～10 秒） | v11 |
| 压缩进度文字 | 英文阶段文案 | 中文，且产出源与查找表双端同步，进度/高亮正常 | v9 |
| 发送流程提示 | 英文 | 共享数量、局域网/防火墙、Zadig/DBI 驱动说明全中文 | v11 |
| 版本参数输入 | 手写命令行参数 | 下拉可选 + 自定义可读版本号 / 十六进制值 | v3、v4、v5 |
| 发布形态 | 仅源码 | ZIP + 2 个免运行时 EXE + 中文 NRO + SHA256 校验 + Release | v6～v11 |

> 说明：v11 的「PC 停止发送后列表不刷新」经与零改动基线逐文件 diff 确认是**上游原版就有的行为**，
> 不是汉化引入的缺陷；本汉化版额外增加了发送服务检测，属于主动增强。
> 逐版改动与验证结论见 [CHANGELOG.md](CHANGELOG.md)。

---

## 版本记录

| 版本 | 主要内容 | 验证 |
| --- | --- | --- |
| v1～v5 | 全量汉化、合并 NSP、SDK/系统版本下拉、DLC 文件名、X 按钮、关于窗口 | 编译 + 参数链路 + GUI 实测 |
| v6 | 两处漏译、SDK 世代 off-by-one 修复、**免安装 .NET 8** | A/B 探针，12/12 断言 |
| v7 | 游戏文件夹行删除、解包目录名回英文并兼容旧目录 | 行为级反射 A-B，13/13 断言 |
| v8 | NRO 全量汉化、中文换行、首次重编 NRO | 32/32 新中文、30 条旧英文 0 残留 |
| v9 | NRO 四处漏译、`Free` 导出名复原、进度映射双端同步 | 60/60 断言 + 系统 DLL 导出表 6/6 |
| v10 | 解包输出路径 ASCII 化、旧设置兜底、输出名折叠 | 34/34（含 3010 纯 ASCII 零回归用例） |
| v11 | EXE 发送流程汉化、USB 服务心跳、服务变化自动刷新 | 94/94 + 状态机行为模拟 6/6 |
| v12 | EXE 估算行漏译、NRO 解包收尾「位于」→「用时」 | 40/40；EXE/NRO 同步重编 |
| v13 | **修复 USB 连续传输 2～3 GB 后主机崩溃 2162-0002 (0x4a2)**（心跳与安装抢同一端点/缓冲） | 51/51；仅 NRO 重编，行为模拟并发 post 3→0 |
| v14 | 修复 EXE 发送死锁（锁序反转）、NRO 输出目录误判、4 处漏译 | 77/77；EXE + NRO 双端重编 |
| v15 | 实机反馈 7 项：journal 改名失败中断安装、装完仍留进度、插线等 30 s、多 NSP 播报错乱、详细信息拖窗卡顿、SDK 文案、默认 1024×768 | 105/105；双端重编，行为模拟 5/5 |
| v16 | 装完后进度残留与状态栏冻结（时间函数缺时间推进） | 51/51；仅 EXE 重编，行为模拟 5/5 |
| v17 | **跟随上游 GitLab v1.5.0 rebase**：重建全部既有汉化与自定义功能，NRO 帮助页与字体链同步 | 全量重编 + 逐条译文资产重建 |
| v18～v19 | PC GUI 补译与功能重建、发送会话进度与列表残留修复、发送按钮显示状态修复 | 双端重编 + 行为级模拟 |
| v20 | **跟随上游 v1.5.1 rebase**；整行配对译文语义错位扫描 | 五层断言（译文/功能/语义/模拟/二进制） |
| v21 | **整合打包方案锁定**：弃用上游原生实现，恢复 1.4.3 起自建的每标题一份 CNMT 方案；GUI 布局幂等、日志栏不闪烁 | 双端行为模拟 120 帧零闪烁 |
| v22 | NRO 50 张截图逐条补译、7 个中文帮助主题、简中共享字体回退链与按码点折行 | 31/31 三层取证 |
| v23 | NRO 16 张截图补译、3 处帮助页换行；**NRO 整合打包对齐 EXE 自建方案**（按 ApplicationId 全量收集 DLC） | 58 项补丁 / 50/50 验证 |
| v24 | 双端 9 张截图补译、空间提示措辞、`min→分钟` / `was→压缩前`、`over the network` 补译 | 24 项补丁 / 48/48 验证 |
| v25 | NRO「游戏是否启动」确认框与同链路问题报告页补译（12 处可见 UI） | 10 项补丁 / 41/41 验证 |
| v26 | 双端全量重编 | 7 项回退补丁 / 38/38 三层取证 |
| v27 | **跟随上游 v1.5.7 rebase**：跨 1.5.2～1.5.7 六版本，重建全部汉化与自建功能 | 36/36；EXE 2/2 + NRO 48 对象 |
| v28 | 28 张截图补译；修复 TF 卡测试格式串被误译导致同名覆盖 | 72/72 |
| v29 | 引号 / 悬挂标点成对不断行；SD 卡检查页与容量提示补译 | 88/88 |
| v30～v32 | 默认视图回「待处理」；NCA 损坏名归属补译；长错误分段；日志按 \n 拆条 | 71→78→92（累计） |
| v33 | **游戏分身 / 改 TID**：右键编辑 TID、统一 delta 平移本体 / 更新 / DLC 关联 ID；4 次实测修订（文件夹行 / DLC 平移 / token 复位 / 详情操作） | 118/118 |
| v34～v37 | 解包 DLC 文件夹识别与打包；多 DLC 各自一行；只拖本体不再自动抓 DLC | 142→166→172（累计） |
| v38 | 改 TID 保存即打包 | EXE 2/2 |
| v39 | NRO 按 Y 全选崩溃修复 | NRO 48 对象 0 错 |
| v40～v41 | NRO 帮助文案分行与中文折行按指定断点固定 | 212→228 |
| v42 | NRO 详情页英文回归补译；EXE「查看内部」分区名与计数中文化 | 241/241 |
| v43 | 改 TID 后发送新产物；NRO 缺文件继续队列；发送进度文案对齐 | 255/255 |
| v44 | EXE 发送态实测居中；NRO 完成结果显示「占用 xxx MB」 | 263/263 |
| v45 | EXE 发送态恢复右对齐（与表头同轴）；本轮仅 EXE 重编，NRO 沿用 v44 | 262/262 |

**v17～v26 累计要点**：跟随上游 1.5.0 → 1.5.1 两次 rebase 并重建全部汉化；
整合打包固定为自建方案（按 ApplicationId 全量收集 DLC、每标题一份 CNMT，PC 与 Switch 一致）；
USB 事务级互斥、发送服务心跳与自动刷新、按文件判定发送完成、journal 重试与直写兜底；
简中系统共享字体回退链与中文按 UTF-8 码点折行；累计处理 50 + 16 + 9 + 1 张实机截图反馈；

**v27～v45 累计要点**：跟随上游 1.5.7 rebase 并重建全部汉化与自建功能；
新增游戏分身 / 改 TID（含 DLC 平移与保存即打包）、解包 DLC 文件夹识别与打包、改 TID 后发送新产物；
修复 NRO 全选崩溃、缺文件停止整批、帮助文案分行、详情页英文回归；
EXE 补译「查看内部」与详情区域，修正取消发送 token 复位、详情页操作失效、多行日志与长错误分段；
v44 起 NRO 完成结果显示「占用 xxx MB」；累计处理 28 + 6 张实机截图反馈。

完整明细见 [CHANGELOG.md](CHANGELOG.md)。

---

## 免安装运行

1. 从 Releases 下载 `hacbrewpacklz-gui_zh.exe`（图形界面）与 `hacBrewPackLZ_zh.nro`（Switch 端）；
2. 把 `prod.keys` 放在 exe 同目录，或用 `-k` 指定；
3. 拖入游戏文件或文件夹，点「分析」查看预估，再点「压缩」；
4. 输出文件写在源文件旁，文件名以 `[LZ4].nsp` 结尾；
5. 需要传到主机时，用「发送到 Switch」，并配合 Switch 端 NRO（PC 需 WinUSB / libusbK 驱动，
   可用 Zadig 安装，与 DBI 使用同一个驱动）。

历史 v5 及更早版本是 framework-dependent 构建，需要自行安装 .NET 8，且含 SDK 版本缺陷，
**请勿用于正式打包**。

---

## 从源码编译

环境：.NET 10 SDK（见 `global.json`），Windows x64。

```bat
:: 需 .NET 10 运行时的常规构建
dotnet build hacbrewpacklz.csproj -c Release
dotnet build gui/hacbrewpacklz-gui.csproj -c Release

:: 免运行时自包含单文件
dotnet publish hacbrewpacklz.csproj -c Release -r win-x64 --self-contained true ^
  -p:PublishSingleFile=true -p:IncludeNativeLibrariesForSelfExtract=true
dotnet publish gui/hacbrewpacklz-gui.csproj -c Release -r win-x64 --self-contained true ^
  -p:PublishSingleFile=true -p:IncludeNativeLibrariesForSelfExtract=true
```

若构建环境无法访问 NuGet（例如受限沙箱），可离线装配官方
`Microsoft.NETCore.App.Runtime.win-x64` 运行时包后用 `--no-restore` 发布。
Switch 端 NRO 需要 devkitPro / libnx，编译方式见 `switch/README.md`。
上游源码逐行对照见 `upstream/hacbrewpacklz-upstream-source.zip`。

---

## 目录结构

| 路径 | 内容 |
| --- | --- |
| `src/` | C# 核心：NCA / NSP / CNMT / LZ4 / 选项 / 会话 / 校验等（已汉化并增强） |
| `gui/` | Win32 自绘图形界面（1.5.1 起分页重构，关于页在 `Pages.cs`） |
| `switch/` | Switch 端 NRO 源码（C++，全量汉化 + 路径 ASCII 化 + USB 服务心跳） |
| `docs/`、`tests/`、`selftest/`、`tools/`、`assets/` | 上游文档、测试、工具与资源 |
| `screenshots/` | 本汉化版界面截图 |
| `upstream/hacbrewpacklz-upstream-source.zip` | **原始上游源码快照**（打包为 ZIP，已排除 `.git` 与二进制） |
| `upstream/README-upstream.md` | 上游英文 README 原文 |
| `CHANGELOG.md` | v1 → v45 逐版改动记录 |
| `LICENSE` | GNU GPL-2.0 原文 |

---

## 与上游的关系

- **上游仓库**：<https://gitlab.com/ismaellozanoperezserrano/hacbrewpacklz>，版本 1.5.7，许可证 GPL-2.0。
- 本仓库只做**本地化与功能增强**，不改动上游任何文件；`upstream/` 内的 ZIP 是原版源码原样快照，便于逐行对照。
- 汉化采用「基线副本 + 精确字节补丁」流程：每版一份独立补丁脚本，编译前逐字节重放校验，
  编译后做 `#US` / `#Strings` 堆二进制核验、A-B 行为级反射验证、状态机行为模拟与无运行时实测。
- 依据 GPL-2.0，本仓库同样以 GPL-2.0 发布，修改后源码一并公开。

---

## 已知限制

- 免运行时 EXE 仅提供 **Windows x64**；Linux / macOS 需按上游方式自行编译。
- 开发环境没有 `prod.keys`、真实 NSP 样本与真实 Switch + WinUSB 设备：
  合并打包、密钥世代写入、USB 传输安装、USB 端点真机时序（尤其 v11「通道空闲 2 秒」门槛）
  仅完成编译 / 源码断言 / 二进制核验 / 行为模拟验证，**建议实机打包后运行 `--verify` 复核**。
- 全部游戏安装完毕后，PC 端共享服务器为常驻设计，**需手动点「停止」结束共享**（v17 自动停止需求暂未落地）。
- Switch 端 NRO 为 ISC + curl stub 验证构建（缺 ntfs-3g / lwext4 / curl 三个 portlibs），
  在线更新不可用，NTFS / ext4 移动硬盘可能无法读取。
- v10 之前版本生成的中文输出目录 `sdmc:/hacBrewPackLZ/已解包/` 不会自动迁移，
  请手动删除或把内容移入 `extracted/` 后重新解包。
- 本项目不包含、也不提供任何 Nintendo 密钥或游戏文件。

---

## 致谢

- 上游作者与 [hacBrewPackLZ](https://gitlab.com/ismaellozanoperezserrano/hacbrewpacklz) 项目，GPL-2.0。
- [NSC_BUILDER](https://github.com/whatobiplays/NSC_BUILDER) · 整合打包实现参考
- 汉化作者：**illyasever** · <https://space.bilibili.com/36010>
