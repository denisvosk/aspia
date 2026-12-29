// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CONSOLE_PROGRAM_PANEL_H
#define CONSOLE_PROGRAM_PANEL_H
#include "console/monitoring_controller.h"
#include "console/network_intervals.h"
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDateTime>
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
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
inline QColor toolColor(unsigned id) {
    // Keep family colours stable across PCs, builds, zoom levels and detail views.
    static const QRgb colors[]={0xD33B33,0x2176C1,0x7751B8,0x00857D,0xC47700,0xBC367E};
    return QColor::fromRgb(colors[(id-1)%6]);
}
class Panel final : public QWidget {
    MonitoringController* controller_;
    QComboBox* filter_;
    QLineEdit* search_;
    QTreeWidget* list_;
    QPushButton* status_;
    QPushButton* apply_;
    QTimer refresh_;
    QStringList chosen_;
    QSet<QString> expanded_;
    Builds builds_;
    bool filling_=false,dirty_=false;
    int mode_=0;
    QMap<QString,QString> names_;
    QMap<QString,QString> parents_;
    QString detail_;
    QString lane_host_;
    QString summary_;
    QString current_host_;
    QMap<QString, QString> confirmations_;
    QSet<QString> visible_keys_;
    int saved_=0,total_=0;
    void updateTip(){
        const QString counts=QCoreApplication::translate("ProgramPanel","Saved: %1/%2   Pending: %3")
            .arg(saved_).arg(total_).arg(controller_->programsPending());
        QString html=QStringLiteral("<table cellspacing='0' cellpadding='3' bgcolor='#f7f9fc'><tr><td colspan='4'><b><font color='#20354b'>")+
            QCoreApplication::translate("ProgramPanel","Address book").toHtmlEscaped()+QStringLiteral(" · ")+
            counts.toHtmlEscaped()+QStringLiteral("</font></b></td></tr>");
        QStringList cells;
        int matches=0;
        const int cap=16;
        auto hosts=controller_->programHosts();
        const auto selected=std::find_if(hosts.begin(),hosts.end(),[this](const auto& t){return t.key==current_host_;});
        if(selected!=hosts.end())std::rotate(hosts.begin(),selected,selected+1);
        for(const auto& t:hosts){
            if(!visible_keys_.contains(t.key))continue;
            if(++matches>cap)continue;
            const auto* cat=controller_->catalog(t.key);
            const auto color=t.applied?QStringLiteral("#126244"):
                (t.denied || (cat && !cat->enabled()))?QStringLiteral("#ad2432"):
                t.stale?QStringLiteral("#596575"):QStringLiteral("#915400");
            auto name=fontMetrics().elidedText(safe(t.name),Qt::ElideMiddle,180).toHtmlEscaped();
            if(t.key==current_host_)name=QStringLiteral("<b>")+name+QStringLiteral("</b>");
            cells.append(QStringLiteral("<td><font color='#20354b'>")+name+
                QStringLiteral("</font></td><td><font color='")+color+QStringLiteral("'>● ")+
                fontMetrics().elidedText(delivery(t),Qt::ElideRight,235).toHtmlEscaped()+QStringLiteral("</font></td>"));
        }
        const int rows=cells.size()>8?(cells.size()+1)/2:cells.size();
        for(int i=0;i<rows;++i)
            html+=QStringLiteral("<tr>")+cells.at(i)+cells.value(i+rows)+QStringLiteral("</tr>");
        html+=QStringLiteral("<tr><td colspan='4'><font color='#245c92'>")+
            QCoreApplication::translate("ProgramPanel","Group").toHtmlEscaped()+QStringLiteral(": %1/%2 · ").arg(cells.size()).arg(matches)+
            QCoreApplication::translate("ProgramPanel","Confirmations").toHtmlEscaped()+QStringLiteral("…</font></td></tr></table>");
        status_->setToolTip(html);
    }
    QString delivery(const MonitoringController::ProgramHost& t) const {
        const auto* catalog=controller_->catalog(t.key);
        if(t.denied)return QCoreApplication::translate("UsagePanel","Access denied");
        if(t.stale)return QCoreApplication::translate("ProgramPanel","No recent reply");
        if(!catalog || !catalog->supports_name_keys())
            return QCoreApplication::translate("ProgramPanel","No confirmation or older Host");
        if(!catalog->enabled())return QCoreApplication::translate("ProgramPanel","Off on Host");
        if(!controller_->hasWatch())return QCoreApplication::translate("ProgramPanel","No list sent");
        if(t.applied)return QCoreApplication::translate("ProgramPanel","Saved on Host");
        return QCoreApplication::translate("ProgramPanel","Not confirmed");
    }
    void showDelivery() {
        auto* dialog=new QDialog(this);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->resize(990,490);
        dialog->setWindowTitle(QCoreApplication::translate("ProgramPanel","Confirmations"));
        auto* layout=new QVBoxLayout(dialog);
        auto* info=new QLabel(dialog);
        info->setWordWrap(true);
        info->setTextFormat(Qt::PlainText);
        layout->addWidget(info);
        auto* controls=new QHBoxLayout;
        auto* mode=new QComboBox(dialog);
        mode->addItem(QCoreApplication::translate("ProgramPanel","Confirmations"));
        mode->addItem(QCoreApplication::translate("ProgramPanel","Remote tools"));
        for(unsigned id=1;id<=6;++id)mode->addItem(family(id));
        controls->addWidget(mode);
        auto* search=new QLineEdit(dialog);
        search->setClearButtonEnabled(true);
        search->setPlaceholderText(QCoreApplication::translate("ProgramPanel","Computer")+
            QStringLiteral(" / ")+QCoreApplication::translate("ProgramPanel","Group")+QStringLiteral(" / ID / IP"));
        controls->addWidget(search);
        auto* missing=new QCheckBox(QCoreApplication::translate("ProgramPanel","Unconfirmed only"),dialog);
        controls->addWidget(missing);layout->addLayout(controls);
        struct Row final : QTreeWidgetItem {
            using QTreeWidgetItem::QTreeWidgetItem;
            bool operator<(const QTreeWidgetItem& other)const override {
                const int col=treeWidget()->sortColumn();
                if(col==4 || col==5)return data(col,Qt::UserRole).toULongLong()<other.data(col,Qt::UserRole).toULongLong();
                return QTreeWidgetItem::operator<(other);
            }
        };
        auto* view=new QTreeWidget(dialog);
        view->setRootIsDecorated(false);
        view->setAlternatingRowColors(true);
        view->setHeaderLabels({QCoreApplication::translate("ProgramPanel","Computer"),
            QCoreApplication::translate("ProgramPanel","Group"),QStringLiteral("ID / IP"),
            QCoreApplication::translate("UsagePanel","Program"),
            QCoreApplication::translate("ProgramPanel","Received"),
            QCoreApplication::translate("ProgramPanel","Sent"),
            QCoreApplication::translate("ProgramPanel","Status")});
        view->setColumnWidth(0,190);view->setColumnWidth(1,145);view->setColumnWidth(2,105);
        view->setColumnWidth(3,110);view->setColumnWidth(4,86);view->setColumnWidth(5,86);
        view->setUniformRowHeights(true);
        view->setSortingEnabled(true);
        view->sortByColumn(0,Qt::AscendingOrder);
        layout->addWidget(view);
        auto* buttons=new QDialogButtonBox(QDialogButtonBox::Close,dialog);
        auto* retry=buttons->addButton(QCoreApplication::translate("ProgramPanel","Refresh"),QDialogButtonBox::ActionRole);
        connect(retry,&QPushButton::clicked,controller_,&MonitoringController::refreshCatalog);
        connect(buttons,&QDialogButtonBox::rejected,dialog,&QDialog::reject);
        layout->addWidget(buttons);
        auto fill=[this,info,missing,view,retry,mode,search]{
            const auto directory=controller_->programHosts();
            const int filter=mode->currentIndex();
            const auto term=search->text().trimmed();
            const int scroll=view->verticalScrollBar()->value();
            view->setUpdatesEnabled(false);
            view->setSortingEnabled(false);
            view->clear();
            for(int col=3;col<=5;++col)view->setColumnHidden(col,!filter);
            int saved=0;
            for(const auto& t:directory){
                if(t.applied)++saved;
                if(t.applied && missing->isChecked())continue;
                if(!term.isEmpty() && !t.name.contains(term,Qt::CaseInsensitive) &&
                   !t.group.contains(term,Qt::CaseInsensitive) && !t.address.contains(term,Qt::CaseInsensitive))continue;
                auto add=[&](unsigned id,ToolTotal total){
                    auto* item=new Row(view,QStringList{safe(t.name),safe(t.group),safe(t.address),
                        family(id),monitoringBytes(total.rx),monitoringBytes(total.tx),delivery(t)});
                    item->setData(4,Qt::UserRole,total.rx);
                    item->setData(5,Qt::UserRole,total.tx);
                    if(id)item->setForeground(3,QBrush(toolColor(id)));
                    if(t.key==current_host_)view->setCurrentItem(item);
                };
                if(!filter){add(0,{});continue;}
                const auto* snapshot=controller_->catalog(t.key);
                if(!snapshot || t.denied)continue;
                const auto totals=toolTotals(*snapshot);
                for(int j=0;j<6;++j)
                    if((filter==1 || filter==j+2) && (totals[j].rx || totals[j].tx))add(j+1,totals[j]);
            }
            view->setSortingEnabled(true);
            view->verticalScrollBar()->setValue(scroll);
            view->setUpdatesEnabled(true);
            const int pending=controller_->programsPending();
            retry->setEnabled(!pending);
            QString note=QCoreApplication::translate("ProgramPanel","Saved: %1/%2   Pending: %3").arg(saved).arg(directory.size()).arg(pending);
            if(dirty_)note+=QStringLiteral("   |   ")+QCoreApplication::translate("ProgramPanel","Unsaved changes");
            if(filter)note+=QLatin1Char('\n')+detail_;
            info->setText(note);
        };
        auto* timer=new QTimer(dialog);
        timer->setSingleShot(true);
        connect(timer,&QTimer::timeout,dialog,fill);
        connect(missing,&QCheckBox::toggled,dialog,fill);
        connect(mode,QOverload<int>::of(&QComboBox::currentIndexChanged),dialog,fill);
        connect(search,&QLineEdit::textChanged,dialog,fill);
        connect(controller_,&MonitoringController::catalogChanged,dialog,[timer]{if(!timer->isActive())timer->start(350);});
        fill();
        dialog->open();
    }
    int countLength(int size)const{
        return int(std::count_if(chosen_.cbegin(),chosen_.cend(),[size](const QString& s){return s.size()==size;}));
    }
    void state(){
        const QString current = dirty_ ? QCoreApplication::translate("ProgramPanel", "Unsaved changes")
                                       : confirmations_.value(current_host_);
        const QString scope = QCoreApplication::translate("ProgramPanel", "Address book");
        QString prefix;
        if (!current.isEmpty()) prefix = current + QStringLiteral("   |   ");
        status_->setText(prefix + scope + QStringLiteral("   |   ") + summary_ +
                         QCoreApplication::translate("ProgramPanel", "   Selected: %1").arg(chosen_.size()));
        apply_->setEnabled(dirty_ && !controller_->programHosts().isEmpty());
        updateTip();
    }
    void children(QTreeWidgetItem* parent) {
        const auto id=parent->data(0,Qt::UserRole).toString();
        const auto it=builds_.constFind(id);
        if(it==builds_.cend() || parent->childCount())return;
        for(const auto& p:it->instances){
            if(!p.pid){
                new QTreeWidgetItem(parent,QStringList{p.machine,QCoreApplication::translate("ProgramPanel", "Earlier")});
                continue;
            }
            auto* child=new QTreeWidgetItem(parent,QStringList{p.machine,QString::number(p.pid),
                monitoringBytes(p.received),monitoringBytes(p.sent),p.path});
            child->setData(0,Qt::UserRole+1,id);
        }
    }
    void configure(QTreeWidgetItem* item,const QString& rule){
        item->setData(0,Qt::UserRole,rule);
        if(rule.size()==64){
            const bool inherited=chosen_.contains(parents_.value(rule));
            item->setCheckState(0,(inherited || chosen_.contains(rule))?Qt::Checked:Qt::Unchecked);
            if(inherited)item->setFlags(item->flags() & ~Qt::ItemIsUserCheckable);
        }
        item->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
        if(expanded_.contains(rule)){children(item);item->setExpanded(true);}
    }
    void render(){
        filling_=true;list_->setUpdatesEnabled(false);
        const int scroll=list_->verticalScrollBar()->value();
        const auto key=list_->currentItem()?list_->currentItem()->data(0,Qt::UserRole).toString():QString();
        list_->clear();parents_.clear();
        for(auto it=names_.begin();it!=names_.end();){
            if(!chosen_.contains(it.key()))it=names_.erase(it);else ++it;
        }
        const auto term=search_->text().trimmed();
        const auto matches=[&](const QString& s){return s.contains(term,Qt::CaseInsensitive);};
        QMap<QString,QTreeWidgetItem*> roots;
        QMap<QString,QSet<QString>> hosts;
        QMap<QString,quint64> rx,up;
        auto rootFor=[&](const Group& g){
            auto*& root=roots[g.key];
            if(!root){
                root=new QTreeWidgetItem(list_,QStringList{g.label});
                root->setData(0,Qt::UserRole,g.key);
                if(g.key==key)list_->setCurrentItem(root);
            }
            if(g.selectable){
                root->setCheckState(0,chosen_.contains(g.key)?Qt::Checked:Qt::Unchecked);
                root->setText(4,QCoreApplication::translate("ProgramPanel", "All versions"));
            }
            return root;
        };
        // A rule can be set before the tool is first seen on any machine.
        if(mode_!=2)for(unsigned f=1;f<=6;++f){
            const auto id=familyKey(f);
            if((mode_!=3 || chosen_.contains(id)) && matches(family(f)))
                rootFor(Group{id,family(f),true});
        }
        for(auto it=builds_.cbegin();it!=builds_.cend();++it){
            const auto& b=it.value();const auto& id=it.key();
            const auto g=group(b,id);
            if(id.size()==64)parents_[id]=g.key;
            if(g.selectable)names_[g.key]=g.label;
            const unsigned f=b.conflict?0:b.tool;
            if(mode_==0 && !f && b.kind && !b.conflict)continue;
            if(mode_==1 && !f)continue;
            if(mode_==2 && (!b.kind || f))continue;
            if(mode_==3 && !chosen_.contains(id) && !chosen_.contains(g.key))continue;
            if(!matches(id) && !matches(g.label) && !matches(b.original) &&
               std::none_of(b.instances.cbegin(),b.instances.cend(),[&](const Instance& p){
                   return matches(p.path)||matches(p.machine)||matches(p.version)||matches(QString::number(p.pid));
               }))continue;
            auto* root=rootFor(g);
            hosts[g.key].unite(b.hosts);
            rx[g.key]=sum(rx[g.key],b.received);up[g.key]=sum(up[g.key],b.sent);
            QString caption=b.aliases.join(QStringLiteral(", "));
            if(b.conflict)caption.prepend(QCoreApplication::translate("ProgramPanel", "Conflicting names: "));
            auto* item=new QTreeWidgetItem(root,QStringList{caption,QString::number(b.hosts.size()),
                monitoringBytes(b.received),monitoringBytes(b.sent),
                b.instances.first().version+QStringLiteral("   ")+shortId(id)});
            if(id.size()==64)item->setToolTip(4,id);
            configure(item,id);
            if(id==key)list_->setCurrentItem(item);
        }
        for(auto it=roots.cbegin();it!=roots.cend();++it){
            const auto& id=it.key();
            auto* item=it.value();
            item->setText(1,QString::number(hosts[id].size()));
            item->setText(2,monitoringBytes(rx[id]));item->setText(3,monitoringBytes(up[id]));
            if(!term.isEmpty() || expanded_.contains(id))item->setExpanded(true);
        }
        if(mode_==3)for(const auto& id:chosen_){
            if(builds_.contains(id) || roots.contains(id))continue;
            const auto label=id.size()==2?family(id.mid(1).toUInt()):names_.value(id,id.left(16));
            if(!matches(id) && !matches(label))continue;
            auto* item=new QTreeWidgetItem(list_,QStringList{label,QStringLiteral("0")});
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
        filter_->addItems({QCoreApplication::translate("ProgramPanel", "Applications"),QCoreApplication::translate("ProgramPanel", "Remote tools"),QCoreApplication::translate("ProgramPanel", "Windows / background"),QCoreApplication::translate("ProgramPanel", "Selected"),QCoreApplication::translate("ProgramPanel", "All")});
        row->addWidget(filter_);
        search_=new QLineEdit(this);
        search_->setPlaceholderText(QCoreApplication::translate("ProgramPanel", "Computer, EXE, path, PID or SHA-256"));
        search_->setClearButtonEnabled(true);row->addWidget(search_,1);
        auto* copy=new QPushButton(QCoreApplication::translate("ProgramPanel", "Copy SHA-256"),this);row->addWidget(copy);
        auto* reload=new QPushButton(QCoreApplication::translate("ProgramPanel", "Refresh"),this);row->addWidget(reload);
        apply_=new QPushButton(QCoreApplication::translate("ProgramPanel", "Record on all PCs"),this);row->addWidget(apply_);
        apply_->setToolTip(QCoreApplication::translate("ProgramPanel", "All PCs in this address book, including offline PCs when they reconnect. Select an application for all versions or a SHA-256 for one build. Clear all to stop recording."));
        list_=new QTreeWidget(this);
        list_->setColumnCount(5);
        list_->setHeaderLabels({QCoreApplication::translate("ProgramPanel", "Application / computer"),QCoreApplication::translate("ProgramPanel", "PCs / PID"),QCoreApplication::translate("ProgramPanel", "Received"),QCoreApplication::translate("ProgramPanel", "Sent"),QCoreApplication::translate("ProgramPanel", "Version / SHA-256 / executable path")});
        list_->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
        list_->setUniformRowHeights(true);list_->setAlternatingRowColors(true);list_->setTextElideMode(Qt::ElideMiddle);
        list_->setColumnWidth(0,265);list_->setColumnWidth(1,90);list_->setColumnWidth(2,110);list_->setColumnWidth(3,110);
        list_->header()->setMinimumSectionSize(70);
        list_->header()->setStretchLastSection(false);list_->setColumnWidth(4,620);
        list_->setMinimumHeight(fontMetrics().height()*5);box->addWidget(list_,1);
        status_=new QPushButton(this);
        status_->setFlat(true);
        status_->setStyleSheet(QStringLiteral("text-align: left;"));
        status_->setCursor(Qt::PointingHandCursor);
        connect(status_,&QPushButton::clicked,this,[this]{showDelivery();});
        status_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        auto* bottom=new QHBoxLayout;
        auto* deliveryButton=new QPushButton(QCoreApplication::translate("ProgramPanel","Confirmations"),this);
        bottom->addWidget(deliveryButton);
        bottom->addWidget(status_,1);
        box->addLayout(bottom);
        connect(deliveryButton,&QPushButton::clicked,this,[this]{showDelivery();});
        connect(copy,&QPushButton::clicked,this,[this]{
            auto* item=list_->currentItem();if(!item)return;
            auto id=item->data(0,Qt::UserRole).toString();
            if(id.isEmpty())id=item->data(0,Qt::UserRole+1).toString();
            if(id.size()==64)QApplication::clipboard()->setText(id);
            else status_->setText(QCoreApplication::translate("ProgramPanel", "Select a build with a SHA-256 hash."));
        });
        connect(reload,&QPushButton::clicked,this,[this]{controller_->refreshCatalog();});
        connect(apply_,&QPushButton::clicked,this,[this]{
            if(!controller_->setWatch(chosen_))status_->setText(QCoreApplication::translate("ProgramPanel", "Could not save the recording rule."));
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
                if(id.size()>=64 && countLength(id.size())>=48){
                    filling_=true;item->setCheckState(0,Qt::Unchecked);filling_=false;
                    status_->setText(QCoreApplication::translate("ProgramPanel", "Limit: 48 application names and 48 individual builds."));return;
                }
                if(id.size()!=64){
                    for(int i=chosen_.size()-1;i>=0;--i)
                        if(parents_.value(chosen_.at(i))==id)chosen_.removeAt(i);
                }
                chosen_.append(id);
            }else if(!checked)chosen_.removeAll(id);
            dirty_=true;state();
            QTimer::singleShot(0,this,[this]{render();});
        });
        refresh_.setSingleShot(true);
        connect(&refresh_,&QTimer::timeout,this,[this]{if(isVisible())reloadList();});
        connect(controller_,&MonitoringController::catalogChanged,this,[this]{
            lane_host_.clear();
            if(!isVisible()){list_->clear();builds_.clear();names_.clear();parents_.clear();return;}
            if(!refresh_.isActive())refresh_.start(600);
        });
        connect(controller_,&MonitoringController::watchChanged,this,[this]{
            chosen_=controller_->watch();dirty_=false;
            expanded_.clear();builds_.clear();list_->clear();
            if(isVisible())reloadList();
        });
        state();
    }
    void setVisibleHosts(const QVector<InventoryTarget>& targets) {
        visible_keys_.clear();
        for(const auto& t:targets)visible_keys_.insert(t.key);
        if(isVisible())updateTip();
    }
    void setSelectedHost(const QString& key) {
        if (key == current_host_) return;
        current_host_ = key;
        if (isVisible()) state();
    }
    void reloadList(){
        confirmations_.clear();
        lane_host_.clear();builds_.clear();int enabled=0,off=0,partial=0,applied=0,stale=0;
        const auto directory=controller_->programHosts();
        detail_=QCoreApplication::translate("ProgramPanel", "Totals since collection started. Names are hints, not verified signatures.");
        for(const auto& t:directory){
            auto* catalog=controller_->catalog(t.key);
            const QString message=delivery(t);
            if(t.stale)++stale;
            if(t.applied)++applied;
            const QString line = safe(t.name)+QStringLiteral(": ")+message;
            confirmations_.insert(t.key, QString(line).replace(QLatin1Char('&'),QStringLiteral("&&")));
            if(!catalog)continue;
            if(!catalog->enabled()){++off;continue;}
            ++enabled;partial+=int(catalog->partial()||catalog->unresolved()!=0||catalog->pending()!=0);
            merge(builds_,t.key,t.name,*catalog);
        }
        saved_=applied;total_=directory.size();
        summary_=QCoreApplication::translate("ProgramPanel", "Catalog: %1/%2 PCs   Off: %3   Partial: %4   Pending: %5   Saved: %6   Stale: %7")
            .arg(enabled).arg(directory.size()).arg(off).arg(partial).arg(controller_->programsPending()).arg(applied).arg(stale);
        render();
    }
    void refreshLaneNames(const QString& host){
        if(isVisible() || lane_host_==host)return;
        lane_host_=host;
        names_.clear();parents_.clear();
        const auto* catalog=controller_->catalog(host);
        if(!catalog || !catalog->enabled())return;
        Builds local;
        merge(local,host,{},*catalog);
        for(auto it=local.cbegin();it!=local.cend();++it){
            if(it.key().size()!=64)continue;
            const auto g=group(it.value(),it.key());
            if(g.selectable){names_[g.key]=g.label;parents_[it.key()]=g.key;}
        }
    }
    QString laneKey(const QString& id)const{
        const QString parent=parents_.value(id);
        return parent.startsWith(QLatin1Char('N')) ? parent : id;
    }
    QString label(const QString& key)const{
        return names_.value(key);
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
    void setLeft(int left){left_=left;update();}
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
                const QString key=t.family?familyKey(t.family):panel.laneKey(id);
                int j=index.value(key,-1);
                if(j<0){
                    if(lanes_.size()>=96){partial_=true;continue;}
                    j=lanes_.size();index.insert(key,j);
                    Lane lane;
                    lane.label=t.family?family(t.family):panel.label(key);
                    if(lane.label.isEmpty())lane.label=shortId(id);
                    lane.color=t.family?toolColor(t.family):QColor::fromHsv(int(qHash(key)%360u),168,175);
                    lanes_.append(lane);
                }
                auto& lane=lanes_[j];
                auto part=[&](quint64 bytes){
                    return networkQuota(bytes,networkOffsetMs(b,p),p.duration_ms)-
                           networkQuota(bytes,networkOffsetMs(a,p),p.duration_ms);
                };
                lane.received=sum(lane.received,part(t.rx));lane.sent=sum(lane.sent,part(t.tx));
                visitBins(p,t.activity,a,b,[&](qint64 lo,qint64 hi){
                    // Two versions may have overlapping bins in the same minute.
                    // Merge in time order even when the second build starts earlier.
                    qint64 left=lo,right=hi;
                    int at=lane.spans.size();
                    while(at && lane.spans.at(at-1).left>right)--at;
                    while(at && lane.spans.at(at-1).right>=left){
                        const auto partSpan=lane.spans.takeAt(--at);
                        left=std::min(left,partSpan.left);right=std::max(right,partSpan.right);
                    }
                    lane.spans.insert(at,Interval{left,right});
                });
            }
        });
        setMinimumHeight((1+lanes_.size())*step_);
        update();
    }
protected:
    void paintEvent(QPaintEvent*)override {
        QPainter p(this);p.fillRect(rect(),QColor(249,250,252));p.setPen(QColor(64,79,93));
        QString caption=lanes_.isEmpty()?QCoreApplication::translate("ProgramPanel", "No application traffic recorded in this range."):
            QCoreApplication::translate("ProgramPanel", "Application traffic, 5 s bins. Not proof of a remote session. Partial minutes are estimates.");
        if(partial_)caption+=QCoreApplication::translate("ProgramPanel", "   Partial data");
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
                       QStringLiteral("↓ %1   ↑ %2").arg(monitoringBytes(lane.received),monitoringBytes(lane.sent)));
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
                QToolTip::showText(e->globalPos(),QStringLiteral("%1   —   %2").arg(stamp(it->left),stamp(it->right)),this);
                return;
            }
        }
        QToolTip::hideText();
    }
};
}
#endif
