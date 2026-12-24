/*
 * ============================================================================
 *  BaiqinUninstaller.cpp
 *  柏钦软件工作室 · 控制台黑窗卸载器（双击自动执行，无图形界面）
 * ----------------------------------------------------------------------------
 *  流程：
 *    1. 读注册表 InstallLocation，缺失则回退到卸载器自身所在目录；
 *    2. 结束目录内运行中的业务 exe（保留卸载器本体）；优先释放后台副本到 %temp%；
 *    3. 归属守卫通过后，删除安装目录内业务文件 / ico（跳过运行中的本体）；
 *    4. 删除正式卸载注册表项与安装暂存键、开机自启值；
 *    5. 删除桌面 / 开始菜单快捷方式；
 *    6. 写交接 ini 并拉起后台副本，本体退出；副本等待本体退出后删除本体、
 *       空安装目录与 ini，再回收自身。不依赖 WSH / cmd / ps1 / bat。
 *  零第三方依赖，静态 MT，x64 Release。
 * ============================================================================
 */

#include "BaiqinUninstaller.h"

#include <shlobj.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <wchar.h>
#include <fcntl.h>
#include <io.h>

#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "kernel32.lib")

/* ---------------------------------------------------------------------------
 *  工具：取本模块（卸载器）完整路径
 * ------------------------------------------------------------------------ */
static void BaiqinGetSelfPath(LPWSTR outPath, DWORD cch)
{
    DWORD n = GetModuleFileNameW(NULL, outPath, cch);
    if (n == 0 || n >= cch) { outPath[0] = L'\0'; }
}

/* 工具：从全路径剥出所在目录（去掉结尾文件名） */
static void BaiqinDirOf(LPCWSTR full, LPWSTR dir, DWORD cch)
{
    if (full == NULL || full[0] == L'\0') { dir[0] = L'\0'; return; }
    size_t len = 0;
    while (full[len] != L'\0') { ++len; }
    size_t i = len;
    while (i > 0 && full[i - 1] != L'\\' && full[i - 1] != L'/') { --i; }
    if (i > 0) { --i; } /* 保留结尾反斜杠之前的目录部分 */
    if (i >= cch) { i = cch - 1; }
    for (size_t k = 0; k < i; ++k) { dir[k] = full[k]; }
    dir[i] = L'\0';
}

/* ---------------------------------------------------------------------------
 *  1. 解析安装目录：注册表优先，自身目录兜底
 * ------------------------------------------------------------------------ */
BOOL BaiqinResolveInstallPath(LPWSTR outPath, DWORD cch)
{
    HKEY hKey = NULL;
    LSTATUS rc = RegOpenKeyExW(HKEY_CURRENT_USER, BAIQIN_UNINSTALL_KEY, 0,
                                KEY_READ, &hKey);
    if (rc == ERROR_SUCCESS) {
        DWORD type = 0, size = cch * sizeof(WCHAR);
        rc = RegQueryValueExW(hKey, L"InstallLocation", NULL, &type,
                              (LPBYTE)outPath, &size);
        RegCloseKey(hKey);
        if (rc == ERROR_SUCCESS && outPath[0] != L'\0') {
            return TRUE;
        }
    }

    /* 兜底：卸载器自身所在目录 */
    WCHAR selfPath[MAX_PATH];
    BaiqinGetSelfPath(selfPath, MAX_PATH);
    BaiqinDirOf(selfPath, outPath, cch);
    return outPath[0] != L'\0';
}

/* ---------------------------------------------------------------------------
 *  1.5 判断进程 exe 是否位于基准目录树内（严格边界，避免兄弟目录误匹配）
 * ------------------------------------------------------------------------ */
static BOOL BaiqinPathUnderBase(LPCWSTR exe, LPCWSTR base)
{
    if (exe == NULL || base == NULL || base[0] == L'\0') { return FALSE; }
    WCHAR b[MAX_PATH];
    wcscpy_s(b, MAX_PATH, base);
    size_t blen = wcslen(b);
    while (blen > 0 && (b[blen - 1] == L'\\' || b[blen - 1] == L'/')) { b[--blen] = L'\0'; }
    if (blen == 0) { return FALSE; }
    if (_wcsnicmp(exe, b, blen) != 0) { return FALSE; }
    /* 下一字符必须是反斜杠，防止 D:\App 误中 D:\App2 */
    if (exe[blen] != L'\\') { return FALSE; }
    return TRUE;
}

