#include "options.h"
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstring>

namespace kaworu {

const char *cli_usage()
{
    return "Usage: kaworu-cli [options]\n"
           "Multi-threaded RAM stability test. Settings are shared with kaworu-gui (~/.config/kaworu/kaworu.conf);\n"
           "options override them for this run.\n"
           "\n"
           "Test:\n"
           "  -m, --memory SIZE       test size: auto, 95% (of available memory), 4096, 4096M, 16G\n"
           "  -t, --threads N|auto    worker threads (auto = every CPU)\n"
           "  -p, --page-size SPEC    page size: 4k, 2m, 64k (mTHP), hugetlb:2m, hugetlb:1g, current, auto, all,\n"
           "                          or a comma list to iterate (2m,4k); 'list' shows what this system offers\n"
           "  -i, --iterate-pages     cycle through the page-size set (default set: auto)\n"
           "      --rotate-every PCT  coverage per page size before switching (default 500)\n"
           "      --cache MODE        disabled|writecombine|default|enabled (or 0-3)\n"
           "      --rng MODE          default|xorwow (or 0-1)\n"
           "      --fpu, --no-fpu     stress the floating point unit while testing\n"
           "      --priority LEVEL    idle|normal|high|realtime\n"
           "      --no-pin            don't pin threads to CPUs\n"
           "      --no-lock           don't lock test memory in RAM\n"
           "\n"
           "Stop conditions:\n"
           "  -c, --coverage PCT      stop at this coverage (0 = off)\n"
           "  -e, --errors N          stop after N errors (0 = never stop on errors)\n"
           "      --stop-on-error     stop at the first error (same as --errors 1)\n"
           "  -d, --duration TIME     stop after 90s, 30m, 2h, 1h30m (0 = off)\n"
           "\n"
           "Output:\n"
           "      --json              JSON lines: start, progress, page, error, message and finish events\n"
           "      --beep, --no-beep   ring the terminal bell on errors\n"
           "      --log, --no-log     record the run in the history log\n"
           "      --info              show memory, CPU topology, sensors, DIMMs and page sizes, then exit\n"
           "      --save              store these options as the defaults for CLI and GUI\n"
           "      --defaults          ignore saved settings\n"
           "  -h, --help              this help\n"
           "  -V, --version           version\n"
           "\n"
           "KGuiX flags work too: -size 96|28000M|auto, -threads, -cache, -rng, -coverage, -errors, -delay,\n"
           "--fpu[:off], --log[:off], --default.\n"
           "\n"
           "Exit status: 0 passed, 1 errors found, 2 bad usage, 3 could not run, 130 stopped by a signal.\n"
           "Ctrl+C stops after the current block and frees the memory; press it twice to quit at once.\n";
}

bool parse_size(const std::string &v0, Settings &s, std::string *error)
{
    std::string v;
    for (char c : v0) v += (char)tolower((unsigned char)c);
    if (v == "auto") { s.size_auto = true; return true; }
    char *e = nullptr;
    double n = strtod(v.c_str(), &e);
    std::string unit(e ? e : "");
    if (e == v.c_str() || !(n > 0) || !std::isfinite(n)) { if (error) *error = "bad size '" + v0 + "'"; return false; }
    if (unit == "%") {
        if (n >= 100) { if (error) *error = "size percent must be 1-99"; return false; }
        s.size_auto = true;
        s.size_percent = (unsigned)std::max(1.0, n);
        return true;
    }
    double mb = unit.empty() || unit == "m" || unit == "mb" || unit == "mib" ? n
              : unit == "g" || unit == "gb" || unit == "gib"                ? n * 1024
              : unit == "t" || unit == "tb" || unit == "tib"                ? n * 1048576
                                                                            : -1;
    if (!(mb >= 1 && mb <= (double)(UINT64_MAX >> 20))) { if (error) *error = "bad size '" + v0 + "' (use auto, 95%, 4096M or 16G)"; return false; }
    s.size_auto = false;
    s.size_mb = (uint64_t)mb;
    return true;
}

bool parse_duration(const std::string &v, double *seconds)
{
    double total = 0;
    const char *p = v.c_str();
    if (!*p) return false;
    while (*p) {
        char *e = nullptr;
        double n = strtod(p, &e);
        if (e == p || n < 0 || !std::isfinite(n)) return false;
        double mul = 1;
        switch (*e) {
        case 's': mul = 1; e++; break;
        case 'm': mul = 60; e++; break;
        case 'h': mul = 3600; e++; break;
        case 'd': mul = 86400; e++; break;
        case '\0': break;
        default: return false;
        }
        total += n * mul;
        p = e;
    }
    *seconds = total;
    return true;
}

static bool parse_uint(const std::string &v, unsigned long long max, unsigned long long *out)
{
    if (v.empty() || !isdigit((unsigned char)v[0])) return false;
    char *e = nullptr;
    errno = 0;
    unsigned long long n = strtoull(v.c_str(), &e, 10);
    if (*e || errno || n > max) return false;
    *out = n;
    return true;
}

template <size_t N> static bool parse_enum(std::string v, const char *(&names)[N], int *out)
{
    std::transform(v.begin(), v.end(), v.begin(), ::tolower);
    v.erase(std::remove(v.begin(), v.end(), '-'), v.end());
    for (size_t i = 0; i < N; i++) if (v == names[i] || v == std::to_string(i)) { *out = (int)i; return true; }
    return false;
}

// KGuiX flags -> ours. Returns the rewritten list.
static std::vector<std::string> from_kguix(const std::vector<std::string> &in)
{
    std::vector<std::string> out;
    for (size_t i = 0; i < in.size(); i++) {
        std::string a = in[i], up = a;
        std::transform(up.begin(), up.end(), up.begin(), ::toupper);
        bool next = i + 1 < in.size() && in[i + 1][0] != '-';
        std::string val = next ? in[i + 1] : "";
        auto sw = [&](const char *on, const char *off) {   // --fpu, --fpu:on, --fpu:off
            out.push_back(up.size() > 4 && up.substr(up.size() - 4) == ":OFF" ? off : on);
        };
        if (up == "-SIZE" && next) {
            std::string v = val;
            bool bare = !v.empty() && std::all_of(v.begin(), v.end(), ::isdigit);
            if (bare && strtoul(v.c_str(), nullptr, 10) < 100) v += "%";   // KGuiX: 1-99 = percent of free memory
            out.insert(out.end(), { "--memory", v });
            i++;
        } else if ((up == "-THREADS" || up == "-CACHE" || up == "-RNG") && next) {
            std::string l = a.substr(1);
            std::transform(l.begin(), l.end(), l.begin(), ::tolower);
            out.insert(out.end(), { "--" + l, val });
            i++;
        } else if ((up == "-COVERAGE" || up == "-ERRORS") && next) {
            out.insert(out.end(), { up == "-COVERAGE" ? "--coverage" : "--errors", val });
            i++;
        } else if (up == "-DELAY" && next) {
            out.insert(out.end(), { "--max-speed-delay", val });
            i++;
        } else if (up.rfind("--FPU", 0) == 0 && (up.size() == 5 || up[5] == ':')) sw("--fpu", "--no-fpu");
        else if (up.rfind("--LOG", 0) == 0 && (up.size() == 5 || up[5] == ':')) sw("--log", "--no-log");
        else if (up == "--DEFAULT") out.push_back("--defaults");
        else if (up == "--NO-START") {}   // GUI-only in KGuiX
        else if (up == "-H" || up == "-?" || up == "-HELP") out.push_back("--help");
        else out.push_back(a);
    }
    return out;
}

CliOptions parse_cli(const std::vector<std::string> &raw, const Settings &base, std::string *error)
{
    CliOptions o;
    o.s = base;
    std::string err, page_spec;
    bool page_given = false;
    std::vector<std::string> args = from_kguix(raw);
    if (std::find(args.begin(), args.end(), "--defaults") != args.end()) o.s = Settings {};
    for (size_t i = 0; i < args.size() && err.empty(); i++) {
        std::string a = args[i], val;
        bool has_val = false;
        if (a.rfind("--", 0) == 0 && a.find('=') != std::string::npos) {   // --opt=value
            val = a.substr(a.find('=') + 1);
            a = a.substr(0, a.find('='));
            has_val = true;
        } else if (a.size() > 2 && a[0] == '-' && a[1] != '-') {          // -t4
            val = a.substr(2);
            a = a.substr(0, 2);
            has_val = true;
        }
        auto value = [&]() -> std::string {
            if (has_val) return val;
            if (i + 1 >= args.size()) { err = a + " needs a value"; return ""; }
            return args[++i];
        };
        unsigned long long n = 0;
        int e = 0;
        static const char *cache_n[] = { "disabled", "writecombine", "default", "enabled" };
        static const char *rng_n[] = { "default", "xorwow" };
        static const char *prio_n[] = { "idle", "normal", "high", "realtime" };
        auto flag = [&](bool v) { if (has_val) err = a + " takes no value"; return v; };

        if (a == "-h" || a == "--help") o.help = flag(true);
        else if (a == "-V" || a == "--version") o.version = flag(true);
        else if (a == "--info") o.info = flag(true);
        else if (a == "--json") o.json = flag(true);
        else if (a == "--save") o.save = flag(true);
        else if (a == "--defaults") o.defaults = flag(true);
        else if (a == "-m" || a == "--memory" || a == "--size") { std::string v = value(); if (err.empty()) parse_size(v, o.s, &err); }
        else if (a == "-t" || a == "--threads") {
            std::string v = value();
            if (v == "auto") o.s.threads = 0;
            else if (parse_uint(v, 4096, &n) && n > 0) o.s.threads = (unsigned)n;
            else if (err.empty()) err = "--threads: expected 1-4096 or auto";
        } else if (a == "-p" || a == "--page-size" || a == "--pages") {
            std::string v = value();
            if (v == "list") o.list_pages = true;
            else { page_spec = v; page_given = true; }
        } else if (a == "-i" || a == "--iterate-pages") o.force_iterate = flag(true);
        else if (a == "--rotate-every") {
            std::string v = value();
            if (!v.empty() && v.back() == '%') v.pop_back();
            char *end = nullptr;
            double d = strtod(v.c_str(), &end);
            if (v.empty() || *end || !(d >= 1) || d > 1e6) { if (err.empty()) err = "--rotate-every: expected a coverage percent >= 1"; }
            else o.s.rotate_percent = d;
        } else if (a == "--cache") { if (parse_enum(value(), cache_n, &e)) o.s.cache = (CacheMode)e; else if (err.empty()) err = "--cache: expected disabled|writecombine|default|enabled"; }
        else if (a == "--rng") { if (parse_enum(value(), rng_n, &e)) o.s.rng = (RngMode)e; else if (err.empty()) err = "--rng: expected default|xorwow"; }
        else if (a == "--priority") { if (parse_enum(value(), prio_n, &e)) o.s.priority = (Priority)e; else if (err.empty()) err = "--priority: expected idle|normal|high|realtime"; }
        else if (a == "--fpu") o.s.stress_fpu = flag(true);
        else if (a == "--no-fpu") o.s.stress_fpu = flag(false);
        else if (a == "--no-pin") o.s.pin_threads = flag(false);
        else if (a == "--no-lock") o.s.lock_memory = flag(false);
        else if (a == "--beep") o.s.beep_on_error = flag(true);
        else if (a == "--no-beep") o.s.beep_on_error = flag(false);
        else if (a == "--log") o.s.log_history = flag(true);
        else if (a == "--no-log") o.s.log_history = flag(false);
        else if (a == "-c" || a == "--coverage") {
            std::string v = value();
            if (!v.empty() && v.back() == '%') v.pop_back();
            if (parse_uint(v, 1000000, &n)) { o.s.stop_on_coverage = n > 0; if (n) o.s.coverage_limit = (unsigned)n; }
            else if (err.empty()) err = "--coverage: expected 0-1000000 (percent)";
        } else if (a == "-e" || a == "--errors") {
            if (parse_uint(value(), 1000000, &n)) { o.s.stop_on_error = n > 0; if (n) o.s.error_limit = (unsigned)std::min(n, 100ull); }
            else if (err.empty()) err = "--errors: expected 0-100";
        } else if (a == "--stop-on-error") { flag(true); o.s.stop_on_error = true; o.s.error_limit = 1; }
        else if (a == "--no-stop-on-error") { flag(true); o.s.stop_on_error = false; }
        else if (a == "-d" || a == "--duration") {
            double sec = 0;
            if (!parse_duration(value(), &sec)) { if (err.empty()) err = "--duration: expected e.g. 90s, 30m, 2h, 1h30m"; }
            else {
                o.s.stop_on_duration = sec > 0;
                if (sec > 0) o.s.duration_s = (unsigned)std::clamp(std::ceil(sec), 1.0, 1e8);
            }
        } else if (a == "--max-speed-delay") {
            if (parse_uint(value(), 1000, &n)) o.s.max_speed_delay = (unsigned)n; else if (err.empty()) err = "--max-speed-delay: expected 0-1000";
        } else if (a == "--inject-errors") {   // testing aid, not in --help
            if (parse_uint(value(), 1000, &n)) o.inject_errors = (unsigned)n; else if (err.empty()) err = "--inject-errors: expected 0-1000";
        } else err = "unknown option '" + args[i] + "' (see --help)";
    }
    if (err.empty() && page_given) {
        bool many = page_spec.find(',') != std::string::npos || page_spec == "auto" || page_spec == "all";
        if (many || o.force_iterate) { o.s.iterate_pages = true; o.s.page_set = page_spec; }
        else { o.s.iterate_pages = false; o.s.page_size = page_spec; }
    } else if (err.empty() && o.force_iterate) o.s.iterate_pages = true;
    o.s.clamp();
    if (error) *error = err;
    return o;
}

}   // namespace kaworu
