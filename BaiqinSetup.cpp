/*
 * ============================================================================
 *  BaiqinSetup.cpp
 *  柏钦软件工作室 · 自主安装器（自绘 GUI + 命令行自动调试双模式，零第三方库）
 * ----------------------------------------------------------------------------
 *  链路：
 *    启动自检残留 → 选择路径 → 写暂存注册表 → 释放资源 → 解压 →
 *    写正式注册表 → 建快捷方式 → 删落地 zip → 清暂存 → 写日志。
 *  任意步骤失败回滚已释放部分并清理暂存；下次启动检测到暂存键亦会自检清理。
 *  全部路径运行时解析，不写死绝对路径，换电脑可用。
 *
 *  命令行（供 AI 自动化调试，替代控件点击）：
 *    BaiqinSetup.exe /dir="D:\目标目录" /desktop=1 /start=1 /auto
 *    带参数即静默执行，不弹窗；无参数弹出自绘图形窗口。
 * ============================================================================
 */

#include "BaiqinSetup.h"

#include <windows.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <stdio.h>
#include <wchar.h>
#include <string.h>
#include <gdiplus.h>

#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "shlwapi.lib")

/* GDI+ flat API（仅用于左上角高清 PNG 徽章解码与绘制） */
using namespace Gdiplus;

/* ---------------------------------------------------------------------------
 *  全局状态
 * ------------------------------------------------------------------------ */
static WCHAR gInstallDir[MAX_PATH] = L"";
static WCHAR gLogPath[MAX_PATH]   = L"";
static BOOL  gWantDesktop = FALSE;  /* 默认不创建桌面快捷方式 */
static BOOL  gWantStart   = FALSE;  /* 默认不创建开始菜单快捷方式 */

/* 安装目录校验缓存：gDirError 记录不可用原因；gDirCached/gDirValid 缓存结果 */
static WCHAR gDirError[160] = L"";
static BOOL  gDirCached    = FALSE;
static BOOL  gDirValid     = FALSE;

/* 已由本次安装释放/写出的文件清单，供回滚 */
static WCHAR gReleased[16][MAX_PATH];
static int   gReleasedCount = 0;

/* ---------------------------------------------------------------------------
 *  日志：宽字符行转 UTF-8 追加写入安装目录下的日志文件；新建文件写 BOM。
 *  不再走 fwprintf + ccs=UNICODE（当前代码页下中文会被转成问号）。
 * ------------------------------------------------------------------------ */