/* ---------------------------------------------------------------------------
 *  1.6 优先结束「卸载器自身所在目录」内、除卸载器本体外的全部 exe 进程
 *      （兼容注册表 InstallLocation 目录），避免文件被占用删不掉形成残留
 * ------------------------------------------------------------------------ */
static void BaiqinKillProcessesInDir(LPCWSTR selfDir, LPCWSTR installDir)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) { return; }

    PROCESSENTRY32W pe;
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            /* 跳过卸载器自身（按文件名） */
            if (wcscmp(pe.szExeFile, BAIQIN_UNINSTALLER_NAME) == 0) { continue; }
            HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE,
                                   FALSE, pe.th32ProcessID);
            if (h != NULL) {
                WCHAR exe[MAX_PATH] = {0};
                DWORD n = MAX_PATH;
                if (QueryFullProcessImageNameW(h, 0, exe, &n)) {
                    BOOL inSelf = BaiqinPathUnderBase(exe, selfDir);
                    BOOL inReg  = BaiqinPathUnderBase(exe, installDir);
                    if (inSelf || inReg) {
                        wprintf(L"  结束进程：%s（PID %lu）\r\n", pe.szExeFile, pe.th32ProcessID);
                        TerminateProcess(h, 0);
                    }
                }
                CloseHandle(h);
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    Sleep(1500); /* 等待进程退出、释放文件句柄 */
}

/* ---------------------------------------------------------------------------
 *  2.0 解除条目上的只读 / 隐藏 / 系统属性（B 方案），保留其余属性；
 *      命中任一目标属性才改写并打印日志，便于后续删除。
 * ------------------------------------------------------------------------ */
static void BaiqinClearDeleteAttrs(LPCWSTR path)
{
    DWORD attr = GetFileAttributesW(path);
    if (attr == INVALID_FILE_ATTRIBUTES) { return; }

    DWORD mask = FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM;
    if (attr & mask) {
        SetFileAttributesW(path, attr & ~mask);
        wprintf(L"  已解除只读/隐藏/系统属性：%s\r\n", path);
    }
}

/* ---------------------------------------------------------------------------
 *  2. 递归删除安装目录内容，跳过 selfExe（运行中的卸载器本体）
 * ------------------------------------------------------------------------ */
static BOOL BaiqinDeleteTree(LPCWSTR root)
{
    WCHAR search[MAX_PATH];
    wsprintfW(search, L"%s\\*", root);

    WIN32_FIND_DATAW fd;
    HANDLE hFind = FindFirstFileW(search, &fd);
    if (hFind == INVALID_HANDLE_VALUE) { return TRUE; }

    BOOL ok = TRUE;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) {
            continue;
        }
        WCHAR child[MAX_PATH];
        wsprintfW(child, L"%s\\%s", root, fd.cFileName);

        /* 跳过正在运行的卸载器本体，留给后台副本清理 */
        if (wcscmp(fd.cFileName, BAIQIN_UNINSTALLER_NAME) == 0) {
            continue;
        }

        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            BaiqinClearDeleteAttrs(child);
            if (!BaiqinDeleteTree(child)) { ok = FALSE; }
            if (RemoveDirectoryW(child)) {
                wprintf(L"  已删除文件夹：%s\r\n", child);
            } else {
                wprintf(L"  文件夹仍占用，跳过：%s\r\n", child);
                ok = FALSE;
            }
        } else {
            BaiqinClearDeleteAttrs(child);
            if (DeleteFileW(child)) {
                wprintf(L"  已删除文件：%s\r\n", child);
            } else {
                wprintf(L"  文件仍占用，跳过：%s\r\n", child);
                ok = FALSE;
            }
        }
    } while (FindNextFileW(hFind, &fd));

    FindClose(hFind);
    return ok;
}

/* 目录归属守卫：确认该目录确为本软件专属目录，避免误删父目录内其他文件。
 * 可信条件（满足其一）：
 *   1. 末段文件夹名等于专属末级名 BAIQIN_DEFAULT_LASTDIR；
 *   2. 目录内存在本软件标识文件（卸载器本体 / 主程序 / 自启程序）。
 * 两者都不满足则视为陌生目录，跳过删文件，只清注册表与快捷方式。 */
