# 开发辅助（不进发布包）

## modtest.exe

用假的 `SgjHostApi` 直接加载 `mods.dll`，不启动浏览器 / 主窗口，用来验后端频道。

```powershell
gcc -std=c11 -O1 -DUNICODE -D_UNICODE -I ..\..\..\..\third_party\cJSON modtest.c ..\..\..\..\third_party\cJSON\cJSON.c -o modtest.exe -lwinhttp -static-libgcc
```

用法：

```powershell
modtest.exe <mods.dll> <数据目录> <频道> [参数JSON文件或JSON] [--wait]
```

- 数据目录里放一个 `shiguangji.json`，至少要有 `games.list`（测试游戏、`modDir` 指向临时目录）；
- 参数里出现中文/引号时，建议写进 `args.json` 再用 `@args.json` 传入（PowerShell 直接传参会吞双引号）；
- `--wait` 会轮询 `mods:queue`，等下载/安装任务结束；
- 同步任务用 `--waitsync <gameId> <source>` 等 `mods:syncStatus` 变成 inactive。

示例：

```powershell
modtest.exe .\mods.dll .\testdata mods:status
modtest.exe .\mods.dll .\testdata mods:import @args.json --wait
modtest.exe .\mods.dll .\testdata mods:conflicts @args.json
```

> 网络受限时可以用环境变量 `MODTEST_HTTP_FILE=<json文件>` 让 `http_request` 返回本地
> 固定响应，用来验 Thunderstore 的解析/落盘；下载器仍走真实 WinHTTP，所以下载测试建议
> 用本地 `http://127.0.0.1:<port>`。

## 说明

- `modtest` **只用于开发验证**，不参与 `build.ps1`，也不会被编进 `mods.dll` 或
  `ShiGuangJi.exe`。
