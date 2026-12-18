// =====================================================================
//  ローカルAI「キャラクター」 ─ タスクトレイ常駐マスコット版
//
//  やること
//   ・タスクトレイ（時計の左の通知領域）にキャラクターの顔アイコンを出す
//   ・アイコンを左クリックすると、画面の横にキャラクターが出たり消えたりする
//   ・キャラの手前に小さな入力欄が出て、そこで会話できる
//   ・返事の感情に合わせて立ち絵が切り替わる
//   ・runtime\ にも書き出すので、viewer.ps1 や OBS からも使える
//
//  絵の透明部分をきれいに抜くために「レイヤードウィンドウ」という
//  仕組みを使っています。四角い枠が出ず、キャラの形だけが浮きます。
//
//  ビルド: BUILD.bat（gdiplus が必要です）
// =====================================================================

#ifndef UNICODE
#define UNICODE
#endif
#define NOMINMAX

#include "character_core.h"

#include <objidl.h>
#include <gdiplus.h>
#include <shellapi.h>
#include <commctrl.h>
#include <thread>
#include <algorithm>

#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")

using namespace Gdiplus;

// ---- ウィンドウ間でやり取りするための合図 ----
#define WM_TRAYICON   (WM_APP + 1)
#define WM_AI_REPLY   (WM_APP + 2)
#define WM_AI_ERROR   (WM_APP + 3)

#define ID_TRAY       1001
#define IDM_TOGGLE    2001
#define IDM_RESET     2002
#define IDM_CONSOLE   2003
#define IDM_CONFIG    2004
#define IDM_RELOAD    2005
#define IDM_POSRESET  2006
#define IDM_EXIT      2099

// ---- 全体で使う入れ物 ----
struct App {
    HINSTANCE hInst        = nullptr;
    HWND      hMascot      = nullptr;   // キャラの絵（枠なし・透明）
    HWND      hPanel       = nullptr;   // セリフと入力欄
    HWND      hEdit        = nullptr;
    HWND      hText        = nullptr;
    HFONT     hFontText    = nullptr;
    HFONT     hFontEdit    = nullptr;
    HBRUSH    hBrushBg     = nullptr;
    NOTIFYICONDATAW nid    = {};

    std::wstring base, assetsDir, configDir, runtimeDir, logsDir;
    std::map<std::string, std::string> S;

    std::string model, host, keepAlive, temperature, numCtx, numPredict;
    int    port = 11434;
    DWORD  timeoutMs = 180000;
    size_t maxTurns = 12;
    bool   sendSystem = true, sendReminder = true, saveLog = true;
    std::string systemPrompt, reminder;

    std::vector<ChatTurn> history;
    size_t baseCount = 0;

    int  mascotW = 0, mascotH = 0;
    bool visible = true;
    bool busy    = false;

    // ドラッグ移動用
    bool  dragging = false;
    POINT dragStart{};
    POINT winStart{};

    ULONG_PTR gdiplusToken = 0;
    std::string currentSprite = "PANEL_1_NORMAL_SMILE.png";
};
static App g;

