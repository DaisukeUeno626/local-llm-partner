#include <iostream>
#include <string>
#include <vector>
#include <windows.h>
#include <wininet.h>
#pragma comment(lib, "wininet.lib")

// ===============================================
//  ローカルAI 会話クライアント（性格設定・会話履歴・感情タグ対応版）
//
//  前回版からの変更点:
//   1. /api/generate -> /api/chat に変更（会話履歴を保持できる）
//   2. system プロンプトに「キャラクター」の性格設定を埋め込み
//   3. 返答末尾の EMOTION:xxx タグを解析し、表情スプライトのファイル名に変換
// ===============================================

struct AI_Model_Context {
    std::string model_name;
};

struct ChatTurn {
    std::string role;    // "system" / "user" / "assistant"
    std::string content;
};

// ---- キャラクターの性格設定（system プロンプト） ----
// ここを書き換えれば別のキャラクターにも流用できます。
const std::string CHARACTER_SYSTEM_PROMPT = R"(
あなたは親しみやすいAIキャラクターです。自然な口調で会話してください。
返答の最後の1行に、感情タグを「EMOTION:タグ名」の形式で1つだけ書いてください。
選べるタグ: normal, sad, laugh, surprised
)";

// ---- JSON文字列エスケープ ----
std::string json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        switch (c) {
            case '\"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char buf[8];
                    snprintf(buf, sizeof(buf), "\\u%04x", (unsigned char)c);
                    out += buf;
                } else {
                    out += c;
                }
        }
    }
    return out;
}

std::string json_unescape(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '\\' && i + 1 < s.size()) {
            char n = s[i + 1];
            switch (n) {
                case '\"': out += '\"'; i++; break;
                case '\\': out += '\\'; i++; break;
                case 'n':  out += '\n'; i++; break;
                case 'r':  out += '\r'; i++; break;
                case 't':  out += '\t'; i++; break;
                default:   out += s[i];      break;
            }
        } else {
            out += s[i];
        }
    }
    return out;
}

// ---- messages配列のJSONを組み立てる ----
std::string build_chat_json(const std::string& model, const std::vector<ChatTurn>& history) {
    std::string json = "{\"model\": \"" + model + "\", \"stream\": false, \"messages\": [";
    for (size_t i = 0; i < history.size(); i++) {
        json += "{\"role\": \"" + history[i].role + "\", \"content\": \""
              + json_escape(history[i].content) + "\"}";
        if (i + 1 < history.size()) json += ",";
    }
    json += "]}";
    return json;
}

// ---- /api/chat の応答から "message":{"content":"..."} を抜き出す簡易パーサ ----
std::string extract_message_content(const std::string& json) {
    const std::string key = "\"content\":\"";
    size_t start = json.find(key);
    if (start == std::string::npos) return "";
    start += key.size();

    std::string raw;
    size_t i = start;
    while (i < json.size()) {
        if (json[i] == '\\' && i + 1 < json.size()) {
            raw += json[i];
            raw += json[i + 1];
            i += 2;
        } else if (json[i] == '\"') {
            break;
        } else {
            raw += json[i];
            i++;
        }
    }
    return json_unescape(raw);
}

// ---- 返答末尾の EMOTION:xxx を取り除き、表情タグを返す ----
// display_text には表情タグを除いたセリフ本文が入る
std::string extract_emotion_tag(std::string& display_text) {
    const std::string key = "EMOTION:";
    size_t pos = display_text.rfind(key);
    if (pos == std::string::npos) return "normal"; // タグが無ければ既定値

    std::string tag = display_text.substr(pos + key.size());
    // 前後の空白・改行を除去
    while (!tag.empty() && (tag.back() == '\n' || tag.back() == '\r' || tag.back() == ' '))
        tag.pop_back();

    display_text = display_text.substr(0, pos);
    while (!display_text.empty() &&
           (display_text.back() == '\n' || display_text.back() == '\r' || display_text.back() == ' '))
        display_text.pop_back();

    return tag;
}

// ---- 感情タグ -> スプライト画像ファイル名 ----
std::string emotion_to_sprite(const std::string& tag) {
    if (tag == "sad")       return "PANEL_2_SLIGHTLY_SAD.png";
    if (tag == "laugh")     return "PANEL_3_HAPPY_LAUGH.png";
    if (tag == "surprised") return "PANEL_4_SURPRISED.png";
    return "NORMAL_SMILE.png"; // normal やタグ不明時のデフォルト
}

