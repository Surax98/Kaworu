// Page sizes for the test memory, following memtest:
//  - 4 KB: MADV_NOHUGEPAGE.
//  - THP sizes (mTHP 8 KB..1 MB, 2 MB): MADV_HUGEPAGE; the kernel picks the largest size enabled in
//    /sys/kernel/mm/transparent_hugepage. A process can't pick an mTHP size itself, so as root the
//    cycle's size is enabled alone ("madvise") and the saved settings come back on 4 KB phases and at exit.
//  - hugetlb pools (2 MB, 1 GB): MAP_HUGETLB from /sys/kernel/mm/hugepages, needs reserved pages.
#pragma once
#include <cstddef>
#include <atomic>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace kaworu {

enum class PageKind { Base, Thp, Hugetlb };

struct PageSize {
    PageKind kind = PageKind::Base;
    uint64_t kb = 4;
    std::string name() const;   // "4 KB", "2 MB", "2 MB hugetlb"
    std::string spec() const;   // "4k", "2m", "hugetlb:1g"
    bool operator==(const PageSize &) const = default;
};

struct PageOption {
    PageSize size;
    bool usable = false;     // can be used now by this process
    bool current = false;    // what MADV_HUGEPAGE gets without changing anything
    std::string status;      // why not usable / how to fix
    uint64_t pool_total = 0, pool_free = 0;   // hugetlb pages
};

// Region of test memory for one thread.
struct Region {
    uint8_t *ptr = nullptr;
    size_t len = 0;
    size_t map_len = 0;
    uint8_t *map = nullptr;
    PageSize got;             // may differ from the request after a fallback
    bool locked = false;
    std::string note;         // fallback / lock warning, empty when all went as asked
};

class Pages {
public:
    static Pages &get();      // process-wide: THP settings are system state

    void refresh();           // re-read sysfs (pool sizes change)
    std::vector<PageOption> options() const;
    bool thp_root() const { return thp_root_; }
    std::optional<PageOption> find(const PageSize &s) const;

    std::vector<PageSize> auto_set() const;   // memtest rotation: usable THP <-> 4 KB, as root every THP size
    // "4k,2m,hugetlb:1g", "auto", "all", "current". Empty error = ok.
    std::vector<PageSize> parse(const std::string &spec, std::string *error) const;
    static bool parse_one(const std::string &tok, PageSize *out);   // syntax only

    void activate(const PageSize &s);   // switch THP settings for this phase (root only, no-op otherwise)
    void restore();                     // async-signal-safe

    // mmap one thread's region; hugetlb falls back to THP then 4 KB when the pool runs out.
    // Pages are faulted in (and locked) in chunks; a set `cancel` stops that early.
    Region allocate(const PageSize &s, size_t bytes, int numa_node, bool lock, const std::atomic<bool> *cancel = nullptr) const;
    static void release(Region &r);
    // Percent of `bytes` backed by the requested size, -1 if it can't be told. Call after allocating.
    double backed_percent(const PageSize &s, uint64_t bytes, long nr_anon_before) const;
    long nr_anon(uint64_t kb) const;    // system-wide mTHP folio count of that size, -1 unknown
    static uint64_t align_bytes(const PageSize &s) { return s.kind == PageKind::Hugetlb ? s.kb * 1024 : 4096; }

private:
    Pages() { refresh(); }
    std::vector<PageOption> opts_;
    bool thp_root_ = false;
    uint64_t thp_current_ = 0;
    // THP controls: path + saved value, fixed-size for use from signal handlers
    struct Ctl { uint64_t kb; char path[96]; char saved[16]; };
    Ctl ctl_[16] {};
    int nctl_ = 0;
    std::atomic<int> changed_ { 0 };   // lock-free: read from signal handlers
    bool saved_once_ = false;
};

}   // namespace kaworu
