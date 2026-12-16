#include "app.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

static bool validDate(const std::string &text) {
    const std::string mask = "0000-00-00 00:00:00";
    if (text.size() != 10 && text.size() != 16 && text.size() != 19)
        return false;

    for (size_t i = 0; i < text.size(); i++) {
        bool digit = text[i] >= '0' && text[i] <= '9';
        if (mask[i] == '0' ? !digit : text[i] != mask[i])
            return false;
    }

    auto inRange = [&](size_t pos, int low, int high) {
        if (pos >= text.size())
            return true;
        int n = std::stoi(text.substr(pos, 2));
        return n >= low && n <= high;
    };

    if (!inRange(5, 1, 12) || !inRange(11, 0, 23) || !inRange(14, 0, 59) || !inRange(17, 0, 59))
        return false;

    int year = std::stoi(text.substr(0, 4));
    int month = std::stoi(text.substr(5, 2));
    int day = std::stoi(text.substr(8, 2));
    static const int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    int last = days[month - 1] + (month == 2 && leap ? 1 : 0);
    return day >= 1 && day <= last;
}

// Dates may be a day or a full timestamp; compare only the part both share.
static bool rangeReversed(const std::string &from, const std::string &to) {
    if (from.empty() || to.empty())
        return false;
    size_t n = std::min(from.size(), to.size());
    return from.substr(0, n) > to.substr(0, n);
}

static bool confirmOverwrite(const std::string &path) {
    std::cout << path << " already exists. Overwrite? (y/N): ";
    std::string answer;
    if (!std::getline(std::cin, answer))
        return false;
    size_t start = answer.find_first_not_of(" \t\r");
    return start != std::string::npos && (answer[start] == 'y' || answer[start] == 'Y');
}

static bool validCount(const std::string &text) {
    if (text.empty() || text.find_first_not_of("0123456789") != std::string::npos)
        return false;
    size_t first = text.find_first_not_of('0');
    return first != std::string::npos && text.size() - first <= 6;
}

bool setOption(Options &opt, const std::string &flag, const std::string &value) {
    if (value.empty())
        return false;

    if (flag == "-level") {
        std::string level = upper(value);
        if (level != "ERROR" && level != "WARNING" && level != "INFO")
            return false;
        opt.level = level;
    } else if (flag == "-find") {
        opt.key = value;
    } else if (flag == "-from" && validDate(value)) {
        opt.from = value;
    } else if (flag == "-to" && validDate(value)) {
        opt.to = value;
    } else if (flag == "-top" && validCount(value)) {
        opt.top = std::stoi(value);
    } else if (flag == "-save") {
        opt.save = value;
    } else {
        return false;
    }
    return true;
}

bool run(const std::vector<std::string> &allFiles, const Options &opt) {
    if (rangeReversed(opt.from, opt.to)) {
        std::cerr << "Start date is after end date\n";
        return false;
    }

    // Skip repeated files, including the same file reached by different paths.
    std::vector<std::string> files;
    for (const auto &path : allFiles) {
        bool repeated = false;
        for (const auto &kept : files) {
            std::error_code ec;
            if (kept == path || std::filesystem::equivalent(kept, path, ec)) {
                repeated = true;
                break;
            }
        }
        if (repeated)
            std::cerr << "Skipping duplicate file " << path << "\n";
        else
            files.push_back(path);
    }

    Stats s;
    for (const auto &path : files) {
        if (!readLog(path, opt, s)) {
            std::cerr << "Could not open " << path << "\n";
            return false;
        }
    }

    // Check the save path before printing anything.
    bool save = !opt.save.empty();
    if (save) {
        for (const auto &path : files) {
            std::error_code ec;
            if (std::filesystem::equivalent(path, opt.save, ec)) {
                std::cerr << "Report file cannot be a log file\n";
                return false;
            }
        }

        std::error_code ec;
        if (std::filesystem::is_directory(opt.save, ec)) {
            std::cerr << "Could not save " << opt.save << " (it is a folder)\n";
            return false;
        }
        if (std::filesystem::exists(opt.save, ec) && !confirmOverwrite(opt.save))
            save = false;
    }

    printReport(std::cout, s, opt);

    if (opt.save.empty())
        return true;
    if (!save) {
        std::cout << "\nReport not saved\n";
        return true;
    }

    std::ofstream out(opt.save);
    printReport(out, s, opt);
    out.close();

    if (!out) {
        std::cerr << "Could not save " << opt.save << "\n";
        return false;
    }

    std::cout << "\nSaved to " << opt.save << "\n";
    return true;
}
