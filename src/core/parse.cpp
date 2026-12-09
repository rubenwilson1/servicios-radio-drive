// Copyright (c) 2026 Servicios de Radio. Todos los derechos reservados.
#include "parse.h"

#include <cctype>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <sstream>

namespace srd {

int64_t daysFromCivil(int y, unsigned m, unsigned d) {
    y -= m <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (int64_t)era * 146097 + (int64_t)doe - 719468;
}

static void civilFromDays(int64_t z, int& y, unsigned& m, unsigned& d) {
    z += 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = (unsigned)(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    y = (int)(yoe) + (int)(era * 400);
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    d = doy - (153 * mp + 2) / 5 + 1;
    m = mp < 10 ? mp + 3 : mp - 9;
    y += (m <= 2);
}

static int monthIndex(const std::string& s) {
    static const char* names[] = {"jan", "feb", "mar", "apr", "may", "jun",
                                  "jul", "aug", "sep", "oct", "nov", "dec"};
    if (s.size() < 3) return 0;
    std::string l;
    for (int i = 0; i < 3; i++) l.push_back((char)tolower((unsigned char)s[i]));
    for (int i = 0; i < 12; i++)
        if (l == names[i]) return i + 1;
    return 0;
}

int64_t parseHttpDate(const std::string& s) {
    // "Tue, 15 Nov 1994 08:12:31 GMT"
    std::istringstream in(s);
    std::string wd, day, mon, year, tm;
    in >> wd >> day >> mon >> year >> tm;
    if (wd.empty() || wd.back() != ',') {
        // sin dia de la semana
        tm = year; year = mon; mon = day; day = wd;
    }
    int m = monthIndex(mon);
    if (!m || day.empty() || year.empty()) return 0;
    int hh = 0, mm = 0, ss = 0;
    sscanf(tm.c_str(), "%d:%d:%d", &hh, &mm, &ss);
    return daysFromCivil(atoi(year.c_str()), (unsigned)m, (unsigned)atoi(day.c_str())) * 86400 + hh * 3600 + mm * 60 + ss;
}

int64_t parseIso8601(const std::string& s) {
    int y, mo, d, hh = 0, mm = 0, ss = 0;
    if (sscanf(s.c_str(), "%d-%d-%dT%d:%d:%d", &y, &mo, &d, &hh, &mm, &ss) < 3) return 0;
    return daysFromCivil(y, (unsigned)mo, (unsigned)d) * 86400 + hh * 3600 + mm * 60 + ss;
}

int64_t parseMlsdTime(const std::string& s) {
    if (s.size() < 8) return 0;
    auto num = [&](size_t pos, size_t n) { return atoi(s.substr(pos, n).c_str()); };
    int y = num(0, 4), mo = num(4, 2), d = num(6, 2);
    int hh = s.size() >= 10 ? num(8, 2) : 0;
    int mm = s.size() >= 12 ? num(10, 2) : 0;
    int ss = s.size() >= 14 ? num(12, 2) : 0;
    return daysFromCivil(y, (unsigned)mo, (unsigned)d) * 86400 + hh * 3600 + mm * 60 + ss;
}

static std::vector<std::string> splitLines(const std::string& text) {
    std::vector<std::string> lines;
    std::string cur;
    for (char c : text) {
        if (c == '\n') {
            if (!cur.empty() && cur.back() == '\r') cur.pop_back();
            lines.push_back(cur);
            cur.clear();
        } else cur.push_back(c);
    }
    if (!cur.empty()) {
        if (cur.back() == '\r') cur.pop_back();
        lines.push_back(cur);
    }
    return lines;
}

std::vector<FileEntry> parseMlsd(const std::string& text) {
    std::vector<FileEntry> out;
    for (const auto& line : splitLines(text)) {
        size_t sp = line.find(' ');
        if (sp == std::string::npos) continue;
        std::string facts = line.substr(0, sp);
        std::string name = line.substr(sp + 1);
        if (name.empty() || name == "." || name == "..") continue;
        FileEntry e;
        e.name = name;
        std::string type;
        size_t pos = 0;
        while (pos < facts.size()) {
            size_t semi = facts.find(';', pos);
            if (semi == std::string::npos) semi = facts.size();
            std::string f = facts.substr(pos, semi - pos);
            size_t eq = f.find('=');
            if (eq != std::string::npos) {
                std::string k, v = f.substr(eq + 1);
                for (size_t i = 0; i < eq; i++) k.push_back((char)tolower((unsigned char)f[i]));
                if (k == "type") {
                    for (char c : v) type.push_back((char)tolower((unsigned char)c));
                } else if (k == "size" || k == "sizd") {
                    if (k == "size" || e.size == 0) e.size = strtoull(v.c_str(), nullptr, 10);
                } else if (k == "modify") {
                    e.mtime = parseMlsdTime(v);
                }
            }
            pos = semi + 1;
        }
        if (type == "cdir" || type == "pdir") continue;
        e.isDir = (type == "dir");
        out.push_back(e);
    }
    return out;
}

static bool nextToken(const std::string& s, size_t& pos, std::string& tok) {
    while (pos < s.size() && (s[pos] == ' ' || s[pos] == '\t')) pos++;
    if (pos >= s.size()) return false;
    size_t st = pos;
    while (pos < s.size() && s[pos] != ' ' && s[pos] != '\t') pos++;
    tok = s.substr(st, pos - st);
    return true;
}

std::vector<FileEntry> parseLongList(const std::string& text, int64_t nowUnix) {
    std::vector<FileEntry> out;
    int curYear;
    {
        int y; unsigned m, d;
        civilFromDays(nowUnix / 86400, y, m, d);
        curYear = y;
    }
    for (const auto& line : splitLines(text)) {
        if (line.empty()) continue;
        if (line.compare(0, 5, "total") == 0) continue;
        FileEntry e;
        char c0 = line[0];
        if (strchr("-dlbcps", c0) && line.size() > 10 && (line[1] == 'r' || line[1] == '-')) {
            size_t pos = 0;
            std::string tok;
            std::vector<std::string> t;
            // perms links owner group size mon day time/year  -> 8 tokens
            for (int i = 0; i < 8; i++) {
                if (!nextToken(line, pos, tok)) { t.clear(); break; }
                t.push_back(tok);
            }
            if (t.size() < 8) continue;
            while (pos < line.size() && (line[pos] == ' ' || line[pos] == '\t')) pos++;
            std::string name = line.substr(pos);
            size_t arrow = name.find(" -> ");
            if (c0 == 'l' && arrow != std::string::npos) name = name.substr(0, arrow);
            if (name.empty() || name == "." || name == "..") continue;
            e.name = name;
            e.isDir = (c0 == 'd');
            e.size = strtoull(t[4].c_str(), nullptr, 10);
            int mon = monthIndex(t[5]);
            int day = atoi(t[6].c_str());
            if (mon && day) {
                if (t[7].find(':') != std::string::npos) {
                    int hh = 0, mm = 0;
                    sscanf(t[7].c_str(), "%d:%d", &hh, &mm);
                    int64_t ts = daysFromCivil(curYear, (unsigned)mon, (unsigned)day) * 86400 + hh * 3600 + mm * 60;
                    if (ts > nowUnix + 86400) ts = daysFromCivil(curYear - 1, (unsigned)mon, (unsigned)day) * 86400 + hh * 3600 + mm * 60;
                    e.mtime = ts;
                } else {
                    e.mtime = daysFromCivil(atoi(t[7].c_str()), (unsigned)mon, (unsigned)day) * 86400;
                }
            }
            out.push_back(e);
        } else if (isdigit((unsigned char)c0)) {
            // DOS: "12-09-26  10:00AM       <DIR>          nombre"
            size_t pos = 0;
            std::string d, tm, sz;
            if (!nextToken(line, pos, d) || !nextToken(line, pos, tm) || !nextToken(line, pos, sz)) continue;
            while (pos < line.size() && line[pos] == ' ') pos++;
            std::string name = line.substr(pos);
            if (name.empty() || name == "." || name == "..") continue;
            e.name = name;
            e.isDir = (sz == "<DIR>");
            if (!e.isDir) {
                std::string digits;
                for (char c : sz) if (isdigit((unsigned char)c)) digits.push_back(c);
                e.size = strtoull(digits.c_str(), nullptr, 10);
            }
            int a = 0, b = 0, y = 0;
            if (sscanf(d.c_str(), "%d-%d-%d", &a, &b, &y) == 3) {
                if (y < 100) y += (y < 70 ? 2000 : 1900);
                int hh = 0, mm = 0;
                sscanf(tm.c_str(), "%d:%d", &hh, &mm);
                if (tm.find("PM") != std::string::npos && hh < 12) hh += 12;
                if (tm.find("AM") != std::string::npos && hh == 12) hh = 0;
                e.mtime = daysFromCivil(y, (unsigned)a, (unsigned)b) * 86400 + hh * 3600 + mm * 60;
            }
            out.push_back(e);
        }
    }
    return out;
}

std::string urlDecode(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '%' && i + 2 < s.size() + 0 && isxdigit((unsigned char)s[i + 1]) && isxdigit((unsigned char)s[i + 2])) {
            out.push_back((char)strtol(s.substr(i + 1, 2).c_str(), nullptr, 16));
            i += 2;
        } else out.push_back(s[i]);
    }
    return out;
}

