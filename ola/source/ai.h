// Ola AI worker: runs llama.cpp (+ mtmd for screenshots) on a background thread so the UI
// stays smooth. The UI submits one request at a time and polls for streamed text.
#pragma once
#include <string>
#include <vector>
#include <cstdint>

enum class Mode { Game, Chat };

struct Turn { bool user; std::string text; };

struct Request {
    Mode mode = Mode::Chat;
    std::vector<Turn> history;     // earlier messages in this tab (oldest first)
    std::string question;
    std::string image_path;        // screenshot to look at, or empty
    std::string title_id;          // game the screenshot came from (folder name), or empty
    bool web = false;              // search the internet first and answer from the results
};

struct Screenshot { std::string path, title_id; int64_t mtime = 0; };

// Newest Share screenshot (or /data/ola/test.jpg). Empty path if none.
Screenshot find_newest_screenshot();
// Friendly name for a few known title IDs, else "".
std::string game_name(const std::string &title_id);

class Ai {
public:
    void start();                          // loads the models on a background thread
    bool ready();                          // models loaded
    bool has_vision();
    std::string status();                  // e.g. "Loading AI…", "Ready · Qwen3.5 0.8B", or an error
    bool busy();
    bool submit(const Request &r);         // false if busy or not ready
    void cancel();
    // New text since the last call; done = the answer is finished.
    std::string take(bool &done);
    // Thumbnail of the screenshot in the current request (RGB), once decoded.
    bool thumbnail(std::vector<uint8_t> &rgb, int &w, int &h);
};

extern Ai g_ai;
