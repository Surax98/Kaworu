#include "engine.h"
#include "sysinfo.h"
#include <algorithm>
#include <atomic>
#include <barrier>
#include <mutex>
#include <thread>
#include <utility>
#include <chrono>
#include <cmath>
#include <cerrno>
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
#include <cpuid.h>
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

// ---------------------------------------------------------------- Karhu RAM Test operations
// A mirror of ramtest.dll (Karhu RAM Test, as shipped with KGuiX 2.1.4.1): same pass structure, checksum,
// transforms, coverage credit and FPU load. See docs/how-it-works.md §5.
namespace {
constexpr size_t kBlock = 4096;                  // ramtest.dll: GetSystemInfo().dwPageSize
constexpr double kRoundCredit = 0.125 * 0.075;   // coverage per round, as a share of the thread's own region

struct CpuFeatures { bool avx2 = false, avx = false, clflushopt = false; size_t line = 64; };
const CpuFeatures &cpu()
{
    static const CpuFeatures f = [] {
        CpuFeatures c;
#if defined(__x86_64__)
        __builtin_cpu_init();
        c.avx2 = __builtin_cpu_supports("avx2");
        c.avx = __builtin_cpu_supports("avx");
        unsigned a, b, cx, d;
        if (__get_cpuid(1, &a, &b, &cx, &d) && (b >> 8 & 0xff)) c.line = (b >> 8 & 0xff) * 8;
        if (__get_cpuid_count(7, 0, &a, &b, &cx, &d)) c.clflushopt = b >> 23 & 1;
#endif
        return c;
    }();
    return f;
}

inline uint64_t fold(uint64_t x) { return (x & 0xffffffff) + (x >> 32); }

#if defined(__x86_64__)
__attribute__((target("avx2"))) inline __m256i fold4(__m256i x)
{
    return _mm256_add_epi64(_mm256_and_si256(x, _mm256_set1_epi64x(0xffffffff)), _mm256_srli_epi64(x, 32));
}

// The AVX2 checksum: four interleaved Fletcher lanes, merged at the end. Equal to the scalar one in all but
// rare overflow cases, as in ramtest.dll; one run only ever compares results of the same function.
__attribute__((target("avx2"))) uint64_t checksum_avx2(const void *p, size_t bytes)
{
    const __m128i *q = (const __m128i *)p;
    __m256i a = _mm256_setzero_si256(), b = a;
    for (size_t left = bytes / 16; left;) {
        size_t n = std::min<size_t>(left, 92679);
        left -= n;
        while (n--) {
            a = _mm256_add_epi64(_mm256_cvtepu32_epi64(_mm_loadu_si128(q++)), a);
            b = _mm256_add_epi64(b, a);
        }
        a = fold4(a);
        b = fold4(b);
    }
    alignas(32) uint64_t al[4], bl[4];
    _mm256_store_si256((__m256i *)al, fold4(a));
    _mm256_store_si256((__m256i *)bl, fold4(b));
    uint64_t A = fold(al[0] + al[1] + al[2] + al[3]);
    uint64_t B = fold(4 * bl[0] + (4 * bl[1] - al[1]) + (4 * bl[2] - 2 * al[2]) + (4 * bl[3] - 3 * al[3]));
    if (A == 0xffffffff) A = 0;
    if (B == 0xffffffff) B = 0;
    return B << 32 | A;
}

__attribute__((target("clflushopt"))) void flush_opt(const char *p, size_t n, size_t line)
{
    _mm_mfence();
    for (size_t o = 0; o + line <= n; o += line) _mm_clflushopt((void *)(p + o));
    _mm_mfence();
}
#endif

// ramtest.dll's FPU load: 8 values (8 vectors with AVX) through dependent multiply, add, divide and subtract
// rings, n times. The values run off to inf/NaN at once; only the work counts.
constexpr double kFpu[8] = { 0x1.e3353135c66a2p+2, 0x1.10f292ed21e54p+2, 0x1.81b52d7f036bap+0, 0x1.99aaccaf33559p+2,
                             0x1.ae244fdf5c4f0p+1, 0x1.f3190252e6326p+2, 0x1.2d1216065a245p+3, 0x1.95da6b032bb54p+1 };
#define KAWORU_FPU_RINGS(V)                                                         \
    volatile V v[8];                                                                \
    for (int k = 0; k < 8; k++) v[k] = V {} + kFpu[k];                              \
    for (size_t i = 0; i < n; i++) {                                                \
        for (int k = 0; k < 8; k++) v[k] = v[k] * v[(k + 1) & 7];                   \
        for (int k = 0; k < 8; k++) v[k] = v[k] + v[(k + 1) & 7];                   \
        for (int k = 0; k < 8; k++) v[k] = v[k] / v[(k + 1) & 7];                   \
        for (int k = 0; k < 8; k++) v[k] = v[k] - v[(k + 1) & 7];                   \
    }
void fpu_scalar(size_t n) { KAWORU_FPU_RINGS(double) }
#if defined(__x86_64__)
__attribute__((target("avx"))) void fpu_avx(size_t n)
{
    typedef double v4d __attribute__((vector_size(32)));
    KAWORU_FPU_RINGS(v4d)
}
#endif
#undef KAWORU_FPU_RINGS

void stress_fpu(size_t n)
{
#if defined(__x86_64__)
    if (cpu().avx) return fpu_avx(n);
#endif
    fpu_scalar(n);
}

void flush_lines(const void *p, size_t n)   // ramtest.dll: mfence, clflushopt (else clflush) every line, mfence
{
#if defined(__x86_64__)
    const CpuFeatures &c = cpu();
    if (c.clflushopt) return flush_opt((const char *)p, n, c.line);
    _mm_mfence();
    for (size_t o = 0; o + c.line <= n; o += c.line) _mm_clflush((const char *)p + o);
    _mm_mfence();
#else
    (void)p; (void)n;
#endif
}

void random_fill(void *p, size_t n)   // RtlGenRandom. The data only has to be varied: a failed call leaves the old data
{
    for (char *q = (char *)p; n;) {
        const ssize_t got = getrandom(q, n, 0);
        if (got <= 0) {
            if (got < 0 && errno == EINTR) continue;
            return;
        }
        q += got;
        n -= (size_t)got;
    }
}

void xorwow_fill(uint32_t *p, size_t n, uint32_t s[6])   // Marsaglia xorwow; the per-thread state carries on
{
    for (size_t i = 0; i < n; i++) {
        const uint32_t t = s[0] ^ (s[0] >> 2);
        s[0] = s[1]; s[1] = s[2]; s[2] = s[3]; s[3] = s[4];
        s[4] = (s[4] ^ (s[4] << 4)) ^ (t ^ (t << 1));
        p[i] = (s[5] += 362437u) + s[4];
    }
}
}   // namespace

