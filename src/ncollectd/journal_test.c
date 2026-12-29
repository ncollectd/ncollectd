// SPDX-License-Identifier: GPL-2.0-only OR MIT

/* The functions to test are static. */
#include "journal.c"
#include "libtest/testing.h"

#include <utime.h>

/* The functions of the daemon used by journal.c that are not in libtest. */

void set_thread_name(__attribute__((unused)) pthread_t tid,
                     __attribute__((unused)) char const *name)
{
}

void set_thread_setaffinity(__attribute__((unused)) pthread_attr_t *attr,
                            __attribute__((unused)) char const *name)
{
}

#define TEST_MSG_SIZE     1000
#define TEST_SEGMENT_SIZE 8192
/* Size on disk of a message: its header and its data. */
#define TEST_MSG_DISK     (sizeof(journal_message_header_t) + TEST_MSG_SIZE)
/* A segment is closed by the message that reaches the size of the segment. */
#define TEST_SEGMENT_MSGS ((TEST_SEGMENT_SIZE + TEST_MSG_DISK - 1) / TEST_MSG_DISK)
#define TEST_SEGMENT_DISK (TEST_SEGMENT_MSGS * TEST_MSG_DISK)

typedef struct {
    uint32_t seq;
    char pad[TEST_MSG_SIZE - sizeof(uint32_t)];
} test_msg_t;

typedef struct {
    char dir[MAXPATHLEN];
    char path[MAXPATHLEN];
    journal_t *journal;
    journal_ctx_t *writer;
    uint32_t seq;
} test_journal_t;

/* What a subscriber has read. */
typedef struct {
    size_t count;
    uint32_t first;
    uint32_t last;
    bool contiguous;
} test_read_t;

/* The segments that are in the directory of the journal. */
typedef struct {
    size_t segments;
    uint32_t first;
    uint32_t last;
    /* Size of the segments and of their indexes. */
    uint64_t size;
    /* Indexes that do not have a segment. */
    size_t orphans;
} test_usage_t;

static int test_journal_open(test_journal_t *tj, uint64_t max_size, cdtime_t max_age)
{
    memset(tj, 0, sizeof(*tj));

    const char *tmpdir = getenv("TMPDIR");
    ssnprintf(tj->dir, sizeof(tj->dir), "%s/journal_test.XXXXXX",
              (tmpdir != NULL) && (tmpdir[0] != '\0') ? tmpdir : "/tmp");
    if (mkdtemp(tj->dir) == NULL)
        return -1;
    ssnprintf(tj->path, sizeof(tj->path), "%s/journal", tj->dir);

    tj->journal = journal_new(tj->path);
    if (tj->journal == NULL)
        return -1;

    journal_config_segment_size(tj->journal, TEST_SEGMENT_SIZE);
    journal_config_max_size(tj->journal, max_size);
    journal_config_max_age(tj->journal, max_age);

    if (journal_init(tj->journal) != 0)
        return -1;

    tj->writer = journal_get_writer(tj->journal);
    if (tj->writer == NULL)
        return -1;

    return 0;
}

static void test_journal_close(test_journal_t *tj)
{
    if (tj->writer != NULL)
        journal_ctx_close(tj->writer);
    if (tj->journal != NULL)
        journal_close(tj->journal);

    DIR *dir = opendir(tj->path);
    if (dir != NULL) {
        struct dirent *ent;
        while ((ent = readdir(dir)) != NULL) {
            char file[MAXPATHLEN + 512];
            ssnprintf(file, sizeof(file), "%s/%s", tj->path, ent->d_name);
            unlink(file);
        }
        closedir(dir);
    }
    rmdir(tj->path);
    rmdir(tj->dir);
}

static journal_ctx_t *test_journal_subscribe(test_journal_t *tj, const char *name)
{
    if (journal_ctx_add_subscriber(tj->writer, name, JOURNAL_BEGIN) != 0)
        return NULL;
    return journal_get_reader(tj->journal, name);
}

static int test_journal_write(test_journal_t *tj, size_t num)
{
    for (size_t i = 0; i < num; i++) {
        test_msg_t msg = {0};
        msg.seq = tj->seq;
        memset(msg.pad, 'a' + (msg.seq % 26), sizeof(msg.pad));
        if (journal_ctx_write(tj->writer, &msg, sizeof(msg)) != 0)
            return -1;
        tj->seq++;
    }

    return 0;
}

/* Reads at most max batches of the subscriber in the way the daemon does: the
 * elements of an interval and then the checkpoint. With max == 0 it reads
 * until there is nothing else. */
