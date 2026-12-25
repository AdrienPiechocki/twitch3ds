// Journal de diagnostic (sans jetons ni adresses signées).
#pragma once
#include <string>

void logOpen(const std::string& file);
void logf(const char* format, ...) __attribute__((format(printf, 1, 2)));
