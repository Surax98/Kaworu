// kaworu_tests <case>: one ctest entry per case.
#include "options.h"
#include "sysinfo.h"
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <map>
#include <set>
#include <thread>
#include <unistd.h>

using namespace kaworu;
static int failures = 0;
#define CHECK(c)                                                                     \
    do {                                                                             \
        if (!(c)) { fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); failures++; } \
    } while (0)

static Snapshot run(Engine &e, const Config &c, double timeout_s = 60)
{
    std::string err;
    bool ok = e.start(c, &err);
    if (!ok) fprintf(stderr, "start failed: %s\n", err.c_str());
    CHECK(ok);
    auto t0 = std::chrono::steady_clock::now();
    while (e.running() && std::chrono::steady_clock::now() - t0 < std::chrono::duration<double>(timeout_s))
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    e.stop();
    e.wait();
    return e.snapshot();
}

static Config small(unsigned threads = 2, uint64_t mb = 64)
{
    Config c;
    c.size_mb = mb;
    c.threads = threads;
    c.coverage_limit = 200;
    c.lock_memory = false;   // the test host may have a small RLIMIT_MEMLOCK
    return c;
}

static void t_pattern()
{
    std::vector<uint64_t> buf(4096);
    for (RngMode m : { RngMode::Default, RngMode::Xorwow })
        for (bool stream : { false, true }) {
            fill_pattern(buf.data(), buf.size(), 42, 7, m, stream);
            size_t first = 99;
            CHECK(verify_pattern(buf.data(), buf.size(), 42, 7, m, &first) == 0);
            buf[1234] ^= 1ull << 17;
            buf[3000] ^= 1;
            CHECK(verify_pattern(buf.data(), buf.size(), 42, 7, m, &first) == 2);
            CHECK(first == 1234);
            uint64_t got = 0;
            CHECK(verify_pattern(buf.data(), buf.size(), 42, 7, m, &first, &got) == 2 && got == buf[1234]);
            CHECK(verify_pattern(buf.data(), buf.size(), 43, 7, m, nullptr) > 4000);   // wrong seed: all differ
        }
}

static void t_rng_modes()
{
    std::vector<uint64_t> a(1024), b(1024), c(1024);
    fill_pattern(a.data(), a.size(), 1, 0, RngMode::Default, false);
    fill_pattern(b.data(), b.size(), 1, 0, RngMode::Xorwow, false);
    fill_pattern(c.data(), c.size(), 1, 1, RngMode::Default, false);
    CHECK(a != b);
    CHECK(a != c);
    // roughly half the bits set: a pattern, not a constant
    size_t ones = 0;
    for (uint64_t v : b) ones += (size_t)__builtin_popcountll(v);
    CHECK(ones > 1024 * 64 * 45 / 100 && ones < 1024 * 64 * 55 / 100);
}

