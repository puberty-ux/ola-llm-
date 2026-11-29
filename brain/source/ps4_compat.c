/* Functions llama.cpp/ggml/libc++ need that misbehave or are missing on the PS4.
 * The two fixes below come from PS4LM (github.com/celaya-solutions/PS4LM, GPL-3.0), which found
 * them while running llama.cpp on a real PS4. A definition in the program wins over Sony's. */
#include <stddef.h>
#include <string.h>
#include <errno.h>
#include <wchar.h>
#include <locale.h>

/* Sony's mbtowc raises PRX_RUNTIME_ERROR, and libc++'s iostream setup calls it before main.
 * mbrtowc works, so this replaces it. */
int mbtowc(wchar_t *__restrict pwc, const char *__restrict s, size_t n)
{
    static mbstate_t state;
    if (s == NULL) {
        memset(&state, 0, sizeof state);
        return 0;
    }
    size_t r = mbrtowc(pwc, s, n, &state);
    if (r == (size_t)-1 || r == (size_t)-2) {
        memset(&state, 0, sizeof state);
        errno = EILSEQ;
        return -1;
    }
    return (int)r;
}

/* Sony's localeconv can return an empty decimal point, which breaks number parsing
 * (llama.cpp reads numbers from the model file's metadata and the chat template).
 * This is the plain "C" locale. */
struct lconv *localeconv(void)
{
    static char dot[] = ".", empty[] = "";
    static struct lconv c;
    static int init = 0;
    if (!init) {
        memset(&c, 0, sizeof c);
        c.decimal_point = dot;
        c.thousands_sep = empty;
        c.grouping = empty;
        c.int_curr_symbol = empty;
        c.currency_symbol = empty;
        c.mon_decimal_point = empty;
        c.mon_thousands_sep = empty;
        c.mon_grouping = empty;
        c.positive_sign = empty;
        c.negative_sign = empty;
        init = 1;
    }
    return &c;
}
