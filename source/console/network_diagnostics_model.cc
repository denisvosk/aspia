// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "console/network_diagnostics_model.h"
#include "console/display_units.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QHostAddress>
#include <QMap>
#include <QSet>
#include <algorithm>
#include <cmath>
namespace console {
namespace {
using Report=NetworkDiagnosticReport;
using Transfer=proto::system_info::NetworkTransferResult;
using Ping=proto::system_info::NetworkPingResult;
using Adapter=proto::system_info::NetworkDiagnosticAdapter;
const Report& visibleReport(const Report& report){
    static const Report denied=[](){Report r;r.set_status(Report::ACCESS_DENIED);return r;}();
    return report.status()==Report::ACCESS_DENIED?denied:report;
}
QString str(const std::string& s){return QString::fromUtf8(s.data(),int(s.size()));}
QString timestamp(qint64 value){return value>0?QDateTime::fromSecsSinceEpoch(value).toLocalTime().toString(QStringLiteral("dd.MM.yyyy HH:mm:ss")):QCoreApplication::translate("NetworkDiagnostics","Not tested");}
QString number(double n){return QLocale().toString(n,'f',n<10?2:n<100?1:0);}
QString bpsText(quint64 bps){if(!bps)return QCoreApplication::translate("NetworkDiagnostics","Unknown");return bps>=1000000000?
    QCoreApplication::translate("NetworkDiagnostics","%1 Gbit/s").arg(number(bps/1000000000.)):QCoreApplication::translate("NetworkDiagnostics","%1 Mbit/s").arg(number(bps/1000000.));}
QStringList addresses(const Adapter* a){QStringList values;if(a)for(const auto& ip:a->addresses())values<<str(ip.address());return values;}
QStringList csvFields(QStringList fields){
    for(auto& value:fields){int offset=0;
        while(offset<value.size()&&(value[offset].isSpace()||value[offset].category()==QChar::Other_Control||value[offset].category()==QChar::Other_Format))++offset;
        if(offset<value.size()&&QStringLiteral("=+-@").contains(value[offset]))value.prepend(QLatin1Char('\''));
    }return fields;
}
QStringList exportHeaders(){auto h=networkDiagnosticHeaders();h<<QCoreApplication::translate("NetworkDiagnostics","Windows name")<<QCoreApplication::translate("NetworkDiagnostics","Group")<<QCoreApplication::translate("NetworkDiagnostics","Parameters checked")
    <<QCoreApplication::translate("NetworkDiagnostics","Test started")<<QCoreApplication::translate("NetworkDiagnostics","Local server")<<QCoreApplication::translate("NetworkDiagnostics","Server IP")<<QCoreApplication::translate("NetworkDiagnostics","Share")<<QCoreApplication::translate("NetworkDiagnostics","Gateway")
    <<QCoreApplication::translate("NetworkDiagnostics","Gateway ping")<<QCoreApplication::translate("NetworkDiagnostics","Gateway loss")<<QCoreApplication::translate("NetworkDiagnostics","Download URL")<<QCoreApplication::translate("NetworkDiagnostics","Download destination")
    <<QCoreApplication::translate("NetworkDiagnostics","Received bytes")<<QCoreApplication::translate("NetworkDiagnostics","Receive time, ms")<<QCoreApplication::translate("NetworkDiagnostics","Sent bytes")<<QCoreApplication::translate("NetworkDiagnostics","Send time, ms")
    <<QCoreApplication::translate("NetworkDiagnostics","Downloaded bytes")<<QCoreApplication::translate("NetworkDiagnostics","Download time, ms")<<QCoreApplication::translate("NetworkDiagnostics","Details");return h;}
QStringList exportCells(const NetworkDiagnosticEntry& e){auto cells=networkDiagnosticRow(e).cells;const auto& r=visibleReport(e.report);
    QStringList notes;for(const auto& n:r.notes())notes<<str(n);
    for(const auto* result:{&r.upload(),&r.download(),&r.internet_download()})if(!result->detail().empty())notes<<str(result->detail());
    cells<<str(r.computer_name())<<e.target.group<<timestamp(r.collected_at())<<timestamp(r.test_started_at())
        <<str(r.target().server())<<str(r.target().server_ip())<<str(r.target().share())<<str(r.gateway_ping().target())
        <<networkPingText(r.gateway_ping())<<networkLossText(r.gateway_ping())<<str(r.internet_url())
        <<(r.internet_is_local()?QCoreApplication::translate("NetworkDiagnostics","Local network"):QCoreApplication::translate("NetworkDiagnostics","Update server"))
        <<QString::number(r.download().bytes())<<QString::number(r.download().elapsed_ms())
        <<QString::number(r.upload().bytes())<<QString::number(r.upload().elapsed_ms())
        <<QString::number(r.internet_download().bytes())<<QString::number(r.internet_download().elapsed_ms())
        <<notes.join(QStringLiteral("; "));return cells;}
bool finitePing(const Ping& p){return std::isfinite(p.min_ms())&&std::isfinite(p.average_ms())&&std::isfinite(p.max_ms())
    &&p.min_ms()>=0&&p.average_ms()>=p.min_ms()&&p.max_ms()>=p.average_ms();}
}
QStringList networkDiagnosticHeaders(){return {QCoreApplication::translate("NetworkDiagnostics","Computer"),QCoreApplication::translate("NetworkDiagnostics","ID / address"),QCoreApplication::translate("NetworkDiagnostics","Online"),QCoreApplication::translate("NetworkDiagnostics","Local IP"),QCoreApplication::translate("NetworkDiagnostics","Connection"),
    QCoreApplication::translate("NetworkDiagnostics","Ping"),QCoreApplication::translate("NetworkDiagnostics","Loss"),QCoreApplication::translate("NetworkDiagnostics","LAN receive"),QCoreApplication::translate("NetworkDiagnostics","LAN send"),QCoreApplication::translate("NetworkDiagnostics","Internet download"),QCoreApplication::translate("NetworkDiagnostics","Network test")};}
const Adapter* networkDiagnosticAdapter(const Report& r){
    if(r.status()==Report::ACCESS_DENIED)return nullptr;
    for(const auto& a:r.adapters())if(r.target().adapter_id()&&a.id()==r.target().adapter_id())return &a;
    for(const auto& a:r.adapters())if(a.up()&&a.physical()&&a.addresses_size()&&a.gateways_size())return &a;
    for(const auto& a:r.adapters())if(a.up()&&a.physical()&&a.addresses_size())return &a;
    return nullptr;
}
QString networkDiagnosticSubnet(const QString& address,int prefix){bool ok=false;const quint32 ip=QHostAddress(address).toIPv4Address(&ok);
    if(!ok||prefix<0||prefix>32)return {};
    const quint32 mask=prefix?0xffffffffU<<(32-prefix):0;
    return QHostAddress(ip&mask).toString()+QLatin1Char('/')+QString::number(prefix);
}
QString networkDiagnosticStatus(Report::Status s){switch(s){case Report::SUCCESS:return QCoreApplication::translate("NetworkDiagnostics","Ready");case Report::PARTIAL:return QCoreApplication::translate("NetworkDiagnostics","Partial");
    case Report::ACCESS_DENIED:return QCoreApplication::translate("NetworkDiagnostics","Access denied");case Report::UNAVAILABLE:return QCoreApplication::translate("NetworkDiagnostics","Unavailable");case Report::BUSY:return QCoreApplication::translate("NetworkDiagnostics","Host is busy");
    case Report::CANCELLED:return QCoreApplication::translate("NetworkDiagnostics","Stopped");default:return QCoreApplication::translate("NetworkDiagnostics","Not checked");}}
QString networkTransferStatus(Transfer::Status s){switch(s){case Transfer::SUCCESS:return QCoreApplication::translate("NetworkDiagnostics","Ready");case Transfer::NO_TARGET:return QCoreApplication::translate("NetworkDiagnostics","No local server");
    case Transfer::ACCESS_DENIED:return QCoreApplication::translate("NetworkDiagnostics","Access denied");case Transfer::TIMEOUT:return QCoreApplication::translate("NetworkDiagnostics","Timed out");case Transfer::UNAVAILABLE:return QCoreApplication::translate("NetworkDiagnostics","Unavailable");
    case Transfer::CANCELLED:return QCoreApplication::translate("NetworkDiagnostics","Stopped");case Transfer::TOO_SHORT:return QCoreApplication::translate("NetworkDiagnostics","Short sample");default:return QCoreApplication::translate("NetworkDiagnostics","Not tested");}}
std::optional<double> networkTransferMbps(const Transfer& r){
    if((r.status()!=Transfer::SUCCESS&&r.status()!=Transfer::TOO_SHORT)||!r.elapsed_ms()||!r.bytes())return std::nullopt;
    return double(r.bytes())*8./double(r.elapsed_ms())/1000.;
}
QString networkTransferText(const Transfer& r){const auto rate=networkTransferMbps(r);if(!rate)return networkTransferStatus(r.status());
    auto s=QCoreApplication::translate("NetworkDiagnostics","%1 Mbit/s").arg(number(*rate));if(r.status()==Transfer::TOO_SHORT)s+=QStringLiteral(" \u00b7 ")+QCoreApplication::translate("NetworkDiagnostics","Short sample");return s;}
QString networkPingText(const Ping& p){if(p.received()&&finitePing(p))return QCoreApplication::translate("NetworkDiagnostics","%1 ms").arg(number(p.average_ms()));
    if(p.sent())return QCoreApplication::translate("NetworkDiagnostics","No reply");return p.status()==Ping::UNAVAILABLE?QCoreApplication::translate("NetworkDiagnostics","Unavailable"):QCoreApplication::translate("NetworkDiagnostics","Not tested");}
QString networkLossText(const Ping& p){if(!p.sent())return QCoreApplication::translate("NetworkDiagnostics","Not tested");return number(100.*(p.sent()-std::min(p.received(),p.sent()))/p.sent())+QLatin1Char('%');}
QString networkLinkText(const Adapter* a){if(!a)return QCoreApplication::translate("NetworkDiagnostics","Unknown");const auto kind=a->kind()==Adapter::ETHERNET?QCoreApplication::translate("NetworkDiagnostics","Ethernet"):a->kind()==Adapter::WIFI?QCoreApplication::translate("NetworkDiagnostics","Wi-Fi"):QCoreApplication::translate("NetworkDiagnostics","Adapter");
    const auto rx=a->receive_link_bps(),tx=a->transmit_link_bps();
    return kind+QStringLiteral(" \u00b7 ")+(rx&&tx&&rx!=tx?QCoreApplication::translate("NetworkDiagnostics","%1 / %2").arg(bpsText(rx),bpsText(tx)):bpsText(rx?rx:tx));}
NetworkDiagnosticRow networkDiagnosticRow(const NetworkDiagnosticEntry& e){const auto& r=visibleReport(e.report);const auto* a=networkDiagnosticAdapter(r);
    QString state=!e.progress.isEmpty()?e.progress:!e.error.isEmpty()?e.error:networkDiagnosticStatus(r.status());
    if(!r.test_started_at()&&r.collected_at()>0&&e.error.isEmpty()&&e.progress.isEmpty()&&r.status()==Report::SUCCESS)state=QCoreApplication::translate("NetworkDiagnostics","Parameters read");
    if(r.test_started_at()>0)state+=QStringLiteral(" \u00b7 ")+timestamp(r.test_started_at());
    NetworkDiagnosticRow out;out.cells=QStringList{e.target.name,e.target.host_id?QString::number(e.target.host_id):e.target.address,
        e.target.online_state>0?QCoreApplication::translate("NetworkDiagnostics","Online"):e.target.online_state==0?QCoreApplication::translate("NetworkDiagnostics","Offline"):QCoreApplication::translate("NetworkDiagnostics","Unknown"),
        addresses(a).join(QStringLiteral(", ")),networkLinkText(a),networkPingText(r.server_ping()),networkLossText(r.server_ping()),
        networkTransferText(r.download()),networkTransferText(r.upload()),
        (r.internet_is_local()?QCoreApplication::translate("NetworkDiagnostics","Local: "):QString())+networkTransferText(r.internet_download()),state};
    out.sort_values.resize(NdColumnCount);if(e.target.host_id)out.sort_values[NdId]=QVariant::fromValue<qulonglong>(e.target.host_id);
    out.sort_values[NdOnline]=e.target.online_state;
    if(a&&(a->receive_link_bps()||a->transmit_link_bps()))out.sort_values[NdLink]=QVariant::fromValue<qulonglong>(a->receive_link_bps()?a->receive_link_bps():a->transmit_link_bps());
    if(r.server_ping().received())out.sort_values[NdPing]=r.server_ping().average_ms();
    if(r.server_ping().sent())out.sort_values[NdLoss]=100.*(r.server_ping().sent()-std::min(r.server_ping().received(),r.server_ping().sent()))/r.server_ping().sent();
    for(const auto pair:{std::make_pair(NdReceive,&r.download()),std::make_pair(NdSend,&r.upload()),std::make_pair(NdInternet,&r.internet_download())}){
        const auto rate=networkTransferMbps(*pair.second);if(rate)out.sort_values[pair.first]=*rate;}
    if(r.test_started_at())out.sort_values[NdState]=QVariant::fromValue<qlonglong>(r.test_started_at());return out;
}
Report networkDiagnosticSnapshotMerge(const Report& previous,const Report& snapshot){
    if(snapshot.status()==Report::ACCESS_DENIED){Report denied;denied.set_status(Report::ACCESS_DENIED);denied.set_collected_at(snapshot.collected_at());return denied;}
    if(!previous.test_started_at()||snapshot.test_started_at()||
       (snapshot.status()!=Report::SUCCESS&&snapshot.status()!=Report::PARTIAL))return snapshot;
    Report merged=previous;merged.set_collected_at(snapshot.collected_at());merged.set_computer_name(snapshot.computer_name());
    *merged.mutable_adapters()=snapshot.adapters();*merged.mutable_candidates()=snapshot.candidates();return merged;
}
bool networkDiagnosticReportValid(const Report& r){
    if(r.ByteSizeLong()>256*1024||r.adapters_size()>64||r.candidates_size()>64||r.notes_size()>32||r.computer_name().size()>1024||r.internet_url().size()>4096)return false;
    if(!Report::Status_IsValid(r.status())||r.collected_at()<0||r.test_started_at()<0)return false;
    auto validTarget=[](const auto& t){return t.server().size()<=255&&t.server_ip().size()<=64&&t.share().size()<=1024&&t.windows_user().size()<=512;};
    if(!validTarget(r.target()))return false;for(const auto& t:r.candidates())if(!validTarget(t))return false;
    for(const auto& n:r.notes())if(n.size()>4096)return false;
    for(const auto& a:r.adapters()){if(a.name().size()>1024||a.addresses_size()>32||a.gateways_size()>16||!Adapter::Kind_IsValid(a.kind())||a.signal_percent()>100)return false;
        for(const auto& ip:a.addresses())if(ip.address().size()>64||ip.prefix_length()>128)return false;
        for(const auto& ip:a.gateways())if(ip.size()>64)return false;}
    for(const auto* p:{&r.server_ping(),&r.gateway_ping()})if(!Ping::Status_IsValid(p->status())||p->target().size()>255||p->sent()>100||p->received()>p->sent()||!finitePing(*p))return false;
    for(const auto* t:{&r.upload(),&r.download(),&r.internet_download()}){if(!Transfer::Status_IsValid(t->status())||t->detail().size()>4096||t->samples_size()>512||t->bytes()>512ULL*1024*1024||t->elapsed_ms()>120000)return false;
        quint64 last=0;for(const auto& s:t->samples()){if(s.elapsed_ms()<last||s.elapsed_ms()>120000||s.duration_ms()>30000||s.bytes()>512ULL*1024*1024)return false;last=s.elapsed_ms();}}
    return true;
}
NetworkDiagnosticMap networkDiagnosticMap(const QVector<NetworkDiagnosticEntry>& entries){NetworkDiagnosticMap map;
    QMap<QString,QVector<const NetworkDiagnosticEntry*>> groups;
    QMap<QString,QString> group_names;
    for(const auto& e:entries){const auto* a=networkDiagnosticAdapter(e.report);QString group;
        if(a)for(const auto& ip:a->addresses()){group=networkDiagnosticSubnet(str(ip.address()),int(ip.prefix_length()));if(!group.isEmpty())break;}
        if(group.isEmpty())group=QCoreApplication::translate("NetworkDiagnostics","Subnet unknown");
        QString scope=e.target.group;
        if(e.target.config.router_config){const auto& router=*e.target.config.router_config;
            scope+=QChar(0x1f)+QString::fromStdU16String(router.address)+QLatin1Char(':')+QString::number(router.port);}
        const QString key=scope+QChar(0x1f)+group;
        group_names[key]=e.target.group.isEmpty()?group:QString(e.target.group+QStringLiteral(" \u00b7 ")+group);
        groups[key].push_back(&e);}
    double y=12;
    for(auto g=groups.cbegin();g!=groups.cend();++g){const double top=y;const double height=std::max(160.,g.value().size()*90.+60.);
        map.groups.push_back({group_names[g.key()],QRectF(8,top,1110,height)});QMap<QString,int> servers,gateways;
        for(int i=0;i<g.value().size();++i){const auto& e=*g.value()[i];const auto& r=visibleReport(e.report);const auto* a=networkDiagnosticAdapter(r);
            const QString computer=QStringLiteral("pc:")+e.target.key;
            map.nodes.push_back({computer,e.target.key,e.target.name,addresses(a).join(QStringLiteral(", "))+QStringLiteral(" \u00b7 ")+networkLinkText(a),NetworkMapNode::Computer,e.target.online_state,QRectF(25,top+40+i*90,300,58)});
            const QString server=str(r.target().server_ip());
            if(!server.isEmpty()&&!str(r.target().share()).isEmpty()){
                const QString id=g.key()+QStringLiteral(":server:")+server;
                if(!servers.contains(id)){const int index=servers.size();servers[id]=map.nodes.size();map.nodes.push_back({id,QString(),QCoreApplication::translate("NetworkDiagnostics","File server: %1").arg(str(r.target().server())),server,NetworkMapNode::Server,-1,QRectF(430,top+40+index*70,290,58)});}
                const auto& p=r.server_ping();const int health=p.sent()?(p.received()==p.sent()?1:p.received()?0:2):-1;
                map.edges.push_back({computer,id,networkPingText(p)+QStringLiteral(" \u00b7 ")+networkTransferText(r.download()),health});}
            if(a)for(const auto& gateway:a->gateways()){
                const QString ip=str(gateway);if(ip.isEmpty())continue;const QString id=g.key()+QStringLiteral(":gw:")+ip;
                if(!gateways.contains(id)){const int index=gateways.size();gateways[id]=map.nodes.size();map.nodes.push_back({id,QString(),QCoreApplication::translate("NetworkDiagnostics","Gateway"),ip,NetworkMapNode::Gateway,-1,QRectF(795,top+40+index*70,290,58)});}
                const auto& p=r.gateway_ping();const bool measured=str(p.target())==ip&&p.sent();
                map.edges.push_back({computer,id,measured?networkPingText(p):QCoreApplication::translate("NetworkDiagnostics","Configured gateway"),measured?(p.received()==p.sent()?1:p.received()?0:2):-1});
                break;}
        }y+=height+20;
    }map.size=QSizeF(1130,std::max(160.,y));return map;
}
QString networkDiagnosticMapSvg(const NetworkDiagnosticMap& map){QString svg=QStringLiteral("<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 %1 %2\" role=\"img\"><title>%3</title>").arg(map.size.width()).arg(map.size.height()).arg(QCoreApplication::translate("NetworkDiagnostics","Logical network map").toHtmlEscaped());
    const QString textStyle=QStringLiteral("font-family='Segoe UI,Arial,sans-serif' font-size='14'");
    for(const auto& g:map.groups){svg+=QStringLiteral("<rect x='%1' y='%2' width='%3' height='%4' rx='5' fill='#f4f7fa' stroke='#ccd5df'/><text x='%5' y='%6' %7 font-weight='bold'>%8</text>")
        .arg(g.rect.x()).arg(g.rect.y()).arg(g.rect.width()).arg(g.rect.height()).arg(g.rect.x()+14).arg(g.rect.y()+23).arg(textStyle,g.name.toHtmlEscaped());}
    QMap<QString,QRectF> rects;for(const auto& n:map.nodes)rects[n.id]=n.rect;
    for(const auto& e:map.edges){if(!rects.contains(e.from)||!rects.contains(e.to))continue;const auto a=rects[e.from],b=rects[e.to];
        const auto color=e.health==1?QStringLiteral("#29805a"):e.health==2?QStringLiteral("#b74343"):e.health==0?QStringLiteral("#b17c25"):QStringLiteral("#9ba7b4");
        svg+=QStringLiteral("<path d='M %1 %2 L %3 %4' fill='none' stroke='%5' stroke-width='1.5'><title>%6</title></path>")
            .arg(a.right()).arg(a.center().y()).arg(b.left()).arg(b.center().y()).arg(color,e.label.toHtmlEscaped());}
    for(const auto& n:map.nodes){svg+=QStringLiteral("<g><rect x='%1' y='%2' width='%3' height='%4' rx='4' fill='white' stroke='#7c91a5'/><text x='%5' y='%6' %7 font-weight='bold'>%8</text><text x='%5' y='%9' %7>%10</text><title>%11</title></g>")
        .arg(n.rect.x()).arg(n.rect.y()).arg(n.rect.width()).arg(n.rect.height()).arg(n.rect.x()+10).arg(n.rect.y()+23).arg(textStyle,n.title.left(35).toHtmlEscaped()).arg(n.rect.y()+44).arg(n.detail.left(38).toHtmlEscaped(),QString(n.title+QLatin1Char('\n')+n.detail).toHtmlEscaped());}
    return svg+QStringLiteral("</svg>");}
QByteArray networkDiagnosticCsv(const QVector<NetworkDiagnosticEntry>& entries){QByteArray csv("\xef\xbb\xbf");csv+=inventoryCsvRow(csvFields(exportHeaders()));for(const auto& e:entries)csv+=inventoryCsvRow(csvFields(exportCells(e)));return csv;}
QString networkDiagnosticHtml(const QVector<NetworkDiagnosticEntry>& entries){QString html=QStringLiteral("<!doctype html><html><head><meta charset='utf-8'><title>%1</title><style>body{font:15px 'Segoe UI',Arial,sans-serif;color:#243746;margin:24px}h1{font-size:24px}table{border-collapse:collapse;white-space:nowrap}th,td{padding:9px 12px;border:1px solid #d6dee6;text-align:left}th{background:#edf3f8}tr:nth-child(even){background:#f8fafc}.table{overflow-x:auto}svg{width:100%;height:auto;max-height:none}.note{color:#607080}</style></head><body><h1>%1</h1><p class='note'>%2</p><div class='table'><table><thead><tr>")
    .arg(QCoreApplication::translate("NetworkDiagnostics","Network diagnostics").toHtmlEscaped(),QCoreApplication::translate("NetworkDiagnostics","Measured paths and times are shown for each computer. The map shows known subnets and logical connections.").toHtmlEscaped());
    for(const auto& h:exportHeaders())html+=QStringLiteral("<th>%1</th>").arg(h.toHtmlEscaped());html+=QStringLiteral("</tr></thead><tbody>");
    for(const auto& e:entries){html+=QStringLiteral("<tr>");for(const auto& c:exportCells(e))html+=QStringLiteral("<td>%1</td>").arg(c.toHtmlEscaped());html+=QStringLiteral("</tr>");}
    html+=QStringLiteral("</tbody></table></div><h2>%1</h2>").arg(QCoreApplication::translate("NetworkDiagnostics","Logical network map").toHtmlEscaped());
    html+=networkDiagnosticMapSvg(networkDiagnosticMap(entries));return html+QStringLiteral("</body></html>");}
}
