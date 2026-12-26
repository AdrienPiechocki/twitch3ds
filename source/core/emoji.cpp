#include "emoji.hpp"
#include <algorithm>
#include <cstdio>

namespace emoji {
namespace {
struct Char {
    unsigned cp;
    size_t begin, end;
};

std::vector<Char> decode(const std::string& s) {
    std::vector<Char> out;
    for (size_t i = 0; i < s.size();) {
        unsigned char c = s[i];
        int more = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : c >= 0xc0 ? 1 : 0;
        unsigned cp = more ? c & (0x3f >> more) : c;
        size_t j = i + 1;
        for (; more && j < s.size() && (s[j] & 0xc0) == 0x80; more--) cp = (cp << 6) | (s[j++] & 0x3f);
        out.push_back({cp, i, j});
        i = j;
    }
    return out;
}

// Caractères anciens dessinés en emoji même sans sélecteur de variante.
bool wide(unsigned cp) {
    static const unsigned list[] = {
        0x231a, 0x231b, 0x23e9, 0x23ea, 0x23eb, 0x23ec, 0x23f0, 0x23f3, 0x25fd, 0x25fe, 0x2614, 0x2615, 0x2648, 0x2649,
        0x264a, 0x264b, 0x264c, 0x264d, 0x264e, 0x264f, 0x2650, 0x2651, 0x2652, 0x2653, 0x267f, 0x2693, 0x26a1, 0x26aa,
        0x26ab, 0x26bd, 0x26be, 0x26c4, 0x26c5, 0x26ce, 0x26d4, 0x26ea, 0x26f2, 0x26f3, 0x26f5, 0x26fa, 0x26fd, 0x2705,
        0x270a, 0x270b, 0x2728, 0x274c, 0x274e, 0x2753, 0x2754, 0x2755, 0x2757, 0x2795, 0x2796, 0x2797, 0x27b0, 0x27bf,
        0x2b1b, 0x2b1c, 0x2b50, 0x2b55};
    return std::binary_search(std::begin(list), std::end(list), cp);
}
bool picture(unsigned cp) {
    return (cp >= 0x1f300 && cp <= 0x1faff) || cp == 0x1f004 || cp == 0x1f0cf || cp == 0x1f18e ||
           (cp >= 0x1f191 && cp <= 0x1f19a) || (cp >= 0x1f1e6 && cp <= 0x1f1ff) || cp == 0x1f201 || cp == 0x1f21a ||
           cp == 0x1f22f || (cp >= 0x1f232 && cp <= 0x1f23a) || cp == 0x1f250 || cp == 0x1f251;
}
bool flag(unsigned cp) { return cp >= 0x1f1e6 && cp <= 0x1f1ff; }

// Nombre de caractères de l'emoji qui commence en i ; 0 s'il n'y en a pas.
size_t length(const std::vector<Char>& c, size_t i) {
    auto at = [&](size_t k) { return k < c.size() ? c[k].cp : 0u; };
    unsigned first = c[i].cp;
    if ((first >= '0' && first <= '9') || first == '#' || first == '*') {
        size_t k = i + 1;
        if (at(k) == 0xfe0f) k++;
        return at(k) == 0x20e3 ? k + 1 - i : 0;
    }
    bool variant = at(i + 1) == 0xfe0f && first >= 0xa9 && (first < 0x2000 || (first >= 0x203c && first < 0x3300));
    if (!picture(first) && !wide(first) && !variant) return 0;
    if (flag(first)) return flag(at(i + 1)) ? 2 : 1;
    size_t k = i + 1;
    auto modifiers = [&] {
        while (at(k) == 0xfe0f || (at(k) >= 0x1f3fb && at(k) <= 0x1f3ff) || (at(k) >= 0xe0020 && at(k) <= 0xe007f)) k++;
    };
    modifiers();
    while (at(k) == 0x200d && k + 1 < c.size()) {  // emojis assemblés
        k += 2;
        modifiers();
    }
    return k - i;
}
}

void annotate(const std::string& text, std::vector<Emote>& out) {
    std::vector<Char> c = decode(text);
    std::vector<Emote> found;
    for (size_t i = 0; i < c.size();) {
        size_t n = length(c, i);
        if (!n) { i++; continue; }
        size_t begin = c[i].begin, end = c[i + n - 1].end;
        bool taken = false;
        for (const Emote& e : out) taken |= begin < e.end && end > e.begin;
        if (!taken) {
            // Nom du fichier : les codes en hexadécimal, sans sélecteur sauf dans un assemblage.
            bool joined = false;
            for (size_t k = i; k < i + n; k++) joined |= c[k].cp == 0x200d;
            std::string name;
            for (size_t k = i; k < i + n; k++) {
                if (c[k].cp == 0xfe0f && !joined) continue;
                char hex[12];
                snprintf(hex, sizeof hex, "%s%x", name.empty() ? "" : "-", c[k].cp);
                name += hex;
            }
            found.push_back({begin, end, "https://cdn.jsdelivr.net/gh/jdecked/twemoji@15.1.0/assets/72x72/" + name + ".png"});
        }
        i += n;
    }
    if (found.empty()) return;
    out.insert(out.end(), found.begin(), found.end());
    std::sort(out.begin(), out.end(), [](const Emote& a, const Emote& b) { return a.begin < b.begin; });
}
}