static void t_cli_args()
{
    Settings base;
    std::string err;
    auto p = [&](std::vector<std::string> a) { err.clear(); return parse_cli(a, base, &err); };
    auto o = p({ "-m", "4096M", "-t", "8", "--cache", "enabled", "--rng", "1", "--fpu", "-c", "300", "-e", "5", "-d", "1h30m" });
    CHECK(err.empty());
    CHECK(!o.s.size_auto && o.s.size_mb == 4096 && o.s.threads == 8);
    CHECK(o.s.cache == CacheMode::Enabled && o.s.rng == RngMode::Xorwow && o.s.stress_fpu);
    CHECK(o.s.stop_on_coverage && o.s.coverage_limit == 300 && o.s.stop_on_error && o.s.error_limit == 5);
    CHECK(o.s.stop_on_duration && o.s.duration_s == 5400);
    o = p({ "--memory=16G", "--threads=auto" });
    CHECK(err.empty() && o.s.size_mb == 16384 && o.s.threads == 0);
    o = p({ "-m", "90%" });
    CHECK(err.empty() && o.s.size_auto && o.s.size_percent == 90);
    o = p({ "-t4" });
    CHECK(err.empty() && o.s.threads == 4);
    o = p({ "--page-size", "2m,4k" });
    CHECK(err.empty() && o.s.iterate_pages && o.s.page_set == "2m,4k");
    o = p({ "--page-size", "4k" });
    CHECK(err.empty() && !o.s.iterate_pages && o.s.page_size == "4k");
    o = p({ "-i" });
    CHECK(err.empty() && o.s.iterate_pages && o.s.page_set == "auto");
    o = p({ "--page-size", "list" });
    CHECK(err.empty() && o.list_pages);
    o = p({ "-e", "0", "-c", "0" });
    CHECK(err.empty() && !o.s.stop_on_error && !o.s.stop_on_coverage);
    o = p({ "--stop-on-error" });
    CHECK(err.empty() && o.s.stop_on_error && o.s.error_limit == 1);
    o = p({ "--rotate-every", "50%" });
    CHECK(err.empty() && o.s.rotate_percent == 50);
    // KGuiX flags
    o = p({ "-size", "96", "-threads", "auto", "-errors", "2", "-cache", "3", "--fpu", "--log:off" });
    CHECK(err.empty() && o.s.size_auto && o.s.size_percent == 96 && o.s.threads == 0 && o.s.error_limit == 2);
    CHECK(o.s.cache == CacheMode::Enabled && o.s.stress_fpu && !o.s.log_history);
    o = p({ "-size", "28000M", "-coverage", "10000", "--no-start", "--default" });
    CHECK(err.empty() && !o.s.size_auto && o.s.size_mb == 28000 && o.s.coverage_limit == 10000);
    // errors
    for (auto bad : std::vector<std::vector<std::string>> {
             { "--bogus" }, { "-t" }, { "-t", "0" }, { "-m", "abc" }, { "-m", "150%" }, { "--cache", "x" },
             { "-d", "5x" }, { "-c", "-1" }, { "--fpu=1" }, { "--rotate-every", "0" }, { "-m", "1e30M" },
             { "-m", "17592186044480M" }, { "-e", "101" } }) {
        p(bad);
        CHECK(!err.empty());
    }
    double s = 0;
    CHECK(parse_duration("90", &s) && s == 90);
    CHECK(parse_duration("2d", &s) && s == 172800);
    CHECK(!parse_duration("", &s));
}

static void t_page_parse()
{
    PageSize s;
    CHECK(Pages::parse_one("4k", &s) && s.kind == PageKind::Base && s.kb == 4);
    CHECK(Pages::parse_one("2M", &s) && s.kind == PageKind::Thp && s.kb == 2048);
    CHECK(Pages::parse_one("2mb", &s) && s.kind == PageKind::Thp && s.kb == 2048);
    CHECK(Pages::parse_one("64k", &s) && s.kind == PageKind::Thp && s.kb == 64);
    CHECK(Pages::parse_one("hugetlb:1g", &s) && s.kind == PageKind::Hugetlb && s.kb == 1048576);
    CHECK(Pages::parse_one("1g", &s) && s.kind == PageKind::Hugetlb);
    CHECK(Pages::parse_one("4096", &s) && s.kb == 4096);
    CHECK(!Pages::parse_one("3k", &s) && !Pages::parse_one("", &s) && !Pages::parse_one("2x", &s) && !Pages::parse_one("hugetlb:4k", &s));
    CHECK((PageSize { PageKind::Thp, 64 }.spec() == "64k") && (PageSize { PageKind::Hugetlb, 2048 }.spec() == "hugetlb:2m"));
    CHECK((PageSize { PageKind::Thp, 2048 }.name() == "2 MB"));
    Pages &pg = Pages::get();
    std::string err;
    auto v = pg.parse("4k", &err);
    CHECK(err.empty() && v.size() == 1 && v[0].kb == 4);
    v = pg.parse("auto", &err);
    CHECK(err.empty() && !v.empty());
    v = pg.parse("4k, 4k ,current", &err);
    CHECK(err.empty() && v.size() == 3);
    v = pg.parse("bogus", &err);
    CHECK(!err.empty() && v.empty());
    v = pg.parse("", &err);
    CHECK(!err.empty());
    for (const auto &o : pg.options())   // non-root: THP sizes other than the current one are refused
        if (o.size.kind == PageKind::Thp && !o.usable) {
            pg.parse(o.size.spec(), &err);
            CHECK(err.find("root") != std::string::npos);
        }
}