std::string urlEncodePath(const std::string& path) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : path) {
        if (isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~') out.push_back((char)c);
        else { out.push_back('%'); out.push_back(hex[c >> 4]); out.push_back(hex[c & 15]); }
    }
    return out;
}

static std::string xmlUnescape(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '&') {
            size_t semi = s.find(';', i);
            if (semi != std::string::npos && semi - i <= 8) {
                std::string ent = s.substr(i + 1, semi - i - 1);
                if (ent == "amp") { out.push_back('&'); i = semi; continue; }
                if (ent == "lt") { out.push_back('<'); i = semi; continue; }
                if (ent == "gt") { out.push_back('>'); i = semi; continue; }
                if (ent == "quot") { out.push_back('"'); i = semi; continue; }
                if (ent == "apos") { out.push_back('\''); i = semi; continue; }
                if (!ent.empty() && ent[0] == '#') {
                    long cp = ent.size() > 1 && (ent[1] == 'x' || ent[1] == 'X') ? strtol(ent.c_str() + 2, nullptr, 16) : strtol(ent.c_str() + 1, nullptr, 10);
                    if (cp < 0x80) out.push_back((char)cp);
                    else if (cp < 0x800) { out.push_back((char)(0xc0 | (cp >> 6))); out.push_back((char)(0x80 | (cp & 0x3f))); }
                    else { out.push_back((char)(0xe0 | (cp >> 12))); out.push_back((char)(0x80 | ((cp >> 6) & 0x3f))); out.push_back((char)(0x80 | (cp & 0x3f))); }
                    i = semi;
                    continue;
                }
            }
        }
        out.push_back(s[i]);
    }
    return out;
}