static void BaiqinLog(LPCWSTR msg)
{
    SYSTEMTIME st;
    GetLocalTime(&st);
    WCHAR line[512];
    swprintf_s(line, 512, L"[%04d-%02d-%02d %02d:%02d:%02d] %s\r\n",
               st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, msg);
    wprintf(L"%s", line);

    if (gLogPath[0] == L'\0') return;

    HANDLE h = CreateFileW(gLogPath, FILE_APPEND_DATA,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;

    /* 新建空文件补 UTF-8 BOM，便于记事本/编辑器正确识别中文 */
    if (GetFileSize(h, NULL) == 0) {
        BYTE bom[3] = { 0xEF, 0xBB, 0xBF };
        DWORD wrBom = 0;
        WriteFile(h, bom, 3, &wrBom, NULL);
    }

    int bytes = WideCharToMultiByte(CP_UTF8, 0, line, -1, NULL, 0, NULL, NULL);
    if (bytes > 1) {
        char utf8[2048];
        WideCharToMultiByte(CP_UTF8, 0, line, -1, utf8, bytes, NULL, NULL);
        DWORD wr = 0;
        WriteFile(h, utf8, bytes - 1, &wr, NULL); /* 去掉末尾附带的 NUL */
    }
    CloseHandle(h);
}

/* ---------------------------------------------------------------------------
 *  路径工具
 * ------------------------------------------------------------------------ */
static void BaiqinEnsureDir(LPCWSTR dir)
{
    WCHAR buf[MAX_PATH];
    wcscpy_s(buf, MAX_PATH, dir);
    size_t len = wcslen(buf);
    for (size_t i = 1; i < len; ++i) {
        if (buf[i] == L'\\') {
            buf[i] = L'\0';
            CreateDirectoryW(buf, NULL);
            buf[i] = L'\\';
        }
    }
    CreateDirectoryW(buf, NULL);
}

/* 去掉结尾反斜杠，使 %s\%s 拼接为单斜杠 */
static void BaiqinTrimSep(LPWSTR path)
{
    size_t n = wcslen(path);
    while (n > 0 && (path[n - 1] == L'\\' || path[n - 1] == L'/')) {
        path[--n] = L'\0';
    }
}

/* 在所选父目录下追加专属末级文件夹 BAIQIN_DEFAULT_LASTDIR；
 * 末段已是同名文件夹则去重，避免双层。保证软件文件只落在专属文件夹内，
 * 卸载时不触碰父目录其他内容。 */
static void BaiqinAppendLastDir(LPWSTR dir, DWORD cch)
{
    BaiqinTrimSep(dir);
    if (dir[0] == L'\0') return;

    size_t len = wcslen(dir);
    size_t sep = len;
    while (sep > 0 && dir[sep - 1] != L'\\') { --sep; }
    LPCWSTR tail = dir + sep;
    if (_wcsicmp(tail, BAIQIN_DEFAULT_LASTDIR) == 0) return;

    WCHAR merged[MAX_PATH];
    wsprintfW(merged, L"%s\\%s", dir, BAIQIN_DEFAULT_LASTDIR);
    wcscpy_s(dir, cch, merged);
}

/* 默认安装根：父根取共享头文件 BAIQIN_DEFAULT_PARENT_CSIDL，中间层取
 * BAIQIN_DEFAULT_MIDDIR（可空），末级文件夹取 BAIQIN_DEFAULT_LASTDIR；
 * 命令行 /dir 显式指定时不经过此处。 */
static void BaiqinDefaultDir(LPWSTR out, DWORD cch)
{
    WCHAR root[MAX_PATH];
    root[0] = L'\0';
    if (SHGetFolderPathW(NULL, BAIQIN_DEFAULT_PARENT_CSIDL, NULL, SHGFP_TYPE_CURRENT,
                         root) != 0) {
        wcscpy_s(root, MAX_PATH, L"C:\\");
    }
    /* 中间层为空则只拼 父根\末级，避免出现多余反斜杠 */
    if (BAIQIN_DEFAULT_MIDDIR[0] == L'\0') {
        wsprintfW(out, L"%s\\%s", root, BAIQIN_DEFAULT_LASTDIR);
    } else {
        wsprintfW(out, L"%s\\%s\\%s", root, BAIQIN_DEFAULT_MIDDIR, BAIQIN_DEFAULT_LASTDIR);
    }
}

/* 取路径所在盘根目录（形如 D:\）；无法识别则返回空 */
static void BaiqinRootOf(LPCWSTR dir, LPWSTR root, DWORD cch)
{
    root[0] = L'\0';
    if (dir == NULL || dir[0] == L'\0') return;
    if (wcslen(dir) >= 2 && dir[1] == L':') {
        root[0] = dir[0]; root[1] = L':'; root[2] = L'\0';
    }
}

/* 校验安装目录：仅允许本地固定盘(DRIVE_FIXED)，且目录可写。
 * 不可用原因写入 gDirError；recompute=TRUE 强制重新实算，否则用缓存结果。 */
static BOOL BaiqinInstallDirValid(BOOL recompute)
{
    if (gDirCached && !recompute) return gDirValid;

    gDirValid = FALSE;
    gDirError[0] = L'\0';

    if (gInstallDir[0] == L'\0') {
        wcscpy_s(gDirError, 160, L"请先选择安装目录。");
        gDirCached = TRUE;
        return FALSE;
    }

    WCHAR root[MAX_PATH] = L"";
    BaiqinRootOf(gInstallDir, root, MAX_PATH);
    UINT drv = GetDriveTypeW(root[0] != L'\0' ? root : gInstallDir);
    if (drv != DRIVE_FIXED) {
        switch (drv) {
            case DRIVE_REMOVABLE:
                wcscpy_s(gDirError, 160, L"不支持 U 盘 / 可移动磁盘，请选择本地磁盘目录。"); break;
            case DRIVE_REMOTE:
                wcscpy_s(gDirError, 160, L"不支持网络驱动器，请选择本地磁盘目录。"); break;
            case DRIVE_CDROM:
                wcscpy_s(gDirError, 160, L"不支持光盘驱动器，请选择本地磁盘目录。"); break;
            case DRIVE_RAMDISK:
                wcscpy_s(gDirError, 160, L"不支持内存盘，请选择本地磁盘目录。"); break;
            default:
                wcscpy_s(gDirError, 160, L"目录不可识别，请选择有效的本地磁盘目录。"); break;
        }
        gDirCached = TRUE;
        return FALSE;
    }

    /* 可写性探测：逐级建目录后写一个临时探测文件再删除 */
    BaiqinEnsureDir(gInstallDir);
    WCHAR probe[MAX_PATH];
    wsprintfW(probe, L"%s\\.baiqin_write_probe", gInstallDir);
    HANDLE h = CreateFileW(probe, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        wcscpy_s(gDirError, 160, L"安装位置不可写，请更换可写的本地目录。");
        gDirCached = TRUE;
        return FALSE;
    }
    DWORD wr = 0; BYTE one = 1;
    WriteFile(h, &one, 1, &wr, NULL);
    CloseHandle(h);
    DeleteFileW(probe);

    gDirValid = TRUE;
    gDirCached = TRUE;
    return TRUE;
}

/* ---------------------------------------------------------------------------
 *  暂存注册表
 * ------------------------------------------------------------------------ */
static BOOL BaiqinPendingWrite(LPCWSTR stage)
{
    HKEY hKey = NULL;
    LSTATUS r = RegCreateKeyExW(HKEY_CURRENT_USER, BAIQIN_PENDING_KEY, 0, NULL,
                                0, KEY_WRITE, NULL, &hKey, NULL);
    if (r != ERROR_SUCCESS) { return FALSE; }
    RegSetValueExW(hKey, BAIQIN_PENDING_VAL_PATH, 0, REG_SZ,
                    (const BYTE*)gInstallDir,
                    (DWORD)((wcslen(gInstallDir) + 1) * sizeof(WCHAR)));
    RegSetValueExW(hKey, BAIQIN_PENDING_VAL_STAGE, 0, REG_SZ,
                   (const BYTE*)stage, (DWORD)((wcslen(stage) + 1) * sizeof(WCHAR)));
    DWORD d = gWantDesktop ? 1 : 0;
    RegSetValueExW(hKey, BAIQIN_PENDING_VAL_DESKTOP, 0, REG_DWORD,
                   (const BYTE*)&d, sizeof(d));
    d = gWantStart ? 1 : 0;
    RegSetValueExW(hKey, BAIQIN_PENDING_VAL_START, 0, REG_DWORD,
                   (const BYTE*)&d, sizeof(d));
    RegCloseKey(hKey);
    return TRUE;
}

static void BaiqinPendingClear(void)
{
    RegDeleteKeyExW(HKEY_CURRENT_USER, BAIQIN_PENDING_KEY, KEY_WOW64_64KEY, 0);
}

/* ---------------------------------------------------------------------------
 *  资源释放：从 exe 资源段写出
 * ------------------------------------------------------------------------ */
static BOOL BaiqinWriteResource(LPCWSTR resName, LPCWSTR resType, LPCWSTR dest)
{
    HRSRC hRes = FindResourceW(NULL, resName, resType);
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

    if (ok && gReleasedCount < 16) {
        wcscpy_s(gReleased[gReleasedCount++], MAX_PATH, dest);
    }
    return ok;
}

/* ---------------------------------------------------------------------------
 *  外部进程：静默运行命令，返回退出码；进程创建失败返回 -1
 * ------------------------------------------------------------------------ */
static int BaiqinRunProcess(LPCWSTR cmd)
{
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    ZeroMemory(&pi, sizeof(pi));

    if (!CreateProcessW(NULL, (LPWSTR)cmd, NULL, NULL, FALSE,
                        CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        return -1;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return (int)code;
}

/* ---------------------------------------------------------------------------
 *  解压：释放内嵌免安装 7za.exe 到临时目录直接解压，不调用系统自带 tar.exe，
 *  用完即删，不污染安装目录。
 * ------------------------------------------------------------------------ */
static BOOL BaiqinUnzip(LPCWSTR zipPath, LPCWSTR destDir)
{
    WCHAR msg[512];
    WCHAR dstClean[MAX_PATH], zipClean[MAX_PATH];
    wcscpy_s(dstClean, MAX_PATH, destDir);
    wcscpy_s(zipClean, MAX_PATH, zipPath);
    BaiqinTrimSep(dstClean);
    size_t t = wcslen(zipClean);
    while (t > 0 && zipClean[t - 1] == L'\\') { zipClean[--t] = L'\0'; }

    /* 内嵌 7za.exe 释放到临时目录 */
    WCHAR tmpDir[MAX_PATH], tmpSub[MAX_PATH], sevenza[MAX_PATH];
    GetTempPathW(MAX_PATH, tmpDir);
    wsprintfW(tmpSub, L"%sBaiqinSetup_7za", tmpDir);
    wsprintfW(sevenza, L"%s\\7za.exe", tmpSub);
    CreateDirectoryW(tmpSub, NULL);

    BOOL ok = FALSE;
    if (BaiqinWriteResource(BAIQIN_RES_7ZA, RT_RCDATA, sevenza)) {
        swprintf_s(msg, 512, L"解压引擎（临时）：%s", sevenza);
        BaiqinLog(msg);
        WCHAR cmd[1024];
        wsprintfW(cmd, L"\"%s\" x \"%s\" -o\"%s\" -y", sevenza, zipClean, dstClean);
        int code = BaiqinRunProcess(cmd);
        ok = (code == 0);
        swprintf_s(msg, 512, L"解压引擎退出码：%d（%s）", code,
                   ok ? L"成功" : L"失败");
        BaiqinLog(msg);
    } else {
        BaiqinLog(L"解压引擎释放失败。");
    }

    /* 清理临时引擎与空目录 */
    SetFileAttributesW(sevenza, FILE_ATTRIBUTE_NORMAL);
    DeleteFileW(sevenza);
    RemoveDirectoryW(tmpSub);
    return ok;
}

/* ---------------------------------------------------------------------------
 *  正式注册表卸载项
 * ------------------------------------------------------------------------ */
static BOOL BaiqinWriteUninstallReg(void)
{
    WCHAR msg[512];
    HKEY hKey = NULL;
    LSTATUS r = RegCreateKeyExW(HKEY_CURRENT_USER, BAIQIN_UNINSTALL_KEY, 0,
                                NULL, 0, KEY_WRITE, NULL, &hKey, NULL);
    if (r != ERROR_SUCCESS) {
        swprintf_s(msg, 512, L"打开卸载注册表项失败：HKCU\\%s", BAIQIN_UNINSTALL_KEY);
        BaiqinLog(msg);
        return FALSE;
    }

    WCHAR uninst[MAX_PATH], icon[MAX_PATH];
    wsprintfW(uninst, L"%s\\%s", gInstallDir, BAIQIN_UNINSTALLER_NAME);
    wsprintfW(icon, L"%s\\%s", gInstallDir, BAIQIN_ICON_NAME);

    RegSetValueExW(hKey, L"DisplayName", 0, REG_SZ,
                   (const BYTE*)BAIQIN_DISPLAY_NAME,
                   (DWORD)((wcslen(BAIQIN_DISPLAY_NAME) + 1) * sizeof(WCHAR)));
    RegSetValueExW(hKey, L"DisplayVersion", 0, REG_SZ,
                   (const BYTE*)BAIQIN_VERSION,
                   (DWORD)((wcslen(BAIQIN_VERSION) + 1) * sizeof(WCHAR)));
    RegSetValueExW(hKey, L"Publisher", 0, REG_SZ,
                   (const BYTE*)BAIQIN_PUBLISHER,
                   (DWORD)((wcslen(BAIQIN_PUBLISHER) + 1) * sizeof(WCHAR)));
    RegSetValueExW(hKey, L"DisplayIcon", 0, REG_SZ,
                   (const BYTE*)icon, (DWORD)((wcslen(icon) + 1) * sizeof(WCHAR)));
    RegSetValueExW(hKey, L"UninstallString", 0, REG_SZ,
                   (const BYTE*)uninst, (DWORD)((wcslen(uninst) + 1) * sizeof(WCHAR)));
    RegSetValueExW(hKey, L"InstallLocation", 0, REG_SZ,
                   (const BYTE*)gInstallDir,
                   (DWORD)((wcslen(gInstallDir) + 1) * sizeof(WCHAR)));

    DWORD one = 1;
    RegSetValueExW(hKey, L"NoModify", 0, REG_DWORD, (const BYTE*)&one, sizeof(one));
    RegSetValueExW(hKey, L"NoRepair", 0, REG_DWORD, (const BYTE*)&one, sizeof(one));

    RegCloseKey(hKey);

    swprintf_s(msg, 512, L"写入卸载注册表项：HKCU\\%s", BAIQIN_UNINSTALL_KEY);
    BaiqinLog(msg);
    swprintf_s(msg, 512, L"  InstallLocation = %s", gInstallDir);
    BaiqinLog(msg);
    swprintf_s(msg, 512, L"  UninstallString = %s", uninst);
    BaiqinLog(msg);
    return TRUE;
}

/* 写开机自启动：HKCU\...\Run，值为带引号的自启动 exe 全路径 */
static BOOL BaiqinWriteAutostartReg(void)
{
    WCHAR msg[512];
    HKEY hKey = NULL;
    LSTATUS r = RegCreateKeyExW(HKEY_CURRENT_USER, BAIQIN_AUTOSTART_KEY, 0,
                                NULL, 0, KEY_WRITE, NULL, &hKey, NULL);
    if (r != ERROR_SUCCESS) {
        swprintf_s(msg, 512, L"打开自启动注册表项失败：HKCU\\%s", BAIQIN_AUTOSTART_KEY);
        BaiqinLog(msg);
        return FALSE;
    }

    WCHAR exe[MAX_PATH];
    wsprintfW(exe, L"\"%s\\%s\"", gInstallDir, BAIQIN_AUTOSTART_EXE);
    RegSetValueExW(hKey, BAIQIN_AUTOSTART_VALNAME, 0, REG_SZ,
                   (const BYTE*)exe, (DWORD)((wcslen(exe) + 1) * sizeof(WCHAR)));
    RegCloseKey(hKey);

    swprintf_s(msg, 512, L"写入开机自启：HKCU\\%s，值名「%s」，值 %s",
               BAIQIN_AUTOSTART_KEY, BAIQIN_AUTOSTART_VALNAME, exe);
    BaiqinLog(msg);
    return TRUE;
}

/* ---------------------------------------------------------------------------
 *  快捷方式（IShellLink）
 * ------------------------------------------------------------------------ */
static BOOL BaiqinCreateShortcut(LPCWSTR lnkPath, LPCWSTR target, LPCWSTR workDir,
                                 LPCWSTR iconPath)
{
    IShellLinkW* psl = NULL;
    HRESULT hr = CoCreateInstance(CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER,
                                  IID_IShellLinkW, (void**)&psl);
    if (FAILED(hr) || psl == NULL) { return FALSE; }

    psl->SetPath(target);
    psl->SetWorkingDirectory(workDir);
    psl->SetIconLocation(iconPath, 0);
    psl->SetDescription(BAIQIN_DISPLAY_NAME);

    IPersistFile* ppf = NULL;
    hr = psl->QueryInterface(IID_IPersistFile, (void**)&ppf);
    BOOL ok = FALSE;
    if (SUCCEEDED(hr) && ppf != NULL) {
        ok = SUCCEEDED(ppf->Save(lnkPath, TRUE));
        ppf->Release();
    }
    psl->Release();
    return ok;
}

static void BaiqinMakeShortcuts(void)
{
    WCHAR msg[512];
    WCHAR mainExe[MAX_PATH], icon[MAX_PATH], workDir[MAX_PATH];
    wsprintfW(mainExe, L"%s\\%s", gInstallDir, BAIQIN_MAIN_EXE);
    wsprintfW(icon, L"%s\\%s", gInstallDir, BAIQIN_ICON_NAME);
    wcscpy_s(workDir, MAX_PATH, gInstallDir);

    WCHAR folder[MAX_PATH], lnk[MAX_PATH];

    if (gWantDesktop) {
        if (SHGetFolderPathW(NULL, CSIDL_DESKTOPDIRECTORY, NULL,
                            SHGFP_TYPE_CURRENT, folder) == 0) {
            wsprintfW(lnk, L"%s\\%s.lnk", folder, BAIQIN_SHORTCUT_NAME);
            BOOL ok = BaiqinCreateShortcut(lnk, mainExe, workDir, icon);
            swprintf_s(msg, 512, L"%s桌面快捷方式：%s",
                       ok ? L"创建" : L"创建失败", lnk);
            BaiqinLog(msg);
        }
    } else {
        BaiqinLog(L"未创建桌面快捷方式（未勾选）。");
    }
    if (gWantStart) {
        if (SHGetFolderPathW(NULL, CSIDL_PROGRAMS, NULL,
                            SHGFP_TYPE_CURRENT, folder) == 0) {
            WCHAR sub[MAX_PATH];
            wsprintfW(sub, L"%s\\%s", folder, BAIQIN_START_MENU_FOLDER);
            CreateDirectoryW(sub, NULL);
            wsprintfW(lnk, L"%s\\%s.lnk", sub, BAIQIN_SHORTCUT_NAME);
            BOOL ok = BaiqinCreateShortcut(lnk, mainExe, workDir, icon);
            swprintf_s(msg, 512, L"%s开始菜单快捷方式：%s",
                       ok ? L"创建" : L"创建失败", lnk);
            BaiqinLog(msg);
        }
    } else {
        BaiqinLog(L"未创建开始菜单快捷方式（未勾选）。");
    }
}

/* ---------------------------------------------------------------------------
 *  回滚：删除已释放文件、暂存键、正式项
 * ------------------------------------------------------------------------ */
static void BaiqinRollback(void)
{
    WCHAR msg[512];
    for (int i = gReleasedCount - 1; i >= 0; --i) {
        SetFileAttributesW(gReleased[i], FILE_ATTRIBUTE_NORMAL);
        DeleteFileW(gReleased[i]);
        swprintf_s(msg, 512, L"回滚删除文件：%s", gReleased[i]);
        BaiqinLog(msg);
    }
    gReleasedCount = 0;
    RegDeleteKeyExW(HKEY_CURRENT_USER, BAIQIN_UNINSTALL_KEY, KEY_WOW64_64KEY, 0);
    BaiqinPendingClear();
    BaiqinLog(L"回滚：已清除正式卸载项与暂存注册表。");
}

/* ---------------------------------------------------------------------------
 *  启动自检：检测暂存键，清理上次未完成残留
 * ------------------------------------------------------------------------ */
static void BaiqinSelfCheck(void)
{
    HKEY hKey = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, BAIQIN_PENDING_KEY, 0, KEY_READ,
                      &hKey) != ERROR_SUCCESS) {
        return;
    }
    WCHAR path[MAX_PATH] = L"";
    DWORD size = sizeof(path);
    DWORD type = 0;
    if (RegQueryValueExW(hKey, BAIQIN_PENDING_VAL_PATH, NULL, &type,
                         (LPBYTE)path, &size) == ERROR_SUCCESS) {
        RegCloseKey(hKey);
        /* 暂存键由本安装器私有写入，读到路径即视为上次中断残留，
           不再按 Baiqin/显示名子串匹配，避免自定义或改名路径漏清。 */
        if (path[0] != L'\0') {
            WCHAR search[MAX_PATH];
            wsprintfW(search, L"%s\\*", path);
            WIN32_FIND_DATAW fd;
            HANDLE h = FindFirstFileW(search, &fd);
            if (h != INVALID_HANDLE_VALUE) {
                do {
                    if (wcscmp(fd.cFileName, L".") == 0 ||
                        wcscmp(fd.cFileName, L"..") == 0) continue;
                    WCHAR child[MAX_PATH];
                    wsprintfW(child, L"%s\\%s", path, fd.cFileName);
                    SetFileAttributesW(child, FILE_ATTRIBUTE_NORMAL);
                    DeleteFileW(child);
                } while (FindNextFileW(h, &fd));
                FindClose(h);
            }
            RemoveDirectoryW(path);
        }
    } else {
        RegCloseKey(hKey);
    }
    RegDeleteKeyExW(HKEY_CURRENT_USER, BAIQIN_PENDING_KEY, KEY_WOW64_64KEY, 0);
    RegDeleteKeyExW(HKEY_CURRENT_USER, BAIQIN_UNINSTALL_KEY, KEY_WOW64_64KEY, 0);
}

/* ---------------------------------------------------------------------------
 *  版本比对与已安装检测（升级迭代链路）
 * ------------------------------------------------------------------------ */

/* 判定结果：未安装 / 同版本 / 同产品版本不一致 / 陌生残留（产品名不符） */
enum {
    BAIQIN_NOT_INSTALLED = 0,
    BAIQIN_SAME_VERSION  = 1,
    BAIQIN_VERSION_DIFF   = 2,
    BAIQIN_FOREIGN        = 3
};

/* 四段版本号数值比较：a==b 返回 0；a<b 返回 -1；a>b 返回 1。
 * 按 '.' 分段逐段转 DWORD 比较，避免字符串比较导致 2.9 误判为大于 2.10。 */
static int BaiqinCompareVersion(LPCWSTR a, LPCWSTR b)
{
    DWORD va[4] = {0, 0, 0, 0}, vb[4] = {0, 0, 0, 0};
    swscanf_s(a ? a : L"", L"%u.%u.%u.%u", &va[0], &va[1], &va[2], &va[3]);
    swscanf_s(b ? b : L"", L"%u.%u.%u.%u", &vb[0], &vb[1], &vb[2], &vb[3]);
    for (int i = 0; i < 4; ++i) {
        if (va[i] != vb[i]) return va[i] < vb[i] ? -1 : 1;
    }
    return 0;
}

/* 读取卸载注册表项并判定已安装状态；outDir 回填安装目录，outVer 回填已装版本号。
 * 仅 DisplayName 与本产品一致才视为自家软件；版本字段缺失时保守按版本不一致处理。 */
static int BaiqinDetectInstalled(LPWSTR outDir, DWORD cchDir,
                                 LPWSTR outVer, DWORD cchVer)
{
    if (outDir) outDir[0] = L'\0';
    if (outVer) outVer[0] = L'\0';

    HKEY hKey = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, BAIQIN_UNINSTALL_KEY, 0,
                      KEY_READ, &hKey) != ERROR_SUCCESS) {
        return BAIQIN_NOT_INSTALLED;
    }

    WCHAR name[128] = L"", loc[MAX_PATH] = L"", ver[32] = L"";
    DWORD sz, type;

    sz = sizeof(name);
    if (RegQueryValueExW(hKey, L"DisplayName", NULL, &type, (LPBYTE)name, &sz) != ERROR_SUCCESS) {
        RegCloseKey(hKey);
        return BAIQIN_FOREIGN; /* 键在但无产品名，按陌生残留 */
    }
    if (_wcsicmp(name, BAIQIN_DISPLAY_NAME) != 0) {
        RegCloseKey(hKey);
        return BAIQIN_FOREIGN;
    }

    sz = sizeof(loc);
    if (RegQueryValueExW(hKey, L"InstallLocation", NULL, &type, (LPBYTE)loc, &sz) != ERROR_SUCCESS
        || loc[0] == L'\0') {
        RegCloseKey(hKey);
        return BAIQIN_NOT_INSTALLED;
    }
    if (GetFileAttributesW(loc) == INVALID_FILE_ATTRIBUTES) {
        RegCloseKey(hKey);
        return BAIQIN_NOT_INSTALLED;
    }

    sz = sizeof(ver);
    RegQueryValueExW(hKey, L"DisplayVersion", NULL, &type, (LPBYTE)ver, &sz);
    RegCloseKey(hKey);

    if (outDir) wcscpy_s(outDir, cchDir, loc);
    if (outVer) wcscpy_s(outVer, cchVer, ver);

    if (ver[0] == L'\0') return BAIQIN_VERSION_DIFF;
    return BaiqinCompareVersion(BAIQIN_VERSION, ver) == 0
               ? BAIQIN_SAME_VERSION : BAIQIN_VERSION_DIFF;
}

