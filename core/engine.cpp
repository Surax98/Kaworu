#include "engine.h"
#include "sysinfo.h"
#include <algorithm>
#include <atomic>
#include <barrier>
#include <mutex>
#include <numeric>
#include <thread>
#include <tuple>
#include <utility>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <set>
#include <sys/file.h>
#include <sys/random.h>
#include <sys/resource.h>
#include <unistd.h>
#if defined(__x86_64__)
#include <immintrin.h>
#endif

namespace kaworu {

const char *to_string(CacheMode m)
{
    static const char *n[] = { "disabled", "writecombine", "default", "enabled" };
    return n[(int)m];
}
const char *to_string(RngMode m) { return m == RngMode::Xorwow ? "xorwow" : "default"; }
const char *to_string(Priority p)
{
    static const char *n[] = { "idle", "normal", "high", "realtime" };
    return n[(int)p];
}
const char *to_string(State s)
{
    static const char *n[] = { "idle", "allocating", "running", "stopping", "finished" };
    return n[(int)s];
}
const char *to_string(StopReason r)
{
    static const char *n[] = { "none", "stopped by user", "coverage limit reached", "error limit reached",
                               "duration reached", "failure" };
    return n[(int)r];
}

// ---------------------------------------------------------------- patterns
static inline uint64_t mix64(uint64_t z)
{
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
}
uint64_t splitmix(uint64_t x) { return mix64(x + 0x9e3779b97f4a7c15ull); }

namespace {
struct SplitGen {   // splitmix64 stream: every word independent, cheap to regenerate
    uint64_t s;
    SplitGen(uint64_t seed, uint64_t index) : s(seed ^ splitmix(index)) {}
    uint64_t next() { return mix64(s += 0x9e3779b97f4a7c15ull); }
};
struct XorwowGen {  // Marsaglia xorwow, 2 outputs per word
    uint32_t x, y, z, w, v, d;
    XorwowGen(uint64_t seed, uint64_t index)
    {
        uint64_t a = splitmix(seed ^ splitmix(index)), b = splitmix(a);
        x = (uint32_t)a | 1; y = (uint32_t)(a >> 32); z = (uint32_t)b; w = (uint32_t)(b >> 32); v = (uint32_t)splitmix(b);
        d = 6615241u + (uint32_t)index;
    }
    uint32_t next32()
    {
        uint32_t t = x ^ (x >> 2);
        x = y; y = z; z = w; w = v;
        v = (v ^ (v << 4)) ^ (t ^ (t << 1));
        return v + (d += 362437u);
    }
    uint64_t next() { uint64_t hi = next32(); return hi << 32 | next32(); }
};

template <class G> void fill_t(uint64_t *p, size_t n, G g, bool streaming)
{
#if defined(__x86_64__)
    if (streaming) {
        for (size_t i = 0; i < n; i++) _mm_stream_si64((long long *)&p[i], (long long)g.next());
        _mm_sfence();
        return;
    }
#endif
    (void)streaming;
    for (size_t i = 0; i < n; i++) p[i] = g.next();
}

template <class G> size_t verify_t(const uint64_t *p, size_t n, G g, size_t *first_bad, uint64_t *first_actual)
{
    size_t bad = 0;
    for (size_t i = 0; i < n; i++) {
        const uint64_t v = p[i];
        if (v != g.next()) [[unlikely]] {
            if (!bad && first_bad) *first_bad = i;
            if (!bad && first_actual) *first_actual = v;
            bad++;
        }
    }
    return bad;
}

// (index, expected) of mismatches on a re-read, always including `first`: a read error may not repeat.
template <class G> void scan_t(const uint64_t *p, size_t n, G g, size_t first, std::vector<std::pair<size_t, uint64_t>> &out, size_t max)
{
    for (size_t i = 0; i < n && out.size() < max; i++) {
        uint64_t e = g.next();
        if (i == first || p[i] != e) out.emplace_back(i, e);
    }
}
}   // namespace

void fill_pattern(uint64_t *p, size_t n, uint64_t seed, uint64_t index, RngMode rng, bool streaming)
{
    if (rng == RngMode::Xorwow) fill_t(p, n, XorwowGen(seed, index), streaming);
    else fill_t(p, n, SplitGen(seed, index), streaming);
}

size_t verify_pattern(const uint64_t *p, size_t n, uint64_t seed, uint64_t index, RngMode rng, size_t *first_bad, uint64_t *first_actual)
{
    return rng == RngMode::Xorwow ? verify_t(p, n, XorwowGen(seed, index), first_bad, first_actual)
                                  : verify_t(p, n, SplitGen(seed, index), first_bad, first_actual);
}

static void flush_lines(const void *p, size_t n)
{
#if defined(__x86_64__)
    for (size_t o = 0; o < n; o += 64) _mm_clflush((const char *)p + o);
    _mm_mfence();
#else
    (void)p; (void)n;
#endif
}

static double fpu_burn(size_t n)   // dependent multiply-add chains to load the FP units
{
    double a[8] = { 1.1, 1.2, 1.3, 1.4, 1.5, 1.6, 1.7, 1.8 };
    for (size_t i = 0; i < n; i++)
        for (double &x : a) x = x * 0.999999999 + 1e-9;
    double s = 0;
    for (double x : a) s += x;
    return s;
}

static uint64_t random_u64()
{
    uint64_t v = 0;
    if (getrandom(&v, sizeof v, 0) != (ssize_t)sizeof v)
        v = (uint64_t)std::chrono::steady_clock::now().time_since_epoch().count() ^ (uint64_t)getpid() << 32;
    return v;
}

// ---------------------------------------------------------------- helpers
std::string format_duration(double s)
{
    long t = s > 0 ? (long)s : 0;
    char b[48];
    snprintf(b, sizeof b, "%ld:%02ld:%02ld:%02ld", t / 86400, t / 3600 % 24, t / 60 % 60, t % 60);
    return b;
}

double next_full_coverage_s(double cov, uint64_t size_mb, double speed)
{
    if (speed <= 0) return -1;
    double next = std::floor(cov + 1.0);
    return (next - cov) * (double)size_mb / speed;
}

double finish_s(double cov, double limit_percent, uint64_t size_mb, double speed)
{
    if (speed <= 0 || limit_percent <= 0) return -1;
    return std::max(0.0, limit_percent / 100.0 - cov) * (double)size_mb / speed;
}

double RateMeter::add(double t, uint64_t bytes)
{
    if (t0_ < 0 || t < t0_ || bytes < b0_) { t0_ = t; b0_ = bytes; return rate_ = 0; }
    if (t - t0_ >= 0.5) {
        rate_ = (double)(bytes - b0_) / 1048576.0 / (t - t0_);
        t0_ = t;
        b0_ = bytes;
    }
    return rate_;
}

bool InstanceLock::acquire(std::string *error)
{
    if (fd_ >= 0) return true;
    const char *rt = getenv("XDG_RUNTIME_DIR");
    std::string path = rt && *rt ? std::string(rt) + "/kaworu.lock" : "/tmp/kaworu-" + std::to_string(getuid()) + ".lock";
    fd_ = open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd_ < 0) return true;   // can't create a lock file: don't block testing over it
    if (flock(fd_, LOCK_EX | LOCK_NB) == 0) return true;
    close(fd_);
    fd_ = -1;
    if (error) *error = "another Kaworu test is already running (" + path + ")";
    return false;
}

