// kaworu-cli command line. Starts from the saved Settings, so flags override the shared config.
// KGuiX-style flags (-size 96, -threads auto, -cache 3, --fpu:off, ...) are accepted too.
#pragma once
#include "settings.h"
#include <string>
#include <vector>

namespace kaworu {

struct CliOptions {
    Settings s;
    bool help = false, version = false, info = false, list_pages = false, json = false, save = false, defaults = false;
    bool force_iterate = false;
    unsigned inject_errors = 0;
};

// args without argv[0]. Empty error = ok.
CliOptions parse_cli(const std::vector<std::string> &args, const Settings &base, std::string *error);
bool parse_size(const std::string &v, Settings &s, std::string *error);        // "auto", "95%", "4096", "4096M", "16G"
bool parse_duration(const std::string &v, double *seconds);                    // "90", "90s", "30m", "1h30m", "2d"
const char *cli_usage();

}   // namespace kaworu