// =====================================================================
//  PNG を読み込んでレイヤードウィンドウに貼り付ける
// =====================================================================
static bool draw_sprite(const std::wstring& pngPath, int w, int h) {
    Bitmap src(pngPath.c_str());
    if (src.GetLastStatus() != Ok) return false;

    // 指定サイズに縮小した絵を作る
    Bitmap dst(w, h, PixelFormat32bppARGB);
    {
        Graphics gfx(&dst);
        gfx.SetInterpolationMode(InterpolationModeHighQualityBicubic);
        gfx.SetPixelOffsetMode(PixelOffsetModeHighQuality);
        gfx.Clear(Color(0, 0, 0, 0));
        gfx.DrawImage(&src, 0, 0, w, h);
    }

    BitmapData bd;
    Rect rc(0, 0, w, h);
    if (dst.LockBits(&rc, ImageLockModeRead, PixelFormat32bppARGB, &bd) != Ok) return false;

    // 画面に出すための入れ物（上下反転しない形で作る）
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth       = w;
    bi.bmiHeader.biHeight      = -h;          // マイナス＝上から下へ並べる
    bi.bmiHeader.biPlanes      = 1;
    bi.bmiHeader.biBitCount    = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HDC hdcScreen = GetDC(NULL);
    HBITMAP hbm = CreateDIBSection(hdcScreen, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!hbm) { dst.UnlockBits(&bd); ReleaseDC(NULL, hdcScreen); return false; }

    // Windowsに渡すときは「色に透明度をあらかじめ掛けた形」にする必要がある
    BYTE* srcRow = (BYTE*)bd.Scan0;
    BYTE* dstRow = (BYTE*)bits;
    for (int y = 0; y < h; y++) {
        BYTE* s = srcRow + (size_t)y * bd.Stride;
        BYTE* d = dstRow + (size_t)y * w * 4;
        for (int x = 0; x < w; x++) {
            BYTE b = s[0], gg = s[1], r = s[2], a = s[3];
            d[0] = (BYTE)((b  * a + 127) / 255);
            d[1] = (BYTE)((gg * a + 127) / 255);
            d[2] = (BYTE)((r  * a + 127) / 255);
            d[3] = a;
            s += 4; d += 4;
        }
    }
    dst.UnlockBits(&bd);

    HDC hdcMem = CreateCompatibleDC(hdcScreen);
    HGDIOBJ old = SelectObject(hdcMem, hbm);

    RECT wr; GetWindowRect(g.hMascot, &wr);
    POINT ptWin  = { wr.left, wr.top };
    SIZE  szWin  = { w, h };
    POINT ptSrc  = { 0, 0 };
    BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };

    BOOL ok = UpdateLayeredWindow(g.hMascot, hdcScreen, &ptWin, &szWin,
                                  hdcMem, &ptSrc, 0, &bf, ULW_ALPHA);

    SelectObject(hdcMem, old);
    DeleteDC(hdcMem);
    DeleteObject(hbm);
    ReleaseDC(NULL, hdcScreen);
    return ok != FALSE;
}

static void set_sprite(const std::string& file) {
    g.currentSprite = file;
    draw_sprite(g.assetsDir + L"\\" + to_wide(file), g.mascotW, g.mascotH);
}

// =====================================================================
//  ウィンドウの位置決め（キャラを画面の横に、パネルをその隣に）
// =====================================================================
// ---------------------------------------------------------------------
// キャラの位置を覚える／思い出す
//   runtime\mascot_pos.txt に「x,y」の形で保存します。
//   画面構成が変わって位置が画面の外になった場合は、既定位置に戻します。
// ---------------------------------------------------------------------
static void save_mascot_pos() {
    RECT wr; GetWindowRect(g.hMascot, &wr);
    write_text_utf8(g.runtimeDir + L"\\mascot_pos.txt",
                    std::to_string(wr.left) + "," + std::to_string(wr.top));
}

static void clear_mascot_pos() {
    DeleteFileW((g.runtimeDir + L"\\mascot_pos.txt").c_str());
}

// 保存された位置が使えるなら true を返し、x/y に入れて返します
static bool load_mascot_pos(int& x, int& y) {
    std::string s = trim(read_text_utf8(g.runtimeDir + L"\\mascot_pos.txt"));
    size_t comma = s.find(',');
    if (comma == std::string::npos) return false;
    try {
        x = std::stoi(s.substr(0, comma));
        y = std::stoi(s.substr(comma + 1));
    } catch (...) { return false; }

    // 画面の外に飛んでいないか確認（キャラの上半分が見えていればOK）
    POINT check = { x + g.mascotW / 2, y + g.mascotH / 4 };
    if (!MonitorFromPoint(check, MONITOR_DEFAULTTONULL)) return false;
    return true;
}