static int test_journal_read(journal_ctx_t *reader, size_t max, test_read_t *rd)
{
    for (size_t batches = 0; (max == 0) || (batches < max); batches++) {
        journal_id_t begin = {0};
        journal_id_t end = {0};

        int count = journal_ctx_read_interval(reader, &begin, &end);
        if (count < 0)
            return -1;
        if (count == 0)
            break;

        for (int i = 0; i < count; i++, JOURNAL_ID_ADVANCE(&begin)) {
            end = begin;
            journal_message_t m;
            if (journal_ctx_read_message(reader, &begin, &m) != 0)
                return -1;
            if (m.mess_len != sizeof(test_msg_t))
                return -1;
            test_msg_t msg;
            memcpy(&msg, m.mess, sizeof(msg));
            if (msg.pad[0] != (char)('a' + (msg.seq % 26)))
                return -1;
            if (rd->count == 0) {
                rd->first = msg.seq;
                rd->contiguous = true;
            } else if (msg.seq != rd->last + 1) {
                rd->contiguous = false;
            }
            rd->last = msg.seq;
            rd->count++;
        }

        if (journal_ctx_read_checkpoint(reader, &end) != 0)
            return -1;
    }

    return 0;
}

static int test_journal_usage(test_journal_t *tj, test_usage_t *usage)
{
    memset(usage, 0, sizeof(*usage));

    DIR *dir = opendir(tj->path);
    if (dir == NULL)
        return -1;

    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        char name[9] = {0};
        sstrncpy(name, ent->d_name, sizeof(name));
        uint32_t log = 0;
        if (!is_datafile(name, &log))
            continue;

        char file[MAXPATHLEN + 512];
        ssnprintf(file, sizeof(file), "%s/%s", tj->path, ent->d_name);
        struct stat sb;
        if (stat(file, &sb) != 0)
            continue;
        usage->size += sb.st_size;

        if (strcmp(ent->d_name + 8, INDEX_EXT) == 0) {
            ssnprintf(file, sizeof(file), "%s/%s", tj->path, name);
            if (stat(file, &sb) != 0)
                usage->orphans++;
            continue;
        }
        if (ent->d_name[8] != '\0')
            continue;

        if ((usage->segments == 0) || (log < usage->first))
            usage->first = log;
        if ((usage->segments == 0) || (log > usage->last))
            usage->last = log;
        usage->segments++;
    }

    closedir(dir);

    return 0;
}

/* A subscriber that does not read its elements must not keep the segments
 * that are over max-size. */
DEF_TEST(max_size)
{
    uint64_t max_size = 8 * TEST_SEGMENT_DISK;
    size_t num = 60 * TEST_SEGMENT_MSGS;

    test_journal_t tj;
    OK(test_journal_open(&tj, max_size, 0) == 0);

    journal_ctx_t *slow = test_journal_subscribe(&tj, "slow");
    OK(slow != NULL);
    journal_ctx_t *fast = test_journal_subscribe(&tj, "fast");
    OK(fast != NULL);

    test_read_t fast_rd = {0};
    for (size_t i = 0; i < num; i++) {
        OK1(test_journal_write(&tj, 1) == 0, "write");
        OK1(test_journal_read(fast, 0, &fast_rd) == 0, "read fast");

        test_usage_t usage;
        OK1(test_journal_usage(&tj, &usage) == 0, "usage");
        if (usage.size > max_size) {
            printf("the journal has %" PRIu64 " bytes in %zu segments after %zu elements, "
                   "max-size is %" PRIu64 "\n", usage.size, usage.segments, i + 1, max_size);
            OK1(usage.size <= max_size, "the journal is not bigger than max-size");
        }
    }

    /* The subscriber that reads does not lose anything. */
    EXPECT_EQ_UINT64(num, fast_rd.count);
    EXPECT_EQ_UINT64(0, fast_rd.first);
    EXPECT_EQ_UINT64(num - 1, fast_rd.last);
    OK(fast_rd.contiguous);

    test_usage_t usage;
    OK(test_journal_usage(&tj, &usage) == 0);
    OK(usage.segments > 2);
    OK(usage.first > 0);

    /* The one that does not read loses the elements of the removed segments,
     * and reads all the ones of the segments that are kept. */
    test_read_t slow_rd = {0};
    OK(test_journal_read(slow, 0, &slow_rd) == 0);
    OK(slow_rd.count > 0);
    OK(slow_rd.count < num);
    EXPECT_EQ_UINT64(usage.first * TEST_SEGMENT_MSGS, slow_rd.first);
    EXPECT_EQ_UINT64(num - 1, slow_rd.last);
    EXPECT_EQ_UINT64(num - slow_rd.first, slow_rd.count);
    OK(slow_rd.contiguous);

    /* Now nobody is behind: only the segment that is written is kept. */
    OK(test_journal_usage(&tj, &usage) == 0);
    EXPECT_EQ_UINT64(1, usage.segments);
    EXPECT_EQ_UINT64(0, usage.orphans);

    journal_ctx_close(slow);
    journal_ctx_close(fast);
    test_journal_close(&tj);

    return 0;
}

/* Sets the time of the last write of a segment. */
static int test_journal_set_mtime(test_journal_t *tj, uint32_t log, time_t mtime)
{
    char file[MAXPATHLEN] = {0};
    journal_set_data_file(tj->writer, file, log);

    struct utimbuf times = { .actime = mtime, .modtime = mtime };
    return utime(file, &times);
}

static bool test_journal_exists(test_journal_t *tj, uint32_t log, const char *ext)
{
    char file[MAXPATHLEN + 16] = {0};
    journal_set_data_file(tj->writer, file, log);
    strcat(file, ext);

    struct stat sb;
    return stat(file, &sb) == 0;
}