static BOOL BaiqinDirIsOwned(LPCWSTR dir)
{
    if (dir == NULL || dir[0] == L'\0') { return FALSE; }

    /* 条件 1：末段名匹配专属末级 */
    size_t len = wcslen(dir);
    size_t sep = len;
    while (sep > 0 && dir[sep - 1] != L'\\') { --sep; }
    LPCWSTR tail = dir + sep;
    if (_wcsicmp(tail, BAIQIN_DEFAULT_LASTDIR) == 0) { return TRUE; }

    /* 条件 2：目录内存在任一标识文件 */
    LPCWSTR marks[] = {
        BAIQIN_UNINSTALLER_NAME,
        BAIQIN_MAIN_EXE,
        BAIQIN_AUTOSTART_EXE
    };
    for (size_t i = 0; i < sizeof(marks) / sizeof(marks[0]); ++i) {
        WCHAR probe[MAX_PATH];
        wsprintfW(probe, L"%s\\%s", dir, marks[i]);
        DWORD attr = GetFileAttributesW(probe);
        if (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
            return TRUE;
        }
    }
    return FALSE;
}

BOOL BaiqinPurgeInstallDir(LPCWSTR installDir, LPCWSTR selfExe)
{
    (void)selfExe;
    if (installDir == NULL || installDir[0] == L'\0') { return FALSE; }

    if (!BaiqinDirIsOwned(installDir)) {
        wprintf(L"  目录未识别为本软件专属目录，为避免误删，跳过删除目录内容：%s\r\n", installDir);
        return FALSE;
    }

    BOOL ok = BaiqinDeleteTree(installDir);
    /* 目录内除本体外已清空，尝试删除空目录 */
    RemoveDirectoryW(installDir);
    return ok;
}

/* ---------------------------------------------------------------------------
 *  3. 删除正式卸载注册表项与暂存键
 * ------------------------------------------------------------------------ */
BOOL BaiqinRemoveRegistryEntries(void)
{
    BOOL ok = TRUE;

    /* 正式卸载项（应用列表条目） */
    LSTATUS r1 = RegDeleteKeyExW(HKEY_CURRENT_USER, BAIQIN_UNINSTALL_KEY,
                                  KEY_WOW64_64KEY, 0);
    if (r1 == ERROR_SUCCESS) {
        wprintf(L"  已删除注册表卸载项：%s\r\n", BAIQIN_UNINSTALL_KEY);
    } else if (r1 != ERROR_FILE_NOT_FOUND) {
        wprintf(L"  注册表卸载项删除失败：%s\r\n", BAIQIN_UNINSTALL_KEY);
        ok = FALSE;
    }

    /* 递归清空私有暂存根 Software\Baiqin（含 SetupPending 子键与空壳） */
    LSTATUS r2 = RegDeleteTreeW(HKEY_CURRENT_USER, BAIQIN_PENDING_KEY_ROOT);
    if (r2 == ERROR_SUCCESS) {
        wprintf(L"  已删除注册表暂存根：%s\r\n", BAIQIN_PENDING_KEY_ROOT);
    } else if (r2 != ERROR_FILE_NOT_FOUND) {
        wprintf(L"  注册表暂存根删除失败：%s\r\n", BAIQIN_PENDING_KEY_ROOT);
        ok = FALSE;
    }

    /* 删除开机自启动 Run 值（保留 Run 键本身，系统共用） */
    HKEY hRun = NULL;
    LSTATUS r3 = RegOpenKeyExW(HKEY_CURRENT_USER, BAIQIN_AUTOSTART_KEY, 0,
                               KEY_SET_VALUE, &hRun);
    if (r3 == ERROR_SUCCESS) {
        LSTATUS dv = RegDeleteValueW(hRun, BAIQIN_AUTOSTART_VALNAME);
        if (dv == ERROR_SUCCESS) {
            wprintf(L"  已删除开机自启动项：%s\r\n", BAIQIN_AUTOSTART_VALNAME);
        }
        RegCloseKey(hRun);
    }
    return ok;
}

/* ---------------------------------------------------------------------------
 *  4. 删除桌面 / 开始菜单快捷方式
 * ------------------------------------------------------------------------ */
static void BaiqinRemoveLnkFrom(INT csidl, LPCWSTR fileName)
{
    WCHAR path[MAX_PATH];
    if (SHGetFolderPathW(NULL, csidl, NULL, SHGFP_TYPE_CURRENT, path) != 0) {
        return;
    }
    WCHAR lnk[MAX_PATH];
    wsprintfW(lnk, L"%s\\%s.lnk", path, fileName);
    SetFileAttributesW(lnk, FILE_ATTRIBUTE_NORMAL);
    if (DeleteFileW(lnk)) {
        wprintf(L"  已删除快捷方式：%s\r\n", lnk);
    }
}

