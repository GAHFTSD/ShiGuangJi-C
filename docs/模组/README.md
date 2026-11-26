# 模组插件 · 框架与目录

「模组」是内置插件 `mods.dll`，不是第三方插件。它复用仓库原有分层：

```
src/modules/mods/
├─ module.c          入口 / 频道分发 / 设置 / 源绑定 / 游戏库只读视图
├─ mods.h            模块内部契约
├─ catalog.c         按游戏分片的目录缓存、搜索/分页、快照导入
├─ providers.c       Thunderstore 同步、解析、下载地址解析、同步状态
├─ download.c        WinHTTP 下载、ZIP 预检、解压、安装清单、启停、卸载
├─ conflict.c        冲突规则 + 本地证据 + 结论
├─ module.json       清单（builtin，channels=["mods:"]）
└─ test/             后端测试台（不进发布包）
ui/js/modules/mods.js   页面（左栏游戏库优先 + 浏览/已安装/下载/冲突/本地管理）
docs/模组/
├─ README.md          本文件：框架、扩展点、数据边界
├─ 设计.md            完整设计与实施记录
├─ 快照格式.md        第三方面板快照的导入格式（不含任何个人数据）
└─ 参考-思路.md       早期方案草稿（历史参考，按 C# 写，已不适用）
```

## 1. 职责边界

| 数据/动作 | 归属 |
|---|---|
| 游戏库、`modDir`、启停、工坊目录 | `games.dll`（**只读**） |
| 源绑定、目录快照、下载队列、安装清单、冲突结论、规则库 | `mods.dll` |
| 窗口/浏览器、文件、HTTP、对话框、事件 | 宿主 |

插件只写 store 的 `mods` 命名空间和 `<数据目录>\mods\`；**不写 `games`**。
需要改 MOD 目录时由页面调用 `games:setModDir` / `games:useSuggestedModDir`。

## 2. 频道与事件

- 频道前缀：`mods:`
- 事件前缀：`mod:mods:*`（`preload.js` 只放行 `plugin:` / `mod:`）
- 典型频道：`status / gamesMeta / sources / bind / sync / syncStatus / list / detail /
  checkInstall / download / queue / installed / toggle / uninstall / import /
  importSmods / conflicts / rules / rulesImport / rulesExport / rulesReset`
- 异步操作返回 `taskId`，结果通过 `mod:mods:queue`、`mod:mods:installed` 等事件通知。

## 3. Provider 扩展点

Provider 是 `providers.c` 里的一张静态表 + 函数指针（不是动态加载的第三方 dll）：

```c
sync(key)            // 拉取并归一化成 catalog 分片
resolve(pkg, ver)    // 返回 download_url / 外部页面 / 手动导入
```

新增一个来源时：

1. 在 `providers.c` 增加同步/解析函数；
2. 在 `sources_for_game()` / `map_*` 里加“游戏 → 源”的匹配；
3. 目录条目保持统一字段（`packageId/name/owner/pageUrl/versions/...`）；
4. 冲突结论只依赖统一字段，不感知具体来源；
5. 不把来源站的私有数据、账号、短期签名 URL 写进索引。

## 4. 冲突规则扩展点

- 内置结论由 `conflict.c` 的本地证据产生：依赖缺失、重复包、文件覆盖、DLL GUID、
  `mod.info`、Bethesda master 记录；
- 用户规则是 `%APPDATA%\shiguangji\mods\rules\rules.json`，schema 见 `设计.md` §8.5；
- 新规则只增加 `entries`，不改频道结构；`coverage` 必须如实报告未检查项。

## 5. 数据边界（重要）

仓库**不附带**任何第三方模组站点数据集、用户快照、个人项目或个人信息。
需要通过「导入快照」使用的数据由用户自行生成/持有，格式见
[`快照格式.md`](快照格式.md)；插件只读本地文件，不内置爬虫。

## 6. 构建与测试

- 正式构建：`build.ps1 -Only mods`（MSVC）；
- 开发期可用 MinGW 编 `mods.dll` 与模块目录的 `test/modtest.c`；
- 测试台用法见 [`test/README.md`](../../src/modules/mods/test/README.md)。
