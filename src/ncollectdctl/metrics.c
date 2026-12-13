#include "ncollectdctl.h"
#include "client.h"

extern char *program_name;

int cmd_series(int argc, char **argv)
{
    output_format_t output_format = {0};
    get_default_output_format(&output_format);
    char unix_socket[UNIX_PATH_MAX];
    get_default_unix_socket(unix_socket);

    while (true) {
        int option_index = 0;
        static struct option long_options[] = {
            {"unix-socket", required_argument, 0, 'u'},
            {"match",       required_argument, 0, 'm'},
            {"output",      required_argument, 0, 'o'},
            {"help",        no_argument,       0, 'h'},
            {0,             0,                 0,  0 }
        };

        int status = 0;

        int c = getopt_long(argc, argv, "u:m:o:h", long_options, &option_index);
        if (c == -1)
            break;
        switch (c) {
        case 'u':
            status = set_unix_socket(unix_socket, optarg);
            break;
        case 'm':
            break;
        case 'o':
            status = set_output_format(&output_format, optarg);
            break;
        case 'h':
            fprintf(stderr, "Usage: %s write [OPTION]\n\n"
                            "Show series.\n\n"
                            "Available options:\n\n"
                            "  -u, --unix-socket=PATH \n"
                            "  -m, --match=MATCH \n"
                            "  -o, --output=FORMAT \n"
                            "  -h, --help\n", program_name);
            return 0;
            break;
        }

        if (status != 0)
            return -1;
    }

    client_t *client = client_create(unix_socket);
    if (client == NULL) {
        return -1;
    }

    mdb_series_list_t *list = client_get_series(client);
    if (list == NULL) {
        client_destroy(client);
        return -1;
    }

    strbuf_t buf = STRBUF_CREATE;

    int status = 0;

    switch (output_format.output_format) {
    case OUTPUT_FORMAT_TXT:
        status = mdb_series_list_to_text(list, &buf);
        break;
    case OUTPUT_FORMAT_JSON:
        status = mdb_series_list_to_json(list, &buf, false);
        break;
    case OUTPUT_FORMAT_JSON_PRETTY:
        status = mdb_series_list_to_json(list, &buf, true);
        break;
    case OUTPUT_FORMAT_YAML:
        status = mdb_series_list_to_yaml(list, &buf);
        break;
    case OUTPUT_FORMAT_TABLE:
        status = mdb_series_list_to_table(list, output_format.table_style, &buf);
        break;
    }

    if (status != 0) {
        mdb_series_list_free(list);
        client_destroy(client);
        strbuf_destroy(&buf);
        return -1;
    }

    size_t ret = fwrite(buf.ptr, 1, strbuf_len(&buf), stdout);
    if (ret != strbuf_len(&buf)) {
    }

    mdb_series_list_free(list);
    client_destroy(client);
    strbuf_destroy(&buf);

    return 0;
}

int cmd_families(int argc, char **argv)
{
    output_format_t output_format = {0};
    get_default_output_format(&output_format);
    char unix_socket[UNIX_PATH_MAX];
    get_default_unix_socket(unix_socket);

    while (true) {
        int option_index = 0;
        static struct option long_options[] = {
            {"unix-socket", required_argument, 0, 'u'},
            {"match",  required_argument, 0, 'm'},
            {"output", required_argument, 0, 'o'},
            {"help",   no_argument,       0, 'h'},
            {0,        0,                 0,  0 }
        };

        int status = 0;

        int c = getopt_long(argc, argv, "u:m:o:h", long_options, &option_index);
        if (c == -1)
            break;
        switch (c) {
        case 'u':
            status = set_unix_socket(unix_socket, optarg);
            break;
        case 'm':
            printf("option m with value '%s'\n", optarg);
            break;
        case 'o':
            status = set_output_format(&output_format, optarg);
            break;
        case 'h':
            fprintf(stderr, "Usage: %s write [OPTION]\n\n"
                            "Show family metrics.\n\n"
                            "Available options:\n\n"
                            "  -u, --unix-socket=PATH \n"
                            "  -m, --match=MATCH \n"
                            "  -o, --output=FORMAT \n"
                            "  -h, --help\n", program_name);
            return 0;
            break;
        }

        if (status != 0)
            return -1;
    }

    client_t *client = client_create(unix_socket);
    if (client == NULL) {
        return -1;
    }

    mdb_family_metric_list_t *list = client_get_family_metrics(client);
    if (list == NULL) {
        client_destroy(client);
        return -1;
    }

    strbuf_t buf = STRBUF_CREATE;

    int status = 0;

    switch (output_format.output_format) {
    case OUTPUT_FORMAT_TXT:
        status = mdb_family_metric_list_to_text(list, &buf);
        break;
    case OUTPUT_FORMAT_JSON:
        status = mdb_family_metric_list_to_json(list, &buf, false);
        break;
    case OUTPUT_FORMAT_JSON_PRETTY:
        status = mdb_family_metric_list_to_json(list, &buf, true);
        break;
    case OUTPUT_FORMAT_YAML:
        status = mdb_family_metric_list_to_yaml(list, &buf);
        break;
    case OUTPUT_FORMAT_TABLE:
        status = mdb_family_metric_list_to_table(list, output_format.table_style, &buf);
        break;
    }

    if (status != 0) {
        mdb_family_metric_list_free(list);
        client_destroy(client);
        strbuf_destroy(&buf);
        return -1;
    }

    size_t ret = fwrite(buf.ptr, 1, strbuf_len(&buf), stdout);
    if (ret != strbuf_len(&buf)) {
    }

    mdb_family_metric_list_free(list);
    client_destroy(client);
    strbuf_destroy(&buf);

    return 0;
}