uint64_t checksum_scalar(const void *p, size_t bytes)
{
    const uint32_t *w = (const uint32_t *)p;
    uint64_t a = 0, b = 0;
    for (size_t left = bytes / 4; left;) {
        size_t n = std::min<size_t>(left, 92679);   // the most words before the sums can overflow
        left -= n;
        while (n--) { a += *w++; b += a; }
        a = fold(a);
        b = fold(b);
    }
    a = fold(a);
    b = fold(b);
    if (a == 0xffffffff) a = 0;
    if (b == 0xffffffff) b = 0;
    return b << 32 | a;
}

uint64_t checksum(const void *p, size_t bytes)
{
#if defined(__x86_64__)
    if (cpu().avx2) return checksum_avx2(p, bytes);
#endif
    return checksum_scalar(p, bytes);
}

__attribute__((target_clones("avx2", "default")))
void transform(void *block, size_t bytes, uint64_t key, bool inverse, bool streaming)
{
    uint64_t *p = (uint64_t *)block;
    const size_t n = bytes / 8;
    const unsigned op = (unsigned)(key & 3) ^ (inverse && (key & 3) < 2);   // the inverse of add is sub and back
#if defined(__x86_64__)
    if (streaming) {   // non-temporal stores: the closest user space gets to write-combining or uncached memory
        for (size_t i = 0; i < n; i++) {
            const uint64_t v = p[i];
            _mm_stream_si64((long long *)&p[i], (long long)(op == 0 ? v + key : op == 1 ? v - key : op == 2 ? v ^ key : ~v));
        }
        _mm_sfence();
        return;
    }
#endif
    (void)streaming;
    switch (op) {
    case 0: for (size_t i = 0; i < n; i++) p[i] += key; break;
    case 1: for (size_t i = 0; i < n; i++) p[i] -= key; break;
    case 2: for (size_t i = 0; i < n; i++) p[i] ^= key; break;
    default: for (size_t i = 0; i < n; i++) p[i] = ~p[i]; break;
    }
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
    std::atomic<uint64_t> rounds { 0 }, errors { 0 };   // rounds started: each credits kRoundCredit coverage
    std::atomic<uint64_t> phase_base { 0 };   // `rounds` when this thread's current phase began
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
    uint64_t test_bytes = 0, phase_rounds = 0;   // rounds per thread per page-size phase

    std::atomic<int> state { (int)State::Idle }, reason { (int)StopReason::None };
    std::atomic<bool> stop_req { false }, finished { false };
    std::atomic<uint64_t> rounds { 0 }, errors { 0 };
    std::atomic<unsigned> testing { 0 }, phase { 0 }, unlocked { 0 };
    std::atomic<unsigned> at_limit { 0 }, phase_done { 0 };   // threads past their coverage limit / phase share
    std::atomic<double> backed { -1 }, t_start { 0 }, t_end { -1 };
    std::atomic<double> dimm_start { -1 }, dimm_max { -1 }, dimm_now { -1 };
    std::atomic<int64_t> ecc_ce { -1 }, ecc_ue { -1 };
    uint64_t ecc_ce0 = 0, ecc_ue0 = 0;
    bool edac = false;
    int pagemap = -1;   // /proc/self/pagemap, root only (PFNs read as 0 otherwise)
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
    bool cov_limit_hit(unsigned t, uint64_t mine, uint64_t limit)   // true once, when the last thread reaches the limit
    {
        if (!limit || per[t].reached || mine < limit) return false;
        per[t].reached = true;   // this thread is done; it keeps testing until all are
        return ++at_limit == cfg.threads;
    }
    void record(unsigned t, unsigned ph, const char *base, size_t len, uint64_t expected, uint64_t actual, const PageSize &pg);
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

void Engine::Impl::record(unsigned t, unsigned ph, const char *base, size_t len, uint64_t expected, uint64_t actual, const PageSize &pg)
{
    per[t].errors++;
    const uint64_t total = ++errors;
    bool room;
    {
        std::lock_guard g(mu);
        room = errs.size() < 1000;
    }
    if (room) {
        flush_lines(base, len);   // read the region again from DRAM (x86-64): is the bad data stored, or was it a bad read?
        const bool stored = checksum(base, len) != expected;
        ErrorRecord r { elapsed(), (double)rounds.load() * kRoundCredit / cfg.threads, t, ph, 0, expected, actual, pg.name(),
                        stored, phys_of(base), dimm_now };
        std::lock_guard g(mu);
        if (errs.size() < 1000) errs.push_back(std::move(r));
    }
    if (cfg.error_limit && total >= cfg.error_limit) request_stop(StopReason::Errors);
}

// One ramtest.dll iteration over the thread's region: fill it with random data and checksum it; 4 rounds that
// transform every 4 KiB block by a key taken from the previous block's checksum (add, sub, xor or not by key & 3);
// 4 rounds that undo them in reverse; then the region checksum must match again. A mismatch is one error.
void Engine::Impl::test_loop(unsigned t, Region &r, unsigned ph, PageSize pg)
{
    char *const base = (char *)r.ptr;
    const size_t blocks = r.len / kBlock;
    const bool stream = cfg.cache == CacheMode::WriteCombine || cfg.cache == CacheMode::Disabled;
    const bool flush = cfg.cache == CacheMode::Default || cfg.cache == CacheMode::Disabled;
    const bool rotate = cfg.pages.size() > 1;
    // Limits are per thread: with an aggregate, fast threads (P-cores, lone SMT threads) would cover for slow ones.
    const uint64_t cov_rounds = cfg.coverage_limit > 0 ? (uint64_t)std::ceil(cfg.coverage_limit / 100.0 / kRoundCredit) : 0;
    uint64_t in_phase = 0;
    per[t].phase_base = per[t].rounds.load();
    bool phase_reached = false;
    uint32_t xw[6];
    random_fill(xw, sizeof xw);
    for (uint64_t iter = 0;; iter++) {
        if (cfg.rng == RngMode::Xorwow) xorwow_fill((uint32_t *)base, r.len / 4, xw);
        else for (size_t b = 0; b < blocks; b++) random_fill(base + b * kBlock, kBlock);
        if (flush) flush_lines(base, r.len);
        const uint64_t expected = checksum(base, r.len);
        if (cfg.inject_errors && t == 0 && ph == 0 && iter == 0) {
            const size_t words = r.len / 8;
            for (unsigned k = 0; k < cfg.inject_errors; k++)
                ((volatile uint64_t *)base)[(k + 1) * (words / (cfg.inject_errors + 1))] ^= 1ull << (k % 64);
        }
        for (int round = 0; round < 8; round++) {
            if (stop_req) return;
            const uint64_t mine = ++per[t].rounds;   // ramtest.dll credits coverage as a round starts
            rounds++;
            if (cov_limit_hit(t, mine, cov_rounds)) request_stop(StopReason::Coverage);
            if (rotate && !phase_reached && ++in_phase >= phase_rounds) { phase_reached = true; phase_done++; }
            const bool undo = round >= 4;
            uint64_t key = expected;
            for (size_t b = 0; b < blocks; b++) {
                if (stop_req) return;   // ramtest.dll only checks between rounds; this keeps Stop prompt on big regions
                char *p = base + b * kBlock;
                if (!undo) transform(p, kBlock, key, false, stream);
                if (cfg.stress_fpu) stress_fpu(64);
                if (flush) flush_lines(p, kBlock);
                const uint64_t sum = checksum(p, kBlock);
                if (undo) transform(p, kBlock, key, true, stream);
                key = sum;
                sched_yield();   // Sleep(0)
            }
        }
        if (flush) flush_lines(base, r.len);
        const uint64_t actual = checksum(base, r.len);
        if (actual != expected) [[unlikely]] record(t, ph, base, r.len, expected, actual, pg);
        if (rotate && phase_done == cfg.threads) return;   // between iterations: no work is left unchecked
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
    m.phase_rounds = std::max<uint64_t>(1, (uint64_t)std::ceil(cfg.rotate_percent / 100.0 / kRoundCredit));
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
    s.coverage = (double)m.rounds * kRoundCredit / m.cfg.threads;
    s.verified_bytes = (uint64_t)(s.coverage * (double)m.test_bytes);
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
        s.threads.push_back({ (double)m.per[t].rounds * kRoundCredit, m.per[t].errors,
                              m.per[t].cpu, m.per[t].active });
        s.min_thread_coverage = t ? std::min(s.min_thread_coverage, s.threads.back().coverage) : s.threads.back().coverage;
        if (s.phases > 1) {
            const uint64_t base = m.per[t].phase_base, v = m.per[t].rounds;   // base first: it only moves up to `rounds`
            const double p = std::min(1.0, (double)(v > base ? v - base : 0) / (double)m.phase_rounds);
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
    std::set<std::pair<unsigned, unsigned>> where;   // (phase, thread): every phase tests new memory
    size_t stored = 0;
    for (const auto &e : errs) { where.insert({ e.phase, e.thread }); stored += e.repeatable; }
    return std::to_string(errs.size()) + " recorded checksum mismatch(es) in " + std::to_string(where.size()) + " thread region(s); " +
           std::to_string(stored) + " stored (still wrong when re-read from DRAM), " + std::to_string(errs.size() - stored) + " read-only";
}

std::vector<std::string> Engine::take_messages()
{
    std::lock_guard g(d->mu);
    return std::exchange(d->msgs, {});
}

}   // namespace kaworu
