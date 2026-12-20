// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "libtest/testing.h"
#include "libconfig/config.h"

extern void module_register(void);

#define ROOT "src/plugins/filecount/test01/root"

static int test_config(char *config)
{
    config_item_t *ci = config_parse_buffer(config, strlen(config));
    CHECK_NOT_NULL(ci);
    int status = plugin_test_config(ci);
    config_free(ci);
    return status;
}

DEF_TEST(invalid)
{
    EXPECT_EQ_INT(1, test_config("directory \"" ROOT "\" {\n"
                                 "    metric-files-count x\n"
                                 "    expr \"sise > 10\"\n"
                                 "}\n") != 0);
    return 0;
}

DEF_TEST(test01)
{
    static char config[] =
        "directory \"" ROOT "\" {\n"
        "    metric-files-count files\n"
        "}\n"
        "directory \"" ROOT "\" {\n"
        "    metric-files-count files_executable\n"
        "    expr \"mode & 0111 != 0\"\n"
        "}\n"
        "directory \"" ROOT "\" {\n"
        "    metric-files-count files_not_executable\n"
        "    expr \"mode & ~0111 == mode\"\n"
        "}\n"
        "directory \"" ROOT "\" {\n"
        "    metric-files-count files_script\n"
        "    expr \"type == 'f' && name =~ '[.](sh|py)$'\"\n"
        "}\n"
        "directory \"" ROOT "\" {\n"
        "    metric-files-count files_name\n"
        "    expr \"name in ['a.sh', 'data', 'other'] && endswith(path, name)\"\n"
        "}\n"
        "directory \"" ROOT "\" {\n"
        "    metric-files-size files_big_bytes\n"
        "    expr \"size >= 2k && mtime <= now && links == 1\"\n"
        "}\n";

    config_item_t *ci = config_parse_buffer(config, strlen(config));
    CHECK_NOT_NULL(ci);
    EXPECT_EQ_INT(0, plugin_test_do_read(NULL, NULL, ci,
                                         "src/plugins/filecount/test01/expect.txt"));
    config_free(ci);
    return 0;
}

int main(void)
{
    module_register();

    RUN_TEST(invalid);
    RUN_TEST(test01);

    END_TEST;
}