/* A subscriber that does not read its elements must not keep the segments
 * that are older than max-age. */
DEF_TEST(max_age)
{
    size_t num = 10 * TEST_SEGMENT_MSGS;

    test_journal_t tj;
    OK(test_journal_open(&tj, 0, TIME_T_TO_CDTIME_T(3600)) == 0);

    journal_ctx_t *slow = test_journal_subscribe(&tj, "slow");
    OK(slow != NULL);

    OK(test_journal_write(&tj, num) == 0);

    /* Nothing is old. */
    test_usage_t usage;
    OK(test_journal_usage(&tj, &usage) == 0);
    EXPECT_EQ_UINT64(11, usage.segments);
    EXPECT_EQ_UINT64(0, usage.first);

    /* The segments from 0 to 5 are older than max-age: they are removed when
     * a segment is started. */
    time_t old = time(NULL) - 2 * 3600;
    for (uint32_t log = 0; log < 6; log++)
        OK1(test_journal_set_mtime(&tj, log, old) == 0, "set mtime");

    OK(test_journal_write(&tj, TEST_SEGMENT_MSGS) == 0);
    num += TEST_SEGMENT_MSGS;

    OK(test_journal_usage(&tj, &usage) == 0);
    EXPECT_EQ_UINT64(6, usage.segments);
    EXPECT_EQ_UINT64(6, usage.first);
    EXPECT_EQ_UINT64(11, usage.last);

    /* A write that does not start a segment does not check the age every
     * time, only when it is time to do it. */
    OK(test_journal_set_mtime(&tj, 6, old) == 0);
    OK(test_journal_set_mtime(&tj, 7, old) == 0);

    OK(test_journal_write(&tj, 1) == 0);
    num++;
    OK(test_journal_usage(&tj, &usage) == 0);
    EXPECT_EQ_UINT64(6, usage.first);

    tj.journal->limits_next_check = 0;
    OK(test_journal_write(&tj, 1) == 0);
    num++;
    OK(test_journal_usage(&tj, &usage) == 0);
    EXPECT_EQ_UINT64(4, usage.segments);
    EXPECT_EQ_UINT64(8, usage.first);
    OK(tj.journal->limits_next_check > cdtime());

    /* The elements of the segments that are left are not lost. */
    test_read_t rd = {0};
    OK(test_journal_read(slow, 0, &rd) == 0);
    EXPECT_EQ_UINT64(8 * TEST_SEGMENT_MSGS, rd.first);
    EXPECT_EQ_UINT64(num - 1, rd.last);
    EXPECT_EQ_UINT64(num - rd.first, rd.count);
    OK(rd.contiguous);

    /* The age also removes the last closed segment, but never the one that
     * is being written. */
    journal_ctx_t *other = test_journal_subscribe(&tj, "other");
    OK(other != NULL);
    OK(test_journal_write(&tj, 3 * TEST_SEGMENT_MSGS) == 0);
    OK(test_journal_usage(&tj, &usage) == 0);
    EXPECT_EQ_UINT64(4, usage.segments);
    for (uint32_t log = usage.first; log <= usage.last; log++)
        OK1(test_journal_set_mtime(&tj, log, old) == 0, "set mtime");
    tj.journal->limits_next_check = 0;
    OK(test_journal_write(&tj, 1) == 0);
    OK(test_journal_usage(&tj, &usage) == 0);
    EXPECT_EQ_UINT64(1, usage.segments);
    EXPECT_EQ_UINT64(tj.writer->meta->storage_log, usage.first);

    journal_ctx_close(other);
    journal_ctx_close(slow);
    test_journal_close(&tj);

    return 0;
}

/* Without limits a segment is only removed when all the subscribers have
 * read it. */
DEF_TEST(no_limits)
{
    size_t num = 30 * TEST_SEGMENT_MSGS;

    test_journal_t tj;
    OK(test_journal_open(&tj, 0, 0) == 0);

    journal_ctx_t *slow = test_journal_subscribe(&tj, "slow");
    OK(slow != NULL);
    journal_ctx_t *fast = test_journal_subscribe(&tj, "fast");
    OK(fast != NULL);

    test_read_t fast_rd = {0};
    for (size_t i = 0; i < num; i++) {
        OK1(test_journal_write(&tj, 1) == 0, "write");
        OK1(test_journal_read(fast, 0, &fast_rd) == 0, "read fast");
    }
    EXPECT_EQ_UINT64(num, fast_rd.count);
    OK(fast_rd.contiguous);

    test_usage_t usage;
    OK(test_journal_usage(&tj, &usage) == 0);
    EXPECT_EQ_UINT64(31, usage.segments);
    EXPECT_EQ_UINT64(0, usage.first);

    test_read_t slow_rd = {0};
    OK(test_journal_read(slow, 0, &slow_rd) == 0);
    EXPECT_EQ_UINT64(num, slow_rd.count);
    EXPECT_EQ_UINT64(0, slow_rd.first);
    EXPECT_EQ_UINT64(num - 1, slow_rd.last);
    OK(slow_rd.contiguous);

    OK(test_journal_usage(&tj, &usage) == 0);
    EXPECT_EQ_UINT64(1, usage.segments);

    journal_ctx_close(slow);
    journal_ctx_close(fast);
    test_journal_close(&tj);

    return 0;
}

