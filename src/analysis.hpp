#pragma once
#include <functional>
#include <istream>
#include <string>
#include <vector>

namespace analysis {
using Bridge = std::function<int(const std::vector<std::string>&)>;
void run(const std::vector<std::string>& args,std::istream& input,const Bridge& bridge,double default_cost_bps);
void import_filing(const std::vector<std::string>& args,std::istream& input,const Bridge& bridge);
}