void InstanceLock::release()
{
    if (fd_ >= 0) { flock(fd_, LOCK_UN); close(fd_); fd_ = -1; }
}

// ---------------------------------------------------------------- engine
static double now_s()
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

namespace {
struct PerThread {
    std::atomic<uint64_t> verified { 0 }, errors { 0 };
    std::atomic<uint64_t> phase_base { 0 };   // `verified` when this thread's current phase began
    std::atomic<int> cpu { -1 };
    std::atomic<bool> active { false };
    bool reached = false;   // this thread's own coverage limit; touched by its worker only
};
}   // namespace

struct Engine::Impl {
    Config cfg;
    std::vector<std::thread> workers;
    std::thread controller;
    std::unique_ptr<std::barrier<>> bar;
    std::unique_ptr<PerThread[]> per;
    std::vector<int> cpus;   // pin target per worker, -1 = none
    std::vector<int> nodes;  // NUMA node per worker, -1 = leave to the kernel
    size_t region_bytes = 0;
    uint64_t test_bytes = 0, phase_target = 0;

    std::atomic<int> state { (int)State::Idle }, reason { (int)StopReason::None };
    std::atomic<bool> stop_req { false }, finished { false };
    std::atomic<uint64_t> verified { 0 }, errors { 0 };
    std::atomic<unsigned> testing { 0 }, phase { 0 }, unlocked { 0 };
    std::atomic<unsigned> at_limit { 0 }, phase_done { 0 };   // threads past their coverage limit / phase share
    std::atomic<double> backed { -1 }, t_start { 0 }, t_end { -1 };
    std::atomic<double> dimm_start { -1 }, dimm_max { -1 }, dimm_now { -1 };
    std::atomic<int64_t> ecc_ce { -1 }, ecc_ue { -1 };
    uint64_t ecc_ce0 = 0, ecc_ue0 = 0;
    bool edac = false;
    int pagemap = -1;   // /proc/self/pagemap, root only (PFNs read as 0 otherwise)
    uint64_t seed_base = 0;
    InstanceLock lock;

