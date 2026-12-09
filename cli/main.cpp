// kaworu-cli: terminal front end of libkaworu_core.
#include "options.h"
#include "sysinfo.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <unistd.h>

using namespace kaworu;

#ifndef KAWORU_VERSION
#define KAWORU_VERSION "0.0.0"
#endif

static volatile sig_atomic_t g_signals = 0;   // signal handler, or main on a broken output pipe

static void on_signal(int sig)
{
    g_signals = g_signals + 1;
    if (g_signals >= 2) {   // second signal: quit now, but put the THP settings back first
        Pages::get().restore();
        const char m[] = "\nkaworu: interrupted\n";
        if (write(2, m, sizeof m - 1) < 0) {}
        _exit(128 + sig);
    }
}

static std::string jstr(const std::string &s)
{
    std::string o = "\"";
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') { o += '\\'; o += (char)c; }
        else if (c < 0x20) { char b[8]; snprintf(b, sizeof b, "\\u%04x", c); o += b; }
        else o += (char)c;
    }
    return o + "\"";
}

static std::string num(double v, int prec = 3)
{
    char b[64];
    snprintf(b, sizeof b, "%.*f", prec, std::isfinite(v) ? v : 0.0);
    return b;
}

static std::string hex(uint64_t v)
{
    char b[24];
    snprintf(b, sizeof b, "%llx", (unsigned long long)v);
    return b;
}

static std::string grouped(double v)   // 12,345
{
    std::string s = std::to_string((long long)std::llround(v)), o;
    for (size_t i = 0; i < s.size(); i++) {
        if (i && (s.size() - i) % 3 == 0 && s[i - 1] != '-') o += ',';
        o += s[i];
    }
    return o;
}

