#include "group.h"

#include <cstdlib>
#include <fstream>
#include <sstream>

using namespace std;

static bool good_port(int p) { return p > 0 && p < 65536; }

bool load_group(const string& path, Group& g, string& msg) {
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
        string word, extra;
        Address a;
        s >> word;
        bool ok = false;
        if (word == "secret") {
            ok = (bool)(s >> g.secret);
        } else if (word == "server") {
            ok = (s >> a.host >> a.port >> a.link) && good_port(a.port) && good_port(a.link);
            g.servers.push_back(a);
        }
        if (!ok || s >> extra) {
            msg = path + ": mistake on line " + to_string(no);
            return false;
        }
    }
    if (g.secret.size() < 16 || g.secret.size() > 200) {
        msg = path + ": the secret must have 16 to 200 letters";
        return false;
    }
    if (g.servers.size() != 3 && g.servers.size() != 5) {
        msg = path + ": a group has 3 or 5 servers";
        return false;
    }
    return true;
}

bool parse_addresses(const string& text, vector<Address>& out) {
    out.clear();
    istringstream s(text);
    string one;
    while (getline(s, one, ',')) {
        size_t colon = one.find(':');
        if (colon == string::npos) return false;
        Address a;
        a.host = one.substr(0, colon);
        a.port = atoi(one.c_str() + colon + 1);
        if (!good_port(a.port)) return false;
        out.push_back(a);
    }
    return !out.empty();
}
