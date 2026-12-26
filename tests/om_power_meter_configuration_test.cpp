#include "OmPowerMeterConfiguration.h"
#include <iostream>
using namespace AetherSDR::OmPowerMeterConfiguration;
int main() {
    Configuration c;
    const auto def = decode(encode(c));
    if (!def || def->points3500.size()!=27 || !def->points2500.empty()) return 1;
    c.model=2500; c.avgMs=4000; c.peakMs=5000;
    c.points2500={{0,0},{64,1000}};
    for(auto& p:c.points3500) if(p.first==64) p.second=1300;
    const auto json=encode(c);
    const auto round=decode(json);
    if (!round || round->model!=2500 || round->avgMs!=4000 || round->peakMs!=5000 ||
        round->points3500!=c.points3500 || round->points2500!=c.points2500) return 2;
    if (decode(QStringLiteral("{")) || decode(QStringLiteral("[]")) || decode(QString())) return 3;
    auto obj=QJsonDocument::fromJson(json.toUtf8()).object();
    auto rejects=[&](const QString& key,const QJsonValue& value) {
        auto bad=obj; bad.insert(key,value);
        return !decode(QString::fromUtf8(QJsonDocument(bad).toJson(QJsonDocument::Compact)));
    };
    if(!rejects(QStringLiteral("version"),2) || !rejects(QStringLiteral("version"),0)) return 4;
    if(!rejects(QStringLiteral("model"),1234) || !rejects(QStringLiteral("avgMs"),499) ||
        !rejects(QStringLiteral("peakMs"),10001)) return 5;
    if(!rejects(QStringLiteral("om2500a"),QJsonArray{QJsonArray{0,0},QJsonArray{64,1000},QJsonArray{64,1100}})) return 6;
    if(!rejects(QStringLiteral("om2500a"),QJsonArray{QJsonArray{0,0},QJsonArray{64,1000.5}})) return 7;
    if(!rejects(QStringLiteral("om2500a"),QStringLiteral("not an array"))) return 8;
    if(decode(QString(32769,QLatin1Char('x')))) return 9;
    obj.remove(QStringLiteral("om3500a"));
    if(decode(QString::fromUtf8(QJsonDocument(obj).toJson()))) return 10;
    std::cout << "Meter configuration JSON: 10 checks passed\n";
}
