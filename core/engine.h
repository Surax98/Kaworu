// The test engine: N worker threads, each owning one region of test memory and running the Karhu RAM Test
// (ramtest.dll) algorithm on it: fill with random data, checksum, 4 key-chained transform rounds over every
// 4 KiB block, 4 rounds undoing them, compare the checksum. Coverage is ramtest.dll's: each round credits
// 0.9375 % of the thread's region, so one iteration (8 rounds) = 7.5 %. Page-size iteration runs the test in
// phases, freeing and re-allocating all memory with the next page size every `rotate_percent` coverage.
#pragma once
#include "pages.h"
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace kaworu {

enum class CacheMode { Disabled, WriteCombine, Default, Enabled };
enum class RngMode { Default, Xorwow };
enum class Priority { Idle, Normal, High, Realtime };
const char *to_string(CacheMode);
const char *to_string(RngMode);
const char *to_string(Priority);

struct Config {
    uint64_t size_mb = 1000;            // total test size (MiB)
    unsigned threads = 1;
    CacheMode cache = CacheMode::Default;
    RngMode rng = RngMode::Default;
    bool stress_fpu = false;
    std::vector<PageSize> pages { PageSize {} };   // one = manual, more = iterate in order
    double rotate_percent = 500;        // coverage per page size before switching (iteration only)
    double coverage_limit = 0;          // stop at this coverage percent, 0 = off
    uint64_t error_limit = 0;           // stop at this many errors, 0 = off
    double duration_s = 0;              // stop after this long, 0 = off
    Priority priority = Priority::Normal;
    bool pin_threads = true;
    bool lock_memory = true;
    unsigned inject_errors = 0;         // testing: flip this many bits in thread 0 after the first checksum
};

enum class State { Idle, Allocating, Running, Stopping, Finished };
enum class StopReason { None, User, Coverage, Errors, Duration, Failure };
const char *to_string(State);
const char *to_string(StopReason);

struct ThreadStats { double coverage = 0; uint64_t errors = 0; int cpu = -1; bool active = false; };

struct ErrorRecord {                    // one iteration whose region checksum came back different
    double time_s = 0, coverage = 0;    // coverage when found (fraction)
    unsigned thread = 0, phase = 0;
    uint64_t offset = 0;                // always 0: the checksum covers the whole region
    uint64_t expected = 0, actual = 0;  // region checksums
    std::string page;
    bool repeatable = false;            // still wrong when re-read from DRAM: stored data is bad, not just the read
    uint64_t phys = 0;                  // physical address of the region start, 0 = unknown (needs root)
    double dimm_c = -1;                 // hottest DIMM sensor when found, -1 = no sensor
};

struct Snapshot {
    State state = State::Idle;
    StopReason reason = StopReason::None;
    double elapsed_s = 0;
    double coverage = 0;                // fraction
    uint64_t verified_bytes = 0, test_bytes = 0;   // verified = coverage x test size (KGuiX's unit), not bytes read
    uint64_t errors = 0;
    double speed_mb_s = 0;              // average: coverage * size / time, as KGuiX
    PageSize page;
    unsigned phase = 0, phases = 1;
    double backed_percent = -1;         // share of memory on the requested page size, -1 unknown
    bool locked = false;
    double min_thread_coverage = 0;     // coverage limits apply to every thread: the slowest decides
    double phase_progress = -1;         // slowest thread's share of its page-size rotation target (0..1), -1 = no rotation
    double dimm_start_c = -1, dimm_max_c = -1, dimm_now_c = -1;   // hottest DIMM sensor, -1 = none
    int64_t ecc_ce = -1, ecc_ue = -1;   // EDAC corrected / uncorrected errors since the start, -1 = no EDAC
    std::vector<ThreadStats> threads;
};

class Engine {
public:
    Engine();
    ~Engine();
    Engine(const Engine &) = delete;
    Engine &operator=(const Engine &) = delete;

    bool start(const Config &cfg, std::string *error);   // returns at once; work runs on own threads
    void stop();                                         // ask to stop after the current block
    void wait();                                         // join threads (after Finished it returns at once)
    bool running() const;

    Snapshot snapshot() const;
    std::vector<ErrorRecord> errors(size_t from = 0) const;   // first 1000 kept
    std::vector<std::string> take_messages();                 // info/warnings since the last call
    const Config &config() const { return cfg_; }

private:
    struct Impl;
    std::unique_ptr<Impl> d;
    Config cfg_;
};

// ramtest.dll's building blocks, exposed for tests. checksum: Fletcher-64 over 32-bit words (AVX2 variant when
// the CPU has it); transform: add, sub, xor or not by key & 3, `inverse` undoes it.
uint64_t checksum(const void *p, size_t bytes);
uint64_t checksum_scalar(const void *p, size_t bytes);
void transform(void *block, size_t bytes, uint64_t key, bool inverse, bool streaming);

// One-paragraph digest of the recorded errors: thread regions, stored vs read. "" when none.
std::string error_summary(const std::vector<ErrorRecord> &errors);

// Rate over the last ~second, for live graphs. Not thread-safe; one per consumer.
class RateMeter {
public:
    double add(double t, uint64_t bytes);   // returns MB/s
private:
    double t0_ = -1;
    uint64_t b0_ = 0;
    double rate_ = 0;
};

// KGuiX helpers. coverage = fraction, speed = MB/s.
double next_full_coverage_s(double coverage, uint64_t size_mb, double speed);
double finish_s(double coverage, double limit_percent, uint64_t size_mb, double speed);
std::string format_duration(double seconds);   // d:hh:mm:ss as KGuiX

// Only one test per user at a time: two would both claim most of the free memory.
class InstanceLock {
public:
    bool acquire(std::string *error);
    void release();
    ~InstanceLock() { release(); }
private:
    int fd_ = -1;
};

}   // namespace kaworu
