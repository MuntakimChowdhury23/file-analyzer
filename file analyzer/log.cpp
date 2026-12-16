#include "log.h"
#include "convert.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>

std::string upper(std::string text) {
    for (char &c : text)
        c = std::toupper(static_cast<unsigned char>(c));
    return text;
}

static bool matches(const Entry &e, const Options &opt) {
    if (!opt.level.empty() && e.level != opt.level)
        return false;
    if (!opt.key.empty() && upper(e.msg).find(upper(opt.key)) == std::string::npos)
        return false;
    if (!opt.from.empty() && e.stamp.substr(0, opt.from.size()) < opt.from)
        return false;
    if (!opt.to.empty() && e.stamp.substr(0, opt.to.size()) > opt.to)
        return false;
    return true;
}

static void addEntry(const Entry &e, const Options &opt, Stats &s) {
    s.total++;

    if (e.level == "ERROR") {
        s.errors++;
        s.hours[e.stamp.substr(0, 13)]++;
    } else if (e.level == "WARNING") {
        s.warnings++;
    } else {
        s.infos++;
    }

    if (s.first.empty() || e.stamp < s.first)
        s.first = e.stamp;
    if (e.stamp > s.last)
        s.last = e.stamp;

    s.events[e.msg]++;

    bool searching = !opt.level.empty() || !opt.key.empty();
    if (searching || e.level == "ERROR")
        s.lines.push_back(e.stamp + " " + e.level + " " + e.msg);
}

static void trimEnd(std::string &line) {
    size_t end = line.find_last_not_of(" \t\r");
    line.erase(end == std::string::npos ? 0 : end + 1);
}

namespace {

// Reads trimmed lines and lets one line be pushed back, so pipes and stdin
// work (no seeking needed).
class LineSource {
public:
    explicit LineSource(std::istream &in) : in_(in) {}

    bool get(std::string &line) {
        if (hasPending_) {
            line = std::move(pending_);
            pending_.clear();
            hasPending_ = false;
            return true;
        }
        if (!std::getline(in_, line))
            return false;
        trimEnd(line);
        if (line.rfind("\xEF\xBB\xBF", 0) == 0)
            line.erase(0, 3);
        return true;
    }

    void unget(const std::string &line) {
        pending_ = line;
        hasPending_ = true;
    }

private:
    std::istream &in_;
    std::string pending_;
    bool hasPending_ = false;
};

} // namespace

static bool readRecord(LineSource &src, std::string &line) {
    if (!src.get(line))
        return false;
    if (!isOpenRecord(line))
        return true;

    // Count quotes once and keep a running total, so a record that never
    // closes its quote is read in linear time.
    size_t quotes = std::count(line.begin(), line.end(), '"');
    std::string next;
    while (quotes % 2 != 0) {
        if (!src.get(next))
            break;
        if (isRecordStart(next)) {
            src.unget(next);
            break;
        }
        quotes += std::count(next.begin(), next.end(), '"');
        line += " " + next;
    }
    return true;
}

static bool readStream(std::istream &in, const Options &opt, Stats &s) {
    LineSource src(in);
    std::string line;
    while (readRecord(src, line)) {
        if (line.empty() || isHeader(line))
            continue;

        Entry e;
        if (!convertLine(line, e)) {
            s.skipped++;
        } else {
            if (e.msg.empty())
                e.msg = "(no message)";
            if (matches(e, opt))
                addEntry(e, opt, s);
        }
    }
    return !in.bad();
}

static void appendUtf8(std::string &out, unsigned long cp) {
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

static std::string utf16ToUtf8(const std::string &raw, bool bigEndian) {
    std::string out;
    out.reserve(raw.size() / 2);

    auto unit = [&](size_t i) {
        unsigned char a = static_cast<unsigned char>(raw[i]);
        unsigned char b = static_cast<unsigned char>(raw[i + 1]);
        return bigEndian ? (a << 8 | b) : (b << 8 | a);
    };

    for (size_t i = 0; i + 1 < raw.size(); i += 2) {
        unsigned long cp = unit(i);
        if (cp >= 0xD800 && cp < 0xDC00 && i + 3 < raw.size()) {
            unsigned long low = unit(i + 2);
            if (low >= 0xDC00 && low < 0xE000) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                i += 2;
            }
        }
        appendUtf8(out, cp);
    }
    return out;
}

bool readLog(const std::string &path, const Options &opt, Stats &s) {
    std::error_code ec;
    if (std::filesystem::is_directory(path, ec))
        return false;

    std::ifstream file(path, std::ios::binary);
    if (!file)
        return false;

    // A UTF-16 byte order mark starts with 0xFF or 0xFE, which can never begin
    // UTF-8 text, so one peeked byte is enough to decide (works on pipes too).
    int first = file.peek();
    if (first == 0xFF || first == 0xFE) {
        char bom[2] = {0, 0};
        file.read(bom, 2);
        unsigned char a = static_cast<unsigned char>(bom[0]);
        unsigned char b = static_cast<unsigned char>(bom[1]);
        bool little = a == 0xFF && b == 0xFE;
        bool big = a == 0xFE && b == 0xFF;
        if (little || big) {
            std::ostringstream raw;
            raw << file.rdbuf();
            std::istringstream text(utf16ToUtf8(raw.str(), big));
            return readStream(text, opt, s);
        }
        return false;
    }

    return readStream(file, opt, s);
}

void printReport(std::ostream &out, const Stats &s, const Options &opt) {
    out << "===== Log Summary =====\n";
    out << "Entries:  " << s.total << "\n";
    out << "Errors:   " << s.errors << "\n";
    out << "Warnings: " << s.warnings << "\n";
    out << "Info:     " << s.infos << "\n";
    out << "Skipped:  " << s.skipped << "\n";

    if (s.total == 0) {
        out << "\nNo matching entries.\n";
        return;
    }

    out << "\nFirst entry: " << s.first << "\n";
    out << "Last entry:  " << s.last << "\n";

    std::vector<std::pair<std::string, int>> top(s.events.begin(), s.events.end());
    std::stable_sort(top.begin(), top.end(), [](const auto &a, const auto &b) {
        return a.second > b.second;
    });

    out << "\nTop events:\n";
    for (size_t i = 0; i < top.size() && i < static_cast<size_t>(opt.top); i++)
        out << "  " << top[i].second << "x  " << top[i].first << "\n";

    if (!s.hours.empty()) {
        out << "\nErrors per hour:\n";
        for (const auto &h : s.hours)
            out << "  " << h.first << ":00  " << h.second << "\n";
    }

    if (!s.lines.empty()) {
        bool searching = !opt.level.empty() || !opt.key.empty();
        out << (searching ? "\nMatching lines:\n" : "\nError lines:\n");
        for (const auto &line : s.lines)
            out << "  " << line << "\n";
    }
}
