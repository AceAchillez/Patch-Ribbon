#include "Desk.hpp"

namespace ribbon {
struct Column {
    Object output;
    int left,right;
    bool operator==(const Column&) const = default;
};

class GridModel final : public QAbstractTableModel {
public:
    Desk& desk;
    QList<Object> rows;
    QList<QIcon> rowIcons;
    QList<Column> cols;
    QHash<QPair<int,int>,QList<Object>> patches;
    bool expanded = false;
    explicit GridModel(Desk& d) : QAbstractTableModel(&d),desk(d) {}
    int rowCount(const QModelIndex& = {}) const override { return int(rows.size()); }
    int columnCount(const QModelIndex& = {}) const override { return int(cols.size()); }
    QList<Object> matches(QModelIndex ix) const { return patches.value({ix.row(),ix.column()}); }
    QVariant data(const QModelIndex& ix,int role) const override {
        if (!ix.isValid()) return {};
        if (role==Qt::ToolTipRole || role==Qt::AccessibleTextRole) {
            auto col = cols[ix.column()];
            auto hits = matches(ix);
            auto text = str(rows[ix.row()],"sourceName")+" → "+str(col.output,"name")+" · "+pairName(col.left,col.right);
            if (hits.isEmpty()) return text;
            for (auto& r : hits) text += "\n"+statusText(r)+(str(r,"reason").isEmpty() ? QString() : " \u00b7 "+str(r,"reason"));
            return text;
        }
        return {};
    }
    QVariant headerData(int index,Qt::Orientation orientation,int role) const override {
        const bool source = orientation==Qt::Vertical;
        auto item = source ? rows[index] : cols[index].output;
        if (role==Qt::DecorationRole && source) return rowIcons.value(index);
        if (role!=Qt::DisplayRole && role!=Qt::ToolTipRole) return {};
        auto name = str(item,source ? "sourceName" : "name");
        QString sub;
        if (flag(item,"offline")) sub="OFFLINE";
        else if (source) {
            sub=item["sourceKind"]=="system" ? "SYSTEM LOOPBACK" :
                item["sourceKind"]=="capture" ? QString("INPUT · %1ch").arg(num(item,"channels"))+endpointBadge(item,false) :
                flag(item,"active") ? "APP · PLAYING" : "APP · IDLE";
        } else {
            auto col=cols[index];
            auto badge=endpointBadge(item,false);
            if (expanded) sub="Ch "+pairName(col.left,col.right)+(role==Qt::ToolTipRole ? badge : QString());
            else sub=QString("%1ch · %2").arg(num(item,"channels")).arg(rate(num(item,"sampleRate")))+badge;
        }
        if (role==Qt::DisplayRole) {
            QFontMetrics fm(qApp->font());
            name=fm.elidedText(name,Qt::ElideRight,source ? 148 : 115);
            sub=fm.elidedText(sub,Qt::ElideRight,source ? 148 : 128);
        }
        return name+"\n"+sub;
    }
    void refresh(bool split) {
        auto next = sources(desk.state,true);
        auto outputs = desk.state["outputs"].toArray();
        auto routes = desk.state["routes"].toArray();
        // Retain unavailable devices and saved pairs so every route stays removable.
        for (QJsonValue r : routes) {
            auto id = r["destEndpointId"].toString();
            if (lookup(outputs,id).isEmpty())
                outputs.append(Object{{"id",id},{"name",r["destName"]},{"offline",true},{"channels",2}});
        }
        QList<Column> columns;
        for (QJsonValue v : outputs) {
            auto out = v.toObject();
            auto count = std::max(1,num(out,"channels"));
            for (int l=0;l<(split ? count : 1);l+=2) columns.append(Column{out,l,std::min(l+1,count-1)});
            if (split) for (QJsonValue r : routes) {
                if (r["destEndpointId"]!=out["id"]) continue;
                auto saved = Column{out,r["destChL"].toInt(),r["destChR"].toInt()};
                if (!columns.contains(saved)) columns.append(saved);
            }
        }
        const bool reset = expanded!=split || rows!=next || cols!=columns;
        // Header layout can query decoration data even while the window closes.
        // Capture implicitly shared icons with the rows instead of consulting the host.
        if (reset) {
            QList<QIcon> nextIcons;
            nextIcons.reserve(next.size());
            for (const auto& src:next) nextIcons.append(desk.appIcon(str(src,"exePath")));
            beginResetModel();
            rowIcons=std::move(nextIcons);
        }
        rows=next;
        cols=columns;
        expanded=split;
        patches.clear();
        for (QJsonValue v : routes) {
            auto r=v.toObject();
            int i=0;
            while (i<rows.size() && !matchesSource(rows[i],r) && sourceKey(rows[i])!=sourceKey(r)) ++i;
            if (i==rows.size()) continue;
            for (int j=0;j<cols.size();++j) {
                auto& c=cols[j];
                if (c.output["id"]!=r["destEndpointId"]) continue;
                if (split && (num(r,"destChL")!=c.left || num(r,"destChR")!=c.right)) continue;
                patches[{i,j}].append(r);
            }
        }
        if (reset) endResetModel();
        else if (rowCount() && columnCount()) dataChanged(index(0,0),index(rowCount()-1,columnCount()-1));
    }
};

// Track the crosshair independently of the selected patch and keyboard focus.
class MatrixTable final : public QTableView {
    QPersistentModelIndex hover;
    QLabel* axes = label("SOURCES  \u2193    OUTPUTS  \u2192","kicker");
    void updateHover(QModelIndex next) {
        if (hover == next) return;
        hover = next;
        viewport()->update();
    }
    void mouseMoveEvent(QMouseEvent* e) override {
        updateHover(indexAt(e->position().toPoint()));
        QTableView::mouseMoveEvent(e);
    }
    bool viewportEvent(QEvent* e) override {
        if (e->type()==QEvent::Leave) updateHover({});
        return QTableView::viewportEvent(e);
    }
    void updateGeometries() override {
        QTableView::updateGeometries();
        if (!axes) return;
        axes->setGeometry(verticalHeader()->x(),horizontalHeader()->y(),
                          verticalHeader()->width(),horizontalHeader()->height());
        axes->raise();
        const int n = model() ? model()->columnCount() : 0;
        const int w = n ? std::max(143,viewport()->width()/n) : 143;
        if (horizontalHeader()->defaultSectionSize()!=w) horizontalHeader()->setDefaultSectionSize(w);
    }
public:
    MatrixTable() {
        axes->setParent(this);
        axes->setAlignment(Qt::AlignCenter);
        axes->setStyleSheet("background:#242320;border:1px solid #35332d");
    }
    bool onAxis(const QModelIndex& index) const {
        return hover.isValid() && (hover.row()==index.row() || hover.column()==index.column());
    }
};

class Jack final : public QStyledItemDelegate {
    GridModel& grid;
public:
    MatrixTable* view;
    Jack(GridModel& g,MatrixTable* parent) : QStyledItemDelegate(parent),grid(g),view(parent) {}
    void paint(QPainter* p,const QStyleOptionViewItem& opt,const QModelIndex& idx) const override {
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        auto hits = grid.matches(idx);
        auto accent = hits.isEmpty() ? QColor("#35332d") : tone(hits.first());
        bool selected = false;
        for (const auto& r : hits) if (r["id"]==grid.desk.selected) selected=true;
        bool focus = opt.state & (QStyle::State_HasFocus|QStyle::State_MouseOver);
        p->fillRect(opt.rect,QColor(focus ? "#344b49" : view->onAxis(idx) ? "#242e2d" : "#1b1a18"));
        QPoint mid=opt.rect.center();
        auto jack=QRect(mid-QPoint(16,16),QSize(33,33));
        p->setPen(QPen(focus ? QColor("#a0e2e5") : accent,selected ? 3 : 1));
        p->setBrush(QColor("#11100f"));
        p->drawRoundedRect(jack,7,7);
        if (!hits.isEmpty()) {
            QRadialGradient glow(mid,16);
            auto light=accent;
            light.setAlpha(145);
            glow.setColorAt(0,light);
            light.setAlpha(20);
            glow.setColorAt(1,light);
            p->fillRect(jack.adjusted(2,2,-2,-2),glow);
        }
        p->setPen(Qt::NoPen);
        p->setBrush(accent);
        p->drawEllipse(mid,5,5);
        if (hits.size()>1) {
            p->setPen(accent);
            p->drawText(mid+QPoint(23,4),"×"+QString::number(hits.size()));
        }
        p->restore();
    }
};

Matrix::Matrix(Desk& host) : desk(host) {
    auto layout = stack(this,16,12);
    auto bar = row(nullptr);
    auto intro=stack(nullptr,0,2);
    intro->addWidget(label("Channel Routing Matrix","heading"));
    auto hint = label("Click an empty jack to patch. Click a patch to inspect it, then again to unpatch.","hint");
    hint->setWordWrap(true);
    intro->addWidget(hint);
    bar->addLayout(intro,1);
    bar->addWidget(expand=button("Expand Multichannel","Show individual channel pairs",[this]{ sync(); }));
    expand->setCheckable(true);
    bar->addWidget(clear=button("Clear Matrix","Clear all routes",[this]{ desk.clearRoutes(); }));
    layout->addLayout(bar);
    auto body = row(nullptr,0,12);
    layout->addLayout(body,1);
    auto matrixTable=new MatrixTable;
    table=matrixTable;
    table->setAccessibleName("Audio routing crosspoint matrix");
    model = new GridModel(desk);
    table->setModel(model);
    table->setItemDelegate(new Jack(*model,matrixTable));
    table->setMouseTracking(true);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    table->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    table->horizontalHeader()->setDefaultSectionSize(143);
    table->horizontalHeader()->setMinimumHeight(50);
    table->verticalHeader()->setDefaultSectionSize(46);
    table->verticalHeader()->setDefaultAlignment(Qt::AlignLeft|Qt::AlignVCenter);
    table->verticalHeader()->setFixedWidth(184);
    table->setCornerButtonEnabled(false);
    connect(table,&QTableView::clicked,this,&Matrix::activate);
    for (auto key : {Qt::Key_Return,Qt::Key_Enter,Qt::Key_Space})
        (new QShortcut(key,table,[this]{activate(table->currentIndex());}))->setContext(Qt::WidgetShortcut);
    body->addWidget(table,1);
    auto side = new QScrollArea;
    side->setFixedWidth(258);
    side->setWidgetResizable(true);
    auto wrap = new QWidget;
    auto holder = stack(wrap);
    auto inspector = panel("panel");
    holder->addWidget(inspector);
    holder->addStretch();
    side->setWidget(wrap);
    body->addWidget(side);
    auto fields = stack(inspector,12,10);
    fields->addWidget(label("CROSSPOINT INSPECTOR","kicker"));
    fields->addWidget(routeList=picker("Inspect route",[this](QString id){desk.select(id);}));
    fields->addWidget(name=label("","strong"));
    fields->addWidget(details=label("","hint"));
    fields->addWidget(status=label("","aqua"));
    for (auto l : {name,details,status}) { l->setWordWrap(true); l->setMaximumWidth(215); }
    fields->addWidget(mix=new Mix(desk,true));
    fields->addWidget(remove=button("Unpatch Route","Remove selected route",[this]{ desk.remove(desk.selected); }));
}

void Matrix::activate(QModelIndex idx) {
    if (!idx.isValid()) return;
    auto hits=model->matches(idx);
    if (!hits.isEmpty()) {
        auto id=str(hits.first(),"id");
        if (hits.size()==1 && desk.selected==id) desk.remove(id);
        else desk.select(id);
        return;
    }
    auto c=model->cols[idx.column()];
    auto src=model->rows[idx.row()];
    if (flag(c.output,"offline") || flag(src,"offline") || c.left>=num(c.output,"channels") ||
        c.right!=std::min(c.left+1,num(c.output,"channels")-1)) return;
    desk.add(src,c.output,c.left,c.right);
}

void Matrix::sync() {
    auto routes=desk.state["routes"].toArray();
    auto r=lookup(routes,desk.selected);
    expand->setText(expand->isChecked() ? "Collapse Channels" : "Expand Multichannel");
    highlight(expand,expand->isChecked());
    model->refresh(expand->isChecked());
    clear->setVisible(!routes.isEmpty());
    mix->setVisible(!r.isEmpty());
    remove->setVisible(!r.isEmpty());
    routeList->setVisible(routes.size()>1);
    Options items;
    for (QJsonValue item : routes) items.append({item["id"].toString(),item["sourceName"].toString()+
        " → "+item["destName"].toString()+" · "+pairName(item["destChL"].toInt(),item["destChR"].toInt())});
    fill(routeList,items,desk.selected);
    name->setText(r.isEmpty() ? "Select a patch to inspect it" : str(r,"sourceName"));
    details->setText(r.isEmpty() ? "" : "→ "+str(r,"destName")+" (Ch "+pairName(num(r,"destChL"),num(r,"destChR"))+")");
    status->setText(r.isEmpty() ? "" : statusText(r)+(str(r,"reason").isEmpty() ? QString() : " \u00b7 "+str(r,"reason")));
    status->setStyleSheet("color:"+tone(r).name());
    if (!r.isEmpty()) mix->sync(r);
}
} // namespace ribbon
