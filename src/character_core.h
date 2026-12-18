// =====================================================================
//  character_core.h  ─ 会話まわりの共通部品
//   コンソール版(character_chat.cpp)とマスコット版(character_mascot.cpp)の
//   両方から読み込まれます。ここを直せば両方に反映されます。
//
//  管理番号: CHARACTER-HDR-20260809-014
// =====================================================================
#pragma once
#include <windows.h>
#include <wininet.h>
#include <shlwapi.h>
#include <string>
#include <vector>
#include <map>
#include <fstream>
#include <sstream>
#include <iostream>
#include <ctime>
#include <cstdio>

#pragma comment(lib, "wininet.lib")
#pragma comment(lib, "shlwapi.lib")

// ---------------------------------------------------------------------
// 文字コード変換（Windowsの中はUTF-16、Ollamaとの通信はUTF-8）
// ---------------------------------------------------------------------
static std::wstring to_wide(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), NULL, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}
static std::string to_utf8(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), NULL, 0, NULL, NULL);
    std::string s(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, NULL, NULL);
    return s;
}

// 画面に出す（コンソールへは必ずUTF-16で書く＝文字化けしない）
static void say(const std::string& utf8) {
    static HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    std::wstring w = to_wide(utf8);
    DWORD written = 0;
    if (!WriteConsoleW(h, w.c_str(), (DWORD)w.size(), &written, NULL)) {
        fwrite(utf8.data(), 1, utf8.size(), stdout);  // ファイルへのリダイレクト時
        fflush(stdout);
    }
}

// キーボードから1行読む（日本語入力対応）
static bool read_line(std::string& out_utf8) {
    HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode = 0;
    if (GetConsoleMode(h, &mode)) {
        std::wstring buf;
        wchar_t tmp[2048];
        for (;;) {
            DWORD read = 0;
            if (!ReadConsoleW(h, tmp, 2047, &read, NULL) || read == 0) return false;
            buf.append(tmp, read);
            if (!buf.empty() && buf.back() == L'\n') break;
        }
        while (!buf.empty() && (buf.back() == L'\n' || buf.back() == L'\r')) buf.pop_back();
        out_utf8 = to_utf8(buf);
        return true;
    }
    return (bool)std::getline(std::cin, out_utf8);
}

// ---------------------------------------------------------------------
// フォルダ・ファイルの場所を探す
//  exe が bin\ や x64\Release\ の中にあっても、assets フォルダを持つ
//  親フォルダまで自動でさかのぼって「基準フォルダ」を見つけます。
// ---------------------------------------------------------------------
static std::wstring find_base_dir() {
    wchar_t path[MAX_PATH] = {0};
    GetModuleFileNameW(NULL, path, MAX_PATH);
    std::wstring dir(path);
    size_t p = dir.find_last_of(L"\\/");
    dir = (p == std::wstring::npos) ? L"." : dir.substr(0, p);

    for (int i = 0; i < 5; i++) {
        std::wstring probe = dir + L"\\assets";
        DWORD a = GetFileAttributesW(probe.c_str());
        if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) return dir;
        size_t q = dir.find_last_of(L"\\/");
        if (q == std::wstring::npos) break;
        dir = dir.substr(0, q);
    }
    return L".";
}

