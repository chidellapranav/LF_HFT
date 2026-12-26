#pragma once
#include "factor_model.hpp"
#include <functional>
#include <istream>
#include <string>
#include <vector>

namespace analysis {
using Bridge = std::function<int(const std::vector<std::string>&)>;
void run(const std::vector<std::string>& args,std::istream& input,const Bridge& bridge,double default_cost_bps);
void import_filing(const std::vector<std::string>& args,std::istream& input,const Bridge& bridge);
void wizard(const std::vector<std::string>& args,std::istream& input,const Bridge& bridge,double cost_bps,const factor::History& history,const std::string& source);
void paper_results(const factor::History& history,std::ostream& output);
}
