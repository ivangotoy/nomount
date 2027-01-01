/*
 * Host test double for the nomount driver. userspace/src/nm.c is compiled with
 * -Dsyscall=nm_test_syscall -Dmain=nm_main and linked with this file; every
 * request nm sends is appended to $NM_FAKE_LOG as one line, followed by one
 * "path=<vpath>" line per rule an add or del request carries; an add also logs
 * "rule flags=<flags> <vpath> -> <real path>", a del "del uids=<first>-<last>
 * except=<first>-<last> <vpath>".
 *
 * As the driver: the key data is the 8-byte payload address (one page) or the
 * 16-byte multipage form (address, total size up to 1 MiB, flags 0); any other
 * length or a bad 16-byte form fails with EINVAL and no status. A request
 * without the magic fails with EFAULT and no status; add/del walk their records
 * from arg1 to data_size (at most the buffer the request carries) and write
 * back where they stopped; the rule and uid lists come in pages that nm asks
 * for by arg1.
 *   NM_FAKE_ADD_ERRNO=<n>, NM_FAKE_DEL_ERRNO=<n>: add/del answer -n
 *   NM_FAKE_UIDS="<uid> ...", NM_FAKE_RULES=<count>: what the lists hold
 *   NM_FAKE_RULE_FILE=<file>: the rule list instead, one rule per line:
 *     "<flags> <uid> <uid_end> <deny_start> <deny_end> <vpath> <rpath>" (rpath - for none)
 *   NM_FAKE_PAGE=<n>: entries per list page (default 2), fewer when the request has no room for them
 *   NM_FAKE_NO_END=1: a driver up to version 21: the rule list has no end mark, an empty page follows its last rule
 *   NM_FAKE_VERSION=<text>: the version it answers (default 23)
 *   NM_FAKE_ABSENT=1: no driver: every request fails with ENODEV and no status
 *   NM_FAKE_GONE_AFTER=<n>: the driver goes away after n requests, as NM_FAKE_ABSENT
 *   NM_FAKE_ADD_FAIL=<vpath>:<n>, NM_FAKE_DEL_FAIL=<vpath>:<n>: an add, a del answers -n for that one rule
 *   NM_FAKE_DUP=1: an add of a vpath this process already added answers -EEXIST
 *   NM_FAKE_TOUCH=<file>: created after each add request (a target that appears
 *     once the driver took a batch)
 *   NM_FAKE_ONE_PAGE=1: an older driver: the 16-byte form fails with EINVAL
 *     and no status, as before multipage requests existed, and a request's
 *     status is its first failed rule's (the current driver lets a real error
 *     replace -EEXIST)
 *   NM_FAKE_ISOLATED=1: the isolated-uid block is on (the state request answers "1\n", else "0\n")
 *   NM_FAKE_STATE=<dir>: what one nm sends is there for the next, as in a driver that stays loaded: <dir>/rules
 *     (lines as in NM_FAKE_RULE_FILE), <dir>/uids and <dir>/isolated. An add takes the place of the rule with the same
 *     uids and vpath, a uid that is there answers -EEXIST, one that is not -ENOENT, a clear of the rules or of all
 *     leaves the isolated-uid block as it is. Requests take turns. A rule stays one line whatever its names have: a line
 *     break in a name is kept as the byte 1 there, a blank before "/" or "-" as the byte 3; the list has the names as they are,
 *     as the driver's (nm_list_rules() copies them, d_path() escapes nothing).
 *   NM_FAKE_DPATH=1: an add keeps the real path as the driver lists it, by d_path(): the links in it are resolved, a link at
 *     its end is the file itself (an opaque rule follows that one too); -ENOENT when there is no such file
 *   NM_FAKE_FOLDERS=1 (with NM_FAKE_STATE): the list also has the folders above a rule that are neither there nor have a rule, with
 *     the flag 2, as the driver makes them for a rule and takes them away with the last one (nm_generate_virtual_topology())
 *   NM_FAKE_NESTED=1 (with NM_FAKE_STATE): a del of a replaced folder below one that a rule for all uids replaces or
 *     hides answers -ENOENT, as the driver does when the inner folder has a stock one (tests/driver/rule_list.c)
 *   NM_FAKE_CLEAR_SLOW=1 (with NM_FAKE_STATE): a clear of the rules takes effect when <dir>/go is there, else after
 *     2 seconds; <dir>/clearing is there until then

 *   NM_FAKE_ROOT=<dir>: <dir> shows what the rules inject: an add makes <dir><vpath> a link to its backing (a
 *     whiteout removes it), a del removes it, and an add whose backing is gone answers -ENOENT, as the driver does.
 *     A backing that is itself a link is shown as that link: a relative one is followed from <dir><vpath>
 * An nm built with -Dreaddir=nm_test_readdir "-Dstat(p,s)=nm_test_stat(p,s)" also takes:
 *   NM_FAKE_NO_TYPES=1: a filesystem that names no entry types (readdir answers DT_UNKNOWN)
 *   NM_FAKE_VANISH=<path>: moved to $NM_FAKE_LOG.gone as soon as readdir returned an entry of its name
 *     (of the name NM_FAKE_VANISH_AT, if set): gone between the reading of its folder and its opening
 *   NM_FAKE_VANISH_FILE=1: an empty file takes its place
 *   NM_FAKE_DIRS="<path> ...": folders the device has and the host has not
 */
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <unistd.h>

