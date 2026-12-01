// Web search for Ola (see web.h). libcurl + mbedTLS, as in Apollo, Nova Vault and Ola Pro.

#include "web.h"

#include <cstdio>
#include <cstring>
#include <strings.h>
#include <curl/curl.h>
#include <orbis/Sysmodule.h>

namespace web {

static const char *UA = "Mozilla/5.0 (PlayStation 4 9.00) Ola/1.0";

static bool net_init()
{
    static int state = -1;
    if (state >= 0) return state == 1;
    state = 0;
    sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_NET);
    if (curl_global_init(CURL_GLOBAL_ALL) != CURLE_OK) return false;
    state = 1;
    return true;
}

static size_t on_data(void *d, size_t s, size_t m, void *u)
{
    std::string *b = (std::string *)u;
    if (b->size() < (3u << 20)) b->append((const char *)d, s * m);   // (pages over 3 MB are cut)
    return s * m;
}

// GET (post empty) or POST; returns the HTTP status, or -1 with why set.
static long http(const std::string &url, const std::string &post, std::string &out, std::string &why)
{
    if (!net_init()) { why = "the network library didn't start"; return -1; }
    CURL *c = curl_easy_init();
    if (!c) { why = "no memory"; return -1; }
    curl_easy_setopt(c, CURLOPT_URL, url.c_str());
    curl_easy_setopt(c, CURLOPT_USERAGENT, UA);
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_MAXREDIRS, 6L);
    curl_easy_setopt(c, CURLOPT_SSL_VERIFYPEER, 0L);   // (no CA bundle on the console; as Apollo does)
    curl_easy_setopt(c, CURLOPT_SSL_VERIFYHOST, 0L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 8L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 15L);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, on_data);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &out);
    if (!post.empty()) curl_easy_setopt(c, CURLOPT_POSTFIELDS, post.c_str());
    CURLcode rc = curl_easy_perform(c);
    long code = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(c);
    if (rc != CURLE_OK) { why = curl_easy_strerror(rc); return -1; }
    return code;
}

static std::string urlenc(const std::string &s)
{
    static const char hex[] = "0123456789ABCDEF";
    std::string o;
    for (unsigned char ch : s) {
        if (isalnum(ch) || strchr("-_.~", ch)) o += (char)ch;
        else if (ch == ' ') o += '+';
        else { o += '%'; o += hex[ch >> 4]; o += hex[ch & 15]; }
    }
    return o;
}

static std::string urldec(const std::string &s)
{
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '%' && i + 2 < s.size()) { o += (char)strtol(s.substr(i + 1, 2).c_str(), nullptr, 16); i += 2; }
        else if (s[i] == '&') break;
        else o += s[i] == '+' ? ' ' : s[i];
    }
    return o;
}

// HTML -> text: tags out (scripts, styles, menus and footers whole), entities decoded, spaces joined,
// block tags become line breaks.
static std::string html_text(const char *s, size_t n, size_t max)
{
    std::string out;
    bool space = true;
    for (size_t i = 0; i < n && out.size() < max; i++) {
        char c = s[i];
        if (c == '<') {
            static const char *skip_tags[][2] = { { "<script", "</script>" }, { "<style", "</style>" }, { "<noscript", "</noscript>" },
                                                  { "<nav", "</nav>" }, { "<footer", "</footer>" }, { "<header", "</header>" },
                                                  { "<svg", "</svg>" }, { "<form", "</form>" } };
            bool skipped = false;
            for (auto &t : skip_tags) {
                size_t l = strlen(t[0]);
                if (i + l < n && !strncasecmp(s + i, t[0], l) && (s[i + l] == '>' || s[i + l] == ' ')) {
                    const char *e = nullptr;
                    for (size_t k = i; k + strlen(t[1]) <= n; k++)
                        if (!strncasecmp(s + k, t[1], strlen(t[1]))) { e = s + k; break; }
                    i = e ? (size_t)(e - s) + strlen(t[1]) - 1 : n;
                    skipped = true;
                    break;
                }
            }
            if (skipped) continue;
            bool block = !strncasecmp(s + i, "<p", 2) || !strncasecmp(s + i, "<br", 3) || !strncasecmp(s + i, "<li", 3) ||
                         !strncasecmp(s + i, "<h", 2) || !strncasecmp(s + i, "<div", 4) || !strncasecmp(s + i, "<tr", 3) ||
                         !strncasecmp(s + i, "</p", 3);
            while (i < n && s[i] != '>') i++;
            if (block && !out.empty() && out.back() != '\n') { while (!out.empty() && out.back() == ' ') out.pop_back(); out += '\n'; space = true; }
            continue;
        }
        if (c == '&') {
            static const char *ents[][2] = { { "&amp;", "&" }, { "&lt;", "<" }, { "&gt;", ">" }, { "&quot;", "\"" },
                                             { "&#39;", "'" }, { "&#x27;", "'" }, { "&nbsp;", " " }, { "&#8217;", "'" } };
            bool hit = false;
            for (auto &e : ents) {
                size_t l = strlen(e[0]);
                if (i + l <= n && !strncmp(s + i, e[0], l)) { out += e[1]; i += l - 1; hit = true; break; }
            }
            if (hit) { space = false; continue; }
        }
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') { if (!space) { out += ' '; space = true; } continue; }
        out += c;
        space = false;
    }
    return out;
}

