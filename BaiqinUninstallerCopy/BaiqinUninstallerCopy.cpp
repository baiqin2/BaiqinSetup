/*
 * ============================================================================
 *  BaiqinUninstallerCopy.cpp
 *  柏钦软件工作室 · 后台清理代理副本（Windows 子系统，无窗口、无黑窗）
 * ----------------------------------------------------------------------------
 *  由主卸载器从资源段释放到 %temp% 后拉起：
 *    1. 读取交接 ini（安装目录 / 本体 exe / 主进程 PID）；
 *    2. 确保主卸载器退出（等待 30 秒超时则强制终止主进程）；
 *    3. 归属守卫通过后，删除本体 exe 与空安装目录；
 *    4. 删除交接 ini；副本自身不回收，留 %temp% 由人工手动清理。
 *  零第三方依赖，静态 MT，x64 Release。
 * ============================================================================
 */

#include "BaiqinUninstallerCopy.h"

/* 取交接 ini 全路径（位于 %temp%） */
static void BaiqinTempIniPath(LPWSTR out, DWORD cch)
{
    WCHAR temp[MAX_PATH];
    GetTempPathW(MAX_PATH, temp);
    wsprintfW(out, L"%s%s", temp, BAIQIN_TEMP_INI);
}

/* 目录归属守卫：与主卸载器同一口径（专属末级名或存在标识文件） */
static BOOL BaiqinDirIsOwned(LPCWSTR dir)
{
    if (dir == NULL || dir[0] == L'\0') { return FALSE; }

    size_t len = wcslen(dir);
    size_t sep = len;
    while (sep > 0 && dir[sep - 1] != L'\\') { --sep; }
    if (_wcsicmp(dir + sep, BAIQIN_DEFAULT_LASTDIR) == 0) { return TRUE; }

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

/* 解除条目上的只读 / 隐藏 / 系统属性（B 方案），保留其余属性；副本无控制台，静默处理 */
static void BaiqinClearDeleteAttrs(LPCWSTR path)
{
    DWORD attr = GetFileAttributesW(path);
    if (attr == INVALID_FILE_ATTRIBUTES) { return; }

    DWORD mask = FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM;
    if (attr & mask) {
        SetFileAttributesW(path, attr & ~mask);
    }
}

/* 递归删除目录内全部子项（代理阶段本体 exe 也一并清理） */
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

        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            BaiqinClearDeleteAttrs(child);
            if (!BaiqinDeleteTree(child)) { ok = FALSE; }
            RemoveDirectoryW(child);
        } else {
            BaiqinClearDeleteAttrs(child);
            if (!DeleteFileW(child)) { ok = FALSE; }
        }
    } while (FindNextFileW(hFind, &fd));

    FindClose(hFind);
    return ok;
}

/* 确保主卸载器已退出：句柄等待，30 秒超时上限；超时仍在运行则强制终止主进程，
 * 避免主进程异常挂死占用文件导致本体 / 目录删不掉。 */
static void BaiqinEnsureParentGone(DWORD pid)
{
    if (pid == 0) { return; }
    HANDLE h = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, pid);
    if (h == NULL) { return; }

    DWORD waited = 0;
    while (waited < 30000) {
        DWORD wr = WaitForSingleObject(h, 500);
        if (wr == WAIT_OBJECT_0 || wr == WAIT_FAILED) { break; }
        waited += 500;
    }

    /* 达到 30 秒上限且主进程仍活动：强制结束主卸载器 */
    if (waited >= 30000) {
        DWORD code = 0;
        if (GetExitCodeProcess(h, &code) && code == STILL_ACTIVE) {
            TerminateProcess(h, 0);
            Sleep(500); /* 等待进程退出、释放文件句柄 */
        }
    }
    CloseHandle(h);
}

int wmain(void)
{
    WCHAR ini[MAX_PATH];
    BaiqinTempIniPath(ini, MAX_PATH);

    WCHAR installDir[MAX_PATH] = L"";
    WCHAR selfExe[MAX_PATH] = L"";
    DWORD pid = GetPrivateProfileIntW(BAIQIN_INI_SECTION, BAIQIN_INI_PID, 0, ini);
    GetPrivateProfileStringW(BAIQIN_INI_SECTION, BAIQIN_INI_INSTALLDIR, L"",
                            installDir, MAX_PATH, ini);
    GetPrivateProfileStringW(BAIQIN_INI_SECTION, BAIQIN_INI_SELFEEXE, L"",
                            selfExe, MAX_PATH, ini);

    /* 先确保主卸载器退出（超时 30 秒强杀），避免占用文件删不掉 */
    BaiqinEnsureParentGone(pid);

    /* 守卫通过后才删本体 exe 与空目录，防止误删陌生目录 */
    if (installDir[0] != L'\0' && BaiqinDirIsOwned(installDir)) {
        if (selfExe[0] != L'\0') {
            BaiqinClearDeleteAttrs(selfExe);
            DeleteFileW(selfExe);
        }
        BaiqinDeleteTree(installDir);
        RemoveDirectoryW(installDir);
    }

    /* 删除交接 ini */
    DeleteFileW(ini);

    /* 副本自身不做自回收：副本 exe 保留在 %temp%，由人工手动清理。 */
    return 0;
}