#include <sys/stat.h>
#include <unistd.h>

#define FAKE_MAGIC 0x4E4F4D4F554E54ULL
#define FAKE_MAX_PAYLOAD (1024 * 1024)

struct fake_payload {
    unsigned long long magic;
    unsigned int cmd;
    unsigned int target_uid;
    int status;
    unsigned int arg1;
    unsigned int data_size;
    char buffer[4068];
} __attribute__((packed));

struct fake_key_payload {
    unsigned long long user_addr;
    unsigned int total_size;
    unsigned int flags;
} __attribute__((packed));

struct fake_rule_hdr {
    unsigned int flags, uid, uid_end, deny_start, deny_end;
    unsigned short v_len, r_len;
} __attribute__((packed));

struct fake_del_hdr {
    unsigned int uid, uid_end, deny_start, deny_end;
    unsigned short v_len;
} __attribute__((packed));

int nm_main(int argc, char **argv);

static unsigned int env_uint(const char *name, unsigned int def)
{
    const char *v = getenv(name);
    return v && *v ? (unsigned int)strtoul(v, NULL, 10) : def;
}

/* the file of the kept state, NULL without NM_FAKE_STATE */
static const char *state_file(const char *name)
{
    static char path[3][4096];
    static int turn;
    char *p = path[turn = (turn + 1) % 3];
    if (!getenv("NM_FAKE_STATE")) return NULL;
    snprintf(p, sizeof(path[0]), "%s/%s", getenv("NM_FAKE_STATE"), name);
    return p;
}

/* a name as it stands in the rules of the kept state */
static void state_name(char *to, size_t size, const char *name, size_t len)
{
    size_t n = 0;
    for (size_t i = 0; i < len && n + 1 < size; i++)
        to[n++] = name[i] == '\n' ? 1 : name[i] == ' ' && i + 1 < len && strchr("/-", name[i + 1]) ? 3 : name[i];
    to[n] = 0;
}

static void state_name_back(char *name)
{
    for (; *name; name++) *name = *name == 1 ? '\n' : *name == 3 ? ' ' : *name;
}

