#include "Desk.hpp"

namespace ribbon {
namespace {
const QString mime = "application/x-patchribbon-source";
constexpr int Source = Qt::UserRole+1;
constexpr int Routed = Source+1;
constexpr int Peak = Source+2;
constexpr int CanAdd = Source+3;

// QListWidget owns keyboard navigation, scrolling, and accessible text.
class SourceList final : public QListWidget {
public:
    std::function<void(Object)> add;
    QPersistentModelIndex pressed;
    QModelIndex plus(QPoint point) {
        auto idx=indexAt(point);
        if (!idx.isValid() || !idx.data(CanAdd).toBool()) return {};
        auto rect=visualRect(idx);
        return QRect(rect.right()-37,rect.center().y()-15,32,30).contains(point) ? idx : QModelIndex();
    }
    void startDrag(Qt::DropActions) override {
        pressed=QModelIndex();
        if (!currentItem()) return;
        auto source = currentItem()->data(Source).toJsonObject();
        if (source.isEmpty()) return;
        auto payload = new QMimeData;
        payload->setData(mime,sourceKey(source).toUtf8());
        QDrag drag(this);
        drag.setMimeData(payload);
        drag.exec(Qt::CopyAction);
    }
    void mousePressEvent(QMouseEvent* e) override {
        QListWidget::mousePressEvent(e);
        pressed=e->button()==Qt::LeftButton ? plus(e->pos()) : QModelIndex();
    }
    void mouseReleaseEvent(QMouseEvent* e) override {
        const bool commit=pressed.isValid() && e->button()==Qt::LeftButton && pressed==plus(e->pos());
        auto source=pressed.data(Source).toJsonObject();
        pressed=QModelIndex();
        QListWidget::mouseReleaseEvent(e);
        if (commit) add(source);
    }
};

class SourcePainter final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    void paint(QPainter* p,const QStyleOptionViewItem& opt,const QModelIndex& index) const override {
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        auto box = opt.rect.adjusted(2,3,-2,-3);
        auto src = index.data(Source).toJsonObject();
        auto font = opt.font;
        font.setPixelSize(src.isEmpty() ? 11 : 12);
        font.setWeight(QFont::DemiBold);
        p->setFont(font);
        bool focus = opt.state & QStyle::State_HasFocus;
        if (src.isEmpty()) {
            p->setPen(QColor(focus ? "#85ced1" : "#aaa598"));
            p->drawText(box.adjusted(5,0,0,0),Qt::AlignVCenter,index.data().toString());
            p->restore();
            return;
        }
        bool routed = index.data(Routed).toBool();
        p->setBrush(QColor(opt.state & QStyle::State_MouseOver ? "#302f2b" : "#1b1a18"));
        p->setPen(QColor(focus ? "#85ced1" : routed ? "#557574" : "#35332d"));
        p->drawRoundedRect(box,7,7);
        if (routed) p->fillRect(QRect(box.x(),box.y()+6,2,box.height()-12),QColor("#85ced1"));
        int y=box.center().y();
        auto image = index.data(Qt::DecorationRole).value<QIcon>();
        p->setPen(QColor("#85ced1"));
        if (!image.isNull()) image.paint(p,QRect(box.x()+9,y-10,20,20));
        else p->drawText(QRect(box.x()+6,y-12,25,24),Qt::AlignCenter,src["sourceKind"]=="capture" ? "◉" : "◎");
        int x=box.x()+37,w=box.width()-77;
        p->setPen(QColor("#f3f0ea"));
        auto text = str(src,"sourceName");
        if (num(src,"streamCount")>1) text+="  ×"+QString::number(num(src,"streamCount"));
        p->drawText(x,y-2,p->fontMetrics().elidedText(text,Qt::ElideRight,w));
        font.setPixelSize(11);
        font.setWeight(QFont::Normal);
        p->setFont(font);
        p->setPen(QColor("#bab5ab"));
        p->drawText(x,y+13,p->fontMetrics().elidedText(str(src,"sub"),Qt::ElideRight,w));
        if (flag(src,"active")) {
            p->fillRect(x,y+18,w,2,QColor("#11100f"));
            p->fillRect(x,y+18,qRound(w*index.data(Peak).toDouble()),2,QColor("#85ced1"));
        }
        QRect plus(box.right()-31,y-12,24,24);
        p->setPen(QColor("#4a473f"));
        p->drawRoundedRect(plus,5,5);
        p->setPen(QColor(index.data(CanAdd).toBool() ? "#f3f0ea" : "#69675e"));
        font.setPixelSize(17);
        p->setFont(font);
        p->drawText(plus,Qt::AlignCenter,"+");
        p->restore();
    }
};
}

