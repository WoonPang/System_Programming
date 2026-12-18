#include "fic.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

volatile sig_atomic_t interrupted;

static void on_interrupt(int signum)
{
    (void)signum;
    interrupted = 1;
}

static char *directory(const char *arg)
{
    char *path = realpath(arg, NULL);
    if (!path) {
        path_error(arg, errno);
        return NULL;
    }
    struct stat st;
    if (stat(path, &st) < 0) {
        path_error(arg, errno);
    } else if (S_ISDIR(st.st_mode)) {
        return path;
    } else {
        path_error(arg, ENOTDIR);
    }
    free(path);
    return NULL;
}

int parse_args(int argc, char **argv, struct options *out)
{
    if (argc != 4 || (strcmp(argv[1], "init") && strcmp(argv[1], "check"))) {
        fprintf(stderr, "Usage: %s init|check TARGET_DIR STATE_DIR\n", argv[0]);
        return FIC_ERROR;
    }
    out->command = !strcmp(argv[1], "init") ? INIT : CHECK;
    out->root = directory(argv[2]);
    if (!out->root)
        return FIC_ERROR;
    out->state = directory(argv[3]);
    if (!out->state)
        return FIC_ERROR;

    size_t length = strlen(out->root);
    if (!strcmp(out->root, "/") ||
        (!strncmp(out->state, out->root, length) &&
         (out->state[length] == '/' || out->state[length] == '\0'))) {
        fputs("ERROR state directory must be outside the target directory\n", stderr);
        return FIC_ERROR;
    }
    return 0;
}

static int configure_signals(void)
{
    struct sigaction action = {0};
    sigemptyset(&action.sa_mask);
    action.sa_handler = on_interrupt;
    if (sigaction(SIGINT, &action, NULL) < 0)
        return -1;
    action.sa_handler = SIG_IGN;
    return sigaction(SIGPIPE, &action, NULL);
}

static int run_command(const struct options *opt, int lock)
{
    struct entries baseline = {0};
    struct entries current = {0};
    char *path = join_path(opt->state, "baseline.tsv");
    if (!path) {
        path_error(opt->state, errno);
        return FIC_ERROR;
    }
    int status = opt->command == INIT ? require_new_baseline(path) :
                 load_baseline(path, opt->root, &baseline);
    free(path);
    if (status == 0)
        status = collect_scan(opt->root, lock, &current);
    if (status == 0 && opt->command == INIT) {
        status = save_baseline(opt, &current);
        if (status == 0) {
            char summary[64];
            int len = snprintf(summary, sizeof summary, "BASELINE %zu files\n", current.count);
            if (len < 0 || (size_t)len >= sizeof summary) {
                path_error("stdout", EOVERFLOW);
                status = FIC_ERROR;
            } else if (write_all(STDOUT_FILENO, summary, (size_t)len) < 0) {
                path_error("stdout", errno);
                status = FIC_ERROR;
            }
        }
    } else if (status == 0) {
        struct report report;
        status = compare_entries(&baseline, &current, &report);
        if (status == 0)
            status = publish_report(opt->state, &report);
        if (status == 0 && (report.counts[ADDED] || report.counts[DELETED] ||
                            report.counts[MODIFIED]))
            status = 1;
    }
    free_entries(&baseline);
    free_entries(&current);
    return status;
}

int main(int argc, char **argv)
{
    if (configure_signals() < 0) {
        path_error("sigaction", errno);
        return 2;
    }
    struct options opt = {0};
    int status = parse_args(argc, argv, &opt);
    if (status == 0) {
        int lock = acquire_lock(opt.state);
        if (lock < 0)
            status = FIC_ERROR;
        else {
            status = run_command(&opt, lock);
            close(lock);
        }
    }
    free(opt.root);
    free(opt.state);
    if (status == FIC_CANCELLED || (status < 0 && interrupted)) {
        fputs("CANCELLED\n", stderr);
        return 130;
    }
    return status < 0 ? 2 : status;
}