/* the path that d_path() gives for the backing of a rule; 0 or an error */
static int real_name(const char *path, size_t len, int follow, char *to)
{
    char dir[PATH_MAX], *name;
    struct stat st;
    if (len >= sizeof(dir)) return -ENAMETOOLONG;
    memcpy(dir, path, len);
    dir[len] = 0;
    if (lstat(dir, &st)) return -errno;
    if (follow) return realpath(dir, to) ? 0 : -errno;
    name = strrchr(dir, '/');
    *name++ = 0;
    if (!realpath(*dir ? dir : "/", to)) return -errno;
    if (strlen(to) + strlen(name) + 2 > PATH_MAX) return -ENAMETOOLONG;
    if (to[1]) strcat(to, "/");
    strcat(to, name);
    return 0;
}

/* takes the lines out that end their first field with key (all lines for a NULL key), then appends add; how many went */
static int state_change(const char *name, const char *key, const char *add)
{
    char old[4096], line[1200];
    const char *file = state_file(name);
    FILE *in, *out;
    int gone = 0;
    snprintf(old, sizeof(old), "%s", state_file("old"));
    if (rename(file, old) && errno != ENOENT) exit(99);
    in = fopen(old, "r");
    if (!(out = fopen(file, "w"))) exit(99);
    while (in && fgets(line, sizeof(line), in)) {
        const char *rest = strchr(line, ' ');
        /* behind the key of a rule stands its real path or "-": the name "a" is not the beginning of "a b" */
        if (!key || (rest && !strncmp(rest, key, strlen(key)) && strchr("/-", rest[strlen(key)]))) gone++;
        else fputs(line, out);
    }
    if (add) fputs(add, out);
    if (in) { fclose(in); remove(old); }
    fclose(out);
    return gone;
}

/* is path a replaced folder, with a rule for all uids on a folder above it that replaces or hides that one? */
static int folder_covered(const char *path, size_t len)
{
    char line[1200], v[600];
    unsigned int flags, uid_end;
    int replaced = 0, above = 0;
    FILE *in = fopen(state_file("rules"), "r");
    while (in && fgets(line, sizeof(line), in)) {
        if (sscanf(line, "%u %*u %u %*u %*u %599s", &flags, &uid_end, v) != 3 || !(flags & 12)) continue;
        size_t n = strlen(v);
        if (n == len && !memcmp(v, path, n)) replaced |= flags & 8;
        if (!uid_end && n < len && path[n] == '/' && !memcmp(v, path, n)) above = 1;
    }
    if (in) fclose(in);
    return replaced && above;
}

/* the kept rules and behind them the folders that the driver makes for them */
static const char *with_folders(const char *rules)
{
    static char has[4096][512];
    const char *listed = state_file("listed");
    char line[1200], *s;
    struct stat st;
    int n = 0, own, k;
    FILE *in = fopen(rules, "r"), *out = fopen(listed, "w");
    if (!out) exit(99);
    for (; in && n < 2048 && fgets(line, sizeof(line), in); n++) {
        fputs(line, out);
        sscanf(line, "%*u %*u %*u %*u %*u %511[^\n]", has[n]);
        for (s = has[n]; (s = strchr(s, ' ')) && !strchr("/-", s[1]); s++);
        if (s) *s = 0;
    }
    own = n;
    for (int i = 0; i < own; i++) {
        strcpy(line, has[i]);
        while ((s = strrchr(line, '/')) > line) {
            *s = 0;
            for (k = 0; k < n && strcmp(has[k], line); k++);
            if (k < n || n == 4096 || !lstat(line, &st)) continue;
            fprintf(out, "2 0 0 0 0 %s -\n", strcpy(has[n++], line));
        }
    }
    if (in) fclose(in);
    fclose(out);
    return listed;
}

/* the second fields of a state file, joined by spaces */
static char *state_words(const char *name)
{
    static char words[4096];
    char line[1200], word[600];
    FILE *in = fopen(state_file(name), "r");
    words[0] = 0;
    while (in && fgets(line, sizeof(line), in))
        if (sscanf(line, "%*s %599s", word) == 1 && strlen(words) + strlen(word) + 2 < sizeof(words)) strcat(strcat(words, word), " ");
    if (in) fclose(in);
    return words;
}