static int search_ddg(const std::string &q, std::vector<Hit> &hits, std::string &why)
{
    std::string page;
    long code = http("https://lite.duckduckgo.com/lite/", "q=" + urlenc(q), page, why);
    if (code != 200) { if (code > 0) why = "DuckDuckGo answered " + std::to_string(code); return 0; }
    int n = 0;
    size_t p = 0;
    while (n < 5 && (p = page.find("result-link", p)) != std::string::npos) {
        size_t tag = page.rfind('<', p);
        size_t tag_end = page.find('>', p);
        size_t a_end = tag_end == std::string::npos ? std::string::npos : page.find("</a>", tag_end);
        if (tag == std::string::npos || a_end == std::string::npos) break;
        size_t href = page.find("href=", tag);
        p = a_end;
        if (href == std::string::npos || href > tag_end) continue;
        href += 5;
        char quote = page[href] == '"' || page[href] == '\'' ? page[href++] : 0;
        size_t hend = quote ? page.find(quote, href) : tag_end;
        std::string link = page.substr(href, hend - href);
        size_t ud = link.find("uddg=");
        Hit h;
        h.url = ud != std::string::npos ? urldec(link.substr(ud + 5)) : link;
        if (h.url.compare(0, 2, "//") == 0) h.url = "https:" + h.url;
        if (h.url.find("duckduckgo.com") != std::string::npos) continue;   // (ads)
        h.title = html_text(page.data() + tag_end + 1, a_end - tag_end - 1, 200);
        size_t sn = page.find("result-snippet", a_end), next = page.find("result-link", a_end);
        if (sn != std::string::npos && (next == std::string::npos || sn < next)) {
            size_t s0 = page.find('>', sn), s1 = page.find("</td>", sn);
            if (s0 != std::string::npos && s1 != std::string::npos && s1 > s0) h.snippet = html_text(page.data() + s0 + 1, s1 - s0 - 1, 350);
        }
        hits.push_back(h);
        n++;
    }
    if (!n && why.empty()) why = "DuckDuckGo gave no results";
    return n;
}

static int search_wiki(const std::string &q, std::vector<Hit> &hits, std::string &why)
{
    std::string page;
    long code = http("https://en.wikipedia.org/w/rest.php/v1/search/page?q=" + urlenc(q) + "&limit=3", "", page, why);
    if (code != 200) return 0;
    // small reader for {"pages":[{"key":..,"title":..,"excerpt":..},...]}
    auto field = [&](size_t from, size_t to, const char *name) {
        std::string k = std::string("\"") + name + "\":\"";
        size_t a = page.find(k, from);
        if (a == std::string::npos || a > to) return std::string();
        a += k.size();
        std::string v;
        for (size_t i = a; i < page.size() && page[i] != '"'; i++) {
            if (page[i] == '\\' && i + 1 < page.size()) {
                char e = page[++i];
                if (e == 'u' && i + 4 < page.size()) { long cp = strtol(page.substr(i + 1, 4).c_str(), nullptr, 16); i += 4;
                    if (cp < 0x80) v += (char)cp; else if (cp < 0x800) { v += (char)(0xC0 | (cp >> 6)); v += (char)(0x80 | (cp & 63)); }
                    else { v += (char)(0xE0 | (cp >> 12)); v += (char)(0x80 | ((cp >> 6) & 63)); v += (char)(0x80 | (cp & 63)); } }
                else v += e == 'n' ? ' ' : e;
            } else v += page[i];
        }
        return v;
    };
    int n = 0;
    size_t p = page.find("\"pages\"");
    while (p != std::string::npos && n < 3) {
        size_t a = page.find("{\"id\"", p);
        if (a == std::string::npos) break;
        size_t b = page.find("{\"id\"", a + 4);
        if (b == std::string::npos) b = page.size();
        Hit h;
        h.title = field(a, b, "title");
        std::string key = field(a, b, "key");
        std::string ex = field(a, b, "excerpt");
        h.snippet = html_text(ex.data(), ex.size(), 350);
        h.url = "https://en.wikipedia.org/wiki/" + key;
        if (!h.title.empty()) { hits.push_back(h); n++; }
        p = b;
    }
    return n;
}

bool search(const std::string &query, std::vector<Hit> &hits, std::string &why)
{
    hits.clear();
    why.clear();
    int n = search_ddg(query, hits, why);
    if (n < 2) {
        std::string why2;
        n += search_wiki(query, hits, why2);
        if (!n && !why2.empty()) why = why2;
    }
    return n > 0;
}

bool page_text(const std::string &url, std::string &text, size_t max_chars)
{
    std::string page, why;
    if (http(url, "", page, why) != 200 || page.empty()) return false;
    size_t body = page.find("<body");
    text = html_text(page.data() + (body == std::string::npos ? 0 : body), page.size() - (body == std::string::npos ? 0 : body), max_chars);
    return !text.empty();
}

std::string site_of(const std::string &url)
{
    size_t a = url.find("://");
    a = a == std::string::npos ? 0 : a + 3;
    size_t b = url.find('/', a);
    std::string s = url.substr(a, b == std::string::npos ? std::string::npos : b - a);
    if (s.compare(0, 4, "www.") == 0) s = s.substr(4);
    return s;
}

}  // namespace web
