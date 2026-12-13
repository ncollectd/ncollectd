#include "ncollectdctl.h"

#include "ncollectdctl/client.h"

typedef enum {
    CMD_PLUGINS_READERS,
    CMD_PLUGINS_WRITERS,
    CMD_PLUGINS_LOGGERS,
    CMD_PLUGINS_NOTIFICATORS,
} cmd_plugins_t;

extern char *program_name;

static int cmd_plugins(cmd_plugins_t kind, int argc, char **argv)
{
    char *plugin_name = NULL;
    switch (kind) {
    case CMD_PLUGINS_READERS:
        plugin_name = "readers";
        break;
    case CMD_PLUGINS_WRITERS:
        plugin_name = "writers";
        break;
    case CMD_PLUGINS_LOGGERS:
        plugin_name = "loggers";
        break;
    case CMD_PLUGINS_NOTIFICATORS:
        plugin_name = "notificators";
        break;
    }

    output_format_t fmt = {0};
    get_default_output_format(&fmt);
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
            status = set_output_format(&fmt, optarg);
            break;
        case 'h':
            fprintf(stderr, "Usage: %s %s [OPTION]\n\n"
                            "List plugins with the read callback.\n\n"
                            "Available options:\n\n"
                            "  -u, --unix-socket=PATH \n"
                            "  -o, --output=FORMAT \n"
                            "  -h, --help\n", program_name, plugin_name);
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

    strlist_t *list = NULL;

    switch (kind){
    case CMD_PLUGINS_READERS:
        list = client_get_plugins_readers(client);
        break;
    case CMD_PLUGINS_WRITERS:
        list = client_get_plugins_writers(client);
        break;
    case CMD_PLUGINS_LOGGERS:
        list = client_get_plugins_loggers(client);
        break;
    case CMD_PLUGINS_NOTIFICATORS:
        list = client_get_plugins_notificators(client);
        break;
    }

    if (list == NULL) {
        client_destroy(client);
        return -1;
    }

    strbuf_t buf = STRBUF_CREATE;

    int status = 0;

    switch (fmt.output_format) {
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
        switch (kind){
        case CMD_PLUGINS_READERS:
            status = mdb_strlist_to_table(list, fmt.table_style, &buf, "READERS");
            break;
        case CMD_PLUGINS_WRITERS:
            status = mdb_strlist_to_table(list, fmt.table_style, &buf, "WRITERS");
            break;
        case CMD_PLUGINS_LOGGERS:
            status = mdb_strlist_to_table(list, fmt.table_style, &buf, "LOGGERS");
            break;
        case CMD_PLUGINS_NOTIFICATORS:
            status = mdb_strlist_to_table(list, fmt.table_style, &buf, "NOTIFICATORS");
            break;
        }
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

int cmd_readers(int argc, char **argv)
{
    return cmd_plugins(CMD_PLUGINS_READERS, argc, argv);
}

int cmd_writers(int argc, char **argv)
{
    return cmd_plugins(CMD_PLUGINS_WRITERS, argc, argv);
}

int cmd_loggers(int argc, char **argv)
{
    return cmd_plugins(CMD_PLUGINS_LOGGERS, argc, argv);
}

int cmd_notifiers(int argc, char **argv)
{
    return cmd_plugins(CMD_PLUGINS_NOTIFICATORS, argc, argv);
}