int cmd_metrics(int argc, char **argv)
{
    output_format_t output_format = {0};
    get_default_output_format(&output_format);
    char unix_socket[UNIX_PATH_MAX];
    get_default_unix_socket(unix_socket);

    while (true) {
        int option_index = 0;
        static struct option long_options[] = {
            {"unix-socket", required_argument, 0, 'u'},
            {"output",      required_argument, 0, 'o'},
            {"help",        no_argument,       0, 'h'},
            {0,             0,                 0,  0 }
        };

        int status = 0;

        int c = getopt_long(argc, argv, "u:o:h", long_options, &option_index);
        if (c == -1)
            break;
        switch (c) {
        case 'u':
            status = set_unix_socket(unix_socket, optarg);
            break;
        case 'o':
            status = set_output_format(&output_format, optarg);
            break;
        case 'h':
            fprintf(stderr, "Usage: %s labels [OPTION] <metric>\n\n"
                            "Show metrics.\n\n"
                            "Available options:\n\n"
                            "  -u, --unix-socket=PATH \n"
                            "  -o, --output=FORMAT \n"
                            "  -h, --help\n", program_name);
            break;
        }

        if (status != 0)
            return -1;
    }

    client_t *client = client_create(unix_socket);
    if (client == NULL) {
        return -1;
    }

    strlist_t *list = client_get_metrics(client);
    if (list == NULL) {
        client_destroy(client);
        return -1;
    }

    strbuf_t buf = STRBUF_CREATE;

    int status = 0;

    switch (output_format.output_format) {
    case OUTPUT_FORMAT_TXT:
        status = mdb_strlist_to_text(list, &buf);
        break;
    case OUTPUT_FORMAT_JSON:
        status = mdb_strlist_to_json(list, &buf, false);
        break;
    case OUTPUT_FORMAT_JSON_PRETTY:
        status = mdb_strlist_to_json(list, &buf, true);
        break;
    case OUTPUT_FORMAT_YAML:
        status = mdb_strlist_to_yaml(list, &buf);
        break;
    case OUTPUT_FORMAT_TABLE:
        status = mdb_strlist_to_table(list, output_format.table_style, &buf, "METRICS");
        break;
    }

    if (status != 0) {
        strlist_free(list);
        client_destroy(client);
        strbuf_destroy(&buf);
        return -1;
    }

    size_t ret = fwrite(buf.ptr, 1, strbuf_len(&buf), stdout);
    if (ret != strbuf_len(&buf)) {
    }

    strlist_free(list);
    client_destroy(client);
    strbuf_destroy(&buf);

    return 0;
}