    ~Impl() { if (pagemap >= 0) close(pagemap); }

    mutable std::mutex mu;   // everything below
    PageSize page;
    std::vector<ErrorRecord> errs;
    std::vector<std::string> msgs;
    std::set<std::string> said;

    void msg(const std::string &m, bool once = false)
    {
        std::lock_guard g(mu);
        if (once && !said.insert(m).second) return;
        msgs.push_back(m);
    }
    void request_stop(StopReason r)
    {
        int none = (int)StopReason::None;
        reason.compare_exchange_strong(none, (int)r);
        stop_req = true;
    }
    double elapsed() const
    {
        double e = t_end.load();
        return e >= 0 ? e : std::max(0.0, now_s() - t_start.load());
    }

    void setup_thread(unsigned t);
    void worker(unsigned t);
    void test_loop(unsigned t, Region &r, unsigned ph, PageSize pg);
    void record(unsigned t, unsigned ph, const uint64_t *block, size_t words, uint64_t seed, uint64_t index, size_t bad,
                size_t first, uint64_t first_actual, uint64_t offset, const PageSize &pg);
    uint64_t phys_of(const void *p) const;
    void sample();
    void run_controller();
};

void Engine::Impl::setup_thread(unsigned t)
{
    if (cpus[t] >= 0) {
        cpu_set_t set;
        CPU_ZERO(&set);
        CPU_SET(cpus[t], &set);
        if (pthread_setaffinity_np(pthread_self(), sizeof set, &set) == 0) per[t].cpu = cpus[t];
        else msg("can't pin some threads to their CPU: they run unpinned", true);
    }
    switch (cfg.priority) {
    case Priority::Idle: {
        sched_param sp {};
        sched_setscheduler(0, SCHED_IDLE, &sp);   // pid 0 = this thread
        break;
    }
    case Priority::High:
        if (setpriority(PRIO_PROCESS, (id_t)gettid(), -10) != 0)
            msg("priority high: needs CAP_SYS_NICE or root (" + std::string(strerror(errno)) + "), running at normal priority", true);
        break;
    case Priority::Realtime: {
        sched_param sp {};
        sp.sched_priority = 1;
        if (sched_setscheduler(0, SCHED_RR, &sp) != 0)
            msg("priority realtime: needs root (" + std::string(strerror(errno)) + "), running at normal priority", true);
        break;
    }
    case Priority::Normal: break;
    }
}

uint64_t Engine::Impl::phys_of(const void *p) const
{
    static const uint64_t ps = (uint64_t)sysconf(_SC_PAGESIZE);
    uint64_t ent = 0, a = (uintptr_t)p;
    if (pagemap < 0 || pread(pagemap, &ent, sizeof ent, (off_t)(a / ps * sizeof ent)) != (ssize_t)sizeof ent || !(ent >> 63)) return 0;
    const uint64_t pfn = ent & ((1ull << 55) - 1);
    return pfn ? pfn * ps + a % ps : 0;
}

void Engine::Impl::sample()   // controller: DIMM temperature and EDAC counters, about once a second
{
    const double t = dimm_temperature(read_temperatures());
    dimm_now = t;
    if (t >= 0 && dimm_start < 0) dimm_start = t;
    if (t > dimm_max) dimm_max = t;
    uint64_t ce = 0, ue = 0;
    if (edac && read_edac(&ce, &ue)) { ecc_ce = (int64_t)(ce - ecc_ce0); ecc_ue = (int64_t)(ue - ecc_ue0); }
}

