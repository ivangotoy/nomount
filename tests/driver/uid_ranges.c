/*
 * Rules of one path for ranges of uids, one of them with a range left out: what a rule answers that is added again for
 * the same range with less left out, while the uids that were left out have a rule of their own.
 */
#include "kernel.h"

#define HOSTS "/system/etc/hosts"
#define CLOCK "/system/app/Clock"
#define RANGE(...) ((struct who){ 10000, 19999, __VA_ARGS__ }) /* uids 10000-19999 without the given ones */
#define WHOLE RANGE(0, 0)

/* the files that rules lead to; the text of each is its name */
static void files(void)
{
    static const char *const names[] = { "range", "own", "second", "third", "global" };
    for (size_t i = 0; i < ARRAY_SIZE(names); i++) make_file(text("/data/mod/%s", names[i]), names[i]);
}
/* what the uids at and around the limits of the scopes below read */
static const char *readers(const char *path)
{
    static const uid_t uids[] = { 0, 9999, 10000, 10099, 10100, 10123, 10199, 10200, 19999, 20000 };
    const char *all = "";
    for (size_t i = 0; i < ARRAY_SIZE(uids); i++) all = text("%s%s%u %s", all, i ? ", " : "", uids[i], cat(uids[i], path));
    return all;
}
static const char *folder(uid_t uid) { return text("%s: %s", look(uid, CLOCK), ls(uid, CLOCK)); }
/* everything a rule could have changed: the list of the rules, the files and the listings */
static const char *state(void)
{
    return text("%s | %s | %s | %s | %s | %s | %s", rules(), readers(HOSTS), ls(10123, "/system/etc"), ls(10124, "/system/etc"),
                folder(10123), folder(10124), folder(20000));
}
/* uid 10123 has a rule of its own, the range has one for the others */
static void range_and_own(void)
{
    files();
    must(rule_for(HOSTS, "/data/mod/range", 0, RANGE(10123, 10123)));
    must(rule_for(HOSTS, "/data/mod/own", 0, ONLY(10123)));
}
static void refused(const char *what, const char *path, const char *real, u32 flags, struct who w)
{
    const char *before = state();
    expect_error(what, rule_for(path, real, flags, w), EEXIST);
    settle();
    expect_str(text("%s: nothing changes", what), state(), before);
}