static int show_info(bool json)
{
    MemInfo m = read_meminfo();
    Privileges p = read_privileges();
    Topology t = read_topology();
    auto temps = read_temperatures();
    std::string why;
    auto dimms = read_dimms(&why);
    auto pages = Pages::get().options();
    if (json) {
        std::string o = "{\"memory\":{\"total_mb\":" + std::to_string(m.total_kb >> 10) + ",\"available_mb\":" +
                        std::to_string(m.available_kb >> 10) + ",\"free_mb\":" + std::to_string(m.free_kb >> 10) +
                        ",\"swap_total_mb\":" + std::to_string(m.swap_total_kb >> 10) + ",\"swap_free_mb\":" +
                        std::to_string(m.swap_free_kb >> 10) + "},";
        o += "\"privileges\":{\"root\":" + std::string(p.root ? "true" : "false") + ",\"cap_ipc_lock\":" +
             (p.cap_ipc_lock ? "true" : "false") + ",\"memlock_mb\":" +
             (p.memlock_cur == UINT64_MAX ? std::string("-1") : std::to_string(p.memlock_cur >> 20)) + "},";
        o += "\"cpu\":{\"model\":" + jstr(t.model) + ",\"threads\":" + std::to_string(t.cpus.size()) + ",\"cores\":" +
             std::to_string(t.physical_cores()) + ",\"numa_nodes\":" + std::to_string(t.nodes) + ",\"caches\":[";
        for (size_t i = 0; i < t.caches.size(); i++)
            o += (i ? "," : "") + std::string("{\"level\":") + std::to_string(t.caches[i].level) + ",\"type\":" + jstr(t.caches[i].type) +
                 ",\"size_kb\":" + std::to_string(t.caches[i].size_kb) + ",\"instances\":" + std::to_string(t.caches[i].instances) + "}";
        o += "]},\"sensors\":[";
        for (size_t i = 0; i < temps.size(); i++)
            o += (i ? "," : "") + std::string("{\"chip\":") + jstr(temps[i].chip) + ",\"label\":" + jstr(temps[i].label) +
                 ",\"celsius\":" + num(temps[i].celsius, 1) + "}";
        o += "],\"dimms\":[";
        for (size_t i = 0; i < dimms.size(); i++)
            o += (i ? "," : "") + std::string("{\"locator\":") + jstr(dimms[i].locator) + ",\"size_mb\":" + std::to_string(dimms[i].size_mb) +
                 ",\"type\":" + jstr(dimms[i].type) + ",\"speed_mts\":" + std::to_string(dimms[i].speed_mts) + ",\"configured_mts\":" +
                 std::to_string(dimms[i].configured_mts) + ",\"manufacturer\":" + jstr(dimms[i].manufacturer) + ",\"part\":" + jstr(dimms[i].part) + "}";
        o += "],\"dimms_note\":" + jstr(why) + ",\"page_sizes\":[";
        for (size_t i = 0; i < pages.size(); i++)
            o += (i ? "," : "") + std::string("{\"spec\":") + jstr(pages[i].size.spec()) + ",\"name\":" + jstr(pages[i].size.name()) +
                 ",\"usable\":" + (pages[i].usable ? "true" : "false") + ",\"current\":" + (pages[i].current ? "true" : "false") +
                 ",\"status\":" + jstr(pages[i].status) + "}";
        printf("%s]}\n", o.c_str());
        return 0;
    }
    printf("Memory      %s MB total, %s MB available, %s MB free; swap %s / %s MB free\n", grouped((double)(m.total_kb >> 10)).c_str(),
           grouped((double)(m.available_kb >> 10)).c_str(), grouped((double)(m.free_kb >> 10)).c_str(),
           grouped((double)(m.swap_free_kb >> 10)).c_str(), grouped((double)(m.swap_total_kb >> 10)).c_str());
    printf("Locking     %s\n", p.root ? "root" : p.cap_ipc_lock ? "CAP_IPC_LOCK" :
           (p.memlock_cur == UINT64_MAX ? std::string("unlimited RLIMIT_MEMLOCK") : "RLIMIT_MEMLOCK " + std::to_string(p.memlock_cur >> 20) + " MB (test memory can't be locked; fix: sudo setcap cap_ipc_lock+ep $(command -v kaworu-cli))").c_str());
    printf("CPU         %s: %zu threads, %d cores, %d NUMA node(s)\n", t.model.c_str(), t.cpus.size(), t.physical_cores(), t.nodes);
    for (const Cache &c : t.caches)
        printf("  L%d %-12s %6llu KB x %d\n", c.level, c.type.c_str(), (unsigned long long)c.size_kb, c.instances);
    printf("Sensors\n");
    for (const Sensor &s : temps) printf("  %-18s %-16s %6.1f °C\n", s.chip.c_str(), s.label.c_str(), s.celsius);
    printf("DIMMs\n");
    if (dimms.empty()) printf("  %s\n", why.c_str());
    for (const Dimm &d : dimms)
        printf("  %-16s %6llu MB %s %u MT/s (configured %u) %s %s\n", d.locator.c_str(), (unsigned long long)d.size_mb, d.type.c_str(),
               d.speed_mts, d.configured_mts, d.manufacturer.c_str(), d.part.c_str());
    printf("Page sizes  (--page-size)\n");
    for (const auto &o : pages)
        printf("  %-12s %-14s %s %s\n", o.size.spec().c_str(), o.size.name().c_str(), o.usable ? "ok  " : "--  ", o.status.c_str());
    auto as = Pages::get().auto_set();
    std::string a;
    for (auto &s : as) a += (a.empty() ? "" : ",") + s.spec();
    printf("  auto = %s\n", a.c_str());
    return 0;
}