static void layout_windows(bool keepMascotPos) {
    RECT work; SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);

    int mx, my;
    if (keepMascotPos) {
        RECT wr; GetWindowRect(g.hMascot, &wr);
        mx = wr.left; my = wr.top;
    } else if (load_mascot_pos(mx, my)) {
        // 前回ドラッグした位置をそのまま使う
    } else {
        const std::string side = cfg(g.S, "mascot_side", "right");
        int offX = std::stoi(cfg(g.S, "mascot_offset_x", "16"));
        int offY = std::stoi(cfg(g.S, "mascot_offset_y", "0"));
        my = work.bottom - g.mascotH - offY;
        mx = (side == "left") ? (work.left + offX)
                              : (work.right - g.mascotW - offX);
    }
    SetWindowPos(g.hMascot, HWND_TOPMOST, mx, my, g.mascotW, g.mascotH, SWP_NOACTIVATE);

    // パネルはキャラの反対側（画面の内側）に寄せる
    const int pw = 400, ph = 210;
    int px = mx + g.mascotW / 2 - pw / 2;
    if (px + pw > work.right) px = work.right - pw - 8;
    if (px < work.left)       px = work.left + 8;
    int py = my - ph - 8;
    if (py < work.top) py = work.top + 8;
    SetWindowPos(g.hPanel, HWND_TOPMOST, px, py, pw, ph, SWP_NOACTIVATE);
}

static void show_all(bool show) {
    g.visible = show;
    ShowWindow(g.hMascot, show ? SW_SHOWNOACTIVATE : SW_HIDE);
    ShowWindow(g.hPanel,  show ? SW_SHOWNOACTIVATE : SW_HIDE);
    if (show) {
        SetWindowPos(g.hMascot, HWND_TOPMOST, 0,0,0,0, SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
        SetWindowPos(g.hPanel,  HWND_TOPMOST, 0,0,0,0, SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
        SetForegroundWindow(g.hPanel);
        SetFocus(g.hEdit);
    }
}

static void set_panel_text(const std::string& utf8) {
    SetWindowTextW(g.hText, to_wide(utf8).c_str());
}

// =====================================================================
//  AIへの送信（画面が固まらないよう、別スレッドで行う）
// =====================================================================
static void send_to_ai(const std::string& userText) {
    if (g.busy) return;
    g.busy = true;
    EnableWindow(g.hEdit, FALSE);
    set_panel_text("……考え中");

    g.history.push_back({ "user", userText });

    std::vector<ChatTurn> payload = g.history;
    if (g.sendReminder && !g.reminder.empty()) {
        ChatTurn last = payload.back();
        payload.pop_back();
        payload.push_back({ "system", g.reminder });
        payload.push_back(last);
    }

    std::string json = build_chat_json(g.model, payload, g.keepAlive,
                                       g.temperature, g.numCtx, g.numPredict);
    Endpoint ep{ g.host, g.port };
    DWORD  to   = g.timeoutMs;
    HWND   hwnd = g.hPanel;

    std::thread([json, ep, to, hwnd]() {
        HttpResult r = http_post_json(ep, "/api/chat", json, to);
        std::string* out = new std::string();
        if (!r.error.empty())            { *out = r.error;  PostMessageW(hwnd, WM_AI_ERROR, 0, (LPARAM)out); return; }
        if (r.status != 200)             { *out = "OllamaがHTTP " + std::to_string(r.status) + " を返しました。";
                                           PostMessageW(hwnd, WM_AI_ERROR, 0, (LPARAM)out); return; }
        std::string reply = extract_message_content(r.body);
        if (reply.empty())               { *out = "返事の解析に失敗しました。";
                                           PostMessageW(hwnd, WM_AI_ERROR, 0, (LPARAM)out); return; }
        *out = reply;
        PostMessageW(hwnd, WM_AI_REPLY, 0, (LPARAM)out);
    }).detach();
}

static void on_reply(const std::string& reply, const std::string& userText) {
    std::string display = reply;
    std::string emotion = extract_emotion_tag(display);
    std::string sprite  = emotion_to_sprite(emotion);

    set_sprite(sprite);
    set_panel_text(display);

    write_text_utf8(g.runtimeDir + L"\\current_sprite.txt",  sprite);
    write_text_utf8(g.runtimeDir + L"\\current_emotion.txt", emotion);
    write_text_utf8(g.runtimeDir + L"\\current_line.txt",    display);

    g.history.push_back({ "assistant", reply });

    if (g.saveLog) {
        std::wstring lp = g.logsDir + L"\\chat_" + to_wide(now_str("%Y%m%d")) + L".txt";
        append_text_utf8(lp,
            "[" + now_str("%H:%M:%S") + "] キミ: " + userText + "\n" +
            "[" + now_str("%H:%M:%S") + "] キャラクター(" + emotion + "): " + display + "\n");
    }

    while (g.history.size() > g.baseCount + g.maxTurns * 2)
        g.history.erase(g.history.begin() + g.baseCount, g.history.begin() + g.baseCount + 2);
}

// =====================================================================
//  入力欄のEnterキーを拾うための小細工
// =====================================================================
static WNDPROC g_oldEditProc = nullptr;
static std::string g_lastUserText;

static LRESULT CALLBACK EditProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_KEYDOWN && w == VK_RETURN) {
        wchar_t buf[1024] = {0};
        GetWindowTextW(h, buf, 1023);
        std::string t = trim(to_utf8(buf));
        SetWindowTextW(h, L"");
        if (!t.empty()) {
            if (t == "/reset") {
                g.history.resize(g.baseCount);
                set_panel_text("会話の記憶をリセットしたよ。（ムスッ）");
                set_sprite("PANEL_1_NORMAL_SMILE.png");
            } else {
                g_lastUserText = t;
                send_to_ai(t);
            }
        }
        return 0;
    }
    if (m == WM_KEYDOWN && w == VK_ESCAPE) { show_all(false); return 0; }
    return CallWindowProcW(g_oldEditProc, h, m, w, l);
}

