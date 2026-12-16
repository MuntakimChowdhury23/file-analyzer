#include "app.h"
#include "menu.h"

#include <iostream>

static void usage() {
    std::cerr << "Usage: logan <files> [options]\n"
              << "  -level <ERROR|WARNING|INFO>\n"
              << "  -find <word>\n"
              << "  -from <YYYY-MM-DD>\n"
              << "  -to <YYYY-MM-DD>\n"
              << "  -top <number>\n"
              << "  -save <report file>\n"
              << "  --  (everything after is a file name)\n";
}

static bool readArgs(int argc, char *argv[], std::vector<std::string> &files, Options &opt) {
    bool onlyFiles = false;
    for (int i = 1; i < argc; i++) {
        std::string arg = argv[i];

        if (!onlyFiles && arg == "--") {
            onlyFiles = true;
        } else if (onlyFiles || arg.empty() || arg[0] != '-') {
            files.push_back(arg);
        } else {
            if (i + 1 >= argc || !setOption(opt, arg, argv[i + 1]))
                return false;
            i++;
        }
    }
    return !files.empty();
}

int main(int argc, char *argv[]) {
    if (argc == 1) {
        runMenu();
        return 0;
    }

    std::vector<std::string> files;
    Options opt;

    if (!readArgs(argc, argv, files, opt)) {
        usage();
        return 1;
    }

    return run(files, opt) ? 0 : 1;
}
