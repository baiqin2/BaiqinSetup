/*
 * ============================================================================
 *  BaiqinCustomgraphicwindowborder.cpp
 *  柏钦软件工作室 · 自绘图形化窗口外壳（单文件，无第三方库）
 * ----------------------------------------------------------------------------
 *  说明：
 *    - 原生 Win32 + GDI+ 自绘无边框窗口，不采用 Win32 原生窗口边框样式；
 *    - 分层窗口（WS_EX_LAYERED + UpdateLayeredWindow）渲染 32bpp ARGB，
 *      外围自绘四周连续柔和阴影，面板内容全部由本地位图提交；
 *    - 标题栏多彩渐变自绘，左上角不绘制图标与标题文字；
 *    - Windows 11 面板自绘小圆角，Windows 10 及以下面板直角；
 *    - DPI 感知（Per-Monitor V2，逐级降级）；
 *    - 外壳逻辑封装为可复用窗口类，后续业务窗口项目可直接挂载客户区内容；
 *    - 工程配置：Release | x64 | 静态 MT 链接。
 *
 *  复用方式（后续项目）：
 *    1. 引用本文件中的窗口类注册函数 BaiqinRegisterFrameClass；
 *    2. 调用 BaiqinCreateFrameWindow 创建外壳窗口；
 *    3. 在客户区（标题栏以下区域）挂载自有业务内容。
 * ============================================================================
 */

#include <windows.h>
#include <windowsx.h>
#include <gdiplus.h>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "gdiplus.lib")

using namespace Gdiplus;

/* ---------------------------------------------------------------------------
 *  外观常量（逻辑像素，绘制时按 DPI 缩放）
 * ------------------------------------------------------------------------ */
static const INT kTitleBarHeight = 40;   // 标题栏高度
static const INT kButtonWidth    = 46;   // 标题栏按钮宽度
static const INT kResizeBorder   = 6;    // 面板边缘缩放命中厚度
static const INT kMinPanelW      = 360;  // 面板（业务区）最小宽度
static const INT kMinPanelH      = 260;  // 面板（业务区）最小高度
static const INT kShadowMargin   = 24;  // 外围阴影边距
static const INT kShadowLayers   = 8;    // 阴影叠层数量
static const INT kShadowAlphaMax = 38;   // 阴影峰值不透明度
static const INT kWin11Radius    = 8;    // Win11 面板小圆角半径

// 冷彩配色（对齐参考图）：浅蓝 → 天蓝 → 柠檬黄绿 → 薄荷 → 青 → 蓝紫
static const Color kPalette[6] = {
    Color(166, 198, 242), Color(183, 216, 240), Color(230, 242, 154),
    Color(162, 232, 184), Color(143, 217, 210), Color(151, 169, 236)
};
static const INT kPaletteCount = 6;

/* ---------------------------------------------------------------------------
 *  标题栏按钮枚举
 * ------------------------------------------------------------------------ */
enum CaptionButton
{
    BtnNone = 0,
    BtnMin,
    BtnMax,
    BtnClose
};

/* ---------------------------------------------------------------------------
 *  窗口附属数据（挂在 GWLP_USERDATA）
 * ------------------------------------------------------------------------ */
struct FrameData
{
    HWND          hWnd;
    INT           dpi;
    bool          maximized;
    bool          isWin11;
    CaptionButton hover;
    INT           margin;    // 阴影边距（像素）
    INT           panelW;     // 面板（业务内容区）宽度（像素）
    INT           panelH;     // 面板高度（像素）
    Rect          btnMin;
    Rect          btnMax;
    Rect          btnClose;
};

static const wchar_t kFrameClassName[] = L"BaiqinCustomFrameWindowClass";

/* ---------------------------------------------------------------------------
 *  工具函数
 * ------------------------------------------------------------------------ */

// 逻辑像素按当前 DPI 缩放
static INT ScaleByDpi(INT value, INT dpi)
{
    return MulDiv(value, dpi, 96);
}