struct dirent *nm_test_readdir(DIR *d)
{
    struct dirent *e = readdir(d);
    const char *gone = getenv("NM_FAKE_VANISH"), *at = getenv("NM_FAKE_VANISH_AT");
    char to[4096];
    if (!e) return NULL;
    if (getenv("NM_FAKE_NO_TYPES")) e->d_type = DT_UNKNOWN;
    if (gone && !strcmp(e->d_name, at ? at : strrchr(gone, '/') + 1)) {
        int saved = errno;
        snprintf(to, sizeof(to), "%s.gone", getenv("NM_FAKE_LOG"));
        rename(gone, to);
        if (getenv("NM_FAKE_VANISH_FILE")) { FILE *f = fopen(gone, "w"); if (f) fclose(f); }
        errno = saved;
    }
    return e;
}

int nm_test_stat(const char *path, struct stat *st)
{
    const char *dirs = getenv("NM_FAKE_DIRS"), *p = dirs;
    size_t n = strlen(path);
    while (p && (p = strstr(p, path))) {
        if ((p == dirs || p[-1] == ' ') && (!p[n] || p[n] == ' ')) return stat("/", st);
        p++;
    }
    return stat(path, st);
}

/* what a rule leaves under NM_FAKE_ROOT: a link to its backing (or the link that the backing is), a folder for an opaque one, nothing without a backing */
static void show_rule(const char *root, const char *v, const char *backing, int opaque)
{
    char path[4096], text[4096];
    ssize_t n = backing ? readlink(backing, text, sizeof(text) - 1) : -1;
    if (n > 0) { text[n] = 0; backing = text; }
    snprintf(path, sizeof(path), "%s%s", root, v);
    for (char *s = path + strlen(root) + 1; backing && (s = strchr(s, '/')); *s++ = '/') { *s = 0; mkdir(path, 0755); }
    remove(path);
    if (backing && (opaque ? mkdir(path, 0755) : symlink(backing, path))) perror(path);
}

