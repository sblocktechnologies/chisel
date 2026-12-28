/* main.c: the command line. No command starts the app. */
#include "kernel.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/param.h>
#include <unistd.h>

static const char usage[] =
    "usage: chisel [--safe]                 open the terminal (--safe: stock surface)\n"
    "       chisel reload [-m \"message\"]    build, check, swap in and commit the surface\n"
    "       chisel update [--claude]        merge the app's new stock surface (--claude: resolves conflicts)\n"
    "       chisel update --status | --abort | --skip\n"
    "       chisel screen                   print the visible screen as text\n"
    "       chisel screenshot <out.png>     save what the window shows\n"
    "       chisel status                   describe the running app\n"
    "       chisel type <text>              type text (a newline is Enter)\n"
    "       chisel key <spec>...            press keys: a, enter, ctrl-c, cmd-k, shift-up\n"
    "       chisel shortcuts                list what keys and mouse do, from the `shortcuts` file\n"
    "       chisel check <surface.dylib>    run the contracts on a surface\n"
    "       chisel render <surface.dylib> <bytes> <out.png> [cols rows]\n"
    "Exit codes: 0 ok, 1 failed, 2 wrong usage, 3 Chisel is not running.\n"
    "CHISEL_HOME selects another directory than ~/.chisel.\n"
    /* For testing the app itself: keycode <n> [mods], gpushot <out.png>,
     * menus [click <menu> <item> | sheet <out.png>] */;

static int bad_usage(void) { fputs(usage, stderr); return 2; }

int main(int argc, char **argv) {
    const char *cmd = argc > 1 ? argv[1] : NULL;
    kernel_init();
    if (!cmd || cmd[0] == '-') {
        bool safe = false;
        for (int i = 1; i < argc; i++) {
            if (!strcmp(argv[i], "--safe")) safe = true;
            if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) { fputs(usage, stdout); return 0; }
            if (!strcmp(argv[i], "--version")) { puts("chisel " CHISEL_VERSION); return 0; }
        }
        return gui_main(safe);
    }
    if (!strcmp(cmd, "shortcuts") && argc == 2) return cmd_shortcuts();
    if (!strcmp(cmd, "menus")) return control_client(argc - 1, argv + 1, 15);
    if (!strcmp(cmd, "check")) return argc == 3 ? cmd_check(argv[2]) : bad_usage();
    if (!strcmp(cmd, "render")) {
        if (argc != 5 && argc != 7) return bad_usage();
        int cols = argc == 7 ? atoi(argv[5]) : 80, rows = argc == 7 ? atoi(argv[6]) : 24;
        if (cols < 2 || rows < 2 || cols > 1000 || rows > 1000) return bad_usage();
        return cmd_render(argv[2], argv[3], argv[4], cols, rows);
    }
    if (!strcmp(cmd, "reload")) {
        char *req[] = {"reload", "Reload"};
        if (argc == 4 && !strcmp(argv[2], "-m")) req[1] = argv[3];
        else if (argc != 2) return bad_usage();
        return control_client(2, req, 600);
    }
    if (!strcmp(cmd, "update") && argc <= 3) return control_client(argc - 1, argv + 1, 600);
    if (!strcmp(cmd, "screenshot") || !strcmp(cmd, "gpushot")) {
        if (argc != 3) return bad_usage();
        char cwd[MAXPATHLEN]; /* the app has another working directory */
        char *path = argv[2][0] == '/' ? argv[2] : strf("%s/%s", getcwd(cwd, sizeof cwd), argv[2]);
        return control_client(2, (char *[]){argv[1], path}, 15);
    }
    if ((!strcmp(cmd, "screen") || !strcmp(cmd, "status")) && argc == 2) return control_client(1, argv + 1, 15);
    if ((!strcmp(cmd, "type") || !strcmp(cmd, "key") || !strcmp(cmd, "keycode")) && argc > 2)
        return control_client(argc - 1, argv + 1, 15);
    return bad_usage();
}
