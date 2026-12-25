#pragma once
#include <atomic>

// Langue de l'interface : chaque texte affiché est écrit dans les deux langues, à l'endroit où il sert.
enum Language { kFrench = 0, kEnglish = 1 };

inline std::atomic<int>& language() {
    static std::atomic<int> l{kEnglish};  // anglais par défaut
    return l;
}

inline const char* tr(const char* fr, const char* en) { return language() == kEnglish ? en : fr; }
