#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

time_t time(time_t *timer) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    if (timer) *timer = ts.tv_sec;
    return ts.tv_sec;
}
static struct tm tm_storage;
static void civil_from_days(long days, int *year, int *month, int *day) {
    days += 719468;
    long era = (days >= 0 ? days : days - 146096) / 146097;
    unsigned doe = (unsigned)(days - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long y = (long)yoe + era * 400;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp = (5 * doy + 2) / 153;
    unsigned d = doy - (153 * mp + 2) / 5 + 1;
    unsigned m = mp + (mp < 10 ? 3 : -9);
    y += m <= 2;
    *year = (int)y;
    *month = (int)m;
    *day = (int)d;
}
int gettimeofday(struct timeval *tv, struct timezone *tz) {
    (void)tz;
    if (!tv) return -1;
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) return -1;
    tv->tv_sec = ts.tv_sec;
    tv->tv_usec = ts.tv_nsec / 1000;
    return 0;
}
struct tm *gmtime_r(const time_t *timer, struct tm *result) {
    if (!timer || !result) return NULL;
    time_t value = *timer;
    long days = (long)(value / 86400);
    long seconds = (long)(value % 86400);
    if (seconds < 0) {
        seconds += 86400;
        days--;
    }
    int year, month, day;
    civil_from_days(days, &year, &month, &day);
    result->tm_year = year - 1900;
    result->tm_mon = month - 1;
    result->tm_mday = day;
    result->tm_hour = (int)(seconds / 3600);
    result->tm_min = (int)((seconds % 3600) / 60);
    result->tm_sec = (int)(seconds % 60);
    result->tm_wday = (int)((days + 4) % 7);
    if (result->tm_wday < 0) result->tm_wday += 7;
    result->tm_yday = 0;
    result->tm_isdst = 0;
    return result;
}
struct tm *gmtime(const time_t *timer) {
    return gmtime_r(timer, &tm_storage);
}
struct tm *localtime_r(const time_t *timer, struct tm *result) {
    return gmtime_r(timer, result);
}
struct tm *localtime(const time_t *timer) {
    return gmtime(timer);
}
static long days_from_civil(int y, int m, int d) {
    y -= m <= 2;
    long era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (long)doe - 719468;
}
time_t mktime(struct tm *tm) {
    long days = days_from_civil(tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday);
    return days * 86400 + tm->tm_hour * 3600 + tm->tm_min * 60 + tm->tm_sec;
}
size_t strftime(char *buf, size_t size, const char *fmt, const struct tm *tm) {
    static const char *weekdays[] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
    static const char *months[] = { "January", "February", "March", "April", "May", "June",
                                    "July", "August", "September", "October", "November", "December" };
    size_t pos = 0;
    while (*fmt && pos + 1 < size) {
        if (*fmt != '%') {
            buf[pos++] = *fmt++;
            continue;
        }
        fmt++;
        char piece[64];
        piece[0] = 0;
        switch (*fmt) {
        case 'Y': snprintf(piece, sizeof(piece), "%04d", tm->tm_year + 1900); break;
        case 'y': snprintf(piece, sizeof(piece), "%02d", (tm->tm_year + 1900) % 100); break;
        case 'm': snprintf(piece, sizeof(piece), "%02d", tm->tm_mon + 1); break;
        case 'd': snprintf(piece, sizeof(piece), "%02d", tm->tm_mday); break;
        case 'e': snprintf(piece, sizeof(piece), "%2d", tm->tm_mday); break;
        case 'H': snprintf(piece, sizeof(piece), "%02d", tm->tm_hour); break;
        case 'M': snprintf(piece, sizeof(piece), "%02d", tm->tm_min); break;
        case 'S': snprintf(piece, sizeof(piece), "%02d", tm->tm_sec); break;
        case 'A': snprintf(piece, sizeof(piece), "%s", weekdays[tm->tm_wday]); break;
        case 'a': snprintf(piece, sizeof(piece), "%.3s", weekdays[tm->tm_wday]); break;
        case 'B': snprintf(piece, sizeof(piece), "%s", months[tm->tm_mon]); break;
        case 'b': snprintf(piece, sizeof(piece), "%.3s", months[tm->tm_mon]); break;
        case 'F': snprintf(piece, sizeof(piece), "%04d-%02d-%02d", tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday); break;
        case 'T': snprintf(piece, sizeof(piece), "%02d:%02d:%02d", tm->tm_hour, tm->tm_min, tm->tm_sec); break;
        case '%': strcpy(piece, "%"); break;
        default:
            piece[0] = '%';
            piece[1] = *fmt;
            piece[2] = 0;
            break;
        }
        if (*fmt) fmt++;
        size_t len = strlen(piece);
        if (pos + len >= size) len = size - pos - 1;
        memcpy(buf + pos, piece, len);
        pos += len;
    }
    if (size) buf[pos] = 0;
    return pos;
}
char *asctime_r(const struct tm *tm, char *buf) {
    strftime(buf, 26, "%a %b %e %T %Y\n", tm);
    return buf;
}
char *asctime(const struct tm *tm) {
    static char buffer[64];
    return asctime_r(tm, buffer);
}
char *ctime_r(const time_t *timer, char *buf) {
    struct tm tm;
    localtime_r(timer, &tm);
    return asctime_r(&tm, buf);
}
char *ctime(const time_t *timer) {
    static char buffer[64];
    return ctime_r(timer, buffer);
}

clock_t clock(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return (clock_t)-1;
    return (clock_t)(ts.tv_sec * 1000000 + ts.tv_nsec / 1000);
}
double difftime(time_t end, time_t start) {
    return (double)(end - start);
}
