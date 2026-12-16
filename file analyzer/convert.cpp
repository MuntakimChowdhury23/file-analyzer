#include "convert.h"
#include "log.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <regex>
#include <vector>

static std::string makeStamp(int year, int month, int day, int hour, int min, int sec) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d",
                  year, month, day, hour, min, sec);
    return buf;
}

// True when the keyword at text[pos] is negated, e.g. "0 errors", "no errors",
// "errors: 0" or "failures=0", so it should not set the level.
static bool negated(const std::string &text, size_t pos, size_t len) {
    auto isWord = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; };

    size_t end = pos;
    while (end > 0 && text[end - 1] == ' ')
        end--;
    size_t start = end;
    while (start > 0 && isWord(text[start - 1]))
        start--;
    std::string before = text.substr(start, end - start);
    if (before == "0" || before == "NO" || before == "ZERO" || before == "WITHOUT")
        return true;

    size_t after = pos + len;
    while (after < text.size() && std::isalpha(static_cast<unsigned char>(text[after])))
        after++;
    while (after < text.size() && (text[after] == ' ' || text[after] == ':' || text[after] == '='))
        after++;
    return after < text.size() && text[after] == '0' &&
           (after + 1 == text.size() || !std::isdigit(static_cast<unsigned char>(text[after + 1])));
}

static bool hasWord(const std::string &text, const char *word) {
    size_t len = std::char_traits<char>::length(word);
    for (size_t pos = text.find(word); pos != std::string::npos; pos = text.find(word, pos + 1)) {
        if (!negated(text, pos, len))
            return true;
    }
    return false;
}

static std::string guessLevel(const std::string &msg) {
    std::string text = upper(msg);
    for (const char *word : {"ERROR", "FAIL", "CRITICAL", "FATAL", "PANIC"}) {
        if (hasWord(text, word))
            return "ERROR";
    }
    if (hasWord(text, "WARN"))
        return "WARNING";
    return "INFO";
}

static std::string dropId(std::string text) {
    size_t colon = text.find(':');
    if (colon == std::string::npos || colon == 0 || text[colon - 1] != ']')
        return text;

    size_t open = text.rfind('[', colon);
    if (open == std::string::npos || open + 2 >= colon)
        return text;
    if (text.find_first_not_of("0123456789", open + 1) != colon - 1)
        return text;

    return text.erase(open, colon - open);
}

static bool matchStart(const std::string &line, const std::regex &format,
                       std::smatch &m, std::string &rest) {
    static std::string head;
    head = line.substr(0, 200);
    if (!std::regex_search(head, m, format))
        return false;

    rest = line.substr(m.length());
    return true;
}

static bool fromStandard(const std::string &line, Entry &e) {
    static const std::regex format(
        "^\\s*(\\d{4}-\\d\\d-\\d\\d)\\s+(\\d\\d:\\d\\d:\\d\\d)\\s+(ERROR|WARNING|INFO)(?!\\S)\\s*",
        std::regex::icase);
    std::smatch m;
    std::string rest;
    if (!matchStart(line, format, m, rest))
        return false;

    e.stamp = m[1].str() + " " + m[2].str();
    e.level = upper(m[3].str());
    e.msg = rest;
    return true;
}

static bool fromLinux(const std::string &line, Entry &e) {
    static const std::regex format(
        "^([A-Z][a-z]{2}) +(\\d{1,2}) (\\d\\d):(\\d\\d):(\\d\\d) \\S+ ");
    std::smatch m;
    std::string rest;
    if (!matchStart(line, format, m, rest) || rest.empty())
        return false;

    const std::string months = "JanFebMarAprMayJunJulAugSepOctNovDec";
    size_t pos = months.find(m[1].str());
    if (pos == std::string::npos || pos % 3 != 0)
        return false;

    int month = pos / 3 + 1;
    int day = std::stoi(m[2]);

    std::time_t now = std::time(nullptr);
    std::tm today = *std::localtime(&now);
    int year = today.tm_year + 1900;
    if (month > today.tm_mon + 1 || (month == today.tm_mon + 1 && day > today.tm_mday))
        year--;

    e.stamp = makeStamp(year, month, day, std::stoi(m[3]), std::stoi(m[4]), std::stoi(m[5]));
    e.msg = dropId(rest);
    e.level = guessLevel(e.msg);
    return true;
}