// =====================================================================
//  タスクトレイのメニュー
// =====================================================================
static void show_tray_menu(HWND hwnd) {
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, IDM_TOGGLE,  g.visible ? L"キャラクターを隠す" : L"キャラクターを出す");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, IDM_RESET,   L"会話の記憶をリセット");
    AppendMenuW(m, MF_STRING, IDM_RELOAD,  L"設定を読み直す");
    AppendMenuW(m, MF_STRING, IDM_POSRESET, L"位置をリセット");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, IDM_CONSOLE, L"コンソール版を開く");
    AppendMenuW(m, MF_STRING, IDM_CONFIG,  L"設定フォルダを開く");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, IDM_EXIT,    L"終了");

    POINT pt; GetCursorPos(&pt);
    SetForegroundWindow(hwnd);
    TrackPopupMenu(m, TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, NULL);
    PostMessageW(hwnd, WM_NULL, 0, 0);
    DestroyMenu(m);
}

// =====================================================================
//  設定の読み込み
// =====================================================================
static void load_all_settings() {
    g.S = load_settings(g.configDir + L"\\settings.ini");
    g.model       = cfg(g.S, "model", "gemma2:2b");
    g.host        = cfg(g.S, "host", "127.0.0.1");
    g.port        = std::stoi(cfg(g.S, "port", "11434"));
    g.keepAlive   = cfg(g.S, "keep_alive", "30m");
    g.temperature = cfg(g.S, "temperature", "0.8");
    g.numCtx      = cfg(g.S, "num_ctx", "4096");
    g.numPredict  = cfg(g.S, "num_predict", "300");
    g.timeoutMs   = (DWORD)std::stoul(cfg(g.S, "timeout_ms", "180000"));
    g.maxTurns    = (size_t)std::stoul(cfg(g.S, "max_turns", "12"));
    g.sendSystem  = (cfg(g.S, "send_system_prompt", "true") == "true");
    g.sendReminder= (cfg(g.S, "send_reminder", "true") == "true");
    g.saveLog     = (cfg(g.S, "save_log", "true") == "true");

    g.systemPrompt = read_text_utf8(g.configDir + L"\\character_system.txt");
    g.reminder     = read_text_utf8(g.configDir + L"\\character_reminder.txt");

    g.history.clear();
    if (g.sendSystem && !g.systemPrompt.empty())
        g.history.push_back({ "system", g.systemPrompt });
    g.baseCount = g.history.size();
}

