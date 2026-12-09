// Settings shared by kaworu-cli and kaworu-gui: ~/.config/kaworu/kaworu.conf (key = value).
// History log in the KGuiX format: ~/.local/state/kaworu/history.log.
#pragma once
#include "engine.h"
#include <string>

namespace kaworu {

std::string config_dir();   // $XDG_CONFIG_HOME/kaworu
std::string state_dir();    // $XDG_STATE_HOME/kaworu

struct Settings {
    // test (KGuiX defaults)
    bool size_auto = true;
    unsigned size_percent = 95;      // of available memory, 1..99
    uint64_t size_mb = 1000;
    unsigned threads = 0;            // 0 = every CPU
    bool stop_on_coverage = false;
    unsigned coverage_limit = 5000;  // percent
    bool stop_on_error = true;
    unsigned error_limit = 1;        // 1..100
    bool stop_on_duration = false;
    unsigned duration_s = 3600;
    CacheMode cache = CacheMode::Default;
    RngMode rng = RngMode::Default;
    bool stress_fpu = false;
    Priority priority = Priority::Normal;
    bool pin_threads = true, lock_memory = true;
    // page sizes
    bool iterate_pages = false;
    std::string page_size = "current";   // manual
    std::string page_set = "auto";       // iteration set
    double rotate_percent = 500;
    // behaviour / UI
    bool beep_on_error = true, log_history = true;
    unsigned max_speed_delay = 15;   // coverage % before max speed is recorded
    unsigned poll_ms = 150;          // 10..1000
    bool dark_theme = true, topmost = false, save_window_pos = false, tooltips = true;
    std::string window_geometry;     // GUI only

    bool load(const std::string &path = default_path());   // missing file = defaults, true
    bool save(const std::string &path = default_path()) const;
    static std::string default_path();
    void clamp();                    // KGuiX ranges

    unsigned resolved_threads() const;   // 0 -> CPU count
    uint64_t resolved_size_mb(uint64_t available_mb) const;   // auto: % of free, rounded to the thread count
    // Engine config; empty error = ok. Page sizes parsed against this kernel.
    Config to_config(uint64_t available_mb, std::string *error) const;
};

class History {
public:
    explicit History(std::string path = default_path()) : path_(std::move(path)) {}
    static std::string default_path();
    const std::string &path() const { return path_; }
    std::string read() const;
    void begin(const Config &c);
    void error(uint64_t n, double elapsed_s, double coverage, double dimm_c = -1);   // n = error number, logs 50 then "Game Over"
    void end(const Snapshot &s, double max_speed, double mem_usage_percent, const std::vector<ErrorRecord> &errors = {});
    bool remove_last();
    void clear();
    void mark_crash();   // last entry without STOPPED: the previous run died (only when no test is running)
private:
    void append(const std::string &t, bool new_entry = false);
    std::string path_;
};

}   // namespace kaworu