/* add (r_len present) or del records from arg1 to data_size, as the driver walks them */
static void walk_rules(struct fake_payload *p, unsigned int avail, FILE *f, int add, const char *errno_env)
{
    unsigned int pos = p->arg1, hdr = add ? sizeof(struct fake_rule_hdr) : sizeof(struct fake_del_hdr);
    if (p->data_size > avail || pos > p->data_size) { p->status = -EINVAL; return; }
    while (pos < p->data_size) {
        unsigned int v_len, r_len = 0;
        if (p->data_size - pos < hdr) { p->status = -EINVAL; break; }
        if (add) {
            struct fake_rule_hdr h;
            memcpy(&h, p->buffer + pos, sizeof(h));
            v_len = h.v_len; r_len = h.r_len;
        } else {
            struct fake_del_hdr h;
            memcpy(&h, p->buffer + pos, sizeof(h));
            v_len = h.v_len;
        }
        if (!v_len || v_len + r_len > p->data_size - pos - hdr) { p->status = -EINVAL; break; }
        if (f) fprintf(f, "path=%.*s\n", (int)v_len, p->buffer + pos + hdr);
        if (f && add) {
            struct fake_rule_hdr h;
            memcpy(&h, p->buffer + pos, sizeof(h));
            fprintf(f, "rule flags=%u %.*s -> %.*s\n", h.flags, (int)v_len, p->buffer + pos + hdr, (int)r_len, p->buffer + pos + hdr + v_len);
        }
        if (f && !add) {
            struct fake_del_hdr h;
            memcpy(&h, p->buffer + pos, sizeof(h));
            fprintf(f, "del uids=%u-%u except=%u-%u %.*s\n", h.uid, h.uid_end, h.deny_start, h.deny_end, (int)v_len, p->buffer + pos + hdr);
        }
        {
            int err = getenv(errno_env) ? -atoi(getenv(errno_env)) : 0;
            const char *fail = getenv(add ? "NM_FAKE_ADD_FAIL" : "NM_FAKE_DEL_FAIL"), *colon = fail ? strrchr(fail, ':') : NULL;
            if (colon && (size_t)(colon - fail) == v_len && !memcmp(fail, p->buffer + pos + hdr, v_len)) err = -atoi(colon + 1);
            if (!add && !err && getenv("NM_FAKE_NESTED") && folder_covered(p->buffer + pos + hdr, v_len)) err = -ENOENT;
            if (add && !err && getenv("NM_FAKE_DUP")) {
                static char seen[256][512];
                static int nseen;
                int k;
                for (k = 0; k < nseen; k++)
                    if (strlen(seen[k]) == v_len && !memcmp(seen[k], p->buffer + pos + hdr, v_len)) break;
                if (k < nseen) err = -EEXIST;
                else if (nseen < 256 && v_len < 512) { memcpy(seen[nseen], p->buffer + pos + hdr, v_len); seen[nseen++][v_len] = 0; }
            }
            const char *root = getenv("NM_FAKE_ROOT");
            if (root) {
                char v[2048], r[2048];
                struct stat st;
                unsigned int flags;
                memcpy(&flags, p->buffer + pos, sizeof(flags));
                snprintf(v, sizeof(v), "%.*s", (int)v_len, p->buffer + pos + hdr);
                snprintf(r, sizeof(r), "%.*s", (int)r_len, p->buffer + pos + hdr + v_len);
                if (r_len && lstat(r, &st)) err = -errno;
                if (!err) show_rule(root, v, r_len ? r : NULL, add && (flags & 8));
            }
            char real[PATH_MAX];
            const char *listed = p->buffer + pos + hdr + v_len;
            unsigned int listed_len = r_len;
            if (r_len && !err && getenv("NM_FAKE_DPATH")) {
                unsigned int flags;
                memcpy(&flags, p->buffer + pos, sizeof(flags));
                if (!(err = real_name(listed, r_len, flags & 8, real))) { listed = real; listed_len = strlen(real); }
            }
            /* an older driver keeps the batch's first error; the current one lets a real error replace -EEXIST */
            if (err && (!p->status || (!getenv("NM_FAKE_ONE_PAGE") && p->status == -EEXIST && err != -EEXIST)))
                p->status = err;
            if (!err && state_file("rules")) {
                struct fake_rule_hdr h = { 0 };
                char key[600], rule[1200], v[512], r[512];
                memcpy(add ? (char *)&h : (char *)&h.uid, p->buffer + pos, add ? sizeof(h) : 4 * sizeof(h.uid));
                state_name(v, sizeof(v), p->buffer + pos + hdr, v_len);
                state_name(r, sizeof(r), r_len ? listed : "-", r_len ? listed_len : 1);
                snprintf(key, sizeof(key), " %u %u %u %u %s ", h.uid, h.uid_end, h.deny_start, h.deny_end, v);
                snprintf(rule, sizeof(rule), "%u%s%s\n", h.flags, key, r);
                state_change("rules", key, add ? rule : NULL);
            }
        }
        pos += hdr + v_len + r_len;
    }
    p->arg1 = pos;
}

