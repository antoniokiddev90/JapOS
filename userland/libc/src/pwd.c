#include <errno.h>
#include <grp.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static char passwd_line[1024];
static struct passwd passwd_entry;
static FILE *passwd_stream;
static int parse_passwd(char *line, struct passwd *entry) {
    char *fields[7];
    int count = 0;
    char *start = line;
    for (char *p = line;; p++) {
        if (*p == ':' || *p == '\n' || *p == 0) {
            int last = *p != ':';
            *p = 0;
            if (count < 7) fields[count++] = start;
            if (last) break;
            start = p + 1;
        }
    }
    if (count < 7) return -1;
    entry->pw_name = fields[0];
    entry->pw_passwd = fields[1];
    entry->pw_uid = (uid_t)strtoul(fields[2], NULL, 10);
    entry->pw_gid = (gid_t)strtoul(fields[3], NULL, 10);
    entry->pw_gecos = fields[4];
    entry->pw_dir = fields[5];
    entry->pw_shell = fields[6];
    return 0;
}
void setpwent(void) {
    if (passwd_stream) rewind(passwd_stream);
    else passwd_stream = fopen("/etc/passwd", "r");
}
void endpwent(void) {
    if (passwd_stream) fclose(passwd_stream);
    passwd_stream = NULL;
}
struct passwd *getpwent(void) {
    if (!passwd_stream) setpwent();
    if (!passwd_stream) return NULL;
    while (fgets(passwd_line, sizeof(passwd_line), passwd_stream)) {
        if (passwd_line[0] == '#' || passwd_line[0] == '\n') continue;
        if (parse_passwd(passwd_line, &passwd_entry) == 0)
            return &passwd_entry;
    }
    return NULL;
}
struct passwd *getpwnam(const char *name) {
    setpwent();
    struct passwd *entry;
    while ((entry = getpwent()) != NULL) {
        if (strcmp(entry->pw_name, name) == 0) return entry;
    }
    return NULL;
}
struct passwd *getpwuid(uid_t uid) {
    setpwent();
    struct passwd *entry;
    while ((entry = getpwent()) != NULL) {
        if (entry->pw_uid == uid) return entry;
    }
    return NULL;
}
static int copy_passwd(struct passwd *pwd, char *buf, size_t buflen,
                       struct passwd **result) {
    size_t need = strlen(passwd_entry.pw_name) + strlen(passwd_entry.pw_passwd) +
                  strlen(passwd_entry.pw_gecos) + strlen(passwd_entry.pw_dir) +
                  strlen(passwd_entry.pw_shell) + 5;
    if (need > buflen) {
        *result = NULL;
        return ERANGE;
    }
    char *p = buf;
    pwd->pw_name = strcpy(p, passwd_entry.pw_name);
    p += strlen(p) + 1;
    pwd->pw_passwd = strcpy(p, passwd_entry.pw_passwd);
    p += strlen(p) + 1;
    pwd->pw_uid = passwd_entry.pw_uid;
    pwd->pw_gid = passwd_entry.pw_gid;
    pwd->pw_gecos = strcpy(p, passwd_entry.pw_gecos);
    p += strlen(p) + 1;
    pwd->pw_dir = strcpy(p, passwd_entry.pw_dir);
    p += strlen(p) + 1;
    pwd->pw_shell = strcpy(p, passwd_entry.pw_shell);
    *result = pwd;
    return 0;
}
int getpwnam_r(const char *name, struct passwd *pwd, char *buf, size_t buflen,
               struct passwd **result) {
    if (!getpwnam(name)) {
        *result = NULL;
        return 0;
    }
    return copy_passwd(pwd, buf, buflen, result);
}
int getpwuid_r(uid_t uid, struct passwd *pwd, char *buf, size_t buflen,
               struct passwd **result) {
    if (!getpwuid(uid)) {
        *result = NULL;
        return 0;
    }
    return copy_passwd(pwd, buf, buflen, result);
}
static char group_line[1024];
static struct group group_entry;
static char *group_members[64];
static FILE *group_stream;
static int parse_group(char *line, struct group *entry) {
    char *fields[4];
    int count = 0;
    char *start = line;
    for (char *p = line;; p++) {
        if (*p == ':' || *p == '\n' || *p == 0) {
            int last = *p != ':';
            *p = 0;
            if (count < 4) fields[count++] = start;
            if (last) break;
            start = p + 1;
        }
    }
    if (count < 4) return -1;
    entry->gr_name = fields[0];
    entry->gr_passwd = fields[1];
    entry->gr_gid = (gid_t)strtoul(fields[2], NULL, 10);
    int members = 0;
    char *save = NULL;
    char *member = strtok_r(fields[3], ",", &save);
    while (member && members < 63) {
        group_members[members++] = member;
        member = strtok_r(NULL, ",", &save);
    }
    group_members[members] = NULL;
    entry->gr_mem = group_members;
    return 0;
}
void setgrent(void) {
    if (group_stream) rewind(group_stream);
    else group_stream = fopen("/etc/group", "r");
}
void endgrent(void) {
    if (group_stream) fclose(group_stream);
    group_stream = NULL;
}
struct group *getgrent(void) {
    if (!group_stream) setgrent();
    if (!group_stream) return NULL;
    while (fgets(group_line, sizeof(group_line), group_stream)) {
        if (group_line[0] == '#' || group_line[0] == '\n') continue;
        if (parse_group(group_line, &group_entry) == 0) return &group_entry;
    }
    return NULL;
}
struct group *getgrnam(const char *name) {
    setgrent();
    struct group *entry;
    while ((entry = getgrent()) != NULL) {
        if (strcmp(entry->gr_name, name) == 0) return entry;
    }
    return NULL;
}
struct group *getgrgid(gid_t gid) {
    setgrent();
    struct group *entry;
    while ((entry = getgrent()) != NULL) {
        if (entry->gr_gid == gid) return entry;
    }
    return NULL;
}