// 读取系统内部版本号（区分 Win11 / Win10），走 ntdll RtlGetVersion
static DWORD GetSystemBuildNumber()
{
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (ntdll == nullptr) return 0;

    typedef LONG(WINAPI * PFN_RtlGetVersion)(OSVERSIONINFOW*);
    PFN_RtlGetVersion pfn = (PFN_RtlGetVersion)GetProcAddress(ntdll, "RtlGetVersion");
    if (pfn == nullptr) return 0;

    OSVERSIONINFOW info;
    ZeroMemory(&info, sizeof(info));
    info.dwOSVersionInfoSize = sizeof(info);
    if (pfn(&info) == 0)
    {
        return info.dwBuildNumber;
    }
    return 0;
}

// 开启 DPI 感知：优先 Per-Monitor V2，逐级降级
static void EnableDpiAwareness()
{
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32 != nullptr)
    {
        typedef BOOL(WINAPI * PFN_SetProcessDpiAwarenessContext)(DPI_AWARENESS_CONTEXT);
        PFN_SetProcessDpiAwarenessContext pfn =
            (PFN_SetProcessDpiAwarenessContext)GetProcAddress(user32, "SetProcessDpiAwarenessContext");
        if (pfn != nullptr && pfn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2))
        {
            return;
        }
    }

    HMODULE shcore = LoadLibraryW(L"shcore.dll");
    if (shcore != nullptr)
    {
        typedef HRESULT(WINAPI * PFN_SetProcessDpiAwareness)(int);
        PFN_SetProcessDpiAwareness pfn =
            (PFN_SetProcessDpiAwareness)GetProcAddress(shcore, "SetProcessDpiAwareness");
        if (pfn != nullptr) pfn(2);
        FreeLibrary(shcore);
        return;
    }

    SetProcessDPIAware();
}

// 计算标题栏三个按钮的命中矩形（面板内坐标，原点为面板左上角）
static void LayoutCaptionButtons(FrameData* data, INT panelWidth)
{
    INT btnW   = ScaleByDpi(kButtonWidth, data->dpi);
    INT titleH = ScaleByDpi(kTitleBarHeight, data->dpi);

    data->btnClose = Rect(panelWidth - btnW, 0, btnW, titleH);
    data->btnMax   = Rect(panelWidth - btnW * 2, 0, btnW, titleH);
    data->btnMin   = Rect(panelWidth - btnW * 3, 0, btnW, titleH);
}

// 命中检测：返回鼠标所在的标题栏按钮（面板内坐标）
static CaptionButton HitTestButton(const FrameData* data, INT x, INT y)
{
    Point pt(x, y);
    if (data->btnClose.Contains(pt)) return BtnClose;
    if (data->btnMax.Contains(pt))    return BtnMax;
    if (data->btnMin.Contains(pt))    return BtnMin;
    return BtnNone;
}

// 向路径追加一个（可能直角的）圆角矩形
static void AddRoundedRectPath(GraphicsPath& path, const RectF& rect, REAL radius)
{
    if (radius <= 0.0f)
    {
        path.AddRectangle(rect);
        return;
    }

    REAL x = rect.X;
    REAL y = rect.Y;
    REAL w = rect.Width;
    REAL h = rect.Height;
    REAL r = radius;
    if (r > w / 2.0f) r = w / 2.0f;
    if (r > h / 2.0f) r = h / 2.0f;

    path.AddArc(x, y, r, r, 180.0f, 90.0f);
    path.AddArc(x + w - r, y, r, r, 270.0f, 90.0f);
    path.AddArc(x + w - r, y + h - r, r, r, 0.0f, 90.0f);
    path.AddArc(x, y + h - r, r, r, 90.0f, 90.0f);
    path.CloseFigure();
}

/* ---------------------------------------------------------------------------
 *  绘制：外围阴影（多层半透明黑圆角矩形叠加，模拟柔和扩散）
 * ------------------------------------------------------------------------ */
static void DrawShadow(Graphics& graphics, const RectF& panel, REAL radius, INT margin, REAL yOffset)
{
    for (INT i = kShadowLayers; i >= 1; --i)
    {
        REAL expand = (REAL)i / (REAL)kShadowLayers * (REAL)margin;
        INT alpha  = (INT)((REAL)kShadowAlphaMax * (1.0f - (REAL)i / (REAL)kShadowLayers));
        if (alpha < 4) alpha = 4;

        RectF sh = panel;
        sh.Inflate(expand, expand);
        sh.Y += yOffset; // 阴影整体略向下偏移，上淡下深更自然

        GraphicsPath path;
        AddRoundedRectPath(path, sh, radius + expand);

        SolidBrush shadowBrush(Color(alpha, 45, 45, 45));
        graphics.FillPath(&shadowBrush, &path);
    }
}