long nm_test_syscall(long nr, ...)
{
    va_list ap;
    const void *key;
    size_t key_len;
    unsigned int avail = sizeof(((struct fake_payload *)0)->buffer);
    struct fake_payload *p;
    const char *log = getenv("NM_FAKE_LOG");
    FILE *f = NULL;
    unsigned int page = env_uint("NM_FAKE_PAGE", 2), n = 0;

    va_start(ap, nr);
    (void)va_arg(ap, const char *);
    (void)va_arg(ap, const char *);
    key = va_arg(ap, const void *);
    key_len = va_arg(ap, size_t);
    va_end(ap);
    if (key_len == sizeof(struct fake_key_payload)) {
        struct fake_key_payload kp;
        memcpy(&kp, key, sizeof(kp));
        if (getenv("NM_FAKE_ONE_PAGE") || kp.flags || kp.total_size < sizeof(*p)) {
            errno = EINVAL;
            return -1;
        }
        if (kp.total_size > FAKE_MAX_PAYLOAD) {
            errno = ECANCELED;
            return -1;
        }
        p = (struct fake_payload *)(unsigned long)kp.user_addr;
        avail = kp.total_size - (unsigned int)offsetof(struct fake_payload, buffer);
    } else if (key_len == sizeof(unsigned long)) {
        p = (struct fake_payload *)*(const unsigned long *)key;
    } else {
        errno = EINVAL;
        return -1;
    }

    if (log && (f = fopen(log, "a")))
        fprintf(f, "cmd=%u uid=%u arg1=%u size=%u\n", p->cmd, p->target_uid, p->arg1, p->data_size);
    static unsigned int requests;
    requests++;
    if (getenv("NM_FAKE_ABSENT") || (getenv("NM_FAKE_GONE_AFTER") && requests > env_uint("NM_FAKE_GONE_AFTER", 0))) {
        if (f) fclose(f);
        errno = ENODEV;
        return -1;
    }
    if (p->magic != FAKE_MAGIC) {
        if (f) fclose(f);
        errno = EFAULT;
        return -1;
    }
    p->status = 0;
    if (getenv("NM_FAKE_CLEAR_SLOW") && state_file("rules") && (p->cmd == 6 || p->cmd == 7)) {
        FILE *c = fopen(state_file("clearing"), "w");
        if (c) fclose(c);
        for (int i = 0; i < 200 && access(state_file("go"), F_OK); i++) usleep(10000);
    }
    static FILE *lock; /* held until this nm ends */
    if (state_file("lock") && !lock && (!(lock = fopen(state_file("lock"), "a")) || flock(fileno(lock), LOCK_EX))) exit(99);
    switch (p->cmd) {
    case 1: /* NM_CMD_GET_VERSION */
        /* NM_FAKE_VERSION: another version text; no NUL follows it, as in the driver */
        p->data_size = strlen(getenv("NM_FAKE_VERSION") ? getenv("NM_FAKE_VERSION") : "23");
        memcpy(p->buffer, getenv("NM_FAKE_VERSION") ? getenv("NM_FAKE_VERSION") : "23", p->data_size);
        break;
    case 2: /* NM_CMD_ADD_RULE */
        walk_rules(p, avail, f, 1, "NM_FAKE_ADD_ERRNO");
        if (getenv("NM_FAKE_TOUCH")) { FILE *t = fopen(getenv("NM_FAKE_TOUCH"), "a"); if (t) fclose(t); }
        break;
    case 3: /* NM_CMD_DEL_RULE */
        walk_rules(p, avail, f, 0, "NM_FAKE_DEL_ERRNO");
        break;
    case 4: case 5: /* NM_CMD_ADD_UID, NM_CMD_DEL_UID */
        if (state_file("uids")) {
            char key[16], line[20];
            snprintf(key, sizeof(key), " %u\n", p->target_uid);
            snprintf(line, sizeof(line), "uid%s", key);
            if (state_change("uids", key, p->cmd == 4 ? line : NULL)) p->status = p->cmd == 4 ? -EEXIST : 0;
            else p->status = p->cmd == 4 ? 0 : -ENOENT;
        }
        break;
    case 6: case 7: case 8: /* NM_CMD_CLEAR_ALL, NM_CMD_CLEAR_RULES, NM_CMD_CLEAR_UIDS */
        if (state_file("rules") && p->cmd != 8) state_change("rules", NULL, NULL);
        if (state_file("uids") && p->cmd != 7) state_change("uids", NULL, NULL);
        if (state_file("clearing")) remove(state_file("clearing"));
        break;
    case 11: /* NM_CMD_BLOCK_ISOLATED_UIDS */
        if (state_file("isolated")) state_change("isolated", NULL, p->arg1 ? "isolated on\n" : NULL);
        break;
    case 12: /* NM_CMD_GET_ISOLATED_STATE: as the driver, the state and a newline */
        memcpy(p->buffer, (state_file("isolated") ? *state_words("isolated") : getenv("NM_FAKE_ISOLATED") != NULL) ? "1\n" : "0\n", 2);
        p->data_size = 2;
        break;
    case 9: { /* NM_CMD_GET_LIST: rule k is line k of NM_FAKE_RULE_FILE, else /v<k> -> /r<k> */
        const char *rule_file = getenv("NM_FAKE_STATE") ? state_file("rules") : getenv("NM_FAKE_RULE_FILE");
        if (getenv("NM_FAKE_STATE") && getenv("NM_FAKE_FOLDERS")) rule_file = with_folders(rule_file);
        FILE *rf = rule_file ? fopen(rule_file, "r") : NULL;
        unsigned int total = rf ? ~0U : env_uint("NM_FAKE_RULES", 0), k = p->arg1, idx = 0;
        char line[1024];
        int full = 0;
        p->data_size = 0;
        while (k < total && n < page) {
            struct fake_rule_hdr h = { 0 };
            char v[512], r[512];
            if (rf) {
                if (!fgets(line, sizeof(line), rf)) { total = k; break; }
                if (idx++ < k) continue;
                int at = 0;
                sscanf(line, "%u %u %u %u %u %n", &h.flags, &h.uid, &h.uid_end, &h.deny_start, &h.deny_end, &at);
                /* the real path begins at the last " /", so both paths may have blanks */
                char *real = at ? strrchr(line + at, ' ') : NULL;
                for (char *s = at ? line + at : NULL; s && (s = strstr(s, " /")); s++) real = s;
                if (real) *real++ = 0;
                if (!real || sscanf(line + at, "%511[^\n]", v) != 1 || sscanf(real, "%511[^\n]", r) != 1) {
                    p->status = -EINVAL;
                    break;
                }
                if (!strcmp(r, "-")) r[0] = 0;
                state_name_back(v);
                state_name_back(r);
                h.v_len = (unsigned short)strlen(v);
                h.r_len = (unsigned short)strlen(r);
            } else {
                h.v_len = (unsigned short)snprintf(v, sizeof(v), "/v%u", k);
                h.r_len = (unsigned short)snprintf(r, sizeof(r), "/r%u", k);
            }
            if (p->data_size + sizeof(h) + h.v_len + h.r_len > avail) { full = 1; break; }
            memcpy(p->buffer + p->data_size, &h, sizeof(h));
            memcpy(p->buffer + p->data_size + sizeof(h), v, h.v_len);
            memcpy(p->buffer + p->data_size + sizeof(h) + h.v_len, r, h.r_len);
            p->data_size += sizeof(h) + h.v_len + h.r_len;
            k++, n++;
        }
        /* a rule file has more lines when the next one can be read */
        if (rf && k < total && !full && (!fgets(line, sizeof(line), rf))) total = k;
        if (rf) fclose(rf);
        p->arg1 = k < total || getenv("NM_FAKE_NO_END") ? k : ~0U;
        break;
    }
    case 10: { /* NM_CMD_GET_UIDS */
        char *list = strdup(state_file("uids") ? state_words("uids") : getenv("NM_FAKE_UIDS") ? getenv("NM_FAKE_UIDS") : ""), *s = list, *tok;
        unsigned int idx = 0, start = p->arg1;
        p->data_size = 0;
        while ((tok = strtok(s, " "))) {
            s = NULL;
            if (idx++ < start) continue;
            if (n == page) break;
            unsigned int uid = (unsigned int)strtoul(tok, NULL, 10);
            memcpy(p->buffer + 4 * n++, &uid, 4);
        }
        p->data_size = 4 * n;
        p->arg1 = tok ? start + n : ~0U;
        free(list);
        break;
    }
    }
    if (f) fclose(f);
    errno = ECANCELED;
    return -1;
}

int main(int argc, char **argv)
{
    return nm_main(argc, argv);
}
