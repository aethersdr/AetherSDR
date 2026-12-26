#include "OmPowerCalibration.h"
#include <iostream>
using namespace AetherSDR::OmPowerCalibration;
int main() {
    auto a = defaults(3500);
    auto b = defaults(2500);
    if(a.size()!=27 || !b.empty() || convert(64,a)->watts!=1270) return 1;
    for(auto& p:a) if(p.first==64) p.second=1300;
    b={{0,0},{64,900},{127,2500}};
    const auto ac=exportCsv(a,3500), bc=exportCsv(b,2500);
    if(ac.find("RAW (OM3500A);Power (W)\r\n")==std::string::npos || ac.find("64;1300\r\n")==std::string::npos) return 2;
    if(parseCsv(ac,3500)!=std::optional<Points>(a) || parseCsv(bc,2500)!=std::optional<Points>(b)) return 3;
    if(parseCsv(ac,2500) || parseCsv(bc,3500)) return 4;
    const auto legacy=parseCsv("OM3500A,RAW,W\n0,0\n64,1300\n",3500);
    if(!legacy || convert(64,*legacy)->watts!=1300) return 5;
    if(!parseCsv("OM2500A;RAW;W\r\n0;0\r\n64;900\r\n",2500)) return 6;
    if(parseCsv("OM3500A,RAW,W\n0,0\n64,13,00\n",3500) || parseCsv("OM3500A,RAW,W\n0,0\n64,1300\n64,1400\n",3500)) return 7;
    if(parseCsv("RAW (OM3500A);Power (W)\n0;0\n64,1300\n",3500) || parseCsv("OM3500A,RAW,W\n0,0\n128,1300\n",3500)) return 8;
    if(parseCsv(exportCsv({},2500),2500)!=std::optional<Points>(Points{})) return 9;
    if(convert(64,a)->watts!=1300 || convert(64,b)->watts!=900 || convert(64,defaults(3500))->watts!=1270) return 10;
    Points full; for(int i=0;i<128;++i) full.emplace_back(i,i*10);
    if(parseCsv(exportCsv(full,3500),3500)!=std::optional<Points>(full)) return 11;
    if(parseCsv(std::string(32769,'x'),3500) || parseCsv("OM3500A,RAW,W\n0,0\n64,1300.5\n",3500)) return 12;
    std::cout << "CSV and independent model curves: 12 checks passed\n";
}