/* ---------------------------------------------------------------------------
 *  绘制：标题栏按钮图标
 * ------------------------------------------------------------------------ */
static void DrawCaptionIcon(Graphics& graphics, const Rect& rect, CaptionButton button,
                            CaptionButton hover, INT dpi)
{
    bool isClose = (button == BtnClose);
    bool hot     = (hover == button);

    if (hot)
    {
        Color hotColor = isClose ? Color(232, 17, 35) : Color(255, 255, 255, 90);
        SolidBrush hotBrush(hotColor);
        graphics.FillRectangle(&hotBrush, rect);
    }

    Color iconColor = (isClose && hot) ? Color(255, 255, 255) : Color(58, 63, 77);
    Pen iconPen(iconColor, 1.2f);
    iconPen.SetLineCap(LineCapFlat, LineCapFlat, DashCapFlat);

    INT cx = rect.GetLeft() + rect.Width / 2;
    INT cy = rect.GetTop() + rect.Height / 2;
    INT len = ScaleByDpi(10, dpi);
    INT half = len / 2;

    switch (button)
    {
        case BtnMin:
            graphics.DrawLine(&iconPen, cx - half, cy, cx + half, cy);
            break;
        case BtnMax:
            graphics.DrawRectangle(&iconPen, cx - half, cy - half, len, len);
            break;
        case BtnClose:
            graphics.DrawLine(&iconPen, cx - half, cy - half, cx + half, cy + half);
            graphics.DrawLine(&iconPen, cx + half, cy - half, cx - half, cy + half);
            break;
        default:
            break;
    }
}

/* ---------------------------------------------------------------------------
 *  绘制：面板主体（面板内坐标，原点 0,0）
 * ------------------------------------------------------------------------ */
static void FillPanel(Graphics& graphics, const RectF& panel, REAL radius, FrameData* data)
{
    GraphicsPath body;
    AddRoundedRectPath(body, panel, radius);

    // 面板白底
    SolidBrush clientBg(Color(255, 255, 255, 255));
    graphics.FillPath(&clientBg, &body);

    // 裁剪到面板形状后绘制标题栏与内容，避免越出圆角
    graphics.SetClip(&body);

    INT titleH = ScaleByDpi(kTitleBarHeight, data->dpi);

    // 标题栏：多段水平冷彩渐变
    RectF titleRect(0.0f, 0.0f, panel.Width, (REAL)titleH);
    LinearGradientBrush titleBrush(titleRect, kPalette[0], kPalette[kPaletteCount - 1],
                                   LinearGradientModeHorizontal);
    REAL positions[kPaletteCount];
    for (INT i = 0; i < kPaletteCount; ++i)
    {
        positions[i] = (REAL)i / (REAL)(kPaletteCount - 1);
    }
    titleBrush.SetInterpolationColors(kPalette, positions, kPaletteCount);
    graphics.FillRectangle(&titleBrush, titleRect);

    // 标题栏底部高光细线
    Pen highlightPen(Color(255, 255, 255, 120), 1.0f);
    graphics.DrawLine(&highlightPen, 0.0f, (REAL)(titleH - 1), panel.Width, (REAL)(titleH - 1));

    // 标题栏按钮
    DrawCaptionIcon(graphics, data->btnMin,   BtnMin,   data->hover, data->dpi);
    DrawCaptionIcon(graphics, data->btnMax,    BtnMax,    data->hover, data->dpi);
    DrawCaptionIcon(graphics, data->btnClose,  BtnClose,  data->hover, data->dpi);

    graphics.ResetClip();
}

/* ---------------------------------------------------------------------------
 *  分层窗口渲染：32bpp ARGB 位图 → UpdateLayeredWindow 一次提交
 * ------------------------------------------------------------------------ */