BOOL BaiqinRemoveShortcuts(LPCWSTR installDir)
{
    (void)installDir;
    BaiqinRemoveLnkFrom(CSIDL_DESKTOPDIRECTORY, BAIQIN_SHORTCUT_NAME);
    BaiqinRemoveLnkFrom(CSIDL_PROGRAMS, BAIQIN_SHORTCUT_NAME);

    /* 开始菜单子文件夹：Programs\BAIQIN_START_MENU_FOLDER\快捷方式 */
    WCHAR prog[MAX_PATH], sub[MAX_PATH], lnk[MAX_PATH];
    if (SHGetFolderPathW(NULL, CSIDL_PROGRAMS, NULL, SHGFP_TYPE_CURRENT, prog) == 0) {
        wsprintfW(sub, L"%s\\%s", prog, BAIQIN_START_MENU_FOLDER);
        wsprintfW(lnk, L"%s\\%s.lnk", sub, BAIQIN_SHORTCUT_NAME);
        SetFileAttributesW(lnk, FILE_ATTRIBUTE_NORMAL);
        if (DeleteFileW(lnk)) {
            wprintf(L"  已删除快捷方式：%s\r\n", lnk);
        }
        if (RemoveDirectoryW(sub)) { /* 文件夹清空后删除空目录 */
            wprintf(L"  已删除开始菜单文件夹：%s\r\n", sub);
        }
    }
    return TRUE;
}

/* ---------------------------------------------------------------------------
 *  5. 资源释放：从本 exe 资源段写出副本到 %temp%
 * ------------------------------------------------------------------------ */
static BOOL BaiqinWriteResource(LPCWSTR resName, LPCWSTR dest)
{
    HRSRC hRes = FindResourceW(NULL, resName, RT_RCDATA);
    if (hRes == NULL) { return FALSE; }
    HGLOBAL hData = LoadResource(NULL, hRes);
    if (hData == NULL) { return FALSE; }
    DWORD size = SizeofResource(NULL, hRes);
    LPVOID p = LockResource(hData);
    if (p == NULL || size == 0) { return FALSE; }

    HANDLE hFile = CreateFileW(dest, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile == INVALID_HANDLE_VALUE) { return FALSE; }
    DWORD written = 0;
    BOOL ok = WriteFile(hFile, p, size, &written, NULL) && written == size;
    CloseHandle(hFile);
    return ok;
}

/* ---------------------------------------------------------------------------
 *  6. 释放内嵌副本到 %temp%，写交接 ini，拉起副本后本程序退出。
 *    不依赖 WSH / cmd / ps1 / bat；副本等待本进程退出后删本体与空目录。
 * ------------------------------------------------------------------------ */
BOOL BaiqinLaunchCleanupCopy(LPCWSTR selfExe, LPCWSTR installDir, DWORD selfPid)
{
    WCHAR tempDir[MAX_PATH];
    if (GetTempPathW(MAX_PATH, tempDir) == 0) { return FALSE; }

    WCHAR copyPath[MAX_PATH];
    wsprintfW(copyPath, L"%s%s", tempDir, BAIQIN_COPY_TMPNAME);
    WCHAR iniPath[MAX_PATH];
    wsprintfW(iniPath, L"%s%s", tempDir, BAIQIN_TEMP_INI);

    /* 优先释放内嵌副本；失败则兜底登记重启删除本体，避免残留 */
    if (!BaiqinWriteResource(BAIQIN_RES_COPY, copyPath)) {
        if (selfExe[0] != L'\0') {
            MoveFileExW(selfExe, NULL, MOVEFILE_DELAY_UNTIL_REBOOT);
        }
        return FALSE;
    }

    /* 写交接 ini：安装目录 / 本体 exe / 主进程 PID，供副本读取 */
    WritePrivateProfileStringW(BAIQIN_INI_SECTION, BAIQIN_INI_INSTALLDIR,
                              installDir ? installDir : L"", iniPath);
    WritePrivateProfileStringW(BAIQIN_INI_SECTION, BAIQIN_INI_SELFEEXE,
                              selfExe, iniPath);
    WCHAR pidStr[16];
    _itow_s((int)selfPid, pidStr, 10);
    WritePrivateProfileStringW(BAIQIN_INI_SECTION, BAIQIN_INI_PID, pidStr, iniPath);

    /* 拉起后台副本；命令行带代理标志，独立于本进程 */
    WCHAR cmd[1024];
    wsprintfW(cmd, L"\"%s\" %s", copyPath, BAIQIN_COPY_AGENT_FLAG);
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    ZeroMemory(&pi, sizeof(pi));

    BOOL launched = CreateProcessW(NULL, cmd, NULL, NULL, FALSE, 0,
                                   NULL, NULL, &si, &pi);
    if (launched) {
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
        /* 留一点时间让副本完成启动并进入等待，再退出本体 */
        Sleep(800);
    } else {
        /* 副本拉起失败：兜底登记重启删除本体与 ini */
        MoveFileExW(selfExe, NULL, MOVEFILE_DELAY_UNTIL_REBOOT);
        DeleteFileW(iniPath);
    }
    return launched;
}