static std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && isspace((unsigned char)s[a])) a++;
    while (b > a && isspace((unsigned char)s[b - 1])) b--;
    return s.substr(a, b - a);
}

std::vector<DavEntry> parsePropfind(const std::string& xml) {
    std::vector<DavEntry> out;
    size_t i = 0;
    bool inResp = false;
    DavEntry cur;
    std::string text, lastLeaf;
    bool inResType = false;
    while (i < xml.size()) {
        size_t lt = xml.find('<', i);
        if (lt == std::string::npos) break;
        if (lt > i) text += xml.substr(i, lt - i);
        if (xml.compare(lt, 4, "<!--") == 0) {
            size_t e = xml.find("-->", lt);
            i = e == std::string::npos ? xml.size() : e + 3;
            continue;
        }
        if (xml.compare(lt, 9, "<![CDATA[") == 0) {
            size_t e = xml.find("]]>", lt);
            if (e == std::string::npos) break;
            text += xml.substr(lt + 9, e - lt - 9);
            i = e + 3;
            continue;
        }
        size_t gt = xml.find('>', lt);
        if (gt == std::string::npos) break;
        std::string tag = xml.substr(lt + 1, gt - lt - 1);
        i = gt + 1;
        if (tag.empty() || tag[0] == '?' || tag[0] == '!') { text.clear(); continue; }
        bool closing = tag[0] == '/';
        bool selfClose = tag.back() == '/';
        size_t ns = closing ? 1 : 0;
        size_t end = tag.find_first_of(" \t\r\n/", ns);
        std::string name = tag.substr(ns, end == std::string::npos ? std::string::npos : end - ns);
        size_t colon = name.find(':');
        if (colon != std::string::npos) name = name.substr(colon + 1);
        for (auto& c : name) c = (char)tolower((unsigned char)c);

        if (!closing) {
            if (name == "response") { inResp = true; cur = DavEntry(); inResType = false; }
            else if (name == "resourcetype") inResType = !selfClose;
            else if (name == "collection" && inResp && inResType) cur.entry.isDir = true;
            text.clear();
            if (selfClose && name == "collection" && inResp) cur.entry.isDir = true;
        } else {
            std::string val = trim(xmlUnescape(text));
            if (inResp) {
                if (name == "href") {
                    std::string h = val;
                    size_t sch = h.find("://");
                    if (sch != std::string::npos) {
                        size_t sl = h.find('/', sch + 3);
                        h = sl == std::string::npos ? "/" : h.substr(sl);
                    }
                    cur.href = urlDecode(h);
                } else if (name == "getcontentlength") cur.entry.size = strtoull(val.c_str(), nullptr, 10);
                else if (name == "getlastmodified") cur.entry.mtime = parseHttpDate(val);
                else if (name == "creationdate" && cur.entry.mtime == 0) cur.entry.mtime = parseIso8601(val);
                else if (name == "resourcetype") inResType = false;
                else if (name == "response") {
                    inResp = false;
                    std::string h = cur.href;
                    while (h.size() > 1 && h.back() == '/') h.pop_back();
                    size_t sl = h.find_last_of('/');
                    cur.entry.name = sl == std::string::npos ? h : h.substr(sl + 1);
                    out.push_back(cur);
                }
            }
            text.clear();
        }
    }
    return out;
}

}  // namespace srd
