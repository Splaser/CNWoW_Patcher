# CN-WoW Patcher

国服《魔兽世界》客户端修复工具，解除模型和谐并恢复当前版本载入界面。Windows x64 / C++23，静态链接 Zydis。补丁只写入目标进程内存。

## 使用

运行 `CN-WoW Patcher.exe` 并保持后台运行，游戏从战网启动。「打开战网」找不到启动器时会尝试 `battlenet://` 协议。关闭窗口会隐藏到托盘。

- 游戏支持多开。补丁器只运行一个实例，重复启动会唤回已有窗口。
- 状态栏显示客户端的界面、默认值和 CVar 回读结果。多开时每 5 秒按启动时间轮播，显示 PID。启动窗口结束后仍可只读检测当前状态。访问失败会显示原因，并在启动窗口内按 1 秒间隔重试。游戏若以管理员身份运行，补丁器需要同等权限。
- 「混乱模式」仅用于正式服。右击可按资料片选择载入界面，悬停可查看适用范围及 3.0 界面的已知问题。
- UTF-8 日志位于 `%LOCALAPPDATA%\CN-WoW Patcher\cnwow_pin.log`。鼠标移入窗口后可右击底部提示，打开日志目录或反馈。
- 「彻底退出」会结束补丁器。「处理完成后自动退出」默认关闭，启用后须至少一项补丁验证成功，并等当前客户端的处理窗口和后台任务结束。
- 将「打开战网」按钮里的滑块拖到最右端，本轮验证成功后会启动 20 秒退出倒计时。点击按钮或拖回滑块即可取消。
- macOS 移植：[vecelli12/CNWoW-Patcher-Mac](https://github.com/vecelli12/CNWoW-Patcher-Mac)。

## 原理

- **反和谐**仅处理 `portal=CN`。程序核对 PE 映像并解码注册代码，确认签名及写入目标位于可写数据节。启动后前 10 秒持续锁定默认值，后 10 秒每 50 毫秒补写。服务对象通过校验后才同步其值，经典系只更新验证过的数值三元组。处理结束后回读默认值和 CVar。
- **载入界面**仅处理 `textLocale=zhCN` 的正式服。20 秒内按客户端轮转全量扫描，优先扫描私有堆，以 8 MiB 分片同时寻找 DB2 原始副本、运行时表及描述符。根据原始副本进行局部扫描时，首次验证成功后继续复查最多 1.5 秒，处理随后出现的副本。每个候选均单独进行写前校验和写后回读。
- WTF 配置以最后一条同名 `SET` 为准，最后一条格式错误时忽略该设置。

## 偏移配置

默认偏移随 EXE 发布。程序对每个客户端进程独立扫描，完成写入及回读验证后可将更新的偏移保存到 `%LOCALAPPDATA%\CN-WoW Patcher\CN-WoW Patcher.ini`。

需要手动覆盖时，可将 `CN-WoW Patcher.ini` 放在 EXE 同目录。其修改时间须晚于 EXE 和缓存。每次启动时按该规则选择手动配置或缓存，缺失项使用内置默认值。手动配置由用户维护。

| 键 | 用途 |
|---|---|
| `uncensor_rva`、`sig_rva` | 默认值地址与 `sete bl` 签名提示 |
| `svc_rva` | 备用服务指针位置 |
| `region_rva` | 区域诊断，可留空 |
| `svc_value_off` | 服务对象默认值字段提示 |
| `[retail] expan_pairs` | 原始副本和描述符的两个扫描前缀，例如 `0x0600, 0x403F`。缺失、无效或无结构命中时使用单字节扫描 |

需要手动刷新 INI 时，可在游戏进入登录界面后运行 `python tools/scan_offsets.py --write`（需 `pefile`）。详细日志保留最近 20 次运行，历史大小上限为 4 MiB。

## 编译与测试

需要 CMake 3.24+、Git 和支持 C++23 的 Windows x64 工具链。以下命令使用 Visual Studio。发布工作流会在打包前运行同一套测试。

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

可执行文件和许可证位于 `build/Release/`。

## 许可证

Apache License 2.0，见 [LICENSE](LICENSE) 和 [NOTICE](NOTICE)。
