#include "accounts.h"

#include <fstream>
#include <sstream>

#include "message.h"

using namespace std;

bool load_accounts(const string& path, Engine& eng, Tokens& tokens, string& msg) {
    ifstream in(path);
    if (!in) {
        msg = "cannot open " + path;
        return false;
    }
    string line;
    int no = 0;
    while (getline(in, line)) {
        no++;
        if (line.empty() || line[0] == '#') continue;
        istringstream s(line);
        int64_t user = 0, cash = 0, n = 0;
        string token;
        vector<int64_t> shares;
        bool ok = (bool)(s >> user >> token >> cash);
        while (ok && s >> n) shares.push_back(n);
        ok = ok && s.eof();  // stopped at the end, not at a wrong word
        ok = ok && user > 0 && user <= UINT32_MAX && token.size() <= TOKEN_LEN;
        ok = ok && eng.add_user((uint32_t)user, cash, shares);
        if (!ok) {
            msg = path + ": bad account on line " + to_string(no);
            return false;
        }
        token.resize(TOKEN_LEN, '\0');
        tokens[(uint32_t)user] = token;
    }
    if (tokens.empty()) {
        msg = path + ": no accounts";
        return false;
    }
    return true;
}
