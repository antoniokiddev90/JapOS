#include <locale.h>
#include <string.h>

static struct lconv current = {
    ".", "", "", "", "", "", "", "", "", "",
    127, 127, 127, 127, 127, 127, 127, 127,
    127, 127, 127, 127, 127, 127
};
char *setlocale(int category, const char *locale) {
    if (category < LC_ALL || category > LC_MESSAGES) return NULL;
    if (!locale) return "C";
    if (locale[0] == 0 || strcmp(locale, "C") == 0 || strcmp(locale, "POSIX") == 0) return "C";
    return NULL;
}
struct lconv *localeconv(void) {
    return &current;
}
