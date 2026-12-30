#include <getopt.h>
#include <stdio.h>
#include <string.h>
char *optarg;
int optind = 1;
int opterr = 1;
int optopt;
static int nextchar;
static int getopt_internal(int argc, char *const argv[], const char *optstring,
                           const struct option *longopts, int *longindex,
                           int long_only) {
    optarg = NULL;
    if (optind == 0) {
        optind = 1;
        nextchar = 0;
    }
    int return_nonoptions = optstring[0] == '-';
    if (optstring[0] == '+' || optstring[0] == '-') optstring++;
    if (optind >= argc) return -1;
    char *arg = argv[optind];
    if (nextchar == 0) {
        if (strcmp(arg, "--") == 0) {
            optind++;
            return -1;
        }
        if (arg[0] != '-' || arg[1] == 0) {
            if (return_nonoptions) {
                optarg = arg;
                optind++;
                return 1;
            }
            return -1;
        }
    }
    int is_long = longopts && (arg[1] == '-' ||
                               (long_only && arg[1] != 0 &&
                                !strchr(optstring, arg[1])));
    if (is_long) {
        const char *name = arg + (arg[1] == '-' ? 2 : 1);
        const char *equals = strchr(name, '=');
        size_t name_len = equals ? (size_t)(equals - name) : strlen(name);
        const struct option *found = NULL;
        int found_index = -1;
        int ambiguous = 0;
        for (int i = 0; longopts[i].name; i++) {
            if (strncmp(longopts[i].name, name, name_len) == 0) {
                if (strlen(longopts[i].name) == name_len) {
                    found = &longopts[i];
                    found_index = i;
                    ambiguous = 0;
                    break;
                }
                if (found && (found->has_arg != longopts[i].has_arg ||
                              found->flag != longopts[i].flag ||
                              found->val != longopts[i].val))
                    ambiguous = 1;
                if (!found) {
                    found = &longopts[i];
                    found_index = i;
                }
            }
        }
        optind++;
        if (!found || ambiguous) {
            if (opterr)
                fprintf(stderr, "%s: unrecognized option '%s'\n", argv[0], arg);
            optopt = 0;
            return '?';
        }
        if (longindex) *longindex = found_index;
        if (found->has_arg == required_argument) {
            if (equals) optarg = (char *)equals + 1;
            else if (optind < argc) optarg = argv[optind++];
            else {
                if (opterr)
                    fprintf(stderr, "%s: option '--%s' requires an argument\n",
                            argv[0], found->name);
                optopt = found->val;
                return optstring[0] == ':' ? ':' : '?';
            }
        } else if (found->has_arg == optional_argument) {
            optarg = equals ? (char *)equals + 1 : NULL;
        } else if (equals) {
            if (opterr)
                fprintf(stderr, "%s: option '--%s' doesn't allow an argument\n",
                        argv[0], found->name);
            optopt = found->val;
            return '?';
        }
        if (found->flag) {
            *found->flag = found->val;
            return 0;
        }
        return found->val;
    }
    if (nextchar == 0) nextchar = 1;
    char c = arg[nextchar++];
    const char *spec = strchr(optstring, c);
    if (!spec || c == ':') {
        if (opterr)
            fprintf(stderr, "%s: invalid option -- '%c'\n", argv[0], c);
        optopt = c;
        if (arg[nextchar] == 0) {
            optind++;
            nextchar = 0;
        }
        return '?';
    }
    if (spec[1] == ':') {
        if (spec[2] == ':') {
            optarg = arg[nextchar] ? arg + nextchar : NULL;
        } else if (arg[nextchar]) {
            optarg = arg + nextchar;
        } else if (optind + 1 < argc) {
            optarg = argv[++optind];
        } else {
            if (opterr)
                fprintf(stderr, "%s: option requires an argument -- '%c'\n",
                        argv[0], c);
            optopt = c;
            optind++;
            nextchar = 0;
            return optstring[0] == ':' ? ':' : '?';
        }
        optind++;
        nextchar = 0;
    } else if (arg[nextchar] == 0) {
        optind++;
        nextchar = 0;
    }
    return c;
}
int getopt(int argc, char *const argv[], const char *optstring) {
    return getopt_internal(argc, argv, optstring, NULL, NULL, 0);
}
int getopt_long(int argc, char *const argv[], const char *optstring,
                const struct option *longopts, int *longindex) {
    return getopt_internal(argc, argv, optstring, longopts, longindex, 0);
}
int getopt_long_only(int argc, char *const argv[], const char *optstring,
                     const struct option *longopts, int *longindex) {
    return getopt_internal(argc, argv, optstring, longopts, longindex, 1);
}
