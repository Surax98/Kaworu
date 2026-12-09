#include "settings.h"
#include <algorithm>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <sched.h>
#include <sstream>
#include <unistd.h>

namespace fs = std::filesystem;
namespace kaworu {

static std::string xdg(const char *var, const char *fallback)
{
    const char *v = getenv(var), *home = getenv("HOME");
    std::string base = v && *v ? v : std::string(home ? home : ".") + "/" + fallback;
    return base + "/kaworu";
}
std::string config_dir() { return xdg("XDG_CONFIG_HOME", ".config"); }
std::string state_dir() { return xdg("XDG_STATE_HOME", ".local/state"); }
std::string Settings::default_path() { return config_dir() + "/kaworu.conf"; }
std::string History::default_path() { return state_dir() + "/history.log"; }

template <class E, size_t N> static bool enum_from(const std::string &v, E *out, const char *(&names)[N])
{
    for (size_t i = 0; i < N; i++) if (v == names[i]) { *out = (E)i; return true; }
    return false;
}
static const char *cache_names[] = { "disabled", "writecombine", "default", "enabled" };
static const char *rng_names[] = { "default", "xorwow" };
static const char *prio_names[] = { "idle", "normal", "high", "realtime" };

bool Settings::load(const std::string &path)
{
    std::ifstream f(path);
    if (!f) return !fs::exists(path);
    std::map<std::string, std::string> kv;
    for (std::string line; std::getline(f, line);) {
        if (line.empty() || line[0] == '#') continue;
        auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        auto trim = [](std::string s) {
            s.erase(0, s.find_first_not_of(" \t"));
            s.erase(s.find_last_not_of(" \t\r") + 1);
            return s;
        };
        kv[trim(line.substr(0, eq))] = trim(line.substr(eq + 1));
    }
    auto b = [&](const char *k, bool &v) { if (kv.count(k)) v = kv[k] == "true" || kv[k] == "1"; };
    auto u = [&](const char *k, auto &v) {
        using T = std::remove_reference_t<decltype(v)>;   // clamp first: a cast of an out-of-range double is UB
        if (kv.count(k) && !kv[k].empty() && isdigit((unsigned char)kv[k][0]))
            v = (T)std::min(strtod(kv[k].c_str(), nullptr), (double)std::numeric_limits<T>::max() / 2);
    };
    auto s = [&](const char *k, std::string &v) { if (kv.count(k)) v = kv[k]; };
    b("size_auto", size_auto); u("size_percent", size_percent); u("size_mb", size_mb); u("threads", threads);
    b("stop_on_coverage", stop_on_coverage); u("coverage_limit", coverage_limit);
    b("stop_on_error", stop_on_error); u("error_limit", error_limit);
    b("stop_on_duration", stop_on_duration); u("duration_s", duration_s);
    if (kv.count("cache")) enum_from(kv["cache"], &cache, cache_names);
    if (kv.count("rng")) enum_from(kv["rng"], &rng, rng_names);
    if (kv.count("priority")) enum_from(kv["priority"], &priority, prio_names);
    b("stress_fpu", stress_fpu); b("pin_threads", pin_threads); b("lock_memory", lock_memory);
    b("iterate_pages", iterate_pages); s("page_size", page_size); s("page_set", page_set); u("rotate_percent", rotate_percent);
    b("beep_on_error", beep_on_error); b("log_history", log_history); u("max_speed_delay", max_speed_delay); u("poll_ms", poll_ms);
    b("dark_theme", dark_theme); b("topmost", topmost); b("save_window_pos", save_window_pos); b("tooltips", tooltips);
    s("window_geometry", window_geometry);
    clamp();
    return true;
}

bool Settings::save(const std::string &path) const
{
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    std::ostringstream o;
    auto b = [&](const char *k, bool v) { o << k << " = " << (v ? "true" : "false") << "\n"; };
    auto v = [&](const char *k, const auto &x) { o << k << " = " << x << "\n"; };
    o << "# Kaworu settings, shared by kaworu-cli and kaworu-gui\n";
    b("size_auto", size_auto); v("size_percent", size_percent); v("size_mb", size_mb); v("threads", threads);
    b("stop_on_coverage", stop_on_coverage); v("coverage_limit", coverage_limit);
    b("stop_on_error", stop_on_error); v("error_limit", error_limit);
    b("stop_on_duration", stop_on_duration); v("duration_s", duration_s);
    v("cache", to_string(cache)); v("rng", to_string(rng)); v("priority", to_string(priority));
    b("stress_fpu", stress_fpu); b("pin_threads", pin_threads); b("lock_memory", lock_memory);
    b("iterate_pages", iterate_pages); v("page_size", page_size); v("page_set", page_set); v("rotate_percent", rotate_percent);
    b("beep_on_error", beep_on_error); b("log_history", log_history); v("max_speed_delay", max_speed_delay); v("poll_ms", poll_ms);
    b("dark_theme", dark_theme); b("topmost", topmost); b("save_window_pos", save_window_pos); b("tooltips", tooltips);
    v("window_geometry", window_geometry);
    std::string tmp = path + ".tmp";   // write-then-rename: a crash never leaves a half-written config
    {
        std::ofstream f(tmp, std::ios::trunc);
        if (!(f << o.str())) return false;
    }
    fs::rename(tmp, path, ec);
    return !ec;
}

void Settings::clamp()
{
    size_percent = std::clamp(size_percent, 1u, 99u);
    size_mb = std::max<uint64_t>(size_mb, 1);
    coverage_limit = std::clamp(coverage_limit, 1u, 1000000u);   // 0 would mean "off" to the engine: stop_on_* say that
    error_limit = std::clamp(error_limit, 1u, 100u);
    duration_s = std::clamp(duration_s, 1u, 100000000u);
    max_speed_delay = std::min(max_speed_delay, 1000u);
    poll_ms = std::clamp(poll_ms, 10u, 1000u);
    if (!(rotate_percent >= 1)) rotate_percent = 1;
    rotate_percent = std::min(rotate_percent, 1000000.0);
}

unsigned Settings::resolved_threads() const
{
    cpu_set_t allowed;   // taskset / cgroup cpusets: only the CPUs we may run on
    long n = sched_getaffinity(0, sizeof allowed, &allowed) == 0 ? CPU_COUNT(&allowed) : sysconf(_SC_NPROCESSORS_ONLN);
    unsigned cpus = n > 0 ? (unsigned)n : 1;
    return threads ? std::min(threads, cpus) : cpus;
}

uint64_t Settings::resolved_size_mb(uint64_t available_mb) const
{
    if (!size_auto) return size_mb;
    uint64_t t = resolved_threads();
    return (uint64_t)((double)available_mb * size_percent / 100.0) / t * t;
}

Config Settings::to_config(uint64_t available_mb, std::string *error) const
{
    Config c;
    c.threads = resolved_threads();
    c.size_mb = resolved_size_mb(available_mb);
    c.cache = cache;
    c.rng = rng;
    c.stress_fpu = stress_fpu;
    c.priority = priority;
    c.pin_threads = pin_threads;
    c.lock_memory = lock_memory;
    c.coverage_limit = stop_on_coverage ? coverage_limit : 0;
    c.error_limit = stop_on_error ? error_limit : 0;
    c.duration_s = stop_on_duration ? (double)duration_s : 0;
    c.rotate_percent = rotate_percent;
    std::string err;
    c.pages = Pages::get().parse(iterate_pages ? page_set : page_size, &err);
    if (err.empty() && !iterate_pages && c.pages.size() > 1) c.pages.resize(1);
    if (error) *error = err;
    return c;
}

// ---------------------------------------------------------------- history (KGuiX format)
std::string History::read() const
{
    std::ifstream f(path_, std::ios::binary);
    return f ? std::string((std::istreambuf_iterator<char>(f)), {}) : std::string();
}

void History::append(const std::string &t, bool new_entry)
{
    std::error_code ec;
    fs::create_directories(fs::path(path_).parent_path(), ec);
    bool has = fs::exists(path_, ec) && fs::file_size(path_, ec) > 6;
    std::ofstream f(path_, std::ios::app | std::ios::binary);
    f << (new_entry && has ? " \n\n" + t : t);
}

void History::begin(const Config &c)
{
    char date[64];
    time_t now = time(nullptr);
    strftime(date, sizeof date, "%Y-%m-%d %H:%M:%S", localtime(&now));
    std::string pages;
    for (const auto &p : c.pages) pages += (pages.empty() ? "" : ", ") + p.name();
    append(std::string("〚 ") + date + " 〛\n ► TESTING:\t" + std::to_string(c.size_mb) + " / " + std::to_string(c.threads) +
               "\n    Pages:\t" + pages + "\n    Mode:\tcache " + to_string(c.cache) + ", rng " + to_string(c.rng) +
               (c.stress_fpu ? ", fpu" : "") + "\n",
           true);
}

void History::error(uint64_t n, double elapsed_s, double, double dimm_c)
{
    char t[32] = "";
    if (dimm_c >= 0) snprintf(t, sizeof t, "\tDIMM %.1f °C", dimm_c);
    if (n <= 50) append("    Error " + std::to_string(n) + ":\t" + format_duration(elapsed_s) + t + "\n");
    else if (n == 51) append("    Game Over ☠\n");
}

void History::end(const Snapshot &s, double max_speed, double mem_usage_percent, const std::vector<ErrorRecord> &errors)
{
    const bool aborted = s.reason == StopReason::Failure;
    if (max_speed == 0 && s.errors == 0 && !aborted) { append(" ► STOPPED:\tCancelled"); return; }
    char b[512];
    std::string verdict = s.errors ? std::to_string(s.errors) + (s.errors > 1 ? " Errors" : " Error") : aborted ? "ABORTED" : "** PASS **";
    if (s.ecc_ce > 0 || s.ecc_ue > 0)
        verdict += " (" + std::to_string(s.ecc_ce) + " ECC-corrected, " + std::to_string(s.ecc_ue) + " uncorrected)";
    snprintf(b, sizeof b, " ► STOPPED:\t%s\n    MemUsage:\t%.1f %%\n    Duration:\t%s\n    Coverage:\t%.0f %%\n    MaxSpeed:\t%.3f",
             verdict.c_str(), mem_usage_percent, format_duration(s.elapsed_s).c_str(), s.coverage * 100, max_speed);
    std::string t = b;
    if (s.threads.size() > 1) {
        snprintf(b, sizeof b, "\n    MinThread:\t%.0f %%", s.min_thread_coverage * 100);
        t += b;
    }
    if (s.dimm_max_c >= 0) {
        snprintf(b, sizeof b, "\n    DimmTemp:\t%.1f → %.1f °C (max %.1f)", s.dimm_start_c, s.dimm_now_c, s.dimm_max_c);
        t += b;
    }
    if (std::string sum = error_summary(errors); !sum.empty()) t += "\n    Summary:\t" + sum;
    append(t);
}

bool History::remove_last()
{
    std::string t = read();
    if (t.empty()) return false;
    auto p = t.rfind(" \n\n");
    t.resize(p == std::string::npos ? 0 : p);
    std::ofstream(path_, std::ios::trunc | std::ios::binary) << t;
    return true;
}

void History::clear()
{
    std::error_code ec;
    fs::remove(path_, ec);
}

void History::mark_crash()
{
    std::string t = read();
    if (t.size() <= 6) return;
    auto p = t.rfind(" \n\n");
    std::string last = p == std::string::npos ? t : t.substr(p);
    if (last.find("STOPPED") == std::string::npos) append(" ► STOPPED:\t! CRASH !");
}

}   // namespace kaworu
