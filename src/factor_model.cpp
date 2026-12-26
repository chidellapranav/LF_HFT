#include "factor_model.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cctype>
#include <fstream>
#include <limits>
#include <numeric>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>

namespace factor {
namespace {
using Vec=std::vector<double>;
constexpr double missing=std::numeric_limits<double>::quiet_NaN();
struct Feature { const char* name; const char* group; };
const std::vector<Feature> schema={
 {"momentum_5","technical"},{"momentum_20","technical"},{"momentum_60","technical"},{"trend_20","technical"},{"volatility_20","technical"},{"volatility_60","technical"},{"volatility_ratio","technical"},{"relative_volume","technical"},{"drawdown_60","technical"},{"year_cycle_sin","cycle"},{"year_cycle_cos","cycle"},{"market_momentum_20","market"},{"market_momentum_60","market"},{"market_breadth_20","market"},{"relative_strength","market"},
 {"revenue_qoq","fundamental"},{"profit_qoq","fundamental"},{"revenue_yoy","fundamental"},{"profit_yoy","fundamental"},{"net_margin","fundamental"},{"debt_equity","fundamental"},{"cashflow_margin","fundamental"},{"orderbook_qoq","fundamental"},{"orderbook_to_revenue","fundamental"},{"raw_material_cost_qoq","fundamental"},{"raw_material_share","fundamental"},{"export_share","fundamental"},{"capacity_utilization","fundamental"},{"sector_cycle","fundamental"},
 {"repo_rate","macro"},{"repo_change_90d","macro"},{"fed_rate","macro"},{"fed_change_90d","macro"},{"rate_spread","macro"},{"gold_change_90d","macro"},{"oil_change_90d","macro"},{"copper_change_90d","macro"},{"aluminum_change_90d","macro"},{"coal_change_90d","macro"},{"usd_inr_change_30d","macro"},{"rbi_meeting_30d","macro"},{"fed_meeting_30d","macro"},
 {"debt_rate_interaction","interaction"},{"oil_input_interaction","interaction"},{"fx_export_interaction","interaction"},{"orders_revenue_interaction","interaction"},{"growth_margin_interaction","interaction"}
};
std::size_t index_of(std::string_view name){
    static const auto indices=[] {std::map<std::string_view,std::size_t> result;for(std::size_t i=0;i<schema.size();++i)result.emplace(schema[i].name,i);return result;}();
    const auto found=indices.find(name);return found==indices.end()?schema.size():found->second;
}
bool known(double x){return std::isfinite(x);}
double avg(const Vec& x){return x.empty()?0:std::accumulate(x.begin(),x.end(),0.0)/x.size();}
double quantile(Vec x,double p){if(x.empty())return 0;std::sort(x.begin(),x.end());const double j=p*(x.size()-1);const auto lo=static_cast<std::size_t>(j);return x[lo]+(x[std::min(lo+1,x.size()-1)]-x[lo])*(j-lo);}
std::chrono::sys_days day(const std::string& s){using namespace std::chrono;if(s.size()!=10||s[4]!='-'||s[7]!='-')throw std::invalid_argument("Invalid date: "+s);for(std::size_t i=0;i<s.size();++i)if(i!=4&&i!=7&&!std::isdigit(static_cast<unsigned char>(s[i])))throw std::invalid_argument("Invalid date: "+s);year_month_day d{year{std::stoi(s.substr(0,4))},month{static_cast<unsigned>(std::stoi(s.substr(5,2)))},std::chrono::day{static_cast<unsigned>(std::stoi(s.substr(8,2)))}};if(!d.ok())throw std::invalid_argument("Invalid date: "+s);return sys_days{d};}
std::string iso(std::chrono::sys_days value){using namespace std::chrono;const year_month_day d{value};auto two=[](unsigned x){return(x<10?"0":"")+std::to_string(x);};return std::to_string(static_cast<int>(d.year()))+"-"+two(static_cast<unsigned>(d.month()))+"-"+two(static_cast<unsigned>(d.day()));}
int age(const std::string& a,const std::string& b){return static_cast<int>((day(a)-day(b)).count());}
bool is_index(const std::string& s){return s=="NIFTY"||s=="NIFTY50"||s=="BANKNIFTY"||s=="INDIAVIX"||s=="SENSEX";}
double product(double a,double b){return known(a)&&known(b)?a*b:missing;}

struct Timed {std::string date;double value;};
using Timelines=std::map<std::pair<std::string,std::string>,std::vector<Timed>>;
struct Context {
    Timelines timelines;
    std::map<std::string,double> market,market60,breadth20;
    const std::vector<Timed>* series(const std::string& symbol,const std::string& name)const{const auto it=timelines.find({symbol,name});return it==timelines.end()?nullptr:&it->second;}
    double latest(const std::string& symbol,const std::string& name,const std::string& asof,int max_age)const{
        const auto* t=series(symbol,name);if(!t)return missing;
        const auto it=std::upper_bound(t->begin(),t->end(),asof,[](const std::string& d,const Timed& x){return d<x.date;});
        if(it==t->begin())return missing;
        const auto& v=*std::prev(it);return age(asof,v.date)<=max_age?v.value:missing;
    }
    double change(const std::string& name,const std::string& date,int days,int tolerance,bool rate=false)const{
        const double now=latest("GLOBAL",name,date,tolerance),past=latest("GLOBAL",name,iso(day(date)-std::chrono::days(days)),tolerance);
        return known(now)&&known(past)&&(rate||past>0)?(rate?now-past:now/past-1):missing;
    }
};
Context make_context(const History& history,const std::vector<Point>& points){
    Context c;for(const auto& p:points)if(known(p.value))c.timelines[{p.symbol,p.name}].push_back({p.date,p.value});
    for(auto& [key,t]:c.timelines){std::sort(t.begin(),t.end(),[](const Timed& a,const Timed& b){return a.date<b.date;});if(std::adjacent_find(t.begin(),t.end(),[](const Timed& a,const Timed& b){return a.date==b.date;})!=t.end())throw std::runtime_error("Duplicate point-in-time factor for "+key.first+"/"+key.second);}
    std::map<std::string,Vec> breadth,long_breadth;
    for(const auto& [s,bars]:history)if(!is_index(s))for(std::size_t i=20;i<bars.size();++i){
        if(bars[i-20].close>0)breadth[bars[i].date].push_back(std::log(bars[i].close/bars[i-20].close));
        if(i>=60&&bars[i-60].close>0)long_breadth[bars[i].date].push_back(std::log(bars[i].close/bars[i-60].close));
    }
    for(const auto& [d,r]:breadth)if(r.size()>=5){c.market[d]=quantile(r,.5);c.breadth20[d]=static_cast<double>(std::count_if(r.begin(),r.end(),[](double x){return x>0;}))/r.size();}
    for(const auto& [d,r]:long_breadth)if(r.size()>=5)c.market60[d]=quantile(r,.5);
    return c;
}
void interactions(Vec& x){auto get=[&](const char* key){return x[index_of(key)];};auto put=[&](const char* key,double value){x[index_of(key)]=value;};put("rate_spread",known(get("repo_rate"))&&known(get("fed_rate"))?get("repo_rate")-get("fed_rate"):missing);put("debt_rate_interaction",product(get("debt_equity"),get("repo_change_90d")));put("oil_input_interaction",product(get("oil_change_90d"),get("raw_material_share")));put("fx_export_interaction",product(get("usd_inr_change_30d"),get("export_share")));put("orders_revenue_interaction",product(get("orderbook_qoq"),get("revenue_qoq")));put("growth_margin_interaction",product(get("revenue_yoy"),get("net_margin")));}
Vec features(const std::string& symbol,const std::vector<quant::Bar>& bars,std::size_t i,const Context& c){
    Vec x(schema.size(),missing);auto put=[&](const char* key,double value){x[index_of(key)]=value;};
    const auto& b=bars[i];const std::string date=b.date;const auto close=b.close;
    put("momentum_5",std::log(close/bars[i-5].close));put("momentum_20",std::log(close/bars[i-20].close));put("momentum_60",std::log(close/bars[i-60].close));
    double sum=0,volume=0,ret=0,squares=0,peak=close;
    for(std::size_t j=i-19;j<=i;++j){sum+=bars[j].close;volume+=bars[j].volume;const auto r=std::log(bars[j].close/bars[j-1].close);ret+=r;squares+=r*r;}
    double ret60=0,squares60=0;
    for(std::size_t j=i-59;j<=i;++j){peak=std::max(peak,bars[j].close);const double r=std::log(bars[j].close/bars[j-1].close);ret60+=r;squares60+=r*r;}
    put("trend_20",std::log(close/(sum/20)));put("volatility_20",std::sqrt(std::max(1e-8,(squares-ret*ret/20)/19)));put("relative_volume",std::log((b.volume+1)/(volume/20+1)));put("drawdown_60",std::log(close/peak));
    const double vol60=std::sqrt(std::max(1e-8,(squares60-ret60*ret60/60)/59));
    put("volatility_60",vol60);put("volatility_ratio",x[index_of("volatility_20")]/vol60);
    const double month=static_cast<unsigned>(std::chrono::year_month_day{day(date)}.month());const double angle=6.283185307179586*month/12;put("year_cycle_sin",std::sin(angle));put("year_cycle_cos",std::cos(angle));
    if(c.market.contains(date)){put("market_momentum_20",c.market.at(date));put("relative_strength",x[index_of("momentum_20")]-c.market.at(date));}
    if(c.market60.contains(date))put("market_momentum_60",c.market60.at(date));
    if(c.breadth20.contains(date))put("market_breadth_20",c.breadth20.at(date));
    for(const auto& f:schema)if(std::string(f.group)=="fundamental")put(f.name,c.latest(symbol,f.name,date,200));
    const auto repo=c.latest("GLOBAL","repo_rate",date,21),fed=c.latest("GLOBAL","fed_rate",date,21);put("repo_rate",repo);put("fed_rate",fed);put("repo_change_90d",c.change("repo_rate",date,90,21,true));put("fed_change_90d",c.change("fed_rate",date,90,21,true));
    for(const auto* commodity:{"gold","oil","copper","aluminum","coal"})put((std::string(commodity)+"_change_90d").c_str(),c.change(std::string(commodity)+"_usd",date,90,80));
    put("usd_inr_change_30d",c.change("usd_inr",date,30,14));put("rbi_meeting_30d",c.latest("GLOBAL","rbi_meeting_30d",date,3));put("fed_meeting_30d",c.latest("GLOBAL","fed_meeting_30d",date,3));interactions(x);return x;
}

struct Sample {std::string symbol,date,end;Vec x;double y,adverse,vol;};
using Samples=std::vector<Sample>;
Samples samples_for(const History& history,const Context& context,const std::string& asof,int h){
    Samples out;const auto stride=static_cast<std::size_t>(std::max(1,h/5));
    for(const auto& [s,bars]:history){if(is_index(s))continue;for(std::size_t i=60;i+static_cast<std::size_t>(h)<bars.size();i+=stride){const auto end=i+h;if(bars[end].date>asof)break;auto x=features(s,bars,i,context);const auto entry=bars[i+1].open;double low=entry;for(std::size_t j=i+1;j<=end;++j)low=std::min(low,bars[j].low);const double ret=std::log(bars[end].close/entry);if(!known(ret)||!known(entry)||entry<=0)continue;out.push_back({s,bars[i].date,bars[end].date,std::move(x),ret,std::log(low/entry),0});out.back().vol=out.back().x[index_of("volatility_20")];}}
    std::sort(out.begin(),out.end(),[](const Sample& a,const Sample& b){return a.date==b.date?a.symbol<b.symbol:a.date<b.date;});return out;
}
using Refs=std::vector<const Sample*>;
Refs before(const Refs& rows,const std::string& boundary){Refs r;for(const auto* x:rows)if(x->end<boundary)r.push_back(x);return r;}
std::vector<std::string> unique_dates(const Refs& rows){std::vector<std::string> dates;for(const auto* x:rows)if(dates.empty()||dates.back()!=x->date)dates.push_back(x->date);return dates;}

struct Design {std::vector<std::size_t> cols;Vec mean,scale;};
Design design(const Refs& rows){Design d;for(std::size_t j=0;j<schema.size();++j){double sum=0,sum2=0;std::size_t n=0;for(auto* row:rows)if(known(row->x[j])){const auto v=row->x[j];sum+=v;sum2+=v*v;++n;}if(n<20||n*10<rows.size()*6)continue;const double m=sum/n,sd=std::sqrt(std::max(0.0,sum2/n-m*m));if(sd<1e-10)continue;d.cols.push_back(j);d.mean.push_back(m);d.scale.push_back(sd);}return d;}
Vec transform(const Design& d,const Vec& raw){Vec v;v.reserve(d.cols.size());for(std::size_t i=0;i<d.cols.size();++i){const auto x=raw[d.cols[i]];v.push_back(known(x)?std::clamp((x-d.mean[i])/d.scale[i],-5.0,5.0):0);}return v;}
struct Stump {std::size_t feature;double split,left,right;};
struct Model {Design d;Vec weights;std::vector<Stump> stumps;double baseline=0,boost_base=0,blend=1,training_fraction=1;};
Vec solve(std::vector<Vec> matrix,Vec rhs){const auto n=rhs.size();for(std::size_t i=0;i<n;++i){std::size_t pivot=i;for(std::size_t j=i+1;j<n;++j)if(std::abs(matrix[j][i])>std::abs(matrix[pivot][i]))pivot=j;std::swap(matrix[i],matrix[pivot]);std::swap(rhs[i],rhs[pivot]);if(std::abs(matrix[i][i])<1e-12)throw std::runtime_error("Singular factor model");const double div=matrix[i][i];for(std::size_t k=i;k<n;++k)matrix[i][k]/=div;rhs[i]/=div;for(std::size_t j=0;j<n;++j)if(j!=i){const double m=matrix[j][i];for(std::size_t k=i;k<n;++k)matrix[j][k]-=m*matrix[i][k];rhs[j]-=m*rhs[i];}}return rhs;}
Model fit(const Refs& rows,double lambda,bool boost=true){
    if(rows.size()<30)throw std::runtime_error("Too few independent training rows");
    Model m;m.d=design(rows);if(m.d.cols.empty())throw std::runtime_error("No varying, sufficiently covered features");const auto p=m.d.cols.size(),n=rows.size();
    std::vector<Vec> x;x.reserve(n);Vec y;y.reserve(n);for(const auto* r:rows){x.push_back(transform(m.d,r->x));y.push_back(r->y);}m.baseline=avg(y);m.boost_base=m.baseline;
    const double ylo=quantile(y,.01),yhi=quantile(y,.99);
    std::vector<Vec> gram(p+1,Vec(p+1));Vec rhs(p+1);for(std::size_t k=0;k<n;++k){Vec row{1};row.insert(row.end(),x[k].begin(),x[k].end());const auto target=std::clamp(y[k],ylo,yhi);for(std::size_t i=0;i<=p;++i){rhs[i]+=row[i]*target;for(std::size_t j=0;j<=p;++j)gram[i][j]+=row[i]*row[j];}}
    for(std::size_t j=1;j<=p;++j)gram[j][j]+=lambda*n;
    m.weights=solve(std::move(gram),std::move(rhs));if(!boost)return m;
    Vec predictions(n,m.baseline);const std::size_t minimum=std::max<std::size_t>(10,n/40);
    for(int round=0;round<18;++round){double best=0;Stump winner{};bool found=false;
        for(std::size_t j=0;j<p;++j)for(double split:{-1.0,-0.5,0.0,0.5,1.0}){double l=0,r=0;std::size_t nl=0,nr=0;for(std::size_t k=0;k<n;++k){const double residual=std::clamp(y[k],ylo,yhi)-predictions[k];if(x[k][j]<=split){l+=residual;++nl;}else{r+=residual;++nr;}}if(nl<minimum||nr<minimum)continue;const double gain=l*l/nl+r*r/nr;if(gain>best){best=gain;winner={j,split,.12*l/nl,.12*r/nr};found=true;}}
        if(!found||best<1e-10)break;
        m.stumps.push_back(winner);for(std::size_t k=0;k<n;++k)predictions[k]+=x[k][winner.feature]<=winner.split?winner.left:winner.right;
    }return m;
}
std::pair<double,double> components(const Model& m,const Vec& raw){const auto x=transform(m.d,raw);double ridge=m.weights[0],boost=m.boost_base;for(std::size_t j=0;j<x.size();++j)ridge+=m.weights[j+1]*x[j];for(const auto& stump:m.stumps)boost+=x[stump.feature]<=stump.split?stump.left:stump.right;return {ridge,boost};}
double predict(const Model& m,const Vec& raw){const auto [r,b]=components(m,raw);return m.blend*r+(1-m.blend)*b;}
Refs trailing_rows(const Refs& rows,double fraction){
    if(fraction==1||rows.empty())return rows;
    const auto dates=unique_dates(rows);
    const auto boundary=dates[static_cast<std::size_t>(dates.size()*(1-fraction))];
    Refs recent;for(auto* row:rows)if(row->date>=boundary)recent.push_back(row);
    return recent;
}
Model select_and_fit(const Refs& train){
    const auto dates=unique_dates(train);double lambda=.2,blend=1,fraction=1;
    if(dates.size()>=12){
        const auto split=dates[dates.size()*3/4];const auto inner=before(train,split);
        Refs validate;for(auto* s:train)if(s->date>=split)validate.push_back(s);
        if(inner.size()>=30&&validate.size()>=10){
            double best=std::numeric_limits<double>::infinity();
            // Select the lookback on the inner chronological split only. The outer test is untouched.
            for(double candidate_fraction:{1.0,.5}){
                const auto candidate_rows=trailing_rows(inner,candidate_fraction);
                if(candidate_rows.size()<30||unique_dates(candidate_rows).size()<12)continue;
                std::vector<Stump> boost_stumps;bool boost_fitted=false;
                for(double candidate:{.05,.2,1.0,5.0}){
                    try{
                        auto model=fit(candidate_rows,candidate,!boost_fitted);
                        if(boost_fitted)model.stumps=boost_stumps;
                        else{boost_stumps=model.stumps;boost_fitted=true;}
                        double cross=0,den=0;
                        for(auto* row:validate){const auto [r,b]=components(model,row->x);cross+=(row->y-b)*(r-b);den+=(r-b)*(r-b);}
                        const double w=den>1e-12?std::clamp(cross/den,0.0,1.0):1;
                        double error=0;for(auto* row:validate){const auto [r,b]=components(model,row->x);error+=std::abs(row->y-(w*r+(1-w)*b));}
                        if(error<best){best=error;lambda=candidate;blend=w;fraction=candidate_fraction;}
                    }catch(const std::exception&){}
                }
            }
        }
    }
    auto m=fit(trailing_rows(train,fraction),lambda);m.blend=blend;m.training_fraction=fraction;return m;
}

struct Validation {double mae=0,baseline=0,accuracy=0,trade_mean=0,trade_win_rate=0;std::size_t n=0,windows=0,trades=0;bool target_specific=false;Vec residuals,adverse,volatilities;};
Validation validate_walk(const Refs& all,const std::string& target,double cost_bps){
    Validation result;const auto dates=unique_dates(all);if(dates.size()<18)return result;
    struct Pred{const Sample* row;double prediction,baseline;};std::vector<Pred> preds;
    for(int fold=0;fold<3;++fold){const auto start=dates.size()*(55+fold*15)/100,end=dates.size()*(70+fold*15)/100;if(start>=dates.size()||start>=end)continue;const auto train=before(all,dates[start]);if(train.size()<30)continue;
        try{const auto m=select_and_fit(train);for(auto* row:all)if(row->date>=dates[start]&&(end==dates.size()||row->date<dates[end]))preds.push_back({row,predict(m,row->x),m.baseline});}catch(const std::exception&){continue;}}
    const auto target_count=std::count_if(preds.begin(),preds.end(),[&](const Pred& p){return p.row->symbol==target;});
    // Prefer out-of-sample errors for the requested security; cross-sectional errors are the fallback.
    const bool own=target_count>=12;result.target_specific=own;std::string end_of_window,trade_end;
    const double cost=cost_bps/10000,net_multiplier=(1-cost)/(1+cost),break_even=-std::log(net_multiplier);
    for(const auto& p:preds){if(own&&p.row->symbol!=target)continue;const auto& s=*p.row;result.mae+=std::abs(s.y-p.prediction);result.baseline+=std::abs(s.y-p.baseline);result.accuracy+=(s.y>0)==(p.prediction>0);++result.n;
        const double scale=std::max(.002,s.vol);result.residuals.push_back((s.y-p.prediction)/scale);result.adverse.push_back(s.adverse/scale);result.volatilities.push_back(scale);
        if(end_of_window.empty()||s.date>end_of_window){++result.windows;end_of_window=s.end;}
        // Only cost-clearing, non-overlapping target-specific predictions count toward economic evidence.
        if(own&&p.prediction>break_even&&(trade_end.empty()||s.date>=trade_end)){
            const double pnl=std::exp(s.y)*net_multiplier-1;
            ++result.trades;result.trade_mean+=pnl;result.trade_win_rate+=pnl>0;trade_end=s.end;
        }
    }
    if(result.n){result.mae/=result.n;result.baseline/=result.n;result.accuracy/=result.n;}
    if(result.trades){result.trade_mean/=result.trades;result.trade_win_rate/=result.trades;}
    return result;
}

double wilson_lower(double rate,std::size_t n){
    if(!n)return 0;
    constexpr double z=1.2815515655446004; // one-sided 90% Wilson bound
    const double size=static_cast<double>(n),z2=z*z;
    return std::max(0.0,(rate+z2/(2*size)-z*std::sqrt((rate*(1-rate)+z2/(4*size))/size))/(1+z2/size));
}

void assess_regime(Forecast& f,const Vec& current,const Model& m,const Validation& v,const std::vector<quant::Bar>& bars,std::size_t count,double cost_bps){
    const auto get=[&](const char* name){return current[index_of(name)];};
    f.broad_market_available=known(get("market_momentum_20"))&&known(get("market_momentum_60"));
    f.market_trend_20=f.broad_market_available?get("market_momentum_20"):get("momentum_20");
    f.market_trend_60=f.broad_market_available?get("market_momentum_60"):get("momentum_60");
    f.volatility_floor=std::max({.002,get("volatility_20"),get("volatility_60"),quantile(v.volatilities,.5)});
    const bool declining=f.market_trend_20<0&&f.market_trend_60<0&&(get("momentum_20")<0||get("momentum_60")<0);
    const bool sudden_decline=f.market_trend_20 < -f.volatility_floor*std::sqrt(20.0)&&get("momentum_20")<0;
    f.risk_off=declining||sudden_decline;
    // Integrate the observed 20/60-session mean daily market drift with the existing 63-session decay.
    // This is a conservative scenario continuation assumption, not an additional fitted return target.
    if(f.risk_off){
        const double daily_drift=std::min(0.0,(f.market_trend_20/20+f.market_trend_60/60)/2);
        f.regime_drift_cap=daily_drift*63*(-std::expm1(-static_cast<double>(f.modeled_sessions)/63));
    }
    const std::set<std::string_view> regime_features={"momentum_20","momentum_60","market_momentum_20","market_momentum_60","volatility_ratio","repo_change_90d","fed_change_90d","usd_inr_change_30d"};
    for(std::size_t i=0;i<m.d.cols.size();++i){const auto col=m.d.cols[i];if(known(current[col])&&regime_features.contains(schema[col].name))f.max_regime_z=std::max(f.max_regime_z,std::abs((current[col]-m.d.mean[i])/m.d.scale[i]));}
    f.regime_outside=f.max_regime_z>3.5;
    if(f.requested_sessions>42){
        const auto begin=bars.begin()+static_cast<std::ptrdiff_t>(count>260?count-260:0);
        quant::Settings settings;settings.fee_bps=cost_bps;settings.slip_bps=0;
        const auto recent=quant::holding_signal(std::vector<quant::Bar>(begin,bars.begin()+static_cast<std::ptrdiff_t>(count)),settings,21);
        f.short_confirmation_ready=recent.ready;f.short_confirmation=recent.probability;
    }
}

struct Shock {std::string name;std::vector<std::pair<std::string,double>> changes;double dispersion=1;double gap=0;bool upside=false;};
const std::vector<Shock> shocks={
 {"Learned baseline",{},1},
 {"Business upside",{{"revenue_qoq",.10},{"profit_qoq",.15},{"orderbook_qoq",.20}},1,0,true},
 {"Business deterioration",{{"revenue_qoq",-.10},{"profit_qoq",-.15},{"orderbook_qoq",-.20},{"net_margin",-.03}},1},
 {"RBI / Fed tightening",{{"repo_rate",1},{"fed_rate",1},{"repo_change_90d",1},{"fed_change_90d",1}},1.15},
 {"Raw materials squeeze",{{"oil_change_90d",.20},{"copper_change_90d",.15},{"aluminum_change_90d",.15},{"raw_material_cost_qoq",.15}},1.25},
 {"Risk-off / weaker rupee",{{"gold_change_90d",.15},{"usd_inr_change_30d",.05},{"market_momentum_20",-.10}},1.35,-.1053605156578263},
 {"High uncertainty",{},1.5}
};
StressResult simulate(const Model& m,const Vec& current,const Validation& v,int requested,int step,double cost,int paths,const Shock& shock,double volatility_floor,bool risk_off,double regime_drift_cap){
    Vec altered=current;std::size_t changed=0;for(const auto& [name,delta]:shock.changes){const auto j=index_of(name);if(j<altered.size()&&known(altered[j])&&std::find(m.d.cols.begin(),m.d.cols.end(),j)!=m.d.cols.end()){altered[j]+=delta;++changed;}}
    interactions(altered);double expected=shock.gap<0?std::min(predict(m,altered),predict(m,current)):predict(m,altered);
    if(risk_off&&!shock.upside)expected=std::min(regime_drift_cap,expected);
    const double round_trip=cost/10000;Vec outcomes, adverse;outcomes.reserve(paths);adverse.reserve(paths);
    std::mt19937_64 rng(2026);std::uniform_int_distribution<std::size_t> draw(0,v.residuals.size()-1);std::size_t losses=0,drawdowns=0;
    for(int i=0;i<paths;++i){double log_return=shock.gap,low=std::min(0.0,shock.gap),peak=0,max_dd=1-std::exp(low);for(int start=0;start<requested;start+=step){const double frac=std::min(step,requested-start)/static_cast<double>(step);const auto k=draw(rng);const double vol=std::max(volatility_floor,v.volatilities[k]);const double decay=std::exp(-static_cast<double>(start)/63);const auto increment=expected*decay*frac+v.residuals[k]*vol*shock.dispersion*std::sqrt(frac);const double excursion=v.adverse[k]*vol*shock.dispersion*std::sqrt(frac);const double path_low=std::min({log_return,log_return+excursion,log_return+increment});low=std::min(low,path_low);max_dd=std::max(max_dd,1-std::exp(std::min(0.0,path_low-peak)));log_return+=increment;peak=std::max(peak,log_return);}
        const double pnl=std::exp(std::clamp(log_return,-80.0,40.0))*(1-round_trip)/(1+round_trip)-1;outcomes.push_back(pnl);adverse.push_back(std::exp(std::max(-80.0,low))-1);losses+=pnl<0;drawdowns+=max_dd>=.10;}
    std::sort(outcomes.begin(),outcomes.end());StressResult r;r.name=shock.name;r.worst=outcomes.front();r.best=outcomes.back();r.low=quantile(outcomes,.05);r.median=quantile(outcomes,.5);r.high=quantile(outcomes,.95);r.average=avg(outcomes);r.loss_chance=static_cast<double>(losses)/paths;r.target75=quantile(outcomes,.75);r.target90=quantile(outcomes,.90);r.adverse10=quantile(adverse,.10);r.drawdown_chance=static_cast<double>(drawdowns)/paths;r.changed=changed;
    const auto tail=std::max<std::size_t>(1,outcomes.size()/20);r.tail_loss=std::accumulate(outcomes.begin(),outcomes.begin()+static_cast<std::ptrdiff_t>(tail),0.0)/tail;return r;
}
}

std::vector<Point> read_points(const std::string& filename){std::ifstream in(filename);if(!in)return{};std::string line;std::getline(in,line);if(line.starts_with("\xef\xbb\xbf"))line.erase(0,3);if(line!="symbol,available_date,factor,value")throw std::runtime_error("Factor CSV requires symbol,available_date,factor,value: "+filename);std::vector<Point> out;const std::set<std::string> global={"repo_rate","fed_rate","gold_usd","oil_usd","copper_usd","aluminum_usd","coal_usd","usd_inr","rbi_meeting_30d","fed_meeting_30d"};while(std::getline(in,line)){if(line.empty())continue;std::replace(line.begin(),line.end(),',',' ');std::istringstream row(line);Point p;std::string extra;if(!(row>>p.symbol>>p.date>>p.name>>p.value)||row>>extra||!known(p.value))throw std::runtime_error("Invalid point-in-time factor row in "+filename);day(p.date);const auto i=index_of(p.name);if(p.symbol=="GLOBAL"?!global.contains(p.name):i==schema.size()||std::string(schema[i].group)!="fundamental")throw std::runtime_error("Unsupported source factor: "+p.name);out.push_back(std::move(p));}return out;}

Forecast forecast(const History& history,const std::vector<Point>& points,const std::string& symbol,const std::string& asof,int sessions,double price,double cost_bps,bool actual_data,const std::string& source,int paths){
    Forecast f;f.requested_sessions=sessions;f.reference_price=price;f.source=source;f.cost_fraction=cost_bps/10000;
    if(sessions<5||sessions>1260||paths<100||paths>50000||!known(price)||price<=0||cost_bps<0||cost_bps>500){f.reason="Invalid forecast horizon, price or costs";return f;}
    if(!history.contains(symbol)){f.reason="No permitted local price history for "+symbol;return f;}
    const auto& bars=history.at(symbol);const auto end=std::upper_bound(bars.begin(),bars.end(),asof,[](const std::string& d,const quant::Bar& b){return d<b.date;});const auto count=static_cast<std::size_t>(end-bars.begin());
    if(count<110){f.reason="Need at least 110 unique trading sessions for initial feature construction and chronological learning";return f;}
    f.last_date=bars[count-1].date;f.direct=sessions<=42||count>=static_cast<std::size_t>(sessions)*5+90;f.modeled_sessions=f.direct?sessions:21;
    if(count<static_cast<std::size_t>(f.modeled_sessions)+90){f.reason="Not enough mature horizon labels";return f;}
    const auto context=make_context(history,points);const auto current=features(symbol,bars,count-1,context);
    const auto all_samples=samples_for(history,context,asof,f.modeled_sessions);Refs all;std::set<std::string> symbols;for(const auto& r:all_samples){all.push_back(&r);symbols.insert(r.symbol);}f.training_rows=all.size();f.training_symbols=symbols.size();
    if(all.size()<50){f.reason="Insufficient mature supervised observations";return f;}
    Model model;Validation val;
    try{val=validate_walk(all,symbol,cost_bps);model=select_and_fit(all);}catch(const std::exception& error){f.reason=error.what();return f;}
    f.validation_rows=val.n;f.independent_windows=val.windows;f.model_mae=val.mae;f.baseline_mae=val.baseline;f.direction_accuracy=val.accuracy;f.skill=val.baseline>0?1-val.mae/val.baseline:0;f.ridge_weight=model.blend;
    f.independent_entry_signals=val.trades;f.heldout_trade_mean=val.trade_mean;f.heldout_trade_win_rate=val.trade_win_rate;f.training_fraction=model.training_fraction;
    f.heldout_win_lower=wilson_lower(val.trade_win_rate,val.trades);
    const auto fitted_rows=trailing_rows(all,model.training_fraction);symbols.clear();
    for(const auto* row:fitted_rows)symbols.insert(row->symbol);
    f.training_rows=fitted_rows.size();f.training_symbols=symbols.size();
    const auto transformed=transform(model.d,current);f.features=model.d.cols.size();
    for(std::size_t j=0;j<model.d.cols.size();++j){const auto i=model.d.cols[j];const bool present=known(current[i]);f.current_features+=present;const std::string group=schema[i].group;if(present&&group=="macro")++f.macro_features;if(present&&group=="fundamental")++f.fundamental_features;f.effects.push_back({schema[i].name,group,present?current[i]:0,model.blend*model.weights[j+1]*transformed[j],present});}
    for(const auto& def:schema){const auto active=std::find_if(f.effects.begin(),f.effects.end(),[&](const FeatureEffect& e){return e.name==def.name&&e.present;});if(active==f.effects.end()&&(std::string(def.group)=="fundamental"||std::string(def.group)=="macro"))f.gaps.push_back(def.name);}
    std::sort(f.effects.begin(),f.effects.end(),[](const FeatureEffect& a,const FeatureEffect& b){return std::abs(a.contribution)>std::abs(b.contribution);});
    if(val.residuals.size()<10){f.reason="Model fitted, but too few out-of-sample errors for calibrated simulation";return f;}
    assess_regime(f,current,model,val,bars,count,cost_bps);
    f.fitted=true;
    for(const auto& shock:shocks){
        auto simulated=simulate(model,current,val,sessions,f.modeled_sessions,cost_bps,paths,shock,f.volatility_floor,f.risk_off,f.regime_drift_cap);
        if(shock.gap<0)f.risk_off_tail_loss=simulated.tail_loss;
        f.scenarios.push_back(std::move(simulated));
    }
    const bool fresh=age(asof,f.last_date)>=0&&age(asof,f.last_date)<=7;
    const bool price_consistent=std::abs(std::log(price/bars[count-1].close))<=std::log(1.20);
    const bool data_ok=actual_data&&fresh&&price_consistent&&f.fundamental_features>=1&&f.macro_features>=2&&f.current_features*10>=f.features*7;
    const bool statistical=val.target_specific&&val.n>=20&&val.windows>=3&&f.skill>=.02&&f.direction_accuracy>=.50;
    const bool economic=val.trades>=3&&val.trade_mean>0&&val.trade_win_rate>=.52&&f.heldout_win_lower>=.5;
    f.validated=data_ok&&f.direct&&statistical&&economic&&!f.regime_outside;
    if(!actual_data)f.reason="Synthetic demonstration data; no live trade assessment";
    else if(!fresh)f.reason="Local price history is stale relative to the requested analysis date";
    else if(!price_consistent)f.reason="Local close differs materially from the official reference price; check corporate-action adjustments";
    else if(!f.direct)f.reason="Requested horizon lacks mature independent outcomes; short-horizon projection only";
    else if(!data_ok)f.reason="Missing learned business/fundamental or macro factors; technical-only evidence is insufficient";
    else if(f.regime_outside)f.reason="Current market or macro regime lies outside the fitted historical feature range";
    else if(!statistical)f.reason="Purged walk-forward evidence did not satisfy the minimum skill and independent-period gates";
    else if(!economic)f.reason="Independent held-out cost-clearing signals lack sufficient positive net performance or win-rate confidence";
    else if(f.risk_off){f.decision="PASS";f.reason="Confirmed declining or abruptly deteriorating market trend blocks a new long-only entry";}
    else if(sessions>42&&(!f.short_confirmation_ready||f.short_confirmation<.5)){f.decision="PASS";f.reason="Recent 21-session cost-aware classifier does not confirm the long-horizon entry";}
    else {
        const auto& base=f.scenarios.front();
        const double limit=sessions<=42?-.30:-.50;const double odds=1-base.loss_chance;
        if(base.median>0&&base.average>0&&odds>=.52&&base.low>=limit&&base.tail_loss>=limit&&f.risk_off_tail_loss>=limit){f.decision="CONSIDER ENTRY";f.reason="Passed cost-adjusted evidence, current regime and stressed downside gates on the validated horizon";}
        else{f.decision="PASS";f.reason="Validated model did not pass the aggressive return / stressed downside criteria";}
    }
    return f;
}
}