static bool fromIso(const std::string &line, Entry &e) {
    static const std::regex format(
        "^(\\d{4}-\\d\\d-\\d\\d)T(\\d\\d:\\d\\d:\\d\\d)\\S* \\S+ ");
    std::smatch m;
    std::string rest;
    if (!matchStart(line, format, m, rest) || rest.empty())
        return false;

    e.stamp = m[1].str() + " " + m[2].str();
    e.msg = dropId(rest);
    e.level = guessLevel(e.msg);
    return true;
}

static bool fromMac(const std::string &line, Entry &e) {
    static const std::regex format(
        "^(\\d{4}-\\d\\d-\\d\\d) (\\d\\d:\\d\\d:\\d\\d)\\.\\d+[+-]\\d{4} +0x[0-9a-f]+ +"
        "(Default|Info|Debug|Activity|Error|Fault) +0x[0-9a-f]+ +\\d+ +\\d+ +");
    std::smatch m;
    std::string rest;
    if (!matchStart(line, format, m, rest) || rest.empty())
        return false;

    e.stamp = m[1].str() + " " + m[2].str();
    e.level = (m[3] == "Error" || m[3] == "Fault") ? "ERROR" : "INFO";
    e.msg = rest;
    return true;
}

static std::vector<std::string> splitCsv(const std::string &line) {
    std::vector<std::string> fields(1);
    bool quoted = false;

    for (size_t i = 0; i < line.size(); i++) {
        char c = line[i];
        if (c == '"') {
            if (quoted && i + 1 < line.size() && line[i + 1] == '"')
                fields.back() += line[++i];
            else
                quoted = !quoted;
        } else if (c == ',' && !quoted) {
            fields.emplace_back();
        } else {
            fields.back() += c;
        }
    }
    return fields;
}

static std::string windowsLevel(const std::string &name) {
    if (name == "Error" || name == "Critical" || name == "Audit Failure")
        return "ERROR";
    if (name == "Warning")
        return "WARNING";
    if (name == "Information" || name == "Verbose" || name == "Audit Success")
        return "INFO";
    return "";
}

static bool fromWindows(const std::string &line, Entry &e) {
    std::vector<std::string> f = splitCsv(line);
    if (f.size() < 4 || windowsLevel(f[0]).empty())
        return false;

    static const std::regex format(
        "^(\\d{1,2})/(\\d{1,2})/(\\d{4}) (\\d{1,2}):(\\d\\d):(\\d\\d)(?: ([AP]M))?$");
    std::smatch m;
    if (f[1].size() > 30 || !std::regex_match(f[1], m, format))
        return false;

    int hour = std::stoi(m[4]);
    if (m[7].matched)
        hour = hour % 12 + (m[7] == "PM" ? 12 : 0);

    e.stamp = makeStamp(std::stoi(m[3]), std::stoi(m[1]), std::stoi(m[2]),
                        hour, std::stoi(m[5]), std::stoi(m[6]));
    e.level = windowsLevel(f[0]);

    std::string text = f.size() > 5 ? f[5] : "";
    if (text.empty())
        text = "Event " + f[3];
    e.msg = f[2] + ": " + text;
    return true;
}

bool isRecordStart(const std::string &line) {
    size_t comma = line.find(',');
    if (comma == std::string::npos || windowsLevel(line.substr(0, comma)).empty())
        return false;

    static const std::regex date("^\\d{1,2}/\\d{1,2}/\\d{4} ");
    return std::regex_search(line.substr(comma + 1, 20), date);
}

bool isOpenRecord(const std::string &line) {
    return isRecordStart(line) && std::count(line.begin(), line.end(), '"') % 2 != 0;
}

bool isHeader(const std::string &line) {
    return line.rfind("Level,Date and Time", 0) == 0 ||
           line.rfind("Timestamp ", 0) == 0 ||
           line.rfind("-- ", 0) == 0;
}

bool convertLine(const std::string &line, Entry &e) {
    return fromStandard(line, e) || fromWindows(line, e) || fromMac(line, e) ||
           fromIso(line, e) || fromLinux(line, e);
}
