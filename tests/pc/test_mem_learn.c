/*
 * PS5XR's per-game render size when the console's direct memory runs out (xr_instance.c probe_watch / render_size).
 * Kayak 318/322/370, Titanic 324/372/373, HL:A 358, RE2 359/382: `DxvkMemoryAllocator: Memory allocation failed`,
 * with the size learner already down to 2137x2180 / 2608x2660 and held at 2000x2040 at the lowest.
 *
 *   decision  a failure that came with memory run out lets the next size go below 2000x2040; without it, it doesn't
 *   watch     the largest free direct memory block below 256 MB counts against the size now, frames or not, worn
 *             or not (HL:A 499: the headset read "off" from open to exit, memory under 256 MB for 25 s, then DXVK's
 *             allocations failed and the game was gone), and the record says it was memory
 *   budget    a game past its graphics memory budget that runs on (Fallout 4 VR, 12-29) didn't run out: the verdict is
 *             taken back, and an old record that held it below 2000x2040 goes; near it for good still counts
 *   output    the output's size is learned while the game runs, by its slowest part, and never grows past 1.7x there
 *   format    a record from before (five columns) still reads, as no memory failure
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "ps5xr_host.h"
#include "psvr2_null.h"

void render_size(const char *app, uint32_t *w, uint32_t *h);
void render_size_asked(const char *game, uint32_t ask_w, uint32_t ask_h, uint32_t *w, uint32_t *h);
void render_probe_start(void);
void render_learn_speed(const char *app, double app_gpu_ms, double comp_gpu_ms, double frame_ms, double refresh_ms);
void render_probe_frame(uint64_t frames);
#include <math.h>
#include <stdbool.h>
bool probe_loop_alive(uint64_t now, uint64_t last_end_out);
uint32_t texture_limit_at(uint64_t left, bool ran_out_before);
PFN_xrVoidFunction ps5xr_proc(const char *name);

static int failures;
#define CHECK(c, ...)                                                                                                \
    do {                                                                                                             \
        if (!(c)) {                                                                                                  \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                              \
            printf(__VA_ARGS__);                                                                                     \
            printf("\n");                                                                                            \
            failures++;                                                                                              \
        }                                                                                                            \
    } while (0)

static char dir[256], probe_file[300];

static void put(const char *line)
{
    FILE *f = fopen(probe_file, "a");
    fputs(line, f);
    fclose(f);
}

static int record(const char *app, float *fail, int *mem)
{
    char line[512];
    FILE *f = fopen(probe_file, "r");
    int found = 0;
    const size_t len = strlen(app);
    float ok, tried;
    int pending;
    *mem = -1;
    while (f && !found && fgets(line, sizeof line, f))
        found = !strncmp(line, app, len) && line[len] == '\t' &&
                sscanf(line + len + 1, "%f\t%f\t%f\t%d\t%d", &ok, fail, &tried, &pending, mem) >= 4;
    if (f)
        fclose(f);
    return found;
}

/* The watch decides on whole ticks (10 x 100 ms): wait for its verdict rather than a fixed time. Under the auto job the
 * Mac runs this process in the background band, where a 100 ms sleep takes ~290 ms, and a fixed 2.6 s wait saw one
 * tick, never the two in a row a verdict needs (the "8 failures at the base" of rounds 12-25 to 12-27). */
static int wait_record(const char *app, float *fail, int *mem)
{
    for (int i = 0; i < 150; i++) {
        if (record(app, fail, mem) && *mem != 0)
            return 1;
        usleep(100000);
    }
    return 0;
}

/* The graphics memory heap the watch reads (xr_vulkan.c's is weak) */
static volatile uint64_t heap_used, heap_budget;
int vk_device_local_budget(uint64_t *used, uint64_t *budget);
int vk_device_local_budget(uint64_t *used, uint64_t *budget)
{
    *used = heap_used;
    *budget = heap_budget;
    return heap_budget != 0;
}

float output_learn(const char *app, float scale, double app_ms, double comp_ms, double frame_ms, double refresh_ms,
                   float least, bool playing);
float output_scale_for(const char *app);

/* Waits for a line of the game's record to read `want` */
static int wait_text(const char *want)
{
    char text[8192];
    for (int i = 0; i < 400; i++) {
        FILE *f = fopen(probe_file, "r");
        const size_t n = f ? fread(text, 1, sizeof text - 1, f) : 0;
        if (f)
            fclose(f);
        text[n] = 0;
        if (strstr(text, want))
            return 1;
        usleep(100000);
    }
    return 0;
}