/* The segment of a subscriber is removed while the subscriber has it open. */
DEF_TEST(open_segment)
{
    uint64_t max_size = 4 * TEST_SEGMENT_DISK;
    size_t half = TEST_SEGMENT_MSGS / 2;

    test_journal_t tj;
    OK(test_journal_open(&tj, max_size, 0) == 0);

    journal_ctx_t *slow = test_journal_subscribe(&tj, "slow");
    OK(slow != NULL);

    /* It reads the first elements of the segment 0, that it keeps open. */
    OK(test_journal_write(&tj, half) == 0);
    test_read_t rd = {0};
    OK(test_journal_read(slow, 0, &rd) == 0);
    EXPECT_EQ_UINT64(half, rd.count);
    OK(slow->data != NULL);
    EXPECT_EQ_UINT64(0, slow->current_log);

    /* It has an interval of the segment 0 to read when the segment is
     * removed. */
    OK(test_journal_write(&tj, 2) == 0);
    journal_id_t begin = {0};
    journal_id_t end = {0};
    EXPECT_EQ_INT(2, journal_ctx_read_interval(slow, &begin, &end));

    OK(test_journal_write(&tj, 20 * TEST_SEGMENT_MSGS) == 0);
    size_t num = half + 2 + 20 * TEST_SEGMENT_MSGS;

    test_usage_t usage;
    OK(test_journal_usage(&tj, &usage) == 0);
    OK(usage.first > 0);
    OK(usage.size <= max_size);
    OK(!test_journal_exists(&tj, 0, ""));
    OK(!test_journal_exists(&tj, 0, INDEX_EXT));

    /* The interval can still be read. */
    for (int i = 0; i < 2; i++, JOURNAL_ID_ADVANCE(&begin)) {
        end = begin;
        journal_message_t m;
        OK1(journal_ctx_read_message(slow, &begin, &m) == 0, "read message");
        test_msg_t msg;
        EXPECT_EQ_UINT64(sizeof(msg), m.mess_len);
        memcpy(&msg, m.mess, sizeof(msg));
        EXPECT_EQ_UINT64(half + i, msg.seq);
    }
    OK(journal_ctx_read_checkpoint(slow, &end) == 0);

    /* But not the rest of the removed segment: it continues in the first
     * segment that is left, without the files of the one that was removed. */
    memset(&rd, 0, sizeof(rd));
    OK(test_journal_read(slow, 1, &rd) == 0);
    EXPECT_EQ_UINT64(usage.first * TEST_SEGMENT_MSGS, rd.first);
    EXPECT_EQ_UINT64(usage.first, slow->current_log);
    OK(test_journal_read(slow, 0, &rd) == 0);
    EXPECT_EQ_UINT64(num - 1, rd.last);
    EXPECT_EQ_UINT64(num - rd.first, rd.count);
    OK(rd.contiguous);

    /* The index of the removed segment has not been created again. */
    OK(test_journal_usage(&tj, &usage) == 0);
    EXPECT_EQ_UINT64(1, usage.segments);
    EXPECT_EQ_UINT64(0, usage.orphans);

    journal_ctx_close(slow);
    test_journal_close(&tj);

    return 0;
}

/* An element of a segment that has been removed cannot be read. */
DEF_TEST(removed_segment)
{
    test_journal_t tj;
    OK(test_journal_open(&tj, 4 * TEST_SEGMENT_DISK, 0) == 0);

    journal_ctx_t *slow = test_journal_subscribe(&tj, "slow");
    OK(slow != NULL);

    OK(test_journal_write(&tj, 20 * TEST_SEGMENT_MSGS) == 0);
    OK(!test_journal_exists(&tj, 0, ""));

    journal_id_t id = { .log = 0, .marker = 1 };
    journal_message_t m;
    OK(journal_ctx_read_message(slow, &id, &m) != 0);
    EXPECT_EQ_INT(JOURNAL_ERR_FILE_OPEN, journal_ctx_err(slow));
    /* Trying to read it does not create its index. */
    OK(!test_journal_exists(&tj, 0, INDEX_EXT));

    journal_ctx_close(slow);
    test_journal_close(&tj);

    return 0;
}

/* The last closed segment is not removed by max-size: a subscriber that is
 * not behind does not lose elements, whatever max-size is. */