static void RenderLayered(HWND hWnd, FrameData* data)
{
    RECT rc;
    GetClientRect(hWnd, &rc);
    INT totalW = rc.right  - rc.left;
    INT totalH = rc.bottom - rc.top;
    if (totalW <= 0 || totalH <= 0) return;

    INT margin = data->maximized ? 0 : data->margin;
    INT panelW = totalW - 2 * margin;
    INT panelH = totalH - 2 * margin;
    bool panelValid = (panelW > 0 && panelH > 0);
    if (panelValid)
    {
        data->panelW = panelW;
        data->panelH = panelH;
    }

    HDC screen = GetDC(hWnd);

    BITMAPINFO bmi;
    ZeroMemory(&bmi, sizeof(bmi));
    bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth       = totalW;
    bmi.bmiHeader.biHeight      = -totalH; // 自上而下
    bmi.bmiHeader.biPlanes      = 1;
    bmi.bmiHeader.biBitCount    = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP hBmp = CreateDIBSection(screen, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (hBmp == nullptr) { ReleaseDC(hWnd, screen); return; }

    HDC memDc = CreateCompatibleDC(screen);
    HBITMAP oldBmp = (HBITMAP)SelectObject(memDc, hBmp);
    if (bits != nullptr) ZeroMemory(bits, (SIZE_T)totalW * totalH * 4);

    Graphics graphics(memDc);
    graphics.SetSmoothingMode(SmoothingModeAntiAlias);
    graphics.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);

    REAL radius = data->isWin11 ? (REAL)ScaleByDpi(kWin11Radius, data->dpi) : 0.0f;

    if (panelValid)
    {
        RectF panel((REAL)margin, (REAL)margin, (REAL)panelW, (REAL)panelH);

        // 先画外围阴影，再平移到面板原点画主体
        if (!data->maximized)
        {
            REAL yOffset = (REAL)ScaleByDpi(3, data->dpi);
            DrawShadow(graphics, panel, radius, margin, yOffset);
        }

        graphics.TranslateTransform(panel.X, panel.Y);
        RectF panelLocal(0.0f, 0.0f, panel.Width, panel.Height);
        FillPanel(graphics, panelLocal, radius, data);
        graphics.ResetTransform();
    }
    // 面板无效时位图保持全透明并照常提交，覆盖掉上一帧残留
    graphics.Flush();

    SIZE  sz  = { totalW, totalH };
    POINT src = { 0, 0 };
    BLENDFUNCTION blend = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    // pptDst 传 nullptr：渲染只提交位图，不改变窗口当前屏幕位置
    UpdateLayeredWindow(hWnd, screen, nullptr, &sz, memDc, &src, 0, &blend, ULW_ALPHA);

    SelectObject(memDc, oldBmp);
    DeleteObject(hBmp);
    DeleteDC(memDc);
    ReleaseDC(hWnd, screen);
}

/* ---------------------------------------------------------------------------
 *  窗口过程
 * ------------------------------------------------------------------------ */