void Engine::Impl::record(unsigned t, unsigned ph, const uint64_t *block, size_t words, uint64_t seed, uint64_t index, size_t bad,
                          size_t first, uint64_t first_actual, uint64_t offset, const PageSize &pg)
{
    per[t].errors += bad;
    uint64_t total = errors += bad;
    size_t room;
    {
        std::lock_guard g(mu);
        room = errs.size() < 1000 ? std::min<size_t>(16, 1000 - errs.size()) : 0;
    }
    if (room) {   // scanned without the lock: a 4 MiB re-read would stall snapshots and the other threads
        std::vector<std::pair<size_t, uint64_t>> found;
        if (cfg.rng == RngMode::Xorwow) scan_t(block, words, XorwowGen(seed, index), first, found, room);
        else scan_t(block, words, SplitGen(seed, index), first, found, room);
        const double cov = test_bytes ? (double)verified.load() / (double)test_bytes : 0, when = elapsed(), dimm = dimm_now;
        std::vector<ErrorRecord> recs;
        for (auto &[i, e] : found) {
            const volatile uint64_t *w = (const volatile uint64_t *)block + i;
            const uint64_t seen = i == first ? first_actual : *w;
            flush_lines((const void *)w, 8);   // the re-read below comes from DRAM (x86-64), not the cache the verify filled
            const bool stored = *w != e;
            recs.push_back({ when, cov, t, ph, offset + i * 8, e, seen, pg.name(), stored, phys_of((const void *)w), dimm });
        }
        std::lock_guard g(mu);
        for (auto &r : recs) if (errs.size() < 1000) errs.push_back(std::move(r));
    }
    if (cfg.error_limit && total >= cfg.error_limit) request_stop(StopReason::Errors);
}

void Engine::Impl::test_loop(unsigned t, Region &r, unsigned ph, PageSize pg)
{
    const size_t block = std::min<size_t>(r.len, 4u << 20), nblocks = (r.len + block - 1) / block;
    auto len = [&](size_t b) { return std::min(block, r.len - b * block); };   // the last block may be shorter
    const bool stream = cfg.cache == CacheMode::WriteCombine || cfg.cache == CacheMode::Disabled;
    const bool flush = cfg.cache == CacheMode::Default || cfg.cache == CacheMode::Disabled;
    const bool rotate = cfg.pages.size() > 1;
    // Limits are per thread: with an aggregate, fast threads (P-cores, lone SMT threads) would cover for slow ones.
    const uint64_t cov_limit = cfg.coverage_limit > 0 ? (uint64_t)(cfg.coverage_limit / 100.0 * (double)r.len) : 0;
    const uint64_t phase_share = phase_target / cfg.threads;
    uint64_t in_phase = 0;
    per[t].phase_base = per[t].verified.load();
    bool phase_reached = false;
    volatile double sink = 0;
    for (uint64_t pass = 0;; pass++) {
        const uint64_t seed = cfg.rng == RngMode::Default ? random_u64() : splitmix(seed_base + ((uint64_t)t << 40) + ((uint64_t)ph << 24) + pass);
        for (size_t b = 0; b < nblocks; b++) {
            if (stop_req || (rotate && phase_done == cfg.threads)) return;
            fill_pattern((uint64_t *)(r.ptr + b * block), len(b) / 8, seed, b, cfg.rng, stream);
        }
        if (cfg.inject_errors && t == 0 && ph == 0 && pass == 0) {
            const size_t words = r.len / 8;
            for (unsigned k = 0; k < cfg.inject_errors; k++)
                ((volatile uint64_t *)r.ptr)[(k + 1) * (words / (cfg.inject_errors + 1))] ^= 1ull << (k % 64);
        }
        for (size_t b = 0; b < nblocks; b++) {
            if (stop_req) return;
            const uint64_t *p = (const uint64_t *)(r.ptr + b * block);
            const size_t n = len(b);
            if (flush) flush_lines(p, n);
            size_t first = 0;
            uint64_t first_actual = 0;
            const size_t bad = verify_pattern(p, n / 8, seed, b, cfg.rng, &first, &first_actual);
            if (bad) [[unlikely]] record(t, ph, p, n / 8, seed, b, bad, first, first_actual, b * block, pg);
            if (cfg.stress_fpu) sink = sink + fpu_burn(n / 64);
            const uint64_t mine = per[t].verified += n;
            verified += n;
            in_phase += n;
            if (cov_limit && !per[t].reached && mine >= cov_limit) {   // this thread is done; it keeps testing until all are
                per[t].reached = true;
                if (++at_limit == cfg.threads) request_stop(StopReason::Coverage);
            }
            if (rotate && !phase_reached && in_phase >= phase_share) { phase_reached = true; phase_done++; }
            if (rotate && phase_done == cfg.threads) return;
        }
    }
}