DEF_TEST(small_max_size)
{
    size_t num = 20 * TEST_SEGMENT_MSGS;

    test_journal_t tj;
    OK(test_journal_open(&tj, 1, 0) == 0);

    journal_ctx_t *slow = test_journal_subscribe(&tj, "slow");
    OK(slow != NULL);
    journal_ctx_t *fast = test_journal_subscribe(&tj, "fast");
    OK(fast != NULL);

    test_read_t fast_rd = {0};
    for (size_t i = 0; i < num; i++) {
        OK1(test_journal_write(&tj, 1) == 0, "write");
        OK1(test_journal_read(fast, 0, &fast_rd) == 0, "read fast");

        test_usage_t usage;
        OK1(test_journal_usage(&tj, &usage) == 0, "usage");
        OK1(usage.segments <= 2, "only the last closed segment is kept");
    }
    EXPECT_EQ_UINT64(num, fast_rd.count);
    EXPECT_EQ_UINT64(0, fast_rd.first);
    OK(fast_rd.contiguous);

    test_read_t slow_rd = {0};
    OK(test_journal_read(slow, 0, &slow_rd) == 0);
    EXPECT_EQ_UINT64(num - 1, slow_rd.last);
    OK(slow_rd.count <= 2 * TEST_SEGMENT_MSGS);
    OK(slow_rd.contiguous);

    journal_ctx_close(slow);
    journal_ctx_close(fast);
    test_journal_close(&tj);

    return 0;
}

/* The limits are applied to an existing journal when its writer is opened. */
DEF_TEST(reopen)
{
    uint64_t max_size = 5 * TEST_SEGMENT_DISK;
    size_t num = 20 * TEST_SEGMENT_MSGS;

    test_journal_t tj;
    OK(test_journal_open(&tj, 0, 0) == 0);

    journal_ctx_t *slow = test_journal_subscribe(&tj, "slow");
    OK(slow != NULL);
    OK(test_journal_write(&tj, num) == 0);
    journal_ctx_close(slow);

    test_usage_t usage;
    OK(test_journal_usage(&tj, &usage) == 0);
    EXPECT_EQ_UINT64(21, usage.segments);

    journal_ctx_close(tj.writer);
    journal_close(tj.journal);

    tj.journal = journal_new(tj.path);
    OK(tj.journal != NULL);
    journal_config_segment_size(tj.journal, TEST_SEGMENT_SIZE);
    journal_config_max_size(tj.journal, max_size);
    OK(journal_init(tj.journal) != 0);
    EXPECT_EQ_INT(JOURNAL_ERR_CREATE_EXISTS, tj.journal->last_error);
    tj.writer = journal_get_writer(tj.journal);
    OK(tj.writer != NULL);

    OK(test_journal_usage(&tj, &usage) == 0);
    OK(usage.segments < 21);
    OK(usage.segments > 2);
    OK(usage.size <= max_size);
    EXPECT_EQ_UINT64(20, usage.last);

    slow = journal_get_reader(tj.journal, "slow");
    OK(slow != NULL);
    test_read_t rd = {0};
    OK(test_journal_read(slow, 0, &rd) == 0);
    EXPECT_EQ_UINT64(usage.first * TEST_SEGMENT_MSGS, rd.first);
    EXPECT_EQ_UINT64(num - 1, rd.last);
    OK(rd.contiguous);

    journal_ctx_close(slow);
    test_journal_close(&tj);

    return 0;
}

/* The daemon is started again: the journal is opened as it was left. */
static int test_journal_restart(test_journal_t *tj, uint64_t max_size, cdtime_t max_age)
{
    journal_ctx_close(tj->writer);
    tj->writer = NULL;
    journal_close(tj->journal);

    tj->journal = journal_new(tj->path);
    if (tj->journal == NULL)
        return -1;

    journal_config_segment_size(tj->journal, TEST_SEGMENT_SIZE);
    journal_config_max_size(tj->journal, max_size);
    journal_config_max_age(tj->journal, max_age);

    if ((journal_init(tj->journal) == 0) ||
        (tj->journal->last_error != JOURNAL_ERR_CREATE_EXISTS))
        return -1;

    tj->writer = journal_get_writer(tj->journal);
    if (tj->writer == NULL)
        return -1;

    return 0;
}

/* Registers a subscriber in the way the daemon does when a plugin registers
 * its callback. */
static journal_ctx_t *test_journal_register(test_journal_t *tj, const char *name, bool exists)
{
    int status = journal_ctx_add_subscriber(tj->writer, name, JOURNAL_END);
    if (exists) {
        if ((status == 0) || (journal_ctx_err(tj->writer) != JOURNAL_ERR_SUBSCRIBER_EXISTS))
            return NULL;
    } else if (status != 0) {
        return NULL;
    }

    return journal_get_reader(tj->journal, name);
}

/* A plugin can register its callback when the daemon is already running, so
 * a checkpoint without a reader is not one that nobody will read: the journal
 * cannot know it. It is kept like the one of a plugin that is behind, and
 * the plugin continues from it when it registers. */