static LRESULT CALLBACK FrameWndProc(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    FrameData* data = (FrameData*)GetWindowLongPtrW(hWnd, GWLP_USERDATA);

    switch (message)
    {
        case WM_CREATE:
        {
            FrameData* self = new FrameData();
            self->hWnd      = hWnd;
            self->dpi       = (INT)GetDpiForWindow(hWnd);
            self->maximized = false;
            self->isWin11   = (GetSystemBuildNumber() >= 22000);
            self->hover     = BtnNone;
            self->margin    = ScaleByDpi(kShadowMargin, self->dpi);
            self->panelW    = 0;
            self->panelH    = 0;
            SetWindowLongPtrW(hWnd, GWLP_USERDATA, (LONG_PTR)self);

            RECT rc;
            GetClientRect(hWnd, &rc);
            LayoutCaptionButtons(self, rc.right - rc.left - 2 * self->margin);
            return 0;
        }

        case WM_DPICHANGED:
        {
            if (data != nullptr)
            {
                data->dpi    = (INT)LOWORD(wParam);
                data->margin = ScaleByDpi(kShadowMargin, data->dpi);
                RECT rc;
                GetClientRect(hWnd, &rc);
                LayoutCaptionButtons(data, (rc.right - rc.left) - 2 * data->margin);
                RenderLayered(hWnd, data);
            }
            return 0;
        }

        case WM_SIZE:
        {
            if (data != nullptr)
            {
                data->maximized = (wParam == SIZE_MAXIMIZED);
                RECT rc;
                GetClientRect(hWnd, &rc);
                INT m = data->maximized ? 0 : data->margin;
                LayoutCaptionButtons(data, (rc.right - rc.left) - 2 * m);
                RenderLayered(hWnd, data);
            }
            return 0;
        }

        case WM_GETMINMAXINFO:
        {
            if (data != nullptr)
            {
                PMINMAXINFO mmi = (PMINMAXINFO)lParam;
                INT minW = ScaleByDpi(kMinPanelW, data->dpi) + 2 * data->margin;
                INT minH = ScaleByDpi(kMinPanelH, data->dpi) + 2 * data->margin;
                mmi->ptMinTrackSize.x = minW;
                mmi->ptMinTrackSize.y = minH;
            }
            return 0;
        }

        case WM_NCLBUTTONDOWN:
        {
            // 仅标题栏由此处发起拖动；边框缩放命中（HTTOP/LEFT/...）交默认过程处理
            if (data != nullptr && wParam == HTCAPTION)
            {
                ReleaseCapture();
                DefWindowProcW(hWnd, WM_NCLBUTTONDOWN, HTCAPTION, lParam);
                return 0;
            }
            break;
        }

        case WM_NCCALCSIZE:
        {
            // 移除原生非客户区，整窗交给自绘
            return 0;
        }

        case WM_NCHITTEST:
        {
            if (data == nullptr) break;

            POINT pt;
            pt.x = GET_X_LPARAM(lParam);
            pt.y = GET_Y_LPARAM(lParam);
            ScreenToClient(hWnd, &pt);

            INT margin = data->maximized ? 0 : data->margin;
            pt.x -= margin;
            pt.y -= margin;

            // 阴影边距区域：鼠标穿透，不参与拖动 / 缩放 / 命中
            if (pt.x < 0 || pt.y < 0 || pt.x >= data->panelW || pt.y >= data->panelH)
            {
                return HTTRANSPARENT;
            }

            INT thickness = ScaleByDpi(kResizeBorder, data->dpi);

            if (!data->maximized)
            {
                if (pt.x < thickness && pt.y < thickness)             return HTTOPLEFT;
                if (pt.x > data->panelW - thickness && pt.y < thickness) return HTTOPRIGHT;
                if (pt.x < thickness && pt.y > data->panelH - thickness) return HTBOTTOMLEFT;
                if (pt.x > data->panelW - thickness && pt.y > data->panelH - thickness) return HTBOTTOMRIGHT;
                if (pt.x < thickness)                                  return HTLEFT;
                if (pt.x > data->panelW - thickness)                   return HTRIGHT;
                if (pt.y < thickness)                                  return HTTOP;
                if (pt.y > data->panelH - thickness)                   return HTBOTTOM;
            }

            INT titleH = ScaleByDpi(kTitleBarHeight, data->dpi);
            if (pt.y < titleH)
            {
                if (HitTestButton(data, pt.x, pt.y) != BtnNone) return HTCLIENT;
                return HTCAPTION; // 标题栏拖动移动窗口
            }
            return HTCLIENT;
        }

        case WM_MOUSEMOVE:
        {
            if (data == nullptr) break;
            INT margin = data->maximized ? 0 : data->margin;
            INT x = GET_X_LPARAM(lParam) - margin;
            INT y = GET_Y_LPARAM(lParam) - margin;
            CaptionButton hit = HitTestButton(data, x, y);

            if (hit != data->hover)
            {
                data->hover = hit;
                RenderLayered(hWnd, data);
            }

            TRACKMOUSEEVENT track;
            track.cbSize    = sizeof(TRACKMOUSEEVENT);
            track.dwFlags   = TME_LEAVE;
            track.hwndTrack = hWnd;
            TrackMouseEvent(&track);
            return 0;
        }

        case WM_MOUSELEAVE:
        {
            if (data != nullptr && data->hover != BtnNone)
            {
                data->hover = BtnNone;
                RenderLayered(hWnd, data);
            }
            return 0;
        }

        case WM_LBUTTONDOWN:
        {
            if (data == nullptr) break;
            INT margin = data->maximized ? 0 : data->margin;
            INT x = GET_X_LPARAM(lParam) - margin;
            INT y = GET_Y_LPARAM(lParam) - margin;
            CaptionButton hit = HitTestButton(data, x, y);
            switch (hit)
            {
                case BtnMin:
                    ShowWindow(hWnd, SW_MINIMIZE);
                    return 0;
                case BtnMax:
                    ShowWindow(hWnd, data->maximized ? SW_RESTORE : SW_MAXIMIZE);
                    return 0;
                case BtnClose:
                    DestroyWindow(hWnd);
                    return 0;
                default:
                    break;
            }
            // 标题栏拖动由 WM_NCLBUTTONDOWN / HTCAPTION 路径处理，此处只识别按钮
            break;
        }

        case WM_PAINT:
        {
            if (data != nullptr)
            {
                PAINTSTRUCT ps;
                BeginPaint(hWnd, &ps);
                RenderLayered(hWnd, data);
                EndPaint(hWnd, &ps);
            }
            return 0;
        }

        case WM_ERASEBKGND:
        {
            return 1;
        }

        case WM_DESTROY:
        {
            PostQuitMessage(0);
            return 0;
        }

        case WM_NCDESTROY:
        {
            FrameData* self = (FrameData*)GetWindowLongPtrW(hWnd, GWLP_USERDATA);
            delete self;
            SetWindowLongPtrW(hWnd, GWLP_USERDATA, (LONG_PTR)nullptr);
            return 0;
        }

        default:
            break;
    }

    return DefWindowProcW(hWnd, message, wParam, lParam);
}

