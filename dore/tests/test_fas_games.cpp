#include <cassert>
#include "fas_games.hpp"
int main(){using namespace powerd;auto g=generate_fas_games_toml({"com.a.b","com.c.d"});assert(g.find("com.a.b")!=std::string::npos);assert(g.find("com.c.d")!=std::string::npos);return 0;}