DEF_TEST(late_subscriber)
{
    uint64_t max_size = 5 * TEST_SEGMENT_DISK;
    size_t half = TEST_SEGMENT_MSGS / 2;

    test_journal_t tj;
    OK(test_journal_open(&tj, max_size, 0) == 0);

    /* The plugin processes some elements and the daemon is stopped. */
    journal_ctx_t *late = test_journal_register(&tj, "late", false);
    OK(late != NULL);
    OK(test_journal_write(&tj, half) == 0);
    test_read_t rd = {0};
    OK(test_journal_read(late, 0, &rd) == 0);
    EXPECT_EQ_UINT64(half, rd.count);
    journal_ctx_close(late);

    /* It registers after the daemon has written elements that fit in the
     * limits: their segments have been kept without a reader, and it does
     * not lose any of them. */
    OK(test_journal_restart(&tj, max_size, 0) == 0);
    OK(test_journal_write(&tj, 3 * TEST_SEGMENT_MSGS) == 0);

    test_usage_t usage;
    OK(test_journal_usage(&tj, &usage) == 0);
    EXPECT_EQ_UINT64(0, usage.first);

    late = test_journal_register(&tj, "late", true);
    OK(late != NULL);
    memset(&rd, 0, sizeof(rd));
    OK(test_journal_read(late, 0, &rd) == 0);
    EXPECT_EQ_UINT64(half, rd.first);
    EXPECT_EQ_UINT64(tj.seq - 1, rd.last);
    EXPECT_EQ_UINT64(tj.seq - half, rd.count);
    OK(rd.contiguous);
    journal_ctx_close(late);

    /* It registers after the daemon has written more than the limits: it
     * continues in the oldest segment that is left. */
    OK(test_journal_restart(&tj, max_size, 0) == 0);
    OK(test_journal_write(&tj, 20 * TEST_SEGMENT_MSGS) == 0);

    OK(test_journal_usage(&tj, &usage) == 0);
    OK(usage.first > 3);
    OK(usage.size <= max_size);

    late = test_journal_register(&tj, "late", true);
    OK(late != NULL);
    memset(&rd, 0, sizeof(rd));
    OK(test_journal_read(late, 0, &rd) == 0);
    EXPECT_EQ_UINT64(usage.first * TEST_SEGMENT_MSGS, rd.first);
    EXPECT_EQ_UINT64(tj.seq - 1, rd.last);
    EXPECT_EQ_UINT64(tj.seq - rd.first, rd.count);
    OK(rd.contiguous);

    /* And one that never registers keeps the journal in its limits, not
     * more. */
    journal_ctx_close(late);
    OK(test_journal_restart(&tj, max_size, 0) == 0);
    for (size_t i = 0; i < 20 * TEST_SEGMENT_MSGS; i++) {
        OK1(test_journal_write(&tj, 1) == 0, "write");
        OK1(test_journal_usage(&tj, &usage) == 0, "usage");
        OK1(usage.size <= max_size, "the journal is not bigger than max-size");
    }
    OK(usage.segments > 2);

    test_journal_close(&tj);

    return 0;
}

static bool test_journal_checkpoint_exists(test_journal_t *tj, const char *name)
{
    char file[MAXPATHLEN];
    if (compute_checkpoint_filename(tj->journal, name, file) == NULL)
        return false;

    struct stat sb;
    return stat(file, &sb) == 0;
}

/* The checkpoint of a plugin that has not registered when the process has
 * been running for max-age is removed, with the segments that only it kept. */
DEF_TEST(forgotten_subscriber)
{
    uint64_t max_size = 6 * TEST_SEGMENT_DISK;
    cdtime_t max_age = TIME_T_TO_CDTIME_T(3600);
    size_t half = TEST_SEGMENT_MSGS / 2;

    test_journal_t tj;
    OK(test_journal_open(&tj, max_size, max_age) == 0);

    /* Two plugins process some elements and the daemon is stopped. */
    journal_ctx_t *gone = test_journal_register(&tj, "gone", false);
    OK(gone != NULL);
    journal_ctx_t *stays = test_journal_register(&tj, "stays", false);
    OK(stays != NULL);
    OK(test_journal_write(&tj, half) == 0);
    test_read_t rd = {0};
    OK(test_journal_read(gone, 0, &rd) == 0);
    EXPECT_EQ_UINT64(half, rd.count);
    memset(&rd, 0, sizeof(rd));
    OK(test_journal_read(stays, 0, &rd) == 0);
    EXPECT_EQ_UINT64(half, rd.count);
    journal_ctx_close(gone);
    journal_ctx_close(stays);

    /* It is started with only one of them: the journal keeps what fits in
     * its limits for the other one, that can still register. */
    OK(test_journal_restart(&tj, max_size, max_age) == 0);
    stays = test_journal_register(&tj, "stays", true);
    OK(stays != NULL);

    test_read_t stays_rd = {0};
    for (size_t i = 0; i < 20 * TEST_SEGMENT_MSGS; i++) {
        OK1(test_journal_write(&tj, 1) == 0, "write");
        OK1(test_journal_read(stays, 0, &stays_rd) == 0, "read stays");
    }

    test_usage_t usage;
    OK(test_journal_usage(&tj, &usage) == 0);
    OK(usage.segments > 2);
    OK(usage.size <= max_size);
    OK(test_journal_checkpoint_exists(&tj, "gone"));

    /* The process has been running for more than max-age. */
    tj.journal->start -= max_age + TIME_T_TO_CDTIME_T(1);
    for (size_t i = 0; i < TEST_SEGMENT_MSGS; i++) {
        OK1(test_journal_write(&tj, 1) == 0, "write");
        OK1(test_journal_read(stays, 0, &stays_rd) == 0, "read stays");
    }

    OK(!test_journal_checkpoint_exists(&tj, "gone"));
    OK(test_journal_checkpoint_exists(&tj, "stays"));
    OK(test_journal_usage(&tj, &usage) == 0);
    EXPECT_EQ_UINT64(1, usage.segments);

    /* The plugin that is registered has not lost anything. */
    EXPECT_EQ_UINT64(half, stays_rd.first);
    EXPECT_EQ_UINT64(tj.seq - 1, stays_rd.last);
    EXPECT_EQ_UINT64(tj.seq - half, stays_rd.count);
    OK(stays_rd.contiguous);

    /* If the plugin that was forgotten registers now it is a new one: it
     * starts with the elements that are written from now on. */
    gone = test_journal_register(&tj, "gone", false);
    OK(gone != NULL);
    uint32_t seq = tj.seq;
    OK(test_journal_write(&tj, 3) == 0);
    memset(&rd, 0, sizeof(rd));
    OK(test_journal_read(gone, 0, &rd) == 0);
    EXPECT_EQ_UINT64(3, rd.count);
    EXPECT_EQ_UINT64(seq, rd.first);

    /* The ones that have been registered in this process are not forgotten
     * when they have no reader: a plugin that unregisters its callback, and
     * all of them when the daemon is stopping. */
    journal_ctx_close(gone);
    journal_ctx_close(stays);
    OK(test_journal_write(&tj, 2 * TEST_SEGMENT_MSGS) == 0);
    OK(test_journal_checkpoint_exists(&tj, "gone"));
    OK(test_journal_checkpoint_exists(&tj, "stays"));

    /* The time starts again with the process: nobody has registered yet in
     * the new one, and all of them are kept. */
    OK(test_journal_restart(&tj, max_size, max_age) == 0);
    OK(test_journal_write(&tj, 2 * TEST_SEGMENT_MSGS) == 0);
    OK(test_journal_checkpoint_exists(&tj, "gone"));
    OK(test_journal_checkpoint_exists(&tj, "stays"));

    /* And their elements too. */
    stays = test_journal_register(&tj, "stays", true);
    OK(stays != NULL);
    memset(&rd, 0, sizeof(rd));
    OK(test_journal_read(stays, 0, &rd) == 0);
    EXPECT_EQ_UINT64(seq, rd.first);
    EXPECT_EQ_UINT64(tj.seq - 1, rd.last);
    OK(rd.contiguous);

    journal_ctx_close(stays);
    test_journal_close(&tj);

    return 0;
}