/* ---- the range again without the exclusion ---- */
CASE(range_again, "a range added again without its excluded uid is refused while that uid has a rule, nothing changes")
{
    boot();
    range_and_own();
    refused("another file", HOSTS, "/data/mod/second", 0, WHOLE);
    refused("the same file", HOSTS, "/data/mod/range", 0, WHOLE);
    expect_str("the uid", cat(10123, HOSTS), "own");
    expect_str("its neighbour", cat(10124, HOSTS), "range");
    expect_str("the list", rules(), HOSTS " -> /data/mod/own uid 10123; " HOSTS " -> /data/mod/range uids 10000-19999 not 10123-10123");
}
CASE(own_first, "the same when the rule of the uid was there before the range")
{
    boot();
    files();
    must(rule_for(HOSTS, "/data/mod/own", 0, ONLY(10123)));
    expect_error("the range is new", rule_for(HOSTS, "/data/mod/range", 0, WHOLE), EEXIST);
    must(rule_for(HOSTS, "/data/mod/range", 0, RANGE(10123, 10123)));
    refused("the range again", HOSTS, "/data/mod/second", 0, WHOLE);
}
CASE(all_uids_again, "a rule for all uids but a range is not widened over the rule of that range")
{
    boot();
    files();
    must(rule_for(HOSTS, "/data/mod/range", 0, ALL_BUT(10100, 10199)));
    must(rule_for(HOSTS, "/data/mod/own", 0, UIDS(10100, 10199)));
    must(rule(HOSTS, "/data/mod/global"));
    refused("all uids", HOSTS, "/data/mod/second", 0, UIDS(0, UINT_MAX));
    expect_str("the uids", readers(HOSTS), "0 range, 9999 range, 10000 range, 10099 range, 10100 own, 10123 own, 10199 own, 10200 range, 19999 range, 20000 range");
}
CASE(first_and_last_uid, "the excluded uid is the first or the last of the range")
{
    static const uid_t uids[] = { 10000, 19999 };
    boot();
    files();
    for (int i = 0; i < 2; i++) {
        must(rule_for(HOSTS, "/data/mod/range", 0, RANGE(uids[i], uids[i])));
        must(rule_for(HOSTS, "/data/mod/own", 0, ONLY(uids[i])));
        refused(text("without uid %u left out", uids[i]), HOSTS, "/data/mod/second", 0, WHOLE);
        expect_str("the uid", cat(uids[i], HOSTS), "own");
        must(clear_rules());
    }
}
CASE(smaller_exclusion, "an exclusion that leaves out one uid too few, or other uids, is refused as none is")
{
    static const struct { unsigned int first, last; } now[] = { { 10101, 10199 }, { 10100, 10198 }, { 10123, 10123 }, { 10200, 10299 }, { 10000, 10099 } };
    boot();
    files();
    must(rule_for(HOSTS, "/data/mod/range", 0, RANGE(10100, 10199)));
    must(rule_for(HOSTS, "/data/mod/own", 0, UIDS(10100, 10199)));
    for (size_t i = 0; i < ARRAY_SIZE(now); i++)
        refused(text("left out are %u-%u", now[i].first, now[i].last), HOSTS, "/data/mod/second", 0, RANGE(now[i].first, now[i].last));
}
CASE(second_rule_in_the_way, "two excluded uids have rules: an exclusion that covers only one of them is refused")
{
    boot();
    files();
    must(rule_for(HOSTS, "/data/mod/range", 0, RANGE(10100, 10199)));
    must(rule_for(HOSTS, "/data/mod/own", 0, ONLY(10100)));
    must(rule_for(HOSTS, "/data/mod/third", 0, ONLY(10199)));
    refused("the first is left out", HOSTS, "/data/mod/second", 0, RANGE(10100, 10198));
    refused("the last is left out", HOSTS, "/data/mod/second", 0, RANGE(10101, 10199));
    refused("none is left out", HOSTS, "/data/mod/second", 0, WHOLE);
}
CASE(rule_beyond_the_range, "a rule that has the excluded uids and others outside the range is in the way as one inside it is")
{
    static const struct who other[] = { { 10100, 20100, 10200, 20000 }, { 9000, 10199, 9500, 10099 } };
    boot();
    files();
    for (size_t i = 0; i < ARRAY_SIZE(other); i++) {
        must(rule_for(HOSTS, "/data/mod/range", 0, RANGE(10100, 10199)));
        must(rule_for(HOSTS, "/data/mod/own", 0, other[i]));
        refused(text("none is left out, beside %u-%u", other[i].uid, other[i].uid_end), HOSTS, "/data/mod/second", 0, WHOLE);
        refused(text("one is left out, beside %u-%u", other[i].uid, other[i].uid_end), HOSTS, "/data/mod/second", 0, RANGE(10123, 10123));
        expect_str("the excluded uids", text("%s %s", cat(10100, HOSTS), cat(10199, HOSTS)), "own own");
        must(clear_rules());
    }
}
CASE(range_in_a_range, "a range inside the exclusion of a bigger one: neither is widened over the rule below it")
{
    boot();
    files();
    must(rule_for(HOSTS, "/data/mod/third", 0, ALL_BUT(10000, 19999)));
    must(rule_for(HOSTS, "/data/mod/range", 0, RANGE(10123, 10123)));
    must(rule_for(HOSTS, "/data/mod/own", 0, ONLY(10123)));
    refused("the inner range", HOSTS, "/data/mod/second", 0, WHOLE);
    refused("the outer range", HOSTS, "/data/mod/second", 0, UIDS(0, UINT_MAX));
}
CASE(kinds, "the refusal is the same for a rule that hides, replaces a folder or injects one")
{
    boot();
    range_and_own();
    make_file("/data/mod/range_dir/of_range", "x");
    make_file("/data/mod/own_dir/of_own", "x");
    make_file("/data/mod/second_dir/of_second", "x");
    refused("a rule that hides", HOSTS, NULL, HIDE, WHOLE);
    must(rule_for(CLOCK, "/data/mod/range_dir", REPLACE, RANGE(10123, 10123)));
    must(rule_for(CLOCK, "/data/mod/own_dir", 0, ONLY(10123)));
    refused("a folder that replaces", CLOCK, "/data/mod/second_dir", REPLACE, WHOLE);
    refused("a folder", CLOCK, "/data/mod/second_dir", 0, WHOLE);
    refused("a rule that hides the folder", CLOCK, NULL, HIDE, WHOLE);
}
CASE(hidden_for_one, "a file that is hidden from one uid stays hidden from it")
{
    boot();
    files();
    must(rule_for(HOSTS, "/data/mod/range", 0, RANGE(10123, 10123)));
    must(rule_for(HOSTS, NULL, HIDE, ONLY(10123)));
    refused("the range again", HOSTS, "/data/mod/second", 0, WHOLE);
    expect_str("the file", cat(10123, HOSTS), "ENOENT");
    expect_str("the listing", ls(10123, "/system/etc"), "passwd");
}
CASE(in_one_request, "in a request of several rules the refused one is named, the others are taken")
{
    boot();
    range_and_own();
    request_begin(NM_CMD_ADD_RULE);
    put_rule("/system/etc/before", "/data/mod/second", 0, EVERYBODY);
    put_rule(HOSTS, "/data/mod/second", 0, WHOLE);
    put_rule("/system/etc/behind", "/data/mod/second", 0, EVERYBODY);
    expect_error("the request", request_send(), EEXIST);
    expect_str("the rule before it", cat(10123, "/system/etc/before"), "second");
    expect_str("the rule behind it", cat(10123, "/system/etc/behind"), "second");
    expect_str("the uid", cat(10123, HOSTS), "own");
    expect_str("its neighbour", cat(10124, HOSTS), "range");
}
CASE(way_out, "refused until the rule of the uid is deleted, then the range takes the uid in")
{
    boot();
    range_and_own();
    refused("the range again", HOSTS, "/data/mod/second", 0, WHOLE);
    expect_int("delete the rule of the uid", rule_del_for(HOSTS, ONLY(10123)), 0);
    expect_str("no rule fits the uid", cat(10123, HOSTS), "stock hosts");
    expect_int("the range again", rule_for(HOSTS, "/data/mod/second", 0, WHOLE), 0);
    expect_str("the uid", cat(10123, HOSTS), "second");
    expect_str("the list", rules(), HOSTS " -> /data/mod/second uids 10000-19999");
    expect_error("the rule of the uid again", rule_for(HOSTS, "/data/mod/own", 0, ONLY(10123)), EEXIST);
    expect_int("delete the range", rule_del_for(HOSTS, WHOLE), 0);
    expect_str("the uid", cat(10123, HOSTS), "stock hosts");
}