int main(int argc, char **argv)
{
    std::vector<std::string> args(argv + 1, argv + argc);
    Settings saved;
    if (!saved.load()) fprintf(stderr, "kaworu: can't read %s, using defaults\n", Settings::default_path().c_str());
    std::string err;
    CliOptions o = parse_cli(args, saved, &err);
    if (!err.empty()) { fprintf(stderr, "kaworu-cli: %s\n", err.c_str()); return 2; }
    if (o.help) { fputs(cli_usage(), stdout); return 0; }
    if (o.version) { printf("kaworu-cli %s\n", KAWORU_VERSION); return 0; }
    if (o.info || o.list_pages) return show_info(o.json);
    if (o.save && !o.s.save()) { fprintf(stderr, "kaworu-cli: can't write %s\n", Settings::default_path().c_str()); return 3; }

    const MemInfo mi = read_meminfo();
    Config cfg = o.s.to_config(mi.available_kb >> 10, &err);
    if (!err.empty()) { fprintf(stderr, "kaworu-cli: --page-size: %s\n", err.c_str()); return 2; }
    cfg.inject_errors = o.inject_errors;

    const bool json = o.json, tty = !json && isatty(1);
    auto emit = [&](const std::string &ev, const std::string &body) {
        printf("{\"event\":\"%s\"%s%s}\n", ev.c_str(), body.empty() ? "" : ",", body.c_str());
        fflush(stdout);
    };
    auto note = [&](const std::string &m) {
        if (json) emit("message", "\"text\":" + jstr(m));
        else printf("%s%s\n", tty ? "\r\033[K" : "", m.c_str());
    };
    // Guidance before allocating: empty hugetlb pools.
    for (const auto &p : cfg.pages)
        if (p.kind == PageKind::Hugetlb) {
            auto opt = Pages::get().find(p);
            uint64_t need = cfg.size_mb * 1024 / p.kb + 1;
            if (opt && opt->pool_free < need)
                note("warning: " + p.name() + " pool has " + std::to_string(opt->pool_free) + " free pages, the test needs ~" +
                     std::to_string(need) + "; reserve them with:  echo " + std::to_string(opt->pool_total + need - opt->pool_free) +
                     " | sudo tee /sys/kernel/mm/hugepages/hugepages-" + std::to_string(p.kb) + "kB/nr_hugepages  (falls back to THP otherwise)");
        }

    History hist;
    if (o.s.log_history) {
        InstanceLock probe;   // only blame a crash when no other test is running
        if (probe.acquire(nullptr)) hist.mark_crash();
    }
    struct sigaction sa {};
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    for (int s : { SIGINT, SIGTERM, SIGHUP }) sigaction(s, &sa, nullptr);
    signal(SIGPIPE, SIG_IGN);   // a closed output pipe stops the test cleanly (below) instead of killing it mid-run

    Engine eng;
    if (!eng.start(cfg, &err)) {
        if (json) emit("finish", "\"result\":\"failed\",\"error\":" + jstr(err));
        else fprintf(stderr, "kaworu-cli: %s\n", err.c_str());
        return 3;
    }
    if (o.s.log_history) hist.begin(cfg);
    std::string pages;
    for (const auto &p : cfg.pages) pages += (pages.empty() ? "" : ",") + p.spec();
    const double usage = mi.total_kb ? 100.0 * (double)cfg.size_mb / (double)(mi.total_kb >> 10) : 0;
    if (json)
        emit("start", "\"size_mb\":" + std::to_string(cfg.size_mb) + ",\"threads\":" + std::to_string(cfg.threads) +
                          ",\"pages\":" + jstr(pages) + ",\"cache\":" + jstr(to_string(cfg.cache)) + ",\"rng\":" + jstr(to_string(cfg.rng)) +
                          ",\"fpu\":" + (cfg.stress_fpu ? "true" : "false") + ",\"coverage_limit\":" + num(cfg.coverage_limit, 0) +
                          ",\"error_limit\":" + std::to_string(cfg.error_limit) + ",\"duration_s\":" + num(cfg.duration_s, 0));
    else {
        printf("Kaworu %s  |  %s MB (%.1f%% of RAM) on %u threads  |  pages %s%s  |  cache %s, rng %s%s\n", KAWORU_VERSION,
               grouped((double)cfg.size_mb).c_str(), usage, cfg.threads, pages.c_str(),
               cfg.pages.size() > 1 ? (" every " + num(cfg.rotate_percent, 0) + "%").c_str() : "", to_string(cfg.cache),
               to_string(cfg.rng), cfg.stress_fpu ? ", FPU stress" : "");
        std::string stops;
        if (cfg.coverage_limit > 0) stops += "coverage " + num(cfg.coverage_limit, 0) + "%  ";
        if (cfg.error_limit) stops += std::to_string(cfg.error_limit) + " error(s)  ";
        if (cfg.duration_s > 0) stops += format_duration(cfg.duration_s) + "  ";
        printf("Stops at: %s|  Ctrl+C to stop\n", stops.empty() ? "Ctrl+C only " : stops.c_str());
        fflush(stdout);
    }

    double max_speed = 0, last_print = -10;
    size_t seen_errors = 0;
    uint64_t logged_errors = 0;
    unsigned last_phase = ~0u;
    RateMeter rate;
    bool stop_sent = false;
    const double period = json ? 1.0 : tty ? 0.25 : 5.0;
    for (;;) {
        if (ferror(stdout) && !g_signals) g_signals = 1;   // reader went away (EPIPE): stop like Ctrl+C
        if (g_signals && !stop_sent) {
            eng.stop();
            stop_sent = true;
            note("stopping after the current block...");
        }
        Snapshot s = eng.snapshot();
        for (const auto &m : eng.take_messages()) note(m);
        for (const auto &e : eng.errors(seen_errors)) {
            char b[384], hx[3][24], phys[40] = "", dimm[24] = "";
            snprintf(hx[0], sizeof hx[0], "%016llx", (unsigned long long)e.expected);
            snprintf(hx[1], sizeof hx[1], "%016llx", (unsigned long long)e.actual);
            snprintf(hx[2], sizeof hx[2], "%016llx", (unsigned long long)(e.expected ^ e.actual));
            if (e.phys) snprintf(phys, sizeof phys, "  phys 0x%llx", (unsigned long long)e.phys);
            if (e.dimm_c >= 0) snprintf(dimm, sizeof dimm, "  DIMM %.1f °C", e.dimm_c);
            snprintf(b, sizeof b, "ERROR %s  thread %u  page %s  offset 0x%llx  expected %s  got %s  xor %s  %s%s%s",
                     format_duration(e.time_s).c_str(), e.thread, e.page.c_str(), (unsigned long long)e.offset, hx[0], hx[1], hx[2],
                     e.repeatable ? "stored" : "read-only", phys, dimm);
            if (json)
                emit("error", "\"time_s\":" + num(e.time_s) + ",\"thread\":" + std::to_string(e.thread) + ",\"phase\":" +
                                  std::to_string(e.phase + 1) + ",\"page\":" + jstr(e.page) + ",\"offset\":" + std::to_string(e.offset) +
                                  ",\"expected\":" + jstr(std::string("0x") + hx[0]) + ",\"actual\":" + jstr(std::string("0x") + hx[1]) +
                                  ",\"xor\":" + jstr(std::string("0x") + hx[2]) + ",\"repeatable\":" + (e.repeatable ? "true" : "false") +
                                  (e.phys ? ",\"phys\":" + jstr("0x" + hex(e.phys)) : "") +
                                  (e.dimm_c >= 0 ? ",\"dimm_c\":" + num(e.dimm_c, 1) : "") + ",\"coverage\":" + num(e.coverage * 100, 2));
            else if (seen_errors < 100) note(b);
            seen_errors++;
        }
        if (s.errors > logged_errors) {
            if (o.s.beep_on_error && !json) { fputc('\a', stdout); fflush(stdout); }
            if (o.s.log_history)
                for (uint64_t n = logged_errors + 1; n <= std::min<uint64_t>(s.errors, 51); n++) hist.error(n, s.elapsed_s, s.coverage, s.dimm_now_c);
            logged_errors = s.errors;
        }
        if (s.state == State::Running && s.phase != last_phase) {
            last_phase = s.phase;
            if (json) emit("page", "\"phase\":" + std::to_string(s.phase + 1) + ",\"page\":" + jstr(s.page.spec()));
        }
        if (s.coverage * 100 > o.s.max_speed_delay) max_speed = std::max(max_speed, s.speed_mb_s);
        double inst = rate.add(s.elapsed_s, s.verified_bytes);
        bool done = s.state == State::Finished;
        if (done || s.elapsed_s - last_print >= period) {
            last_print = s.elapsed_s;
            if (json)
                emit("progress", "\"state\":" + jstr(to_string(s.state)) + ",\"elapsed_s\":" + num(s.elapsed_s) + ",\"coverage\":" +
                                     num(s.coverage * 100, 3) + ",\"speed_mb_s\":" + num(s.speed_mb_s, 1) + ",\"rate_mb_s\":" + num(inst, 1) +
                                     ",\"max_speed_mb_s\":" + num(max_speed, 1) + ",\"errors\":" + std::to_string(s.errors) +
                                     ",\"page\":" + jstr(s.page.spec()) + ",\"phase\":" + std::to_string(s.phase + 1) +
                                     ",\"backed_percent\":" + num(s.backed_percent, 1) + ",\"locked\":" + (s.locked ? "true" : "false"));
            else if (!done) {
                char line[400];
                std::string eta;
                if (s.state == State::Running && s.speed_mb_s > 0) {
                    double n = cfg.coverage_limit > 0 ? finish_s(s.coverage, cfg.coverage_limit, cfg.size_mb, s.speed_mb_s)
                                                      : next_full_coverage_s(s.coverage, cfg.size_mb, s.speed_mb_s);
                    eta = (cfg.coverage_limit > 0 ? "  done in " : "  next 100% in ") + format_duration(n);
                }
                snprintf(line, sizeof line, "%s%-10s %s%s | coverage %8.2f%% | %s MB/s (max %s) | %s | errors %llu%s%s",
                         tty ? "\r\033[K" : "", to_string(s.state), s.page.name().c_str(),
                         s.phases > 1 ? (" (" + std::to_string(s.phase % s.phases + 1) + "/" + std::to_string(s.phases) + ")").c_str() : "",
                         s.coverage * 100, grouped(inst > 0 ? inst : s.speed_mb_s).c_str(), grouped(max_speed).c_str(),
                         format_duration(s.elapsed_s).c_str(), (unsigned long long)s.errors, eta.c_str(), tty ? "" : "\n");
                fputs(line, stdout);
                fflush(stdout);
            }
        }
        if (done) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(json ? 100 : 50));
    }
    eng.wait();
    Snapshot s = eng.snapshot();
    const auto recs = eng.errors();
    if (o.s.log_history) hist.end(s, max_speed, usage, recs);
    const char *result = s.errors ? "FAILED" : s.reason == StopReason::Failure ? "ABORTED" : g_signals ? "STOPPED" : "PASSED";
    const std::string summary = error_summary(recs);
    if (json)
        emit("finish", "\"result\":" + jstr(result) + ",\"reason\":" + jstr(to_string(s.reason)) + ",\"elapsed_s\":" + num(s.elapsed_s) +
                           ",\"coverage\":" + num(s.coverage * 100, 3) + ",\"min_thread_coverage\":" + num(s.min_thread_coverage * 100, 3) +
                           ",\"errors\":" + std::to_string(s.errors) + ",\"speed_mb_s\":" + num(s.speed_mb_s, 1) +
                           ",\"max_speed_mb_s\":" + num(max_speed, 1) + ",\"tested_mb\":" + std::to_string(s.test_bytes >> 20) +
                           (summary.empty() ? "" : ",\"summary\":" + jstr(summary)) +
                           (s.ecc_ce >= 0 ? ",\"ecc_corrected\":" + std::to_string(s.ecc_ce) + ",\"ecc_uncorrected\":" + std::to_string(s.ecc_ue) : "") +
                           (s.dimm_max_c >= 0 ? ",\"dimm_start_c\":" + num(s.dimm_start_c, 1) + ",\"dimm_max_c\":" + num(s.dimm_max_c, 1) +
                                                    ",\"dimm_end_c\":" + num(s.dimm_now_c, 1) : ""));
    else {
        printf("%s%s: %s after %s, coverage %.1f%%, %llu error(s), average %s MB/s, max %s MB/s (%s)\n", tty ? "\r\033[K" : "", result,
               to_string(s.reason), format_duration(s.elapsed_s).c_str(), s.coverage * 100, (unsigned long long)s.errors,
               grouped(s.speed_mb_s).c_str(), grouped(max_speed).c_str(), (std::to_string(s.test_bytes >> 20) + " MB test size").c_str());
        if (!summary.empty()) printf("Errors: %s\n", summary.c_str());
        if (s.dimm_max_c >= 0) printf("DIMM temperature: %.1f -> %.1f °C (max %.1f)\n", s.dimm_start_c, s.dimm_now_c, s.dimm_max_c);
    }
    if ((s.ecc_ce > 0 || s.ecc_ue > 0) && !json)
        printf("warning: ECC corrected %lld memory error(s) and caught %lld uncorrectable one(s) during the test: the memory is not stable\n",
               (long long)s.ecc_ce, (long long)s.ecc_ue);
    if (s.errors) return 1;
    if (s.reason == StopReason::Failure) return 3;
    return g_signals ? 130 : 0;
}
