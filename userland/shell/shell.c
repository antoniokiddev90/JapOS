#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int last_status;
static char *positional[16];
static int positional_count;
struct job {
    pid_t pid;
    char command[128];
    int done;
    int status;
};
static struct job jobs[32];
static int job_count;

static char *xstrdup(const char *s) {
    char *copy = strdup(s);
    if (!copy) _exit(1);
    return copy;
}
static void reap_jobs(int verbose) {
    int status;
    pid_t pid;
    while ((pid = waitpid(-1, &status, WNOHANG)) > 0) {
        for (int i = 0; i < job_count; i++) {
            if (jobs[i].pid == pid && !jobs[i].done) {
                jobs[i].done = 1;
                jobs[i].status = status;
                if (verbose) printf("[%d] done %s\n", pid, jobs[i].command);
            }
        }
    }
}
static int decode_status(int status) {
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return 1;
}
static void expand_variable(const char **input, char *out, size_t *pos, size_t capacity) {
    const char *p = *input;
    char name[128];
    size_t name_len = 0;
    if (*p == '{') {
        p++;
        while (*p && *p != '}' && name_len < sizeof(name) - 1) name[name_len++] = *p++;
        if (*p == '}') p++;
    } else if (*p == '?' || *p == '$' || (*p >= '0' && *p <= '9')) {
        name[name_len++] = *p++;
    } else {
        while ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
               (*p >= '0' && *p <= '9') || *p == '_') {
            if (name_len < sizeof(name) - 1) name[name_len++] = *p;
            p++;
        }
    }
    name[name_len] = 0;
    *input = p;
    char value_buffer[64];
    const char *value = "";
    if (strcmp(name, "?") == 0) {
        snprintf(value_buffer, sizeof(value_buffer), "%d", last_status);
        value = value_buffer;
    } else if (strcmp(name, "$") == 0) {
        snprintf(value_buffer, sizeof(value_buffer), "%d", getpid());
        value = value_buffer;
    } else if (name_len == 1 && name[0] >= '0' && name[0] <= '9') {
        int index = name[0] - '0';
        if (index < positional_count) value = positional[index];
    } else if (name_len > 0) {
        const char *env = getenv(name);
        if (env) value = env;
    }
    while (*value && *pos + 1 < capacity) out[(*pos)++] = *value++;
}
struct command {
    char **argv;
    int argc;
    char *input_path;
    char *output_path;
    int append;
    char *error_path;
    int error_append;
};
static void free_command(struct command *command) {
    for (int i = 0; i < command->argc; i++) free(command->argv[i]);
    free(command->argv);
    free(command->input_path);
    free(command->output_path);
    free(command->error_path);
    memset(command, 0, sizeof(*command));
}
static int parse_command(const char *text, struct command *command) {
    memset(command, 0, sizeof(*command));
    command->argv = malloc(sizeof(char *) * 128);
    const char *p = text;
    while (*p) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        int redirect = 0;
        int redirect_fd = 1;
        int append = 0;
        if (*p == '<') {
            redirect = 1;
            redirect_fd = 0;
            p++;
        } else if (*p == '>') {
            redirect = 1;
            p++;
            if (*p == '>') { append = 1; p++; }
        } else if (p[0] == '2' && p[1] == '>') {
            redirect = 1;
            redirect_fd = 2;
            p += 2;
            if (*p == '>') { append = 1; p++; }
        }
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        char word[1024];
        size_t pos = 0;
        int quote = 0;
        while (*p) {
            char c = *p;
            if (quote == '\'') {
                if (c == '\'') quote = 0;
                else if (pos + 1 < sizeof(word)) word[pos++] = c;
                p++;
                continue;
            }
            if (quote == '"') {
                if (c == '"') {
                    quote = 0;
                    p++;
                    continue;
                }
                if (c == '$') {
                    p++;
                    expand_variable(&p, word, &pos, sizeof(word));
                    continue;
                }
                if (c == '\\' && (p[1] == '"' || p[1] == '$' || p[1] == '\\')) p++;
                if (pos + 1 < sizeof(word)) word[pos++] = *p;
                p++;
                continue;
            }
            if (c == ' ' || c == '\t' || c == '<' || c == '>') break;
            if (c == '\'' || c == '"') {
                quote = c;
                p++;
                continue;
            }
            if (c == '\\' && p[1]) {
                p++;
                if (pos + 1 < sizeof(word)) word[pos++] = *p;
                p++;
                continue;
            }
            if (c == '$') {
                p++;
                expand_variable(&p, word, &pos, sizeof(word));
                continue;
            }
            if (c == '~' && pos == 0 && (p[1] == '/' || p[1] == 0 || p[1] == ' ')) {
                const char *home = getenv("HOME");
                if (home) {
                    while (*home && pos + 1 < sizeof(word)) word[pos++] = *home++;
                }
                p++;
                continue;
            }
            if (pos + 1 < sizeof(word)) word[pos++] = c;
            p++;
        }
        word[pos] = 0;
        if (redirect) {
            if (redirect_fd == 0) command->input_path = xstrdup(word);
            else if (redirect_fd == 2) {
                command->error_path = xstrdup(word);
                command->error_append = append;
            } else {
                command->output_path = xstrdup(word);
                command->append = append;
            }
        } else if (command->argc < 127) {
            command->argv[command->argc++] = xstrdup(word);
        }
    }
    command->argv[command->argc] = NULL;
    return command->argc;
}
static int split_segments(const char *line, char ***segments_out, char ***operators_out) {
    char **segments = malloc(sizeof(char *) * 64);
    char **operators = malloc(sizeof(char *) * 64);
    int count = 0;
    const char *start = line;
    const char *p = line;
    int quote = 0;
    while (*p) {
        if (quote) {
            if (*p == quote) quote = 0;
            p++;
            continue;
        }
        if (*p == '\'' || *p == '"') {
            quote = *p++;
            continue;
        }
        if (*p == '\\' && p[1]) {
            p += 2;
            continue;
        }
        const char *op = NULL;
        int op_len = 0;
        if (p[0] == '&' && p[1] == '&') { op = "&&"; op_len = 2; }
        else if (p[0] == '|' && p[1] == '|') { op = "||"; op_len = 2; }
        else if (*p == ';') { op = ";"; op_len = 1; }
        else if (*p == '&') { op = "&"; op_len = 1; }
        if (op) {
            segments[count] = strndup(start, (size_t)(p - start));
            operators[count] = xstrdup(op);
            count++;
            p += op_len;
            start = p;
            if (count >= 63) break;
            continue;
        }
        p++;
    }
    segments[count] = xstrdup(start);
    operators[count] = NULL;
    count++;
    *segments_out = segments;
    *operators_out = operators;
    return count;
}
static int split_pipes(const char *line, char ***stages_out) {
    char **stages = malloc(sizeof(char *) * 32);
    int count = 0;
    const char *start = line;
    const char *p = line;
    int quote = 0;
    while (*p) {
        if (quote) {
            if (*p == quote) quote = 0;
            p++;
            continue;
        }
        if (*p == '\'' || *p == '"') {
            quote = *p++;
            continue;
        }
        if (*p == '\\' && p[1]) {
            p += 2;
            continue;
        }
        if (*p == '|' && p[1] != '|') {
            stages[count++] = strndup(start, (size_t)(p - start));
            p++;
            start = p;
            if (count >= 31) break;
            continue;
        }
        p++;
    }
    stages[count++] = xstrdup(start);
    *stages_out = stages;
    return count;
}
static int apply_redirects(struct command *command) {
    if (command->input_path) {
        int fd = open(command->input_path, O_RDONLY);
        if (fd < 0) {
            fprintf(stderr, "japos: %s: %s\n", command->input_path, strerror(errno));
            return -1;
        }
        dup2(fd, 0);
        close(fd);
    }
    if (command->output_path) {
        int flags = O_WRONLY | O_CREAT | (command->append ? O_APPEND : O_TRUNC);
        int fd = open(command->output_path, flags, 0666);
        if (fd < 0) {
            fprintf(stderr, "japos: %s: %s\n", command->output_path, strerror(errno));
            return -1;
        }
        dup2(fd, 1);
        close(fd);
    }
    if (command->error_path) {
        int flags = O_WRONLY | O_CREAT | (command->error_append ? O_APPEND : O_TRUNC);
        int fd = open(command->error_path, flags, 0666);
        if (fd < 0) {
            fprintf(stderr, "japos: %s: %s\n", command->error_path, strerror(errno));
            return -1;
        }
        dup2(fd, 2);
        close(fd);
    }
    return 0;
}
static int is_builtin(const char *name) {
    const char *builtins[] = { "cd", "pwd", "export", "unset", "exit", "echo", "help",
                               "jobs", "fg", "wait", "env", "setenv", "true", "false",
                               "test", "[", "source", ".", "kill", "ui", "language", "/help", NULL };
    for (int i = 0; builtins[i]; i++) {
        if (strcmp(name, builtins[i]) == 0) return 1;
    }
    return 0;
}
static int execute_line(const char *line);
static int run_script_file(const char *path, char **args, int arg_count) {
    FILE *file = fopen(path, "r");
    if (!file) {
        fprintf(stderr, "japos: %s: %s\n", path, strerror(errno));
        return 127;
    }
    char *saved_positional[16];
    int saved_count = positional_count;
    for (int i = 0; i < 16; i++) saved_positional[i] = positional[i];
    positional_count = 0;
    positional[positional_count++] = xstrdup(path);
    for (int i = 0; i < arg_count && positional_count < 16; i++) {
        positional[positional_count++] = xstrdup(args[i]);
    }
    char line[2048];
    int status = 0;
    while (fgets(line, sizeof(line), file)) {
        line[strcspn(line, "\r\n")] = 0;
        char *trimmed = line;
        while (*trimmed == ' ' || *trimmed == '\t') trimmed++;
        if (!*trimmed || *trimmed == '#') continue;
        status = execute_line(trimmed);
    }
    fclose(file);
    for (int i = 0; i < positional_count; i++) free(positional[i]);
    positional_count = saved_count;
    for (int i = 0; i < 16; i++) positional[i] = saved_positional[i];
    return status;
}
static int run_builtin(struct command *command) {
    const char *name = command->argv[0];
    if (strcmp(name, "cd") == 0) {
        const char *target = command->argc > 1 ? command->argv[1] : getenv("HOME");
        if (!target) target = "/";
        if (strcmp(target, "-") == 0) target = getenv("OLDPWD") ? getenv("OLDPWD") : "/";
        char old[512];
        getcwd(old, sizeof(old));
        if (chdir(target) != 0) {
            fprintf(stderr, "cd: %s: %s\n", target, strerror(errno));
            return 1;
        }
        char cwd[512];
        getcwd(cwd, sizeof(cwd));
        setenv("OLDPWD", old, 1);
        setenv("PWD", cwd, 1);
        return 0;
    }
    if (strcmp(name, "pwd") == 0) {
        char cwd[512];
        if (getcwd(cwd, sizeof(cwd))) printf("%s\n", cwd);
        return 0;
    }
    if (strcmp(name, "export") == 0 || strcmp(name, "setenv") == 0) {
        if (command->argc == 1) {
            for (int i = 0; environ && environ[i]; i++) printf("export %s\n", environ[i]);
            return 0;
        }
        for (int i = 1; i < command->argc; i++) {
            char *equals = strchr(command->argv[i], '=');
            if (equals) {
                *equals = 0;
                setenv(command->argv[i], equals + 1, 1);
            } else if (strcmp(name, "setenv") == 0 && i + 1 < command->argc) {
                setenv(command->argv[i], command->argv[i + 1], 1);
                i++;
            }
        }
        return 0;
    }
    if (strcmp(name, "unset") == 0) {
        for (int i = 1; i < command->argc; i++) unsetenv(command->argv[i]);
        return 0;
    }
    if (strcmp(name, "exit") == 0) {
        exit(command->argc > 1 ? atoi(command->argv[1]) : last_status);
    }
    if (strcmp(name, "echo") == 0) {
        int start = 1;
        int newline = 1;
        if (command->argc > 1 && strcmp(command->argv[1], "-n") == 0) {
            newline = 0;
            start = 2;
        }
        for (int i = start; i < command->argc; i++) {
            if (i > start) putchar(' ');
            fputs(command->argv[i], stdout);
        }
        if (newline) putchar('\n');
        fflush(stdout);
        return 0;
    }
    if (strcmp(name, "language") == 0) {
        const char *lang = command->argv[1];
        if (!lang) {
            const char *cur = getenv("LANG");
            printf("Current language: %s\n", (cur && cur[0]) ? cur : "en");
            printf("Usage: language en|pt\n");
            return 0;
        }
        if (strcmp(lang, "en") == 0 || strcmp(lang, "english") == 0) {
            setenv("LANG", "en", 1);
            FILE *f = fopen("/etc/language.conf", "w");
            if (f) { fputs("en\n", f); fclose(f); }
            printf("Language set to English.\n");
            return 0;
        }
        if (strcmp(lang, "pt") == 0 || strcmp(lang, "pt-br") == 0 || strcmp(lang, "portugues") == 0) {
            setenv("LANG", "pt", 1);
            FILE *f = fopen("/etc/language.conf", "w");
            if (f) { fputs("pt\n", f); fclose(f); }
            printf("Idioma alterado para Portugues.\n");
            return 0;
        }
        fprintf(stderr, "language: use en or pt\n");
        return 1;
    }
    if (strcmp(name, "help") == 0 || strcmp(name, "/help") == 0) {
        const char *lang = getenv("LANG");
        int pt = lang && (strcmp(lang, "pt") == 0 || strcmp(lang, "pt-br") == 0);
        if (pt) {
            printf("JapOS shell - comandos\n\n");
            printf("Builtins:\n");
            printf("  cd [dir]        muda de diretorio\n");
            printf("  pwd             mostra diretorio atual\n");
            printf("  echo [texto]    imprime texto\n");
            printf("  export NOME=V   define variavel de ambiente\n");
            printf("  unset NOME      remove variavel de ambiente\n");
            printf("  env             mostra variaveis de ambiente\n");
            printf("  jobs            lista jobs em segundo plano\n");
            printf("  fg [n]          traz job para primeiro plano\n");
            printf("  wait            espera jobs em segundo plano\n");
            printf("  test / [ ]      teste de condicao\n");
            printf("  source ARQ      executa script no shell atual\n");
            printf("  help            mostra esta ajuda\n");
            printf("  language en|pt  muda idioma\n");
            printf("  exit            sai do shell\n\n");
            printf("Arquivos e texto:\n");
            printf("  ls [caminho]    lista arquivos\n");
            printf("  cat ARQ         mostra conteudo do arquivo\n");
            printf("  cp ORIG DST     copia arquivo\n");
            printf("  mv ORIG DST     move/renomeia arquivo\n");
            printf("  rm ARQ          remove arquivo\n");
            printf("  mkdir DIR       cria diretorio\n");
            printf("  rmdir DIR       remove diretorio vazio\n");
            printf("  touch ARQ       cria/atualiza arquivo\n");
            printf("  ln ORIG DST     cria link\n");
            printf("  head/tail ARQ   mostra inicio/fim do arquivo\n");
            printf("  wc ARQ          conta linhas/palavras/bytes\n");
            printf("  grep PAD ARQ    busca texto no arquivo\n");
            printf("  find CAMINHO    encontra arquivos\n");
            printf("  chmod MODO ARQ  muda permissoes\n");
            printf("  chown USER ARQ  muda dono\n\n");
            printf("Sistema:\n");
            printf("  ps              lista processos\n");
            printf("  kill PID        envia sinal ao processo\n");
            printf("  sleep N         espera N segundos\n");
            printf("  uname [-a]      informacoes do sistema\n");
            printf("  whoami          usuario atual\n");
            printf("  id              IDs de usuario/grupo\n");
            printf("  df              uso de disco\n");
            printf("  free            uso de memoria\n");
            printf("  date            mostra data/hora\n");
            printf("  clear           limpa a tela\n");
            printf("  mount/umount    monta/desmonta filesystem\n\n");
            printf("Rede:\n");
            printf("  ifconfig        mostra/configura rede\n");
            printf("  udhcp           cliente DHCP\n");
            printf("  ping HOST       ping ICMP\n");
            printf("  wget URL        baixa HTTP/HTTPS\n");
            printf("  nc HOST PORTA   netcat TCP/UDP/TLS\n");
            printf("  netstat         mostra TCP/UDP/rotas/ARP\n");
            printf("  arp             mostra tabela ARP\n");
            printf("  route           mostra rotas\n");
            printf("  wifi            status/diagnostico Wi-Fi\n");
            printf("  dnsd            servidor DNS simples\n\n");
            printf("Apps e ferramentas:\n");
            printf("  edit ARQ        editor de texto (Ctrl+S salva, Ctrl+Q sai)\n");
            printf("  ui              area de trabalho grafica (Win abre menu)\n");
            printf("  japos-ui        central de controle texto (legado)\n");
            printf("  term/files/notes/image_viewer/tasks   apps graficos\n");
            printf("  snake/pong/tetris/guidemo             jogos e demo GUI\n");
            printf("  adduser         cria conta de usuario (sem root)\n");
            printf("  passwd          altera senha do usuario\n");
            printf("  pkg             gerenciador de pacotes (update/list/install)\n");
            printf("  jap-install     instala o JapOS no disco\n");
            printf("  switch-root     troca para o root instalado\n");
            printf("  cc/chibicc/as/ld   compilador C, assembler e linker\n\n");
            printf("Regra: toda ferramenta deve oferecer /help.\n");
            printf("Sintaxe: cmd | cmd   > arq   >> arq   < arq   cmd &   ;   &&   ||\n");
        } else {
            printf("JapOS shell - commands\n\n");
            printf("Builtins:\n");
            printf("  cd [dir]        change directory\n");
            printf("  pwd             print current directory\n");
            printf("  echo [text]     print text\n");
            printf("  export NAME=V   set environment variable\n");
            printf("  unset NAME      remove environment variable\n");
            printf("  env             show environment variables\n");
            printf("  jobs            list background jobs\n");
            printf("  fg [n]          bring job to foreground\n");
            printf("  wait            wait for background jobs\n");
            printf("  test / [ ]      condition test\n");
            printf("  source FILE     run script in current shell\n");
            printf("  help            show this help\n");
            printf("  language en|pt  change language\n");
            printf("  exit            exit shell\n\n");
            printf("Files & text:\n");
            printf("  ls [path]       list files\n");
            printf("  cat FILE        show file contents\n");
            printf("  cp SRC DST      copy file\n");
            printf("  mv SRC DST      move/rename file\n");
            printf("  rm FILE         remove file\n");
            printf("  mkdir DIR       create directory\n");
            printf("  rmdir DIR       remove empty directory\n");
            printf("  touch FILE      create/update file\n");
            printf("  ln SRC DST      create link\n");
            printf("  head/tail FILE  show start/end of file\n");
            printf("  wc FILE         count lines/words/bytes\n");
            printf("  grep PAT FILE   search text in file\n");
            printf("  find PATH       find files\n");
            printf("  chmod MODE FILE change permissions\n");
            printf("  chown USER FILE change owner\n\n");
            printf("System:\n");
            printf("  ps              list processes\n");
            printf("  kill PID        send signal to process\n");
            printf("  sleep N         wait N seconds\n");
            printf("  uname [-a]      system information\n");
            printf("  whoami          current user name\n");
            printf("  id              user/group IDs\n");
            printf("  df              disk usage\n");
            printf("  free            memory usage\n");
            printf("  date            show date/time\n");
            printf("  clear           clear screen\n");
            printf("  mount/umount    mount/unmount filesystem\n\n");
            printf("Network:\n");
            printf("  ifconfig        show/configure network\n");
            printf("  udhcp           DHCP client\n");
            printf("  ping HOST       ICMP ping\n");
            printf("  wget URL        download HTTP/HTTPS\n");
            printf("  nc HOST PORT    TCP/UDP/TLS netcat\n");
            printf("  dnsd            simple DNS server\n\n");
            printf("Apps & tools:\n");
            printf("  edit FILE       text editor (Ctrl+S save, Ctrl+Q quit)\n");
            printf("  ui              graphical desktop (Win opens menu)\n");
            printf("  japos-ui        legacy text control center\n");
            printf("  term/files/notes/image_viewer/tasks   GUI apps\n");
            printf("  snake/pong/tetris/guidemo             GUI games/demo\n");
            printf("  adduser         create user account (no root needed)\n");
            printf("  passwd          change user password\n");
            printf("  pkg             package manager (update/list/install)\n");
            printf("  jap-install     install JapOS to disk\n");
            printf("  switch-root     switch to installed root\n");
            printf("  cc/chibicc/as/ld   C compiler, assembler, linker\n\n");
            printf("Rule: every tool must provide /help.\n");
            printf("Syntax: cmd | cmd   > file   >> file   < file   cmd &   ;   &&   ||\n");
        }
        return 0;
    }
    if (strcmp(name, "ui") == 0) {
        extern char **environ;
        char *args[32];
        int arg_count = command->argc < 31 ? command->argc : 31;
        args[0] = "/bin/ui";
        for (int i = 1; i < arg_count; i++) args[i] = command->argv[i];
        args[arg_count] = NULL;
        pid_t pid = fork();
        if (pid < 0) {
            fprintf(stderr, "ui: fork failed: %s\n", strerror(errno));
            return 1;
        }
        if (pid == 0) {
            execve("/bin/ui", args, environ);
            _exit(127);
        }
        int status = 0;
        waitpid(pid, &status, 0);
        return decode_status(status);
    }
    if (strcmp(name, "jobs") == 0) {
        reap_jobs(0);
        for (int i = 0; i < job_count; i++) {
            if (!jobs[i].done) printf("[%d] running %s\n", jobs[i].pid, jobs[i].command);
        }
        return 0;
    }
    if (strcmp(name, "fg") == 0) {
        pid_t pid = command->argc > 1 ? atoi(command->argv[1]) : 0;
        if (!pid) {
            for (int i = job_count - 1; i >= 0; i--) {
                if (!jobs[i].done) { pid = jobs[i].pid; break; }
            }
        }
        if (!pid) {
            fprintf(stderr, "fg: no current job\n");
            return 1;
        }
        int fg_pid = pid;
        ioctl(0, TIOCSPGRP, &fg_pid);
        int status;
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
        }
        int shell_pid = getpid();
        ioctl(0, TIOCSPGRP, &shell_pid);
        for (int i = 0; i < job_count; i++) {
            if (jobs[i].pid == pid) jobs[i].done = 1;
        }
        return decode_status(status);
    }
    if (strcmp(name, "wait") == 0) {
        int status = 0;
        pid_t pid;
        while ((pid = waitpid(-1, &status, 0)) > 0) {
            for (int i = 0; i < job_count; i++) {
                if (jobs[i].pid == pid) jobs[i].done = 1;
            }
        }
        return 0;
    }
    if (strcmp(name, "env") == 0) {
        for (int i = 0; environ && environ[i]; i++) printf("%s\n", environ[i]);
        return 0;
    }
    if (strcmp(name, "true") == 0) return 0;
    if (strcmp(name, "false") == 0) return 1;
    if (strcmp(name, "kill") == 0) {
        int sig = 15;
        int index = 1;
        if (command->argc > 2 && command->argv[1][0] == '-') {
            sig = atoi(command->argv[1] + 1);
            index = 2;
        }
        int result = 0;
        for (int i = index; i < command->argc; i++) {
            if (kill(atoi(command->argv[i]), sig) != 0) {
                fprintf(stderr, "kill: %s: %s\n", command->argv[i], strerror(errno));
                result = 1;
            }
        }
        return result;
    }
    if (strcmp(name, "source") == 0 || strcmp(name, ".") == 0) {
        if (command->argc < 2) return 1;
        return run_script_file(command->argv[1], command->argv + 2, command->argc - 2);
    }
    if (strcmp(name, "test") == 0 || strcmp(name, "[") == 0) {
        int argc = command->argc;
        char **argv = command->argv;
        if (strcmp(name, "[") == 0 && argc > 1 && strcmp(argv[argc - 1], "]") == 0) argc--;
        if (argc == 2) return argv[1][0] ? 0 : 1;
        if (argc == 3) {
            struct stat st;
            if (strcmp(argv[1], "-e") == 0) return stat(argv[2], &st) == 0 ? 0 : 1;
            if (strcmp(argv[1], "-f") == 0) return stat(argv[2], &st) == 0 && S_ISREG(st.st_mode) ? 0 : 1;
            if (strcmp(argv[1], "-d") == 0) return stat(argv[2], &st) == 0 && S_ISDIR(st.st_mode) ? 0 : 1;
            if (strcmp(argv[1], "-z") == 0) return argv[2][0] == 0 ? 0 : 1;
            if (strcmp(argv[1], "-n") == 0) return argv[2][0] != 0 ? 0 : 1;
            if (strcmp(argv[1], "!") == 0) return argv[2][0] ? 1 : 0;
        }
        if (argc == 4) {
            if (strcmp(argv[2], "=") == 0 || strcmp(argv[2], "==") == 0)
                return strcmp(argv[1], argv[3]) == 0 ? 0 : 1;
            if (strcmp(argv[2], "!=") == 0) return strcmp(argv[1], argv[3]) != 0 ? 0 : 1;
            long left = atol(argv[1]);
            long right = atol(argv[3]);
            if (strcmp(argv[2], "-eq") == 0) return left == right ? 0 : 1;
            if (strcmp(argv[2], "-ne") == 0) return left != right ? 0 : 1;
            if (strcmp(argv[2], "-lt") == 0) return left < right ? 0 : 1;
            if (strcmp(argv[2], "-le") == 0) return left <= right ? 0 : 1;
            if (strcmp(argv[2], "-gt") == 0) return left > right ? 0 : 1;
            if (strcmp(argv[2], "-ge") == 0) return left >= right ? 0 : 1;
        }
        return 1;
    }
    return 127;
}
static void exec_command(struct command *command) {
    const char *name = command->argv[0];
    if (strchr(name, '/')) {
        execve(name, command->argv, environ);
        if (errno == ENOEXEC) {
            char *argv[130];
            argv[0] = "sh";
            argv[1] = (char *)name;
            int count = 2;
            for (int i = 1; i < command->argc && count < 128; i++) argv[count++] = command->argv[i];
            argv[count] = NULL;
            execve("/bin/sh", argv, environ);
        }
        fprintf(stderr, "japos: %s: %s\n", name, strerror(errno));
        _exit(errno == ENOENT ? 127 : 126);
    }
    const char *path_env = getenv("PATH");
    if (!path_env) path_env = "/bin";
    char path_copy[512];
    strncpy(path_copy, path_env, sizeof(path_copy) - 1);
    path_copy[sizeof(path_copy) - 1] = 0;
    char *save = path_copy;
    for (char *p = path_copy; ; p++) {
        if (*p == ':' || *p == 0) {
            int last = *p == 0;
            *p = 0;
            char candidate[512];
            snprintf(candidate, sizeof(candidate), "%s/%s", save[0] ? save : ".", name);
            execve(candidate, command->argv, environ);
            if (errno == ENOEXEC) {
                char *argv[130];
                argv[0] = "sh";
                argv[1] = candidate;
                int count = 2;
                for (int i = 1; i < command->argc && count < 128; i++) argv[count++] = command->argv[i];
                argv[count] = NULL;
                execve("/bin/sh", argv, environ);
            }
            if (last) break;
            save = p + 1;
        }
    }
    fprintf(stderr, "japos: %s: command not found\n", name);
    _exit(127);
}
static int execute_pipeline(const char *text, int background) {
    char **stages = NULL;
    int stage_count = split_pipes(text, &stages);
    struct command *commands = malloc(sizeof(struct command) * (size_t)stage_count);
    int valid = 1;
    for (int i = 0; i < stage_count; i++) {
        if (parse_command(stages[i], &commands[i]) == 0) valid = 0;
    }
    int status = 0;
    if (!valid) {
        status = 0;
    } else if (stage_count == 1 && is_builtin(commands[0].argv[0]) && !background) {
        int saved_in = dup(0);
        int saved_out = dup(1);
        int saved_err = dup(2);
        if (apply_redirects(&commands[0]) == 0) status = run_builtin(&commands[0]);
        else status = 1;
        dup2(saved_in, 0);
        dup2(saved_out, 1);
        dup2(saved_err, 2);
        close(saved_in);
        close(saved_out);
        close(saved_err);
    } else if (background) {
        pid_t pid = fork();
        if (pid == 0) {
            signal(SIGINT, SIG_DFL);
            signal(SIGPIPE, SIG_DFL);
            if (stage_count == 1 && !is_builtin(commands[0].argv[0])) {
                if (apply_redirects(&commands[0]) != 0) _exit(1);
                exec_command(&commands[0]);
                _exit(127);
            }
            int child_status = execute_pipeline(text, 0);
            _exit(child_status);
        }
        if (pid > 0) {
            if (job_count < 32) {
                jobs[job_count].pid = pid;
                strncpy(jobs[job_count].command, text, sizeof(jobs[job_count].command) - 1);
                jobs[job_count].command[sizeof(jobs[job_count].command) - 1] = 0;
                jobs[job_count].done = 0;
                job_count++;
            }
            printf("[%d] %s\n", pid, text);
            status = 0;
        } else {
            perror("fork");
            status = 1;
        }
    } else {
        pid_t *pids = malloc(sizeof(pid_t) * (size_t)stage_count);
        int previous_read = -1;
        for (int i = 0; i < stage_count; i++) {
            int pipefd[2] = { -1, -1 };
            if (i + 1 < stage_count) pipe(pipefd);
            pid_t pid = fork();
            if (pid == 0) {
                signal(SIGINT, SIG_DFL);
                signal(SIGPIPE, SIG_DFL);
                setpgid(0, 0);
                if (previous_read >= 0) {
                    dup2(previous_read, 0);
                    close(previous_read);
                }
                if (pipefd[1] >= 0) {
                    dup2(pipefd[1], 1);
                    close(pipefd[0]);
                    close(pipefd[1]);
                }
                if (apply_redirects(&commands[i]) != 0) _exit(1);
                if (is_builtin(commands[i].argv[0])) _exit(run_builtin(&commands[i]));
                exec_command(&commands[i]);
                _exit(127);
            }
            pids[i] = pid;
            if (previous_read >= 0) close(previous_read);
            if (pipefd[1] >= 0) close(pipefd[1]);
            previous_read = pipefd[0];
        }
        if (previous_read >= 0) close(previous_read);
        int fg_pid = pids[stage_count - 1];
        ioctl(0, TIOCSPGRP, &fg_pid);
        for (int i = 0; i < stage_count; i++) {
            int child_status = 0;
            while (waitpid(pids[i], &child_status, 0) < 0 && errno == EINTR) {
            }
            if (i == stage_count - 1) status = decode_status(child_status);
        }
        int shell_pid = getpid();
        ioctl(0, TIOCSPGRP, &shell_pid);
        free(pids);
    }
    for (int i = 0; i < stage_count; i++) {
        free_command(&commands[i]);
        free(stages[i]);
    }
    free(commands);
    free(stages);
    last_status = status;
    return status;
}
static int execute_line(const char *line) {
    char **segments = NULL;
    char **operators = NULL;
    int count = split_segments(line, &segments, &operators);
    int status = last_status;
    for (int i = 0; i < count; i++) {
        char *segment = segments[i];
        while (*segment == ' ' || *segment == '\t') segment++;
        size_t len = strlen(segment);
        while (len && (segment[len - 1] == ' ' || segment[len - 1] == '\t')) segment[--len] = 0;
        if (!len) continue;
        if (i > 0) {
            const char *op = operators[i - 1];
            if (strcmp(op, "&&") == 0 && status != 0) continue;
            if (strcmp(op, "||") == 0 && status == 0) continue;
        }
        int background = operators[i] && strcmp(operators[i], "&") == 0;
        if (len > 1 && segment[len - 1] == '&' && segment[len - 2] != '&') {
            background = 1;
            segment[--len] = 0;
            while (len && (segment[len - 1] == ' ' || segment[len - 1] == '\t')) segment[--len] = 0;
        }
        status = execute_pipeline(segment, background);
    }
    for (int i = 0; i < count; i++) {
        free(segments[i]);
        free(operators[i]);
    }
    free(segments);
    free(operators);
    last_status = status;
    return status;
}
int main(int argc, char **argv) {
    signal(SIGINT, SIG_IGN);
    signal(SIGPIPE, SIG_IGN);
    if (!getenv("PATH")) setenv("PATH", "/bin", 1);
    positional[positional_count++] = xstrdup(argc > 0 ? argv[0] : "sh");
    if (argc > 2 && strcmp(argv[1], "-c") == 0) {
        return execute_line(argv[2]);
    }
    if (argc > 1 && argv[1][0] != '-') {
        return run_script_file(argv[1], argv + 2, argc - 2);
    }
    int interactive = isatty(0);
    char line[2048];
    for (;;) {
        reap_jobs(interactive);
        if (interactive) {
            printf("japos> ");
            fflush(stdout);
        }
        if (!fgets(line, sizeof(line), stdin)) {
            if (errno == EINTR) {
                clearerr(stdin);
                continue;
            }
            if (interactive) printf("\n");
            break;
        }
        line[strcspn(line, "\r\n")] = 0;
        char *trimmed = line;
        while (*trimmed == ' ' || *trimmed == '\t') trimmed++;
        if (!*trimmed || *trimmed == '#') continue;
        execute_line(trimmed);
    }
    return last_status;
}