/* 判定目录是否已清空（目录不存在，或内无任何条目） */
static BOOL BaiqinDirEmpty(LPCWSTR dir)
{
    if (dir == NULL || dir[0] == L'\0') return TRUE;
    DWORD attr = GetFileAttributesW(dir);
    if (attr == INVALID_FILE_ATTRIBUTES) return TRUE;
    if (!(attr & FILE_ATTRIBUTE_DIRECTORY)) return TRUE;
    WCHAR pat[MAX_PATH];
    wsprintfW(pat, L"%s\\*", dir);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return TRUE;
    BOOL empty = TRUE;
    do {
        if (wcscmp(fd.cFileName, L".") != 0 && wcscmp(fd.cFileName, L"..") != 0) {
            empty = FALSE;
            break;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return empty;
}

/* 卸载注册表项是否已删除 */
static BOOL BaiqinUninstallKeyGone(void)
{
    HKEY hKey;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, BAIQIN_UNINSTALL_KEY, 0, KEY_READ, &hKey) != ERROR_SUCCESS)
        return TRUE;
    RegCloseKey(hKey);
    return FALSE;
}

/* 启动旧目录内的卸载器并等待其（含后台副本）收尾完成。
 * 先等主卸载器进程退出，再轮询目录清空 + 卸载键删除；30 秒超时兜底返回 FALSE。 */