void Engine::Impl::worker(unsigned t)
{
    setup_thread(t);
    for (;;) {
        bar->arrive_and_wait();   // A: controller picked this phase's page size
        if (finished) break;
        PageSize pg;
        {
            std::lock_guard g(mu);
            pg = page;
        }
        unsigned ph = phase;
        Region r = Pages::get().allocate(pg, region_bytes, nodes[t], cfg.lock_memory, &stop_req);
        if (!r.ptr) {
            msg("thread " + std::to_string(t) + ": " + r.note);
            request_stop(StopReason::Failure);
        } else {
            if (!r.note.empty()) msg(r.note, true);
            if (cfg.lock_memory && !r.locked) unlocked++;
            if (!(r.got == pg)) {
                std::lock_guard g(mu);
                page = r.got;   // fallback: report what is really tested
            }
        }
        bar->arrive_and_wait();   // B: all allocated
        bar->arrive_and_wait();   // C: go
        if (r.ptr && !stop_req) {
            per[t].active = true;
            test_loop(t, r, ph, r.got);
            per[t].active = false;
        }
        testing--;
        Pages::release(r);
        bar->arrive_and_wait();   // D: all memory released
    }
}

void Engine::Impl::run_controller()
{
    Pages &pages = Pages::get();
    for (unsigned ph = 0;; ph++) {
        const PageSize pg = cfg.pages[ph % cfg.pages.size()];
        if (stop_req) finished = true;
        long nr_before = -1;
        if (!finished) {
            pages.activate(pg);
            {
                std::lock_guard g(mu);
                page = pg;
            }
            nr_before = pg.kind == PageKind::Thp && pg.kb != 2048 ? pages.nr_anon(pg.kb) : -1;
            phase = ph;
            phase_done = 0;
            unlocked = 0;
            backed = -1;
            state = (int)State::Allocating;
        }
        bar->arrive_and_wait();   // A
        if (finished) break;
        bar->arrive_and_wait();   // B
        PageSize got;
        {
            std::lock_guard g(mu);
            got = page;
        }
        double b = pages.backed_percent(got, (uint64_t)region_bytes * cfg.threads, nr_before);
        backed = b;
        std::string m = "phase " + std::to_string(ph + 1) + ": " + got.name() + " pages";
        if (b >= 0 && got.kind == PageKind::Thp) {
            char pct[32];
            snprintf(pct, sizeof pct, " (%.0f%% of memory on %s pages)", b, got.name().c_str());
            m += pct;
            if (b < 90)   // the size is enabled (parse checked), so the rest fell back to 4 KB on fragmented memory
                m += "; the rest is on smaller pages because free memory is fragmented: drop caches and compact first"
                     " (sync; echo 3 | sudo tee /proc/sys/vm/drop_caches; echo 1 | sudo tee /proc/sys/vm/compact_memory)";
        }
        msg(m);
        if (unlocked && ph == 0) {
            auto pv = read_privileges();
            char exe[512] = "kaworu";
            ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
            if (n > 0) exe[n] = 0;
            msg("memory not locked in RAM (RLIMIT_MEMLOCK " + std::to_string(pv.memlock_cur >> 20) +
                    " MB, no CAP_IPC_LOCK): the kernel may swap parts out untested. Fix once:  sudo setcap cap_ipc_lock+ep " + exe,
                true);
        }
        testing = cfg.threads;
        if (!stop_req) state = (int)State::Running;
        bar->arrive_and_wait();   // C
        for (double last = now_s(); testing > 0;) {
            if (now_s() - last >= 1) { sample(); last = now_s(); }
            if (cfg.duration_s > 0 && elapsed() >= cfg.duration_s) request_stop(StopReason::Duration);
            if (stop_req && state == (int)State::Running) state = (int)State::Stopping;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        if (stop_req) state = (int)State::Stopping;
        bar->arrive_and_wait();   // D
    }
    pages.restore();
    sample();
    t_end = now_s() - t_start;
    lock.release();
    state = (int)State::Finished;
}

Engine::Engine() : d(std::make_unique<Impl>()) {}
Engine::~Engine()
{
    stop();
    wait();
}

bool Engine::running() const
{
    State s = (State)d->state.load();
    return s != State::Idle && s != State::Finished;
}

bool Engine::start(const Config &cfg, std::string *error)
{
    auto fail = [&](const std::string &e) { if (error) *error = e; return false; };
    if (running()) return fail("a test is already running");
    wait();
    if (cfg.threads < 1 || cfg.threads > 4096) return fail("thread count must be 1..4096");
    if (cfg.pages.empty()) return fail("no page size selected");
    if (cfg.size_mb < 1) return fail("test size must be at least 1 MB");
    if (cfg.size_mb > UINT64_MAX >> 20) return fail("test size too large");   // the byte count would wrap
    if (!(cfg.rotate_percent > 0)) return fail("page rotation coverage must be above 0%");
    uint64_t align = 2u << 20;
    for (const auto &p : cfg.pages) align = std::max(align, Pages::align_bytes(p));
    const size_t region = (size_t)(cfg.size_mb * 1048576 / cfg.threads / align * align);
    if (!region)
        return fail("test size too small: " + std::to_string(cfg.threads) + " threads need at least " +
                    std::to_string(cfg.threads * (align >> 20)) + " MB with these page sizes");
    const MemInfo mi = read_meminfo();
    if (mi.available_kb && (uint64_t)region * cfg.threads > mi.available_kb * 1024)
        return fail("test size " + std::to_string((uint64_t)region * cfg.threads >> 20) + " MB exceeds available memory (" +
                    std::to_string(mi.available_kb >> 10) + " MB)");
    d = std::make_unique<Impl>();   // fresh counters; the old Impl's threads are joined
    if (!d->lock.acquire(error)) return false;
    cfg_ = cfg;
    Impl &m = *d;
    m.cfg = cfg;
    m.region_bytes = region;
    m.test_bytes = (uint64_t)region * cfg.threads;
    m.phase_target = std::max<uint64_t>(4u << 20, (uint64_t)(cfg.rotate_percent / 100.0 * (double)m.test_bytes));
    m.seed_base = random_u64();
    m.per = std::make_unique<PerThread[]>(cfg.threads);
    if (m.test_bytes < cfg.size_mb * 1048576 / 10 * 9)
        m.msg("testing " + std::to_string(m.test_bytes >> 20) + " of the " + std::to_string(cfg.size_mb) +
              " MB asked: every thread's region is a whole number of " + std::to_string(align >> 20) +
              " MB pages; use fewer threads or leave out hugetlb:1g");
    if (geteuid() == 0) m.pagemap = open("/proc/self/pagemap", O_RDONLY | O_CLOEXEC);
    m.edac = read_edac(&m.ecc_ce0, &m.ecc_ue0);
    if (m.edac) m.ecc_ce = m.ecc_ue = 0;
    m.sample();
    const Topology topo = read_topology();
    const auto order = topo.pin_order();
    for (unsigned t = 0; t < cfg.threads; t++) {
        int c = cfg.pin_threads && !order.empty() ? order[t % order.size()] : -1;
        m.cpus.push_back(c);
        int node = -1;
        if (topo.nodes > 1 && c >= 0)
            for (const Cpu &x : topo.cpus) if (x.id == c) node = x.node;
        m.nodes.push_back(node);
    }

    // Let the kernel lock as much as we're allowed to, and kill the test before other programs if memory runs out.
    struct rlimit rl {};
    if (!getrlimit(RLIMIT_MEMLOCK, &rl) && rl.rlim_cur < rl.rlim_max) { rl.rlim_cur = rl.rlim_max; setrlimit(RLIMIT_MEMLOCK, &rl); }
    if (FILE *o = fopen("/proc/self/oom_score_adj", "w")) { fputs("1000", o); fclose(o); }

    m.bar = std::make_unique<std::barrier<>>(cfg.threads + 1);
    m.t_start = now_s();
    m.state = (int)State::Allocating;
    try {
        for (unsigned t = 0; t < cfg.threads; t++) m.workers.emplace_back([&m, t] { m.worker(t); });
        m.controller = std::thread([&m] { m.run_controller(); });
    } catch (const std::exception &e) {
        // shortcut: threads already started would wait at barrier A forever; exit instead of unwinding them
        fprintf(stderr, "kaworu: can't start threads: %s\n", e.what());
        std::_Exit(3);
    }
    return true;
}

void Engine::stop()
{
    if (running()) d->request_stop(StopReason::User);
}

void Engine::wait()
{
    for (auto &w : d->workers) if (w.joinable()) w.join();
    if (d->controller.joinable()) d->controller.join();
}

Snapshot Engine::snapshot() const
{
    const Impl &m = *d;
    Snapshot s;
    s.state = (State)m.state.load();
    s.reason = (StopReason)m.reason.load();
    s.test_bytes = m.test_bytes;
    if (s.state == State::Idle) return s;
    s.elapsed_s = m.elapsed();
    s.verified_bytes = m.verified;
    s.coverage = m.test_bytes ? (double)s.verified_bytes / (double)m.test_bytes : 0;
    s.errors = m.errors;
    s.speed_mb_s = s.elapsed_s > 0 ? (double)s.verified_bytes / 1048576.0 / s.elapsed_s : 0;
    s.phase = m.phase;
    s.phases = (unsigned)m.cfg.pages.size();
    s.backed_percent = m.backed;
    s.locked = m.cfg.lock_memory && m.unlocked == 0;
    {
        std::lock_guard g(m.mu);
        s.page = m.page;
    }
    s.dimm_start_c = m.dimm_start;
    s.dimm_max_c = m.dimm_max;
    s.dimm_now_c = m.dimm_now;
    s.ecc_ce = m.ecc_ce;
    s.ecc_ue = m.ecc_ue;
    for (unsigned t = 0; t < m.cfg.threads; t++) {
        s.threads.push_back({ m.region_bytes ? (double)m.per[t].verified / (double)m.region_bytes : 0, m.per[t].errors,
                              m.per[t].cpu, m.per[t].active });
        s.min_thread_coverage = t ? std::min(s.min_thread_coverage, s.threads.back().coverage) : s.threads.back().coverage;
        if (s.phases > 1 && m.phase_target >= m.cfg.threads) {
            const uint64_t base = m.per[t].phase_base, v = m.per[t].verified;   // base first: it only moves up to `verified`
            const double p = std::min(1.0, (double)(v > base ? v - base : 0) / (double)(m.phase_target / m.cfg.threads));
            s.phase_progress = t ? std::min(s.phase_progress, p) : p;
        }
    }
    return s;
}

std::vector<ErrorRecord> Engine::errors(size_t from) const
{
    std::lock_guard g(d->mu);
    return from < d->errs.size() ? std::vector<ErrorRecord>(d->errs.begin() + (long)from, d->errs.end()) : std::vector<ErrorRecord> {};
}

std::string error_summary(const std::vector<ErrorRecord> &errs)
{
    if (errs.empty()) return "";
    std::set<std::tuple<unsigned, unsigned, uint64_t>> where;   // offsets point at new memory every phase
    std::set<uint64_t> phys;
    size_t stored = 0, bits[64] = {};
    for (const auto &e : errs) {
        where.insert({ e.phase, e.thread, e.offset });
        if (e.phys) phys.insert(e.phys);
        stored += e.repeatable;
        for (uint64_t x = e.expected ^ e.actual; x; x &= x - 1) bits[__builtin_ctzll(x)]++;
    }
    std::vector<int> order(64);
    std::iota(order.begin(), order.end(), 0);
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return bits[a] > bits[b]; });
    std::string s = std::to_string(errs.size()) + " recorded error(s) at " + std::to_string(where.size()) + " location(s)";
    if (!phys.empty()) s += " (" + std::to_string(phys.size()) + " physical address(es))";
    s += "; " + std::to_string(stored) + " stored (still wrong when re-read from DRAM), " + std::to_string(errs.size() - stored) +
         " read-only; flipped bits:";
    for (int k = 0; k < 64 && bits[order[k]]; k++) {
        if (k == 8) { s += " ..."; break; }
        s += " " + std::to_string(order[k]) + " (" + std::to_string(100 * bits[order[k]] / errs.size()) + "%)";
    }
    return s;
}

std::vector<std::string> Engine::take_messages()
{
    std::lock_guard g(d->mu);
    return std::exchange(d->msgs, {});
}

}   // namespace kaworu
