// Runs Ola's web search (ola/source/web.cpp) on a PC with internet, to check the result parsing still matches
// DuckDuckGo's and Wikipedia's pages. Used by the CI; prints what Ola would put in its prompt.
//   g++ -std=c++17 -I tools/host_stub ola/source/web.cpp tools/web_check.cpp -lcurl -o web_check
#include <cstdio>
#include "../ola/source/web.h"

int main(int argc, char **argv)
{
    const char *q = argc > 1 ? argv[1] : "latest GoldHEN version PS4";
    std::vector<web::Hit> hits;
    std::string why;
    bool ok = web::search(q, hits, why);
    printf("search \"%s\": %s, %d results %s\n", q, ok ? "ok" : "FAILED", (int)hits.size(), why.c_str());
    for (auto &h : hits) printf("- %s (%s)\n  %s\n  %s\n", h.title.c_str(), web::site_of(h.url).c_str(), h.url.c_str(), h.snippet.c_str());
    if (!hits.empty()) {
        std::string text;
        bool got = web::page_text(hits[0].url, text, 3000);
        printf("\npage text of %s: %s, %d chars\n%.1500s\n", hits[0].url.c_str(), got ? "ok" : "FAILED", (int)text.size(), text.c_str());
    }
    return ok && hits.size() >= 2 ? 0 : 1;
}