struct adding { struct who w; const char *real; int answer; };
static void add_it(void *p) { struct adding *a = p; a->answer = rule_for(HOSTS, a->real, 0, a->w); }
struct reading { const char *got; };
static void read_it(void *p) { ((struct reading *)p)->got = cat(current->cred.fsuid.val, HOSTS); }

CASE(refused_while_reading, "a refusal while the uid opens the file, and an open while the add has begun")
{
    struct reading r = { "" };
    struct adding a = { WHOLE, "/data/mod/second", 1 };
    struct flow *f;
    struct file *open;
    struct task_struct *was;
    char buf[16] = "";
    boot();
    range_and_own();
    was = as(10123);
    open = sys_open(HOSTS, O_RDONLY, 0);
    current = was;
    if (IS_ERR(open)) case_error("open: %s", error_name(PTR_ERR(open)));
    f = start_until("rcu_read_lock", 10123, read_it, &r);
    expect_error("while the uid opens the file", rule_for(HOSTS, "/data/mod/second", 0, WHOLE), EEXIST);
    finish(f);
    expect_str("what it reads", r.got, "own");
    f = start_until("mutex_lock", 0, add_it, &a);
    expect_str("while the add waits", cat(10123, HOSTS), "own");
    expect_str("while the add waits, its neighbour", cat(10124, HOSTS), "range");
    finish(f);
    expect_error("the add", a.answer, EEXIST);
    expect_str("behind the add", cat(10123, HOSTS), "own");
    expect_int("the file that was open all the time", sys_read(open, buf, sizeof(buf) - 1), 3);
    expect_str("its text", buf, "own");
    sys_close(open);
}
CASE(refused_without_memory, "without memory for the refused rule nothing changes either")
{
    const char *before;
    int answer;
    boot();
    range_and_own();
    before = state();
    for (int n = 1; n <= 12; n++) {
        fail_alloc_at = n;
        answer = rule_for(HOSTS, "/data/mod/second", 0, WHOLE);
        fail_alloc_at = 0;
        if (answer != -ENOMEM) expect_error(text("allocation %d fails", n), answer, EEXIST);
        settle();
        expect_str(text("allocation %d fails: nothing changes", n), state(), before);
    }
}

