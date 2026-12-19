/*
 * ============================================================================
 *  BaiqinUninstaller.h
 *  柏钦软件工作室 · 控制台卸载器（内部声明，配置全部来自 ../BaiqinSetup.h）
 * ----------------------------------------------------------------------------
 *  本头文件不重复定义配置常量，仅包含上级共用配置头，保证与安装器对称。
 * ============================================================================
 */
#pragma once

#include "../BaiqinSetup.h"
#include <windows.h>

/* 读取安装目录：优先注册表 InstallLocation，缺失则回退到自身所在目录 */
BOOL BaiqinResolveInstallPath(LPWSTR outPath, DWORD cch);

/* 目录归属守卫：确认目录确为本软件专属（专属末级名或存在标识文件） */
BOOL BaiqinDirIsOwned(LPCWSTR dir);

/* 递归删除安装目录内容，跳过正在运行的卸载器本体；返回是否完成 */
BOOL BaiqinPurgeInstallDir(LPCWSTR installDir, LPCWSTR selfExe);

/* 删除正式卸载注册表项与暂存键 */
BOOL BaiqinRemoveRegistryEntries(void);

/* 删除桌面 / 开始菜单快捷方式 */
BOOL BaiqinRemoveShortcuts(LPCWSTR installDir);

/* 释放内嵌副本到 %temp%，写交接 ini，拉起副本后由本程序退出；返回是否已拉起副本 */
BOOL BaiqinLaunchCleanupCopy(LPCWSTR selfExe, LPCWSTR installDir, DWORD selfPid);
