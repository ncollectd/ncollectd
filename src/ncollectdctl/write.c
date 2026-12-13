#include "ncollectdctl.h"

#include "ncollectdctl/client.h"

extern char *program_name;

int cmd_write(int argc, char **argv)
{
    char unix_socket[UNIX_PATH_MAX];
    get_default_unix_socket(unix_socket);

    char *file_data = NULL;
    while (true) {
        int option_index = 0;
        static struct option long_options[] = {
            {"unix-socket", required_argument, 0, 'u'},
            {"data",        required_argument, 0, 'd'},
            {"help",        no_argument,       0, 'h'},
            {0,             0,                 0,  0 }
        };

        int status = 0;

        int c = getopt_long(argc, argv, "u:d:h", long_options, &option_index);
        if (c == -1)
            break;
        switch (c) {
        case 'u':
            status = set_unix_socket(unix_socket, optarg);
            break;
        case 'd':
            file_data = optarg;
            break;
        case 'h':
            fprintf(stderr, "Usage: %s write [OPTION]\n\n"
                            "Send metrics to the daemon.\n\n"
                            "Available options:\n\n"
                            "  -u, --unix-socket=PATH\n"
                            "  -d, --data=FILENAME\n"
                            "  -h, --help\n", program_name);
            return 0;
            break;
        }

        if (status != 0)
            return -1;
    }

    strbuf_t buf = STRBUF_CREATE;

    FILE *fp = stdin;
    if (file_data != NULL) {
        fp = fopen(file_data, "r");
        if (fp == NULL) {
            fprintf(stderr, "Cannot open file: '%s'.\n", file_data);
            return -1;
        }
    }

    char buffer[8192];
    while (fgets(buffer, sizeof(buffer)-1, fp) != NULL) {
        strbuf_putstr(&buf, buffer);
    }

    if (fp != stdin)
        fclose(fp);

    client_t *client = client_create(unix_socket);
    if (client == NULL) {
        return -1;
    }

    int status = client_post_write(client, buf.ptr, strbuf_len(&buf));
    if (status != 0) {

    }

    client_destroy(client);
    strbuf_destroy(&buf);

    return 0;
}