/* ---- what goes on as before ---- */
CASE(same_rule_again, "exactly the same rule again is taken and changes nothing, beside a rule of the excluded uid")
{
    const char *before;
    boot();
    range_and_own();
    before = state();
    for (int i = 0; i < 2; i++) {
        expect_int("the range", rule_for(HOSTS, "/data/mod/range", 0, RANGE(10123, 10123)), 0);
        expect_int("the uid", rule_for(HOSTS, "/data/mod/own", 0, ONLY(10123)), 0);
        settle();
        expect_str("nothing changes", state(), before);
    }
}
CASE(another_target, "another file for the same uids is taken: for the range, for the uid, to hide and back")
{
    boot();
    range_and_own();
    expect_int("the range", rule_for(HOSTS, "/data/mod/second", 0, RANGE(10123, 10123)), 0);
    expect_str("a uid of the range", cat(10124, HOSTS), "second");
    expect_str("the excluded uid", cat(10123, HOSTS), "own");
    expect_int("the uid", rule_for(HOSTS, "/data/mod/third", 0, ONLY(10123)), 0);
    expect_str("a uid of the range", cat(10124, HOSTS), "second");
    expect_str("the excluded uid", cat(10123, HOSTS), "third");
    expect_int("hide it from the range", rule_for(HOSTS, NULL, HIDE, RANGE(10123, 10123)), 0);
    expect_str("a uid of the range", cat(10124, HOSTS), "ENOENT");
    expect_str("its listing", ls(10124, "/system/etc"), "passwd");
    expect_str("the excluded uid", cat(10123, HOSTS), "third");
    expect_str("its listing", ls(10123, "/system/etc"), "hosts passwd");
    expect_int("show it again", rule_for(HOSTS, "/data/mod/range", 0, RANGE(10123, 10123)), 0);
    expect_str("the list", rules(), HOSTS " -> /data/mod/range uids 10000-19999 not 10123-10123; " HOSTS " -> /data/mod/third uid 10123");
}
CASE(exclusion_that_covers, "another exclusion that still leaves out every uid with a rule is taken")
{
    static const struct { unsigned int first, last; } now[] = { { 10099, 10199 }, { 10100, 10200 }, { 10000, 10199 }, { 10100, 19999 }, { 10100, 10199 } };
    boot();
    files();
    must(rule_for(HOSTS, "/data/mod/range", 0, RANGE(10100, 10199)));
    must(rule_for(HOSTS, "/data/mod/own", 0, UIDS(10100, 10199)));
    for (size_t i = 0; i < ARRAY_SIZE(now); i++) {
        const char *what = text("left out are %u-%u", now[i].first, now[i].last);
        expect_int(what, rule_for(HOSTS, i % 2 ? "/data/mod/range" : "/data/mod/second", 0, RANGE(now[i].first, now[i].last)), 0);
        expect_str(what, rules(), text("%s -> /data/mod/own uids 10100-10199; %s -> /data/mod/%s uids 10000-19999 not %u-%u",
                                       HOSTS, HOSTS, i % 2 ? "range" : "second", now[i].first, now[i].last));
        expect_str(what, text("%s %s", cat(10100, HOSTS), cat(10199, HOSTS)), "own own");
        expect_str(what, cat(10099, HOSTS), now[i].first <= 10099 ? "stock hosts" : i % 2 ? "range" : "second");
        expect_str(what, cat(10200, HOSTS), now[i].last >= 10200 ? "stock hosts" : i % 2 ? "range" : "second");
    }
}
CASE(nothing_in_the_way, "without a rule for the excluded uid the exclusion is dropped, moved and set again")
{
    boot();
    files();
    must(rule_for(HOSTS, "/data/mod/range", 0, RANGE(10123, 10123)));
    must(rule_for("/system/etc/passwd", "/data/mod/own", 0, ONLY(10123)));
    expect_str("the excluded uid", cat(10123, HOSTS), "stock hosts");
    expect_int("without the exclusion", rule_for(HOSTS, "/data/mod/second", 0, WHOLE), 0);
    expect_str("the uid", cat(10123, HOSTS), "second");
    expect_str("its rule for another path", cat(10123, "/system/etc/passwd"), "own");
    expect_int("with another one", rule_for(HOSTS, "/data/mod/range", 0, RANGE(10124, 10125)), 0);
    expect_str("the uid", cat(10123, HOSTS), "range");
    expect_str("the uid that is excluded now", cat(10124, HOSTS), "stock hosts");
    expect_int("with the first one", rule_for(HOSTS, "/data/mod/range", 0, RANGE(10123, 10123)), 0);
    expect_str("the uid", cat(10123, HOSTS), "stock hosts");
    expect_str("the list", rules(), HOSTS " -> /data/mod/range uids 10000-19999 not 10123-10123; /system/etc/passwd -> /data/mod/own uid 10123");
}
CASE(rules_around_the_range, "rules for the uids just before and just behind the range do not stand in the way")
{
    boot();
    files();
    must(rule_for(HOSTS, "/data/mod/range", 0, RANGE(10123, 10123)));
    must(rule_for(HOSTS, "/data/mod/own", 0, ONLY(9999)));
    must(rule_for(HOSTS, "/data/mod/third", 0, UIDS(20000, 29999)));
    expect_int("without the exclusion", rule_for(HOSTS, "/data/mod/second", 0, WHOLE), 0);
    expect_str("the uids", readers(HOSTS), "0 stock hosts, 9999 own, 10000 second, 10099 second, 10100 second, 10123 second, 10199 second, 10200 second, 19999 second, 20000 third");
}
CASE(global_rule_beside, "the global rule and scoped ones are added again beside each other in any order")
{
    const struct who all = UIDS(0, UINT_MAX);
    boot();
    range_and_own();
    expect_int("the global rule", rule(HOSTS, "/data/mod/global"), 0);
    expect_int("the global rule again", rule(HOSTS, "/data/mod/global"), 0);
    expect_int("another global rule", rule(HOSTS, "/data/mod/third"), 0);
    expect_int("the range again", rule_for(HOSTS, "/data/mod/second", 0, RANGE(10123, 10123)), 0);
    expect_str("the uids", readers(HOSTS), "0 third, 9999 third, 10000 second, 10099 second, 10100 second, 10123 own, 10199 second, 10200 second, 19999 second, 20000 third");
    must(clear_rules());
    must(rule(HOSTS, "/data/mod/global"));
    expect_int("all uids but one", rule_for(HOSTS, "/data/mod/range", 0, ALL_BUT(10123, 10123)), 0);
    expect_str("the excluded uid gets the global rule", cat(10123, HOSTS), "global");
    expect_int("all uids without the exclusion", rule_for(HOSTS, "/data/mod/second", 0, all), 0);
    expect_str("the uid", cat(10123, HOSTS), "second");
    expect_int("the global rule again", rule(HOSTS, "/data/mod/third"), 0);
    expect_str("uid 0", cat(0, HOSTS), "second");
    expect_str("the list", rules(), HOSTS " -> /data/mod/second uids 0-4294967295; " HOSTS " -> /data/mod/third");
}
CASE(new_overlap, "a new rule that shares one uid with another is refused, one that shares none is taken")
{
    boot();
    files();
    must(rule_for(HOSTS, "/data/mod/range", 0, RANGE(10100, 10199)));
    refused("one uid at the start", HOSTS, "/data/mod/own", 0, UIDS(9000, 10000));
    refused("one uid at the end", HOSTS, "/data/mod/own", 0, UIDS(19999, 20000));
    refused("one uid before the exclusion", HOSTS, "/data/mod/own", 0, UIDS(10099, 10199));
    refused("one uid behind the exclusion", HOSTS, "/data/mod/own", 0, UIDS(10100, 10200));
    refused("all uids", HOSTS, "/data/mod/own", 0, UIDS(0, UINT_MAX));
    expect_int("up to the range", rule_for(HOSTS, "/data/mod/own", 0, UIDS(9000, 9999)), 0);
    expect_int("from its end on", rule_for(HOSTS, "/data/mod/own", 0, UIDS(20000, 20001)), 0);
    expect_int("the whole exclusion", rule_for(HOSTS, "/data/mod/own", 0, UIDS(10100, 10199)), 0);
    expect_str("the uids", readers(HOSTS), "0 stock hosts, 9999 own, 10000 range, 10099 range, 10100 own, 10123 own, 10199 own, 10200 range, 19999 range, 20000 own");
}
CASE(folder_again, "a folder for a range is added again beside the folder of the excluded uid, and after its delete")
{
    boot();
    make_file("/data/mod/range_dir/of_range", "x");
    make_file("/data/mod/own_dir/of_own", "x");
    make_file("/data/mod/second_dir/of_second", "x");
    must(rule_for(CLOCK, "/data/mod/range_dir", REPLACE, RANGE(10123, 10123)));
    must(rule_for(CLOCK, "/data/mod/own_dir", REPLACE, ONLY(10123)));
    expect_int("the same again", rule_for(CLOCK, "/data/mod/range_dir", REPLACE, RANGE(10123, 10123)), 0);
    expect_int("another folder", rule_for(CLOCK, "/data/mod/second_dir", 0, RANGE(10123, 10123)), 0);
    expect_str("a uid of the range", ls(10124, CLOCK), "of_second");
    expect_str("the excluded uid", look(10123, CLOCK), "folder");
    expect_str("another uid", ls(20000, CLOCK), "Clock.apk");
    expect_int("delete the range", rule_del_for(CLOCK, RANGE(10123, 10123)), 0);
    expect_str("a uid of the range", ls(10124, CLOCK), "Clock.apk");
    expect_int("the range once more", rule_for(CLOCK, "/data/mod/range_dir", 0, RANGE(10123, 10123)), 0);
    expect_str("a uid of the range", ls(10124, CLOCK), "of_range");
}
CASE(errors_first, "a real error of another rule in the request is named before the overlap, bad ranges stay EINVAL")
{
    boot();
    range_and_own();
    for (int first = 0; first < 2; first++) {
        request_begin(NM_CMD_ADD_RULE);
        if (first) put_rule("/system/etc/new", "/data/mod/missing", 0, EVERYBODY);
        put_rule(HOSTS, "/data/mod/second", 0, UIDS(10123, 10200));
        if (!first) put_rule("/system/etc/new", "/data/mod/missing", 0, EVERYBODY);
        expect_error("the request", request_send(), ENOENT);
    }
    expect_error("the exclusion begins before the range", rule_for(HOSTS, "/data/mod/second", 0, RANGE(9999, 10123)), EINVAL);
    expect_error("the exclusion ends behind the range", rule_for(HOSTS, "/data/mod/second", 0, RANGE(10123, 20000)), EINVAL);
    expect_int("the ends of the exclusion swapped", rule_for(HOSTS, "/data/mod/range", 0, RANGE(10200, 10123)), 0);
    expect_str("the list", rules(), HOSTS " -> /data/mod/own uid 10123; " HOSTS " -> /data/mod/range uids 10000-19999 not 10123-10200");
}
CASE(excluded_from_all, "a uid excluded from all rules sees the stock file whatever is added, in stat, listing and path too")
{
    struct kstat stock, now;
    struct task_struct *was;
    struct file *f;
    boot();
    must(sys_stat(HOSTS, &stock));
    range_and_own();
    must(rule_for("/system/etc/new", "/data/mod/range", 0, RANGE(10123, 10123)));
    expect_int("exclude", uid_exclude(10124), 0);
    expect_int("the range with another file", rule_for(HOSTS, "/data/mod/second", 0, RANGE(10123, 10123)), 0);
    expect_str("the file", cat(10124, HOSTS), "stock hosts");
    expect_str("the listing", ls(10124, "/system/etc"), "hosts passwd");
    was = as(10124);
    must(sys_stat(HOSTS, &now));
    f = sys_open(HOSTS, O_RDONLY, 0);
    current = was;
    if (IS_ERR(f)) case_error("open: %s", error_name(PTR_ERR(f)));
    expect_int("the inode", now.ino, stock.ino);
    expect_int("the size", now.size, stock.size);
    expect_str("the path", file_path(f), HOSTS);
    sys_close(f);
    expect_str("another uid", cat(10125, HOSTS), "second");
}
CASE(taken_while_reading, "a file for the range is replaced while a uid opens it, and read in the middle of the add")
{
    struct reading r = { "" };
    struct adding a = { RANGE(10123, 10123), "/data/mod/third", 1 };
    struct flow *f;
    struct file *open;
    struct task_struct *was;
    char buf[16] = "";
    boot();
    range_and_own();
    was = as(10124);
    open = sys_open(HOSTS, O_RDONLY, 0);
    current = was;
    if (IS_ERR(open)) case_error("open: %s", error_name(PTR_ERR(open)));
    f = start_until("rcu_read_lock", 10124, read_it, &r);
    expect_int("while a uid opens the file", rule_for(HOSTS, "/data/mod/second", 0, RANGE(10123, 10123)), 0);
    finish(f);
    if (strcmp(r.got, "range")) expect_str("what it reads", r.got, "second");
    f = start_until("kern_path", 0, add_it, &a);
    expect_str("in the middle of the add", cat(10124, HOSTS), "second");
    finish(f);
    expect_int("the add", a.answer, 0);
    expect_str("behind the add", cat(10124, HOSTS), "third");
    expect_str("the excluded uid", cat(10123, HOSTS), "own");
    expect_int("the file that was open all the time", sys_read(open, buf, sizeof(buf) - 1), 5);
    expect_str("its text", buf, "range");
    sys_close(open);
}
CASE(taken_without_memory, "without memory a rule that takes the place of another is ENOMEM and nothing changes")
{
    const char *before;
    int answer = -ENOMEM, n;
    boot();
    range_and_own();
    before = state();
    for (n = 1; answer && n < 50; n++) {
        fail_alloc_at = n;
        answer = rule_for(HOSTS, "/data/mod/second", 0, RANGE(10123, 10123));
        fail_alloc_at = 0;
        settle();
        if (!answer) break;
        expect_error(text("allocation %d fails", n), answer, ENOMEM);
        expect_str(text("allocation %d fails: nothing changes", n), state(), before);
    }
    expect_int("with memory", answer, 0);
    expect_int("some of them failed", n > 1, 1);
    expect_str("the file", cat(10124, HOSTS), "second");
    expect_str("the excluded uid", cat(10123, HOSTS), "own");
}
CASE(exclusion_without_memory, "without memory for the range with another exclusion the rule that was there stays")
{
    static const struct { struct who w; const char *list; } now[] = {
        { RANGE(10100, 10199), HOSTS " -> /data/mod/second uids 10000-19999 not 10100-10199" },
        { WHOLE, HOSTS " -> /data/mod/second uids 10000-19999" },
    };
    boot();
    files();
    for (size_t i = 0; i < ARRAY_SIZE(now); i++) {
        const char *before;
        int answer = -ENOMEM, n;
        must(rule_for(HOSTS, "/data/mod/range", 0, RANGE(10123, 10123)));
        before = state();
        for (n = 1; n < 50; n++) {
            fail_alloc_at = n;
            answer = rule_for(HOSTS, "/data/mod/second", 0, now[i].w);
            fail_alloc_at = 0;
            settle();
            if (!answer) break;
            expect_error(text("allocation %d fails", n), answer, ENOMEM);
            expect_str(text("allocation %d fails: nothing changes", n), state(), before);
        }
        expect_int("with memory", answer, 0);
        expect_int("some of them failed", n > 1, 1);
        expect_str("the list", rules(), now[i].list);
        must(clear_rules());
    }
}
CASE(driver_loaded_again, "after an unload and a load the rules are gone and the ranges can be given anew")
{
    boot();
    range_and_own();
    settle();
    expect_int("unload", unload(), 0);
    expect_str("the file", cat(10123, HOSTS), "stock hosts");
    expect_int("load", load(), 0);
    expect_str("the list", rules(), "");
    expect_int("the whole range", rule_for(HOSTS, "/data/mod/range", 0, WHOLE), 0);
    refused("a rule for one of its uids", HOSTS, "/data/mod/own", 0, ONLY(10123));
    expect_int("clear", clear_rules(), 0);
    expect_int("the uid first", rule_for(HOSTS, "/data/mod/own", 0, ONLY(10123)), 0);
    refused("the whole range behind it", HOSTS, "/data/mod/range", 0, WHOLE);
    expect_str("the uid", cat(10123, HOSTS), "own");
}
