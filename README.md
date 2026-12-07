# 薔薇ノ木ニ薔薇ノ花咲ク 復刻版 転区补丁（StartJP）

> 让这部日文游戏在中文 Windows 上正常启动、正常读写的**注入式转区启动器**。
> 不需要 Locale Emulator，不改系统区域设置，不动注册表，不修改游戏文件。

- 适用游戏：`薔薇ノ木ニ薔薇ノ花咲ク 復刻版` / `Bara_re.exe`（32 位）
- 适用系统：Windows 10 / 11（64 位系统上运行 32 位游戏）
- 当前版本：**v1.1**

## 目录

- [症状](#症状)
- [快速开始](#快速开始)
- [为什么需要它](#为什么需要它)
- [工作原理](#工作原理)
- [兼容性](#兼容性)
- [从源码构建](#从源码构建)
- [排查](#排查)
- [卸载](#卸载)
- [已知限制](#已知限制)
- [免责声明](#免责声明)
- [更新日志](#更新日志)
- [许可](#许可)

## 症状

直接双击 `Bara_re.exe` 时，游戏能启动，但出画面时提示缺少资源，窗口标题变成：

```
SystemCommand  LOADDWQ ERROR
LOAD DWQ ERROR(File Not Found)
bg\bg乱码01
```

同时游戏目录里可能留下 `*.crash.dmp` —— 那是 Locale Emulator 2.4 在 Windows 11
上注入崩溃的残留。

> 注意：**磁盘上的文件本身是好的**。资源管理器里 `dwq\bg\bgスタート01.dwq` 显示正常，
> 坏的只是游戏进程内部的编码解释。

## 快速开始

1. 到本仓库的 [Releases](../../releases) 页面下载最新的 `StartJP-locale-patch-vX.Y.zip`
2. 解压，把里面的文件放进**游戏安装目录**（和 `Bara_re.exe` 同一层）：

   ```
   StartJP.exe
   JPShim.dll
   使用说明.txt
   CreateShortcut.cmd   （可选）
   ```

3. 双击 `StartJP.exe` 开玩。

想省事的话双击 `CreateShortcut.cmd`，会在桌面生成带游戏图标的快捷方式。

⚠️ **不要再双击 `Bara_re.exe` 启动**，那样还是会缺资源。建议加白名单
（杀毒软件可能拦截进程注入）。

## 为什么需要它

游戏引擎是「静态 CRT + ANSI 接口」的老式 32 位程序，资源文件名本身是日文：

```
dwq\bg\bgスタート01.dwq
```

引擎内部用 Shift-JIS(CP932) 保存这些名字，然后交给 `CreateFileA` / `FindFirstFileA`
这类 ANSI 接口去打开。中文版 Windows 的代码页（ACP）是 936(GBK)，同一串字节被按
GBK 解释，就变成了一个**不存在的乱码文件名**，于是报「缺资源」。

再叠加一个坑：游戏用 `SHGetSpecialFolderLocation` 拿到存档目录，路径里带中文：

```
C:\Users\<用户名>\OneDrive\文档\CYCrose\bara_re\sav
```

如果只把进程的代码页硬改成 932，这个路径又会解不出来 —— 存档能写进去，但读档列表
是空的。

所以需要的不是「换个代码页」，而是**两个方向都能自适应的路径解析**。

## 工作原理

### 注入时机

`StartJP.exe` 先用 `CREATE_SUSPENDED` 创建游戏进程，趁主线程还没跑起来，
用 `CreateRemoteThread(LoadLibraryW)` 把 `JPShim.dll` 注入进去，然后 `ResumeThread`。
所以游戏执行第一条指令时，钩子已经就位。

### 钩子（只改当前进程的导入表）

| 分类 | 处理 |
| --- | --- |
| 代码页 | `GetACP` / `GetOEMCP` → 932 |
| 区域 | `GetUserDefaultLCID` / `GetSystemDefaultLCID` → `0x0411` (ja-JP) |
| 编码转换 | `MultiByteToWideChar` / `WideCharToMultiByte` 遇到 `CP_ACP` 时按 932 |
| 文件（ANSI） | `CreateFileA`、`FindFirstFileA`、`GetFileAttributesA`、`CreateDirectoryA`、`CopyFileA`、`MoveFileA`、`DeleteFileA`、`SetCurrentDirectoryA`、`GetCurrentDirectoryA`、`GetModuleFileNameA`、`LoadLibraryA` 全部转成 W 版 |
| 文件（宽字符） | `CreateFileW`、`FindFirstFileW`、`GetFileAttributesW`、`CreateDirectoryW`、`DeleteFileW`、`CopyFileW`、`MoveFileW` 加「反混淆」回退 |
| 文本 / UI | `MessageBoxA`、`TextOutA`、`CreateFontA`、`SetWindowTextA`、`CreateWindowExA` 按 932 转换（顺带修好标题栏乱码） |

### 双码页路径策略

两个方向对称地做「先 932，失败再 936」：

- **ANSI → Unicode**：先按 932 解；打开失败时把同样的字节按 936 再解一次。
  这样日文资源名（932）和含中文的存档目录（936）都认。
- **Unicode → 文件**：先按原样打开；失败时把宽字符串**按 932 编回原始字节**，
  再按 936 重新解码。这一步是专门用来还原
  `文档 → ﾎﾄｵｵ` 这种由 `MultiByteToWideChar(CP_ACP)` 造成的混淆，也就是 v1.1
  修复「存了档但列表里看不到」的关键。

### 为什么不用 Locale Emulator

Locale Emulator 2.4.0.0（2018 年的构建）在 Windows 11 Build 26200 上注入即崩溃，
游戏目录里留下 `*.crash.dmp`。本补丁只做编码层转区，不碰系统、不写注册表，
也不依赖外部注入框架，因此不会与之冲突（建议把 LE 卸掉或至少不要同时用）。

## 兼容性

- ✅ 游戏安装路径任意：含中文、日文、空格、非系统盘都可以（**补丁内没有写死任何路径**）
- ✅ 用户名不同、Documents 被 OneDrive 重定向、系统盘不是 C: 都可以
- ✅ Windows 10 / Windows 11，64 位系统跑 32 位游戏
- ❌ 只支持 32 位目标程序（本作即 32 位）
- ⚠️ 杀毒软件可能对「进程注入」报毒，需要加白名单

## 从源码构建

需要 Visual Studio 2022/2026 的 **x86** 工具链（`cl.exe`、`rc.exe`）。

```bat
cd src
build.cmd
```

产物在 `src\out\`：

| 文件 | 说明 |
| --- | --- |
| `StartJP.exe` | 启动器（W 子系统，无窗口） |
| `JPShim.dll` | 注入的转区模块（必须和启动器同目录） |
| `JPTest.exe` | 自检工具：打印 ACP / LCID 并尝试打开日文资源名 |

`JPTest.exe` 可用于验证补丁是否生效：

```bat
JPTest.exe                                  :: 直接跑：ACP=936，打开失败
StartJP.exe JPTest.exe                      :: 经启动器：ACP=932，打开成功
```

结果写入当前目录的 `_jp_test_result.txt`。

## 排查

```bat
StartJP.exe -log      :: 记录游戏自己的 stdout/stderr 到 %TEMP%\Bara_re_child.log
StartJP.exe -trace    :: 记录全部文件访问到 %TEMP%\JPShim_trace.log
StartJP.exe -h        :: 帮助
```

日志位置：

| 文件 | 内容 |
| --- | --- |
| `%TEMP%\JPShim.log` | 每次启动一行 `pid=... hooks=NN`，钩子数 18~22 正常，`0` 表示注入失败 |
| `%TEMP%\JPShim_trace.log` | `-trace` 时的详细文件访问记录（超过 8 MB 自动停写） |
| `%TEMP%\Bara_re_child.log` | `-log` 时游戏自己输出的错误信息 |

常见问题：

- **注入失败**：安全软件拦截。把 `StartJP.exe`、`JPShim.dll` 加入信任；
  游戏装在 `Program Files` 下时需右键「以管理员身份运行」。
- **仍然缺资源**：确认是双击 `StartJP.exe` 而不是 `Bara_re.exe`；
  再确认 `JPShim.log` 里 `hooks` 不为 0。

## 卸载

删除 `StartJP.exe`、`JPShim.dll`、`CreateShortcut.cmd`、`使用说明.txt`
以及桌面快捷方式即可。游戏本体没有被修改过，官方卸载器可正常卸载。

## 已知限制

- 只在 `薔薇ノ木ニ薔薇ノ花咲ク 復刻版` 上完整验证过。理论上其它「32 位 + ANSI 接口」
  的日文游戏也能用（例如拖拽别的 exe 到 `StartJP.exe` 上），但未逐一测试。
- 钩子只作用于**主模块的导入表**。若某个游戏把文件访问放在额外加载的 DLL 里，
  需要扩展 `JPShim.dll`（欢迎提 issue）。
- 不含任何游戏数据，不能替代游戏本体。

## 免责声明

- 本补丁**不包含游戏本体**、不破解、不修改游戏资源，仅做进程内的字符编码转换。
- 请配合**自己购买的正版游戏**使用。
- 因使用本补丁产生的任何问题由使用者自行承担。

## 更新日志

### v1.1

- 修复：存档能写入磁盘，但读档 / 存档列表里看不到（宽字符路径枚举失败）
- 修复：游戏窗口标题栏乱码
- 新增：`-log` / `-trace` 排查开关
- 新增：启动器图标与版本信息、`-shortcut` 一键建桌面快捷方式

### v1.0

- 首个可用版本：IAT 钩子实现 CP932 转区，解决 `LOADDWQ ERROR`
- ANSI 路径的 932/936 双码页回退

## 许可

代码以 [MIT](LICENSE) 许可发布。游戏本体及相关素材版权归 CYCLONE / CYC ROSE 所有。