/* Without subscribers nobody has to read the segments that are closed: the
 * ones that are added later start in the segment that is being written. */
DEF_TEST(no_subscribers)
{
    test_journal_t tj;
    OK(test_journal_open(&tj, 100 * TEST_SEGMENT_DISK, 0) == 0);
    OK(test_journal_write(&tj, 10 * TEST_SEGMENT_MSGS) == 0);

    test_usage_t usage;
    OK(test_journal_usage(&tj, &usage) == 0);
    EXPECT_EQ_UINT64(1, usage.segments);
    EXPECT_EQ_UINT64(10, usage.first);

    journal_ctx_t *reader = test_journal_register(&tj, "reader", false);
    OK(reader != NULL);
    uint32_t seq = tj.seq;
    OK(test_journal_write(&tj, 2 * TEST_SEGMENT_MSGS) == 0);
    test_read_t rd = {0};
    OK(test_journal_read(reader, 0, &rd) == 0);
    EXPECT_EQ_UINT64(seq, rd.first);
    EXPECT_EQ_UINT64(2 * TEST_SEGMENT_MSGS, rd.count);
    OK(rd.contiguous);

    journal_ctx_close(reader);
    test_journal_close(&tj);

    /* Without limits the journal is as it was: nothing is removed. */
    OK(test_journal_open(&tj, 0, 0) == 0);
    OK(test_journal_write(&tj, 10 * TEST_SEGMENT_MSGS) == 0);
    OK(test_journal_usage(&tj, &usage) == 0);
    EXPECT_EQ_UINT64(11, usage.segments);
    test_journal_close(&tj);

    return 0;
}

/* An index without segment is removed, the other ones are kept. */
DEF_TEST(orphan_index)
{
    test_journal_t tj;
    OK(test_journal_open(&tj, 4 * TEST_SEGMENT_DISK, 0) == 0);

    journal_ctx_t *slow = test_journal_subscribe(&tj, "slow");
    OK(slow != NULL);

    OK(test_journal_write(&tj, 10 * TEST_SEGMENT_MSGS) == 0);

    test_usage_t usage;
    OK(test_journal_usage(&tj, &usage) == 0);
    OK(usage.first > 1);

    /* The subscriber creates the index of the first segment that is left. */
    test_read_t rd = {0};
    OK(test_journal_read(slow, 1, &rd) == 0);
    uint32_t log = usage.first;
    OK(test_journal_exists(&tj, log, INDEX_EXT));

    /* The one that a reader would create after its segment was removed. */
    char file[MAXPATHLEN + 16] = {0};
    journal_set_data_file(tj.writer, file, 1);
    strcat(file, INDEX_EXT);
    FILE *fh = fopen(file, "w");
    OK(fh != NULL);
    fputs("12345678", fh);
    fclose(fh);
    OK(test_journal_exists(&tj, 1, INDEX_EXT));

    OK(test_journal_write(&tj, TEST_SEGMENT_MSGS) == 0);

    OK(!test_journal_exists(&tj, 1, INDEX_EXT));
    OK(test_journal_usage(&tj, &usage) == 0);
    EXPECT_EQ_UINT64(0, usage.orphans);
    /* The segment of the subscriber was the oldest one. */
    OK(usage.first > log);
    OK(test_journal_exists(&tj, usage.first, ""));

    journal_ctx_close(slow);
    test_journal_close(&tj);

    return 0;
}