static void t_page_iteration()
{
    Engine e;
    Config c = small(2, 64);
    c.pages = Pages::get().auto_set();
    if (c.pages.size() < 2) c.pages = { PageSize {}, PageSize {} };
    c.rotate_percent = 50;
    c.coverage_limit = 300;   // 6 phases
    std::string err;
    CHECK(e.start(c, &err));
    std::set<unsigned> phases;
    std::set<std::string> names;
    while (e.running()) {
        Snapshot s = e.snapshot();
        if (s.state == State::Running) { phases.insert(s.phase); names.insert(s.page.spec()); }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    e.wait();
    Snapshot s = e.snapshot();
    auto msgs = e.take_messages();
    int phase_msgs = 0;
    for (auto &m : msgs) phase_msgs += m.rfind("phase ", 0) == 0;
    CHECK(s.reason == StopReason::Coverage && s.errors == 0);
    CHECK(phase_msgs >= 5);
    CHECK(phases.size() >= 2);
    CHECK(!names.empty());
}

static void t_engine_clean()
{
    Engine e;
    Config c = small(4, 128);
    c.coverage_limit = 300;
    Snapshot s = run(e, c);
    CHECK(s.state == State::Finished && s.reason == StopReason::Coverage);
    CHECK(s.errors == 0 && s.coverage >= 3.0 && s.test_bytes == 128ull << 20);
    CHECK(s.threads.size() == 4 && s.speed_mb_s > 0);
    for (auto &t : s.threads) CHECK(t.coverage >= 3.0);   // the limit holds for every thread, not on average
    CHECK(s.min_thread_coverage >= 3.0);
}

static void t_tail_block()   // 6 MB region = one 4 MB block + a 2 MB tail: all of it must be verified
{
    Engine e;
    Config c = small(1, 6);
    c.coverage_limit = 100;
    c.inject_errors = 3;   // flips at 1.5, 3 and 4.5 MB
    Snapshot s = run(e, c);
    CHECK(s.test_bytes == 6u << 20 && s.errors == 3);
    bool tail = false;
    for (auto &r : e.errors()) tail |= r.offset >= 4u << 20;
    CHECK(tail);
}

static void t_engine_errors()
{
    Engine e;
    Config c = small(1, 32);
    c.inject_errors = 5;
    Snapshot s = run(e, c);
    CHECK(s.errors == 5 && s.reason == StopReason::Coverage);
    auto recs = e.errors();
    CHECK(recs.size() == 5);
    for (auto &r : recs) CHECK(__builtin_popcountll(r.expected ^ r.actual) == 1 && r.thread == 0 && r.phase == 0);
#if defined(__x86_64__)
    for (auto &r : recs) CHECK(r.repeatable);   // the flips are in memory: still wrong when re-read from DRAM
#endif
    std::string sum = error_summary(recs);
    CHECK(sum.find("5 recorded error(s) at 5 location(s)") == 0);
    CHECK(error_summary({}).empty());
}

static void t_error_limit()
{
    Engine e;
    Config c = small(1, 32);
    c.inject_errors = 5;
    c.error_limit = 1;
    c.coverage_limit = 0;
    Snapshot s = run(e, c, 30);
    CHECK(s.reason == StopReason::Errors && s.errors >= 1 && s.errors < 5);
}

static void t_cache_modes()
{
    for (CacheMode m : { CacheMode::Disabled, CacheMode::WriteCombine, CacheMode::Default, CacheMode::Enabled })
        for (RngMode r : { RngMode::Default, RngMode::Xorwow }) {
            Engine e;
            Config c = small(2, 32);
            c.cache = m;
            c.rng = r;
            c.stress_fpu = m == CacheMode::Enabled;
            c.coverage_limit = 100;
            Snapshot s = run(e, c);
            CHECK(s.errors == 0 && s.reason == StopReason::Coverage);
        }
}

static void t_history()
{
    std::string path = std::string(getenv("XDG_STATE_HOME") ? getenv("XDG_STATE_HOME") : "/tmp") + "/hist-test.log";
    History h(path);
    h.clear();
    Config c = small();
    h.begin(c);
    h.error(1, 5, 0.1);
    Snapshot s;
    s.errors = 1;
    s.elapsed_s = 65;
    s.coverage = 1.5;
    h.end(s, 1234.5, 12.3);
    std::string t = h.read();
    CHECK(t.find(" ► TESTING:\t64 / 2") != std::string::npos);
    CHECK(t.find("    Error 1:\t0:00:00:05") != std::string::npos);
    CHECK(t.find(" ► STOPPED:\t1 Error\n    MemUsage:\t12.3 %\n    Duration:\t0:00:01:05\n    Coverage:\t150 %\n    MaxSpeed:\t1234.500") != std::string::npos);
    h.begin(c);   // second entry, never stopped
    h.mark_crash();
    t = h.read();
    CHECK(t.size() > 6 && t.substr(t.size() - 9) == "! CRASH !");
    h.mark_crash();   // only once
    CHECK(h.read() == t);
    CHECK(h.remove_last());
    CHECK(h.read().find("CRASH") == std::string::npos && h.read().find("1 Error") != std::string::npos);
    Snapshot none;
    h.end(none, 0, 0);
    CHECK(h.read().find("Cancelled") != std::string::npos);
    Snapshot failed;   // an aborted run is not a pass, even before any speed was recorded
    failed.reason = StopReason::Failure;
    h.begin(c);
    h.end(failed, 0, 0);
    auto last = [&] { std::string t = h.read(); return t.substr(t.rfind(" \n\n")); };
    CHECK(last().find("ABORTED") != std::string::npos && last().find("PASS") == std::string::npos);
    Snapshot hot;   // DIMM temperatures and ECC counts go into the entry
    hot.elapsed_s = 1;
    hot.coverage = 1;
    hot.dimm_start_c = 40;
    hot.dimm_now_c = 45;
    hot.dimm_max_c = 50;
    hot.ecc_ce = 2;
    hot.ecc_ue = 0;
    h.begin(c);
    h.error(1, 6, 0.1, 51.5);
    h.end(hot, 100, 1);
    CHECK(last().find("    Error 1:\t0:00:00:06\tDIMM 51.5 °C") != std::string::npos);
    CHECK(last().find("** PASS ** (2 ECC-corrected, 0 uncorrected)") != std::string::npos);
    CHECK(last().find("DimmTemp:\t40.0 → 45.0 °C (max 50.0)") != std::string::npos);
    h.clear();
    CHECK(h.read().empty());
    CHECK(format_duration(90061) == "1:01:01:01");
}

static void t_settings()
{
    std::string path = std::string(getenv("XDG_CONFIG_HOME") ? getenv("XDG_CONFIG_HOME") : "/tmp") + "/settings-test.conf";
    Settings a;
    a.size_auto = false;
    a.size_mb = 12345;
    a.threads = 7;
    a.cache = CacheMode::WriteCombine;
    a.rng = RngMode::Xorwow;
    a.priority = Priority::Idle;
    a.iterate_pages = true;
    a.page_set = "2m,4k";
    a.rotate_percent = 250;
    a.dark_theme = false;
    a.window_geometry = "abc=";
    CHECK(a.save(path));
    Settings b;
    CHECK(b.load(path));
    CHECK(!b.size_auto && b.size_mb == 12345 && b.threads == 7 && b.cache == CacheMode::WriteCombine && b.rng == RngMode::Xorwow);
    CHECK(b.priority == Priority::Idle && b.iterate_pages && b.page_set == "2m,4k" && b.rotate_percent == 250 && !b.dark_theme);
    CHECK(b.window_geometry == "abc=");
    Settings c;
    c.size_percent = 500;
    c.poll_ms = 1;
    c.error_limit = 1000;
    c.clamp();
    CHECK(c.size_percent == 99 && c.poll_ms == 10 && c.error_limit == 100);
    c.error_limit = 0;   // 0 would mean "off" to the engine although stop_on_error is set
    c.coverage_limit = 0;
    c.clamp();
    CHECK(c.error_limit == 1 && c.coverage_limit == 1);
    Settings d;   // auto size rounds to the thread count (KGuiX)
    d.threads = 3;
    if (d.resolved_threads() == 3) CHECK(d.resolved_size_mb(1000) == 948);
    std::filesystem::remove(path);
}

static void t_meminfo()
{
    MemInfo m = parse_meminfo("MemTotal:       65594628 kB\nMemFree:  100 kB\nMemAvailable:   59787332 kB\nSwapTotal: 8 kB\n"
                              "HugePages_Total:       4\nHugePages_Free: 3\nHugepagesize:       2048 kB\nbogus line\n");
    CHECK(m.total_kb == 65594628 && m.available_kb == 59787332 && m.free_kb == 100 && m.swap_total_kb == 8);
    CHECK(m.hugetlb_total == 4 && m.hugetlb_free == 3 && m.hugepagesize_kb == 2048);
    CHECK(read_meminfo().total_kb > 0);
}

static void t_dmi()
{
    // one type 17 (SMBIOS 3.x, 0x5C bytes), 16 GB DDR5 6000, then end-of-table
    std::string t(0x5C, '\0');
    t[0] = 17; t[1] = 0x5C;
    t[0x0C] = (char)0xFF; t[0x0D] = 0x7F;                        // size in extended field
    uint32_t ext = 16384;
    memcpy(&t[0x1C], &ext, 4);
    t[0x10] = 1; t[0x11] = 2; t[0x12] = 0x22; t[0x17] = 3; t[0x1A] = 4;
    uint16_t sp = 6000, cs = 5600;
    memcpy(&t[0x15], &sp, 2);
    memcpy(&t[0x20], &cs, 2);
    t += std::string("DIMM_A1\0BANK 0\0Kingston\0KF560C30-16  \0\0", 40);
    t += std::string("\x7f\x04\x00\x00\x00\x00", 6);
    auto d = parse_dmi_memory(t);
    CHECK(d.size() == 1);
    if (d.size() == 1) {
        CHECK(d[0].size_mb == 16384 && d[0].type == "DDR5" && d[0].speed_mts == 6000 && d[0].configured_mts == 5600);
        CHECK(d[0].locator == "DIMM_A1" && d[0].manufacturer == "Kingston" && d[0].part == "KF560C30-16");
    }
    CHECK(parse_dmi_memory(std::string("\x11\x02", 2)).empty());   // truncated: no crash
}

static void t_topology()
{
    CHECK((parse_cpulist("0-3,8,10-11") == std::vector<int> { 0, 1, 2, 3, 8, 10, 11 }));
    CHECK(parse_cpulist("").empty() && parse_cpulist("5-2").empty());
    Topology t = read_topology();
    CHECK(!t.cpus.empty() && t.physical_cores() >= 1 && t.physical_cores() <= (int)t.cpus.size());
    auto o = t.pin_order();   // only the CPUs this process may run on
    CHECK(!o.empty() && o.size() <= t.cpus.size());
    CHECK(std::set<int>(o.begin(), o.end()).size() == o.size());
    CHECK(t.nodes >= 1);
}

static void t_duration_stop()
{
    Engine e;
    Config c = small(2, 64);
    c.coverage_limit = 0;
    c.duration_s = 1;
    Snapshot s = run(e, c, 30);
    CHECK(s.reason == StopReason::Duration && s.elapsed_s >= 1 && s.elapsed_s < 5);
}

static void t_stop_and_restart()
{
    Engine e;
    Config c = small(2, 64);
    c.coverage_limit = 0;
    std::string err;
    CHECK(e.start(c, &err));
    Engine other;   // one test at a time
    CHECK(!other.start(c, &err) && err.find("already running") != std::string::npos);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    e.stop();
    e.wait();
    Snapshot s = e.snapshot();
    CHECK(s.state == State::Finished && s.reason == StopReason::User && s.errors == 0);
    c.coverage_limit = 100;
    s = run(e, c);   // same engine again
    CHECK(s.reason == StopReason::Coverage && s.coverage >= 1.0);
    s = run(other, c);   // lock released
    CHECK(s.reason == StopReason::Coverage);
    c.size_mb = 5;   // 2 threads x 2 MiB regions = 4 of 5 MB: the shortfall is reported
    s = run(e, c);
    bool warned = false;
    for (auto &m : e.take_messages()) warned |= m.rfind("testing 4 of the 5 MB", 0) == 0;
    CHECK(warned && s.test_bytes == 4u << 20);
    CHECK(!e.start(Config { .size_mb = 0 }, &err) && !err.empty());
    CHECK(!e.start(Config { .size_mb = (1ull << 44) + 64 }, &err) && !err.empty());   // bytes overflow 64 bits
}

int main(int argc, char **argv)
{
    std::map<std::string, std::function<void()>> cases = {
        { "pattern", t_pattern }, { "rng_modes", t_rng_modes }, { "cli_args", t_cli_args }, { "page_parse", t_page_parse },
        { "page_iteration", t_page_iteration }, { "engine_clean", t_engine_clean }, { "engine_errors", t_engine_errors }, { "tail_block", t_tail_block },
        { "error_limit", t_error_limit }, { "cache_modes", t_cache_modes }, { "history", t_history }, { "settings", t_settings },
        { "meminfo", t_meminfo }, { "dmi", t_dmi }, { "topology", t_topology }, { "duration_stop", t_duration_stop },
        { "stop_and_restart", t_stop_and_restart },
    };
    if (argc < 2) {
        for (auto &[n, f] : cases) { fprintf(stderr, "== %s\n", n.c_str()); f(); }
    } else if (cases.count(argv[1])) cases[argv[1]]();
    else { fprintf(stderr, "unknown case %s\n", argv[1]); return 2; }
    if (failures) fprintf(stderr, "%d check(s) failed\n", failures);
    return failures ? 1 : 0;
}