static bool file_exists(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return (a != INVALID_FILE_ATTRIBUTES) && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static std::string read_text_utf8(const std::wstring& path) {
    std::ifstream f(path.c_str(), std::ios::binary);
    if (!f) return "";
    std::stringstream ss; ss << f.rdbuf();
    std::string s = ss.str();
    if (s.size() >= 3 && (unsigned char)s[0] == 0xEF && (unsigned char)s[1] == 0xBB && (unsigned char)s[2] == 0xBF)
        s = s.substr(3);   // BOMを取り除く
    return s;
}

static void write_text_utf8(const std::wstring& path, const std::string& body) {
    std::ofstream f(path.c_str(), std::ios::binary | std::ios::trunc);
    if (f) f.write(body.data(), (std::streamsize)body.size());
}

static void append_text_utf8(const std::wstring& path, const std::string& body) {
    std::ofstream f(path.c_str(), std::ios::binary | std::ios::app);
    if (f) f.write(body.data(), (std::streamsize)body.size());
}

static std::string trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

// ---------------------------------------------------------------------
// settings.ini（key=value 形式）の読み込み
// ---------------------------------------------------------------------
static std::map<std::string, std::string> load_settings(const std::wstring& path) {
    std::map<std::string, std::string> m;
    std::istringstream in(read_text_utf8(path));
    std::string line;
    while (std::getline(in, line)) {
        line = trim(line);
        if (line.empty() || line[0] == '#' || line[0] == ';' || line[0] == '[') continue;
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        m[trim(line.substr(0, eq))] = trim(line.substr(eq + 1));
    }
    return m;
}
static std::string cfg(std::map<std::string, std::string>& m, const std::string& k, const std::string& def) {
    auto it = m.find(k);
    return (it == m.end() || it->second.empty()) ? def : it->second;
}

// ---------------------------------------------------------------------
// JSON まわり（必要最小限の自作処理）
// ---------------------------------------------------------------------
struct ChatTurn { std::string role, content; };

static std::string json_escape(const std::string& s) {
    std::string out; out.reserve(s.size() + 16);
    for (unsigned char c : s) {
        switch (c) {
            case '\"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (c < 0x20) { char b[8]; snprintf(b, sizeof(b), "\\u%04x", c); out += b; }
                else out += (char)c;
        }
    }
    return out;
}

static std::string json_unescape(const std::string& s) {
    std::string out; out.reserve(s.size());
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] != '\\' || i + 1 >= s.size()) { out += s[i]; continue; }
        char n = s[i + 1];
        if (n == '\"') { out += '\"'; i++; }
        else if (n == '\\') { out += '\\'; i++; }
        else if (n == '/')  { out += '/';  i++; }
        else if (n == 'n')  { out += '\n'; i++; }
        else if (n == 'r')  { out += '\r'; i++; }
        else if (n == 't')  { out += '\t'; i++; }
        else if (n == 'b')  { out += '\b'; i++; }
        else if (n == 'f')  { out += '\f'; i++; }
        else if (n == 'u' && i + 5 < s.size()) {
            // \uXXXX（サロゲートペアにも対応）
            unsigned int cp = std::stoul(s.substr(i + 2, 4), nullptr, 16);
            i += 5;
            if (cp >= 0xD800 && cp <= 0xDBFF && i + 6 < s.size() && s[i + 1] == '\\' && s[i + 2] == 'u') {
                unsigned int lo = std::stoul(s.substr(i + 3, 4), nullptr, 16);
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                i += 6;
            }
            wchar_t w[2]; int wn = 0;
            if (cp < 0x10000) { w[0] = (wchar_t)cp; wn = 1; }
            else { cp -= 0x10000; w[0] = (wchar_t)(0xD800 + (cp >> 10)); w[1] = (wchar_t)(0xDC00 + (cp & 0x3FF)); wn = 2; }
            out += to_utf8(std::wstring(w, wn));
        }
        else out += s[i];
    }
    return out;
}

// {"message":{"role":"assistant","content":"..."}} から content を取り出す
static std::string extract_message_content(const std::string& json) {
    size_t msg = json.find("\"message\"");
    size_t from = (msg == std::string::npos) ? 0 : msg;
    size_t key = json.find("\"content\":", from);
    if (key == std::string::npos) return "";
    size_t q = json.find('\"', key + 10);
    if (q == std::string::npos) return "";
    std::string raw;
    for (size_t i = q + 1; i < json.size(); i++) {
        if (json[i] == '\\' && i + 1 < json.size()) { raw += json[i]; raw += json[i + 1]; i++; }
        else if (json[i] == '\"') break;
        else raw += json[i];
    }
    return json_unescape(raw);
}

// ---------------------------------------------------------------------
// 感情タグ EMOTION:xxx を切り出す（本文からは取り除く）
// ---------------------------------------------------------------------
static std::string extract_emotion_tag(std::string& display_text) {
    size_t pos = display_text.rfind("EMOTION");
    if (pos == std::string::npos) return "normal";

    size_t i = pos + 7;
    // 「:」「：」「 」を読み飛ばす（全角コロンで返してくるモデル対策）
    while (i < display_text.size()) {
        if (display_text.compare(i, 1, ":") == 0 || display_text[i] == ' ') { i++; continue; }
        if (display_text.compare(i, 3, "\xEF\xBC\x9A") == 0) { i += 3; continue; }  // 全角コロン
        break;
    }
    std::string tag;
    while (i < display_text.size()) {
        char c = display_text[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) { tag += (char)tolower((unsigned char)c); i++; }
        else break;
    }
    display_text = trim(display_text.substr(0, pos));
    // 直前に残りがちな記号を掃除
    while (!display_text.empty() && (display_text.back() == '*' || display_text.back() == '-' || display_text.back() == '`'))
        display_text.pop_back();
    size_t head = 0;
    while (head < display_text.size() &&
           (display_text[head] == '*' || display_text[head] == '`')) head++;
    display_text = trim(display_text.substr(head));

    if (tag.empty()) return "normal";
    return tag;
}

static std::string emotion_to_sprite(const std::string& tag) {
    if (tag == "sad")       return "PANEL_2_SLIGHTLY_SAD.png";
    if (tag == "laugh")     return "PANEL_3_HAPPY_LAUGH.png";
    if (tag == "surprised") return "PANEL_4_SURPRISED.png";
    return "PANEL_1_NORMAL_SMILE.png";   // normal・不明時
}

