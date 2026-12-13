// SPDX-License-Identifier: GPL-2.0-only

#include "ncollectdctl.h"

#include "libmdb/mdb.h"
#include "ncollectdctl/client.h"
#include "libgraph/graph.h"


int cmd_graph(int argc, char **argv)
{
    static struct option long_options[] = {
        {"start",                    required_argument, 0, 's'},
        {"end",                      required_argument, 0, 'e'},
        {"step",                     required_argument, 0, 'S'},
        {"title",                    required_argument, 0, 't'},
        {"vertical-label",           required_argument, 0, 'v'},
        {"right-axis",               required_argument, 0, 128},
        {"right-axis-label",         required_argument, 0, 129},
        {"right-axis-formatter",     required_argument, 0, 130},
        {"right-axis-format",        required_argument, 0, 131},
        {"width",                    required_argument, 0, 'w'},
        {"height",                   required_argument, 0, 'h'},
        {"only-graph",               no_argument,       0, 'j'},
        {"full-size-mode",           no_argument,       0, 'D'},
        {"upper-limit",              required_argument, 0, 'u'},
        {"lower-limit",              required_argument, 0, 'l'},
        {"rigid",                    no_argument,       0, 'r'},
        {"allow-shrink",             no_argument,       0, 132},
        {"alt-autoscale",            no_argument,       0, 'A'},
        {"alt-autoscale-min",        no_argument,       0, 'J'},
        {"alt-autoscale-max",        no_argument,       0, 'M'},
        {"no-gridfit",               no_argument,       0, 'N'},
        {"x-grid",                   required_argument, 0, 'x'},
        {"week-fmt",                 required_argument, 0, 133},
        {"y-grid",                   required_argument, 0, 'y'},
        {"left-axis-formatter",      required_argument, 0, 134},
        {"alt-y-grid",               required_argument, 0, 'Y'},
        {"logarithmic",              no_argument,       0, 'o'},
        {"units-exponent",           required_argument, 0, 'X'},
        {"units-length",             required_argument, 0, 'L'},
        {"units",                    required_argument, 0, 135},
        {"color",                    required_argument, 0, 'c'},
        {"grid-dash",                required_argument, 0, 136},
        {"border",                   required_argument, 0, 137},
        {"dynamic-labels",           no_argument,       0, 138},
        {"font",                     required_argument, 0, 'n'},
        {"zoom",                     required_argument, 0, 139},
        {"font-render-mode",         required_argument, 0, 'R'},
        {"font-smoothing-threshold", required_argument, 0, 'B'},
        {"graph-render-mode",        required_argument, 0, 'G'},
        {"slope-mode",               required_argument, 0, 'E'},
        {"no-legend",                required_argument, 0, 'g'},
        {"legend-position",          required_argument, 0, 140},
        {"legend-direction",         required_argument, 0, 141},
        {"force-rules-legend",       no_argument,       0, 'F'},
        {"tabwidth",                 required_argument, 0, 'T'},
        {"base",                     required_argument, 0, 'b'},
        {"watermark",                required_argument, 0, 'W'},
        {"format",                   required_argument, 0, 'a'},
        {"help",                     no_argument,       0, 'H'},
        {0,                          0,                 0,  0 }
    };
    static char *optstr = "s:e:S:t:v:w:h:jDu:l:rAJMNx:y:Y:oX:L:c:n:R:B:G:E:g:FT:b:W:a:H";

#if 0
    while (true) {
        int option_index = 0;

        int c = getopt_long(argc, argv, optstr, long_options, &option_index);
fprintf(stderr, "getopt: %d %d %s\n", c, opterr, optarg);
        if (c == -1)
            break;
        if (c == '?')
            return -1;
    }

    if (optind >= argc) {

        return -1;
    }

    char *template = argv[optind];
fprintf(stderr, "template: %s\n", template);
    for (int i = optind + 1; i < argc ; i++) {
         fprintf(stderr, "template var: %s\n", argv[i]);
    }

#endif
    optind = 1;
    while (true) {
        int option_index = 0;

        int c = getopt_long(argc, argv, optstr, long_options, &option_index);
        if (c == -1)
            break;
        switch (c) {
        case 's':  //  "start",                    required_argument
            break;
        case 'e':  //  "end",                      required_argument
            break;
        case 'S':  //  "step",                     required_argument
            break;
        case 't':  //  "title",                    required_argument
            break;
        case 'v':  //  "vertical-label",           required_argument
            break;
        case 128:  //  "right-axis",               required_argument
            break;
        case 129:  //  "right-axis-label",         required_argument
            break;
        case 130:  //  "right-axis-formatter",     required_argument
            break;
        case 131:  //  "right-axis-format",        required_argument
            break;
        case 'w':  //  "width",                    required_argument
            break;
        case 'h':  //  "height",                   required_argument
            break;
        case 'j':  //  "only-graph",               no_argument
            break;
        case 'D':  //  "full-size-mode",           no_argument
            break;
        case 'u':  //  "upper-limit",              required_argument
            break;
        case 'l':  //  "lower-limit",              required_argument
            break;
        case 'r':  //  "rigid",                    no_argument
            break;
        case 132:  //  "allow-shrink",             no_argument
            break;
        case 'A':  //  "alt-autoscale",            no_argument
            break;
        case 'J':  //  "alt-autoscale-min",        no_argument
            break;
        case 'M':  //  "alt-autoscale-max",        no_argument
            break;
        case 'N':  //  "no-gridfit",               no_argument
            break;
        case 'x':  //  "x-grid",                   required_argument
            break;
        case 133:  //  "week-fmt",                 required_argument
            break;
        case 'y':  //  "y-grid",                   required_argument
            break;
        case 134:  //  "left-axis-formatter",      required_argument
            break;
        case 'Y':  //  "alt-y-grid",               required_argument
            break;
        case 'o':  //  "logarithmic",              no_argument
            break;
        case 'X':  //  "units-exponent",           required_argument
            break;
        case 'L':  //  "units-length",             required_argument
            break;
        case 135:  //  "units",                    required_argument
            break;
        case 'c':  //  "color",                    required_argument
            break;
        case 136:  //  "grid-dash",                required_argument
            break;
        case 137:  //  "border",                   required_argument
            break;
        case 138:  //  "dynamic-labels",           no_argument
            break;
        case 'n':  //  "font",                     required_argument
            break;
        case 139:  //  "zoom",                     required_argument
            break;
        case 'R':  //  "font-render-mode",         required_argument
            break;
        case 'B':  //  "font-smoothing-threshold", required_argument
            break;
        case 'G':  //  "graph-render-mode"         required_argument
            break;
        case 'E':  //  "slope-mode",               required_argument
            break;
        case 'g':  //  "no-legend",                required_argument
            break;
        case 140:  //  "legend-position",          required_argument
            break;
        case 141:  //  "legend-direction",         required_argument
            break;
        case 'F':  //  "force-rules-legend",       no_argument
            break;
        case 'T':  //  "tabwidth",                 required_argument
            break;
        case 'b':  //  "base",                     required_argument
            break;
        case 'W':  //  "watermark",                required_argument
            break;
        case 'a':  //  "format",                   required_argument
            break;
        case 'H':  //  "help"
            break;
        }
    }

    image_desc_t im;

    graph_init(&im);

    im.xsize = 500;
    im.ysize = 120;
    im.ylegend = strdup("y legend aaa");
    im.title = strdup("big title");
    im.watermark = strdup("watermark");
    im.start = 1635087890;
    im.end = 1635091490;
    im.force_scale_min = 0.0;
    im.force_scale_max = 1.0;
    im.minval = 0.0;
    im.maxval = 1.0;
//int gdes_alloc(image_desc_t *im);

    xvg_font_face_cache_t *font_face_cache = xvg_font_face_cache_create();
    xvg_font_face_cache_load_sys(font_face_cache);

    graph_size_location(&im, font_face_cache, 1);

    xvg_surface_t* surface = xvg_surface_image_create(im.ximg * im.zoom, im.yimg * im.zoom);
    xvg_canvas_t* canvas = xvg_canvas_create(surface);
    xvg_canvas_set_font_face_cache(canvas, font_face_cache);

    graph_paint(&im, canvas);
    graph_free(&im);

//    xvg_surface_write_to_png(surface, "graph.png");
    xvg_surface_write_to_sixel(surface, "graph.sixel");
    xvg_canvas_destroy(canvas);
    xvg_surface_destroy(surface);

    return 0;
}
