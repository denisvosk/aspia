// Aspia+ / GPL-3.0-or-later
#pragma once
#include "proto/system_info.pb.h"
#include <QApplication>
#include <QComboBox>
#include <QDateTime>
#include <QDialog>
#include <QFileDialog>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSaveFile>
#include <QScreen>
#include <QScrollBar>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <functional>
namespace console {
class RemoteJournal final : public QDialog {
    Q_DECLARE_TR_FUNCTIONS(console::RemoteJournal)
    using Event = proto::system_info::MonitoringEvent;
    using Observation = proto::system_info::RemoteObservation;
    enum Filter { All, Live, Likely, History, Missing };
    struct Row {
        qint64 utc;
        Filter filter;
        QStringList cells;
        bool probable;
    };
    QVector<Row> rows_;
    QVector<int> visible_;
    QTreeWidget* list_ = new QTreeWidget(this);
    QLineEdit* search_ = new QLineEdit(this);
    QComboBox* filter_ = new QComboBox(this);
    QPushButton* save_ = new QPushButton(QStringLiteral("CSV"),this);
    QPushButton* previous_ = new QPushButton(QStringLiteral("‹"),this);
    QPushButton* next_ = new QPushButton(QStringLiteral("›"),this);
    QLabel* page_ = new QLabel(this);
    QLabel* detail_ = new QLabel(this);
    QLabel* title_ = new QLabel(this);
    QLabel* cards_[3]{};
    int totals_[3]{};
    int offset_ = 0;
    static constexpr int limit = 150;
    QStringList headers_ = {tr("Time"),tr("Computer"),tr("Application"),
                            tr("Event"),tr("Duration"),tr("Evidence")};
    static QString product(unsigned id) {
        static const char* const names[] = {"Aspia","AnyDesk","RustDesk","TeamViewer",
            "RuDesktop","Kontur","RuDesk","TightVNC","Remote Utilities","RDP"};
        return id<10 ? QString::fromLatin1(names[id]) : tr("Unknown");
    }
    static QString mode(unsigned id) {
        switch(id) {
        case 1:return tr("Desktop control");
        case 2:return tr("View only");
        case 4:return tr("File transfer");
        default:return tr("Aspia audit");
        }
    }
    static QString reason(const Observation& o) {
        if(o.tool()==9)return tr("Windows session (WTS)");
        QStringList parts;
        if(o.hints()&8)parts<<tr("Incoming TCP");
        else if(o.hints()&1)parts<<QStringLiteral("TCP");
        if(o.hints()&32)parts<<QStringLiteral("UDP");
        if(o.hints()&2)parts<<tr("process");
        if(o.hints()&4)parts<<tr("window");
        return parts.join(QStringLiteral(" + "));
    }
    static QString elapsed(quint64 s) {
        const auto z=QLatin1Char('0');
        return QStringLiteral("%1:%2:%3").arg(s/3600,2,10,z).arg((s/60)%60,2,10,z).arg(s%60,2,10,z);
    }
    void add(qint64 utc, Filter bucket, const QString& pc, unsigned tool, const QString& what,
             const QString& time, const QString& why) {
        const auto stamp=utc>0 ? QDateTime::fromSecsSinceEpoch(utc).toString(QStringLiteral("dd.MM  HH:mm:ss")) :
            QStringLiteral("—");
        rows_.push_back({utc,bucket,{stamp,pc,product(tool),what,
            time.isEmpty()?QStringLiteral("—"):time,why},tool>0&&tool!=9});
        if(bucket==Live)++totals_[0];
        if(bucket==Likely)++totals_[1];
        if(bucket==Missing)++totals_[2];
    }
    void filter(bool reset) {
        visible_.clear();
        const auto text=search_->text().trimmed();
        for(int i=0;i<rows_.size();++i) {
            const auto& row=rows_[i];
            const int f=filter_->currentIndex();
            if(f!=All && f!=row.filter && !(f==Likely && row.probable))continue;
            if(!text.isEmpty()&&!row.cells.join(QLatin1Char(' ')).contains(text,Qt::CaseInsensitive))continue;
            visible_.push_back(i);
        }
        if(reset||offset_>=visible_.size())offset_=0;
        showPage();
    }
    void showPage() {
        const int position=list_->verticalScrollBar()->value();
        const int selected=list_->indexOfTopLevelItem(list_->currentItem());
        list_->setUpdatesEnabled(false);
        list_->clear();
        const int count=int(visible_.size()),end=(std::min)(count,offset_+limit);
        for(int i=offset_;i<end;++i) {
            const auto& row=rows_[visible_[i]];
            auto* item=new QTreeWidgetItem(list_,row.cells);
            const bool missing=row.filter==Missing;
            const auto fg=missing?"#934534":row.probable?"#884900":row.filter==Live?"#086554":"#315781";
            const auto bg=missing?"#fff0e9":row.probable?"#fff3d4":row.filter==Live?"#ddf5eb":"#eaf1fa";
            item->setForeground(3,QColor(QString::fromLatin1(fg)));
            item->setBackground(3,QColor(QString::fromLatin1(bg)));
            auto bold=list_->font();bold.setWeight(QFont::DemiBold);
            item->setFont(1,bold);item->setFont(3,bold);
            item->setForeground(0,QColor(QStringLiteral("#506578")));
            for(int j=0;j<row.cells.size();++j)item->setToolTip(j,row.cells.at(j).toHtmlEscaped());
        }
        list_->setUpdatesEnabled(true);
        if(count)list_->setCurrentItem(list_->topLevelItem(std::clamp(selected,0,end-offset_-1)),
                                       0,QItemSelectionModel::NoUpdate);
        else detail_->setText(tr("No matching events. Check the period, filters and Host availability."));
        list_->verticalScrollBar()->setValue(position);
        page_->setText(tr("%1–%2 of %3").arg(count?offset_+1:0).arg(end).arg(count));
        previous_->setEnabled(offset_>0);next_->setEnabled(end<count);save_->setEnabled(count>0);
    }
    void save() {
        const auto path=QFileDialog::getSaveFileName(this,tr("Export journal"),
            QStringLiteral("Aspia-connections.csv"),QStringLiteral("CSV (*.csv)"));
        if(path.isEmpty())return;
        QSaveFile file(path);
        bool ok=file.open(QIODevice::WriteOnly)&&file.write("\xef\xbb\xbf",3)==3;
        auto write=[&](QStringList cells) {
            for(auto& col:cells) {
                const auto value=col.trimmed();
                if(!value.isEmpty()&&QStringLiteral("=+-@").contains(value[0]))col.prepend(QLatin1Char('\''));
                col.replace(QLatin1Char('"'),QStringLiteral("\"\""));
                col.prepend(QLatin1Char('"'));col.append(QLatin1Char('"'));
            }
            const auto bytes=(cells.join(QLatin1Char(';'))+QStringLiteral("\r\n")).toUtf8();
            ok=ok&&file.write(bytes)==bytes.size();
        };
        write(headers_);
        for(int i:visible_) {
            auto cells=rows_[i].cells;
            if(rows_[i].utc>0)cells[0]=QDateTime::fromSecsSinceEpoch(rows_[i].utc).toString(Qt::ISODate);
            write(cells);
        }
        if(!ok||!file.commit())QMessageBox::warning(this,windowTitle(),tr("Cannot save the journal."));
    }
public:
    explicit RemoteJournal(QWidget* parent=nullptr) : QDialog(parent) {
        setWindowTitle(tr("Connection journal"));
        setWindowFlags(windowFlags()|Qt::WindowMaximizeButtonHint);
        search_->setFocus(Qt::OtherFocusReason);
        auto font=this->font();font.setPointSizeF((std::max)(10.0,font.pointSizeF()));setFont(font);
        setObjectName(QStringLiteral("journal"));
        setStyleSheet(QStringLiteral(
            "QDialog#journal {background:#f4f7fa;} QLabel {color:#355269;}"
            "QPushButton,QLineEdit,QComboBox {background:white;color:#1b3c52;border:1px solid #c3d3de;"
            "border-radius:5px;padding:7px 12px;} QPushButton:hover {border-color:#168477;}"
            "QPushButton:disabled {color:#8e9dad;} QPushButton#reload {background:#096e66;color:white;font-weight:600;}"
            "QTreeWidget {background:white;color:#20384c;border:1px solid #d6e0e7;alternate-background-color:#f6f9fc;}"
            "QTreeWidget::item {padding:8px 5px;} QTreeWidget::item:selected {color:#123750;background:#d3edff;}"
            "QHeaderView::section {padding:8px 5px;background:#203d53;color:white;border:0;font-weight:600;}"));
        auto* layout=new QVBoxLayout(this);layout->setSpacing(12);layout->setContentsMargins(20,18,20,16);
        auto* head=new QHBoxLayout;layout->addLayout(head);
        title_->setStyleSheet(QStringLiteral("font-size:15pt;font-weight:600;color:#19354b;"));
        head->addWidget(title_,1);
        auto* refresh=new QPushButton(tr("Refresh"),this);
        refresh->setObjectName(QStringLiteral("reload"));head->addWidget(refresh);head->addWidget(save_);
        auto* cards=new QHBoxLayout;layout->addLayout(cards);cards->setSpacing(12);
        const char* fg[]={"#106656","#874c10","#75453a"};
        const char* bg[]={"#def3ed","#fff1d2","#f6e8e3"};
        for(int i=0;i<3;++i) {
            cards_[i]=new QLabel(this);
            cards_[i]->setStyleSheet(QStringLiteral("background:%1;color:%2;border-radius:6px;padding:12px;font-size:11pt;font-weight:600;")
                .arg(QString::fromLatin1(bg[i]),QString::fromLatin1(fg[i])));
            cards->addWidget(cards_[i],1);
        }
        auto* bar=new QHBoxLayout;layout->addLayout(bar);
        search_->setPlaceholderText(tr("Search computer, application or event"));
        search_->setClearButtonEnabled(true);bar->addWidget(search_,1);
        filter_->addItems({tr("All entries"),tr("Active · Aspia and RDP"),
            tr("Indirect evidence"),tr("Event history"),tr("Incomplete data")});
        bar->addWidget(filter_);
        list_->setHeaderLabels(headers_);list_->setRootIsDecorated(false);list_->setUniformRowHeights(true);
        list_->setAlternatingRowColors(true);list_->setSelectionMode(QAbstractItemView::SingleSelection);
        list_->setTextElideMode(Qt::ElideRight);list_->header()->setDefaultAlignment(Qt::AlignLeft|Qt::AlignVCenter);
        int column=0;
        for(int width:{143,150,155,195,131})list_->setColumnWidth(column++,width);
        layout->addWidget(list_,1);
        detail_->setTextFormat(Qt::PlainText);detail_->setWordWrap(true);
        detail_->setTextInteractionFlags(Qt::TextSelectableByMouse);layout->addWidget(detail_);
        auto* footer=new QHBoxLayout;layout->addLayout(footer);
        auto* note=new QLabel(tr("Amber means indirect evidence. Neither screen access nor the source of input is confirmed."),this);
        note->setWordWrap(true);footer->addWidget(note,1);footer->addWidget(page_);
        footer->addWidget(previous_);footer->addWidget(next_);
        connect(list_,&QTreeWidget::currentItemChanged,this,[this](QTreeWidgetItem* item){
            if(!item){detail_->clear();return;}
            QStringList parts;
            for(int j=0;j<6;++j)parts<<item->text(j);
            detail_->setText(parts.join(QStringLiteral("   ·   ")));
        });
        connect(refresh,&QPushButton::clicked,this,[this]{if(reload)reload();});
        connect(save_,&QPushButton::clicked,this,[this]{save();});
        connect(previous_,&QPushButton::clicked,this,[this]{offset_-=limit;showPage();});
        connect(next_,&QPushButton::clicked,this,[this]{offset_+=limit;showPage();});
        connect(search_,&QLineEdit::textChanged,this,[this]{filter(true);});
        connect(filter_,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[this]{filter(true);});
        resize(QSize(1130,690).boundedTo(screen()->availableGeometry().size()*0.94));
    }
    std::function<void()> reload;
    void clearRows() {rows_.clear();for(auto& n:totals_)n=0;}
    void issue(const QString& pc,const QString& message) {
        add(0,Missing,pc,0,tr("Check data"),{},message);
        rows_.last().cells[2]=QStringLiteral("Host");
    }
    void current(const QString& pc,const proto::system_info::MonitoringSnapshot& s) {
        for(const auto& item:s.active_remote())
            add(s.time_utc(),Live,pc,0,tr("Active"),item.started_at()>0&&s.time_utc()>=item.started_at()?
                elapsed(s.time_utc()-item.started_at()):QString(),mode(item.aspia_mode()));
        for(const auto& item:s.remote_observations()) {
            if(!item.tool())continue;
            const bool confirmed=item.tool()==9;
            add(s.time_utc(),confirmed?Live:Likely,pc,item.tool(),confirmed?tr("Active"):
                tr("Possible session"),elapsed(item.age_seconds()),reason(item));
        }
    }
    void eventRow(const QString& pc,qint64 utc,const Event& e) {
        if(e.kind()==Event::REMOTE_START||e.kind()==Event::REMOTE_END) {
            const bool end=e.kind()==Event::REMOTE_END;
            add(utc,History,pc,0,!end?tr("Connected"):e.exact_end()?tr("Disconnected"):
                tr("End uncertain"),end?elapsed(e.duration_s()):QString(),mode(e.aspia_mode()));
        } else if(e.has_observation()&&e.observation().tool()&&
                 (e.kind()==Event::TOOL_START||e.kind()==Event::TOOL_END||e.kind()==Event::TOOL_GAP)) {
            const auto& o=e.observation();
            const bool start=e.kind()==Event::TOOL_START;
            const auto label=e.kind()==Event::TOOL_GAP?tr("Observation lost"):
                o.tool()==9?(start?tr("RDP detected"):tr("RDP ended")):
                (start?tr("Evidence appeared"):tr("Evidence ended"));
            add(utc,History,pc,o.tool(),label,start?QString():elapsed(o.age_seconds()),reason(o));
        }
    }
    void updateRows(int computers,int days) {
        const auto period = days==1 ? tr("Day") : days==7 ? tr("Week") : tr("Month");
        title_->setText(tr("Connections   ·   %1 PCs   /   %2").arg(computers).arg(period));
        cards_[0]->setText(tr("%1    Active sessions").arg(totals_[0]));
        cards_[1]->setText(tr("%1    Possible now").arg(totals_[1]));
        cards_[2]->setText(tr("%1    PCs to check").arg(totals_[2]));
        std::stable_sort(rows_.begin(),rows_.end(),[](const Row& a,const Row& b){
            auto rank=[](Filter f){return f==History?2:f==Missing?1:0;};
            return rank(a.filter)==rank(b.filter)?a.utc>b.utc:rank(a.filter)<rank(b.filter);
        });
        filter(false);
    }
};
}
