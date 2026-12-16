/*
 * Host test double for the nomount driver. userspace/src/nm.c is compiled with
 * -Dsyscall=nm_test_syscall -Dmain=nm_main and linked with this file; every
 * request nm sends is appended to $NM_FAKE_LOG as one line, followed by one
 * "path=<vpath>" line per rule an add or del request carries; an add also logs
 * "rule flags=<flags> <vpath> -> <real path>".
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
 *   NM_FAKE_PAGE=<n>: entries per list page (default 2)
 *   NM_FAKE_ABSENT=1: no driver: every request fails with ENODEV and no status
 *   NM_FAKE_GONE_AFTER=<n>: the driver goes away after n requests, as NM_FAKE_ABSENT
 *   NM_FAKE_ADD_FAIL=<vpath>:<n>: an add answers -n for that one rule
 *   NM_FAKE_DUP=1: an add of a vpath this process already added answers -EEXIST
 *   NM_FAKE_TOUCH=<file>: created after each add request (a target that appears
 *     once the driver took a batch)
 *   NM_FAKE_ONE_PAGE=1: an older driver: the 16-byte form fails with EINVAL
 *     and no status, as before multipage requests existed, and a request's
 *     status is its first failed rule's (the current driver lets a real error
 *     replace -EEXIST)
 *   NM_FAKE_ISOLATED=1: the isolated-uid block is on (the state request answers "1\n", else "0\n")
 */
#include <errno.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
        {
            int err = getenv(errno_env) ? -atoi(getenv(errno_env)) : 0;
            const char *fail = add ? getenv("NM_FAKE_ADD_FAIL") : NULL, *colon = fail ? strrchr(fail, ':') : NULL;
            if (colon && (size_t)(colon - fail) == v_len && !memcmp(fail, p->buffer + pos + hdr, v_len)) err = -atoi(colon + 1);
            if (add && !err && getenv("NM_FAKE_DUP")) {
                static char seen[256][512];
                static int nseen;
                int k;
                for (k = 0; k < nseen; k++)
                    if (strlen(seen[k]) == v_len && !memcmp(seen[k], p->buffer + pos + hdr, v_len)) break;
                if (k < nseen) err = -EEXIST;
                else if (nseen < 256 && v_len < 512) { memcpy(seen[nseen], p->buffer + pos + hdr, v_len); seen[nseen++][v_len] = 0; }
            }
            /* an older driver keeps the batch's first error; the current one lets a real error replace -EEXIST */
            if (err && (!p->status || (!getenv("NM_FAKE_ONE_PAGE") && p->status == -EEXIST && err != -EEXIST)))
                p->status = err;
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
    switch (p->cmd) {
    case 1: /* NM_CMD_GET_VERSION */
        memcpy(p->buffer, "23", 2);
        p->data_size = 2;
        break;
    case 2: /* NM_CMD_ADD_RULE */
        walk_rules(p, avail, f, 1, "NM_FAKE_ADD_ERRNO");
        if (getenv("NM_FAKE_TOUCH")) { FILE *t = fopen(getenv("NM_FAKE_TOUCH"), "a"); if (t) fclose(t); }
        break;
    case 3: /* NM_CMD_DEL_RULE */
        walk_rules(p, avail, f, 0, "NM_FAKE_DEL_ERRNO");
        break;
    case 12: /* NM_CMD_GET_ISOLATED_STATE: as the driver, the state and a newline */
        memcpy(p->buffer, getenv("NM_FAKE_ISOLATED") ? "1\n" : "0\n", 2);
        p->data_size = 2;
        break;
    case 9: { /* NM_CMD_GET_LIST: rule k is line k of NM_FAKE_RULE_FILE, else /v<k> -> /r<k> */
        const char *rule_file = getenv("NM_FAKE_RULE_FILE");
        FILE *rf = rule_file ? fopen(rule_file, "r") : NULL;
        unsigned int total = rf ? ~0U : env_uint("NM_FAKE_RULES", 0), k = p->arg1, idx = 0;
        char line[1024];
        p->data_size = 0;
        while (k < total && n < page) {
            struct fake_rule_hdr h = { 0 };
            char v[512], r[512];
            if (rf) {
                if (!fgets(line, sizeof(line), rf)) { total = k; break; }
                if (idx++ < k) continue;
                if (sscanf(line, "%u %u %u %u %u %511s %511s", &h.flags, &h.uid, &h.uid_end, &h.deny_start, &h.deny_end, v, r) != 7) {
                    p->status = -EINVAL;
                    break;
                }
                if (!strcmp(r, "-")) r[0] = 0;
                h.v_len = (unsigned short)strlen(v);
                h.r_len = (unsigned short)strlen(r);
            } else {
                h.v_len = (unsigned short)snprintf(v, sizeof(v), "/v%u", k);
                h.r_len = (unsigned short)snprintf(r, sizeof(r), "/r%u", k);
            }
            memcpy(p->buffer + p->data_size, &h, sizeof(h));
            memcpy(p->buffer + p->data_size + sizeof(h), v, h.v_len);
            memcpy(p->buffer + p->data_size + sizeof(h) + h.v_len, r, h.r_len);
            p->data_size += sizeof(h) + h.v_len + h.r_len;
            k++, n++;
        }
        /* a rule file has more lines when the next one can be read */
        if (rf && k < total && (!fgets(line, sizeof(line), rf))) total = k;
        if (rf) fclose(rf);
        p->arg1 = k < total ? k : ~0U;
        break;
    }
    case 10: { /* NM_CMD_GET_UIDS */
        char *list = strdup(getenv("NM_FAKE_UIDS") ? getenv("NM_FAKE_UIDS") : ""), *s = list, *tok;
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
