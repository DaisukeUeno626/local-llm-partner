// =====================================================================
//  ローカルAI「キャラクター」チャット ─ コンソール版
//
//  会話の処理そのものは character_core.h にまとめてあります。
//  ここは「黒い画面でやり取りする」部分だけです。
//
//  ビルド（Developer Command Prompt for VS から）:
//    BUILD.bat を実行してください
// =====================================================================
#include "character_core.h"

// =====================================================================
//  main
// =====================================================================
int main() {
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleTitleW(L"キャラクター チャット");

    const std::wstring base = find_base_dir();
    const std::wstring cfg_dir     = base + L"\\config";
    const std::wstring assets_dir  = base + L"\\assets";
    const std::wstring runtime_dir = base + L"\\runtime";
    const std::wstring logs_dir    = base + L"\\logs";
    CreateDirectoryW(runtime_dir.c_str(), NULL);
    CreateDirectoryW(logs_dir.c_str(), NULL);

    // --- 設定の読み込み ---
    auto S = load_settings(cfg_dir + L"\\settings.ini");
    const std::string model        = cfg(S, "model", "gemma2:2b");
    const std::string host         = cfg(S, "host", "127.0.0.1");
    const int         port         = std::stoi(cfg(S, "port", "11434"));
    const std::string keep_alive   = cfg(S, "keep_alive", "30m");
    const std::string temperature  = cfg(S, "temperature", "0.8");
    const std::string num_ctx      = cfg(S, "num_ctx", "4096");
    const std::string num_predict  = cfg(S, "num_predict", "300");
    const DWORD       timeout_ms   = (DWORD)std::stoul(cfg(S, "timeout_ms", "180000"));
    const size_t      max_turns    = (size_t)std::stoul(cfg(S, "max_turns", "12"));
    const bool        send_system  = (cfg(S, "send_system_prompt", "true") == "true");
    const bool        send_reminder= (cfg(S, "send_reminder", "true") == "true");
    const bool        save_log     = (cfg(S, "save_log", "true") == "true");

    Endpoint ep{ host, port };

    // --- 性格設定・リマインダーの読み込み ---
    std::string system_prompt = read_text_utf8(cfg_dir + L"\\character_system.txt");
    std::string reminder      = read_text_utf8(cfg_dir + L"\\character_reminder.txt");

    if (send_system && system_prompt.empty()) {
        say("[警告] config\\character_system.txt が読めませんでした。性格設定なしで動きます。\n");
    }

    // --- 起動チェック：Ollamaが動いているか ---
    say("==================================================\n");
    say("   ローカルAI「キャラクター」チャット\n");
    say("==================================================\n");
    say("[確認] Ollamaに接続しています...\n");
    {
        HttpResult r = http_post_json(ep, "/api/tags", "", 10000);
        if (!r.error.empty() || r.status != 200) {
            say("[失敗] Ollamaに接続できませんでした。\n");
            say("       1) Ollamaを起動する（コマンド: ollama serve）\n");
            say("       2) ブラウザで http://127.0.0.1:11434 を開いて動作確認\n");
            say("       詳細: " + (r.error.empty() ? ("HTTP " + std::to_string(r.status)) : r.error) + "\n");
            say("\n何かキーを押すと終了します...\n");
            std::string dummy; read_line(dummy);
            return 1;
        }
        if (r.body.find("\"" + model + "\"") == std::string::npos) {
            say("[注意] モデル \"" + model + "\" が見つからない可能性があります。\n");
            say("       未取得なら次を実行してください: ollama pull " + model + "\n");
        }
    }
    say("[OK] 接続できました。モデル: " + model + "\n");
    say("（終了: バイバイ / 履歴リセット: /reset / ヘルプ: /help）\n\n");

    // --- 素材の存在チェック ---
    const char* need[] = { "PANEL_1_NORMAL_SMILE.png", "PANEL_2_SLIGHTLY_SAD.png",
                           "PANEL_3_HAPPY_LAUGH.png",  "PANEL_4_SURPRISED.png" };
    for (auto n : need) {
        if (!file_exists(assets_dir + L"\\" + to_wide(n)))
            say(std::string("[警告] 画像が見つかりません: assets\\") + n + "\n");
    }

    // --- 会話履歴の初期化 ---
    std::vector<ChatTurn> history;
    if (send_system && !system_prompt.empty())
        history.push_back({ "system", system_prompt });
    const size_t base_count = history.size();

    const std::wstring log_path = logs_dir + L"\\chat_" + to_wide(now_str("%Y%m%d")) + L".txt";

    std::string input;
    for (;;) {
        say("キミ: ");
        if (!read_line(input)) break;
        input = trim(input);
        if (input.empty()) continue;

        if (input == "バイバイ" || input == "/exit" || input == "/quit") {
            say("\nチャットを終了します。\n");
            break;
        }
        if (input == "/help") {
            say("  /reset  … 会話の記憶を消してやり直す\n");
            say("  /state  … 今の設定と履歴の長さを表示\n");
            say("  バイバイ … 終了\n\n");
            continue;
        }
        if (input == "/reset") {
            history.resize(base_count);
            say("[システム] 会話の記憶をリセットしました。\n\n");
            continue;
        }
        if (input == "/state") {
            say("[システム] モデル=" + model + " / 履歴=" + std::to_string(history.size()) +
                "件 / num_ctx=" + num_ctx + " / 上限往復=" + std::to_string(max_turns) + "\n\n");
            continue;
        }

        history.push_back({ "user", input });

        // リマインダーを一時的に足して送る（履歴には残さない＝履歴が膨らまない）
        std::vector<ChatTurn> payload = history;
        if (send_reminder && !reminder.empty()) {
            ChatTurn last = payload.back();
            payload.pop_back();
            payload.push_back({ "system", reminder });
            payload.push_back(last);
        }

        say("[...考え中]\r");
        std::string json = build_chat_json(model, payload, keep_alive, temperature, num_ctx, num_predict);
        HttpResult res = http_post_json(ep, "/api/chat", json, timeout_ms);
        say("                    \r");

        if (!res.error.empty()) {
            say("[エラー] " + res.error + "\n\n");
            history.pop_back();
            continue;
        }
        if (res.status != 200) {
            say("[エラー] OllamaがHTTP " + std::to_string(res.status) + " を返しました。\n");
            say("        応答: " + res.body.substr(0, 500) + "\n\n");
            history.pop_back();
            continue;
        }

        std::string reply = extract_message_content(res.body);
        if (reply.empty()) {
            say("[エラー] 返事の解析に失敗しました。応答: " + res.body.substr(0, 500) + "\n\n");
            history.pop_back();
            continue;
        }

        std::string display_text = reply;
        std::string emotion = extract_emotion_tag(display_text);
        std::string sprite  = emotion_to_sprite(emotion);

        // 表示する絵を外部ファイルに書き出す（絵を出す窓はこれを読むだけでよい）
        write_text_utf8(runtime_dir + L"\\current_sprite.txt", sprite);
        write_text_utf8(runtime_dir + L"\\current_emotion.txt", emotion);
        write_text_utf8(runtime_dir + L"\\current_line.txt", display_text);

        say("キャラクター [" + emotion + "]: " + display_text + "\n");
        say("--------------------------------------------------\n");

        history.push_back({ "assistant", reply });

        if (save_log) {
            append_text_utf8(log_path,
                "[" + now_str("%H:%M:%S") + "] キミ: " + input + "\n" +
                "[" + now_str("%H:%M:%S") + "] キャラクター(" + emotion + "): " + display_text + "\n");
        }

        // 履歴が長くなりすぎたら、古い1往復ぶんを捨てる（性格設定は常に先頭に残す）
        while (history.size() > base_count + max_turns * 2) {
            history.erase(history.begin() + base_count, history.begin() + base_count + 2);
        }
    }

    return 0;
}

// [管理番号: CHARACTER-CPP-20260809-001]
