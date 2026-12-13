#include "ncollectdctl.h"

#include "ncollectdctl/client.h"

extern char *program_name;

static int cmd_notification_append_label(label_set_t *set, char *arg)
{
    char *label = arg;
    char *eq = strchr(arg, '=');
    if (eq == NULL)
        return -1;

    size_t label_size = eq - label;
    char *value = eq + 1;
    size_t value_size = strlen(value);

    return _label_set_add(set, true, false, label, label_size, value, value_size);
}

int cmd_notification(int argc, char **argv)
{
    char unix_socket[UNIX_PATH_MAX];
    get_default_unix_socket(unix_socket);

    notification_t n = {0};

    n.severity = NOTIF_OKAY;
    n.time = DOUBLE_TO_CDTIME_T(cdtime());

    while (true) {
        int option_index = 0;
        static struct option long_options[] = {
            {"unix-socket", required_argument, 0, 'u'},
            {"name",        required_argument, 0, 'n'},
            {"label",       required_argument, 0, 'l'},
            {"annotation",  required_argument, 0, 'a'},
            {"severity",    required_argument, 0, 's'},
            {"time",        required_argument, 0, 't'},
            {"help",        no_argument,       0, 'h'},
            {0,             0,                 0,  0 }
        };

        int status = 0;

        int c = getopt_long(argc, argv, "u:n:l:a:s:t:h", long_options, &option_index);
        if (c == -1)
            break;
        switch (c) {
        case 'u':
            status = set_unix_socket(unix_socket, optarg);
            if (status != 0) {
                fprintf(stderr, "Failed to read unix socket.\n");
                return 1;
            }
            break;
        case 'n':
            if (n.name != NULL)
                free(n.name);
            n.name = strdup(optarg);
            if (n.name == NULL) {
                fprintf(stderr, "strdup failed.\n");
                return 1;
            }
            break;
        case 'l':
            status = cmd_notification_append_label(&n.label, optarg);
            if (status < 0) {

                return 1;
            }
            break;
        case 'a':
            status = cmd_notification_append_label(&n.annotation, optarg);
            if (status < 0) {
                fprintf(stderr, "Failed to append annotation.\n");
                return 1;
            }
            break;
        case 's':
            if (strcasecmp(optarg, "OKAY") == 0) {
                n.severity = NOTIF_OKAY;
            } else if (strcasecmp(optarg, "WARNING") == 0) {
                n.severity = NOTIF_WARNING;
            } else if (strcasecmp(optarg, "FAILURE") == 0) {
                n.severity = NOTIF_FAILURE;
            } else {
                fprintf(stderr, "Unknown serverity '%s'.\n", optarg);
                return 1;
            }
            break;
        case 't': {
            double timestamp = atof(optarg);
            n.time = DOUBLE_TO_CDTIME_T(timestamp);
        }   break;
        case 'h':
            fprintf(stderr, "Usage: %s notification [OPTIONS]\n\n"
                            "Send notification to the ncollectd daemon.\n\n"
                            "Available options:\n\n"
                            "    -u, --unix-socket=PATH\n"
                            "    -n, --name=NAME\n"
                            "    -l, --label=KEY=VALUE\n"
                            "    -a, --annotation=KEY=VALUE\n"
                            "    -s, --severity=OKAY|WARNING|FAILURE\n"
                            "    -t, --time=TIMESTAMP\n"
                            "    -h, --help\n", program_name);
            return 0;
            break;
        }
    }

    if (n.name == NULL) {
        fprintf(stderr, "Missing notifiaction name.\n");
        notification_reset(&n);
        return 1;
    }

    client_t *client = client_create(unix_socket);
    if (client == NULL) {
        notification_reset(&n);
        return 1;
    }

    if (n.time == 0)
        n.time = cdtime();

    int status = client_post_notification(client, &n);
    if (status != 0) {
        fprintf(stderr, "Failed to POST notification.\n");
        return 1;
    }

    notification_reset(&n);
    client_destroy(client);

    return 0;
}

