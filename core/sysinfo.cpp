#include "sysinfo.h"
#include <algorithm>
#include <cstring>
#include <cstdio>
#include <fcntl.h>
#include <filesystem>
#include <map>
#include <sched.h>
#include <sstream>
#include <sys/resource.h>
#include <tuple>
#include <unistd.h>

namespace fs = std::filesystem;
namespace kaworu {

// POSIX read: sysfs files can fail with ENODATA/EIO mid-read (sleeping sensors), which libstdc++ streams throw on.
static std::string read_raw(const std::string &path)
{
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return {};
    std::string s;
    char buf[4096];
    for (ssize_t n; (n = read(fd, buf, sizeof buf)) > 0;) s.append(buf, (size_t)n);
    close(fd);
    return s;
}

std::string read_file(const std::string &path)
{
    std::string s = read_raw(path);
    while (!s.empty() && (s.back() == '\n' || s.back() == '\0')) s.pop_back();
    return s;
}

static uint64_t read_u64(const std::string &path, uint64_t def = 0)
{
    std::string s = read_file(path);
    return s.empty() ? def : strtoull(s.c_str(), nullptr, 10);
}

std::vector<int> parse_cpulist(const std::string &s)
{
    std::vector<int> out;
    std::stringstream ss(s);
    for (std::string part; std::getline(ss, part, ',');) {
        if (part.empty()) continue;
        int a = 0, b = 0;
        int n = sscanf(part.c_str(), "%d-%d", &a, &b);
        if (n == 1) b = a;
        if (n < 1 || b < a || b - a > 65536) continue;
        for (int i = a; i <= b; i++) out.push_back(i);
    }
    return out;
}

MemInfo parse_meminfo(const std::string &text)
{
    MemInfo m;
    const std::map<std::string, uint64_t *> keys = {
        { "MemTotal", &m.total_kb }, { "MemAvailable", &m.available_kb }, { "MemFree", &m.free_kb },
        { "SwapTotal", &m.swap_total_kb }, { "SwapFree", &m.swap_free_kb }, { "AnonHugePages", &m.anon_huge_kb },
        { "HugePages_Total", &m.hugetlb_total }, { "HugePages_Free", &m.hugetlb_free }, { "Hugepagesize", &m.hugepagesize_kb },
    };
    std::stringstream ss(text);
    for (std::string line; std::getline(ss, line);) {
        auto colon = line.find(':');
        if (colon == std::string::npos) continue;
        auto it = keys.find(line.substr(0, colon));
        if (it != keys.end()) *it->second = strtoull(line.c_str() + colon + 1, nullptr, 10);
    }
    return m;
}

MemInfo read_meminfo() { return parse_meminfo(read_file("/proc/meminfo")); }

int Topology::physical_cores() const
{
    return (int)std::count_if(cpus.begin(), cpus.end(), [](const Cpu &c) { return c.smt_primary; });
}

std::vector<int> Topology::pin_order() const
{
    cpu_set_t allowed;   // taskset / cgroup cpusets: pinning outside the mask fails
    const bool mask = sched_getaffinity(0, sizeof allowed, &allowed) == 0;
    auto ok = [&](const Cpu &c) { return !mask || (c.id < CPU_SETSIZE && CPU_ISSET(c.id, &allowed)); };
    std::vector<int> o;
    for (const Cpu &c : cpus) if (c.smt_primary && ok(c)) o.push_back(c.id);
    for (const Cpu &c : cpus) if (!c.smt_primary && ok(c)) o.push_back(c.id);
    return o;
}

Topology read_topology()
{
    Topology t;
    const std::string cpu = "/sys/devices/system/cpu/";
    std::stringstream info(read_file("/proc/cpuinfo"));
    for (std::string line; std::getline(info, line);)
        if (line.rfind("model name", 0) == 0) { t.model = line.substr(line.find(':') + 2); break; }

    std::map<int, int> node_of;
    for (int n : parse_cpulist(read_file("/sys/devices/system/node/online")))
        for (int c : parse_cpulist(read_file("/sys/devices/system/node/node" + std::to_string(n) + "/cpulist"))) node_of[c] = n;
    auto nodes = parse_cpulist(read_file("/sys/devices/system/node/online"));
    t.nodes = nodes.empty() ? 1 : (int)nodes.size();

    std::vector<int> online = parse_cpulist(read_file(cpu + "online"));
    if (online.empty()) for (long i = 0; i < sysconf(_SC_NPROCESSORS_ONLN); i++) online.push_back((int)i);
    std::map<std::tuple<int, std::string, uint64_t>, Cache> caches;
    for (int id : online) {
        std::string d = cpu + "cpu" + std::to_string(id) + "/";
        Cpu c;
        c.id = id;
        c.core_id = (int)read_u64(d + "topology/core_id");
        c.package_id = (int)read_u64(d + "topology/physical_package_id");
        c.node = node_of.count(id) ? node_of[id] : 0;
        c.max_khz = read_u64(d + "cpufreq/cpuinfo_max_freq");
        auto sib = parse_cpulist(read_file(d + "topology/thread_siblings_list"));
        c.smt_primary = sib.empty() || *std::min_element(sib.begin(), sib.end()) == id;
        t.cpus.push_back(c);
        for (int i = 0;; i++) {
            std::string ci = d + "cache/index" + std::to_string(i) + "/";
            if (!fs::exists(ci)) break;
            std::string shared = read_file(ci + "shared_cpu_list");
            auto members = parse_cpulist(shared);
            if (!members.empty() && members.front() != id) continue;   // count each cache instance once
            Cache k;
            k.level = (int)read_u64(ci + "level");
            k.type = read_file(ci + "type");
            k.size_kb = read_u64(ci + "size");   // "48K" -> 48
            k.shared_cpus = shared;
            auto &e = caches[{ k.level, k.type, k.size_kb }];
            if (!e.instances) e = k;
            e.instances++;
        }
    }
    for (auto &[key, c] : caches) t.caches.push_back(c);
    return t;
}

std::vector<Sensor> read_temperatures()
{
    std::vector<Sensor> out;
    std::map<std::string, int> seen;   // chip name -> hwmon devices with that name
    std::error_code ec;
    std::vector<fs::path> dirs;
    for (const auto &h : fs::directory_iterator("/sys/class/hwmon", ec)) {
        dirs.push_back(h.path());
        seen[read_file(h.path().string() + "/name")]++;
    }
    for (const auto &d : dirs) {
        std::string dir = d.string() + "/", chip = read_file(dir + "name");
        if (seen[chip] > 1) chip += " " + fs::read_symlink(d / "device", ec).filename().string();   // one spd5118 per DIMM
        std::vector<int> idx;   // coretemp numbers by core id: temp34..49 are the E-cores of a 14900K
        for (const auto &f : fs::directory_iterator(d, ec)) {
            int i = 0;
            char tail[16] = "";
            if (sscanf(f.path().filename().c_str(), "temp%d%15s", &i, tail) == 2 && !strcmp(tail, "_input")) idx.push_back(i);
        }
        std::sort(idx.begin(), idx.end());
        for (int i : idx) {
            std::string base = dir + "temp" + std::to_string(i);
            std::string v = read_file(base + "_input");
            if (v.empty()) continue;
            std::string label = read_file(base + "_label");
            out.push_back({ chip, label.empty() ? "temp" + std::to_string(i) : label, strtol(v.c_str(), nullptr, 10) / 1000.0 });
        }
    }
    std::stable_sort(out.begin(), out.end(), [](const Sensor &a, const Sensor &b) { return a.chip < b.chip; });   // keeps sensor order
    return out;
}

double dimm_temperature(const std::vector<Sensor> &sensors)
{
    double t = -1;
    for (const Sensor &s : sensors)
        if (s.chip.rfind("spd5118", 0) == 0 || s.chip.rfind("jc42", 0) == 0) t = std::max(t, s.celsius);
    return t;
}

bool read_edac(uint64_t *ce, uint64_t *ue)
{
    std::error_code ec;
    bool any = false;
    *ce = *ue = 0;
    for (const auto &d : fs::directory_iterator("/sys/devices/system/edac/mc", ec)) {
        if (d.path().filename().string().rfind("mc", 0) != 0) continue;
        any = true;
        *ce += read_u64(d.path().string() + "/ce_count");
        *ue += read_u64(d.path().string() + "/ue_count");
    }
    return any;
}

// SMBIOS type 17 (Memory Device), SMBIOS 2.3 .. 3.x layout.
std::vector<Dimm> parse_dmi_memory(const std::string &tb)
{
    std::vector<Dimm> out;
    auto u8 = [&](size_t o) { return (uint8_t)tb[o]; };
    auto u16 = [&](size_t o) { return (unsigned)u8(o) | (unsigned)u8(o + 1) << 8; };
    auto u32 = [&](size_t o) { return (uint64_t)u16(o) | (uint64_t)u16(o + 2) << 16; };
    for (size_t p = 0; p + 4 <= tb.size();) {
        uint8_t type = u8(p), len = u8(p + 1);
        if (len < 4 || p + len > tb.size()) break;
        std::vector<std::string> strs;   // string set after the formatted area, ends with two NULs
        size_t s = p + len;
        while (s < tb.size() && tb[s]) {
            size_t e = tb.find('\0', s);
            if (e == std::string::npos) e = tb.size();
            strs.push_back(tb.substr(s, e - s));
            s = e + 1;
        }
        size_t next = (s < tb.size() && s == p + len) ? s + 2 : s + 1;
        auto str = [&](size_t off) -> std::string {
            if (off >= len) return {};
            unsigned i = u8(p + off);
            std::string v = i && i <= strs.size() ? strs[i - 1] : "";
            while (!v.empty() && v.back() == ' ') v.pop_back();
            return v;
        };
        if (type == 127) break;
        if (type == 17 && len >= 0x1B) {
            Dimm d;
            unsigned sz = u16(p + 0x0C);
            if (sz == 0x7FFF && len >= 0x20) d.size_mb = u32(p + 0x1C) & 0x7FFFFFFF;
            else if (sz != 0xFFFF) d.size_mb = sz & 0x8000 ? (sz & 0x7FFF) / 1024 : sz;
            if (d.size_mb) {
                d.locator = str(0x10);
                d.bank = str(0x11);
                static const std::map<unsigned, const char *> types = {
                    { 0x18, "DDR3" }, { 0x1A, "DDR4" }, { 0x1B, "LPDDR" }, { 0x1C, "LPDDR2" }, { 0x1D, "LPDDR3" },
                    { 0x1E, "LPDDR4" }, { 0x22, "DDR5" }, { 0x23, "LPDDR5" },
                };
                auto it = types.find(u8(p + 0x12));
                d.type = it != types.end() ? it->second : "type " + std::to_string(u8(p + 0x12));
                d.speed_mts = u16(p + 0x15);
                if (d.speed_mts == 0xFFFF && len >= 0x58) d.speed_mts = (unsigned)u32(p + 0x54);
                d.manufacturer = str(0x17);
                d.part = str(0x1A);
                if (len >= 0x22) d.configured_mts = u16(p + 0x20);
                if (d.configured_mts == 0xFFFF && len >= 0x5C) d.configured_mts = (unsigned)u32(p + 0x58);
                out.push_back(d);
            }
        }
        p = next;
    }
    return out;
}

std::vector<Dimm> read_dimms(std::string *why)
{
    const char *path = "/sys/firmware/dmi/tables/DMI";
    if (access(path, R_OK) != 0) {
        if (why) *why = std::string(path) + " is readable by root only (" + strerror(errno) + ")";
        return {};
    }
    auto d = parse_dmi_memory(read_raw(path));
    if (d.empty() && why) *why = "no memory devices in the SMBIOS table";
    return d;
}

Privileges read_privileges()
{
    Privileges p;
    p.root = geteuid() == 0;
    std::stringstream st(read_file("/proc/self/status"));
    for (std::string line; std::getline(st, line);)
        if (line.rfind("CapEff:", 0) == 0) {
            unsigned long long eff = strtoull(line.c_str() + 7, nullptr, 16);
            p.cap_ipc_lock = (eff >> 14) & 1;
            p.cap_sys_nice = (eff >> 23) & 1;
        }
    struct rlimit r {};
    if (!getrlimit(RLIMIT_MEMLOCK, &r)) {
        p.memlock_cur = r.rlim_cur == RLIM_INFINITY ? UINT64_MAX : r.rlim_cur;
        p.memlock_max = r.rlim_max == RLIM_INFINITY ? UINT64_MAX : r.rlim_max;
    }
    return p;
}

}   // namespace kaworu
