# 柏钦轻量自绘安装器（BaiqinSetup）

一套基于纯 Win32 API + GDI+ 的 Windows 安装包制作工程：自绘图形安装向导、控制台卸载器、后台清理副本三个工程组成，零第三方静态库，内置解压引擎，支持版本升级检测、安装目录盘符校验、开机自启与快捷方式写入。

- 当前版本：2.42.0.0
- 适用平台：Windows x64
- 构建工具：Visual Studio 2022（v143 工具集），Release | x64，静态链接 /MT，UTF-8

## 一、功能特性

- **自绘 GUI 安装向导**：无边框窗口、渐变标题栏、圆角按钮与输入框、双缓冲防闪烁、DPI 感知；无参数双击即弹出图形界面。
- **命令行静默模式**：带参数运行即静默安装，便于自动化打包、脚本部署与调试；目录同样经过可用性校验。
- **版本升级检测**：启动时读取注册表卸载项，分四种状态处理——
  - 未安装 / 外来产品：直接进入安装界面；
  - 同版本：提示"本程序已安装，无需重复安装"并退出；
  - 同产品版本不一致：弹出确认框，确定后先卸载旧版、等待收尾，再进入全新安装界面；取消则保留旧版退出。
  - 命令行静默模式不做已安装版本拦截。
- **安装目录多层校验**：通过 `GetDriveTypeW` 判断盘符类型，仅允许本地固定盘（DRIVE_FIXED）；U 盘、可移动磁盘、网络盘、光驱、内存盘一律拦截，并在界面显示红色提示。所选父目录下自动追加专属末级文件夹，软件文件只落在该目录内。
- **解压兜底**：内嵌免安装 `7za.exe` 引擎，按文件头签名识别 zip / 7z 格式，不依赖系统 `tar.exe`。
- **注册表与自启**：HKCU 免管理员写入卸载项与开机自启；安装完成后可选择创建桌面 / 开始菜单快捷方式（默认不勾选）。
- **卸载自清理**：主卸载器控制台执行清理，另在临时目录拉起后台副本；副本自检主卸载器状态，超时 30 秒强制结束；目录清空、卸载键与自启项同步删除。

## 二、目录结构

```
BaiqinSetup/
├─ BaiqinSetup.cpp                  安装器主逻辑（GUI / 静默双模式、升级检测、目录校验）
├─ BaiqinSetup.h                     共享配置（版本、路径、注册表键名、落地文件名）
├─ BaiqinSetup.rc                    安装器资源脚本（图标 / 主包 / 卸载器 / 徽标 / 引擎内嵌）
├─ BaiqinSetup.sln                   Visual Studio 解决方案
├─ BaiqinSetup.vcxproj               安装器工程文件
├─ BaiqinSetup.vcxproj.filters
├─ BaiqinResFiles.h                  RC 编译期导入文件名（窄字符串，源码与 rc 同源引用）
├─ BaiqinSetupGUI.cpp                早期单文件窗口外壳（归档参考，未被当前工程编译）
├─ k01.ico                           应用 / 任务栏图标（仓库内）
├─ LANRemoteControlWebServiceLogo.png  左上角品牌徽标（仓库内）
├─ 7za.exe                           解压引擎【附件提供，不入库，见第四节】
├─ LANRemoteControlWebService.7z      成品业务主包【附件提供，不入库，见第四节】
├─ BaiqinUninstaller/                主卸载器工程（控制台黑窗）
│   ├─ BaiqinUninstaller.cpp / .h / .rc
│   └─ BaiqinUninstaller.vcxproj / .filters
└─ BaiqinUninstallerCopy/            后台清理副本工程（无窗口、无控制台）
    ├─ BaiqinUninstallerCopy.cpp / .h / .rc
    └─ BaiqinUninstallerCopy.vcxproj / .filters
```

## 三、三个工程与编译顺序

工程之间存在编译依赖，必须按以下顺序生成，后一工程的 rc 会内嵌前一工程的产物：

1. **BaiqinUninstallerCopy**：先编译出后台清理副本 exe。
2. **BaiqinUninstaller**：编译主卸载器，并在 rc 内嵌上一步的副本 exe。
3. **BaiqinSetup**：编译安装器，并在 rc 内嵌卸载器 exe、成品主包、图标、徽标与解压引擎。

用 Visual Studio 打开 `BaiqinSetup.sln`，选择 `Release | x64` 依次生成；命令行示例（由你本人在终端执行）：

```
MSBuild BaiqinSetup.sln /t:Rebuild /p:Configuration=Release /p:Platform=x64
```