static BOOL BaiqinUninstallExisting(LPCWSTR installDir)
{
    WCHAR uninst[MAX_PATH];
    wsprintfW(uninst, L"%s\\%s", installDir, BAIQIN_UNINSTALLER_NAME);
    if (GetFileAttributesW(uninst) == INVALID_FILE_ATTRIBUTES) return FALSE;

    WCHAR cmd[MAX_PATH * 2];
    wsprintfW(cmd, L"\"%s\"", uninst);

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    ZeroMemory(&pi, sizeof(pi));
    if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        return FALSE;
    }
    WaitForSingleObject(pi.hProcess, 30000);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    /* 等待后台副本收尾：目录清空且卸载键删除，每 500ms 轮询，上限 30 秒 */
    DWORD waited = 0;
    while (waited < 30000) {
        if (BaiqinDirEmpty(installDir) && BaiqinUninstallKeyGone()) return TRUE;
        Sleep(500);
        waited += 500;
    }
    return FALSE;
}

/* 前向声明：进度上报（定义于全局状态区） */
static void BaiqinReportProgress(int pct, LPCWSTR text);

/* ---------------------------------------------------------------------------
 *  安装主体（命令行与 GUI 线程共用），返回是否成功
 * ------------------------------------------------------------------------ */
static BOOL BaiqinPerformInstall(void)
{
    WCHAR msg[512];
    BaiqinAppendLastDir(gInstallDir, MAX_PATH);
    wsprintfW(gLogPath, L"%s\\%s", gInstallDir, BAIQIN_INSTALL_LOG);

    /* 兜底：无论 GUI 还是命令行进入，目录类型 / 可写性不通过即中止，不写暂存注册表 */
    if (!BaiqinInstallDirValid(TRUE)) {
        BaiqinLog(gDirError);
        return FALSE;
    }

    BaiqinReportProgress(0, L"正在准备安装…");
    BaiqinEnsureDir(gInstallDir);

    BaiqinLog(L"=== 开始安装 ===");
    swprintf_s(msg, 512, L"安装目录：%s", gInstallDir);
    BaiqinLog(msg);
    swprintf_s(msg, 512, L"创建桌面快捷方式：%s", gWantDesktop ? L"是" : L"否");
    BaiqinLog(msg);
    swprintf_s(msg, 512, L"创建开始菜单快捷方式：%s", gWantStart ? L"是" : L"否");
    BaiqinLog(msg);

    if (!BaiqinPendingWrite(BAIQIN_STAGE_PENDING)) {
        BaiqinLog(L"暂存注册表写入失败。");
        return FALSE;
    }
    swprintf_s(msg, 512, L"写入暂存注册表：HKCU\\%s（阶段 %s）",
               BAIQIN_PENDING_KEY, BAIQIN_STAGE_PENDING);
    BaiqinLog(msg);
    BaiqinReportProgress(20, L"正在释放资源文件…");

    BOOL success = FALSE;
    do {
        WCHAR uninst[MAX_PATH], icon[MAX_PATH], zip[MAX_PATH];
        wsprintfW(uninst, L"%s\\%s", gInstallDir, BAIQIN_UNINSTALLER_NAME);
        wsprintfW(icon,   L"%s\\%s", gInstallDir, BAIQIN_ICON_NAME);
        wsprintfW(zip,    L"%s\\%s", gInstallDir, BAIQIN_PAYLOAD_TMPNAME);

        if (!BaiqinWriteResource(BAIQIN_RES_UNINSTALLER, RT_RCDATA, uninst)) {
            swprintf_s(msg, 512, L"释放卸载器失败：%s", uninst); BaiqinLog(msg); break;
        }
        swprintf_s(msg, 512, L"释放卸载器：%s", uninst); BaiqinLog(msg);

        if (!BaiqinWriteResource(BAIQIN_RES_ICONFILE, RT_RCDATA, icon)) {
            swprintf_s(msg, 512, L"释放图标文件失败：%s", icon); BaiqinLog(msg); break;
        }
        swprintf_s(msg, 512, L"释放图标文件：%s", icon); BaiqinLog(msg);

        if (!BaiqinWriteResource(BAIQIN_RES_ZIP, RT_RCDATA, zip)) {
            swprintf_s(msg, 512, L"释放数据包失败：%s", zip); BaiqinLog(msg); break;
        }
        swprintf_s(msg, 512, L"释放数据包：%s", zip); BaiqinLog(msg);

        BaiqinPendingWrite(BAIQIN_STAGE_RELEASED);
        swprintf_s(msg, 512, L"暂存阶段：%s", BAIQIN_STAGE_RELEASED); BaiqinLog(msg);

        BaiqinReportProgress(35, L"正在解压数据包…");
        swprintf_s(msg, 512, L"开始解压：%s → 目标目录 %s", zip, gInstallDir);
        BaiqinLog(msg);
        if (!BaiqinUnzip(zip, gInstallDir)) { BaiqinLog(L"解压失败。"); break; }
        BaiqinPendingWrite(BAIQIN_STAGE_UNZIPPED);
        BaiqinLog(L"解压完成。");

        SetFileAttributesW(zip, FILE_ATTRIBUTE_NORMAL);
        DeleteFileW(zip);
        swprintf_s(msg, 512, L"删除临时数据包：%s", zip); BaiqinLog(msg);
        BaiqinReportProgress(55, L"正在清理临时数据包…");

        BaiqinReportProgress(70, L"正在写入注册表配置…");
        if (!BaiqinWriteUninstallReg()) { BaiqinLog(L"卸载注册表项写入失败。"); break; }
        if (!BaiqinWriteAutostartReg()) { BaiqinLog(L"自启动项写入失败，继续。"); }
        BaiqinPendingWrite(BAIQIN_STAGE_REGISTERED);
        swprintf_s(msg, 512, L"暂存阶段：%s", BAIQIN_STAGE_REGISTERED); BaiqinLog(msg);

        BaiqinReportProgress(90, L"正在创建快捷方式…");
        BaiqinMakeShortcuts();
        BaiqinLog(L"注册表与快捷方式完成。");
        BaiqinReportProgress(100, L"即将完成…");

        success = TRUE;
    } while (0);

    if (success) {
        BaiqinPendingClear();
        swprintf_s(msg, 512, L"清理暂存注册表：HKCU\\%s", BAIQIN_PENDING_KEY);
        BaiqinLog(msg);
        BaiqinLog(L"安装完成。");
    } else {
        BaiqinLog(L"安装失败，执行回滚。");
        BaiqinRollback();
    }
    return success;
}

