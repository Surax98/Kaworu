// System telemetry from /proc and /sys: memory, CPU topology, caches, NUMA, sensors, DIMMs, privileges.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace kaworu {

std::string read_file(const std::string &path);   // "" on error, trailing newline stripped
std::vector<int> parse_cpulist(const std::string &s);   // "0-3,8" -> {0,1,2,3,8}

struct MemInfo {
    uint64_t total_kb = 0, available_kb = 0, free_kb = 0, swap_total_kb = 0, swap_free_kb = 0;
    uint64_t anon_huge_kb = 0, hugetlb_total = 0, hugetlb_free = 0, hugepagesize_kb = 0;
};
MemInfo parse_meminfo(const std::string &text);
MemInfo read_meminfo();

struct Cpu { int id = 0, core_id = 0, package_id = 0, node = 0; bool smt_primary = true; uint64_t max_khz = 0; };
struct Cache { int level = 0; std::string type, shared_cpus; uint64_t size_kb = 0; int instances = 0; };
struct Topology {
    std::string model;
    std::vector<Cpu> cpus;     // online CPUs
    std::vector<Cache> caches; // one entry per distinct (level, type, size)
    int nodes = 1;
    int physical_cores() const;
    std::vector<int> pin_order() const;   // CPUs this process may use: one per physical core first, then SMT siblings
};
Topology read_topology();

struct Sensor { std::string chip, label; double celsius = 0; };
std::vector<Sensor> read_temperatures();
double dimm_temperature(const std::vector<Sensor> &sensors);   // hottest DIMM sensor (spd5118, jc42), -1 = none

// EDAC memory-controller totals (all mc*). False when no EDAC driver is loaded.
bool read_edac(uint64_t *corrected, uint64_t *uncorrected);

struct Dimm {
    std::string locator, bank, manufacturer, part, type;
    uint64_t size_mb = 0;
    unsigned speed_mts = 0, configured_mts = 0;
};
std::vector<Dimm> parse_dmi_memory(const std::string &table);   // raw SMBIOS structure table
std::vector<Dimm> read_dimms(std::string *why);                 // empty + reason when not readable

struct Privileges {
    bool root = false, cap_ipc_lock = false, cap_sys_nice = false;
    uint64_t memlock_cur = 0, memlock_max = 0;   // bytes, UINT64_MAX = unlimited
    bool can_lock(uint64_t bytes) const { return root || cap_ipc_lock || memlock_cur >= bytes; }
};
Privileges read_privileges();

}   // namespace kaworu
