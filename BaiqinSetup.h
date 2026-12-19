/*
 * ============================================================================
 *  BaiqinSetup.h
 *  Baiqin Studio - shared config (single source for installer and uninstaller)
 * ----------------------------------------------------------------------------
 *  - This header is not listed in any vcxproj; it expands via #include only.
 *  - All paths are resolved at runtime; no hard-coded absolute paths.
 *  - The RC-imported file names below are ANSI literals shared by the .rc
 *    script and the C++ sources. Everything else is wide-char config and is
 *    hidden from the resource compiler via RC_INVOKED.
 * ============================================================================
 */
#pragma once

/* RC 编译时导入的外部文件名（纯 ASCII 窄字符串，独立小共享头，供 .rc 与 cpp 同源引用） */
#include "BaiqinResFiles.h"

#ifndef RC_INVOKED

/* ---- 品牌与版本（注册表 DisplayName / DisplayVersion 使用） ---- */
#define BAIQIN_DISPLAY_NAME        L"局域网远控神器"
#define BAIQIN_PUBLISHER           L"柏钦软件工作室"
#define BAIQIN_APP_NAME_EN         L"Baiqin"
#define BAIQIN_VERSION             L"2.42.0.0"

/* ---- 落地文件名（释放到安装目录，均不含下划线） ---- */
#define BAIQIN_UNINSTALLER_NAME    L"BaiqinUninstaller.exe"
#define BAIQIN_ICON_NAME           L"k01.ico"
#define BAIQIN_INSTALL_LOG         L"BaiqinInstall.log"

/* 卸载自清理代理：主卸载器释放到 %temp% 的后台副本 exe 与交接 ini 文件名 */
#define BAIQIN_COPY_TMPNAME        L"BaiqinUninstallerCopy.exe"
#define BAIQIN_TEMP_INI            L"BaiqinUninstallerTemp.ini"
#define BAIQIN_COPY_AGENT_FLAG     L"/agent"
/* 交接 ini 的节名与键名（副本运行时读取） */
#define BAIQIN_INI_SECTION         L"Baiqin"
#define BAIQIN_INI_INSTALLDIR      L"InstallDir"
#define BAIQIN_INI_SELFEEXE        L"SelfExe"
#define BAIQIN_INI_PID             L"Pid"

/* 落地到安装目录的临时数据包名（解压后即删）。解压引擎按文件头签名识别格式，
 * zip / 7z 均可解开，扩展名无需跟随主包格式；换主包格式只改 BaiqinResFiles.h。 */
#define BAIQIN_PAYLOAD_TMPNAME      L"BaiqinPayload.tmp"

/* ---- 主入口程序（解压后，快捷方式目标；相对安装根，可按实际修改） ---- */
#define BAIQIN_MAIN_EXE            L"BaiqinLANRemoteControlMaster.exe"

/* ---- 快捷方式 ---- */
#define BAIQIN_SHORTCUT_NAME       L"局域网远控服务管理"
#define BAIQIN_START_MENU_FOLDER   L"柏钦软件工作室"

/* ---- 默认安装路径（免管理员；根目录运行时由环境解析，不写死绝对路径） ----
 *  BAIQIN_DEFAULT_PARENT_CSIDL：父根取 SHGetFolderPathW 的 CSIDL 常量。
 *    常用可选：CSIDL_LOCAL_APPDATA（%LocalAppData%，免管理员，推荐）、
 *              CSIDL_PROGRAM_FILES（%ProgramFiles%，通常需管理员）、
 *              CSIDL_PROGRAM_FILESX86、CSIDL_APPDATA（%Roaming%）。
 *  BAIQIN_DEFAULT_MIDDIR：父根与末级之间的中间层级，可用反斜杠再分层；
 *    不需要中间层时设为 L""（空串），拼接时自动跳过，不会多出反斜杠。
 *  BAIQIN_DEFAULT_LASTDIR：最后一层文件夹名（安装落点目录），可自行配置；
 *    无论默认路径、GUI 浏览选择还是命令行 /dir，最终都会在所选父目录下
 *    追加此专属末级文件夹（末段同名自动去重），软件文件只落在该文件夹内。
 *  最终默认路径 = 父根 \ MIDDIR \ LASTDIR。
 */
#define BAIQIN_DEFAULT_PARENT_CSIDL  CSIDL_LOCAL_APPDATA
#define BAIQIN_DEFAULT_MIDDIR        L"Programs"
#define BAIQIN_DEFAULT_LASTDIR       L"LANRemoteControlWebService"

/* ---- 注册表：暂存区（私有，HKCU 免管理员，不进控制面板） ---- */
#define BAIQIN_PENDING_KEY_ROOT    L"Software\\Baiqin"
#define BAIQIN_PENDING_KEY         L"Software\\Baiqin\\SetupPending"
/* 暂存键内的值名 */
#define BAIQIN_PENDING_VAL_PATH    L"InstallPath"
#define BAIQIN_PENDING_VAL_STAGE   L"Stage"
#define BAIQIN_PENDING_VAL_DESKTOP L"DesktopShortcut"
#define BAIQIN_PENDING_VAL_START   L"StartMenuShortcut"
#define BAIQIN_PENDING_VAL_TIME    L"Stamp"

/* ---- 注册表：正式卸载项（HKCU 免管理员，进入控制面板应用列表） ---- */
#define BAIQIN_UNINSTALL_KEY       L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\LANRemoteControlWebService"

/* ---- 开机自启动（HKCU Run，免管理员，随用户登录自启；卸载时同步删除） ---- */
#define BAIQIN_AUTOSTART_EXE      L"Baiqin01.exe"   /* 自启动程序名，相对安装根 */
#define BAIQIN_AUTOSTART_KEY      L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"
#define BAIQIN_AUTOSTART_VALNAME  L"局域网远控神器"   /* Run 项下的值名 */

/* ---- 资源符号名（安装器 RC 内嵌：主包 / 卸载器 / ico） ---- */
#define BAIQIN_RES_ZIP             L"BAIQINZIP"
#define BAIQIN_RES_UNINSTALLER     L"BAIQINUNINST"
#define BAIQIN_RES_ICON            L"BAIQINICON"      /* 标准 ICON 资源：窗口/任务栏/任务管理器/徽章 */
#define BAIQIN_RES_ICONFILE        L"BAIQINICONFILE"  /* RCDATA 图标副本：运行时释放 */
#define BAIQIN_RES_LOGO            L"BAIQINLOGO"      /* RCDATA 高清PNG：仅左上角品牌徽章使用 */
#define BAIQIN_RES_7ZA             L"BAIQIN7ZA"      /* RCDATA 免安装7za引擎：直接解压，不依赖系统tar.exe */
#define BAIQIN_RES_COPY            L"BAIQINCOPY"     /* RCDATA 后台清理代理副本 exe（卸载器内嵌，释放到 temp） */

/* ---- 行为参数 ---- */

/* ---- 安装阶段标记（写入暂存键 Stage，供异常恢复判断） ---- */
#define BAIQIN_STAGE_PENDING       L"Pending"      /* 已选路径，尚未写盘 */
#define BAIQIN_STAGE_RELEASED      L"Released"     /* 资源已释放 */
#define BAIQIN_STAGE_UNZIPPED      L"Unzipped"    /* 解压完成 */
#define BAIQIN_STAGE_REGISTERED    L"Registered"  /* 正式注册表与快捷方式已写 */

#endif /* RC_INVOKED */