编译产物位于各工程对应的 `x64\Release\` 目录，**不纳入源码仓库**。

## 四、资源文件说明

源码仓库只跟踪工程与源码；二进制与数据包按三类区分：

- **仓库内保留素材**：`k01.ico`（应用图标）、`LANRemoteControlWebServiceLogo.png`（品牌徽标）。rc 编译时按文件名引用；替换素材时保持同名，或同步修改 `BaiqinResFiles.h`。
- **剥离到发行版附件、不进源码仓库**：
  - `LANRemoteControlWebService.7z`（成品业务主包，被安装的目标软件内容）；
  - `7za.exe`（第三方 7-Zip 解压引擎）。
  - 这两类已在 `.gitignore` 中排除，随 Gitee 发行版（Release）附件单独发布。
- **编译产物**：`BaiqinUninstaller.exe`、`BaiqinUninstallerCopy.exe`，由本地按编译顺序生成，不入库。

### 编译前资源获取（重要）

rc 在编译期就要读取上述业务包与引擎文件，文件缺失会导致资源脚本编译失败。因此：

- 仅阅读源码、不本地编译的使用者，仓库现状即可。
- 需要在本地正式打包时，先从最新发行版附件下载同名文件，放到仓库根目录：
  - 业务包命名 `LANRemoteControlWebService.7z`；
  - 解压引擎命名 `7za.exe`；
  - 与 `BaiqinResFiles.h` 中的文件名保持一致。
- 不建议在源码仓库内提交业务包成品或第三方二进制，以免仓库体积膨胀、混淆软件归属。

## 五、安装行为

- **默认路径**：`%LocalAppData%\Programs\LANRemoteControlWebService`（免管理员，父根运行时由环境解析，不写死绝对路径）。可在 `BaiqinSetup.h` 的三段式配置中调整父根、中间层与末级目录名。
- **卸载注册表项**：`HKCU\Software\Microsoft\Windows\CurrentVersion\Uninstall\LANRemoteControlWebService`，含 DisplayName、DisplayVersion、Publisher、InstallLocation、UninstallString 等字段。
- **开机自启**：`HKCU\Software\Microsoft\Windows\CurrentVersion\Run`，值名「局域网远控神器」，指向安装目录内的自启程序；卸载时同步删除。
- **安装日志**：`BaiqinInstall.log`，跟随所选安装目录，记录释放、解压、注册表、快捷方式等明细。
- **快捷方式**：桌面 / 开始菜单两个复选框默认不勾选，不勾选则不创建 `.lnk`。

## 六、命令行参数

带任意参数运行即进入静默模式，不弹图形界面；无参数则启动 GUI。

| 参数 | 说明 |
| --- | --- |
| `/dir="父目录"` | 指定安装父目录；程序自动在其下追加专属末级文件夹。 |
| `/desktop=1|0` | 是否创建桌面快捷方式，1 为是、0 为否。 |
| `/start=1|0` | 是否创建开始菜单快捷方式，1 为是、0 为否。 |
| `/auto` | 兼容占位参数，当前不单独触发额外动作。 |

示例：

```
BaiqinSetup.exe /dir="D:\App" /desktop=1 /start=0
```

静默模式同样拦截 U 盘 / 网络盘 / 光驱 / 不可写目录；目录不可用时不释放资源、不解压、不写注册表，退出码为 1。

## 七、卸载机制

- **主卸载器**：控制台程序，结束自身目录内的非卸载器进程，删除安装目录、卸载注册表项与开机自启值。
- **后台副本**：由主卸载器释放到系统临时目录，读取交接 ini；主卸载器退出后由副本完成目录收尾。副本自检主卸载器状态，若 30 秒内未结束则强制结束；副本自身按设计留存临时目录，由人工清理，不自动回收。

## 八、二次开发要点

- **版本号**：集中在 `BaiqinSetup.h` 的 `BAIQIN_VERSION`；各 `.rc` 的 VERSIONINFO 需与之保持一致。
- **落地文件名**：主程序、卸载器、图标、日志、临时数据包等名称均在 `BaiqinSetup.h` 配置。
- **主包格式**：解压引擎按文件头签名识别，zip / 7z 均可；更换主包格式只需调整 `BaiqinResFiles.h` 中的文件名。
- **品牌署名**：发布方、开始菜单文件夹名等在 `BaiqinSetup.h` 与各 `.rc` 中统一维护。

## 九、第三方组件与许可

- `7za.exe` 来自 7-Zip 项目，随本工程内嵌仅用于解压；分发成品时请遵守 7-Zip 对应许可条款，并保留其版权与许可声明。
- 本工程自身源码采用 **Apache License 2.0**，版权署名「Copyright 2026 柏钦软件工作室」，完整条款见仓库根目录 `LICENSE` 文件。
