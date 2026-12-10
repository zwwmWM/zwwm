#pragma once

#include <string>
#include <vector>

// Runs `executable --serve-clipboard MIME...`, which owns the clipboard so the caller can exit.
bool offer_clipboard(const std::string& executable, const std::string& bytes, const std::vector<std::string>& mime_types);
// The --serve-clipboard side: reads stdin, owns the selection until replaced.
int serve_clipboard(const std::vector<std::string>& mime_types);