Rail::Rail(Desk& d) : desk(d) {
    setObjectName("rail");
    auto layout = stack(this,9,8);
    auto title = row(nullptr);
    title->addWidget(label("SOURCES","kicker"),1);
    title->addWidget(label("◉ LIVE","aqua"));
    layout->addLayout(title);
    layout->addWidget(search = new QLineEdit);
    search->setPlaceholderText("Filter apps or mics…");
    search->setAccessibleName("Filter audio sources");
    search->setClearButtonEnabled(true);
    connect(search,&QLineEdit::textChanged,this,[this]{sync(true);});
    auto filter = row(nullptr,0,4);
    for (int i=0;i<3;++i) {
        auto b = button("",QStringList{"All","Apps","Inputs"}[i],[this,i]{ category=i; sync(true); },"compact");
        b->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);
        tabs.append(b);
        filter->addWidget(b,1);
    }
    layout->addLayout(filter);
    auto items = new SourceList;
    list=items;
    list->setAccessibleName("Sources · Press Enter to patch");
    layout->addWidget(list,1);
    list->setItemDelegate(new SourcePainter(list));
    list->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    list->setMouseTracking(true);
    list->setDragEnabled(true);
    list->setDragDropMode(QAbstractItemView::DragOnly);
    items->add = [this](Object src){desk.add(src);};
    connect(list,&QListWidget::itemClicked,this,[this](QListWidgetItem* item){
        if (item->data(Qt::UserRole).toBool()) { idle=!idle; sync(true); }
    });
    auto enter = [this] {
        if (auto item = list->currentItem()) {
            if (item->data(Qt::UserRole).toBool()) { idle=!idle; sync(true); }
            else if (item->data(CanAdd).toBool()) desk.add(item->data(Source).toJsonObject());
        }
    };
    for (auto key : {Qt::Key_Return,Qt::Key_Enter}) (new QShortcut(key,list,enter))->setContext(Qt::WidgetShortcut);
}

