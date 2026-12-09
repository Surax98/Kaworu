#include "pages.h"
#include "sysinfo.h"
#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

#ifndef MADV_POPULATE_WRITE
#define MADV_POPULATE_WRITE 23
#endif
#ifndef MAP_HUGE_SHIFT
#define MAP_HUGE_SHIFT 26
#endif

namespace kaworu {

static const char THP[] = "/sys/kernel/mm/transparent_hugepage";
static std::mutex pages_mu;   // guards opts_/ctl_ between refresh, parse and activate

static std::string kb_text(uint64_t kb)
{
    if (kb >= 1048576) return std::to_string(kb >> 20) + " GB";
    if (kb >= 1024) return std::to_string(kb >> 10) + " MB";
    return std::to_string(kb) + " KB";
}

static std::string kb_spec(uint64_t kb)
{
    if (kb >= 1048576 && kb % 1048576 == 0) return std::to_string(kb >> 20) + "g";
    if (kb >= 1024 && kb % 1024 == 0) return std::to_string(kb >> 10) + "m";
    return std::to_string(kb) + "k";
}

std::string PageSize::name() const { return kb_text(kb) + (kind == PageKind::Hugetlb ? " hugetlb" : ""); }
std::string PageSize::spec() const { return (kind == PageKind::Hugetlb ? "hugetlb:" : "") + kb_spec(kb); }

static std::string bracketed(const std::string &path)   // the [selected] word of a sysfs choice
{
    std::string s = read_file(path);
    auto a = s.find('['), z = s.find(']');
    return a == std::string::npos || z == std::string::npos || z < a ? "" : s.substr(a + 1, z - a - 1);
}

Pages &Pages::get()
{
    static Pages p;
    return p;
}

void Pages::refresh()
{
    std::lock_guard g(pages_mu);
    opts_.clear();
    opts_.push_back({ { PageKind::Base, 4 }, true, false, "always available", 0, 0 });

    const std::string top = bracketed(std::string(THP) + "/enabled");
    const bool keep_saved = changed_;   // our own temporary values are in sysfs now: keep what we saved
    if (!keep_saved) nctl_ = 0;
    thp_current_ = 0;
    std::vector<PageOption> thp;
    for (uint64_t kb = 2048; kb >= 8; kb /= 2) {
        char path[96];
        snprintf(path, sizeof path, "%s/hugepages-%llukB/enabled", THP, (unsigned long long)kb);
        std::string v = bracketed(path);
        if (v.empty()) continue;
        if (!keep_saved && nctl_ < 16) {
            Ctl &c = ctl_[nctl_++];
            c.kb = kb;
            snprintf(c.path, sizeof c.path, "%s", path);
            snprintf(c.saved, sizeof c.saved, "%s", v.c_str());
        }
        for (int i = 0; i < nctl_; i++) if (ctl_[i].kb == kb) v = ctl_[i].saved;
        if (!thp_current_ && (v == "always" || v == "madvise" || (v == "inherit" && top != "never" && !top.empty())))
            thp_current_ = kb;
        thp.push_back({ { PageKind::Thp, kb }, false, false, "", 0, 0 });
    }
    thp_root_ = nctl_ && geteuid() == 0 && access(ctl_[0].path, W_OK) == 0;
    if (thp.empty() && !top.empty() && top != "never") {   // kernel without mTHP controls: 2 MB only
        thp_current_ = 2048;
        thp.push_back({ { PageKind::Thp, 2048 }, false, false, "", 0, 0 });
    }
    for (auto &o : thp) {
        o.current = o.size.kb == thp_current_;
        o.usable = o.current || thp_root_;
        o.status = o.current ? "transparent huge pages, available now"
                 : thp_root_ ? "root: enabled only during its phases, settings restored at exit"
                             : "needs root: THP sizes are switched system-wide for the phase";
    }
    std::reverse(thp.begin(), thp.end());
    opts_.insert(opts_.end(), thp.begin(), thp.end());

    for (uint64_t kb : { 2048ull, 1048576ull }) {
        std::string d = "/sys/kernel/mm/hugepages/hugepages-" + std::to_string(kb) + "kB/";
        std::string nr = read_file(d + "nr_hugepages");
        if (nr.empty()) continue;
        PageOption o { { PageKind::Hugetlb, kb }, false, false, "", strtoull(nr.c_str(), nullptr, 10),
                       strtoull(read_file(d + "free_hugepages").c_str(), nullptr, 10) };
        o.usable = o.pool_free > 0;
        o.status = o.pool_total == 0 ? "pool empty: reserve pages with  echo <pages> | sudo tee " + d + "nr_hugepages"
                 : o.pool_free == 0  ? "pool fully in use (" + std::to_string(o.pool_total) + " pages)"
                                     : std::to_string(o.pool_free) + " of " + std::to_string(o.pool_total) + " pages free (" +
                                           kb_text(o.pool_free * kb) + ")";
        opts_.push_back(o);
    }
}

std::vector<PageOption> Pages::options() const
{
    std::lock_guard g(pages_mu);
    return opts_;
}

std::optional<PageOption> Pages::find(const PageSize &s) const
{
    std::lock_guard g(pages_mu);
    for (const auto &o : opts_) if (o.size == s) return o;
    return std::nullopt;
}

std::vector<PageSize> Pages::auto_set() const
{
    std::lock_guard g(pages_mu);
    std::vector<PageSize> v;
    std::vector<uint64_t> thp;   // largest first
    for (auto it = opts_.rbegin(); it != opts_.rend(); ++it)
        if (it->size.kind == PageKind::Thp) thp.push_back(it->size.kb);
    if (thp_root_) {
        for (size_t i = 0; i < thp.size(); i++) {
            v.push_back({ PageKind::Thp, thp[i] });
            if (i == 0) v.push_back({ PageKind::Base, 4 });
        }
    } else if (thp_current_) {
        v.push_back({ PageKind::Thp, thp_current_ });
        v.push_back({ PageKind::Base, 4 });
    }
    if (v.empty()) v.push_back({ PageKind::Base, 4 });
    return v;
}

bool Pages::parse_one(const std::string &tok, PageSize *out)
{
    std::string t;
    for (char c : tok) if (!isspace((unsigned char)c)) t += (char)tolower((unsigned char)c);
    PageSize s;
    if (t.rfind("hugetlb:", 0) == 0) { s.kind = PageKind::Hugetlb; t = t.substr(8); }
    if (t.size() > 1 && t.back() == 'b') t.pop_back();   // "2mb", "4kb"
    char *e = nullptr;
    unsigned long long v = strtoull(t.c_str(), &e, 10);
    if (e == t.c_str() || v == 0) return false;
    std::string unit(e);
    if (unit == "g") v <<= 20;
    else if (unit == "m") v <<= 10;
    else if (unit != "k" && !unit.empty()) return false;
    if (v & (v - 1)) return false;   // page sizes are powers of two
    if (s.kind == PageKind::Base && v >= 1048576) s.kind = PageKind::Hugetlb;   // "1g" can only be hugetlb
    else if (s.kind == PageKind::Base && v > 4) s.kind = PageKind::Thp;
    if (s.kind != PageKind::Base && v <= 4) return false;
    s.kb = v;
    *out = s;
    return true;
}

std::vector<PageSize> Pages::parse(const std::string &spec, std::string *error) const
{
    std::vector<PageSize> v;
    std::string err;
    size_t pos = 0;
    while (err.empty() && pos <= spec.size()) {
        size_t comma = spec.find(',', pos);
        std::string tok = spec.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
        pos = comma == std::string::npos ? spec.size() + 1 : comma + 1;
        tok.erase(std::remove_if(tok.begin(), tok.end(), ::isspace), tok.end());
        if (tok.empty()) continue;
        if (tok == "auto") { for (auto s : auto_set()) v.push_back(s); continue; }
        auto opts = options();
        if (tok == "all") {
            for (const auto &o : opts) if (o.usable) v.push_back(o.size);
            continue;
        }
        if (tok == "current") {
            PageSize s;
            for (const auto &o : opts) if (o.current) s = o.size;
            v.push_back(s);
            continue;
        }
        PageSize s;
        if (!parse_one(tok, &s)) { err = "'" + tok + "' is not a page size (use e.g. 4k, 64k, 2m, hugetlb:2m, hugetlb:1g, auto, all)"; break; }
        auto o = std::find_if(opts.begin(), opts.end(), [&](const PageOption &x) { return x.size == s; });
        if (o == opts.end()) {
            err = s.name() + " pages are not offered by this kernel; available:";
            for (const auto &x : opts) err += " " + x.size.spec();
            break;
        }
        if (s.kind == PageKind::Thp && !o->usable) {
            err = s.name() + " pages need root (THP sizes are switched system-wide); without root use 4k";
            for (const auto &x : opts) if (x.current) err += " or " + x.size.spec();
            break;
        }
        v.push_back(s);
    }
    if (err.empty() && v.empty()) err = "no page sizes given";
    if (err.empty() && v.size() > 16) err = "at most 16 page sizes";
    if (error) *error = err;
    return err.empty() ? v : std::vector<PageSize> {};
}

static void write_str(const char *path, const char *v)   // async-signal-safe
{
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return;
    if (write(fd, v, strlen(v)) < 0) {}
    close(fd);
}

void Pages::activate(const PageSize &s)
{
    std::lock_guard g(pages_mu);
    if (!thp_root_) return;
    if (s.kind != PageKind::Thp) { restore(); return; }
    changed_ = 1;
    for (int i = 0; i < nctl_; i++) write_str(ctl_[i].path, ctl_[i].kb == s.kb ? "madvise" : "never");
}

void Pages::restore()
{
    if (!changed_) return;
    for (int i = 0; i < nctl_; i++) write_str(ctl_[i].path, ctl_[i].saved);
    changed_ = 0;
}

long Pages::nr_anon(uint64_t kb) const
{
    std::string v = read_file(std::string(THP) + "/hugepages-" + std::to_string(kb) + "kB/stats/nr_anon");
    return v.empty() ? -1 : strtol(v.c_str(), nullptr, 10);
}

static uint64_t anon_huge_bytes()
{
    std::string s = read_file("/proc/self/smaps_rollup");
    auto p = s.find("AnonHugePages:");
    return p == std::string::npos ? 0 : strtoull(s.c_str() + p + 14, nullptr, 10) << 10;
}

double Pages::backed_percent(const PageSize &s, uint64_t bytes, long before) const
{
    if (!bytes) return -1;
    if (s.kind != PageKind::Thp) return 100;
    double got;
    if (s.kb == 2048) got = (double)anon_huge_bytes();
    else {
        long n = nr_anon(s.kb);
        if (n < 0 || before < 0) return -1;
        got = (double)(n - before) * (double)s.kb * 1024;
    }
    return std::clamp(100.0 * got / (double)bytes, 0.0, 100.0);
}

Region Pages::allocate(const PageSize &want, size_t bytes, int numa_node, bool lock, const std::atomic<bool> *cancel) const
{
    Region r;
    r.got = want;
    r.len = bytes;
    if (want.kind == PageKind::Hugetlb) {
        int shift = __builtin_ctzll(want.kb * 1024);
        void *p = mmap(nullptr, bytes, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_HUGETLB | (shift << MAP_HUGE_SHIFT), -1, 0);
        if (p != MAP_FAILED) {
            r.map = r.ptr = (uint8_t *)p;
            r.map_len = bytes;
        } else {
            r.note = want.name() + " pool can't hold " + std::to_string(bytes >> 20) + " MB (" + strerror(errno) +
                     "): reserve more with  echo <pages> | sudo tee /sys/kernel/mm/hugepages/hugepages-" +
                     std::to_string(want.kb) + "kB/nr_hugepages";
            std::lock_guard g(pages_mu);
            r.got = thp_current_ ? PageSize { PageKind::Thp, thp_current_ } : PageSize {};
            r.note += "; using " + r.got.name() + " pages instead";
        }
    }
    if (!r.map) {
        const size_t align = r.got.kind == PageKind::Thp ? 2u << 20 : 0;   // let THP map whole 2 MB extents
        r.map_len = bytes + align;
        void *p = mmap(nullptr, r.map_len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (p == MAP_FAILED) {
            r.note = "mmap of " + std::to_string(bytes >> 20) + " MB failed: " + strerror(errno);
            r.map_len = 0;
            return r;
        }
        r.map = (uint8_t *)p;
        r.ptr = align ? (uint8_t *)(((uintptr_t)p + align - 1) & ~(uintptr_t)(align - 1)) : r.map;
        madvise(r.ptr, bytes, r.got.kind == PageKind::Thp ? MADV_HUGEPAGE : MADV_NOHUGEPAGE);
    }
    if (numa_node >= 0) {
        unsigned long mask[16] = {};
        if (numa_node < 16 * 64) {
            mask[numa_node / 64] = 1ul << (numa_node % 64);
            syscall(SYS_mbind, r.ptr, bytes, 1 /* MPOL_PREFERRED */, mask, 16 * 64 + 1, 0);
        }
    }
    // Faulting in can take seconds when the kernel must reclaim page cache: chunks keep Stop responsive.
    const size_t chunk = 256u << 20;
    r.locked = lock;
    for (size_t o = 0; o < bytes && !(cancel && *cancel); o += chunk) {
        size_t n = std::min(chunk, bytes - o);
        if (r.locked && mlock(r.ptr + o, n) == 0) continue;   // mlock faults the pages in too
        r.locked = false;
        if (madvise(r.ptr + o, n, MADV_POPULATE_WRITE) != 0) memset(r.ptr + o, 0, n);
    }
    return r;
}

void Pages::release(Region &r)
{
    if (r.map) {
        if (r.locked) munlock(r.ptr, r.len);
        munmap(r.map, r.map_len);
    }
    r = Region {};
}

}   // namespace kaworu