std::string call_ollama_chat(const std::string& model, const std::vector<ChatTurn>& history) {
    HINTERNET hSession = InternetOpenA("LocalAI_App", INTERNET_OPEN_TYPE_DIRECT, NULL, NULL, 0);
    if (!hSession) return "エラー: セッションの初期化に失敗しました。";

    HINTERNET hConnect = InternetConnectA(hSession, "127.0.0.1", 11434, NULL, NULL,
                                          INTERNET_SERVICE_HTTP, 0, 0);
    if (!hConnect) {
        InternetCloseHandle(hSession);
        return "エラー: Ollamaへの接続に失敗しました。Ollamaが起動しているか確認してください。";
    }

    HINTERNET hRequest = HttpOpenRequestA(hConnect, "POST", "/api/chat", NULL, NULL, NULL,
                                          INTERNET_FLAG_RELOAD | INTERNET_FLAG_NO_CACHE_WRITE, 0);
    if (!hRequest) {
        InternetCloseHandle(hConnect);
        InternetCloseHandle(hSession);
        return "エラー: リクエストの作成に失敗しました。";
    }

    std::string json_data = build_chat_json(model, history);
    std::string headers = "Content-Type: application/json\r\n";

    BOOL bSend = HttpSendRequestA(hRequest, headers.c_str(), (DWORD)headers.length(),
                                   (LPVOID)json_data.c_str(), (DWORD)json_data.length());
    if (!bSend) {
        DWORD err = GetLastError();
        InternetCloseHandle(hRequest);
        InternetCloseHandle(hConnect);
        InternetCloseHandle(hSession);
        return "エラー: 送信に失敗しました。(GetLastError=" + std::to_string(err) + ")";
    }

    DWORD statusCode = 0, statusSize = sizeof(statusCode);
    HttpQueryInfoA(hRequest, HTTP_QUERY_FLAG_NUMBER | HTTP_QUERY_STATUS_CODE,
                   &statusCode, &statusSize, NULL);

    std::string response_text;
    char buffer[4096];
    DWORD bytesRead = 0;
    while (InternetReadFile(hRequest, buffer, sizeof(buffer) - 1, &bytesRead) && bytesRead > 0) {
        buffer[bytesRead] = '\0';
        response_text += buffer;
    }

    InternetCloseHandle(hRequest);
    InternetCloseHandle(hConnect);
    InternetCloseHandle(hSession);

    if (statusCode != 200) {
        return "エラー: OllamaがHTTP " + std::to_string(statusCode) + " を返しました。\n生データ: " + response_text;
    }

    std::string reply = extract_message_content(response_text);
    if (reply.empty()) {
        return "エラー: 応答の解析に失敗しました。生データ: " + response_text;
    }
    return reply;
}

int main() {
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);

    AI_Model_Context model_ctx;
    model_ctx.model_name = "gemma2:2b"; // 実際にpull済みのモデル名に合わせる

    std::vector<ChatTurn> history;
    history.push_back({ "system", CHARACTER_SYSTEM_PROMPT });

    // 会話履歴が長くなりすぎるとモデルのコンテキスト上限を超えるため、
    // 直近N往復だけ残す簡易的な上限（system以外で保持する発話数）
    const size_t MAX_TURNS = 20;

    std::cout << "==================================================\n";
    std::cout << "   ローカルAI「キャラクター」チャット\n";
    std::cout << "==================================================\n";
    std::cout << "（終了するには「バイバイ」と入力してください）\n\n";

    std::string input_text;
    while (true) {
        std::cout << "キミ: ";
        if (!std::getline(std::cin, input_text)) break;
        if (input_text == "バイバイ") {
            std::cout << "\nチャットを終了します。\n";
            break;
        }
        if (input_text.empty()) continue;

        history.push_back({ "user", input_text });

        std::string reply = call_ollama_chat(model_ctx.model_name, history);

        std::string display_text = reply;
        std::string emotion = extract_emotion_tag(display_text);
        std::string sprite = emotion_to_sprite(emotion);

        std::cout << "キャラクター [" << emotion << " / " << sprite << "]: "
                  << display_text << std::endl;
        std::cout << "--------------------------------------------------\n";

        // アシスタントの発言も履歴に積む（タグ込みの生の返答を積んでおくと文脈が安定しやすい）
        history.push_back({ "assistant", reply });

        // 履歴が長くなりすぎたら古いものから間引く（systemは常に先頭に残す）
        if (history.size() > MAX_TURNS * 2 + 1) {
            history.erase(history.begin() + 1, history.begin() + 3);
        }
    }

    return 0;
}