void Rail::sync(bool force) {
    Array routes;
    QSet<QString> routed;
    QSet<int> routedPids;
    for (QJsonValue r : desk.state["routes"].toArray()) {
        auto key = sourceKey(r.toObject());
        if (r["sourceKind"]=="app") {
            routes.append(r["sourcePid"]);
            routedPids.insert(r["sourcePid"].toInt());
        }
        routes.append(key);
        routed.insert(key);
    }
    const bool narrow=desk.width()<1050;
    Array signature{narrow,desk.state["apps"],desk.state["inputs"],desk.state["outputs"],routes};
    if (!force && signature==last) return;
    last=signature;
    auto all = sources(desk.state,false);
    auto count = desk.state["apps"].toArray().size();
    const QList<qsizetype> counts{all.size(),count,all.size()-count-1};
    for (int i=0;i<3;++i) {
        auto b=tabs[i];
        auto full=b->accessibleName()+QString(" (%1)").arg(counts[i]);
        b->setToolTip(full);
        b->setText(narrow || b->fontMetrics().horizontalAdvance(full)>69 ? b->accessibleName() : full);
        highlight(b,category==i);
    }
    auto query = search->text().trimmed();
    auto pos = list->verticalScrollBar()->value();
    auto current = list->currentItem() ? list->currentItem()->text() : QString();
    list->clear();
    for (int group=0;group<4;++group) {
        if (category==1 && (group==0 || group==3)) continue;
        if (category==2 && group!=3) continue;
        QList<Object> matches;
        for (auto src : all) {
            int g = src["sourceKind"]=="system" ? 0 : src["sourceKind"]=="capture" ? 3 : flag(src,"active") ? 1 : 2;
            if (g!=group) continue;
            QString sub;
            if (g==0) sub="Excludes Patch Ribbon · Starts muted";
            else if (g==3) sub=QString("%1ch · %2").arg(num(src,"channels")).arg(rate(num(src,"sampleRate")))
                +(flag(src,"isDefault") ? " · Default" : "")
                +(isPatchCable(src) ? " · Patch Cable" : (flag(src,"isVirtual") ? " · Virtual" : ""));
            else sub=(flag(src,"muted") ? "Muted · " : QString())+str(src,"endpoint");
            if (!(str(src,"sourceName")+" "+str(src,"exe")+" "+sub).contains(query,Qt::CaseInsensitive)) continue;
            src["sub"]=sub;
            matches.append(src);
        }
        if (matches.isEmpty()) continue;
        QString header = QStringList{"SYSTEM","PLAYING APPS","IDLE APPS","MICS & HARDWARE INPUTS"}[group];
        if (group==2) header.prepend(idle ? "▾  " : "▸  ");
        auto section = new QListWidgetItem(header+"    "+QString::number(matches.size()),list);
        section->setSizeHint({0,32});
        if (group==2) {
            section->setData(Qt::UserRole,true);
            if (!idle && query.isEmpty()) continue;
        } else section->setFlags(Qt::NoItemFlags);
        for (auto& src : matches) {
            auto text = str(src,"sourceName");
            auto dest = desk.target(src);
            auto entry = new QListWidgetItem(desk.appIcon(str(src,"exePath")),text,list);
            entry->setSizeHint({0,flag(src,"active") ? 60 : 54});
            entry->setData(Source,src);
            entry->setData(Routed,routed.contains(sourceKey(src)) ||
                (num(src,"sourcePid")>0 && routedPids.contains(num(src,"sourcePid"))));
            entry->setData(CanAdd,!dest.isEmpty());
            entry->setToolTip(text+" · "+str(src,"sub")+"\n"+(dest.isEmpty() ? "No output available" : "Patch to "+str(dest,"name")));
            if (text==current) list->setCurrentItem(entry);
        }
    }
    if (!list->count() || (category==0 && query.isEmpty() && all.size()==1)) {
        auto hint=new QListWidgetItem(!query.isEmpty() ? "No matching sources" :
            category==2 ? "No inputs connected" : "Play audio to list apps",list);
        hint->setFlags(Qt::NoItemFlags);
        hint->setSizeHint({0,36});
    }
    list->doItemsLayout();
    list->verticalScrollBar()->setValue(pos);
}

void Rail::peaks(const Object& values) {
    for (int i=0;i<list->count();++i) {
        auto item = list->item(i);
        auto source = item->data(Source).toJsonObject();
        if (!flag(source,"active")) continue;
        double level = values[QString::number(num(source,"sourcePid"))].toDouble();
        int value = qRound(100*std::pow(std::clamp(level,0.,1.),.55));
        if (qRound(item->data(Peak).toDouble()*100)!=value) item->setData(Peak,value/100.);
    }
}

void Desk::dragEnterEvent(QDragEnterEvent* e) {
    if (pages->currentIndex()==0 && e->source() && rail->isAncestorOf(qobject_cast<QWidget*>(e->source())) &&
        e->mimeData()->hasFormat(mime)) e->acceptProposedAction();
}
void Desk::dropEvent(QDropEvent* e) {
    if (!pages->geometry().contains(pages->parentWidget()->mapFrom(this,e->position().toPoint()))) return;
    auto key = QString::fromUtf8(e->mimeData()->data(mime));
    for (auto& src : sources(state,false)) if (sourceKey(src)==key) {
        add(src);
        e->acceptProposedAction();
        break;
    }
}
} // namespace ribbon
