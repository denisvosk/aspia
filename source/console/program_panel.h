// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CONSOLE_PROGRAM_PANEL_H
#define CONSOLE_PROGRAM_PANEL_H
#include "console/monitoring_controller.h"
#include "console/network_intervals.h"
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDateTime>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMap>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSet>
#include <QTimer>
#include <QToolTip>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <limits>

#include "console/program_catalog.h"

namespace console::programs {
class Panel final : public QWidget {
    MonitoringController* controller_;
    QComboBox* filter_;
    QLineEdit* search_;
    QTreeWidget* list_;
    QLabel* status_;
    QPushButton* apply_;
    QTimer refresh_;
    QStringList chosen_;
    QSet<QString> expanded_;
    Builds builds_;
    bool filling_=false,dirty_=false;
    int mode_=0;
    struct Scope {QString key,name;};
    QVector<Scope> scope_;
    QString summary_;
    int hashes()const{
        return int(std::count_if(chosen_.cbegin(),chosen_.cend(),[](const QString& s){return s.size()==64;}));
    }
    void state(){
        status_->setText(summary_+tx("   Selected: %1").arg(chosen_.size()));
        apply_->setEnabled(dirty_);
    }
    void children(QTreeWidgetItem* parent) {
        const auto id=parent->data(0,Qt::UserRole).toString();
        const auto it=builds_.constFind(id);
        if(it==builds_.cend() || parent->childCount())return;
        for(const auto& p:it->instances){
            auto* child=new QTreeWidgetItem(parent,QStringList{p.machine,QString::number(p.pid),
                monitoringBytes(p.received),monitoringBytes(p.sent),p.path});
            child->setData(0,Qt::UserRole+1,id);
        }
    }
    void configure(QTreeWidgetItem* item,const QString& rule){
        item->setData(0,Qt::UserRole,rule);
        if(rule.size()==64 || rule.startsWith(QLatin1Char('F')))
            item->setCheckState(0,chosen_.contains(rule)?Qt::Checked:Qt::Unchecked);
        item->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
        if(expanded_.contains(rule)){children(item);item->setExpanded(true);}
    }
    void render(){
        filling_=true;list_->setUpdatesEnabled(false);
        const int scroll=list_->verticalScrollBar()->value();
        const auto key=list_->currentItem()?list_->currentItem()->data(0,Qt::UserRole).toString():QString();
        list_->clear();
        const auto term=search_->text().trimmed();
        const auto matches=[&](const QString& s){return s.contains(term,Qt::CaseInsensitive);};
        QMap<unsigned,QTreeWidgetItem*> parents;
        QMap<unsigned,QSet<QString>> hosts;
        QMap<unsigned,quint64> rx,up;
        for(auto it=builds_.cbegin();it!=builds_.cend();++it){
            const auto& b=it.value();const auto& id=it.key();
            const unsigned f=b.conflict?0:b.tool;
            if(mode_==0 && !f && b.kind && !b.conflict)continue;
            if(mode_==1 && !f)continue;
            if(mode_==2 && (!b.kind || f))continue;
            if(mode_==3 && !chosen_.contains(id) && !chosen_.contains(familyKey(f)))continue;
            if(!matches(id) && !matches(family(f)) &&
               std::none_of(b.instances.cbegin(),b.instances.cend(),[&](const Instance& p){
                   return matches(p.path)||matches(p.machine)||matches(p.version)||matches(QString::number(p.pid));
               }))continue;
            if(f && !parents.contains(f)){
                auto* root=new QTreeWidgetItem(list_,QStringList{family(f)});
                parents.insert(f,root);configure(root,familyKey(f));
            }
            if(f){
                hosts[f].unite(b.hosts);rx[f]=sum(rx[f],b.received);up[f]=sum(up[f],b.sent);
            }
            QString caption=b.aliases.join(QStringLiteral(", "));
            if(b.conflict)caption.prepend(tx("Conflicting names: "));
            auto* item=f?new QTreeWidgetItem(parents[f]):new QTreeWidgetItem(list_);
            item->setText(0,caption);
            item->setText(1,QString::number(b.hosts.size()));
            item->setText(2,monitoringBytes(b.received));item->setText(3,monitoringBytes(b.sent));
            item->setText(4,b.instances.first().version+QStringLiteral("   ")+shortId(id));
            configure(item,id);
            if(id==key)list_->setCurrentItem(item);
            if(!term.isEmpty() && f)parents[f]->setExpanded(true);
        }

        for(auto it=parents.cbegin();it!=parents.cend();++it){
            const auto f=it.key();
            auto* item=it.value();
            item->setText(1,QString::number(hosts[f].size()));
            item->setText(2,monitoringBytes(rx[f]));item->setText(3,monitoringBytes(up[f]));
            item->setText(4,tx("All versions"));
        }
        // Keep rules removable even after a file disappears or the group changes.
        if(mode_==3)for(const auto& id:chosen_){
            if(builds_.contains(id))continue;
            bool isFamily=id.size()==2 && id.startsWith(QLatin1Char('F'));
            unsigned f=isFamily?id.mid(1).toUInt():0;
            if(f && parents.contains(f))continue;
            if(!matches(id) && !matches(family(f)))continue;
            auto* item=new QTreeWidgetItem(list_,QStringList{f?family(f):shortId(id),QStringLiteral("0")});
            item->setData(0,Qt::UserRole,id);item->setCheckState(0,Qt::Checked);
        }
        list_->setUpdatesEnabled(true);list_->verticalScrollBar()->setValue(scroll);
        filling_=false;state();
    }
public:
    Panel(MonitoringController* controller,QWidget* parent)
        : QWidget(parent),controller_(controller),chosen_(controller->watch()){
        auto* box=new QVBoxLayout(this);box->setContentsMargins(4,1,4,1);box->setSpacing(2);
        auto* row=new QHBoxLayout;box->addLayout(row);
        filter_=new QComboBox(this);
        filter_->addItems({tx("Applications"),tx("Remote tools"),tx("Windows / background"),tx("Selected"),tx("All")});
        row->addWidget(filter_);
        search_=new QLineEdit(this);
        search_->setPlaceholderText(tx("Computer, EXE, path, PID or SHA-256"));
        search_->setClearButtonEnabled(true);row->addWidget(search_,1);
        auto* copy=new QPushButton(tx("Copy SHA-256"),this);row->addWidget(copy);
        auto* reload=new QPushButton(tx("Refresh"),this);row->addWidget(reload);
        apply_=new QPushButton(tx("Apply to all"),this);row->addWidget(apply_);
        apply_->setToolTip(tx("One selection for all polled Hosts with the catalog enabled. A family includes future versions; SHA-256 selects one build. Up to 48 hashes. Renewed at polls for 24 hours or until Host restarts."));
        list_=new QTreeWidget(this);
        list_->setColumnCount(5);
        list_->setHeaderLabels({tx("Application / computer"),tx("PCs / PID"),tx("Received"),tx("Sent"),tx("Version / SHA-256 / executable path")});
        list_->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
        list_->setUniformRowHeights(true);list_->setAlternatingRowColors(true);list_->setTextElideMode(Qt::ElideMiddle);
        list_->setColumnWidth(0,265);list_->setColumnWidth(1,90);list_->setColumnWidth(2,110);list_->setColumnWidth(3,110);
        list_->header()->setMinimumSectionSize(70);
        list_->header()->setStretchLastSection(false);list_->setColumnWidth(4,620);
        list_->setMinimumHeight(fontMetrics().height()*5);box->addWidget(list_,1);
        status_=new QLabel(this);status_->setTextFormat(Qt::PlainText);box->addWidget(status_);
        status_->setToolTip(tx("Retained process totals since collection started, independent of the visible time range. Names are hints, not verified signatures. Enable Network applications in Host settings, Diagnostics."));
        connect(copy,&QPushButton::clicked,this,[this]{
            auto* item=list_->currentItem();if(!item)return;
            auto id=item->data(0,Qt::UserRole).toString();
            if(id.isEmpty())id=item->data(0,Qt::UserRole+1).toString();
            if(id.size()==64)QApplication::clipboard()->setText(id);
            else status_->setText(tx("Select a build with a SHA-256 hash."));
        });
        connect(reload,&QPushButton::clicked,this,[this]{controller_->refresh(true);});
        connect(apply_,&QPushButton::clicked,this,[this]{
            controller_->setWatch(chosen_);dirty_=false;state();
        });
        connect(filter_,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[this](int n){mode_=n;render();});
        connect(search_,&QLineEdit::textChanged,this,[this]{render();});
        connect(list_,&QTreeWidget::itemExpanded,this,[this](QTreeWidgetItem* item){
            const auto key=item->data(0,Qt::UserRole).toString();
            if(!filling_)expanded_.insert(key);
            children(item);
        });
        connect(list_,&QTreeWidget::itemCollapsed,this,[this](QTreeWidgetItem* item){
            if(!filling_)expanded_.remove(item->data(0,Qt::UserRole).toString());
        });
        connect(list_,&QTreeWidget::itemChanged,this,[this](QTreeWidgetItem* item,int col){
            if(filling_ || col!=0)return;
            const auto id=item->data(0,Qt::UserRole).toString();
            if(id.isEmpty())return;
            const bool checked=item->checkState(0)==Qt::Checked;
            if(checked && !chosen_.contains(id)){
                if(id.size()==64 && hashes()>=48){
                    filling_=true;item->setCheckState(0,Qt::Unchecked);filling_=false;
                    status_->setText(tx("Limit: 48 individual builds."));return;
                }
                chosen_.append(id);
            }else if(!checked)chosen_.removeAll(id);
            dirty_=true;state();
        });
        refresh_.setSingleShot(true);
        connect(&refresh_,&QTimer::timeout,this,[this]{if(isVisible())reloadList();});
        connect(controller_,&MonitoringController::resultChanged,this,[this](const QString& key){
            if(!isVisible())return;
            if(!controller_->catalog(key) && controller_->liveAgeSeconds(key)<0 && !builds_.isEmpty()){
                reloadList();return;
            }
            if(!refresh_.isActive())refresh_.start(1500);
        });
        state();
    }
    void setScope(const QVector<InventoryTarget>& targets){
        scope_.clear();builds_.clear();expanded_.clear();list_->clear();
        QSet<QString> keys;
        for(const auto& t:targets)if(!keys.contains(t.key)){
            scope_.push_back({t.key,t.name});keys.insert(t.key);
        }
        if(isVisible())reloadList();
    }
    void reloadList(){
        builds_.clear();int enabled=0,off=0,partial=0,pending=0,applied=0;
        for(const auto& t:scope_){
            auto* catalog=controller_->catalog(t.key);
            if(!catalog)continue;
            if(!catalog->enabled()){++off;continue;}
            ++enabled;partial+=int(catalog->partial()||catalog->unresolved()!=0);
            pending+=int((std::min)(catalog->pending(),384u));
            applied+=int(catalog->watch_applied());
            merge(builds_,t.key,t.name,*catalog);
        }
        summary_=tx("Catalog: %1/%2 PCs   Off: %3   Partial: %4   Pending: %5   Applied: %6")
            .arg(enabled).arg(scope_.size()).arg(off).arg(partial).arg(pending).arg(applied);
        render();
    }
    QString label(const QString& key)const{
        auto it=builds_.constFind(key);
        return it==builds_.cend()?QString():it->aliases.value(0);
    }
};

class Tracks final : public QWidget {
    struct Interval {qint64 left,right;};
    struct Lane {
        QString label;
        QColor color;
        QVector<Interval> spans;
        quint64 received=0,sent=0;
    };
    QVector<Lane> lanes_;
    qint64 from_=0,to_=0;
    int left_=0,step_=26;
    bool partial_=false;
    int x(qint64 t)const {
        return left_+int((t-from_)*double(width()-left_)/double(to_-from_));
    }
public:
    explicit Tracks(int left,QWidget* parent):QWidget(parent),left_(left){
        setMouseTracking(true);
        step_=std::max(26,fontMetrics().height()+8);
    }
    void setData(const QVector<MonitoringPoint>& points,qint64 start,qint64 end,const Panel& panel){
        from_=start*1000;to_=end*1000;
        partial_=false;lanes_.clear();
        QMap<QString,int> index;
        visitNetworkIntervals(points,double(start),double(end),[&](double a,double b,int i){
            if(i<0)return;
            const auto& p=points[i];partial_|=p.programs_partial;
            for(const auto& t:p.programs){
                const auto id=QString::fromLatin1(t.digest.toHex());
                const QString key=familyKey(t.family)+id;
                int j=index.value(key,-1);
                if(j<0){
                    if(lanes_.size()>=96){partial_=true;continue;}
                    j=lanes_.size();index.insert(key,j);
                    Lane lane;
                    lane.label=t.family?family(t.family):panel.label(id);
                    if(!id.isEmpty())lane.label+=QStringLiteral("  ")+shortId(id);
                    lane.color=QColor::fromHsv(int((t.family?t.family*47u:qHash(key))%360u),168,175);
                    lanes_.append(lane);
                }
                auto& lane=lanes_[j];
                auto part=[&](quint64 bytes){
                    return networkQuota(bytes,networkOffsetMs(b,p),p.duration_ms)-
                           networkQuota(bytes,networkOffsetMs(a,p),p.duration_ms);
                };
                lane.received=sum(lane.received,part(t.rx));lane.sent=sum(lane.sent,part(t.tx));
                const auto origin=p.utc*1000-p.duration_ms;
                for(int slot=0;slot<12;++slot)if(t.activity&(1u<<slot)){
                    const auto lo=std::max<qint64>(qRound64(a*1000),origin+slot*5000);
                    const auto hi=std::min<qint64>(qRound64(b*1000),slot==11?p.utc*1000:origin+(slot+1)*5000);
                    if(hi<=lo)continue;
                    if(!lane.spans.isEmpty() && lo<=lane.spans.back().right)
                        lane.spans.back().right=std::max(lane.spans.back().right,hi);
                    else lane.spans.push_back({lo,hi});
                }
            }
        });
        setMinimumHeight((1+lanes_.size())*step_);
        update();
    }
protected:
    void paintEvent(QPaintEvent*)override {
        QPainter p(this);p.fillRect(rect(),QColor(249,250,252));p.setPen(QColor(64,79,93));
        QString caption=lanes_.isEmpty()?tx("No application traffic recorded in this range."):
            tx("Application traffic, 5 s bins. Not proof of a remote session. Partial minutes are estimates.");
        if(partial_)caption+=tx("   Partial data");
        p.drawText(QRect(6,0,width()-12,step_),Qt::AlignVCenter,caption);
        if(to_<=from_)return;
        for(int i=0;i<lanes_.size();++i){
            const auto& lane=lanes_.at(i);
            const int y=(i+1)*step_;
            if(y+step_<visibleRegion().boundingRect().top() || y>visibleRegion().boundingRect().bottom())continue;
            p.fillRect(0,y,width(),step_-1,i%2?QColor(244,247,250):QColor(255,255,255));
            p.fillRect(6,y+6,4,step_-12,lane.color);
            p.setPen(QColor(41,58,74));
            p.drawText(QRect(16,y,left_-232,step_),Qt::AlignVCenter,
                       fontMetrics().elidedText(lane.label,Qt::ElideMiddle,left_-234));
            p.drawText(QRect(left_-220,y,214,step_),Qt::AlignVCenter|Qt::AlignRight,
                       QStringLiteral("\u2193 %1   \u2191 %2").arg(monitoringBytes(lane.received),monitoringBytes(lane.sent)));
            if(width()<=left_)continue;
            for(const auto& span:lane.spans){
                const int a=x(span.left);
                p.fillRect(a,y+5,std::max(1,x(span.right)-a),step_-10,lane.color);
            }
        }
    }
    void mouseMoveEvent(QMouseEvent* e)override {
        const int row=e->pos().y()/step_-1;
        if(row>=0 && row<lanes_.size() && width()>left_ && to_>from_){
            const auto& spans=lanes_[row].spans;
            const int px=e->pos().x();
            auto it=std::lower_bound(spans.cbegin(),spans.cend(),px,[this](const Interval& s,int pos){
                return x(s.right)<pos;
            });
            if(it!=spans.cend() && x(it->left)<=px){
                auto stamp=[](qint64 t){return QDateTime::fromMSecsSinceEpoch(t).toString(QStringLiteral("dd.MM hh:mm:ss"));};
                QToolTip::showText(e->globalPos(),QStringLiteral("%1   \u2014   %2").arg(stamp(it->left),stamp(it->right)),this);
                return;
            }
        }
        QToolTip::hideText();
    }
};
}
#endif
