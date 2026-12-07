# CN-WoW Patcher

国服《魔兽世界》客户端修复工具：解除模型和谐、恢复当前版本的载入界面。Windows x64 / C++23，静态链接 Zydis。补丁写入仅限目标进程内存。

## 支持的客户端

识别正式服、无限服和经典系安装目录。每个进程启动时独立扫描，客户端更新后同样先扫描。

## 使用

运行 `CN-WoW Patcher.exe` 并保持后台运行（关闭窗口隐藏到托盘），之后从战网正常启动游戏，或点「进入游戏」由程序拉起。两种方式效果一致；「进入游戏」（正式服 `WoW`、无限服 `WoWF`）通过战网的 `--exec` 启动，带登录会话，战网不可用时回退直接启动。经典系（时光/熊猫人/周年/经典旧世）共用 `WoWC` 家族 ID，战网侧不提供命令行直接启动——在 patcher 里选中经典系时按钮置灰（仍可右击切换客户端），点击会提示从战网启动（具体版本在战网启动器里选择）。

- 反和谐只处理 WTF 中明确设置 `portal=CN` 的客户端。
- 「进入游戏」右键可切换客户端，路径自动侦测；支持多开，每个进程独立处理。
- Python 版（参考）：需要 Python 3.8+、`pystray`、`pillow`，运行 `pythonw "CN-WoW Patcher.pyw"`。这套旧版工具使用 INI 里的偏移和自己的扫描流程。
- macOS 可用社区移植：[vecelli12/CNWoW-Patcher-Mac](https://github.com/vecelli12/CNWoW-Patcher-Mac)。

## 原理

**反和谐**：进程启动后，先用只读句柄读取 PE 区段和 x64 异常目录。通配字节用于定位候选，由 Zydis 从函数入口解码，检查 `overrideArchive` 引用、与区域值 5 的比较、`sete bl` 及其后对可写数据区段的字节写入。常量由另一个代码块传入时，会核对两块的展开信息和实际跳转。通过验证的注册位置必须唯一。缺失或有歧义时，日志会显示原因并停止该进程的补丁。通过后才打开写入句柄，在启动后的两分钟内锁定默认值，并在运行时服务对象和字段能复核时将它们归零。

**载入界面**：仅处理 `textLocale=zhCN` 的正式服。DB2 运行时表位于进程动态内存，程序会单独只读查找，运行时条目必须唯一，原始副本若出现也必须唯一。写入前会重读匹配位置。启动窗口内尚未找到运行时表时，可等客户端加载后再查找。界面可切换固定版本或混乱模式。

## RVA 兜底

`CN-WoW Patcher.ini` 与 exe 同目录。C++ 程序读取各客户端的现有键，扫描结果仅在该进程的处理期间使用。客户端更新时，可以单独同步这份 INI 的上游偏移。

| 键 | 用途 |
|---|---|
| `uncensor_rva`、`sig_rva` | 与已解码的写入目标、`sete bl` 地址核对。两者吻合时，也允许在同一函数后段验证名称引用 |
| `svc_rva` | 备用服务指针位置，使用前验证数据区段与运行时对象 |
| `region_rva` | 区域诊断信息的备用位置 |
| `svc_value_off` | 服务对象布局提示 |

全零表示无可用提示。INI 中的版本和 SHA256 注释供人工核对。打开日志可查看扫描错误；详细日志位于 `%TEMP%\cnwow_pin.log`。

## 编译

需要 CMake 3.24+、Git 和支持 C++23 的 Windows x64 工具链。以下命令使用 Visual Studio。CMake 会获取项目固定版本的 Zydis 及 Zycore。

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

可执行文件、INI 和第三方许可证位于 `build/Release/`。