int main(void)
{
    snprintf(dir, sizeof dir, "%s/gvr-mem-learn-XXXXXX", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
    if (!mkdtemp(dir))
        return 1;
    char ini[300];
    snprintf(ini, sizeof ini, "%s/ps5xr.ini", dir);
    snprintf(probe_file, sizeof probe_file, "%s/ps5xr-probe.txt", dir);
    fclose(fopen(ini, "w"));
    ps5xr_host_config cfg = {0};
    cfg.config_path = ini;
    cfg.host_owns_dualsense = cfg.host_owns_tv = 1;
    ps5xr_set_host(&cfg);

    /* base = 1/1.7 (2000x2040); both games failed at 0.60 (2040x2081) and rendered nothing above the floor */
    put("memgame\t0.0000\t0.6000\t0.6000\t0\t1\n");
    put("plaingame\t0.0000\t0.6000\t0.6000\t0\t0\n");
    put("oldgame\t0.0000\t0.6000\t0.6000\t0\n"); /* written by 1.0.9 */
    /* Titanic 421: rendered at 3182x3245 (0.936), ran out at 3289x3355 (0.967) after 3400x3468: no more tries between */
    put("titanic\t0.9360\t0.9670\t0.9670\t0\t1\n");
    put("titanic-silent\t0.9360\t0.9670\t0.9670\t0\t0\n");
    uint32_t w, h;
    render_size("memgame", &w, &h);
    CHECK(w < 2000 && w >= 1440, "memory failure near the floor: next size %ux%u, below 2000x2040, not below 1440", w, h);
    render_size("plaingame", &w, &h);
    CHECK(w == 2000 && h == 2040, "failure without memory: stays at 2000x2040 (%ux%u)", w, h);
    render_size("oldgame", &w, &h);
    CHECK(w == 2000 && h == 2040, "a five-column record reads as no memory failure (%ux%u)", w, h);
    render_size("titanic", &w, &h);
    CHECK(w == 3182 && (h == 3245 || h == 3246), "after memory ran out: the largest that rendered, 3182x3245 (%ux%u)", w, h);
    render_size("titanic-silent", &w, &h);
    CHECK(w > 3182 && w < 3289, "a stop without memory running out still tries between (%ux%u)", w, h);

    /* HL:A 424: its level load ended frames with no layers for 34 s; only a loop that stopped ending frames counts */
    CHECK(probe_loop_alive(50000000, 49500000), "xrEndFrame 0.5 s ago: the loop runs (a loading screen)");
    CHECK(probe_loop_alive(50000000, 50000100), "xrEndFrame returned just after now was read: the loop runs");
    CHECK(!probe_loop_alive(50000000, 29600000), "xrEndFrame 20.4 s ago: the frames really stopped");
    CHECK(!probe_loop_alive(50000000, 0), "no xrEndFrame yet: not running");

    /* A launch at the target, then the console's memory runs out while it renders */
    g_null.dmem_largest = 0;
    render_size("watchgame", &w, &h);
    render_probe_start();
    usleep(1300000);
    float fail = 0;
    int mem = 0;
    CHECK(!record("watchgame", &fail, &mem) || mem == 0, "plenty of memory: no memory failure yet");
    /* one low second is a dip; two in a row count */
    g_null.dmem_largest = 100ull << 20;
    usleep(1100000);
    g_null.dmem_largest = 0;
    usleep(1100000);
    CHECK(!record("watchgame", &fail, &mem) || mem == 0, "a one-second dip doesn't count");
    g_null.dmem_largest = 100ull << 20;
    CHECK(wait_record("watchgame", &fail, &mem) && fail <= 1.0f,
          "100 MB largest free: the size failed with memory (fail %.3f, mem %d)", fail, mem);
    g_null.dmem_largest = 0;

    CHECK(mem == 3, "and the record says it was the console's direct memory (%d)", mem);

    /* The graphics memory budget. Ghostrunner 461 stopped at 8243 of 8192 MB: it counts. */
    const uint64_t mb = 1ull << 20;
    g_null.dmem_largest = 6600 * mb;
    heap_budget = 8192 * mb;
    heap_used = 8243 * mb;
    render_size("ghostrunner", &w, &h);
    render_probe_start();
    CHECK(wait_record("ghostrunner", &fail, &mem) && mem == 1 && fail == 1.0f,
          "461: at its budget: the size failed (fail %.3f, mem %d)", fail, mem);
    /* Fallout 4 VR (12-29): two seconds near it on the way, then 9552 of 8192 MB with 6.6 GB free beside it, and it runs */
    heap_used = 4000 * mb;
    render_size("fallout", &w, &h);
    render_probe_start();
    CHECK(w == 3400, "Fallout 4 VR: first launch at the target (%ux%u)", w, h);
    heap_used = 8100 * mb;
    CHECK(wait_record("fallout", &fail, &mem) && mem == 1, "near its budget: counted (fail %.3f, mem %d)", fail, mem);
    heap_used = 9552 * mb;
    CHECK(wait_text("fallout\t0.0000\t2.0000\t1.0000\t1\t0\t"), "past it and still running: taken back");
    render_probe_frame(300);
    CHECK(wait_text("fallout\t1.0000\t2.0000\t1.0000\t0\t0\t"), "and the size counts as rendered again");
    g_null.dmem_largest = 100 * mb;
    CHECK(wait_record("fallout", &fail, &mem) && mem == 3, "the console's direct memory still counts after that (mem %d)", mem);
    /* What 1.4 to 1.5.3 wrote about it: 1605x1637 for good. Ten seconds past the budget with room beside it: back up */
    g_null.dmem_largest = 6600 * mb;
    put("OpenComposite_Fallout4VR\t0.4715\t0.5250\t0.5250\t0\t1\t0.0000\n");
    put("redirect\t0.4715\t0.5250\t0.5250\t0\t3\t0.0000\n");
    render_size("OpenComposite_Fallout4VR", &w, &h);
    CHECK(w < 1700, "an old record keeps it small (%ux%u)", w, h);
    CHECK(wait_text("OpenComposite_Fallout4VR\t0.5882\t0.6000\t0.5250\t0\t0\t"), "it goes back to 2000x2040");
    render_size("othergame", &w, &h);
    render_size("OpenComposite_Fallout4VR", &w, &h);
    CHECK(w == 2000 && h == 2040, "the next launch renders at 2000x2040 (%ux%u)", w, h);
    render_size("redirect", &w, &h); /* the console's direct memory is known to have run out: that stays */
    const uint32_t small = w;
    usleep(100000 * 10 * 12);
    render_size("othergame", &w, &h);
    render_size("redirect", &w, &h);
    CHECK(w == small && w < 2000, "a direct memory record isn't touched (%ux%u)", w, h);
    heap_budget = heap_used = 0;
    g_null.dmem_largest = 0;

    /* The output's size, while the game runs: a menu, a level that needs a smaller one, the menu again */
    float least = output_learn("outgame", 1.7f, 4.0, 2.9, 8.4, 8.334, 0.0f, true);
    CHECK(output_scale_for("outgame") == 1.7f, "a menu at 120: nothing changes, and it doesn't grow while it plays (%.2f)",
          (double)output_scale_for("outgame"));
    least = output_learn("outgame", 1.7f, 14.5, 2.9, 25.0, 8.334, least, true);
    CHECK(fabsf(output_scale_for("outgame") - 1.15f) < 0.001f, "a level at 40 for our 2.9 ms: 1.15x (%.2f)",
          (double)output_scale_for("outgame"));
    least = output_learn("outgame", 1.7f, 4.0, 2.9, 8.4, 8.334, least, true);
    CHECK(fabsf(output_scale_for("outgame") - 1.15f) < 0.001f, "the menu after it doesn't undo that (%.2f)",
          (double)output_scale_for("outgame"));
    output_learn("outgame", 1.15f, 9.0, 1.3, 16.7, 8.334, 0.0f, true);
    CHECK(output_scale_for("outgame") > 1.4f && output_scale_for("outgame") < 1.46f, "with room it grows back (%.2f)",
          (double)output_scale_for("outgame"));
    output_learn("outgame", 1.45f, 4.0, 1.3, 16.7, 8.334, 0.0f, true);
    CHECK(fabsf(output_scale_for("outgame") - 1.7f) < 0.001f, "up to 1.7x (%.2f)", (double)output_scale_for("outgame"));
    output_learn("outgame", 1.7f, 4.0, 1.5, 16.7, 8.334, 0.0f, false);
    CHECK(output_scale_for("outgame") > 2.0f, "a launch that ended by itself: past it, as before (%.2f)",
          (double)output_scale_for("outgame"));

    /* HL:A 499 (a4_c17_zoo, 3400x3468): the headset read "off" the whole launch, though it was played (recentred,
     * 50 fps); direct memory went under 256 MB and stayed there 25 s until DXVK failed. The memory verdict counts. */
    g_null.unworn = 1;
    render_size("othergame", &w, &h);
    render_size("hla499", &w, &h);
    render_probe_start();
    render_probe_frame(300);
    CHECK(w == 3400, "499: first launch at the target (%ux%u)", w, h);
    g_null.dmem_largest = 149ull << 20;
    CHECK(wait_record("hla499", &fail, &mem) && fail <= 1.0f,
          "499: headset read off, 149 MB largest free: the size failed with memory (fail %.3f, mem %d)", fail, mem);
    g_null.dmem_largest = 0;
    render_size("othergame", &w, &h);
    render_size("hla499", &w, &h);
    CHECK(w < 3400 && w >= 1440, "499: the next launch is smaller (%ux%u)", w, h);
    g_null.unworn = 0;

    /* Moss VR 518: frames stopped at the menu and the player closed it ~10 s later, before the 20 s verdict, with
     * nothing logged about where the frame loop was: 3 s into a stop it says so, once */
    {
        FILE *cap = tmpfile();
        const int saved = dup(2);
        fflush(stderr);
        dup2(fileno(cap), 2);
        render_size("othergame", &w, &h);
        render_size("stopgame", &w, &h);
        render_probe_start();
        render_probe_frame(50);
        /* the watch sees frame 50, then nothing: its line comes at its first tick 3 s or more into the stop (wait_record:
         * ticks come late in the background band), and before the 20 s verdict */
        char text[16384] = "";
        size_t n = 0;
        for (int i = 0; i < 150 && !strstr(text, "\"stopgame\" has handed no frame for "); i++) {
            usleep(100000);
            fflush(stderr);
            const ssize_t got = pread(fileno(cap), text, sizeof text - 1, 0);
            n = got > 0 ? (size_t)got : 0;
            text[n] = 0;
        }
        usleep(2000000); /* a while longer: no second line for the same stop */
        fflush(stderr);
        dup2(saved, 2);
        close(saved);
        rewind(cap);
        n = fread(text, 1, sizeof text - 1, cap);
        text[n] = 0;
        fclose(cap);
        const char *line = strstr(text, "\"stopgame\" has handed no frame for ");
        const int secs = line ? atoi(line + strlen("\"stopgame\" has handed no frame for ")) : 0;
        CHECK(line != NULL && secs >= 3 && secs < 20, "518: 3 s or more into a stop the log says so (%s, %d s)",
              n ? "log captured" : "nothing captured", secs);
        CHECK(line && strstr(line, "where the app was") != NULL, "518: and where the frame loop was");
        CHECK(line && !strstr(line + 20, "has handed no frame"), "518: once per stop");
    }

    /* speed: Moss II 384 at the target, 33.5 fps with 24.9 ms of GPU work a frame */
    render_size("slowgame", &w, &h);
    render_probe_frame(300);
    CHECK(w == 3400, "a first launch tries the target (%ux%u)", w, h);
    render_learn_speed("slowgame", 24.9, 1.6, 29.8, 8.34);
    render_size("othergame", &w, &h);
    render_probe_frame(300); /* another game's launch between, as the size is decided once per launch */
    render_size("slowgame", &w, &h);
    render_probe_frame(300);
    /* aimed at 2 refreshes with ours beside it: 0.85 x 16.68 - 1.6 = 12.6 ms of its own, ~2400 wide */
    CHECK(w < 2500 && w > 2300, "33.5 fps on 24.9 ms of GPU work: the next launch is smaller (%ux%u)", w, h);
    const uint32_t capped = w;
    render_learn_speed("slowgame", 14.0, 1.6, 16.7, 8.34); /* now 60 fps: nothing to change */
    render_size("othergame", &w, &h);
    render_probe_frame(300);
    render_size("slowgame", &w, &h);
    render_probe_frame(300);
    CHECK(w == capped, "60 fps at the cap: it stays (%ux%u, cap %u)", w, h, capped);
    render_learn_speed("slowgame", 6.0, 1.6, 8.3, 8.34); /* lots of room: grows back */
    render_size("othergame", &w, &h);
    render_probe_frame(300);
    render_size("slowgame", &w, &h);
    render_probe_frame(300);
    CHECK(w > capped, "120 fps with 6 ms of GPU work: it grows back (%ux%u)", w, h);
    /* never below 2000x2040 for speed */
    render_learn_speed("slowgame", 80.0, 1.6, 90.0, 8.34);
    render_size("othergame", &w, &h);
    render_probe_frame(300);
    render_size("slowgame", &w, &h);
    render_probe_frame(300);
    CHECK(w == 2000, "11 fps: down to 2000x2040, not lower (%ux%u)", w, h);
    /* THRASHER 386: 15.65 ms of its GPU work and 1.62 of ours, 17.3 ms against the 16.7 of 2 refreshes, held to 3
     * (25 ms frames, 40 fps): its work aims at 2 refreshes with ours beside it, ~12.6 ms */
    render_size("thrasher", &w, &h);
    render_probe_frame(300);
    render_learn_speed("thrasher", 15.65, 1.62, 25.0, 8.34);
    render_size("othergame", &w, &h);
    render_probe_frame(300);
    render_size("thrasher", &w, &h);
    render_probe_frame(300);
    CHECK(w < 3200 && w > 2900, "17.3 ms of GPU work held to 40 fps: the next launch fits 60 (%ux%u)", w, h);
    /* refresh not known: only the 75% rule, which 25 ms frames with 15.65 ms of GPU work don't meet */
    render_size("thrasher2", &w, &h);
    render_probe_frame(300);
    render_learn_speed("thrasher2", 15.65, 1.62, 25.0, 0.0);
    render_size("othergame", &w, &h);
    render_probe_frame(300);
    render_size("thrasher2", &w, &h);
    render_probe_frame(300);
    CHECK(w == 3400, "refresh not known: the size stays (%ux%u)", w, h);
    /* a game held back by something else (8 ms of GPU work in 25 ms frames): no change */
    render_size("cpugame", &w, &h);
    render_probe_frame(300);
    render_learn_speed("cpugame", 8.0, 1.62, 25.0, 8.34);
    render_size("othergame", &w, &h);
    render_probe_frame(300);
    render_size("cpugame", &w, &h);
    render_probe_frame(300);
    CHECK(w == 3400, "not GPU bound: the size stays (%ux%u)", w, h);

    /* MADiSON 472: a streamed Quest 3 asks 2476x2594 per eye; the learner starts there, its memory watch runs, and what
     * it learns stays apart from the same game's PS VR2 record */
    g_null.dmem_largest = 0;
    render_size_asked("streamgame", 2476, 2594, &w, &h);
    render_probe_start();
    CHECK(w == 2476 && h == 2594, "a streamed headset's first launch: the size it asks (%ux%u)", w, h);
    g_null.dmem_largest = 100ull << 20;
    CHECK(wait_record("streamgame@stream", &fail, &mem) && fail <= 1.0f,
          "streamed: 100 MB largest free counts against the asked size (fail %.3f, mem %d)", fail, mem);
    g_null.dmem_largest = 0;
    render_size("othergame", &w, &h);
    render_probe_frame(300);
    render_size_asked("streamgame", 2476, 2594, &w, &h);
    CHECK(w < 2476 && h < 2594 && w >= 1000, "streamed: after memory ran out the next launch is smaller (%ux%u)", w, h);
    render_size("othergame", &w, &h);
    render_size("streamgame", &w, &h);
    CHECK(w == 3400, "the same game on PS VR2 keeps its own record (%ux%u)", w, h);
    render_size("othergame", &w, &h);
    render_size_asked("streamgame", 2476, 2594, &w, &h);
    render_probe_frame(300);
    render_learn_speed("streamgame", 30.0, 1.6, 33.4, 8.34);
    const uint32_t before_speed = w;
    render_size("othergame", &w, &h);
    render_size_asked("streamgame", 2476, 2594, &w, &h);
    CHECK(w < before_speed, "streamed: the speed learner reads the same record (%u after %u)", w, before_speed);

    /* HL:A 744 (chapter 8, app 1.4.10): a shared settings mod set Picture size 0.72 (app.log:795, PW_PS5XR_RENDER_SCALE),
     * while this console's record had the game run the memory out at 1440x1469 (ps5xr-probe.txt 'OpenComposite_hlvr
     * 0.4235 0.4235 0.4235 0 1 0.6599'). It rendered at 2448x2497 (session.log:322), the memory ran out 80 s in (:2617
     * 'largest free 725 MB', :2639 'dmem_failures=306'), no verdict was written, and the game died 130 s later (:4104). */
    put("hlvr744\t0.4235\t0.4235\t0.4235\t0\t1\t0.6599\n");
    put("fixedsmall\t0.5000\t0.7000\t0.7000\t0\t1\n");
    put("fixedplain\t0.0000\t0.6000\t0.6000\t0\t0\n");
    setenv("PW_PS5XR_RENDER_SCALE", "0.72", 1);
    render_size("othergame", &w, &h);
    render_size("hlvr744", &w, &h);
    CHECK(w == 1440 && h == 1469, "744: a set size above where this game ran the memory out: the learner's 1440x1469 (%ux%u)", w, h);
    render_size("othergame", &w, &h);
    render_size("fixedplain", &w, &h);
    CHECK(w == 2448 && h == 2497, "a set size where only frames stopped (no memory): the set 2448x2497 (%ux%u)", w, h);
    setenv("PW_PS5XR_RENDER_SCALE", "0.5882", 1);
    render_size("othergame", &w, &h);
    render_size("fixedsmall", &w, &h);
    CHECK(w == 2000 && h == 2040, "a set size below where it ran out: the set 2000x2040 (%ux%u)", w, h);
    /* a set size's launch is watched for memory: the run-out is recorded, and the next launch is smaller */
    setenv("PW_PS5XR_RENDER_SCALE", "0.72", 1);
    g_null.dmem_largest = 0;
    render_size("othergame", &w, &h);
    render_size("fixedwatch", &w, &h);
    render_probe_start();
    render_probe_frame(300);
    CHECK(w == 2448, "a set size, nothing learned yet: 2448x2497 (%ux%u)", w, h);
    g_null.dmem_largest = 100ull << 20;
    CHECK(wait_record("fixedwatch", &fail, &mem) && fail > 0.71f && fail < 0.73f,
          "a set size: 100 MB largest free is recorded against it (fail %.3f, mem %d)", fail, mem);
    g_null.dmem_largest = 0;
    render_size("othergame", &w, &h);
    render_size("fixedwatch", &w, &h);
    CHECK(w < 2448 && w >= 1440, "a set size that ran out: the next launch is smaller (%ux%u)", w, h);
    /* the speed learner stays out of a set size */
    render_size("othergame", &w, &h);
    render_size("fixedspeed", &w, &h);
    render_probe_frame(300);
    render_learn_speed("fixedspeed", 30.0, 1.6, 33.4, 8.34);
    render_size("othergame", &w, &h);
    render_size("fixedspeed", &w, &h);
    CHECK(w == 2448, "a set size isn't capped for speed (%ux%u)", w, h);
    unsetenv("PW_PS5XR_RENDER_SCALE");
    /* RE7 (Discord 12-27, research/06 7c): 40 fps at 2000x2040, no memory at 2440x2489, and the first launch tried
     * 3400x3468. PW_PS5XR_RENDER_CAP=1 (entry.js REFW_CAP) starts it at 2000x2040. */
    render_size("re7", &w, &h);
    render_probe_frame(300);
    CHECK(w == 3400, "no cap: RE7's first launch tries 3400x3468 (%ux%u)", w, h);
    render_size("othergame", &w, &h);
    render_probe_frame(300);
    setenv("PW_PS5XR_RENDER_CAP", "1", 1);
    render_size("re7", &w, &h);
    render_probe_start();
    CHECK(w == 2000 && h == 2040, "RE7 with its cap: 2000x2040 on the first launch (%ux%u)", w, h);
    render_probe_frame(300);
    render_learn_speed("re7", 6.0, 1.6, 8.3, 8.34); /* a quick scene: it still doesn't grow over the cap */
    render_size("othergame", &w, &h);
    render_probe_frame(300);
    render_size("re7", &w, &h);
    render_probe_start();
    CHECK(w == 2000 && h == 2040, "and on the next one (%ux%u)", w, h);
    /* the memory watch is still on, so a console with less of it gets a smaller picture next time */
    g_null.dmem_largest = 100ull << 20;
    usleep(2600000);
    CHECK(record("re7@cap", &fail, &mem) && mem == 3, "capped: memory that ran out is counted (fail %.3f, mem %d)", fail, mem);
    g_null.dmem_largest = 0;
    render_size("othergame", &w, &h);
    render_probe_frame(300);
    render_size("re7", &w, &h);
    render_probe_frame(300);
    CHECK(w < 2000 && w >= 1440, "capped: then the next launch is smaller (%ux%u)", w, h);
    /* DMC5 643: pushed down to 1440x1469 by failures from 3400x3468; under the cap that record isn't read */
    unsetenv("PW_PS5XR_RENDER_CAP");
    put("dmc5\t0.0000\t0.4350\t0.4350\t0\t1\n");
    render_size("dmc5", &w, &h);
    CHECK(w < 2000, "DMC5 without the cap: learned down (%ux%u)", w, h);
    render_size("othergame", &w, &h);
    setenv("PW_PS5XR_RENDER_CAP", "1", 1);
    render_size("dmc5", &w, &h);
    CHECK(w == 2000 && h == 2040, "DMC5 with it: starts over at 2000x2040 (%ux%u)", w, h);
    /* streamed to a Quest 3, 2476 asked: the cap is 2000 wide there too, in the headset's own shape */
    render_size("othergame", &w, &h);
    render_size_asked("re7", 2476, 2594, &w, &h);
    CHECK(w >= 1990 && w <= 2000 && h > w, "capped and streamed: 2000 wide (%ux%u)", w, h);
    /* a Picture size the player set wins */
    render_size("othergame", &w, &h);
    setenv("PW_PS5XR_RENDER_SCALE", "0.7", 1);
    render_size("village", &w, &h);
    CHECK(w > 2300 && w < 2420, "a Picture size of the player's own is used over the cap (%ux%u)", w, h);
    render_size("othergame", &w, &h);
    render_size("re7", &w, &h);
    CHECK(w < 2000, "unless this game ran the memory out below it, as in 744 (%ux%u)", w, h);
    unsetenv("PW_PS5XR_RENDER_SCALE");
    unsetenv("PW_PS5XR_RENDER_CAP");
    render_size("othergame", &w, &h);
    render_probe_frame(300);

    /* how large a new texture may be (xrTextureLimitPS5XR): by the memory left, sooner for a game that ran out before */
    CHECK(texture_limit_at(UINT64_MAX, false) == 0 && texture_limit_at(UINT64_MAX, true) == 0, "memory not known: any size");
    CHECK(texture_limit_at(5000ull << 20, false) == 0 && texture_limit_at(3000ull << 20, false) == 2048 &&
          texture_limit_at(2000ull << 20, false) == 1024 && texture_limit_at(600ull << 20, false) == 512, "the limit by memory left");
    CHECK(texture_limit_at(6200ull << 20, true) == 0 && texture_limit_at(5000ull << 20, true) == 2048 &&
          texture_limit_at(1000ull << 20, true) == 512, "2 GB sooner after a run that ran out");
    uint32_t (*limit)(void) = (uint32_t (*)(void))ps5xr_proc(PS5XR_TEXTURE_LIMIT_NAME);
    CHECK(limit != NULL, "given out by name");
    render_size("texgame", &w, &h);
    const struct { uint64_t mb; uint32_t want; } steps[] = {{9000, 0}, {3500, 2048}, {8000, 2048}, {1500, 1024}, {300, 512}, {9000, 512}};
    for (size_t i = 0; i < sizeof steps / sizeof *steps; i++) {
        g_null.dmem_largest = steps[i].mb << 20;
        usleep(60000);
        const uint32_t got = limit ? limit() : 1;
        CHECK(got == steps[i].want, "%llu MB left: %u a side, not %u (it only goes down)", (unsigned long long)steps[i].mb, steps[i].want, got);
    }
    g_null.dmem_largest = 0;

    /* the console's largest free block for wineopenxr's census of the game's own memory (memnote.h, HL:A 744) */
    uint64_t (*left)(void) = (uint64_t (*)(void))ps5xr_proc(PS5XR_MEMORY_LEFT_NAME);
    CHECK(left != NULL && left() == UINT64_MAX, "memory left given out by name, not known: UINT64_MAX");
    g_null.dmem_largest = 980ull << 20;
    CHECK(left && left() == (980ull << 20), "memory left: the largest free block (%llu MB)", left ? (unsigned long long)(left() >> 20) : 0ull);
    g_null.dmem_largest = 0;

    printf(failures ? "mem learn: %d failure(s)\n"
                    : "mem learn: ok (memory run out counts against the size and lets it go below 2000x2040; slow GPU work caps it)\n",
           failures);
    return failures != 0;
}