/* ===========================================================================
 *  自绘 GUI 部分（无 Win32 标准控件，全部矩形自绘 + 命中测试）
 * ========================================================================= */
#define WM_BAIQIN_PROGRESS (WM_USER + 101)
#define WM_BAIQIN_DONE     (WM_USER + 102)

/* 控件布局矩形（客户区坐标，统一左边距 30，对齐整齐） */
static RECT R_TITLE   = {0, 0, 640, 40};
static RECT R_BRAND  = {30, 62, 86, 118};          /* 品牌徽章 56×56 */
static RECT R_PATH   = {30, 172, 460, 214};        /* 路径条 */
static RECT R_BROWSE = {474, 172, 600, 214};       /* 浏览按钮 */
static RECT R_CK_DK  = {30, 244, 48, 262};        /* 桌面复选框 */
static RECT R_CK_ST  = {30, 282, 48, 300};        /* 开始菜单复选框 */
static RECT R_BAR    = {30, 326, 610, 334};       /* 进度条轨道 */
static RECT R_CANCEL = {386, 372, 496, 416};      /* 取消 */
static RECT R_INSTALL= {510, 372, 610, 416};      /* 立即安装 */
static RECT R_CLOSE  = {594, 6, 634, 34};         /* 标题栏关闭（最右） */
static RECT R_MIN    = {552, 6, 592, 34};         /* 标题栏最小化（关闭左侧） */

static HWND  gHwnd = NULL;
static BOOL  gBusy = FALSE;
static int   gDone = 0;          /* 0 进行中/未开始, 1 成功, 2 失败 */
static int   gPct = 0;
static int   gPressed = 0;       /* 0 无, 1 立即安装, 2 取消, 3 浏览（按下态反馈） */
static int   gHover = 0;        /* 标题栏悬停: 0 无, 1 最小, 3 关闭 */
/* 控件悬停编号: 0 无, 1 主按钮, 2 取消, 3 浏览, 4 桌面复选, 5 开始菜单复选 */
static int   gHoverBtn = 0;
static HICON gAppIcon = NULL;   /* 内嵌 k01.ico 标准图标（任务栏/任务管理器/资源管理器使用） */
static Bitmap* gLogoBmp = NULL; /* 内嵌高清 PNG，仅左上角品牌徽章使用 */
static ULONG_PTR gGdiToken = 0;
static WCHAR gTip[128] = L"";
static WCHAR gStageText[128] = L"";

/* 向 UI 线程上报进度百分比与阶段说明（工作线程调用） */
static void BaiqinReportProgress(int pct, LPCWSTR text)
{
    if (gHwnd == NULL) return;
    wcsncpy_s(gStageText, 128, text, _TRUNCATE);
    PostMessageW(gHwnd, WM_BAIQIN_PROGRESS, (WPARAM)pct, (LPARAM)gStageText);
}

/* 极光冷彩纯色 */
static COLORREF C_BLUE  = RGB(0xA1, 0xC4, 0xFD);
static COLORREF C_ICE   = RGB(0xC2, 0xE9, 0xFB);
static COLORREF C_MINT  = RGB(0xB6, 0xE3, 0xD7);
static COLORREF C_LIME  = RGB(0xD4, 0xFC, 0x79);
static COLORREF C_GREEN = RGB(0x96, 0xFB, 0xC4);
static COLORREF C_INK   = RGB(0x1F, 0x24, 0x30);
static COLORREF C_INK2  = RGB(0x5A, 0x61, 0x72);
static COLORREF C_LINE  = RGB(0xE6, 0xE9, 0xF2);
static COLORREF C_FIELD = RGB(0xF7, 0xF9, 0xFD);

static BOOL PtIn(const RECT* r, int x, int y)
{
    return x >= r->left && x < r->right && y >= r->top && y < r->bottom;
}

static void FillRect(HDC hdc, const RECT* r, COLORREF c)
{
    HBRUSH b = CreateSolidBrush(c);
    FillRect(hdc, r, b);
    DeleteObject(b);
}

static void DrawBorder(HDC hdc, const RECT* r, COLORREF c)
{
    HBRUSH b = CreateSolidBrush(c);
    FrameRect(hdc, r, b);
    DeleteObject(b);
}

/* 两色线性插值 */
static COLORREF BlendColor(COLORREF a, COLORREF b, double t)
{
    BYTE ar = GetRValue(a), ag = GetGValue(a), ab = GetBValue(a);
    BYTE br = GetRValue(b), bg = GetGValue(b), bb = GetBValue(b);
    BYTE r = (BYTE)(ar + (br - ar) * t);
    BYTE g = (BYTE)(ag + (bg - ag) * t);
    BYTE bl = (BYTE)(ab + (bb - ab) * t);
    return RGB(r, g, bl);
}

/* 水平多段平滑渐变：按锚点颜色数组在区间内线性过渡，逐列填充 */
static void BaiqinHGradient(HDC hdc, const RECT* r, const COLORREF cols[], int n)
{
    if (n <= 0 || r->right <= r->left) return;
    int w = r->right - r->left;
    for (int x = 0; x < w; ++x) {
        double pos = (double)x / (double)(w - 1 > 0 ? w - 1 : 1);
        double seg = pos * (n - 1);
        int i = (int)seg;
        if (i >= n - 1) i = n - 2;
        double t = seg - i;
        COLORREF c = BlendColor(cols[i], cols[i + 1], t);
        RECT col = { r->left + x, r->top, r->left + x + 1, r->bottom };
        FillRect(hdc, &col, c);
    }
}

/* 圆角水平渐变：先用圆角区域裁剪，避免渐变溢出圆角 */
static void BaiqinRoundGradient(HDC hdc, const RECT* r, int radius, const COLORREF cols[], int n)
{
    HRGN rgn = CreateRoundRectRgn(r->left, r->top, r->right + 1, r->bottom + 1,
                                   radius * 2, radius * 2);
    SelectClipRgn(hdc, rgn);
    BaiqinHGradient(hdc, r, cols, n);
    SelectClipRgn(hdc, NULL);
    DeleteObject(rgn);
}

/* 圆角矩形填充 */
static void BaiqinRoundFill(HDC hdc, const RECT* r, int radius, COLORREF c)
{
    HBRUSH b = CreateSolidBrush(c);
    HBRUSH old = (HBRUSH)SelectObject(hdc, b);
    BeginPath(hdc);
    RoundRect(hdc, r->left, r->top, r->right, r->bottom, radius * 2, radius * 2);
    EndPath(hdc);
    FillPath(hdc);
    SelectObject(hdc, old);
    DeleteObject(b);
}

/* 圆角矩形描边 */
static void BaiqinRoundBorder(HDC hdc, const RECT* r, int radius, COLORREF c, int penW)
{
    HPEN pen = CreatePen(PS_SOLID, penW, c);
    HPEN old = (HPEN)SelectObject(hdc, pen);
    HBRUSH oldB = (HBRUSH)SelectObject(hdc, GetStockObject(NULL_BRUSH));
    BeginPath(hdc);
    RoundRect(hdc, r->left, r->top, r->right, r->bottom, radius * 2, radius * 2);
    EndPath(hdc);
    StrokePath(hdc);
    SelectObject(hdc, oldB);
    SelectObject(hdc, old);
    DeleteObject(pen);
}

