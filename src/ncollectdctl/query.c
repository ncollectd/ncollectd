#include "ncollectdctl.h"

#include "ncollectdctl/client.h"

extern char *program_name;

int cmd_query(int argc, char **argv)
{
    char *qtime = NULL;

    output_format_t output_format = {0};
    get_default_output_format(&output_format);
    char unix_socket[UNIX_PATH_MAX];
    get_default_unix_socket(unix_socket);

    while (true) {
        int status = 0;
        int option_index = 0;
        static struct option long_options[] = {
            {"unix-socket", required_argument, 0, 'u'},
            {"output",      required_argument, 0, 'o'},
            {"time",        required_argument, 0, 't'},
            {"help",        no_argument,       0, 'h'},
            {0,             0,                 0,  0 }
        };

        int c = getopt_long(argc, argv, "u:o:t:h", long_options, &option_index);
        if (c == -1)
            break;
        switch (c) {
        case 'u':
            status = set_unix_socket(unix_socket, optarg);
            break;
        case 'o':
            status = set_output_format(&output_format, optarg);
            break;
        case 't':
            if (qtime != NULL)
                free(qtime);
            qtime = strdup(optarg);
            break;
        case 'h':
            fprintf(stderr, "Usage: %s query [OPTIONS] <query>\n\n"
                            "Evaluate query.\n\n"
                            "Available options:\n\n"
                            "  -u, --unix-socket=PATH\n"
                            "  -o, --output=FORMAT\n"
                            "  -t, --time=TIMESTAMP\n"
                            "  -h, --help\n", program_name);
            return 0;
            break;
        }

        if (status != 0)
            break;
    }

    if ((optind + 1) != argc) {
        fprintf(stderr, "%s: missing query\n", argv[0]);
        return -1;
    }
    char *query= argv[optind];

    client_t *client = client_create(unix_socket);
    if (client == NULL) {
        return -1;
    }

    mdb_values_list_t *vl = client_post_query(client, query, qtime);
    if (vl == NULL) {
        client_destroy(client);
        return -1;
    }

    strbuf_t buf = STRBUF_CREATE;

    int status = 0;

    switch (output_format.output_format) {
    case OUTPUT_FORMAT_TXT:
        status = mdb_values_list_to_text(vl, &buf);
        break;
    case OUTPUT_FORMAT_JSON:
        status = mdb_values_list_to_json(vl, &buf, false);
        break;
    case OUTPUT_FORMAT_JSON_PRETTY:
        status = mdb_values_list_to_json(vl, &buf, true);
        break;
    case OUTPUT_FORMAT_YAML:
        status = mdb_values_list_to_yaml(vl, &buf);
        break;
    case OUTPUT_FORMAT_TABLE:
        status = mdb_values_list_to_table(vl, output_format.table_style, &buf);
        break;
    }

    if (status != 0) {
        mdb_values_list_free(vl);
        client_destroy(client);
        strbuf_destroy(&buf);
        return -1;
    }

    size_t ret = fwrite(buf.ptr, 1, strbuf_len(&buf), stdout);
    if (ret != strbuf_len(&buf)) {
        // FIXME
    }

    mdb_values_list_free(vl);
    client_destroy(client);
    strbuf_destroy(&buf);

    return 0;
}

int cmd_query_range(int argc, char **argv)
{
    char *start = NULL;
    char *end = NULL;
    char *step = NULL;

    output_format_t output_format = {0};
    get_default_output_format(&output_format);
    char unix_socket[UNIX_PATH_MAX];
    get_default_unix_socket(unix_socket);

    while (true) {
        int option_index = 0;
        static struct option long_options[] = {
            {"unix-socket", required_argument, 0, 'u'},
            {"output",      required_argument, 0, 'o'},
            {"start",       required_argument, 0, 's'},
            {"end",         required_argument, 0, 'e'},
            {"step",        required_argument, 0, 'S'},
            {"help",        no_argument,       0, 'h'},
            {0,             0,                 0,  0 }
        };

        int status = 0;

        int c = getopt_long(argc, argv, "u:o:s:e:S:h", long_options, &option_index);
        if (c == -1)
            break;

        switch (c) {
        case 'u':
            status = set_unix_socket(unix_socket, optarg);
            if (status < 0) {
            }
            break;
        case 'o':
            status = set_output_format(&output_format, optarg);
            if (status < 0) {
            }
            break;
        case 's':
            if (start != NULL)
                free(start);
            start = strdup(optarg);
            break;
        case 'e':
            if (end != NULL)
                free(end);
            end = strdup(optarg);
            break;
        case 'S':
            if (step != NULL)
                free(step);
            step = strdup(optarg);
            break;
        case 'h':
            fprintf(stderr, "Usage: %s query-range [OPTIONS] <query>\n\n"
                            "Evaluate query in a time range.\n\n"
                            "Available options:\n\n"
                            "  -u, --unix-socket=PATH\n"
                            "  -o, --output=FORMAT\n"
                            "  -s, --start=TIMESTAMP\n"
                            "  -e, --end=TIMESTAMP\n"
                            "  -S, --step=SECONDS\n"
                            "  -h, --help\n", program_name);
            return 0;
            break;
        }

        if (status != 0)
            return -1;
    }

    if ((optind + 1) != argc) {
        fprintf(stderr, "%s: missing query\n", argv[0]);
        return -1;
    }
    char *query= argv[optind];

    client_t *client = client_create(unix_socket);
    if (client == NULL) {
        return -1;
    }
    
    if ((start == NULL) && (end != NULL)) {
        fprintf(stderr, "%s: missing start time\n", argv[0]);
        return -1;
    } else if ((start != NULL) && end == NULL) {
        fprintf(stderr, "%s: missing end time\n", argv[0]);
        return -1;
    }

    mdb_values_list_t *vl = client_post_query_range(client, query, start, end, step);
    if (vl == NULL) {
        client_destroy(client);
        return -1;
    }

    strbuf_t buf = STRBUF_CREATE;

    int status = 0;

    switch (output_format.output_format) {
    case OUTPUT_FORMAT_TXT:
        status = mdb_values_list_to_text(vl, &buf);
        break;
    case OUTPUT_FORMAT_JSON:
        status = mdb_values_list_to_json(vl, &buf, false);
        break;
    case OUTPUT_FORMAT_JSON_PRETTY:
        status = mdb_values_list_to_json(vl, &buf, true);
        break;
    case OUTPUT_FORMAT_YAML:
        status = mdb_values_list_to_yaml(vl, &buf);
        break;
    case OUTPUT_FORMAT_TABLE:
        status = mdb_values_list_to_table(vl, output_format.table_style, &buf);
        break;
    }

    if (status != 0) {
        mdb_values_list_free(vl);
        client_destroy(client);
        strbuf_destroy(&buf);
        return -1;
    }

    size_t ret = fwrite(buf.ptr, 1, strbuf_len(&buf), stdout);
    if (ret != strbuf_len(&buf)) {
    }

    mdb_values_list_free(vl);
    client_destroy(client);
    strbuf_destroy(&buf);

    return 0;
}