/* ---------------------------------------------------------------------------
 *  复用接口：注册外壳窗口类
 * ------------------------------------------------------------------------ */
static BOOL BaiqinRegisterFrameClass(HINSTANCE hInstance)
{
    WNDCLASSEXW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize        = sizeof(wc);
    wc.style         = 0;
    wc.lpfnWndProc   = FrameWndProc;
    wc.hInstance     = hInstance;
    wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = kFrameClassName;
    // 不设置 hIcon / hIconSm：左上角与任务栏均不显示系统图标

    return RegisterClassExW(&wc) != 0;
}

/* ---------------------------------------------------------------------------
 *  复用接口：创建外壳窗口（width / height 为面板业务内容尺寸）
 * ------------------------------------------------------------------------ */
static HWND BaiqinCreateFrameWindow(HINSTANCE hInstance, INT width, INT height, int nCmdShow)
{
    INT dpi    = GetDpiForSystem();
    INT margin = ScaleByDpi(kShadowMargin, dpi);
    INT winW   = width  + 2 * margin;
    INT winH   = height + 2 * margin;

    // 按主屏工作区（扣除任务栏等区域）居中
    RECT rcWork;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &rcWork, 0);
    INT workW = rcWork.right  - rcWork.left;
    INT workH = rcWork.bottom - rcWork.top;
    INT x = rcWork.left + (workW - winW)  / 2;
    INT y = rcWork.top  + (workH - winH) / 2;
    if (x < rcWork.left) x = rcWork.left;
    if (y < rcWork.top)  y = rcWork.top;

    HWND hWnd = CreateWindowExW(
        WS_EX_LAYERED,
        kFrameClassName,
        nullptr,                         // 无标题文字
        WS_POPUP | WS_MINIMIZEBOX | WS_MAXIMIZEBOX,
        x, y, winW, winH,
        nullptr, nullptr, hInstance, nullptr);

    if (hWnd != nullptr)
    {
        // 先在隐藏状态下定位到居中位置，再显示，避免默认原点闪现
        SetWindowPos(hWnd, nullptr, x, y, 0, 0,
                     SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_HIDEWINDOW);
        ShowWindow(hWnd, nCmdShow);
        UpdateWindow(hWnd);
    }
    return hWnd;
}

/* ---------------------------------------------------------------------------
 *  程序入口
 * ------------------------------------------------------------------------ */
int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, LPSTR lpCmdLine, int nCmdShow)
{
    (void)hPrevInstance;
    (void)lpCmdLine;

    EnableDpiAwareness();

    ULONG_PTR gdiToken = 0;
    GdiplusStartupInput gdiInput;
    GdiplusStartup(&gdiToken, &gdiInput, nullptr);

    if (!BaiqinRegisterFrameClass(hInstance))
    {
        GdiplusShutdown(gdiToken);
        return 0;
    }

    // 初始面板尺寸（逻辑像素，DPI 缩放由绘制逻辑处理）
    HWND hWnd = BaiqinCreateFrameWindow(hInstance, 720, 460, nCmdShow);
    if (hWnd == nullptr)
    {
        GdiplusShutdown(gdiToken);
        return 0;
    }

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0)
    {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    GdiplusShutdown(gdiToken);
    return (int)msg.wParam;
}
