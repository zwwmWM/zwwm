#pragma once

#include <string>
#include <vector>

// Clipboard ownership through wlr-data-control, served by a fresh copy of
// this program so the caller can exit at once.
//
// Starts `executable --serve-clipboard MIME...` and hands it `bytes`.
bool offer_clipboard(const std::string& executable, const std::string& bytes, const std::vector<std::string>& mime_types);
// The --serve-clipboard side: reads stdin, owns the selection until replaced.
int serve_clipboard(const std::vector<std::string>& mime_types);
