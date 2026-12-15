/* Host test for the logger's rotation of the previous run's log
 * (source/log.c, rotate_previous).
 *
 * Build 117 logs: every log began "[LOG] previous run: failed", the
 * failure-keyword scan matched that line, so every run after one
 * failure was "failed" too, and each boot moved a clean log over
 * log_crash.txt. Seven runs that did log an error lost their logs.
 *
 * Checks, in a scratch folder (paths are "sdmc:/3ds/black2_3ds/..."
 * relative to it):
 *   1. a run that logs an error is kept as log_crash.txt, with its
 *      error line marked "ERROR:";
 *   2. the clean run after it (whose own log says "previous run:
 *      failed") goes to log_prev.txt and leaves log_crash.txt alone;
 *   3. a log that really mentions a failure is still kept as
 *      log_crash.txt.
 *
 *   gcc -O2 -DBLACK2 -DPBW2_BUILD_COMMIT=\"host\" -In3ds/tests/log_rotate -In3ds/include -In3ds \
 *       n3ds/tests/log_rotate.c -o /tmp/log_rotate
 *   cd "$(mktemp -d)" && /tmp/log_rotate | grep -E "^(ok|FAIL|all|some)" */
#include "../source/log.c"

#include <unistd.h>

static int s_fail;

static void check(int ok, const char *what) {
    printf("%s: %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) s_fail = 1;
}

static int file_has(const char *name, const char *text) {
    char path[128], line[512];
    path_of(path, sizeof path, name);
    FILE *fp = fopen(path, "r");
    if (!fp) return 0;
    int found = 0;
    while (fgets(line, sizeof line, fp))
        if (strstr(line, text)) found = 1;
    fclose(fp);
    return found;
}

static void run(const char *note, int error) {
    Log_Init();
    Log_Line("3DS", "%s", note);
    if (error) Log_Error("TEST", "something went wrong");
    Log_Close();
}

static void write_cfg(void) {
    char path[128];
    path_of(path, sizeof path, "logger.cfg");
    FILE *fp = fopen(path, "w");
    if (fp) {
        fputs("mode=verbose\n", fp);
        fclose(fp);
    }
}

int main(void) {
    mkdir("sdmc:", 0777);
    mkdir("sdmc:/3ds", 0777);
    mkdir(PBW2_SD_DIR, 0777);
    write_cfg(); /* verbose, like the hardware logs, so the [LOG] line is written */

    run("run one", 0);
    run("run two, logs an error", 1);
    run("run three, clean", 0); /* rotates run two */
    check(file_has("log_crash.txt", "run two, logs an error"), "the run with an error is kept as log_crash.txt");
    check(file_has("log_crash.txt", "[TEST] ERROR: something went wrong"), "its error line says ERROR");
    check(file_has("log.txt", "[LOG] previous run: failed"), "the next run's log reports the failure");

    run("run four, clean", 0); /* rotates run three */
    check(file_has("log_crash.txt", "run two, logs an error"), "the clean run after it leaves log_crash.txt alone");
    check(file_has("log_prev.txt", "run three, clean"), "and goes to log_prev.txt");
    check(file_has("log.txt", "[LOG] previous run: clean"), "and is reported clean");

    run("run five, clean", 0); /* rotates run four */
    check(file_has("log_crash.txt", "run two, logs an error"), "a second clean run leaves log_crash.txt alone");
    check(file_has("log_prev.txt", "run four, clean"), "and goes to log_prev.txt");

    run("run six: a texture upload failed", 0);
    run("run seven, clean", 0); /* rotates run six */
    check(file_has("log_crash.txt", "run six: a texture upload failed"),
          "a log that mentions a failure is still kept as log_crash.txt");

    puts(s_fail ? "some checks FAILED" : "all checks pass");
    return s_fail;
}