// =====================================================================
//  ウィンドウの処理
// =====================================================================
static LRESULT CALLBACK MascotProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_LBUTTONDOWN: {
        SetCapture(hwnd);
        g.dragging = false;
        GetCursorPos(&g.dragStart);
        RECT wr; GetWindowRect(hwnd, &wr);
        g.winStart = { wr.left, wr.top };
        return 0;
    }
    case WM_MOUSEMOVE: {
        if (GetCapture() != hwnd) return 0;
        POINT p; GetCursorPos(&p);
        int dx = p.x - g.dragStart.x, dy = p.y - g.dragStart.y;
        if (!g.dragging && (abs(dx) > 4 || abs(dy) > 4)) g.dragging = true;
        if (g.dragging) {
            SetWindowPos(hwnd, HWND_TOPMOST, g.winStart.x + dx, g.winStart.y + dy,
                         0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
            layout_windows(true);
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        if (GetCapture() == hwnd) ReleaseCapture();
        if (!g.dragging) {
            BOOL vis = IsWindowVisible(g.hPanel);
            ShowWindow(g.hPanel, vis ? SW_HIDE : SW_SHOWNOACTIVATE);
            if (!vis) { SetForegroundWindow(g.hPanel); SetFocus(g.hEdit); }
        } else {
            save_mascot_pos();   // 動かした位置を覚えておく
        }
        g.dragging = false;
        return 0;
    }
    case WM_RBUTTONUP:
        show_tray_menu(g.hPanel);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static LRESULT CALLBACK PanelProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_TRAYICON:
        if (lp == WM_LBUTTONUP)      { show_all(!g.visible); }
        else if (lp == WM_RBUTTONUP) { show_tray_menu(hwnd); }
        return 0;

    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDM_TOGGLE:  show_all(!g.visible); return 0;
        case IDM_RESET:
            g.history.resize(g.baseCount);
            set_panel_text("会話の記憶をリセットしたよ。（ムスッ）");
            set_sprite("PANEL_1_NORMAL_SMILE.png");
            return 0;
        case IDM_POSRESET:
            clear_mascot_pos();
            layout_windows(false);
            show_all(true);
            return 0;

        case IDM_RELOAD:
            load_all_settings();
            set_panel_text("設定を読み直したよ。");
            return 0;
        case IDM_CONSOLE: {
            std::wstring exe = g.base + L"\\bin\\LocalLLMPartner.exe";
            ShellExecuteW(NULL, L"open", exe.c_str(), NULL, g.base.c_str(), SW_SHOWNORMAL);
            return 0;
        }
        case IDM_CONFIG:
            ShellExecuteW(NULL, L"open", g.configDir.c_str(), NULL, NULL, SW_SHOWNORMAL);
            return 0;
        case IDM_EXIT:
            DestroyWindow(hwnd);
            return 0;
        }
        return 0;

    case WM_AI_REPLY: {
        std::string* s = (std::string*)lp;
        on_reply(*s, g_lastUserText);
        delete s;
        g.busy = false;
        EnableWindow(g.hEdit, TRUE);
        SetFocus(g.hEdit);
        return 0;
    }
    case WM_AI_ERROR: {
        std::string* s = (std::string*)lp;
        set_panel_text("[つながらない] " + *s + "\nOllamaが起動しているか確認して。");
        delete s;
        if (!g.history.empty()) g.history.pop_back();
        g.busy = false;
        EnableWindow(g.hEdit, TRUE);
        SetFocus(g.hEdit);
        return 0;
    }

    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLOREDIT: {
        HDC dc = (HDC)wp;
        SetTextColor(dc, RGB(240, 240, 245));
        SetBkColor(dc, RGB(28, 30, 38));
        return (LRESULT)g.hBrushBg;
    }

    case WM_CLOSE:
        ShowWindow(hwnd, SW_HIDE);
        g.visible = false;
        return 0;

    case WM_DESTROY:
        Shell_NotifyIconW(NIM_DELETE, &g.nid);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// =====================================================================
//  起動処理
// =====================================================================
int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR, int) {
    // 二重起動の防止
    HANDLE mtx = CreateMutexW(NULL, TRUE, L"Mascot_SingleInstance");
    if (mtx && GetLastError() == ERROR_ALREADY_EXISTS) {
        MessageBoxW(NULL, L"キャラクターはもう起動してるよ。タスクトレイを見て。",
                    L"キャラクター", MB_OK | MB_ICONINFORMATION);
        return 0;
    }

    SetProcessDPIAware();
    g.hInst = hInst;

    GdiplusStartupInput gsi;
    GdiplusStartup(&g.gdiplusToken, &gsi, NULL);

    g.base       = find_base_dir();
    g.assetsDir  = g.base + L"\\assets";
    g.configDir  = g.base + L"\\config";
    g.runtimeDir = g.base + L"\\runtime";
    g.logsDir    = g.base + L"\\logs";
    CreateDirectoryW(g.runtimeDir.c_str(), NULL);
    CreateDirectoryW(g.logsDir.c_str(), NULL);

    load_all_settings();

    // ---- キャラの表示サイズを決める ----
    RECT work; SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    int pct = std::stoi(cfg(g.S, "mascot_height_pct", "55"));
    pct = std::max(20, std::min(95, pct));
    g.mascotH = (work.bottom - work.top) * pct / 100;
    g.mascotW = g.mascotH * 842 / 1264;      // 元の絵の比率を保つ

    // ---- ウィンドウクラスの登録 ----
    HICON hIcon = (HICON)LoadImageW(NULL, (g.assetsDir + L"\\character.ico").c_str(),
                                    IMAGE_ICON, 0, 0, LR_LOADFROMFILE | LR_DEFAULTSIZE);
    if (!hIcon) hIcon = LoadIcon(NULL, IDI_APPLICATION);

    WNDCLASSEXW wcM = { sizeof(wcM) };
    wcM.lpfnWndProc   = MascotProc;
    wcM.hInstance     = hInst;
    wcM.hCursor       = LoadCursor(NULL, IDC_ARROW);
    wcM.lpszClassName = L"MascotWnd";
    wcM.hIcon         = hIcon;
    RegisterClassExW(&wcM);

    WNDCLASSEXW wcP = { sizeof(wcP) };
    wcP.lpfnWndProc   = PanelProc;
    wcP.hInstance     = hInst;
    wcP.hCursor       = LoadCursor(NULL, IDC_ARROW);
    wcP.lpszClassName = L"CharacterPanelWnd";
    wcP.hIcon         = hIcon;
    wcP.hbrBackground = CreateSolidBrush(RGB(28, 30, 38));
    RegisterClassExW(&wcP);

    g.hBrushBg = CreateSolidBrush(RGB(28, 30, 38));

    // ---- キャラのウィンドウ（枠なし・透明）----
    g.hMascot = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE,
        L"MascotWnd", L"Character", WS_POPUP,
        0, 0, g.mascotW, g.mascotH, NULL, NULL, hInst, NULL);

    // ---- セリフ＋入力欄のウィンドウ ----
    g.hPanel = CreateWindowExW(
        WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
        L"CharacterPanelWnd", L"キャラクター", WS_POPUP | WS_BORDER,
        0, 0, 400, 210, NULL, NULL, hInst, NULL);

    g.hFontText = CreateFontW(-16, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Yu Gothic UI");
    g.hFontEdit = CreateFontW(-17, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Yu Gothic UI");

    g.hText = CreateWindowExW(0, L"STATIC", L"やっほー、キミ。話しかけてよ。",
                              WS_CHILD | WS_VISIBLE | SS_LEFT | SS_EDITCONTROL,
                              14, 12, 372, 130, g.hPanel, NULL, hInst, NULL);
    SendMessageW(g.hText, WM_SETFONT, (WPARAM)g.hFontText, TRUE);

    g.hEdit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                              WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                              14, 152, 372, 30, g.hPanel, NULL, hInst, NULL);
    SendMessageW(g.hEdit, WM_SETFONT, (WPARAM)g.hFontEdit, TRUE);
    g_oldEditProc = (WNDPROC)SetWindowLongPtrW(g.hEdit, GWLP_WNDPROC, (LONG_PTR)EditProc);

    // ---- タスクトレイのアイコン ----
    g.nid.cbSize           = sizeof(g.nid);
    g.nid.hWnd             = g.hPanel;
    g.nid.uID              = ID_TRAY;
    g.nid.uFlags           = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g.nid.uCallbackMessage = WM_TRAYICON;
    g.nid.hIcon            = hIcon;
    wcscpy_s(g.nid.szTip, L"キャラクター（クリックで表示／非表示）");
    Shell_NotifyIconW(NIM_ADD, &g.nid);

    layout_windows(false);
    set_sprite("PANEL_1_NORMAL_SMILE.png");
    show_all(true);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        // 注意: ここで IsDialogMessageW を使うと Enter キーが横取りされ、
        //       入力欄で改行しても送信されなくなります。使いません。
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    GdiplusShutdown(g.gdiplusToken);
    if (mtx) CloseHandle(mtx);
    return 0;
}

// [管理番号: CHARACTER-MSC-20260809-015]
