#pragma once
#include <map>
#include <string>

#include "../engine/engine.h"

typedef std::map<uint32_t, std::string> Tokens;  // user id -> login token

// Each line: user token cash shares-of-stock-0 shares-of-stock-1 ...
// Cash is in paise. Empty lines and lines starting with # are skipped.
bool load_accounts(const std::string& path, Engine& eng, Tokens& tokens, std::string& msg);