// ---------------------------------------------------------------------
// Ollama との通信
// ---------------------------------------------------------------------
struct Endpoint { std::string host; int port; };

struct HttpResult { long status; std::string body; std::string error; };

static HttpResult http_post_json(const Endpoint& ep, const std::string& path,
                                 const std::string& json_body, DWORD timeout_ms) {
    HttpResult r{0, "", ""};
    HINTERNET hSession = InternetOpenA("LocalLLMPartner", INTERNET_OPEN_TYPE_DIRECT, NULL, NULL, 0);
    if (!hSession) { r.error = "通信の初期化に失敗しました。"; return r; }

    // ここが重要：モデル読み込みで時間がかかるため、待ち時間を長めに設定
    InternetSetOptionA(hSession, INTERNET_OPTION_CONNECT_TIMEOUT, (LPVOID)&timeout_ms, sizeof(timeout_ms));
    InternetSetOptionA(hSession, INTERNET_OPTION_SEND_TIMEOUT,    (LPVOID)&timeout_ms, sizeof(timeout_ms));
    InternetSetOptionA(hSession, INTERNET_OPTION_RECEIVE_TIMEOUT, (LPVOID)&timeout_ms, sizeof(timeout_ms));

    HINTERNET hConnect = InternetConnectA(hSession, ep.host.c_str(), (INTERNET_PORT)ep.port,
                                          NULL, NULL, INTERNET_SERVICE_HTTP, 0, 0);
    if (!hConnect) {
        InternetCloseHandle(hSession);
        r.error = "Ollamaに接続できません。Ollamaが起動しているか確認してください。";
        return r;
    }

    const char* verb = json_body.empty() ? "GET" : "POST";
    HINTERNET hReq = HttpOpenRequestA(hConnect, verb, path.c_str(), NULL, NULL, NULL,
                                      INTERNET_FLAG_RELOAD | INTERNET_FLAG_NO_CACHE_WRITE, 0);
    if (!hReq) {
        InternetCloseHandle(hConnect); InternetCloseHandle(hSession);
        r.error = "リクエストの作成に失敗しました。";
        return r;
    }
    InternetSetOptionA(hReq, INTERNET_OPTION_RECEIVE_TIMEOUT, (LPVOID)&timeout_ms, sizeof(timeout_ms));

    std::string headers = "Content-Type: application/json\r\n";
    BOOL ok = HttpSendRequestA(hReq, headers.c_str(), (DWORD)headers.size(),
                               json_body.empty() ? NULL : (LPVOID)json_body.c_str(),
                               (DWORD)json_body.size());
    if (!ok) {
        DWORD e = GetLastError();
        InternetCloseHandle(hReq); InternetCloseHandle(hConnect); InternetCloseHandle(hSession);
        r.error = "送信に失敗しました。(エラーコード " + std::to_string(e) + ")";
        return r;
    }

    DWORD code = 0, sz = sizeof(code);
    HttpQueryInfoA(hReq, HTTP_QUERY_FLAG_NUMBER | HTTP_QUERY_STATUS_CODE, &code, &sz, NULL);
    r.status = (long)code;

    char buf[8192]; DWORD n = 0;
    while (InternetReadFile(hReq, buf, sizeof(buf) - 1, &n) && n > 0) {
        buf[n] = '\0';
        r.body.append(buf, n);
    }

    InternetCloseHandle(hReq); InternetCloseHandle(hConnect); InternetCloseHandle(hSession);
    return r;
}

static std::string build_chat_json(const std::string& model,
                                   const std::vector<ChatTurn>& history,
                                   const std::string& keep_alive,
                                   const std::string& temperature,
                                   const std::string& num_ctx,
                                   const std::string& num_predict) {
    std::string j = "{\"model\":\"" + json_escape(model) + "\",\"stream\":false,";
    j += "\"keep_alive\":\"" + json_escape(keep_alive) + "\",";
    j += "\"options\":{\"temperature\":" + temperature +
         ",\"num_ctx\":" + num_ctx +
         ",\"num_predict\":" + num_predict + "},";
    j += "\"messages\":[";
    for (size_t i = 0; i < history.size(); i++) {
        j += "{\"role\":\"" + history[i].role + "\",\"content\":\"" + json_escape(history[i].content) + "\"}";
        if (i + 1 < history.size()) j += ",";
    }
    j += "]}";
    return j;
}

// ---------------------------------------------------------------------
// 日付文字列（ログのファイル名・タイムスタンプ用）
// ---------------------------------------------------------------------
static std::string now_str(const char* fmt) {
    time_t t = time(NULL);
    struct tm lt;
    localtime_s(&lt, &t);
    char b[64];
    strftime(b, sizeof(b), fmt, &lt);
    return b;
}