/* A writer and its subscribers in threads, like in the daemon: one of the
 * subscribers is slower than the writer and loses elements. */
#define TEST_THREADS_MSGS (200 * TEST_SEGMENT_MSGS)

typedef struct {
    journal_ctx_t *reader;
    useconds_t delay;
    atomic_bool stop;
    /* results */
    int status;
    size_t count;
    uint32_t last;
    bool ordered;
} test_thread_t;

static void *test_reader_thread(void *arg)
{
    test_thread_t *th = arg;

    th->ordered = true;

    while (true) {
        bool stop = th->stop;

        journal_id_t begin = {0};
        journal_id_t end = {0};
        int count = journal_ctx_read_interval(th->reader, &begin, &end);
        if (count < 0) {
            th->status = -1;
            break;
        }

        if (count == 0) {
            /* The writer has ended and there is nothing else to read. */
            if (stop)
                break;
            usleep(100);
            continue;
        }

        for (int i = 0; i < count; i++, JOURNAL_ID_ADVANCE(&begin)) {
            end = begin;
            journal_message_t m;
            if (journal_ctx_read_message(th->reader, &begin, &m) != 0) {
                th->status = -1;
                break;
            }
            test_msg_t msg;
            memcpy(&msg, m.mess, sizeof(msg));
            if ((th->count > 0) && (msg.seq <= th->last))
                th->ordered = false;
            th->last = msg.seq;
            th->count++;
            if (th->delay > 0)
                usleep(th->delay);
        }
        if (th->status != 0)
            break;

        if (journal_ctx_read_checkpoint(th->reader, &end) != 0) {
            th->status = -1;
            break;
        }
    }

    return NULL;
}

DEF_TEST(threads)
{
    uint64_t max_size = 6 * TEST_SEGMENT_DISK;

    test_journal_t tj;
    OK(test_journal_open(&tj, max_size, 0) == 0);

    /* Slow enough to be behind of a writer that is in a slow file system. */
    test_thread_t slow = { .delay = 1000 };
    test_thread_t fast = { .delay = 0 };

    slow.reader = test_journal_subscribe(&tj, "slow");
    OK(slow.reader != NULL);
    fast.reader = test_journal_subscribe(&tj, "fast");
    OK(fast.reader != NULL);

    pthread_t slow_thread;
    pthread_t fast_thread;
    OK(pthread_create(&slow_thread, NULL, test_reader_thread, &slow) == 0);
    OK(pthread_create(&fast_thread, NULL, test_reader_thread, &fast) == 0);

    int status = 0;
    uint64_t max_usage = 0;
    for (size_t i = 0; i < TEST_THREADS_MSGS; i++) {
        if (test_journal_write(&tj, 1) != 0)
            status = -1;
        if ((i % TEST_SEGMENT_MSGS) == 0) {
            test_usage_t usage;
            if (test_journal_usage(&tj, &usage) != 0)
                status = -1;
            if (usage.size > max_usage)
                max_usage = usage.size;
        }
    }

    slow.stop = true;
    fast.stop = true;
    pthread_join(slow_thread, NULL);
    pthread_join(fast_thread, NULL);

    EXPECT_EQ_INT(0, status);
    OK(max_usage <= max_size);

    EXPECT_EQ_INT(0, fast.status);
    OK(fast.ordered);
    EXPECT_EQ_UINT64(TEST_THREADS_MSGS - 1, fast.last);

    EXPECT_EQ_INT(0, slow.status);
    OK(slow.ordered);
    EXPECT_EQ_UINT64(TEST_THREADS_MSGS - 1, slow.last);
    OK(slow.count < TEST_THREADS_MSGS);
    printf("slow read %zu and fast read %zu of %d elements\n",
           slow.count, fast.count, (int)TEST_THREADS_MSGS);

    test_usage_t usage;
    OK(test_journal_usage(&tj, &usage) == 0);
    EXPECT_EQ_UINT64(1, usage.segments);
    EXPECT_EQ_UINT64(0, usage.orphans);

    journal_ctx_close(slow.reader);
    journal_ctx_close(fast.reader);
    test_journal_close(&tj);

    return 0;
}

int main(void)
{
    RUN_TEST(max_size);
    RUN_TEST(max_age);
    RUN_TEST(no_limits);
    RUN_TEST(open_segment);
    RUN_TEST(removed_segment);
    RUN_TEST(small_max_size);
    RUN_TEST(reopen);
    RUN_TEST(late_subscriber);
    RUN_TEST(forgotten_subscriber);
    RUN_TEST(no_subscribers);
    RUN_TEST(orphan_index);
    RUN_TEST(threads);

    END_TEST;
}