/* ---------------------------------------------------------------------------
 *  控制台主流程
 * ------------------------------------------------------------------------ */
int wmain(void)
{
    _setmode(_fileno(stdout), _O_U16TEXT); /* 宽字符输出，控制台与重定向均不乱码 */
    wprintf(L"========================================\r\n");
    wprintf(L"   柏钦 Baiqin 卸载程序\r\n");
    wprintf(L"========================================\r\n\r\n");

    WCHAR installDir[MAX_PATH];
    WCHAR selfExe[MAX_PATH];
    WCHAR selfDir[MAX_PATH];
    BaiqinGetSelfPath(selfExe, MAX_PATH);
    BaiqinDirOf(selfExe, selfDir, MAX_PATH); /* 卸载器自身所在目录，作为优先基准 */

    BOOL dirOk = FALSE;
    if (!BaiqinResolveInstallPath(installDir, MAX_PATH)) {
        installDir[0] = L'\0';
    }

    /* [1/4] 优先结束自身所在目录内、除卸载器本体外的全部 exe 进程 */
    wprintf(L"[1/4] 卸载器所在目录：%s\r\n", selfDir);
    if (installDir[0] != L'\0') {
        wprintf(L"  注册表安装目录：%s\r\n", installDir);
    }
    wprintf(L"  正在结束目录内运行中的程序进程（保留卸载器本体）...\r\n");
    BaiqinKillProcessesInDir(selfDir, installDir);

    /* 优先把后台清理副本释放到 %temp%，收尾阶段再拉起；提前落地便于最后一步直接启动 */
    {
        WCHAR tempDir[MAX_PATH], copyPath[MAX_PATH];
        if (GetTempPathW(MAX_PATH, tempDir) != 0) {
            wsprintfW(copyPath, L"%s%s", tempDir, BAIQIN_COPY_TMPNAME);
            BaiqinWriteResource(BAIQIN_RES_COPY, copyPath);
        }
    }

    /* 删除文件：以注册表目录为准，缺失则用自身目录；先过归属守卫，
     * 不可信目录既不删内容，也不交给副本递归删文件夹，防止误删其他文件。 */
    LPCWSTR targetDir = (installDir[0] != L'\0') ? installDir : selfDir;
    LPCWSTR cleanDir = NULL; /* 仅守卫通过的可信目录，才交给副本删空目录 */
    if (targetDir[0] != L'\0') {
        if (BaiqinDirIsOwned(targetDir)) {
            wprintf(L"  开始删除程序文件...\r\n");
            dirOk = BaiqinPurgeInstallDir(targetDir, selfExe);
            cleanDir = targetDir;
        } else {
            wprintf(L"  目录未识别为本软件专属目录，为避免误删，跳过删除目录内容：%s\r\n", targetDir);
            dirOk = FALSE;
        }
        wprintf(L"\r\n");
    } else {
        wprintf(L"  未定位到目录，仅清理注册表与快捷方式。\r\n\r\n");
    }

    wprintf(L"[2/4] 清理注册表项...\r\n");
    BaiqinRemoveRegistryEntries();
    wprintf(L"\r\n");

    wprintf(L"[3/4] 清理桌面与开始菜单快捷方式...\r\n");
    BaiqinRemoveShortcuts(installDir);
    wprintf(L"\r\n");

    wprintf(L"[4/4] 拉起后台清理副本，本程序即将退出...\r\n");
    BaiqinLaunchCleanupCopy(selfExe, cleanDir, GetCurrentProcessId());

    wprintf(L"\r\n========================================\r\n");
    wprintf(L"  卸载%s，本窗口即将关闭。\r\n", dirOk ? L"完成" : L"完成（部分文件被占用，重启后可手动清理）");
    wprintf(L"========================================\r\n");
    Sleep(2500);
    return 0;
}
