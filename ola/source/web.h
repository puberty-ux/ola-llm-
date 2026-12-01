// Web search for Ola (the small model over your game): the code searches and reads, the model answers from what
// was found. Same sources as Ola Pro's web_search tool: DuckDuckGo's lite page, then Wikipedia.
#pragma once
#include <string>
#include <vector>

namespace web {
struct Hit { std::string title, url, snippet; };

// Searches; false (and why) when nothing came back, for example when the PS4 is offline or the DNS blocks it.
bool search(const std::string &query, std::vector<Hit> &hits, std::string &why);
// The readable text of a page (tags, scripts and menus removed), up to max_chars.
bool page_text(const std::string &url, std::string &text, size_t max_chars);
// "en.wikipedia.org" from "https://en.wikipedia.org/wiki/..."
std::string site_of(const std::string &url);
}