static void DrawTextC(HDC hdc, LPCWSTR s, const RECT* r, COLORREF c, int fontSize,
                      BOOL bold, DWORD align)
{
    HFONT font = CreateFontW(fontSize, 0, 0, 0, bold ? 700 : 400, 0, 0, 0,
                             DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    HFONT old = (HFONT)SelectObject(hdc, font);
    SetTextColor(hdc, c);
    SetBkMode(hdc, TRANSPARENT);
    DrawTextW(hdc, s, -1, (LPRECT)r, align | DT_SINGLELINE);
    SelectObject(hdc, old);
    DeleteObject(font);
}

/* 文件夹浏览（系统对话框，仅用于拾取目录，主界面控件仍自绘） */
static void BaiqinPickFolder(HWND hwnd)
{
    BROWSEINFOW bi;
    ZeroMemory(&bi, sizeof(bi));
    bi.hwndOwner = hwnd;
    bi.lpszTitle = L"选择安装目录";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_USENEWUI;
    PIDLIST_ABSOLUTE pid = SHBrowseForFolderW(&bi);
    if (pid != NULL) {
        WCHAR path[MAX_PATH];
        if (SHGetPathFromIDListW(pid, path)) {
            wcscpy_s(gInstallDir, MAX_PATH, path);
            BaiqinAppendLastDir(gInstallDir, MAX_PATH);
            gDirCached = FALSE;
            BaiqinInstallDirValid(TRUE);
            InvalidateRect(hwnd, NULL, FALSE);
        }
        CoTaskMemFree(pid);
    }
}

/* 安装工作线程 */
static DWORD WINAPI InstallThread(LPVOID arg)
{
    (void)arg;
    /* 新线程需初始化 COM，否则 CoCreateInstance(ShellLink) 创建快捷方式会失败 */
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    BOOL ok = BaiqinPerformInstall();
    gDone = ok ? 1 : 2;
    PostMessageW(gHwnd, WM_BAIQIN_DONE, ok ? 1 : 0, 0);
    CoUninitialize();
    return 0;
}

static void StartInstall(void)
{
    if (gBusy) return;
    gBusy = TRUE;
    gDone = 0;
    gPct = 0;
    wcscpy_s(gTip, 128, L"正在准备…");
    HANDLE h = CreateThread(NULL, 0, InstallThread, NULL, 0, NULL);
    if (h) CloseHandle(h);
    InvalidateRect(gHwnd, NULL, FALSE);
}

static void PaintWindow(HDC hdc)
{
    RECT rc;
    GetClientRect(gHwnd, &rc);
    FillRect(hdc, &rc, RGB(0xFB, 0xFC, 0xFF));

    /* 标题栏：90° 极光平滑渐变（锚点色线性过渡，非硬切） */
    {
        COLORREF tops[] = {
            C_BLUE, C_ICE, C_MINT, C_GREEN, C_LIME, C_BLUE
        };
        BaiqinHGradient(hdc, &R_TITLE, tops, 6);
    }
    /* 标题栏仅保留最小化（左）与关闭（右）；窗口真实标题由 CreateWindow 传入，
       供任务栏 / 任务管理器 / Alt+Tab 显示，自绘标题栏不再重复绘制文字。 */

    /* 按钮悬停背景：关闭红底白叉，最小化浅白 */
    if (gHover == 3) {
        BaiqinRoundFill(hdc, &R_CLOSE, 6, RGB(0xE8, 0x11, 0x23));
    } else if (gHover == 1) {
        BaiqinRoundFill(hdc, &R_MIN, 6, RGB(0xFF, 0xFF, 0xFF));
    }

    {
        /* 最小化：居中精致短横线（Win11 风格，线宽 2） */
        HPEN pen = CreatePen(PS_SOLID, 2, RGB(0x33, 0x3A, 0x4A));
        HPEN old = (HPEN)SelectObject(hdc, pen);
        int cx = (R_MIN.left + R_MIN.right) / 2;
        int cy = (R_MIN.top + R_MIN.bottom) / 2 + 1;
        MoveToEx(hdc, cx - 5, cy, NULL);
        LineTo(hdc, cx + 5, cy);
        SelectObject(hdc, old);
        DeleteObject(pen);
    }
    {
        /* 关闭：对称 X 交叉线（红底时为白，否则深灰） */
        COLORREF ic = (gHover == 3) ? RGB(0xFF, 0xFF, 0xFF) : RGB(0x33, 0x3A, 0x4A);
        HPEN pen = CreatePen(PS_SOLID, 2, ic);
        HPEN old = (HPEN)SelectObject(hdc, pen);
        int cx = (R_CLOSE.left + R_CLOSE.right) / 2;
        int cy = (R_CLOSE.top + R_CLOSE.bottom) / 2;
        int h = 7; /* X 半宽/半高，对称 */
        MoveToEx(hdc, cx - h, cy - h, NULL);
        LineTo(hdc, cx + h, cy + h);
        MoveToEx(hdc, cx + h, cy - h, NULL);
        LineTo(hdc, cx - h, cy + h);
        SelectObject(hdc, old);
        DeleteObject(pen);
    }

    /* 品牌徽章：内嵌高清 PNG 等比居中绘制；任务栏/任务管理器/资源管理器仍用 k01.ico */
    if (gLogoBmp && gLogoBmp->GetLastStatus() == Ok) {
        UINT sw = (UINT)gLogoBmp->GetWidth();
        UINT sh = (UINT)gLogoBmp->GetHeight();
        if (sw && sh) {
            int boxW = R_BRAND.right - R_BRAND.left;
            int boxH = R_BRAND.bottom - R_BRAND.top;
            double sx = (double)boxW / sw, sy = (double)boxH / sh;
            double sc = sx < sy ? sx : sy;
            int dw = (int)(sw * sc), dh = (int)(sh * sc);
            int dx = R_BRAND.left + (boxW - dw) / 2;
            int dy = R_BRAND.top  + (boxH - dh) / 2;
            Graphics g(hdc);
            g.SetInterpolationMode(InterpolationModeHighQualityBicubic);
            g.DrawImage(gLogoBmp, dx, dy, dw, dh);
        }
    }

    RECT nameR = {104, 62, 610, 100};
    WCHAR title[128];
    wsprintfW(title, L"%s  %s", BAIQIN_DISPLAY_NAME, BAIQIN_VERSION);
    DrawTextC(hdc, title, &nameR, C_INK, 20, TRUE, DT_SINGLELINE | DT_LEFT | DT_VCENTER);

    /* 安装位置标签 */
    RECT labR = {30, 146, 300, 168};
    DrawTextC(hdc, L"安装位置", &labR, C_INK2, 14, TRUE, DT_LEFT | DT_VCENTER);

    /* 路径条：圆角浅底 */
    BaiqinRoundFill(hdc, &R_PATH, 10, C_FIELD);
    BaiqinRoundBorder(hdc, &R_PATH, 10, C_LINE, 1);
    RECT pathText = {R_PATH.left + 14, R_PATH.top, R_PATH.right - 14, R_PATH.bottom};
    DrawTextC(hdc, gInstallDir, &pathText, C_INK, 14, FALSE, DT_SINGLELINE | DT_LEFT | DT_VCENTER);

    /* 浏览按钮：圆角白底描边，悬停浅蓝灰底 + 加深边框 */
    {
        BOOL hov = (gHoverBtn == 3);
        COLORREF bg = gPressed == 3 ? RGB(0xEE,0xF1,0xF7) : (hov ? RGB(0xF0,0xF5,0xFC) : RGB(0xFF,0xFF,0xFF));
        COLORREF bd = hov ? RGB(0x8F,0xA8,0xD0) : C_LINE;
        BaiqinRoundFill(hdc, &R_BROWSE, 10, bg);
        BaiqinRoundBorder(hdc, &R_BROWSE, 10, bd, 1);
        DrawTextC(hdc, L"浏览…", &R_BROWSE, hov ? C_INK : C_INK2, 14, FALSE, DT_CENTER | DT_VCENTER);
    }

    /* 目录校验提示行：不可用显示原因（红色），可用则不显示 */
    {
        RECT errR = {30, 216, 610, 236};
        if (!BaiqinInstallDirValid(FALSE) && gDirError[0] != L'\0') {
            DrawTextC(hdc, gDirError, &errR, RGB(0xC0, 0x39, 0x2B), 14, FALSE, DT_LEFT | DT_VCENTER);
        }
    }

    /* 复选框文案 */
    RECT ckTextDk = {60, 243, 400, 263};
    RECT ckTextSt = {60, 281, 400, 301};
    DrawTextC(hdc, L"创建桌面快捷方式", &ckTextDk, C_INK2, 14, FALSE, DT_LEFT | DT_VCENTER);
    DrawTextC(hdc, L"创建开始菜单快捷方式", &ckTextSt, C_INK2, 14, FALSE, DT_LEFT | DT_VCENTER);

    /* 复选框自绘：圆角，选中极光渐变填充 + 白色对勾，悬停高亮边框 */
    for (int k = 0; k < 2; ++k) {
        const RECT* box = (k == 0) ? &R_CK_DK : &R_CK_ST;
        BOOL on = (k == 0) ? gWantDesktop : gWantStart;
        BOOL hov = (gHoverBtn == (k == 0 ? 4 : 5));
        if (on) {
            COLORREF cb[] = { C_BLUE, C_GREEN };
            BaiqinRoundGradient(hdc, box, 5, cb, 2);
            if (hov) BaiqinRoundBorder(hdc, box, 5, RGB(0x5B,0x8D,0xEF), 2);
        } else {
            BaiqinRoundFill(hdc, box, 5, hov ? RGB(0xF0,0xF5,0xFC) : RGB(0xFF,0xFF,0xFF));
            BaiqinRoundBorder(hdc, box, 5, hov ? RGB(0x5B,0x8D,0xEF) : RGB(0xB9,0xC4,0xD8), hov ? 2 : 1);
        }
        if (on) {
            /* 白色对勾：三段折线 */
            HPEN pen = CreatePen(PS_SOLID, 2, RGB(0xFF,0xFF,0xFF));
            HPEN old = (HPEN)SelectObject(hdc, pen);
            int cx1 = box->left + 4, cy1 = box->top + 9;
            int cx2 = box->left + 8, cy2 = box->top + 13;
            int cx3 = box->left + 14, cy3 = box->top + 5;
            MoveToEx(hdc, cx1, cy1, NULL);
            LineTo(hdc, cx2, cy2);
            LineTo(hdc, cx3, cy3);
            SelectObject(hdc, old);
            DeleteObject(pen);
        }
    }

    /* 进度条：圆角轨道 + 渐变填充 */
    BaiqinRoundFill(hdc, &R_BAR, 4, RGB(0xED,0xF1,0xF8));
    if (gPct > 0) {
        RECT fill = R_BAR;
        fill.right = R_BAR.left + (R_BAR.right - R_BAR.left) * gPct / 100;
        if (fill.right > fill.left + 6) {
            COLORREF pb[] = { C_BLUE, C_GREEN };
            BaiqinRoundGradient(hdc, &fill, 4, pb, 2);
        }
    }
    /* 进度条下方：左侧当前执行步骤文字，右侧百分比，随阶段实时更新 */
    if (gBusy || gPct > 0 || gDone) {
        RECT stepR = {30, 340, 556, 360};
        DrawTextC(hdc, gTip, &stepR, C_INK2, 13, FALSE, DT_LEFT | DT_VCENTER);
        WCHAR pct[16];
        wsprintfW(pct, L"%d%%", gPct);
        RECT pctR = {556, 340, 610, 360};
        DrawTextC(hdc, pct, &pctR, RGB(0x2F, 0x7D, 0xE0), 13, TRUE, DT_RIGHT | DT_VCENTER);
    }

    /* 主按钮：圆角 135° 极光渐变；安装中/完成/目录不可用置灰 */
    BOOL dirOk = BaiqinInstallDirValid(FALSE);
    if (gBusy || gDone == 1 || !dirOk) {
        BaiqinRoundFill(hdc, &R_INSTALL, 11, RGB(0xD8,0xDE,0xE8));
        LPCWSTR btnText = gDone == 1 ? L"完成" : (gBusy ? L"安装中…" : L"立即安装");
        DrawTextC(hdc, btnText, &R_INSTALL, RGB(0xFF,0xFF,0xFF), 15, TRUE, DT_CENTER | DT_VCENTER);
    } else {
        BOOL hov = (gHoverBtn == 1);
        /* 悬停用更亮的锚点提亮渐变 */
        COLORREF mb[] = { C_BLUE, C_GREEN };
        COLORREF mbHov[] = { RGB(0x7D,0xB8,0xFF), RGB(0x6F,0xE8,0xB8) };
        if (hov) {
            BaiqinRoundGradient(hdc, &R_INSTALL, 11, mbHov, 2);
            /* 发光描边：浅蓝外晕 */
            BaiqinRoundBorder(hdc, &R_INSTALL, 11, RGB(0xBF,0xDD,0xFF), 2);
        } else {
            BaiqinRoundGradient(hdc, &R_INSTALL, 11, mb, 2);
        }
        if (gPressed == 1) {
            /* 按下加深覆盖 */
            BaiqinRoundFill(hdc, &R_INSTALL, 11, RGB(0x6E,0x9E,0xDC));
        }
        DrawTextC(hdc, L"立即安装", &R_INSTALL, RGB(0xFF,0xFF,0xFF), 15, TRUE, DT_CENTER | DT_VCENTER);
    }
    /* 取消按钮：圆角白底描边，悬停浅蓝灰底 + 加深边框 */
    {
        BOOL hov = (gHoverBtn == 2);
        COLORREF bg = gPressed == 2 ? RGB(0xEE,0xF1,0xF7) : (hov ? RGB(0xF0,0xF5,0xFC) : RGB(0xFF,0xFF,0xFF));
        COLORREF bd = hov ? RGB(0x8F,0xA8,0xD0) : C_LINE;
        BaiqinRoundFill(hdc, &R_CANCEL, 11, bg);
        BaiqinRoundBorder(hdc, &R_CANCEL, 11, bd, 1);
        DrawTextC(hdc, L"取消", &R_CANCEL, hov ? C_INK : C_INK2, 15, FALSE, DT_CENTER | DT_VCENTER);
    }
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE:
        gHwnd = hwnd;
        {
            /* 加载内嵌标准图标，设置任务栏/任务管理器/标题栏图标（删外部ico、改名exe均不影响） */
            gAppIcon = (HICON)LoadImageW(GetModuleHandleW(NULL), BAIQIN_RES_ICON,
                                         IMAGE_ICON, 0, 0, LR_DEFAULTSIZE | LR_SHARED);
            if (gAppIcon) {
                SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)gAppIcon);
                SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)gAppIcon);
            }
            /* 解码内嵌高清 PNG，仅用于左上角品牌徽章；任务栏/任务管理器仍用 k01.ico */
            {
                HRSRC hRs = FindResourceW(NULL, BAIQIN_RES_LOGO, RT_RCDATA);
                if (hRs) {
                    HGLOBAL hG = LoadResource(NULL, hRs);
                    if (hG) {
                        DWORD sz = SizeofResource(NULL, hRs);
                        LPVOID pData = LockResource(hG);
                        if (pData && sz) {
                            IStream* pstm = SHCreateMemStream((const BYTE*)pData, sz);
                            if (pstm) {
                                gLogoBmp = Bitmap::FromStream(pstm);
                                pstm->Release();
                            }
                        }
                    }
                }
            }
            /* 订阅 WM_MOUSELEAVE，鼠标离开窗口时清除悬停态 */
            TRACKMOUSEEVENT tme;
            tme.cbSize = sizeof(tme);
            tme.dwFlags = TME_LEAVE;
            tme.hwndTrack = hwnd;
            TrackMouseEvent(&tme);
        }
        return 0;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        /* 双缓冲：先在内存位图整帧绘制，再一次性 BitBlt 到屏幕，消除逐元素闪烁 */
        RECT rc;
        GetClientRect(hwnd, &rc);
        int w = rc.right - rc.left;
        int h = rc.bottom - rc.top;
        HDC mem = CreateCompatibleDC(hdc);
        HBITMAP bmp = CreateCompatibleBitmap(hdc, w, h);
        HBITMAP oldBmp = (HBITMAP)SelectObject(mem, bmp);
        PaintWindow(mem);
        BitBlt(hdc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
        SelectObject(mem, oldBmp);
        DeleteObject(bmp);
        DeleteDC(mem);
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_ERASEBKGND:
        /* 禁止默认背景擦除，避免重绘瞬间闪白（PaintWindow 自行铺满背景） */
        return 1;

    case WM_LBUTTONDOWN: {
        int x = LOWORD(lp), y = HIWORD(lp);
        if (PtIn(&R_CLOSE, x, y)) { PostMessage(hwnd, WM_CLOSE, 0, 0); return 0; }
        if (PtIn(&R_MIN, x, y)) { ShowWindow(hwnd, SW_MINIMIZE); return 0; }
        /* 标题栏空白区拖动窗口 */
        if (y < R_TITLE.bottom) {
            ReleaseCapture();
            SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
            return 0;
        }
        if (PtIn(&R_BROWSE, x, y) && !gBusy) { gPressed = 3; InvalidateRect(hwnd, NULL, FALSE); BaiqinPickFolder(hwnd); gPressed = 0; return 0; }
        if (PtIn(&R_CK_DK, x, y) && !gBusy) { gWantDesktop = !gWantDesktop; InvalidateRect(hwnd, NULL, FALSE); return 0; }
        if (PtIn(&R_CK_ST, x, y) && !gBusy) { gWantStart = !gWantStart; InvalidateRect(hwnd, NULL, FALSE); return 0; }
        if (PtIn(&R_INSTALL, x, y) && !gBusy) {
            /* 目录不可用（U盘/网络盘/不可写等）：拦截点击，不进入安装 */
            if (!BaiqinInstallDirValid(TRUE)) {
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            gPressed = 1;
            gPct = 12; wcscpy_s(gTip, 128, L"正在释放资源文件…");
            StartInstall();
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        if (PtIn(&R_CANCEL, x, y)) { gPressed = 2; InvalidateRect(hwnd, NULL, FALSE); PostMessage(hwnd, WM_CLOSE, 0, 0); return 0; }
        return 0;
    }

    case WM_LBUTTONUP:
        gPressed = 0;
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;

    case WM_SETCURSOR:
        /* 仅主按钮/取消/浏览/复选框悬停切手型；标题栏最小化/关闭保持箭头光标 */
        if (gHoverBtn != 0) {
            SetCursor(LoadCursorW(NULL, IDC_HAND));
            return TRUE;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);

    case WM_MOUSEMOVE: {
        int x = LOWORD(lp), y = HIWORD(lp);
        int nh = 0;
        if (PtIn(&R_CLOSE, x, y)) nh = 3;
        else if (PtIn(&R_MIN, x, y)) nh = 1;
        int nb = 0;
        if (!gBusy && BaiqinInstallDirValid(FALSE) && PtIn(&R_INSTALL, x, y)) nb = 1;
        else if (PtIn(&R_CANCEL, x, y)) nb = 2;
        else if (!gBusy && PtIn(&R_BROWSE, x, y)) nb = 3;
        else if (!gBusy && PtIn(&R_CK_DK, x, y)) nb = 4;
        else if (!gBusy && PtIn(&R_CK_ST, x, y)) nb = 5;
        if (nh != gHover || nb != gHoverBtn) {
            gHover = nh;
            gHoverBtn = nb;
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;
    }

    case WM_MOUSELEAVE:
        gHover = 0;
        gHoverBtn = 0;
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;

    case WM_BAIQIN_PROGRESS:
        gPct = (int)wp;
        wcsncpy_s(gTip, 128, (LPCWSTR)lp, _TRUNCATE);
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;

    case WM_BAIQIN_DONE:
        gBusy = FALSE;
        if (wp == 1) {
            /* 成功：先渲染满格100%，短暂可见后清空进度条，再自动关闭退出 */
            gPct = 100;
            wcscpy_s(gTip, 128, L"安装完成！");
            InvalidateRect(hwnd, NULL, FALSE);
            SetTimer(hwnd, 1, 500, NULL);
        } else {
            wcscpy_s(gTip, 128, L"安装失败，已回滚清理。");
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;

    case WM_TIMER:
        if (wp == 1) {
            /* 满格展示后清空进度条渲染 */
            KillTimer(hwnd, 1);
            gPct = 0;
            InvalidateRect(hwnd, NULL, FALSE);
            SetTimer(hwnd, 2, 900, NULL);
        } else if (wp == 2) {
            KillTimer(hwnd, 2);
            DestroyWindow(hwnd);
        }
        return 0;

    case WM_CLOSE:
        if (!gBusy) DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

/* ---------------------------------------------------------------------------
 *  命令行解析：/dir= /desktop=0|1 /start=0|1 /auto
 * ------------------------------------------------------------------------ */
static BOOL BaiqinParseCmdLine(LPCWSTR cmd)
{
    BOOL hasArg = FALSE;
    WCHAR buf[4096];
    wcscpy_s(buf, 4096, cmd != NULL ? cmd : L"");
    WCHAR* p = buf;
    while (*p) {
        if (*p == L'/') {
            hasArg = TRUE;
            WCHAR key[32] = L"";
            WCHAR val[1024] = L"";
            WCHAR* k = key;
            ++p;
            while (*p && *p != L'=') { *k++ = *p++; }
            *k = L'\0';
            if (*p == L'=') {
                ++p;
                WCHAR* v = val;
                while (*p && *p != L' ') { *v++ = *p++; }
                *v = L'\0';
                /* 剥离首尾双引号 */
                size_t vl = wcslen(val);
                if (vl >= 2 && val[0] == L'"' && val[vl - 1] == L'"') {
                    val[vl - 1] = L'\0';
                    memmove(val, val + 1, (vl - 1) * sizeof(WCHAR));
                }
            }
            if (_wcsicmp(key, L"dir") == 0) {
                wcscpy_s(gInstallDir, MAX_PATH, val);
                BaiqinTrimSep(gInstallDir);
            } else if (_wcsicmp(key, L"desktop") == 0) {
                gWantDesktop = (val[0] != L'0');
            } else if (_wcsicmp(key, L"start") == 0) {
                gWantStart = (val[0] != L'0');
            }
        } else {
            ++p;
        }
    }
    return hasArg;
}

/* ---------------------------------------------------------------------------
 *  GUI 消息循环
 * ------------------------------------------------------------------------ */
static int BaiqinRunGui(void)
{
    WNDCLASSW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.style = CS_DROPSHADOW; /* Windows 自带下拉投影阴影（右下柔和投影） */
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = L"BaiqinSetupFrame";
    RegisterClassW(&wc);

    BaiqinDefaultDir(gInstallDir, MAX_PATH);
    BaiqinTrimSep(gInstallDir);
    BaiqinInstallDirValid(TRUE);

    int scrW = GetSystemMetrics(SM_CXSCREEN);
    int scrH = GetSystemMetrics(SM_CYSCREEN);
    int winW = 640, winH = 460;
    int x = (scrW - winW) / 2, y = (scrH - winH) / 2;

    HWND hwnd = CreateWindowExW(WS_EX_APPWINDOW, L"BaiqinSetupFrame", L"柏钦安装程序",
                                WS_POPUP,
                                x, y, winW, winH,
                                NULL, NULL, wc.hInstance, NULL);
    if (hwnd == NULL) return 1;
    gHwnd = hwnd;
    /* 12px 圆角窗口（自绘 POPUP，配合 SetWindowRgn） */
    {
        HRGN rgn = CreateRoundRectRgn(0, 0, winW + 1, winH + 1, 24, 24);
        SetWindowRgn(hwnd, rgn, TRUE);
    }
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);

    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    return 0;
}

/* ---------------------------------------------------------------------------
 *  入口：带命令行参数走静默自动安装；无参数弹自绘 GUI
 * ------------------------------------------------------------------------ */
int wmain(int argc, wchar_t** argv)
{
    (void)argc;
    /* 声明 DPI 感知，避免高分屏缩放虚拟化导致点击坐标与绘制错位 */
    SetProcessDPIAware();
    /* 初始化 GDI+（仅用于左上角高清 PNG 徽章解码绘制） */
    GdiplusStartupInput gsi;
    gsi.GdiplusVersion = 1;
    GdiplusStartup(&gGdiToken, &gsi, NULL);
    CoInitialize(NULL);
    BaiqinSelfCheck();

    LPCWSTR cmd = GetCommandLineW();
    /* 跳过程序自身文件名，取参数部分 */
    BOOL hasArg = BaiqinParseCmdLine(cmd);

    /* 双击（无参数）时检测已安装状态：同版本提示退出；同产品版本不一致弹确认框，
       确定后先卸载旧版再进入安装界面；命令行静默模式维持现状不拦截。 */
    if (!hasArg) {
        WCHAR oldDir[MAX_PATH] = L"", oldVer[32] = L"";
        int inst = BaiqinDetectInstalled(oldDir, MAX_PATH, oldVer, 32);
        if (inst == BAIQIN_SAME_VERSION) {
            MessageBoxW(NULL, L"本程序已安装，无需重复安装。", L"提示",
                        MB_OK | MB_ICONINFORMATION);
            CoUninitialize();
            GdiplusShutdown(gGdiToken);
            return 0;
        }
        if (inst == BAIQIN_VERSION_DIFF) {
            WCHAR msg[512];
            swprintf_s(msg, 512,
                       L"检测到已安装的旧版本 %s。\r\n是否卸载旧版本并安装新版本 %s？",
                       oldVer[0] ? oldVer : L"未知", BAIQIN_VERSION);
            int choice = MessageBoxW(NULL, msg, L"提示",
                                     MB_OKCANCEL | MB_ICONQUESTION);
            if (choice != IDOK) {
                CoUninitialize();
                GdiplusShutdown(gGdiToken);
                return 0;
            }
            /* 超时未清干净也继续进入安装界面覆盖，不阻断升级 */
            BaiqinUninstallExisting(oldDir);
        }
        /* NOT_INSTALLED / FOREIGN / 卸载完成 → 继续进入 GUI */
    }

    if (hasArg) {
        /* 命令行静默模式（AI 自动化调试）；/dir 视为父目录，统一追加专属末级文件夹 */
        if (gInstallDir[0] == L'\0') BaiqinDefaultDir(gInstallDir, MAX_PATH);
        BaiqinAppendLastDir(gInstallDir, MAX_PATH);
        /* 命令行同样拦截 U 盘 / 网络盘 / 光驱 / 不可写目录，不释放资源、不解压、不写注册表 */
        if (!BaiqinInstallDirValid(TRUE)) {
            wprintf(L"安装目录不可用：%s\r\n", gDirError);
            CoUninitialize();
            GdiplusShutdown(gGdiToken);
            return 1;
        }
        BOOL ok = BaiqinPerformInstall();
        CoUninitialize();
        GdiplusShutdown(gGdiToken);
        return ok ? 0 : 1;
    }

    /* GUI 模式：释放控制台黑窗，只保留自绘图形窗口；命令行静默模式保留控制台输出 */
    FreeConsole();
    int rc = BaiqinRunGui();
    CoUninitialize();
    GdiplusShutdown(gGdiToken);
    return rc;
}