int cmd_labels(int argc, char **argv)
{
    output_format_t output_format = {0};
    get_default_output_format(&output_format);
    char unix_socket[UNIX_PATH_MAX];
    get_default_unix_socket(unix_socket);

    while (true) {
        int option_index = 0;
        static struct option long_options[] = {
            {"unix-socket", required_argument, 0, 'u'},
            {"output",      required_argument, 0, 'o'},
            {"help",        no_argument,       0, 'h'},
            {0,             0,                 0,  0 }
        };

        int status = 0;

        int c = getopt_long(argc, argv, "u:o:h", long_options, &option_index);
        if (c == -1)
            break;
        switch (c) {
        case 'u':
            status = set_unix_socket(unix_socket, optarg);
            break;
        case 'o':
            status = set_output_format(&output_format, optarg);
            break;
        case 'h':
            fprintf(stderr, "Usage: %s labels [OPTION] <metric>\n\n"
                            "Show labels used by metric.\n\n"
                            "Available options:\n\n"
                            "  -u, --unix-socket=PATH \n"
                            "  -o, --output=FORMAT \n"
                            "  -h, --help\n", program_name);
            break;
        }

        if (status != 0)
            return -1;
    }

    if ((optind + 1) != argc) {
        fprintf(stderr, "%s: missing metric name\n", argv[0]);
        return -1;
    }
    // FIXME
    char *metric = argv[optind];

    client_t *client = client_create(unix_socket);
    if (client == NULL) {
        return -1;
    }

    strlist_t *list = client_get_metric_labels(client, metric);
    if (list == NULL) {
        client_destroy(client);
        return -1;
    }

    strbuf_t buf = STRBUF_CREATE;

    int status = 0;

    switch (output_format.output_format) {
    case OUTPUT_FORMAT_TXT:
        status = mdb_strlist_to_text(list, &buf);
        break;
    case OUTPUT_FORMAT_JSON:
        status = mdb_strlist_to_json(list, &buf, false);
        break;
    case OUTPUT_FORMAT_JSON_PRETTY:
        status = mdb_strlist_to_json(list, &buf, true);
        break;
    case OUTPUT_FORMAT_YAML:
        status = mdb_strlist_to_yaml(list, &buf);
        break;
    case OUTPUT_FORMAT_TABLE:
        status = mdb_strlist_to_table(list, output_format.table_style, &buf, "LABELS");
        break;
    }

    if (status != 0) {
        strlist_free(list);
        client_destroy(client);
        strbuf_destroy(&buf);
        return -1;
    }

    size_t ret = fwrite(buf.ptr, 1, strbuf_len(&buf), stdout);
    if (ret != strbuf_len(&buf)) {
    }

    strlist_free(list);
    client_destroy(client);
    strbuf_destroy(&buf);

    return 0;
}

int cmd_label_values(int argc, char **argv)
{
    output_format_t output_format = {0};
    get_default_output_format(&output_format);
    char unix_socket[UNIX_PATH_MAX];
    get_default_unix_socket(unix_socket);

    while (true) {
        int option_index = 0;
        static struct option long_options[] = {
            {"unix-socket", required_argument, 0, 'u'},
            {"output",      required_argument, 0, 'o'},
            {"help",        no_argument,       0, 'h'},
            {0,             0,                 0,  0 }
        };

        int status = 0;

        int c = getopt_long(argc, argv, "o:h", long_options, &option_index);
        if (c == -1)
            break;
        switch (c) {
        case 'u':
            status = set_unix_socket(unix_socket, optarg);
            break;
        case 'o':
            status = set_output_format(&output_format, optarg);
            break;
        case 'h':
            fprintf(stderr, "Usage: %s label-values [OPTION] <metric> <label>\n\n"
                            "Show label values of metric label.\n\n"
                            "Available options:\n\n"
                            "  -u, --unix-socket=PATH \n"
                            "  -o, --output=FORMAT \n"
                            "  -h, --help\n", program_name);
            break;
        }

        if (status != 0)
            return -1;
    }

    if ((optind + 2) != argc) {
        fprintf(stderr, "%s: missing metric name\n", argv[0]);
        return -1;
    }
    // FIXME
    char *metric = argv[optind];
    char *label = argv[optind+1];

    client_t *client = client_create(unix_socket);
    if (client == NULL) {
        return -1;
    }

    strlist_t *list = client_get_metric_label_values(client, metric, label);
    if (list == NULL) {
        client_destroy(client);
        return -1;
    }

    strbuf_t buf = STRBUF_CREATE;

    int status = 0;

    switch (output_format.output_format) {
    case OUTPUT_FORMAT_TXT:
        status = mdb_strlist_to_text(list, &buf);
        break;
    case OUTPUT_FORMAT_JSON:
        status = mdb_strlist_to_json(list, &buf, false);
        break;
    case OUTPUT_FORMAT_JSON_PRETTY:
        status = mdb_strlist_to_json(list, &buf, true);
        break;
    case OUTPUT_FORMAT_YAML:
        status = mdb_strlist_to_yaml(list, &buf);
        break;
    case OUTPUT_FORMAT_TABLE:
        status = mdb_strlist_to_table(list, output_format.table_style, &buf, label);
        break;
    }

    if (status != 0) {
        strlist_free(list);
        client_destroy(client);
        strbuf_destroy(&buf);
        return -1;
    }

    size_t ret = fwrite(buf.ptr, 1, strbuf_len(&buf), stdout);
    if (ret != strbuf_len(&buf)) {

    }

    strlist_free(list);
    client_destroy(client);
    strbuf_destroy(&buf);

    return 0;
}

